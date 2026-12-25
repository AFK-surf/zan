#!/usr/bin/env python3
"""Regression test for `pion_set_panic_hook` wiring in `zan_invar_bridge.c`:
  - All platforms (ASan/UBSan + non-sanitizer on Linux/macOS; clang on Windows):
    verifies `zan_invar_init()` registers a non-NULL hook before `zan_pion_init()`,
    and verifies lock-free/alloc-free formatting of NULL, oversized (>255 B),
    negative line numbers (including INT32_MIN), and Unix/Windows path redaction.
  - Real Windows (`_WIN32`): spawns a child process with a custom
    `SetUnhandledExceptionFilter`, invokes the registered hook, and asserts the
    filter catches `EXCEPTION_BREAKPOINT` (0x80000003) with the expected redacted
    `g_zan_pion_panic` text and exits 77 (proving it does not fall into UCRT
    `abort()` / `int 0x29` `__fastfail`)."""

import os
import platform
import subprocess
import sys
import tempfile
from pathlib import Path

from cpp_host_harness import cas_check_call, run_capture

ROOT = Path(__file__).resolve().parents[2]
BRIDGE = ROOT / "ui/packages/zan_shell/src/zan_invar_bridge.c"
ABI = ROOT / "engine/overlay/chrome/browser/ui/zan"

