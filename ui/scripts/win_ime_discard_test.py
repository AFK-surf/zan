#!/usr/bin/env python3
"""Offline regression test verifying the Windows `_WIN32` focus-ownership guard in
`zan_bridge_discard_ime` (`ui/packages/zan_shell/src/zan_invar_bridge.c`) against
pinned Invar's `mb_win_ime_can_cancel_composition` (`win_ime.h`)."""

import os
import pathlib
import subprocess
import sys
import tempfile

from cpp_host_harness import cas_build, exe_name


def main() -> int:
    root = pathlib.Path(__file__).resolve().parents[2]
    bridge_c = root / "ui" / "packages" / "zan_shell" / "src" / "zan_invar_bridge.c"
    win_ime_dir = root / "ui" / "deps" / "invar" / "packages" / "host" / "native"
    src = bridge_c.read_text(encoding="utf-8")
    marker = "void zan_bridge_discard_ime(int32_t surface_id)"
    idx = src.find(marker)
    if idx < 0:
        print(f"FAIL: could not locate `{marker}` in {bridge_c}", file=sys.stderr)
        return 1
    discard_fn = src[idx:]

    harness = r"""
#include <stdint.h>
#include <stdio.h>
#include "win_ime.h"

#undef __APPLE__
#ifndef _WIN32
#define _WIN32 1
#endif
#define ZAN_MAX_SURFACES 4
#define NI_COMPOSITIONSTR 1
#define CPS_CANCEL 4

typedef void *HWND;
typedef void *HIMC;

static int g_slots[4];
static int g_shared_imc;
static HWND g_focused_hwnd = NULL;
static int g_cancel_calls = 0;

static struct { int active; } g_hosts[4] = {{0}, {1}, {1}, {0}};

static void *mb_embed_view(int32_t i) {
  return (i > 0 && i < 4) ? (void *)&g_slots[i] : NULL;
}
static HWND GetFocus(void) { return g_focused_hwnd; }
static HIMC ImmGetContext(HWND h) { (void)h; return &g_shared_imc; }
static void ImmNotifyIME(HIMC c, int a, int b, int d) {
  (void)c; (void)a; (void)b; (void)d;
  g_cancel_calls++;
}
static void ImmReleaseContext(HWND h, HIMC c) { (void)h; (void)c; }

#include "discard.inc"

int main(void) {
  // Case 1: surface 1 is focused, surface 2 is unfocused background sharing the thread HIMC.
  g_focused_hwnd = mb_embed_view(1);
  for (int sid = 1; sid <= 2; sid++) {
    g_cancel_calls = 0;
    zan_bridge_discard_ime(sid);
    int want = mb_win_ime_can_cancel_composition(mb_embed_view(sid), g_focused_hwnd);
    if (g_cancel_calls != want) {
      fprintf(stderr, "FAIL: sid=%d focused=1 policy_allows=%d cancel_calls=%d\n",
              sid, want, g_cancel_calls);
      return 1;
    }
  }
  // Case 2: no HWND focused (GetFocus() == NULL) must never cancel.
  g_focused_hwnd = NULL;
  g_cancel_calls = 0;
  zan_bridge_discard_ime(1);
  if (g_cancel_calls != 0) {
    fprintf(stderr, "FAIL: NULL focus still cancelled IME (%d)\n", g_cancel_calls);
    return 2;
  }
  // Case 3: inactive or out-of-range surface IDs must be no-ops.
  g_focused_hwnd = mb_embed_view(3);
  g_cancel_calls = 0;
  zan_bridge_discard_ime(0);
  zan_bridge_discard_ime(3);
  zan_bridge_discard_ime(99);
  if (g_cancel_calls != 0) {
    fprintf(stderr, "FAIL: inactive/out-of-range sid cancelled IME (%d)\n", g_cancel_calls);
    return 3;
  }
  puts("WIN_IME_DISCARD_FOCUS_POLICY_PASS (focused=1, background=0, null_focus=0, inactive=0)");
  return 0;
}
"""
    cc = os.environ.get("CC", "cc")
    with tempfile.TemporaryDirectory(prefix="zan_win_ime_test_") as td:
        td_path = pathlib.Path(td)
        (td_path / "discard.inc").write_text(discard_fn, encoding="utf-8")
        c_file = td_path / "harness.c"
        bin_file = td_path / exe_name("harness")
        c_file.write_text(harness, encoding="utf-8")
        def _capture(cmd):
            p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            return p.returncode, p.stdout or ""
        comp_rc, comp_out, _ = cas_build(
            [cc, "-Wall", "-Wextra", "-Werror", "-U__APPLE__", f"-I{win_ime_dir}", str(c_file), "-o", str(bin_file)],
            bin_file,
            work=td_path,
            run=_capture,
        )
        if comp_rc != 0:
            print(comp_out, file=sys.stderr, end="")
            return comp_rc
        run = subprocess.run([str(bin_file)], capture_output=True, text=True)
        print(run.stdout, end="")
        if run.returncode != 0:
            print(run.stderr, file=sys.stderr, end="")
        return run.returncode


if __name__ == "__main__":
    raise SystemExit(main())
