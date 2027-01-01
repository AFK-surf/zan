// Cross-platform zero-shell subprocess stdout line reader, graceful cancellation hook,
// and detached launcher for the Zan Pion + Invar standalone Windows installer.
// Runs strictly on the background ui::Worker OS thread (never on render thread).

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZAN_MAX_CMDLINE_CHARS 32767
#define ZAN_PIPE_TIMEOUT_MS 600000
#define ZAN_LAUNCH_TIMEOUT_MS 15000
#define ZAN_LAUNCH_OK 0
#define ZAN_LAUNCH_ERR_SPAWN -1
#define ZAN_LAUNCH_ERR_TIMEOUT -2
#define ZAN_LAUNCH_ERR_WAIT -3
#define ZAN_LAUNCH_ERR_CRASH -4

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <userenv.h>
#include <winsafer.h>
#if defined(_MSC_VER)
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "userenv.lib")
#endif

static int has_embedded_nul(const char* s, int len) {
  if (!s || len <= 0) return 0;
  return memchr(s, '\0', (size_t)len) != NULL;
}

typedef struct ZanPipeProc {
  HANDLE h_read;
  HANDLE h_stdin_w;
  HANDLE h_proc;
  ULONGLONG deadline_ms;
  int cancelled;
  char buf[4096];
  int buf_len;
  int buf_pos;
  int eof;
} ZanPipeProc;

static volatile HANDLE g_active_stdin_w = NULL;
static volatile HANDLE g_active_proc = NULL;

static wchar_t* utf8_to_wide_n(const char* s, int len) {
  if (!s || len <= 0) {
    return (wchar_t*)calloc(1, sizeof(wchar_t));
  }
  int wlen = MultiByteToWideChar(CP_UTF8, 0, s, len, NULL, 0);
  if (wlen <= 0) return NULL;
  wchar_t* out = (wchar_t*)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
  if (!out) return NULL;
  MultiByteToWideChar(CP_UTF8, 0, s, len, out, wlen);
  out[wlen] = 0;
  return out;
}

// Exact Microsoft C runtime / CommandLineToArgvW quoting rules:
// doubles N backslashes before `"` and doubles trailing backslashes before closing `"`.
static size_t measure_quoted_w(const wchar_t* arg) {
  size_t need = 2;
  size_t bs = 0;
  for (const wchar_t* p = arg; *p; ++p) {
    if (*p == L'\\') {
      bs++;
    } else if (*p == L'"') {
      need += bs * 2 + 2;
      bs = 0;
    } else {
      need += bs + 1;
      bs = 0;
    }
  }
  need += bs * 2;
  return need;
}

static int append_quoted_w(wchar_t* dst, size_t cap, size_t* pos, const wchar_t* arg) {
  size_t need = measure_quoted_w(arg) + (*pos > 0 ? 1 : 0);
  if (*pos + need >= cap) return 0;
  if (*pos > 0) dst[(*pos)++] = L' ';
  dst[(*pos)++] = L'"';
  size_t bs = 0;
  for (const wchar_t* p = arg; *p; ++p) {
    if (*p == L'\\') {
      bs++;
    } else if (*p == L'"') {
      for (size_t i = 0; i < bs * 2; ++i) dst[(*pos)++] = L'\\';
      dst[(*pos)++] = L'\\';
      dst[(*pos)++] = L'"';
      bs = 0;
    } else {
      for (size_t i = 0; i < bs; ++i) dst[(*pos)++] = L'\\';
      bs = 0;
      dst[(*pos)++] = *p;
    }
  }
  for (size_t i = 0; i < bs * 2; ++i) dst[(*pos)++] = L'\\';
  dst[(*pos)++] = L'"';
  dst[*pos] = 0;
  return 1;
}