PROBE_SRC = r'''
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "zan_invar_abi.h"

typedef void (*probe_panic_hook_fn)(const char* msg, const char* file, int32_t line);
static probe_panic_hook_fn g_hook = 0;
static int g_hook_set_before_init = 0;

void pion_set_panic_hook(probe_panic_hook_fn hook) { g_hook = hook; }
int32_t zan_pion_init(void) {
  g_hook_set_before_init = (g_hook != 0);
  return 1;
}
int32_t zan_pion_attach(const char* k, int32_t c, int32_t l) { (void)k; (void)c; (void)l; return -1; }
int32_t zan_pion_attach_texture(const char* k, int32_t w, int32_t h, double s, int32_t c) {
  (void)k; (void)w; (void)h; (void)s; (void)c; return -1;
}
void* zan_pion_container(int32_t s) { (void)s; return 0; }
void zan_pion_push_snapshot(int32_t s, const char* j) { (void)s; (void)j; }
void zan_pion_invoke_reply(int32_t s, int64_t r, int32_t ok, const char* j) { (void)s; (void)r; (void)ok; (void)j; }
void zan_pion_set_insets(int32_t s, int32_t t, int32_t l) { (void)s; (void)t; (void)l; }
void zan_pion_set_sidebar_corners(int32_t s, int32_t t, int32_t b) { (void)s; (void)t; (void)b; }
void zan_pion_detach(int32_t s) { (void)s; }
void zan_pion_tick(void) {}
void zan_pion_set_host_pump(int32_t a) { (void)a; }
void zan_pion_put_site_icon(const char* k, const char* h, const uint8_t* p, int32_t n) {
  (void)k; (void)h; (void)p; (void)n;
}
void* mb_embed_view(int32_t w) { (void)w; return 0; }
#if defined(_WIN32) || defined(__APPLE__)
void mb_embed_set_unhandled_key_handler(int32_t (*fn)(int32_t, int32_t, int32_t, void*), void* ctx) {
  (void)fn; (void)ctx;
}
void mb_embed_set_flags(int32_t w, int32_t f) { (void)w; (void)f; }
void mb_embed_set_presented_callback(zan_invar_presented_fn fn) { (void)fn; }
uint64_t mb_embed_request_presented(int32_t w) { (void)w; return 0; }
void mb_embed_cancel_presented(int32_t w, uint64_t t) { (void)w; (void)t; }
int32_t mb_embed_present_now(int32_t w) { (void)w; return 0; }
int32_t mb_embed_present_now_ex(int32_t w, uint32_t f) { (void)w; (void)f; return 0; }
int32_t mb_embed_clear_visual(int32_t w) { (void)w; return 0; }
int32_t mb_embed_set_root_cloaked(int32_t w, int32_t c) { (void)w; (void)c; return 0; }
int32_t mb_embed_set_bounds(int32_t w, int32_t x, int32_t y, int32_t ww, int32_t h) {
  (void)w; (void)x; (void)y; (void)ww; (void)h; return 0;
}
#endif
#if defined(_WIN32)
int mb_embed_needs_frame(void) { return 0; }
void* mb_render_device_acquire(uint64_t* g) { (void)g; return 0; }
int mb_render_is_software_fallback(void) { return 0; }
void mb_embed_resize_texture(int32_t w, int32_t pw, int32_t ph, double s) { (void)w; (void)pw; (void)ph; (void)s; }
void mb_embed_set_texture_visible(int32_t w, int32_t v) { (void)w; (void)v; }
void mb_embed_set_texture_ready_callback(void (*fn)(int32_t, int32_t, void*, uint64_t, int32_t, int32_t, uint64_t)) {
  (void)fn;
}
int32_t mb_embed_release_texture_slot(int32_t w, int32_t s, uint64_t g, uint64_t f) {
  (void)w; (void)s; (void)g; (void)f; return 0;
}
void mb_embed_inject_key(int32_t s, int32_t c, int32_t m, int32_t u) { (void)s; (void)c; (void)m; (void)u; }
int32_t mb_embed_inject_vk(int32_t w, uint32_t v, uint32_t l, int32_t u) { (void)w; (void)v; (void)l; (void)u; return 0; }
void mb_embed_inject_text(int32_t s, int32_t k, const uint16_t* u, int32_t n, int32_t a, int32_t b) {
  (void)s; (void)k; (void)u; (void)n; (void)a; (void)b;
}
void mb_embed_inject_focus(int32_t s, int32_t f) { (void)s; (void)f; }
int32_t mb_embed_get_ime_state(int32_t s, int32_t* a, double* x, double* y, double* w, double* h) {
  (void)s; (void)a; (void)x; (void)y; (void)w; (void)h; return 0;
}
int32_t mb_embed_get_ime_action(int32_t w) { (void)w; return 0; }
void mb_embed_inject_pointer(int32_t w, int32_t k, double x, double y, int32_t b) {
  (void)w; (void)k; (void)x; (void)y; (void)b;
}
void mb_embed_inject_wheel(int32_t w, double x, double y, double dx, double dy, int32_t m) {
  (void)w; (void)x; (void)y; (void)dx; (void)dy; (void)m;
}
int32_t mb_embed_get_cursor(int32_t w) { (void)w; return 0; }
void mb_render_set_preferred_adapter_luid(uint32_t lo, int32_t hi) { (void)lo; (void)hi; }
int mb_render_warm_embed_sync(void) { return 0; }
int mb_render_warm_embed_status(void) { return 0; }
int mb_render_warm_embed_wait(void) { return 0; }
void mb_render_warm_embed_discard(void) {}
void mb_embed_set_prepared_callback(zan_invar_prepared_fn fn) { (void)fn; }
uint64_t mb_embed_prepare_show(int32_t w) { (void)w; return 0; }
void mb_embed_cancel_prepare(int32_t w, uint64_t t) { (void)w; (void)t; }
#endif

#include "zan_invar_bridge.c"

static int g_failures = 0;

static void check(int cond, const char* what) {
  if (!cond) {
    fprintf(stderr, "PION_PANIC_HOOK_FAIL: %s\n", what);
    ++g_failures;
  }
}

static void read_static_panic(char out[256]) {
  for (size_t i = 0; i < 256; ++i) {
    out[i] = g_zan_pion_panic[i];
  }
  out[255] = '\0';
}

static void check_format(const char* msg, const char* file, int32_t line,
                         const char* want, const char* label) {
  char buf[256];
  memset(buf, 0x5a, sizeof(buf));
  const size_t n = zan_bridge_format_pion_panic(buf, sizeof(buf), msg, file, line);
  check(n == strlen(buf) && strcmp(buf, want) == 0, label);
#if !defined(_WIN32)
  // On non-Windows, invoking the real hook returns without trapping and updates g_zan_pion_panic.
  g_hook(msg, file, line);
  char static_buf[256];
  read_static_panic(static_buf);
  check(strcmp(static_buf, want) == 0, label);
#endif
}

#if defined(_WIN32)
static LONG WINAPI on_unhandled_exception(EXCEPTION_POINTERS* ep) {
  if (!ep || !ep->ExceptionRecord ||
      ep->ExceptionRecord->ExceptionCode != EXCEPTION_BREAKPOINT) {
    ExitProcess(91);
  }
  char static_buf[256];
  read_static_panic(static_buf);
  const char* expected = "view_ride.pion:2513: index 28 out of bounds (len 28)";
  if (strcmp(static_buf, expected) != 0) {
    fprintf(stderr, "TRAP_MISMATCH: got='%s' want='%s'\n", static_buf, expected);
    ExitProcess(92);
  }
  ExitProcess(77);
}
#endif

int main(int argc, char** argv) {
  const int32_t init_ok = zan_invar_init(ZAN_INVAR_ABI_VERSION);
  check(init_ok == 1, "zan_invar_init succeeded");
  check(g_hook != 0, "pion_set_panic_hook registered non-NULL hook");
  check(g_hook_set_before_init == 1, "pion_set_panic_hook called before zan_pion_init");

#if defined(_WIN32)
  if (argc > 1 && strcmp(argv[1], "--trap-child") == 0) {
    if (g_failures != 0) {
      return 90;
    }
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(on_unhandled_exception);
    g_hook("index 28 out of bounds (len 28)", "C:\\Users\\alice\\view_ride.pion", 2513);
    // Must never return to Pion's abort().
    ExitProcess(88);
  }
#else
  (void)argc;
  (void)argv;
#endif

  check_format("index 28 out of bounds (len 28)",
               "/Users/alice/view_ride.pion", 2513,
               "view_ride.pion:2513: index 28 out of bounds (len 28)",
               "Unix absolute path redacted to basename");
  check_format("index 28 out of bounds (len 28)",
               "C:\\Users\\alice\\view_ride.pion", 2513,
               "view_ride.pion:2513: index 28 out of bounds (len 28)",
               "Windows absolute path redacted to basename");
  check_format("mixed", "/Users/alice\\nested/file.pion", 0,
               "file.pion:0: mixed", "mixed path separators redacted");
  check_format("bare", "entry.pion", 7,
               "entry.pion:7: bare", "bare filename preserved");
  check_format("msg", NULL, 1,
               "<unknown>:1: msg", "NULL file falls back to <unknown>");
  check_format("msg", "", 2,
               "<unknown>:2: msg", "empty file falls back to <unknown>");
  check_format("msg", "/Users/alice/", 3,
               "<unknown>:3: msg", "trailing slash falls back to <unknown>");
  check_format("msg", "C:\\Users\\alice\\", 4,
               "<unknown>:4: msg", "trailing backslash falls back to <unknown>");
  check_format(NULL, "a.pion", 5,
               "a.pion:5: <null>", "NULL msg falls back to <null>");
  check_format("neg", "a.pion", -1,
               "a.pion:-1: neg", "negative line formatted");
  check_format("min", "a.pion", INT32_MIN,
               "a.pion:-2147483648: min", "INT32_MIN line formatted without UB");

  // Oversized message (> 255 bytes): truncated to 255 bytes + NUL terminator.
  char long_msg[400];
  memset(long_msg, 'A', sizeof(long_msg) - 1);
  long_msg[sizeof(long_msg) - 1] = '\0';
  char buf[256];
  const size_t n1 = zan_bridge_format_pion_panic(buf, sizeof(buf), long_msg, "a.pion", 9);
  check(n1 == 255 && buf[255] == '\0' && strncmp(buf, "a.pion:9: AAAA", 14) == 0,
        "oversized msg truncated to 255 bytes + NUL");

  // Oversized basename (> 255 bytes): truncated to 255 bytes + NUL terminator.
  char long_file[400];
  memcpy(long_file, "/Users/alice/", 13);
  memset(long_file + 13, 'f', sizeof(long_file) - 14);
  long_file[sizeof(long_file) - 1] = '\0';
  const size_t n2 = zan_bridge_format_pion_panic(buf, sizeof(buf), "boom", long_file, 10);
  check(n2 == 255 && buf[255] == '\0' && buf[0] == 'f' && buf[254] == 'f',
        "oversized basename truncated to 255 bytes + NUL");

  if (g_failures) {
    fprintf(stderr, "pion_panic_hook_probe: FAIL (%d)\n", g_failures);
    return 1;
  }
  printf("PION_PANIC_HOOK_PROBE_PASS\n");
  return 0;
}
'''


