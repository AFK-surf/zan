#!/usr/bin/env python3
"""Compile production `zan_invar_attach` / `zan_invar_attach_composited` / `zan_invar_detach` (and, where the bridge
has one, the page menu's mouse subclass) from `ui/packages/zan_shell/src/zan_invar_bridge.c` (its Windows branch)
against a Win32 Mock host, verifying:
  1) a Pion attach that fails frees the kind and touches no slot;
  2) a surface attaches into a clean slot, whatever a previous surface left in it (a composed callback, a texture
     callback, a page menu's HWND), and the transparent sidebar keeps its own composed callback;
  3) every kind string copied is freed;
and with a page menu subclass:
  4) the menu's slot keeps its subclassed HWND after attach (the slot is cleaned before it is set, not after);
  5) detaching while the button is still down removes that subclass and releases capture before Pion tears the
     surface down, and no pointer is injected after the subclass is gone;
  6) a subclass that cannot be installed frees the kind, detaches the Pion surface and fails the attach;
without one (Invar embed flags):
  5) detaching a surface that holds capture leaves the release to Invar's `mb_embed_detach` (the bridge calls no
     `ReleaseCapture()`), with the slot already cleared when Pion tears the surface down."""
import os
import pathlib
import subprocess
import sys
import tempfile

from cpp_host_harness import cas_check_call

ROOT = pathlib.Path(__file__).resolve().parents[2]
CC = os.environ.get("CC", "clang")
EXE_EXT = ".exe" if os.name == "nt" else ""
BRIDGE = ROOT / "ui/packages/zan_shell/src/zan_invar_bridge.c"
ABI = ROOT / "engine/overlay/chrome/browser/ui/zan"


def between(src: str, start: str, end: str) -> str:
    i = src.index(start)
    return src[i:src.index(end, i)]


def main() -> int:
    src = BRIDGE.read_text(encoding="utf-8")
    slots = between(src, "#define ZAN_MAX_SURFACES", "// Implemented in Pion")
    copy = between(src, "static char* copy_n_cstr", "ZAN_INVAR_EXPORT int32_t zan_invar_init")
    attach = between(src, "ZAN_INVAR_EXPORT int32_t zan_invar_attach_ex(", "#if defined(_WIN32) && !defined(ZAN_REMOTE)\nZAN_INVAR_EXPORT int32_t zan_invar_attach_texture")
    detach = between(src, "ZAN_INVAR_EXPORT void zan_invar_detach(", "#ifndef ZAN_REMOTE")
    menu = "menu_mouse" in slots
    probe = ("#define PROBE_MENU 1\n" if menu else "") + r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zan_invar_abi.h"

#ifndef _WIN32
#define _WIN32 1
#endif
#define ZAN_INVAR_EXPORT
#define CALLBACK
typedef struct MockWnd* HWND;
typedef unsigned int UINT;
typedef uintptr_t WPARAM, UINT_PTR, DWORD_PTR;
typedef intptr_t LPARAM, LRESULT;
typedef int BOOL;
typedef LRESULT (*SUBCLASSPROC)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
enum { WM_NCDESTROY = 0x82, WM_MOUSEACTIVATE = 0x21, WM_CAPTURECHANGED = 0x215, WM_LBUTTONDOWN = 0x201,
       WM_LBUTTONUP = 0x202, WM_LBUTTONDBLCLK = 0x203, MA_NOACTIVATE = 3 };
#define LOWORD(l) ((uint16_t)((uintptr_t)(l) & 0xffff))
#define HIWORD(l) ((uint16_t)(((uintptr_t)(l) >> 16) & 0xffff))

struct MockWnd { int id; };
static struct MockWnd g_wnd = {1};
static HWND g_capture;
static SUBCLASSPROC g_sub;
static UINT_PTR g_sub_id;
static int g_subclass_fails;
static int32_t g_next_sid = 5;
static char g_log[64][32];
static int g_log_n;
static int g_allocs, g_frees;

static void say(const char* what) { snprintf(g_log[g_log_n++], sizeof g_log[0], "%s", what); }
static int said(const char* what) {
  for (int i = 0; i < g_log_n; ++i) if (!strcmp(g_log[i], what)) return i;
  return -1;
}
static void* probe_malloc(size_t n) { ++g_allocs; return malloc(n); }
static void probe_free(void* p) { if (p) ++g_frees; free(p); }
#define malloc probe_malloc
#define free probe_free

