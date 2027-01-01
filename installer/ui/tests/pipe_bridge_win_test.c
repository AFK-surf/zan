// Native Windows exit-code, NTSTATUS crash, sorted strict-current env block,
// production zan_launch_installed strict-flag, and in-flight timeout-retry
// regression tests for installer/ui/src/pipe_bridge.c.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int32_t zan_launch_exe_wait(const char* exe_utf8, int exe_len,
                                   const char* dir_utf8, int dir_len,
                                   int32_t timeout_ms, int strict_current);
extern int32_t zan_launch_installed(const char* dir_utf8, int dir_len);
extern void zan_launch_reset_pending(void);
extern void zan_launch_fault_for_test(int fault);
extern const char* zan_installer_system_locale(void);

static int count_lines(const char* path) {
  FILE* f = NULL;
  if (fopen_s(&f, path, "rb") != 0 || !f) return 0;
  int lines = 0;
  int c;
  while ((c = fgetc(f)) != EOF) {
    if (c == '\n') lines++;
  }
  fclose(f);
  return lines;
}

int main(int argc, char** argv) {
  if (argc != 13) {
    fprintf(stderr,
            "usage: %s ok 126 127 ntstatus slow_ok slow_fail env_check work_dir strict_dir cnt1 cnt2 admin_probe\n",
            argv[0]);
    return 2;
  }
  const char* exe_ok = argv[1];
  const char* exe_126 = argv[2];
  const char* exe_127 = argv[3];
  const char* exe_nt = argv[4];
  const char* exe_slow_ok = argv[5];
  const char* exe_slow_fail = argv[6];
  const char* exe_env = argv[7];
  const char* dir = argv[8];
  const char* strict_dir = argv[9];
  const char* cnt1 = argv[10];
  const char* cnt2 = argv[11];
  const char* exe_admin = argv[12];
  int dlen = (int)strlen(dir);

  // 1. Invalid inputs & missing binary
  assert(zan_launch_exe_wait("C:\\nonexistent\\zan-missing.exe", 30, dir, dlen, 2000, 0) == -1);
  assert(zan_launch_exe_wait("a\0b", 3, dir, dlen, 2000, 0) == -1);
  assert(zan_launch_exe_wait(exe_ok, (int)strlen(exe_ok), dir, dlen, -1, 0) == -1);
  assert(zan_launch_installed("C:\\nonexistent\\zan-dir\\", 23) == -1);

  // 2. Exit code matrix: 0, 126, 127, NTSTATUS 0xC0000135 -> -4
  assert(zan_launch_exe_wait(exe_ok, (int)strlen(exe_ok), dir, dlen, 5000, 0) == 0);
  assert(zan_launch_exe_wait(exe_126, (int)strlen(exe_126), dir, dlen, 5000, 0) == 126);
  assert(zan_launch_exe_wait(exe_127, (int)strlen(exe_127), dir, dlen, 5000, 0) == 127);
  assert(zan_launch_exe_wait(exe_nt, (int)strlen(exe_nt), dir, dlen, 5000, 0) == -4);

  // 3. Per-child Win32 uppercase-ordinal sorted ZAN_LAUNCHER_STRICT_CURRENT=1 injection
  // via BOTH low-level helper AND production zan_launch_installed.
  // Use _ZAN_UNDERSCORE_PROBE (and NO ZZZ_ variable) to catch CRT lowercase '_' < 'z' bugs:
  // Win32 CompareStringOrdinal(..., TRUE) orders 'Z' (90) BEFORE '_' (95).
  SetEnvironmentVariableA("ZZZ_ZAN_ENV_SORT_PROBE", NULL);
  SetEnvironmentVariableA("_ZAN_UNDERSCORE_PROBE", "1");
  SetEnvironmentVariableA("ZAN_LAUNCHER_STRICT_CURRENT", "0");
  assert(zan_launch_exe_wait(exe_env, (int)strlen(exe_env), dir, dlen, 5000, 0) == 9);
  assert(zan_launch_exe_wait(exe_env, (int)strlen(exe_env), dir, dlen, 5000, 1) == 0);
  assert(zan_launch_installed(strict_dir, (int)strlen(strict_dir)) == 0);
  // Also force the standard-token path (inherits _ZAN_UNDERSCORE_PROBE from parent)
  // so uppercase-ordinal sorting against '_' is always exercised even on desktops with Explorer.
  zan_launch_fault_for_test(2);
  assert(zan_launch_exe_wait(exe_env, (int)strlen(exe_env), dir, dlen, 5000, 0) == 9);
  assert(zan_launch_exe_wait(exe_env, (int)strlen(exe_env), dir, dlen, 5000, 1) == 0);
  zan_launch_fault_for_test(0);
  char parent_val[16] = {0};
  DWORD n = GetEnvironmentVariableA("ZAN_LAUNCHER_STRICT_CURRENT", parent_val, sizeof(parent_val));
  assert(n == 1 && parent_val[0] == '0');

  // 4. Timeout + immediate retry while still running awaits original handle (count=1)
  int32_t r1 = zan_launch_exe_wait(exe_slow_ok, (int)strlen(exe_slow_ok), dir, dlen, 80, 0);
  assert(r1 == -2);
  int32_t r2 = zan_launch_exe_wait(exe_slow_ok, (int)strlen(exe_slow_ok), dir, dlen, 5000, 0);
  assert(r2 == 0);
  assert(count_lines(cnt1) == 1);

  // 5. Same-dir reinstall after timeout: StartInstall calls zan_launch_reset_pending(),
  // so a completed prior launch MUST NOT satisfy the post-reinstall Launch click (count=2 -> 3)
  int32_t r3 = zan_launch_exe_wait(exe_slow_ok, (int)strlen(exe_slow_ok), dir, dlen, 80, 0);
  assert(r3 == -2);
  Sleep(800);  // Prior launcher completes with exit 0 while user is in Options
  zan_launch_reset_pending();
  int32_t r4 = zan_launch_exe_wait(exe_slow_ok, (int)strlen(exe_slow_ok), dir, dlen, 5000, 0);
  assert(r4 == 0);
  assert(count_lines(cnt1) == 3);

  // 6. Delayed failure ALREADY exited before retry: retry surfaces real 126 (count=1)
  // instead of silently respawning; subsequent retry spawns fresh (count=2)
  int32_t f1 = zan_launch_exe_wait(exe_slow_fail, (int)strlen(exe_slow_fail), dir, dlen, 80, 0);
  assert(f1 == -2);
  Sleep(750);  // Process exits 126 BEFORE user clicks Try Again
  int32_t f2 = zan_launch_exe_wait(exe_slow_fail, (int)strlen(exe_slow_fail), dir, dlen, 5000, 0);
  assert(f2 == 126);
  assert(count_lines(cnt2) == 1);
  int32_t f3 = zan_launch_exe_wait(exe_slow_fail, (int)strlen(exe_slow_fail), dir, dlen, 5000, 0);
  assert(f3 == 126);
  assert(count_lines(cnt2) == 2);

  // 7. The launcher never runs as administrator, also from an elevated installer:
  // the probe exits 0 only without admin rights and at medium integrity or below.
  // ZAN_PB_REQUIRE_ELEVATED=1 (the CI runner) asserts the parent really is elevated.
  {
    HANDLE t = NULL;
    TOKEN_ELEVATION e = {0};
    DWORD n = 0;
    int elevated = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t) &&
                   GetTokenInformation(t, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
    if (t) CloseHandle(t);
    char req[8] = {0};
    if (GetEnvironmentVariableA("ZAN_PB_REQUIRE_ELEVATED", req, sizeof(req)) && strcmp(req, "1") == 0) {
      assert(elevated);
    }
    int32_t rc = zan_launch_exe_wait(exe_admin, (int)strlen(exe_admin), dir, dlen, 5000, 0);
    printf("WIN_PIPE_BRIDGE_DEELEVATE parent_elevated=%d child_rc=%d\n", elevated, (int)rc);
    assert(rc == 0);
    assert(zan_launch_exe_wait(exe_admin, (int)strlen(exe_admin), dir, dlen, 5000, 1) == 0);

    // 8. Fail closed. Faults (bits of pipe_bridge.c's ZAN_FAULT_*): 1 own token unreadable,
    // 2 shell token unreadable, 4 medium SID, 8 setting medium integrity, 16 the final token
    // check, 32 starting with the shell token, 64 shell token belongs to another user SID.
    // A launch either runs the probe unelevated (rc 0) or does not start (-1); never 7/8.
    struct { int fault; int expect_if_elevated; int expect_if_not; } cases[] = {
        {1, 0, 0},       // own token unknown: treated as elevated, demoted launch still works
        {2, 0, 0},       // no usable shell token: the standard-user copy
        {32, 0, 0},      // shell launch fails for same user SID: falls back to standard-user copy
        {32 | 64, -1, 0},     // shell launch fails for a different user SID: fail closed, never wrong profile
        {1 | 32 | 64, -1, -1},  // cross-account fail-closed even when parent token is unreadable
        {2 | 4, -1, 0},  // no shell token and no medium SID: nothing elevated starts
        {2 | 8, -1, 0},  // no shell token and integrity not lowered
        {16, -1, 0},     // no token passes the final check
        {1 | 2 | 4, -1, -1},  // also from an unelevated parent whose token cannot be read
        {1 | 16, -1, -1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
      zan_launch_fault_for_test(cases[i].fault);
      int32_t frc = zan_launch_exe_wait(exe_admin, (int)strlen(exe_admin), dir, dlen, 5000, 0);
      printf("WIN_PIPE_BRIDGE_FAULT fault=%d child_rc=%d\n", cases[i].fault, (int)frc);
      assert(frc == (elevated ? cases[i].expect_if_elevated : cases[i].expect_if_not));
    }
    zan_launch_fault_for_test(0);
  }

  zan_launch_reset_pending();

  // 9. OS locale detection + ZAN_UI_LOCALE override
  SetEnvironmentVariableA("ZAN_UI_LOCALE", "zh-Hans-CN");
  assert(strcmp(zan_installer_system_locale(), "zh-Hans-CN") == 0);
  SetEnvironmentVariableA("ZAN_UI_LOCALE", NULL);
  assert(zan_installer_system_locale() != NULL);

  printf("WIN_PIPE_BRIDGE_LAUNCH_MATRIX_PASS\n");
  return 0;
}
#else
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const char* zan_installer_system_locale(void);

int main(void) {
  assert(setenv("ZAN_UI_LOCALE", "zh-Hans-CN", 1) == 0);
  assert(strcmp(zan_installer_system_locale(), "zh-Hans-CN") == 0);
  assert(setenv("ZAN_UI_LOCALE", "en-US", 1) == 0);
  assert(strcmp(zan_installer_system_locale(), "en-US") == 0);
  assert(unsetenv("ZAN_UI_LOCALE") == 0);
  assert(zan_installer_system_locale() != NULL);
  printf("POSIX_PIPE_BRIDGE_LOCALE_PASS\n");
  return 0;
}
#endif