def _build_and_run(cc: str, mode: str, extra_flags: list[str], libs: list[str], td: Path) -> int:
    src = td / "pion_panic_hook_probe.c"
    if not src.exists():
        src.write_text(PROBE_SRC, encoding="utf-8")
    ext = ".exe" if platform.system() == "Windows" else ""
    obj = td / f"probe_{mode}.o"
    out = td / f"probe_{mode}{ext}"
    compile_cmd = [
        cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
        f"-I{ABI}", f"-I{BRIDGE.parent}",
        *extra_flags, "-c", str(src), "-o", str(obj),
    ]
    link_flags = [f for f in extra_flags if f.startswith("-fsanitize=") or f == "-fno-omit-frame-pointer"]
    link_cmd = [cc, *link_flags, str(obj), "-o", str(out), *libs]
    try:
        cas_check_call(compile_cmd, str(obj), work=str(td))
    except subprocess.CalledProcessError as exc:
        print(f"pion_panic_hook_test ({mode}): compile failed (rc={exc.returncode})", file=sys.stderr, flush=True)
        return 1
    link = run_capture(link_cmd, prefix=f"zan_panic_hook_link_{mode}_")
    if link.returncode != 0:
        print(
            f"pion_panic_hook_test ({mode}): link failed (rc={link.returncode})\n{link.stdout}",
            file=sys.stderr,
            flush=True,
        )
        return 1

    run = run_capture([str(out)], prefix=f"zan_panic_hook_{mode}_")
    print(run.stdout, end="", flush=True)
    if run.returncode != 0 or "PION_PANIC_HOOK_PROBE_PASS" not in run.stdout:
        print(f"pion_panic_hook_test ({mode}): failed (rc={run.returncode})", file=sys.stderr, flush=True)
        return 1

    if platform.system() == "Windows":
        child = run_capture([str(out), "--trap-child"], prefix=f"zan_panic_trap_{mode}_")
        if child.stdout:
            print(child.stdout, end="", flush=True)
        if child.returncode != 77:
            print(
                f"pion_panic_hook_test ({mode}): Windows trap child expected exit 77 "
                f"(EXCEPTION_BREAKPOINT caught by SetUnhandledExceptionFilter), "
                f"got rc={child.returncode} (0x{child.returncode & 0xFFFFFFFF:08x})",
                file=sys.stderr,
                flush=True,
            )
            return 1
        print(f"pion_panic_hook_test ({mode}): Windows SetUnhandledExceptionFilter trap PASS (rc=77)", flush=True)
    return 0


def main() -> int:
    cc = os.environ.get("CC", "clang")
    sys_name = platform.system()
    if sys_name == "Darwin":
        libs = ["-lobjc"]
        modes = [
            ("asan", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]),
            ("nosan", []),
        ]
    elif sys_name == "Windows":
        libs = ["-luser32", "-lcomctl32", "-limm32"]
        modes = [("win", ["-D_CRT_SECURE_NO_WARNINGS"])]
    else:
        libs = []
        modes = [
            ("asan", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]),
            ("nosan", []),
        ]

    with tempfile.TemporaryDirectory(prefix="zan_panic_hook_") as td:
        td_path = Path(td)
        for mode, extra_flags in modes:
            rc = _build_and_run(cc, mode, extra_flags, libs, td_path)
            if rc != 0:
                return rc
    print("pion_panic_hook_test: PASS", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