static UINT GetDpiForWindow(HWND h) { (void)h; return 96; }
static HWND SetCapture(HWND h) { HWND was = g_capture; g_capture = h; say("SetCapture"); return was; }
static HWND GetCapture(void) { return g_capture; }
static BOOL ReleaseCapture(void) {
  HWND was = g_capture;
  g_capture = NULL;
  say("ReleaseCapture");
  if (was && g_sub) g_sub(was, WM_CAPTURECHANGED, 0, 0, g_sub_id, 0);
  return 1;
}
static BOOL SetWindowSubclass(HWND h, SUBCLASSPROC f, UINT_PTR id, DWORD_PTR d) {
  (void)h; (void)d;
  if (g_subclass_fails) return 0;
  g_sub = f; g_sub_id = id; say("SetWindowSubclass");
  return 1;
}
static BOOL RemoveWindowSubclass(HWND h, SUBCLASSPROC f, UINT_PTR id) {
  (void)h;
  if (g_sub != f || g_sub_id != id) return 0;
  g_sub = NULL; say("RemoveWindowSubclass");
  return 1;
}
static LRESULT DefSubclassProc(HWND h, UINT m, WPARAM w, LPARAM l) { (void)h; (void)m; (void)w; (void)l; return 0; }
static void mb_embed_inject_pointer(int32_t wid, int32_t kind, double x, double y, int32_t b) {
  (void)wid; (void)x; (void)y; (void)b;
  say(kind == 0 ? "inject down" : kind == 2 ? "inject up" : "inject cancel");
}
static int32_t g_last_flags_wid = 0;
static int32_t g_last_flags = 0;
static void mb_embed_set_flags(int32_t wid, int32_t flags) {
  g_last_flags_wid = wid;
  g_last_flags = flags;
  say("set_flags");
}
typedef int32_t (*zan_mb_unhandled_key_handler_fn)(int32_t wid, int32_t keycode, int32_t mods, void* context);
static void mb_embed_set_unhandled_key_handler(zan_mb_unhandled_key_handler_fn fn, void* context) {
  (void)fn;
  (void)context;
}
static void* mb_embed_view(int32_t wid) { (void)wid; return &g_wnd; }
static int (*g_slot_live)(int32_t sid);
static int32_t zan_pion_attach(const char* kind, int32_t clear_bg, int32_t lease) { (void)kind; (void)clear_bg; (void)lease; say("pion attach"); return g_next_sid; }
static void zan_pion_detach(int32_t sid) {
  say("pion detach");
  if (g_slot_live && g_slot_live(sid)) say("slot live at pion detach");
  // (Invar destroys the surface's HWND: the subclass, if still there, sees its last messages)
  if (g_capture == &g_wnd) { g_capture = NULL; if (g_sub) g_sub(&g_wnd, WM_CAPTURECHANGED, 0, 0, g_sub_id, 0); }
  if (g_sub) g_sub(&g_wnd, WM_NCDESTROY, 0, 0, g_sub_id, 0);
}

''' + slots + copy + attach + detach + r'''

static int slot_live(int32_t sid) {
  return sid > 0 && sid < ZAN_MAX_SURFACES && (g_hosts[sid].active || g_hosts[sid].host_ctx != NULL);
}

static void reset(void) {
  g_slot_live = slot_live;
  g_capture = NULL; g_sub = NULL; g_sub_id = 0; g_subclass_fails = 0; g_next_sid = 5; g_log_n = 0;
  g_last_flags_wid = 0; g_last_flags = 0;
}

static void on_composed(void* ctx, int32_t sid, int32_t composed) { (void)ctx; (void)sid; (void)composed; }
static void on_tex(void* c, int32_t s, int32_t i, void* h, uint64_t g, int32_t w, int32_t ht, uint64_t f) {
  (void)c; (void)s; (void)i; (void)h; (void)g; (void)w; (void)ht; (void)f;
}

