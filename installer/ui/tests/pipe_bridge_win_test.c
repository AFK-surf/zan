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
  if (argc != 12) {
    fprintf(stderr,
            "usage: %s ok 126 127 ntstatus slow_ok slow_fail env_check work_dir strict_dir cnt1 cnt2\n",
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

  zan_launch_reset_pending();
  printf("WIN_PIPE_BRIDGE_LAUNCH_MATRIX_PASS\n");
  return 0;
}
#else
int main(void) { return 0; }
#endif