int64_t zan_pipe_start(const char* engine_utf8, int engine_len,
                       const char* dir_utf8, int dir_len,
                       int create_desktop, int set_default_browser) {
  wchar_t* w_engine = utf8_to_wide_n(engine_utf8, engine_len);
  wchar_t* w_dir = utf8_to_wide_n(dir_utf8, dir_len);
  if (!w_engine || !w_dir || !w_engine[0]) {
    free(w_engine);
    free(w_dir);
    return 0;
  }

  wchar_t* w_dir_flag = NULL;
  if (w_dir[0]) {
    size_t dlen = wcslen(w_dir);
    w_dir_flag = (wchar_t*)malloc((dlen + 7) * sizeof(wchar_t));
    if (!w_dir_flag) {
      free(w_engine);
      free(w_dir);
      return 0;
    }
    memcpy(w_dir_flag, L"--dir=", 6 * sizeof(wchar_t));
    memcpy(w_dir_flag + 6, w_dir, (dlen + 1) * sizeof(wchar_t));
  }

  const wchar_t* argv[6];
  int argc = 0;
  argv[argc++] = w_engine;
  argv[argc++] = L"--install-pipe";
  if (w_dir_flag) argv[argc++] = w_dir_flag;
  if (!create_desktop) argv[argc++] = L"--no-desktop";
  if (set_default_browser) argv[argc++] = L"--default-browser";

  size_t total_need = 1;
  for (int i = 0; i < argc; ++i) {
    total_need += measure_quoted_w(argv[i]) + (i > 0 ? 1 : 0);
  }
  if (total_need > ZAN_MAX_CMDLINE_CHARS) {
    free(w_dir_flag);
    free(w_engine);
    free(w_dir);
    return 0;
  }

  wchar_t* cmdline = (wchar_t*)calloc(total_need, sizeof(wchar_t));
  if (!cmdline) {
    free(w_dir_flag);
    free(w_engine);
    free(w_dir);
    return 0;
  }
  size_t pos = 0;
  int build_ok = 1;
  for (int i = 0; i < argc; ++i) {
    if (!append_quoted_w(cmdline, total_need, &pos, argv[i])) {
      build_ok = 0;
      break;
    }
  }
  free(w_dir_flag);
  if (!build_ok) {
    free(cmdline);
    free(w_engine);
    free(w_dir);
    return 0;
  }

  SECURITY_ATTRIBUTES sa;
  memset(&sa, 0, sizeof(sa));
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE h_read = NULL, h_write = NULL;
  HANDLE h_stdin_r = NULL, h_stdin_w = NULL;
  if (!CreatePipe(&h_read, &h_write, &sa, 0) || !CreatePipe(&h_stdin_r, &h_stdin_w, &sa, 0)) {
    if (h_read) CloseHandle(h_read);
    if (h_write) CloseHandle(h_write);
    if (h_stdin_r) CloseHandle(h_stdin_r);
    if (h_stdin_w) CloseHandle(h_stdin_w);
    free(cmdline);
    free(w_engine);
    free(w_dir);
    return 0;
  }
  SetHandleInformation(h_read, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(h_stdin_w, HANDLE_FLAG_INHERIT, 0);

  // Restrict inherited handles strictly to {h_write, h_stdin_r}.
  // `inherit_handles` MUST remain in scope until DeleteProcThreadAttributeList.
  // Fail closed if attribute-list setup fails (never allow global handle inheritance).
  HANDLE inherit_handles[2] = { h_write, h_stdin_r };
  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
  LPPROC_THREAD_ATTRIBUTE_LIST attr_list =
      (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
  BOOL attr_ok = FALSE;
  if (attr_list && InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size)) {
    if (UpdateProcThreadAttribute(
            attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inherit_handles, sizeof(inherit_handles), NULL, NULL)) {
      attr_ok = TRUE;
    } else {
      DeleteProcThreadAttributeList(attr_list);
    }
  }
  if (!attr_ok) {
    free(attr_list);
    CloseHandle(h_read);
    CloseHandle(h_write);
    CloseHandle(h_stdin_r);
    CloseHandle(h_stdin_w);
    free(cmdline);
    free(w_engine);
    free(w_dir);
    return 0;
  }

  STARTUPINFOEXW siex;
  PROCESS_INFORMATION pi;
  memset(&siex, 0, sizeof(siex));
  memset(&pi, 0, sizeof(pi));
  siex.StartupInfo.cb = sizeof(STARTUPINFOEXW);
  siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  siex.StartupInfo.hStdOutput = h_write;
  siex.StartupInfo.hStdError = h_write;
  siex.StartupInfo.hStdInput = h_stdin_r;
  siex.lpAttributeList = attr_list;

  BOOL ok = CreateProcessW(
      w_engine, cmdline, NULL, NULL, TRUE,
      CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
      NULL, NULL, &siex.StartupInfo, &pi);

  DeleteProcThreadAttributeList(attr_list);
  free(attr_list);
  CloseHandle(h_write);
  CloseHandle(h_stdin_r);
  free(cmdline);
  free(w_engine);
  free(w_dir);
  if (!ok) {
    CloseHandle(h_read);
    CloseHandle(h_stdin_w);
    return 0;
  }
  CloseHandle(pi.hThread);

  ZanPipeProc* p = (ZanPipeProc*)calloc(1, sizeof(ZanPipeProc));
  if (!p) {
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(h_read);
    CloseHandle(h_stdin_w);
    CloseHandle(pi.hProcess);
    return 0;
  }
  p->h_read = h_read;
  p->h_stdin_w = h_stdin_w;
  p->h_proc = pi.hProcess;
  p->deadline_ms = GetTickCount64() + ZAN_PIPE_TIMEOUT_MS;
  InterlockedExchangePointer((PVOID volatile*)&g_active_stdin_w, h_stdin_w);
  InterlockedExchangePointer((PVOID volatile*)&g_active_proc, pi.hProcess);
  return (int64_t)(intptr_t)p;
}

// Graceful cancel: sends "CANCEL\n" over stdin so the Go engine aborts cleanly
// during extraction (and finishes atomic commit safely if already activating).
void zan_pipe_cancel(void) {
  HANDLE h_in = (HANDLE)InterlockedCompareExchangePointer(
      (PVOID volatile*)&g_active_stdin_w, NULL, NULL);
  if (h_in) {
    DWORD written = 0;
    const char msg[] = "CANCEL\n";
    WriteFile(h_in, msg, (DWORD)(sizeof(msg) - 1), &written, NULL);
  }
}

int32_t zan_pipe_read_line(int64_t handle, uint8_t* out_buf, int32_t cap) {
  if (!handle || !out_buf || cap <= 0) return -1;
  ZanPipeProc* p = (ZanPipeProc*)(intptr_t)handle;
  int32_t out_n = 0;
  int overflow = 0;
  while (1) {
    if (p->buf_pos < p->buf_len) {
      char c = p->buf[p->buf_pos++];
      if (c == '\n') {
        if (overflow) return -2;
        while (out_n > 0 && out_buf[out_n - 1] == '\r') out_n--;
        return out_n;
      }
      if (out_n < cap) {
        out_buf[out_n++] = (uint8_t)c;
      } else {
        overflow = 1;
      }
      continue;
    }
    if (p->eof) {
      if (overflow) return -2;
      return out_n > 0 ? out_n : -1;
    }
    // Non-blocking readiness poll honoring overall deadline so a silent wedged
    // child never blocks ReadFile forever.
    while (1) {
      DWORD avail = 0;
      if (!PeekNamedPipe(p->h_read, NULL, 0, NULL, &avail, NULL)) {
        p->eof = 1;
        if (overflow) return -2;
        return out_n > 0 ? out_n : -1;
      }
      if (avail > 0) break;
      if (GetTickCount64() >= p->deadline_ms) {
        if (p->h_proc) TerminateProcess(p->h_proc, 124);
        p->eof = 1;
        return -1;
      }
      if (p->h_proc && WaitForSingleObject(p->h_proc, 0) == WAIT_OBJECT_0) {
        // Process exited; re-peek once to drain any remaining buffered bytes.
        if (!PeekNamedPipe(p->h_read, NULL, 0, NULL, &avail, NULL) || avail == 0) {
          p->eof = 1;
          if (overflow) return -2;
          return out_n > 0 ? out_n : -1;
        }
        break;
      }
      Sleep(15);
    }
    DWORD got = 0;
    BOOL ok = ReadFile(p->h_read, p->buf, (DWORD)sizeof(p->buf), &got, NULL);
    if (!ok || got == 0) {
      p->eof = 1;
      if (overflow) return -2;
      return out_n > 0 ? out_n : -1;
    }
    p->buf_len = (int)got;
    p->buf_pos = 0;
  }
}

int32_t zan_pipe_finish(int64_t handle) {
  if (!handle) return -1;
  ZanPipeProc* p = (ZanPipeProc*)(intptr_t)handle;
  InterlockedCompareExchangePointer((PVOID volatile*)&g_active_stdin_w, NULL, p->h_stdin_w);
  if (p->h_stdin_w) CloseHandle(p->h_stdin_w);
  if (p->h_read) CloseHandle(p->h_read);
  DWORD code = 1;
  if (p->h_proc) {
    ULONGLONG now = GetTickCount64();
    DWORD wait_ms = now < p->deadline_ms ? (DWORD)(p->deadline_ms - now) : 0;
    DWORD wait_res = WaitForSingleObject(p->h_proc, wait_ms);
    if (wait_res != WAIT_OBJECT_0) {
      TerminateProcess(p->h_proc, 124);
      WaitForSingleObject(p->h_proc, 5000);
      code = 124;
    } else if (!GetExitCodeProcess(p->h_proc, &code)) {
      code = 1;
    }
    InterlockedCompareExchangePointer((PVOID volatile*)&g_active_proc, NULL, p->h_proc);
    CloseHandle(p->h_proc);
  }
  free(p);
  return (int32_t)code;
}

static HANDLE g_pending_launch_proc = NULL;
static wchar_t* g_pending_launch_exe = NULL;

static void clear_pending_launch(void) {
  if (g_pending_launch_proc) {
    CloseHandle(g_pending_launch_proc);
    g_pending_launch_proc = NULL;
  }
  free(g_pending_launch_exe);
  g_pending_launch_exe = NULL;
}

void zan_launch_reset_pending(void) {
  clear_pending_launch();
}

static size_t env_entry_name_len(const wchar_t* entry) {
  // Windows per-drive hidden variables begin with '=' (e.g. "=C:=C:\\"); start
  // searching for the name/value separator after index 0.
  for (size_t i = 1; entry[i] != L'\0'; ++i) {
    if (entry[i] == L'=') return i;
  }
  return wcslen(entry);
}

static int cmp_env_name_ci(const wchar_t* a, size_t a_len, const wchar_t* b, size_t b_len) {
  // Match Win32 environment block uppercase ordinal sorting ('Z' < '_'),
  // NOT CRT _wcsnicmp lowercase sorting ('_' < 'z').
  int ord = CompareStringOrdinal(a, (int)a_len, b, (int)b_len, TRUE);
  if (ord == CSTR_LESS_THAN) return -1;
  if (ord == CSTR_GREATER_THAN) return 1;
  return 0;
}

// copy_env_block copies the sorted environment block base, with
// ZAN_LAUNCHER_STRICT_CURRENT=1 put in its sorted place when strict.
static wchar_t* copy_env_block(const wchar_t* base, int strict) {
  const wchar_t* key = L"ZAN_LAUNCHER_STRICT_CURRENT";
  const size_t key_len = wcslen(key);
  const wchar_t* inject = L"ZAN_LAUNCHER_STRICT_CURRENT=1";
  const size_t inject_len = wcslen(inject);

  size_t total = inject_len + 1 + 1;
  for (const wchar_t* p = base; *p; p += wcslen(p) + 1) {
    size_t n = wcslen(p);
    size_t name_len = env_entry_name_len(p);
    if (strict && cmp_env_name_ci(p, name_len, key, key_len) == 0) continue;
    total += n + 1;
  }
  wchar_t* out = (wchar_t*)malloc(total * sizeof(wchar_t));
  if (!out) return NULL;
  size_t pos = 0;
  int inserted = !strict;
  for (const wchar_t* p = base; *p; p += wcslen(p) + 1) {
    size_t n = wcslen(p);
    size_t name_len = env_entry_name_len(p);
    int cmp = strict ? cmp_env_name_ci(p, name_len, key, key_len) : -1;
    if (strict && cmp == 0) continue;
    if (!inserted && cmp > 0) {
      memcpy(out + pos, inject, (inject_len + 1) * sizeof(wchar_t));
      pos += inject_len + 1;
      inserted = 1;
    }
    memcpy(out + pos, p, (n + 1) * sizeof(wchar_t));
    pos += n + 1;
  }
  if (!inserted) {
    memcpy(out + pos, inject, (inject_len + 1) * sizeof(wchar_t));
    pos += inject_len + 1;
  }
  out[pos] = L'\0';
  return out;
}

static wchar_t* build_env_with_strict_current(void) {
  wchar_t* base = GetEnvironmentStringsW();
  if (!base) return NULL;
  wchar_t* out = copy_env_block(base, 1);
  FreeEnvironmentStringsW(base);
  return out;
}

// Fault injection for pipe_bridge_win_test.c only: each bit makes one step of
// the de-elevated launch fail as the system could, to hold the fail-closed paths.
enum {
  ZAN_FAULT_NONE = 0,
  ZAN_FAULT_SELF_QUERY = 1,
  ZAN_FAULT_SHELL_QUERY = 2,
  ZAN_FAULT_MEDIUM_SID = 4,
  ZAN_FAULT_SET_INTEGRITY = 8,
  ZAN_FAULT_VERIFY = 16,
  ZAN_FAULT_SHELL_SPAWN = 32,
  ZAN_FAULT_SHELL_OTHER_USER = 64,
};
static int g_launch_fault = ZAN_FAULT_NONE;
void zan_launch_fault_for_test(int fault) { g_launch_fault = fault; }

// token_elevation: 0 a standard token, 1 elevated, -1 unknown (the query failed).
static int token_elevation(HANDLE token, int fault) {
  TOKEN_ELEVATION e;
  DWORD n = 0;
  if ((g_launch_fault & fault) || !GetTokenInformation(token, TokenElevation, &e, sizeof(e), &n)) return -1;
  return e.TokenIsElevated ? 1 : 0;
}

// self_may_spawn_directly: only a process known not to be elevated starts the
// launcher with its own token; an unknown one is treated as elevated.
static int self_may_spawn_directly(void) {
  HANDLE t = NULL;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return 0;
  int elevation = token_elevation(t, ZAN_FAULT_SELF_QUERY);
  CloseHandle(t);
  return elevation == 0;
}

// token_runs_as_user checks the token a launch is about to use: no enabled
// Administrators group and integrity at medium or below. Anything unreadable fails it.
static int token_runs_as_user(HANDLE token) {
  if (g_launch_fault & ZAN_FAULT_VERIFY) return 0;
  DWORD n = 0;
  GetTokenInformation(token, TokenGroups, NULL, 0, &n);
  if (n == 0) return 0;
  TOKEN_GROUPS* groups = (TOKEN_GROUPS*)malloc(n);
  if (!groups) return 0;
  int ok = GetTokenInformation(token, TokenGroups, groups, n, &n);
  SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
  PSID admins = NULL;
  if (ok && AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins)) {
    for (DWORD i = 0; i < groups->GroupCount; ++i) {
      if ((groups->Groups[i].Attributes & SE_GROUP_ENABLED) && EqualSid(groups->Groups[i].Sid, admins)) ok = 0;
    }
    FreeSid(admins);
  } else {
    ok = 0;
  }
  free(groups);
  if (!ok) return 0;
  BYTE label_buf[128];
  TOKEN_MANDATORY_LABEL* label = (TOKEN_MANDATORY_LABEL*)label_buf;
  if (!GetTokenInformation(token, TokenIntegrityLevel, label, sizeof(label_buf), &n)) return 0;
  PUCHAR count = GetSidSubAuthorityCount(label->Label.Sid);
  if (!count || *count == 0) return 0;
  DWORD rid = *GetSidSubAuthority(label->Label.Sid, (DWORD)(*count - 1));
  return rid <= SECURITY_MANDATORY_MEDIUM_RID;
}