int main(void) {
  ZanInvarHostVtable vt = {0};
  vt.struct_size = sizeof vt;
  int32_t sid;

  // 1) Pion cannot attach (none, or a surface past the bridge's slots)
  reset();
  g_next_sid = -1;
  assert(zan_invar_attach("context_menu", 12, 1, &vt, NULL) == -1 && said("SetWindowSubclass") < 0);
  g_next_sid = ZAN_MAX_SURFACES;
  assert(zan_invar_attach("sidebar", 7, 0, &vt, NULL) == -1 && said("SetWindowSubclass") < 0);

  // 2) a clean slot, whatever was left in it
  reset();
  g_hosts[5].on_composed = on_composed;
  g_hosts[5].on_texture_ready = on_tex;
#ifdef PROBE_MENU
  g_hosts[5].menu_hwnd = &g_wnd;
  g_hosts[5].menu_pressed = 1;
#endif
  assert(zan_invar_attach("sidebar", 7, 0, &vt, (void*)1) == 5);
  assert(g_hosts[5].active && g_hosts[5].host_ctx == (void*)1 && !g_hosts[5].on_composed && !g_hosts[5].on_texture_ready);
#ifdef PROBE_MENU
  assert(g_hosts[5].menu_hwnd == NULL && !g_hosts[5].menu_pressed && g_sub == NULL);
#endif
  zan_invar_detach(5);
  assert(!g_hosts[5].active && said("RemoveWindowSubclass") < 0 && said("ReleaseCapture") < 0);
  assert(zan_invar_attach_composited("sidebar", 7, &vt, (void*)2, on_composed) == 5);
  assert(g_hosts[5].active && g_hosts[5].on_composed == on_composed && g_hosts[5].host_ctx == (void*)2);
  zan_invar_detach(5);
  assert(!g_hosts[5].on_composed);

#ifdef PROBE_MENU
  // 4) + 5) press, then detach with the button still down
  reset();
  sid = zan_invar_attach("context_menu", 12, 1, &vt, (void*)3);
  assert(sid == 5 && g_hosts[5].active && g_hosts[5].menu_hwnd == &g_wnd && g_sub);
  assert(g_sub(&g_wnd, WM_MOUSEACTIVATE, 0, 0, g_sub_id, 0) == MA_NOACTIVATE);
  g_sub(&g_wnd, WM_LBUTTONDOWN, 1, 0x00100020, g_sub_id, 0);
  assert(g_capture == &g_wnd && g_hosts[5].menu_pressed);
  g_log_n = 0;
  zan_invar_detach(sid);
  const int removed = said("RemoveWindowSubclass"), released = said("ReleaseCapture"), torn = said("pion detach");
  if (removed < 0 || released < 0 || torn < 0 || removed > torn || released > torn) {
    fprintf(stderr, "FAIL: detach with the button down: subclass removed at %d, capture released at %d, "
            "Pion detached at %d (both must come first)\n", removed, released, torn);
    for (int i = 0; i < g_log_n; ++i) fprintf(stderr, "  %d %s\n", i, g_log[i]);
    return 1;
  }
  assert(g_capture == NULL && g_sub == NULL && said("inject cancel") < 0 && !g_hosts[5].active);

  // 6) the subclass cannot be installed
  reset();
  g_subclass_fails = 1;
  assert(zan_invar_attach("context_menu", 12, 1, &vt, NULL) == -1);
  assert(said("pion detach") > said("pion attach") && !g_hosts[5].active && g_hosts[5].menu_hwnd == NULL);

#else
  // 4) context_menu and attach_ex forward Order #1 embed flags via mb_embed_set_flags (no SetWindowSubclass)
  reset();
  sid = zan_invar_attach("context_menu", 12, 1, &vt, (void*)3);
  assert(sid == 5 && g_hosts[5].active && g_last_flags_wid == 5 &&
         g_last_flags == ZAN_INVAR_EMBED_NON_ACTIVATING && g_sub == NULL);
  // 5) detaching while the surface holds mouse capture: the bridge clears the slot and leaves the capture
  // release to Invar's mb_embed_detach (invar@e1829767), which the mock Pion teardown stands in for
  g_capture = &g_wnd;
  g_log_n = 0;
  zan_invar_detach(sid);
  assert(said("ReleaseCapture") < 0 && said("pion detach") >= 0 && said("slot live at pion detach") < 0 &&
         g_capture == NULL && !g_hosts[5].active);

  reset();
  sid = zan_invar_attach_ex("drag_card", 9, 1,
                            ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH,
                            &vt, NULL);
  assert(sid == 5 && g_hosts[5].active && g_last_flags_wid == 5 &&
         g_last_flags == (ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH));
  zan_invar_detach(sid);
#endif

  // 3) every copied kind freed
  assert(g_allocs == g_frees);
  puts("BRIDGE_SLOT_LIFECYCLE_OK");
  return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="zan_bridge_slot_") as td:
        c = pathlib.Path(td) / "bridge_slot_probe.c"
        exe = pathlib.Path(td) / f"bridge_slot_probe{EXE_EXT}"
        c.write_text(probe, encoding="utf-8")
        cas_check_call([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", f"-I{ABI}", str(c), "-o", str(exe)],
                       exe, work=td)
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    sys.exit(main())