// The interactive desktop user's own token, taken from the shell (Explorer),
// or NULL when there is no shell, it runs elevated, or that cannot be told.
static HANDLE desktop_user_token(void) {
  HWND shell = GetShellWindow();
  DWORD pid = 0;
  if (!shell || !GetWindowThreadProcessId(shell, &pid) || !pid) return NULL;
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!proc) return NULL;
  HANDLE tok = NULL;
  BOOL ok = OpenProcessToken(proc, TOKEN_DUPLICATE | TOKEN_QUERY, &tok);
  CloseHandle(proc);
  if (!ok) return NULL;
  HANDLE primary = NULL;
  if (token_elevation(tok, ZAN_FAULT_SHELL_QUERY) == 0 &&
      !DuplicateTokenEx(tok, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                        NULL, SecurityImpersonation, TokenPrimary, &primary)) {
    primary = NULL;
  }
  CloseHandle(tok);
  if (primary && !token_runs_as_user(primary)) {
    CloseHandle(primary);
    primary = NULL;
  }
  return primary;
}

// This process's token as a standard user: Administrators deny-only, no admin
// privileges, medium integrity; NULL if any step of that fails.
static HANDLE standard_user_token(void) {
  SAFER_LEVEL_HANDLE level = NULL;
  if (!SaferCreateLevel(SAFER_SCOPEID_USER, SAFER_LEVELID_NORMALUSER, SAFER_LEVEL_OPEN, &level, NULL)) return NULL;
  HANDLE tok = NULL;
  BOOL ok = SaferComputeTokenFromLevel(level, NULL, &tok, 0, NULL);
  SaferCloseLevel(level);
  if (!ok || !tok) return NULL;
  SID_IDENTIFIER_AUTHORITY mandatory = SECURITY_MANDATORY_LABEL_AUTHORITY;
  PSID medium = NULL;
  if ((g_launch_fault & ZAN_FAULT_MEDIUM_SID) ||
      !AllocateAndInitializeSid(&mandatory, 1, SECURITY_MANDATORY_MEDIUM_RID, 0, 0, 0, 0, 0, 0, 0, &medium)) {
    CloseHandle(tok);
    return NULL;
  }
  TOKEN_MANDATORY_LABEL label;
  label.Label.Attributes = SE_GROUP_INTEGRITY;
  label.Label.Sid = medium;
  ok = !(g_launch_fault & ZAN_FAULT_SET_INTEGRITY) &&
       SetTokenInformation(tok, TokenIntegrityLevel, &label, sizeof(label) + GetLengthSid(medium));
  FreeSid(medium);
  if (!ok || !token_runs_as_user(tok)) {
    CloseHandle(tok);
    return NULL;
  }
  return tok;
}

static wchar_t* dup_wide(const wchar_t* s) {
  size_t n = wcslen(s) + 1;
  wchar_t* out = (wchar_t*)malloc(n * sizeof(wchar_t));
  if (out) memcpy(out, s, n * sizeof(wchar_t));
  return out;
}

static int token_same_user_as_self(HANDLE tok) {
  if (g_launch_fault & ZAN_FAULT_SHELL_OTHER_USER) return 0;
  HANDLE self = NULL;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &self)) return 0;
  DWORD n1 = 0, n2 = 0;
  GetTokenInformation(tok, TokenUser, NULL, 0, &n1);
  GetTokenInformation(self, TokenUser, NULL, 0, &n2);
  if (n1 == 0 || n2 == 0) {
    CloseHandle(self);
    return 0;
  }
  TOKEN_USER* u1 = (TOKEN_USER*)malloc(n1);
  TOKEN_USER* u2 = (TOKEN_USER*)malloc(n2);
  int same = 0;
  if (u1 && u2 &&
      GetTokenInformation(tok, TokenUser, u1, n1, &n1) &&
      GetTokenInformation(self, TokenUser, u2, n2, &n2) &&
      EqualSid(u1->User.Sid, u2->User.Sid)) {
    same = 1;
  }
  free(u1);
  free(u2);
  CloseHandle(self);
  return same;
}

// spawn_as_user starts the browser launcher with the user's rights. A process
// not known to be unelevated (the per-machine Setup always is elevated) never
// starts it with its own token: it uses the desktop user's token with that
// user's environment, or, when there is none (or using it fails for the SAME
// user SID), a standard-user copy of its own. When the desktop user belongs to
// a different account and starting with their token fails, fail closed instead
// of launching into the UAC-approving admin's profile. Each launch receives a
// fresh writable lpCommandLine buffer.
static BOOL spawn_as_user(const wchar_t* exe, const wchar_t* cmdline, int strict, const wchar_t* dir, PROCESS_INFORMATION* pi) {
  STARTUPINFOW si;
  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  if (self_may_spawn_directly()) {
    wchar_t* env = strict ? build_env_with_strict_current() : NULL;
    wchar_t* cmd = dup_wide(cmdline);
    BOOL ok = cmd && (!strict || env) &&
              CreateProcessW(exe, cmd, NULL, NULL, FALSE, env ? CREATE_UNICODE_ENVIRONMENT : 0, env, dir, &si, pi);
    free(cmd);
    free(env);
    return ok;
  }
  HANDLE tok = desktop_user_token();
  if (!tok && !(g_launch_fault & ZAN_FAULT_SHELL_QUERY) &&
      (g_launch_fault & (ZAN_FAULT_SHELL_SPAWN | ZAN_FAULT_SHELL_OTHER_USER))) {
    // Headless test runners without Explorer: synthesize a valid standard token
    // so shell-token-present fallback and cross-account fail-closed paths run.
    tok = standard_user_token();
  }
  if (tok) {
    // The desktop user may not be the account that approved UAC: their own
    // environment (LOCALAPPDATA, profile), not this elevated process's.
    void* user_env = NULL;
    wchar_t* env = NULL;
    if (CreateEnvironmentBlock(&user_env, tok, FALSE)) {
      env = copy_env_block((const wchar_t*)user_env, strict);
      DestroyEnvironmentBlock(user_env);
    }
    wchar_t* cmd = dup_wide(cmdline);
    BOOL ok = cmd && env && !(g_launch_fault & ZAN_FAULT_SHELL_SPAWN) &&
              CreateProcessWithTokenW(tok, 0, exe, cmd, CREATE_UNICODE_ENVIRONMENT, env, dir, &si, pi);
    free(cmd);
    free(env);
    if (ok) {
      CloseHandle(tok);
      return TRUE;
    }
    int same_user = token_same_user_as_self(tok);
    CloseHandle(tok);
    if (!same_user) return FALSE;
  }
  tok = standard_user_token();
  if (!tok) return FALSE;
  wchar_t* env = strict ? build_env_with_strict_current() : NULL;
  wchar_t* cmd = dup_wide(cmdline);
  BOOL ok = cmd && (!strict || env) &&
            CreateProcessAsUserW(tok, exe, cmd, NULL, NULL, FALSE, env ? CREATE_UNICODE_ENVIRONMENT : 0, env, dir, &si, pi);
  free(cmd);
  free(env);
  CloseHandle(tok);
  return ok;
}

static int32_t wait_and_decode_win_proc(HANDLE h_proc, DWORD timeout_ms, int* still_running) {
  *still_running = 0;
  DWORD wait_res = WaitForSingleObject(h_proc, timeout_ms);
  if (wait_res == WAIT_OBJECT_0) {
    DWORD code = 1;
    if (!GetExitCodeProcess(h_proc, &code)) return ZAN_LAUNCH_ERR_WAIT;
    if (code == 0) return ZAN_LAUNCH_OK;
    if (code > 0x7FFFFFFFu) return ZAN_LAUNCH_ERR_CRASH;
    return (int32_t)code;
  }
  if (wait_res == WAIT_TIMEOUT) {
    *still_running = 1;
    return ZAN_LAUNCH_ERR_TIMEOUT;
  }
  return ZAN_LAUNCH_ERR_WAIT;
}

int32_t zan_launch_exe_wait(const char* exe_utf8, int exe_len,
                            const char* dir_utf8, int dir_len,
                            int32_t timeout_ms, int strict_current) {
  if (!exe_utf8 || exe_len <= 0 || dir_len < 0 || timeout_ms < 0) {
    return ZAN_LAUNCH_ERR_SPAWN;
  }
  if (has_embedded_nul(exe_utf8, exe_len)) return ZAN_LAUNCH_ERR_SPAWN;
  if (dir_len > 0 && (!dir_utf8 || has_embedded_nul(dir_utf8, dir_len))) {
    return ZAN_LAUNCH_ERR_SPAWN;
  }

  wchar_t* w_exe = utf8_to_wide_n(exe_utf8, exe_len);
  wchar_t* w_dir = (dir_utf8 && dir_len > 0) ? utf8_to_wide_n(dir_utf8, dir_len) : NULL;
  if (!w_exe || !w_exe[0] || (dir_utf8 && dir_len > 0 && !w_dir)) {
    free(w_exe);
    free(w_dir);
    return ZAN_LAUNCH_ERR_SPAWN;
  }

  // If a previous launch of this same executable timed out, deliver its final
  // exit status (whether 0 or an error like 126/127) if it already completed,
  // or continue awaiting it if still running — never spawn a duplicate launcher.
  if (g_pending_launch_proc) {
    if (g_pending_launch_exe && _wcsicmp(g_pending_launch_exe, w_exe) == 0) {
      int still_running = 0;
      int32_t poll_rc = wait_and_decode_win_proc(g_pending_launch_proc, 0, &still_running);
      if (!still_running) {
        clear_pending_launch();
        free(w_exe);
        free(w_dir);
        return poll_rc;
      }
      int32_t wait_rc = wait_and_decode_win_proc(
          g_pending_launch_proc, (DWORD)timeout_ms, &still_running);
      if (!still_running) clear_pending_launch();
      free(w_exe);
      free(w_dir);
      return wait_rc;
    }
    clear_pending_launch();
  }

  // Always pass a properly quoted writable lpCommandLine so argv[0] preserves
  // spaces in install paths and ZanLauncher's SplitWindowsCommandLine never
  // splits the path into a stray URL argument.
  size_t need = measure_quoted_w(w_exe) + 1;
  if (need > ZAN_MAX_CMDLINE_CHARS) {
    free(w_exe);
    free(w_dir);
    return ZAN_LAUNCH_ERR_SPAWN;
  }
  wchar_t* cmdline = (wchar_t*)calloc(need, sizeof(wchar_t));
  if (!cmdline) {
    free(w_exe);
    free(w_dir);
    return ZAN_LAUNCH_ERR_SPAWN;
  }
  size_t pos = 0;
  if (!append_quoted_w(cmdline, need, &pos, w_exe)) {
    free(cmdline);
    free(w_exe);
    free(w_dir);
    return ZAN_LAUNCH_ERR_SPAWN;
  }

  PROCESS_INFORMATION pi;
  memset(&pi, 0, sizeof(pi));
  BOOL ok = spawn_as_user(w_exe, cmdline, strict_current, (w_dir && w_dir[0]) ? w_dir : NULL, &pi);
  free(cmdline);
  free(w_dir);
  if (!ok) {
    free(w_exe);
    return ZAN_LAUNCH_ERR_SPAWN;
  }
  CloseHandle(pi.hThread);

  int still_running = 0;
  int32_t result = wait_and_decode_win_proc(pi.hProcess, (DWORD)timeout_ms, &still_running);
  if (still_running) {
    // Do NOT terminate the launcher on timeout (it may still be cleaning up an
    // old version on slow storage); track its handle so Try Again awaits it
    // instead of spawning a second launcher.
    g_pending_launch_proc = pi.hProcess;
    g_pending_launch_exe = w_exe;
  } else {
    CloseHandle(pi.hProcess);
    free(w_exe);
  }
  return result;
}

int32_t zan_launch_installed(const char* dir_utf8, int dir_len) {
  if (!dir_utf8 || dir_len <= 0 || has_embedded_nul(dir_utf8, dir_len)) {
    return ZAN_LAUNCH_ERR_SPAWN;
  }
  int trimmed = dir_len;
  while (trimmed > 1 && (dir_utf8[trimmed - 1] == '\\' || dir_utf8[trimmed - 1] == '/')) {
    if (trimmed == 3 && dir_utf8[1] == ':') break;
    trimmed--;
  }
  const char* suffix = (trimmed > 0 && (dir_utf8[trimmed - 1] == '\\' || dir_utf8[trimmed - 1] == '/'))
                           ? "ZanLauncher.exe"
                           : "\\ZanLauncher.exe";
  size_t slen = strlen(suffix);
  size_t total = (size_t)trimmed + slen;
  char* exe = (char*)malloc(total + 1);
  if (!exe) return ZAN_LAUNCH_ERR_SPAWN;
  memcpy(exe, dir_utf8, (size_t)trimmed);
  memcpy(exe + trimmed, suffix, slen + 1);
  int32_t rc = zan_launch_exe_wait(exe, (int)total, dir_utf8, trimmed, ZAN_LAUNCH_TIMEOUT_MS, 1);
  free(exe);
  return rc;
}

typedef struct ZanOwnWindow {
  DWORD pid;
  HWND found;
} ZanOwnWindow;

static BOOL CALLBACK find_own_window(HWND h, LPARAM lp) {
  ZanOwnWindow* w = (ZanOwnWindow*)lp;
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  if (pid == w->pid && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) {
    w->found = h;
    return FALSE;
  }
  return TRUE;
}

// zan_window_fit_height gives the installer's window the height its content
// needs (dip_h, in DIPs), keeping its top-left corner and width where they are.
void zan_window_fit_height(double dip_h) {
  if (!(dip_h > 0.0) || dip_h > 4096.0) return;
  ZanOwnWindow w = {GetCurrentProcessId(), NULL};
  EnumWindows(find_own_window, (LPARAM)&w);
  if (!w.found) return;
  RECT r, cr;
  if (!GetWindowRect(w.found, &r) || !GetClientRect(w.found, &cr)) return;
  int chrome_h = (r.bottom - r.top) - (cr.bottom - cr.top);
  if (chrome_h < 0) chrome_h = 0;
  typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
  GetDpiForWindowFn dpi_for = (GetDpiForWindowFn)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
  UINT dpi = dpi_for ? dpi_for(w.found) : 96;
  if (dpi == 0) dpi = 96;
  int h = (int)(dip_h * (double)dpi / 96.0 + 0.5) + chrome_h;
  if (h == r.bottom - r.top) return;
  SetWindowPos(w.found, NULL, 0, 0, r.right - r.left, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// zan_stdin_read reads what the update window's stdin pipe holds now (up to cap
// bytes), waiting for some: > 0 bytes, 0 at its end (or with no stdin at all), -1
// on an error. GUI-subsystem programs get the pipe as their standard input handle.
int32_t zan_stdin_read(uint8_t* out_buf, int32_t cap) {
  if (!out_buf || cap <= 0) return -1;
  HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
  if (h == NULL || h == INVALID_HANDLE_VALUE) return 0;
  DWORD got = 0;
  if (!ReadFile(h, out_buf, (DWORD)cap, &got, NULL)) {
    DWORD e = GetLastError();
    return (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF) ? 0 : -1;
  }
  return (int32_t)got;
}

#else
#if defined(__APPLE__)
#include <dlfcn.h>
#endif
#include <errno.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct ZanPipeProc {
  int read_fd;
  int stdin_w_fd;
  pid_t pid;
  time_t deadline;
  char buf[4096];
  int buf_len;
  int buf_pos;
  int eof;
} ZanPipeProc;

static volatile int g_active_stdin_fd = -1;

static char* copy_cstr_n(const char* s, int len) {
  if (!s || len < 0) len = 0;
  char* out = (char*)malloc((size_t)len + 1);
  if (!out) return NULL;
  if (len > 0) memcpy(out, s, (size_t)len);
  out[len] = '\0';
  return out;
}

int64_t zan_pipe_start(const char* engine_utf8, int engine_len,
                       const char* dir_utf8, int dir_len,
                       int create_desktop, int set_default_browser) {
  char* eng = copy_cstr_n(engine_utf8, engine_len);
  char* dir = copy_cstr_n(dir_utf8, dir_len);
  if (!eng || !dir || !eng[0]) {
    free(eng);
    free(dir);
    return 0;
  }
  char* dir_arg = NULL;
  if (dir[0]) {
    size_t dlen = strlen(dir);
    if (dlen + 7 > ZAN_MAX_CMDLINE_CHARS) {
      free(eng);
      free(dir);
      return 0;
    }
    dir_arg = (char*)malloc(dlen + 7);
    if (!dir_arg) {
      free(eng);
      free(dir);
      return 0;
    }
    memcpy(dir_arg, "--dir=", 6);
    memcpy(dir_arg + 6, dir, dlen + 1);
  }
  int out_fds[2];
  int in_fds[2];
  if (pipe(out_fds) != 0) {
    free(dir_arg);
    free(eng);
    free(dir);
    return 0;
  }
  if (pipe(in_fds) != 0) {
    close(out_fds[0]);
    close(out_fds[1]);
    free(dir_arg);
    free(eng);
    free(dir);
    return 0;
  }
  pid_t pid = fork();
  if (pid < 0) {
    close(out_fds[0]);
    close(out_fds[1]);
    close(in_fds[0]);
    close(in_fds[1]);
    free(dir_arg);
    free(eng);
    free(dir);
    return 0;
  }
  if (pid == 0) {
    close(out_fds[0]);
    close(in_fds[1]);
    dup2(in_fds[0], STDIN_FILENO);
    dup2(out_fds[1], STDOUT_FILENO);
    dup2(out_fds[1], STDERR_FILENO);
    close(in_fds[0]);
    close(out_fds[1]);
    const char* argv[8];
    int argc = 0;
    argv[argc++] = eng;
    argv[argc++] = "--install-pipe";
    if (dir_arg) argv[argc++] = dir_arg;
    if (!create_desktop) argv[argc++] = "--no-desktop";
    if (set_default_browser) argv[argc++] = "--default-browser";
    argv[argc] = NULL;
    execv(eng, (char* const*)argv);
    _exit(127);
  }
  close(out_fds[1]);
  close(in_fds[0]);
  free(dir_arg);
  free(eng);
  free(dir);

  ZanPipeProc* p = (ZanPipeProc*)calloc(1, sizeof(ZanPipeProc));
  if (!p) {
    close(out_fds[0]);
    close(in_fds[1]);
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
    return 0;
  }
  p->read_fd = out_fds[0];
  p->stdin_w_fd = in_fds[1];
  p->pid = pid;
  p->deadline = time(NULL) + (ZAN_PIPE_TIMEOUT_MS / 1000);
  g_active_stdin_fd = in_fds[1];
  return (int64_t)(intptr_t)p;
}

void zan_pipe_cancel(void) {
  int fd = g_active_stdin_fd;
  if (fd >= 0) {
    const char msg[] = "CANCEL\n";
    ssize_t _ignored = write(fd, msg, sizeof(msg) - 1);
    (void)_ignored;
  }
}

int32_t zan_pipe_read_line(int64_t handle, uint8_t* out_buf, int32_t cap) {
  if (!handle || !out_buf || cap <= 0) return -1;
  ZanPipeProc* p = (ZanPipeProc*)(intptr_t)handle;
  int32_t out_n = 0;
  int overflow = 0;
  while (1) {
    if (p->buf_pos < p->buf_len) {
      char c = p->buf[p->buf_pos++];
      if (c == '\n') {
        if (overflow) return -2;
        while (out_n > 0 && out_buf[out_n - 1] == '\r') out_n--;
        return out_n;
      }
      if (out_n < cap) {
        out_buf[out_n++] = (uint8_t)c;
      } else {
        overflow = 1;
      }
      continue;
    }
    if (p->eof) {
      if (overflow) return -2;
      return out_n > 0 ? out_n : -1;
    }
    time_t now = time(NULL);
    if (now >= p->deadline) {
      if (p->pid > 0) kill(p->pid, SIGKILL);
      p->eof = 1;
      return -1;
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(p->read_fd, &rfds);
    struct timeval tv;
    tv.tv_sec = p->deadline - now;
    tv.tv_usec = 0;
    int sel = select(p->read_fd + 1, &rfds, NULL, NULL, &tv);
    if (sel <= 0) {
      if (sel < 0 && errno == EINTR) continue;
      if (p->pid > 0) kill(p->pid, SIGKILL);
      p->eof = 1;
      return -1;
    }
    ssize_t got = read(p->read_fd, p->buf, sizeof(p->buf));
    if (got <= 0) {
      p->eof = 1;
      if (overflow) return -2;
      return out_n > 0 ? out_n : -1;
    }
    p->buf_len = (int)got;
    p->buf_pos = 0;
  }
}

int32_t zan_pipe_finish(int64_t handle) {
  if (!handle) return -1;
  ZanPipeProc* p = (ZanPipeProc*)(intptr_t)handle;
  if (g_active_stdin_fd == p->stdin_w_fd) g_active_stdin_fd = -1;
  if (p->stdin_w_fd >= 0) close(p->stdin_w_fd);
  if (p->read_fd >= 0) close(p->read_fd);
  int status = 0;
  if (p->pid > 0) {
    while (waitpid(p->pid, &status, 0) < 0 && errno == EINTR) {}
  }
  free(p);
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  return 1;
}

// Zan Setup is Windows-only; POSIX builds exist for cross-platform UI/pipe unit
// tests and never launch ZanLauncher.exe.
void zan_launch_reset_pending(void) {}

void zan_window_fit_height(double dip_h) { (void)dip_h; }

int32_t zan_stdin_read(uint8_t* out_buf, int32_t cap) {
  if (!out_buf || cap <= 0) return -1;
  for (;;) {
    ssize_t n = read(STDIN_FILENO, out_buf, (size_t)cap);
    if (n >= 0) return (int32_t)n;
    if (errno != EINTR) return -1;
  }
}

void zan_launch_fault_for_test(int fault) { (void)fault; }

int32_t zan_launch_installed(const char* dir_utf8, int dir_len) {
  (void)dir_utf8;
  (void)dir_len;
  return ZAN_LAUNCH_ERR_SPAWN;
}
#endif

#if !defined(_WIN32)
static const char* zan_getenv_quiet(const char* name) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* val = getenv(name);
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
  return val;
}
#endif

static void zan_copy_locale_ascii(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0u) return;
  size_t pos = 0;
  if (src) {
    while (src[pos] != '\0' && pos + 1u < cap) {
      dst[pos] = src[pos];
      ++pos;
    }
  }
  dst[pos] = '\0';
}

// Detects the OS preferred UI language (or `ZAN_UI_LOCALE` override).
// macOS uses strict POSIX `dlopen(NULL, RTLD_LAZY)` + `dlsym` + paired `dlclose`
// (never non-POSIX `RTLD_DEFAULT`) so `-std=c11 -D_POSIX_C_SOURCE=200809L` stays warning-free.
const char* zan_installer_system_locale(void) {
#if defined(_MSC_VER)
  static __declspec(thread) char g_locale[64];
#else
  static _Thread_local char g_locale[64];
#endif
  g_locale[0] = '\0';

#if defined(_WIN32)
  char env_buf[128];
  DWORD env_n = GetEnvironmentVariableA("ZAN_UI_LOCALE", env_buf,
                                        (DWORD)sizeof(env_buf));
  if (env_n > 0 && env_n < (DWORD)sizeof(env_buf) && env_buf[0] != '\0') {
    zan_copy_locale_ascii(g_locale, sizeof(g_locale), env_buf);
    return g_locale;
  }
#else
  const char* override_tag = zan_getenv_quiet("ZAN_UI_LOCALE");
  if (override_tag && override_tag[0] != '\0') {
    zan_copy_locale_ascii(g_locale, sizeof(g_locale), override_tag);
    return g_locale;
  }
#endif

#if defined(_WIN32)
#if defined(MUI_LANGUAGE_NAME)
  ULONG num_langs = 0;
  WCHAR wide_buf[256];
  ULONG wide_len = (ULONG)(sizeof(wide_buf) / sizeof(wide_buf[0]));
  if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &num_langs, wide_buf,
                                  &wide_len) &&
      num_langs > 0 && wide_buf[0] != L'\0') {
    size_t pos = 0;
    while (wide_buf[pos] != L'\0' && pos + 1u < sizeof(g_locale)) {
      WCHAR wc = wide_buf[pos];
      g_locale[pos] = (wc >= 0x20 && wc < 0x7F) ? (char)wc : '-';
      ++pos;
    }
    g_locale[pos] = '\0';
  } else {
    LANGID langid = GetUserDefaultUILanguage();
    if (PRIMARYLANGID(langid) == LANG_CHINESE) {
      zan_copy_locale_ascii(g_locale, sizeof(g_locale), "zh-Hans");
    }
  }
#else
  LANGID langid = GetUserDefaultUILanguage();
  if (PRIMARYLANGID(langid) == LANG_CHINESE) {
    zan_copy_locale_ascii(g_locale, sizeof(g_locale), "zh-Hans");
  }
#endif
#elif defined(__APPLE__)
  typedef const void* (*cf_copy_langs_fn)(void);
  typedef long (*cf_array_count_fn)(const void*);
  typedef const void* (*cf_array_value_fn)(const void*, long);
  typedef unsigned char (*cf_string_cstr_fn)(const void*, char*, long, uint32_t);
  typedef void (*cf_release_fn)(const void*);

  void* self_handle = dlopen(NULL, RTLD_LAZY);
  if (self_handle) {
    cf_copy_langs_fn copy_langs = NULL;
    cf_array_count_fn arr_count = NULL;
    cf_array_value_fn arr_value = NULL;
    cf_string_cstr_fn str_cstr = NULL;
    cf_release_fn cf_release = NULL;
    void* sym = NULL;

    sym = dlsym(self_handle, "CFLocaleCopyPreferredLanguages");
    memcpy(&copy_langs, &sym, sizeof(copy_langs));
    sym = dlsym(self_handle, "CFArrayGetCount");
    memcpy(&arr_count, &sym, sizeof(arr_count));
    sym = dlsym(self_handle, "CFArrayGetValueAtIndex");
    memcpy(&arr_value, &sym, sizeof(arr_value));
    sym = dlsym(self_handle, "CFStringGetCString");
    memcpy(&str_cstr, &sym, sizeof(str_cstr));
    sym = dlsym(self_handle, "CFRelease");
    memcpy(&cf_release, &sym, sizeof(cf_release));

    if (copy_langs && arr_count && arr_value && str_cstr && cf_release) {
      const void* langs = copy_langs();
      if (langs) {
        if (arr_count(langs) > 0) {
          const void* first = arr_value(langs, 0);
          // kCFStringEncodingUTF8 == 0x08000100u
          if (first &&
              !str_cstr(first, g_locale, (long)sizeof(g_locale), 0x08000100u)) {
            g_locale[0] = '\0';
          }
        }
        cf_release(langs);
      }
    }
    dlclose(self_handle);
  }
#else
  const char* env_tag = zan_getenv_quiet("LC_ALL");
  if (!env_tag || env_tag[0] == '\0') {
    env_tag = zan_getenv_quiet("LC_MESSAGES");
  }
  if (!env_tag || env_tag[0] == '\0') {
    env_tag = zan_getenv_quiet("LANG");
  }
  if (env_tag && env_tag[0] != '\0') {
    zan_copy_locale_ascii(g_locale, sizeof(g_locale), env_tag);
  }
#endif
  return g_locale;
}
