#!/usr/bin/env python3
"""Offline C++20 regression test for Windows Compact Controls (top-trailing
floating capsule, single-layer caption button reparenting, Win11 Snap Layouts
live re-adjudication, static child-HWND controls strip, and LTR/RTL symmetry).

Compiles and executes six probes under `-std=c++20 -Wall -Wextra -Werror`
(plus ASan/UBSan on POSIX):
  1. Pure `zan_compact_header_policy.h`:
     - `CompactControlsState` 4-state lifecycle & animation completion.
     - `ShouldReserveStaticWinControlsStrip` across native child HWND / Route D
       / right-rail / toolbar / fullscreen / WCO / member guards.
     - Mirrored LTR & RTL pairs for `ComputeCompactControlsLogicalBounds`,
       `ComputeCompactRevealTriggerRect`, and `IsInWin11SnapLayoutsZone`.
     - 0ms instant dismiss into web content (`ShouldHideCompactControlsImmediately`)
       vs Snap Layouts protection, plus `ComputeTopToolbarCaptionHeight`.
  2. Real extracted `BrowserView::ShouldDescendIntoChildForEventHandling`,
     `BrowserFrameViewWin::NonClientHitTest`, and `ZanCompactHoverMonitor`:
     - Leaves the window's existing `WindowTargeter` untouched.
     - Floating capsule only intercepts its top-trailing footprint (never blocks
       top-center web content), passes fade-out clicks straight through, and
       handles LTR/RTL, mixed-DPI exits, 0ms downward dismiss, and Astra R1's
       exact Win11 Snap Layouts keep-open sequence.
  3. Real extracted `EnsureCaptionButtonsParent`, `GetBrowserLayoutParams`,
     `GetCaptionButtonBounds`, `IsZanStaticControlsStripMode`,
     `IsZanCompactTopbarMode`, and `ZanCompactTopbarView` animation lifecycle
     (`SetTargetRevealed` / `OnLayerAnimationEnded` / `FinishAnimation`), plus
     manifest assertions confirming `browser_caption_button_container_win.{h,cc}`
     are unpatched and `zan_compact_topbar_clip.{h,cc}` are retired.
  4. Real extracted `BrowserFrameViewWin::GetZanCompactCaptionBackground` +
     `GetViewWindowCoordinates` for both floating capsule and static strip modes.
  5. Real extracted `ZanCompactTopbarView::UpdateAppearance` / `OnPaint`,
     `PaintZanFrameTheme` (Win/Mac), DWM insets, and non-compact top toolbar
     caption height alignment.
  6. Real extracted `SetWinChildHwndTopObstruction` /
     `HasWinChildHwndTopObstruction` multi-source ref-counting from `zan_hooks.cc`.
"""

import json
import pathlib
import platform
import tempfile

import chromium_test_stubs as stubs
from cpp_host_harness import (
    ZAN_DIR,
    compile_and_run as _compile_and_run,
    cxx_compiler,
    extract_braced as cpp_method,
)
from patch_sources import patch_source

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
BROWSER_VIEW = "chrome/browser/ui/views/frame/browser_view.cc"
FRAME_WIN_CC = "chrome/browser/ui/views/frame/browser_frame_view_win.cc"
FRAME_WIN_H = "chrome/browser/ui/views/frame/browser_frame_view_win.h"


def compile_and_run(compiler: str, src_path: pathlib.Path, exe_path: pathlib.Path) -> str:
    return _compile_and_run(
        src_path.read_text(encoding="utf-8"),
        exe_path.name,
        tmp_dir=exe_path.parent,
        include_overlay=True,
        include_dirs=[ZAN_DIR],
        capture_output=True,
        cxx=compiler,
    ).strip()


def run_policy_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    src = r"""
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
// Simulate Windows headers without NOMINMAX to verify zero min/max macro clashes.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "zan_compact_header_policy.h"
#undef min
#undef max

static int g_checks = 0;
static void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

int main() {
  using namespace zan;

  // 1. Single-controller 4-state lifecycle.
  check(!IsCompactControlsInteractive(CompactControlsState::kHidden) &&
        !IsCompactControlsVisible(CompactControlsState::kHidden),
        "kHidden is neither interactive nor visible");
  check(IsCompactControlsInteractive(CompactControlsState::kRevealing) &&
        IsCompactControlsVisible(CompactControlsState::kRevealing),
        "kRevealing is interactive and visible");
  check(IsCompactControlsInteractive(CompactControlsState::kVisible) &&
        IsCompactControlsVisible(CompactControlsState::kVisible),
        "kVisible is interactive and visible");
  check(!IsCompactControlsInteractive(CompactControlsState::kHiding) &&
        IsCompactControlsVisible(CompactControlsState::kHiding),
        "kHiding is visible for fade-out but non-interactive for click-through");

  check(TransitionCompactControlsState(CompactControlsState::kHidden, true, false) ==
            CompactControlsState::kRevealing,
        "Animated reveal enters kRevealing");
  check(TransitionCompactControlsState(CompactControlsState::kHidden, true, true) ==
            CompactControlsState::kVisible,
        "Immediate reveal jumps straight to kVisible");
  check(TransitionCompactControlsState(CompactControlsState::kVisible, true, false) ==
            CompactControlsState::kVisible,
        "Revealing while already kVisible stays kVisible");
  check(TransitionCompactControlsState(CompactControlsState::kVisible, false, false) ==
            CompactControlsState::kHiding,
        "Animated hide enters kHiding");
  check(TransitionCompactControlsState(CompactControlsState::kRevealing, false, false) ==
            CompactControlsState::kHiding,
        "Mid-flight hide reverses kRevealing into kHiding");
  check(TransitionCompactControlsState(CompactControlsState::kHiding, true, false) ==
            CompactControlsState::kRevealing,
        "Mid-flight reveal reverses kHiding into kRevealing");
  check(TransitionCompactControlsState(CompactControlsState::kVisible, false, true) ==
            CompactControlsState::kHidden,
        "Immediate hide jumps straight to kHidden");
  check(TransitionCompactControlsState(CompactControlsState::kHidden, false, false) ==
            CompactControlsState::kHidden,
        "Hiding while already kHidden stays kHidden");
  check(CompleteCompactControlsAnimation(CompactControlsState::kRevealing) ==
            CompactControlsState::kVisible,
        "Completing kRevealing settles in kVisible");
  check(CompleteCompactControlsAnimation(CompactControlsState::kHiding) ==
            CompactControlsState::kHidden,
        "Completing kHiding settles in kHidden");
  check(CompleteCompactControlsAnimation(CompactControlsState::kVisible) ==
            CompactControlsState::kVisible &&
        CompleteCompactControlsAnimation(CompactControlsState::kHidden) ==
            CompactControlsState::kHidden,
        "Completing settled states is idempotent");

  // 2. Static Windows controls strip reservation for native child HWNDs / Route D.
  check(!ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                             false, false),
        "Normal web page uses floating capsule, not static strip");
  check(ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                            true, false),
        "Legacy child HWND obstruction reserves static strip");
  check(ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                            false, true),
        "Route D member HWND reserves static strip");
  check(!ShouldReserveStaticWinControlsStrip(false, true, false, false, false, false,
                                             true, true),
        "Shell disabled never reserves static strip");
  check(!ShouldReserveStaticWinControlsStrip(true, false, false, false, false, false,
                                             true, true),
        "Horizontal tab strip never reserves static strip");
  check(!ShouldReserveStaticWinControlsStrip(true, true, true, false, false, false,
                                             true, true),
        "Visible top toolbar never reserves static strip");
  check(!ShouldReserveStaticWinControlsStrip(true, true, false, true, false, false,
                                             true, true),
        "Fullscreen never reserves static strip");
  check(!ShouldReserveStaticWinControlsStrip(true, true, false, false, true, false,
                                             true, true),
        "WCO never reserves static strip");
  check(!ShouldReserveStaticWinControlsStrip(true, true, false, false, false, true,
                                             true, true),
        "Route D member browser itself never reserves static strip");

  // 3. Mirrored LTR & RTL floating capsule bounds (1280 DIP window, 138 cap + 36 drag = 174 DIP).
  const CompactHeaderRect ltr_sidebar{0, 0, 240, 800};
  const CompactHeaderRect rtl_sidebar{1040, 0, 240, 800};
  const CompactHeaderRect ltr_logical = ComputeCompactControlsLogicalBounds(
      1280, 1, 32, 138, kZanCompactControlsDragWidthDip, ltr_sidebar, true, false);
  const CompactHeaderRect rtl_logical = ComputeCompactControlsLogicalBounds(
      1280, 1, 32, 138, kZanCompactControlsDragWidthDip, rtl_sidebar, true, true);
  const CompactHeaderRect ltr_visual = MirrorCompactHeaderRect(ltr_logical, 1280, false);
  const CompactHeaderRect rtl_visual = MirrorCompactHeaderRect(rtl_logical, 1280, true);
  check(ltr_logical == (CompactHeaderRect{1106, 1, 174, 32}),
        "LTR logical capsule anchors flush to trailing corner (width 174)");
  check(ltr_visual == (CompactHeaderRect{1106, 1, 174, 32}),
        "LTR visual capsule spans [1106, 1280)");
  check(rtl_logical == (CompactHeaderRect{1106, 1, 174, 32}),
        "RTL logical capsule matches LTR so Views GetMirroredRect places it at top-left");
  check(rtl_visual == (CompactHeaderRect{0, 1, 174, 32}),
        "RTL visual capsule spans [0, 174)");
  // Narrow window clamps capsule width to available space past the leading sidebar.
  const CompactHeaderRect narrow = ComputeCompactControlsLogicalBounds(
      340, 1, 32, 138, kZanCompactControlsDragWidthDip, ltr_sidebar, true, false);
  check(narrow == (CompactHeaderRect{240, 1, 100, 32}),
        "Narrow window clamps capsule width to frame_width - leading_inset");
  // Flyout card narrower than region uses flyout's right edge.
  const CompactHeaderRect flyout_card{4, 4, 232, 792};
  const CompactHeaderRect narrow_flyout = ComputeCompactControlsLogicalBounds(
      340, 1, 32, 138, kZanCompactControlsDragWidthDip, ltr_sidebar, true, false,
      flyout_card);
  check(narrow_flyout == (CompactHeaderRect{236, 1, 104, 32}),
        "Floating sidebar uses flyout card edge when clamping narrow capsule");
  check(ComputeCompactControlsLogicalBounds(0, 1, 32, 138, 36, {}, false, false).IsEmpty(),
        "Zero-width frame yields empty capsule");

  // 4. Top-edge reveal trigger band (capsule + 64 DIP leading pad, 8 DIP tall).
  const CompactHeaderRect ltr_trigger =
      ComputeCompactRevealTriggerRect(ltr_visual, 1, 1280, false);
  const CompactHeaderRect rtl_trigger =
      ComputeCompactRevealTriggerRect(rtl_visual, 1, 1280, true);
  check(ltr_trigger == (CompactHeaderRect{1042, 0, 238, 8}),
        "LTR trigger extends 64 DIP leading from capsule [1042, 1280) at y [0, 8)");
  check(rtl_trigger == (CompactHeaderRect{0, 0, 238, 8}),
        "RTL trigger extends 64 DIP trailing (visually right) [0, 238) at y [0, 8)");

  static_assert(ComputeCompactMouseRevealEdgeY(0) == 0);
  static_assert(ComputeCompactMouseRevealEdgeY(1) == 0);
  static_assert(ComputeCompactMouseRevealEdgeY(8) == 8);
  for (int top : {0, 1, 8}) {
    const int first = top == 8 ? 8 : 0;
    const int last = top == 8 ? 15 : 7;
    const CompactHeaderRect cap{1106, top, 174, 32};
    for (int y = first - 1; y <= last + 1; ++y) {
      check(ShouldRevealCompactHeaderOnMouseHover(1150, y, top, cap, 1280, false, false) ==
                (first <= y && y <= last),
            "Hover reveals only inside top 8 DIP bezel over trigger band");
      check(!ShouldRevealCompactHeaderOnMouseHover(1150, y, top, cap, 1280, false, true),
            "Dragging suppresses hover reveal");
    }
    check(!ShouldRevealCompactHeaderOnMouseHover(600, first, top, cap, 1280, false, false),
          "Top-center outside capsule trigger band does not reveal floating capsule");
    check(ShouldRevealCompactHeaderOnMouseHover(1042, first, top, cap, 1280, false, false),
          "Leading 64 DIP pad reveals floating capsule");
    check(!ShouldRevealCompactHeaderOnMouseHover(1041, first, top, cap, 1280, false, false),
          "1 DIP left of leading pad does not reveal");
  }
  check(!ShouldRevealCompactHeaderOnMouseHover(1150, 1, 1, {1106, 1, 174, 0}, 1280, false, false),
        "Empty capsule never reveals");

  // 5. Fast upward flick exit reveal & outer slop.
  for (int top : {0, 1, 8}) {
    const int edge = top == 8 ? 8 : 0;
    const CompactHeaderRect cap{1106, top, 174, 32};
    check(ShouldRevealCompactHeaderOnMouseExit(1150, edge, top, cap, 1280, false, false, true),
          "Exit at top edge reveals capsule");
    check(ShouldRevealCompactHeaderOnMouseExit(1150, edge - kZanCompactTopExitOuterSlopDip,
                                               top, cap, 1280, false, false, true),
          "Fast upward exit within 2 DIP outer slop reveals capsule");
    check(!ShouldRevealCompactHeaderOnMouseExit(1150, edge - kZanCompactTopExitOuterSlopDip - 1,
                                                top, cap, 1280, false, false, true),
          "Exit beyond 2 DIP outer slop does not reveal");
    check(!ShouldRevealCompactHeaderOnMouseExit(600, edge, top, cap, 1280, false, false, true),
          "Exit over top-center outside trigger does not reveal");
    check(!ShouldRevealCompactHeaderOnMouseExit(1150, edge, top, cap, 1280, false, true, true),
          "Dragging exit never reveals");
    check(!ShouldRevealCompactHeaderOnMouseExit(1150, edge, top, cap, 1280, false, false, false),
          "Inactive window exit never reveals");
  }

  // 6. Keep-open & 0ms instant dismiss into web content.
  const CompactHeaderRect cap{1106, 1, 174, 32};
  const CompactHeaderRect cap_btns{1142, 1, 138, 32};
  check(ShouldKeepCompactHeaderOpen({1150, 16, 1, cap, kZanCompactHideHysteresisDip, false}),
        "Inside revealed capsule keeps open");
  check(ShouldKeepCompactHeaderOpen({1150, 39, 1, cap, kZanCompactHideHysteresisDip, false}),
        "Inside 6 DIP bottom grace band keeps open");
  check(!ShouldKeepCompactHeaderOpen({1150, 40, 1, cap, kZanCompactHideHysteresisDip, false}),
        "Below 6 DIP grace band closes");
  check(!ShouldKeepCompactHeaderOpen({1150, 0, 1, cap, kZanCompactHideHysteresisDip, false}),
        "Above WindowTopY closes");
  check(!ShouldKeepCompactHeaderOpen({1105, 16, 1, cap, kZanCompactHideHysteresisDip, false}),
        "Left of capsule closes");
  check(!ShouldKeepCompactHeaderOpen({1280, 16, 1, cap, kZanCompactHideHysteresisDip, false}),
        "Right of capsule closes");
  check(!ShouldHideCompactControlsImmediately(39, cap, kZanCompactHideHysteresisDip, false),
        "Inside 6 DIP grace band does not immediately hide");
  check(ShouldHideCompactControlsImmediately(40, cap, kZanCompactHideHysteresisDip, false),
        "Dropping below 6 DIP grace band triggers 0ms immediate hide");
  check(!ShouldHideCompactControlsImmediately(60, cap, kZanCompactHideHysteresisDip, true),
        "Snap Layouts zone blocks 0ms immediate hide");

  // 7. Mirrored LTR & RTL Win11 Snap Layouts keep-open zone.
  check(IsInWin11SnapLayoutsZone(true, true, cap_btns, 33, 1100, 120, false),
        "LTR external Win11 Snap Layouts flyout beneath Maximize stays open");
  check(!IsInWin11SnapLayoutsZone(false, true, cap_btns, 33, 1100, 120, false),
        "Snap zone ignored if Maximize was not hovered");
  check(!IsInWin11SnapLayoutsZone(true, false, cap_btns, 33, 1100, 120, false),
        "Cursor over our own browser window is NOT Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 33, 1100, -30, false),
        "Moving upward above window is NEVER Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 33, 600, 120, false),
        "LTR external window far left of caption buttons is NOT Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 33, 1100, 400, false),
        "External window far below Snap Layouts reach is NOT Snap Layouts");
  const CompactHeaderRect rtl_cap_btns{0, 1, 138, 32};
  check(IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 33, 180, 120, true),
        "RTL external Win11 Snap Layouts flyout extending right of top-left Maximize stays open");
  check(IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 33, 378, 120, true),
        "RTL Snap Layouts right edge (+240 DIP) accepted");
  check(!IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 33, 420, 120, true),
        "RTL external window far right of Snap Layouts reach is rejected");
  check(ShouldKeepCompactHeaderOpen({180, 120, 1, rtl_visual, 6, true}),
        "Snap Layouts keep-open flag keeps capsule open in RTL");

  // 8. Watchdog source gating & non-compact top toolbar caption height.
  check(ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kHover) &&
        ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kEmptyPageCaptionHover),
        "Both mouse hover sources enable watchdog");
  check(!ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kKeyboard) &&
        !ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kTouch) &&
        !ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kNone),
        "Keyboard/Touch/None never run mouse exit watchdog");
  check(ComputeTopToolbarCaptionHeight(0, 1, 40) == 39,
        "Restored native top toolbar caption height is 39 DIP");
  check(ComputeTopToolbarCaptionHeight(8, 8, 40) == 40,
        "Maximized native top toolbar caption height is 40 DIP");
  check(ComputeTopToolbarCaptionHeight(0, 1, 0) == 0,
        "Zero toolbar height yields 0");

  std::printf("COMPACT_HEADER_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
"""
    cc_path = tmp_path / "compact_header_policy_probe.cc"
    exe_path = tmp_path / (
        "compact_header_policy_probe.exe"
        if platform.system() == "Windows"
        else "compact_header_policy_probe"
    )
    cc_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, exe_path)
    print(out)
    assert "COMPACT_HEADER_POLICY_PASS" in out


def run_extracted_descent_and_snap_probes(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compile and run REAL `BrowserView::ShouldDescendIntoChildForEventHandling`,
    REAL `BrowserFrameViewWin::NonClientHitTest`, and REAL `ZanCompactHoverMonitor`
    extracted directly from the declared browser_view.cc and browser_frame_view_win.cc patches."""
    js = patch_source(BROWSER_VIEW, FRAME_WIN_CC)

    d_anchor = "  // Keep native caption events"
    d_start = js.index("#if BUILDFLAG(IS_WIN)\n" + d_anchor)
    d_end = js.index("#endif", d_start) + len("#endif")
    descent_cpp = js[d_start:d_end]

    nc_start = js.index("  if (IsZanCompactTopbarMode() && zan_compact_revealed_ &&")
    nc_end = js.index("\n\n  // If the point isn't within our bounds", nc_start)
    stale_start = js.index("  if (zan_compact_hover_monitor_) {",
                           js.index("int BrowserFrameViewWin::NonClientHitTest("))
    stale_cpp = js[stale_start:js.index("  int super_component", stale_start)]
    assert "DismissStaleCaptionHover()" in stale_cpp
    nchit_revealed_cpp = js[nc_start:nc_end]

    fallback = js.index("    return frame_component;", nc_end)
    fallback = js.index("\n  }", fallback) + len("\n  }")
    controls = js.index("  if (!IsZanCompactTopbarMode() || zan_compact_revealed_)", fallback)
    fallback_cpp = js[fallback:js.index("\n  }", controls) + len("\n  }")]

    m_start = js.index("class BrowserFrameViewWin::ZanCompactHoverMonitor")
    m_end = js.index("\n};", m_start) + len("\n};")
    monitor_cpp = js[m_start:m_end].replace(
        "class BrowserFrameViewWin::ZanCompactHoverMonitor",
        "class ZanCompactHoverMonitor",
    )

    hide_delay_def = js[
        js.index("constexpr base::TimeDelta kZanCompactHideDelay"):
        js.index(";", js.index("constexpr base::TimeDelta kZanCompactHideDelay")) + 1
    ]

    probe_src = f"""
{stubs.STD_INCLUDES}
#include <cmath>
#include "zan_compact_header_policy.h"
namespace zan {{ inline constexpr int kZanCompactTopbarHeight = 32; }}

#define BUILDFLAG_IS_WIN 1
#define BUILDFLAG(x) BUILDFLAG_##x
#define FROM_HERE 0
#define HTMINBUTTON 8
#define HTMAXBUTTON 9
#define HTCLOSE 20
#define GA_ROOT 2

using HWND = void*;
struct POINT {{ int x = 0; int y = 0; }};

static POINT g_win32_cursor{{0, 0}};
static HWND g_win32_over_hwnd = nullptr;
static HWND g_win32_self_hwnd = reinterpret_cast<HWND>(0x1000);
static bool g_win32_use_client_coords = false;
static POINT g_win32_client_origin_px{{0, 0}};
static float g_win32_hwnd_scale = 1.0f;

static bool GetCursorPos(POINT* p) {{ *p = g_win32_cursor; return true; }}
static bool ScreenToClient(HWND h, POINT* p) {{
  if (!g_win32_use_client_coords || h != g_win32_self_hwnd) return false;
  p->x -= g_win32_client_origin_px.x;
  p->y -= g_win32_client_origin_px.y;
  return true;
}}
static HWND WindowFromPoint(POINT) {{ return g_win32_over_hwnd; }}
static HWND g_ntp_child = reinterpret_cast<HWND>(0x2000);
static HWND GetAncestor(HWND h, int flag) {{
  return h == g_ntp_child && flag == GA_ROOT ? g_win32_self_hwnd : h;
}}

namespace zan {{
inline bool g_shell_enabled = true;
inline bool IsShellEnabled() {{ return g_shell_enabled; }}
}}  // namespace zan

{stubs.RAW_PTR}

namespace base {{
int g_now_ms = 0;
struct TimeDelta {{
  int ms = 0;
  bool operator>=(TimeDelta o) const {{ return ms >= o.ms; }}
}};
struct TimeTicks {{
  int ms = 0;
  static TimeTicks Now() {{ return {{g_now_ms}}; }}
}};
TimeDelta operator-(TimeTicks a, TimeTicks b) {{ return {{a.ms - b.ms}}; }}
constexpr TimeDelta Milliseconds(int ms) {{ return {{ms}}; }}
template <typename T> T* Unretained(T* p) {{ return p; }}
template <typename Method, typename Obj, typename... Args>
std::function<void()> BindOnce(Method m, Obj* o, Args... args) {{
  return [=]() {{ (o->*m)(args...); }};
}}
template <typename Method, typename Obj, typename... Args>
std::function<void()> BindRepeating(Method m, Obj* o, Args... args) {{
  return [=]() {{ (o->*m)(args...); }};
}}
struct OneShotTimer {{
  bool running = false;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  int delay = 0;
  void Start(int, TimeDelta t, std::function<void()> f) {{ delay = t.ms; running = true; cb = std::move(f); }}
  void Fire() {{
    if (!running) return;
    running = false;
    auto f = std::move(cb);
    if (f) f();
  }}
}};
struct RepeatingTimer {{
  bool running = false;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  void Start(int, TimeDelta, std::function<void()> f) {{ running = true; cb = std::move(f); }}
}};
namespace i18n {{
inline bool g_is_rtl = false;
inline bool IsRTL() {{ return g_is_rtl; }}
}}  // namespace i18n
}}  // namespace base

namespace gfx {{
using NativeWindow = void*;
struct Point {{
  int x_ = 0, y_ = 0;
  Point() = default;
  Point(int x, int y) : x_(x), y_(y) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
}};
struct Size {{
  int w_ = 0, h_ = 0;
  Size() = default;
  Size(int w, int h) : w_(w), h_(h) {{}}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
}};
struct Insets {{
  int top = 0, left = 0, bottom = 0, right = 0;
  static Insets TLBR(int t, int l, int b, int r) {{ return {{t, l, b, r}}; }}
  bool IsEmpty() const {{ return (left + right) == 0 && (top + bottom) == 0; }}
}};
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  int right() const {{ return x_ + w_; }}
  int bottom() const {{ return y_ + h_; }}
  void Inset(const Insets& i) {{
    x_ += i.left;
    y_ += i.top;
    w_ -= (i.left + i.right);
    h_ -= (i.top + i.bottom);
  }}
  void Intersect(const Rect& o) {{
    int nx = std::max(x_, o.x_);
    int ny = std::max(y_, o.y_);
    int nr = std::min(right(), o.right());
    int nb = std::min(bottom(), o.bottom());
    x_ = nx; y_ = ny;
    w_ = std::max(0, nr - nx);
    h_ = std::max(0, nb - ny);
  }}
  bool operator==(const Rect&) const = default;
  bool Contains(const Point& p) const {{
    return w_ > 0 && h_ > 0 && p.x() >= x_ && p.x() < right() && p.y() >= y_ && p.y() < bottom();
  }}
}};
}}  // namespace gfx

static zan::CompactHeaderRect ToCompactRect(const gfx::Rect& r) {{
  return zan::CompactHeaderRect{{r.x(), r.y(), r.width(), r.height()}};
}}

namespace ui {{
enum class EventType {{ kMouseExited, kMouseEntered, kMouseMoved, kMousePressed, kTouchPressed, kTouchMoved, kKeyPressed }};
enum {{ EF_LEFT_MOUSE_BUTTON = 1, EF_RIGHT_MOUSE_BUTTON = 2, EF_MIDDLE_MOUSE_BUTTON = 4 }};
enum {{ VKEY_Y = 89, VKEY_ESCAPE = 27 }};
struct EventTarget {{ virtual ~EventTarget() = default; }};
struct KeyEvent;
struct LocatedEvent;
struct Event {{
  EventType t = EventType::kMouseMoved;
  bool located = false;
  int event_flags = 0;
  int flags() const {{ return event_flags; }}
  EventType type() const {{ return t; }}
  bool IsLocatedEvent() const {{ return located; }}
  const KeyEvent* AsKeyEvent() const;
  const LocatedEvent* AsLocatedEvent() const;
  LocatedEvent* AsLocatedEvent();
}};
struct KeyEvent : Event {{
  int code = 0;
  bool rep = false, alt = false, shift = false, ctrl = false;
  bool is_repeat() const {{ return rep; }}
  int key_code() const {{ return code; }}
  bool IsAltDown() const {{ return alt; }}
  bool IsShiftDown() const {{ return shift; }}
  bool IsControlDown() const {{ return ctrl; }}
}};
struct LocatedEvent : Event {{
  gfx::Point loc;
  LocatedEvent(EventType ty, gfx::Point p) {{ t = ty; located = true; loc = p; }}
  gfx::Point location() const {{ return loc; }}
  gfx::Point root_location() const {{ return loc; }}
}};
const KeyEvent* Event::AsKeyEvent() const {{ return static_cast<const KeyEvent*>(this); }}
const LocatedEvent* Event::AsLocatedEvent() const {{ return static_cast<const LocatedEvent*>(this); }}
LocatedEvent* Event::AsLocatedEvent() {{ return static_cast<LocatedEvent*>(this); }}
struct EventObserver {{
  virtual ~EventObserver() = default;
  virtual void OnEvent(const Event&) = 0;
}};
}}  // namespace ui

namespace display {{
struct Screen {{
  gfx::Point cursor;
  static Screen* Get() {{ static Screen s; return &s; }}
  gfx::Point GetCursorScreenPoint() const {{ return cursor; }}
}};
namespace win {{
struct ScreenWin {{
  gfx::Point ClientToDIPPoint(HWND, const gfx::Point& client_px) const {{
    return gfx::Point(
        static_cast<int>(std::floor(client_px.x() / g_win32_hwnd_scale)),
        static_cast<int>(std::floor(client_px.y() / g_win32_hwnd_scale)));
  }}
}};
static ScreenWin* GetScreenWin() {{ static ScreenWin sw; return &sw; }}
}}  // namespace win
}}  // namespace display

namespace views {{
struct View;
struct Widget {{
  bool button_down = false;
  int hover_refreshes = 0;
  void SynthesizeMouseMoveEvent() {{ ++hover_refreshes; }}
  bool active = true;
  bool IsMouseButtonDown() const {{ return button_down; }}
  bool IsActive() const {{ return active; }}
  bool ShouldPaintAsActive() const {{ return active; }}
  View* root_view = nullptr;
  View* GetRootView() const {{ return root_view; }}
}};
HWND HWNDForWidget(Widget*) {{ return g_win32_self_hwnd; }}
struct EventMonitor {{
  std::vector<ui::EventType> events;
  static std::unique_ptr<EventMonitor> CreateWindowMonitor(
      ui::EventObserver*, gfx::NativeWindow, std::initializer_list<ui::EventType> types) {{
    auto monitor = std::make_unique<EventMonitor>();
    monitor->events = types;
    return monitor;
  }}
}};
struct EventGate {{
  bool enabled = true;
  void SetCanProcessEventsWithinSubtree(bool value) {{ enabled = value; }}
  bool GetCanProcessEventsWithinSubtree() const {{ return enabled; }}
}};
struct CaptionButtons : EventGate {{
  gfx::Rect b{{1142, 1, 138, 32}};  // visual in frame for LTR
  int parent_width = 1280;
  bool vis = true;
  bool GetVisible() const {{ return vis; }}
  gfx::Rect bounds() const {{ return b; }}
  int width() const {{ return b.width(); }}
  gfx::Size GetPreferredSize() const {{ return gfx::Size(b.width(), b.height()); }}
  gfx::Rect GetVisualBounds() const {{
    if (!base::i18n::IsRTL()) return b;
    return gfx::Rect(parent_width - b.right(), b.y(), b.width(), b.height());
  }}
  bool HitTestPoint(const gfx::Point& p) const {{
    return p.x() >= 0 && p.x() < b.width() && p.y() >= 0 && p.y() < b.height();
  }}
  int NonClientHitTest(const gfx::Point& p) const {{
    const int x = base::i18n::IsRTL() ? (b.width() - 1 - p.x()) : p.x();
    return x < 46 ? HTMINBUTTON : (x < 92 ? HTMAXBUTTON : HTCLOSE);
  }}
}};
struct View : EventGate {{
  int view_id = 0;
  bool visible = false;
  gfx::Rect logical_bounds{{0, 0, 1280, 800}};
  int parent_width = 1280;
  std::vector<View*> children;
  bool GetVisible() const {{ return visible; }}
  int width() const {{ return logical_bounds.width(); }}
  gfx::Rect bounds() const {{ return logical_bounds; }}
  gfx::Rect GetLocalBounds() const {{ return gfx::Rect(0, 0, logical_bounds.width(), logical_bounds.height()); }}
  gfx::Rect GetMirroredBounds() const {{
    if (!base::i18n::IsRTL()) return logical_bounds;
    return gfx::Rect(parent_width - logical_bounds.right(), logical_bounds.y(),
                     logical_bounds.width(), logical_bounds.height());
  }}
  View* GetViewByID(int id) {{
    if (view_id == id) return this;
    for (View* c : children) {{
      if (View* r = c->GetViewByID(id)) return r;
    }}
    return nullptr;
  }}
  static void ConvertPointFromScreen(const void*, gfx::Point*) {{}}
  static void ConvertPointFromWidget(const void*, gfx::Point*) {{}}
  static void ConvertPointToTarget(const void*, const CaptionButtons* dst, gfx::Point* p) {{
    const gfx::Rect vis = dst->GetVisualBounds();
    *p = gfx::Point(p->x() - vis.x(), p->y() - vis.y());
  }}
  static gfx::Point ConvertPointToTarget(const void* src, const CaptionButtons* dst, const gfx::Point& p) {{
    gfx::Point out = p;
    ConvertPointToTarget(src, dst, &out);
    return out;
  }}
  static gfx::Point ConvertPointToTarget(const void*, const View* target, const gfx::Point& p) {{
    const gfx::Rect visual = target->GetMirroredBounds();
    return gfx::Point(p.x() - visual.x(), p.y() - visual.y());
  }}
}};
}}  // namespace views

namespace aura {{
class Window;
struct WindowDelegate {{
  virtual ~WindowDelegate() = default;
  virtual bool ShouldDescendIntoChildForEventHandling(Window* child,
                                                      const gfx::Point& location) = 0;
}};
class Window : public ui::EventTarget {{
 public:
  Window* parent_ = nullptr;
  WindowDelegate* delegate_ = nullptr;
  std::vector<Window*> children_;
  gfx::Rect bounds_{{0, 0, 1280, 800}};
  std::optional<gfx::Rect> layer_clip_;
  std::unique_ptr<class WindowTargeter> targeter_;
  Window* parent() const {{ return parent_; }}
  gfx::Rect bounds() const {{ return bounds_; }}
  void AddChild(Window* c) {{ c->parent_ = this; children_.push_back(c); }}
  std::unique_ptr<WindowTargeter> SetEventTargeter(std::unique_ptr<WindowTargeter> t);
  WindowTargeter* targeter() const {{ return targeter_.get(); }}
}};
class WindowTargeter {{
 public:
  virtual ~WindowTargeter() = default;
  void SetInsets(const gfx::Insets& m, const gfx::Insets& t) {{
    mouse_extend_ = m; touch_extend_ = t;
  }}
  virtual bool GetHitTestRects(Window* target, gfx::Rect* mouse, gfx::Rect* touch) const {{
    gfx::Rect b = target->bounds();
    if (mouse) {{
      *mouse = b;
      if (window_ == target) mouse->Inset(mouse_extend_);
      if (target->layer_clip_) mouse->Intersect(*target->layer_clip_);
    }}
    if (touch) {{
      *touch = b;
      if (window_ == target) touch->Inset(touch_extend_);
      if (target->layer_clip_) touch->Intersect(*target->layer_clip_);
    }}
    return true;
  }}
  virtual ui::EventTarget* FindTargetForEvent(ui::EventTarget* root, ui::Event* event) {{
    Window* w = reinterpret_cast<Window*>(root);
    if (!event || !event->IsLocatedEvent()) return root;
    return FindTargetForLocatedEvent(w, event->AsLocatedEvent());
  }}
  bool SubtreeCanAcceptEvent(Window* child, const ui::LocatedEvent& event) const {{
    Window* p = child->parent();
    if (p && p->delegate_ &&
        !p->delegate_->ShouldDescendIntoChildForEventHandling(child, event.location())) {{
      return false;
    }}
    return true;
  }}
  void OnInstalled(Window* w) {{ window_ = w; }}
 protected:
  virtual Window* FindTargetForLocatedEvent(Window* w, ui::LocatedEvent* event) {{
    for (Window* c : w->children_) {{
      if (SubtreeCanAcceptEvent(c, *event) && c->bounds().Contains(event->location())) {{
        return c;
      }}
    }}
    return w;
  }}
 private:
  Window* window_ = nullptr;
  gfx::Insets mouse_extend_;
  gfx::Insets touch_extend_;
}};
std::unique_ptr<WindowTargeter> Window::SetEventTargeter(std::unique_ptr<WindowTargeter> t) {{
  auto old = std::move(targeter_);
  if (old) old->OnInstalled(nullptr);
  targeter_ = std::move(t);
  if (targeter_) targeter_->OnInstalled(this);
  return old;
}}
}}  // namespace aura

{hide_delay_def}

struct BrowserFrameViewWin : public views::View {{
  bool compact_mode = true;
  bool static_strip_mode = false;
  bool zan_compact_revealed_ = true;
  int hide_calls = 0;
  gfx::Rect bar_bounds{{1106, 1, 174, 32}};
  views::CaptionButtons cap_btns_storage;
  views::CaptionButtons* caption_button_container_ = &cap_btns_storage;
  views::Widget widget_storage;
  views::View* zan_compact_topbar_ = nullptr;
  bool empty = false;
  bool immediate = false;

  BrowserFrameViewWin() {{
    logical_bounds = gfx::Rect(0, 0, 1280, 800);
  }}
  bool IsZanCompactTopbarMode() const {{ return compact_mode && !static_strip_mode; }}
  bool IsZanStaticControlsStripMode() const {{ return static_strip_mode; }}
  int WindowTopY() const {{ return bar_bounds.y(); }}
  gfx::Rect GetZanCompactTopbarBounds() const {{ return bar_bounds; }}
  gfx::Rect GetMirroredRect(const gfx::Rect& r) const {{
    if (!base::i18n::IsRTL()) return r;
    return gfx::Rect(width() - r.right(), r.y(), r.width(), r.height());
  }}
  views::Widget* GetWidget() {{ return &widget_storage; }}
  bool IsZanEmptyPage() const {{ return empty; }}
  void SetZanCompactTopbarRevealed(bool r, bool settle = false) {{
    immediate = settle;
    zan_compact_revealed_ = r;
    if (zan_compact_topbar_) {{
      zan_compact_topbar_->SetCanProcessEventsWithinSubtree(r);
      if (r) zan_compact_topbar_->visible = true;
      else if (settle) zan_compact_topbar_->visible = false;
    }}
    if (!r) ++hide_calls;
  }}
}};

constexpr int HTNOWHERE = 0;
constexpr int HTCLIENT = 1;
constexpr int HTCAPTION = 2;
constexpr int HTTOP = 12;
constexpr int HTTOPLEFT = 13;
constexpr int HTTOPRIGHT = 14;
enum class LayoutConstant {{ kTabStripPadding }};

{monitor_cpp}

struct HarnessNativeFrame : public BrowserFrameViewWin {{
  ZanCompactHoverMonitor* zan_compact_hover_monitor_ = nullptr;
  struct Delegate {{ bool CanResize() const {{ return true; }} }};
  Delegate del;
  Delegate* widget_delegate() {{ return &del; }}
  HarnessNativeFrame* browser_widget() {{ return this; }}
  bool maximized = false;
  bool IsMaximized() const {{ return maximized; }}
  const void* parent() const {{ return nullptr; }}
  int GetLayoutConstant(LayoutConstant) const {{ return 4; }}
  int FrameBorderThickness() const {{ return 4; }}
  int GetHTComponentForFrame(const gfx::Point& p, gfx::Insets top_border, int, int, bool can_resize) const {{
    if (can_resize && p.y() < top_border.top) return HTTOP;
    return HTNOWHERE;
  }}
  int EvalNonClientHitTest(const gfx::Point& point, int fallback = HTCLIENT) {{
{stale_cpp}
{nchit_revealed_cpp}
{fallback_cpp}
    return fallback;
  }}
}};

struct HarnessBrowserView : public aura::WindowDelegate {{
  views::Widget* widget_ = nullptr;
  views::View* frame_view_ = nullptr;
  views::Widget* GetWidget() const {{ return widget_; }}
  views::View* GetFrameView() const {{ return frame_view_; }}
  bool ShouldDescendIntoChildForEventHandling(aura::Window* /*child*/,
                                              const gfx::Point& location) override {{
{descent_cpp}
    return true;
  }}
}};

struct CustomInsetsAndRoutingTargeter : public aura::WindowTargeter {{
  aura::Window* custom_page_child = nullptr;
 protected:
  aura::Window* FindTargetForLocatedEvent(aura::Window* w, ui::LocatedEvent* event) override {{
    if (custom_page_child && SubtreeCanAcceptEvent(custom_page_child, *event)) {{
      return custom_page_child;
    }}
    return w;
  }}
}};

static int g_probe_checks = 0;
static void check(bool cond, const char* msg) {{
  ++g_probe_checks;
  if (!cond) {{
    std::fprintf(stderr, "PROBE FAIL: %s\\n", msg);
    std::exit(1);
  }}
}}

int main() {{
  // === Part A: Real BrowserView::ShouldDescendIntoChildForEventHandling + NonClientHitTest ===
  {{
    views::View root_view;
    views::Widget widget;
    widget.root_view = &root_view;

    views::View frame1, frame2;
    views::View capsule1, capsule2;
    capsule1.view_id = zan::kZanCompactHeaderViewId;
    capsule1.logical_bounds = gfx::Rect(1106, 1, 174, 32);
    capsule1.visible = true;
    frame1.children.push_back(&capsule1);

    capsule2.view_id = zan::kZanCompactHeaderViewId;
    capsule2.logical_bounds = gfx::Rect(1106, 1, 174, 32);
    capsule2.visible = true;
    frame2.children.push_back(&capsule2);

    HarnessBrowserView bv;
    bv.widget_ = &widget;
    bv.frame_view_ = &frame1;

    aura::Window content_win, web_child, custom_child;
    content_win.delegate_ = &bv;
    content_win.AddChild(&web_child);
    content_win.AddChild(&custom_child);

    auto orig = std::make_unique<CustomInsetsAndRoutingTargeter>();
    orig->custom_page_child = &custom_child;
    orig->SetInsets(gfx::Insets::TLBR(0, 20, 0, 0), gfx::Insets::TLBR(0, 20, 0, 0));
    auto* orig_raw = orig.get();
    content_win.SetEventTargeter(std::move(orig));
    content_win.layer_clip_ = gfx::Rect(0, 0, 1000, 800);

    // 1. Original targeter pointer & insets are 100% UNTOUCHED.
    check(content_win.targeter() == orig_raw, "Window targeter is never replaced");
    gfx::Rect m, t;
    content_win.targeter()->GetHitTestRects(&content_win, &m, &t);
    check(m.x() == 20 && m.right() == 1000, "Clipped left=20 inset preserved");
    content_win.layer_clip_.reset();
    orig_raw->SetInsets(gfx::Insets::TLBR(0, 20, 0, -20), gfx::Insets::TLBR(0, 20, 0, -20));
    content_win.targeter()->GetHitTestRects(&content_win, &m, &t);
    check(m.x() == 20 && m.right() == 1300, "Equal-width shifted insets preserved");

    // 2. Floating capsule intercepts ONLY its top-trailing footprint [1106, 1280) x [1, 33).
    ui::LocatedEvent hit_drag(ui::EventType::kMousePressed, {{1120, 16}});
    ui::LocatedEvent hit_btn(ui::EventType::kMousePressed, {{1210, 16}});
    ui::LocatedEvent hit_top_center(ui::EventType::kMousePressed, {{600, 16}});
    ui::LocatedEvent hit_below_capsule(ui::EventType::kMousePressed, {{1150, 33}});
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_drag) == &content_win,
          "Revealed capsule drag grip refuses descent into WebContents");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_btn) == &content_win,
          "Revealed capsule buttons refuse descent into WebContents");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_top_center) == &custom_child,
          "Top-center web content is NEVER blocked by floating top-trailing capsule");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_below_capsule) == &custom_child,
          "First row below capsule (y=33) descends directly to page");

    // 3. Fade-out (visible=true, events=false) & hidden (visible=false) pass clicks straight through!
    capsule1.SetCanProcessEventsWithinSubtree(false);
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_btn) == &custom_child,
          "Fade-out click passes straight through to page");
    capsule1.SetCanProcessEventsWithinSubtree(true);
    capsule1.visible = false;
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_btn) == &custom_child,
          "Hidden capsule allows full descent");

    // 4. Frame rebuild switches seamlessly to frame2.
    bv.frame_view_ = &frame2;
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_btn) == &content_win,
          "Frame rebuild routes through new frame2 capsule");

    // 5. RTL mirroring: logical [1106, 1280) mirrors visually to [0, 174).
    base::i18n::g_is_rtl = true;
    ui::LocatedEvent rtl_capsule(ui::EventType::kMousePressed, {{80, 16}});
    ui::LocatedEvent rtl_right_page(ui::EventType::kMousePressed, {{1200, 16}});
    check(content_win.targeter()->FindTargetForEvent(&content_win, &rtl_capsule) == &content_win,
          "RTL visual capsule [0,174) intercepts events");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &rtl_right_page) == &custom_child,
          "RTL trailing-side page is untouched");
    base::i18n::g_is_rtl = false;

    // 6. Disabled Zan shell never blocks descent.
    zan::g_shell_enabled = false;
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_btn) == &custom_child,
          "Disabled Zan shell never blocks event descent");
    zan::g_shell_enabled = true;

    // 7. NonClientHitTest agreement: drag grip -> HTCAPTION, buttons -> HTMIN/MAX/CLOSE,
    //    top resize edge -> HTTOP, fade-out -> passthrough!
    HarnessNativeFrame native;
    native.zan_compact_topbar_ = &capsule2;
    native.SetZanCompactTopbarRevealed(true, true);
    check(native.EvalNonClientHitTest({{1120, 16}}) == HTCAPTION,
          "Capsule drag handle returns HTCAPTION");
    check(native.EvalNonClientHitTest({{1120, 2}}) == HTTOP,
          "Restored top resize border over drag handle returns HTTOP");
    check(native.EvalNonClientHitTest({{1160, 16}}) == HTMINBUTTON &&
          native.EvalNonClientHitTest({{1210, 16}}) == HTMAXBUTTON &&
          native.EvalNonClientHitTest({{1260, 16}}) == HTCLOSE,
          "Capsule caption buttons return HTMIN/HTMAX/HTCLOSE");
    check(native.EvalNonClientHitTest({{1210, 1}}) == HTTOP,
          "Outermost 1 DIP resize edge above Maximize returns HTTOP");
    check(native.EvalNonClientHitTest({{600, 16}}) == HTCLIENT,
          "Top-center outside capsule stays HTCLIENT");
    native.SetZanCompactTopbarRevealed(false, false);
    check(capsule2.GetVisible() && !capsule2.GetCanProcessEventsWithinSubtree(),
          "Fade-out disables subtree events immediately while layer fades");
    check(native.EvalNonClientHitTest({{1120, 16}}, HTNOWHERE) == HTNOWHERE &&
          native.EvalNonClientHitTest({{1210, 16}}, HTNOWHERE) == HTNOWHERE,
          "Fade-out releases NonClientHitTest immediately");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_btn) == &custom_child,
          "Fade-out releases Aura descent immediately");

    // 8. Empty page stale caption hover releases immediately when switching tabs.
    {{
      HarnessNativeFrame frame;
      frame.zan_compact_topbar_ = &capsule2;
      ZanCompactHoverMonitor mon(&frame);
      frame.zan_compact_hover_monitor_ = &mon;
      ui::LocatedEvent click(ui::EventType::kMousePressed, {{1256, 20}});
      auto over_page = [&] {{
        return frame.EvalNonClientHitTest(click.location()) == HTCLIENT &&
               content_win.targeter()->FindTargetForEvent(&content_win, &click) == &custom_child;
      }};
      auto switch_page = [&](int y) {{
        frame.SetZanCompactTopbarRevealed(false, true);
        frame.empty = true;
        display::Screen::Get()->cursor = {{1256, y}};
        mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1256, y}}));
        mon.StartExitPoll();
        check(frame.zan_compact_revealed_ && mon.exit_poll_timer_.IsRunning() &&
              frame.EvalNonClientHitTest(click.location()) == HTCLOSE,
              "Empty caption hover starts with live controls");
        frame.empty = false;
      }};
      switch_page(20);
      check(over_page() && !frame.zan_compact_revealed_ && frame.immediate,
            "Click before first poll releases stale empty-caption reveal");
      switch_page(20);
      mon.CheckCompactExit();
      check(!frame.zan_compact_revealed_ && over_page() && !mon.exit_poll_timer_.IsRunning(),
            "Stationary poll releases stale empty-caption reveal");
      switch_page(7);
      mon.CheckCompactExit();
      check(frame.zan_compact_revealed_ && !over_page(),
            "Top-bezel reveal survives page switch");
    }}

    // 9. Static 32 DIP controls strip hit-testing (real extracted NonClientHitTest):
    //    covers both triggers (Route D member active, legacy HWND obstruction)
    //    x (normal, maximized) x (LTR, RTL).
    {{
      struct StaticCase {{
        const char* name;
        bool legacy_hwnd;
        bool route_d;
      }};
      const StaticCase cases[] = {{
          {{"route_d_member_active", false, true}},
          {{"legacy_hwnd_obstruction", true, false}},
      }};
      for (const auto& tc : cases) {{
        const bool reserved = zan::ShouldReserveStaticWinControlsStrip(
            /*shell_enabled=*/true, /*vertical_tab_strip=*/true,
            /*toolbar_visible=*/false, /*is_fullscreen=*/false,
            /*wco_enabled=*/false, /*is_member_browser=*/false,
            tc.legacy_hwnd, tc.route_d);
        check(reserved, tc.name);
        for (bool maximized : {{false, true}}) {{
          for (bool rtl : {{false, true}}) {{
            base::i18n::g_is_rtl = rtl;
            HarnessNativeFrame sf;
            sf.compact_mode = false;
            sf.static_strip_mode = reserved;
            sf.zan_compact_revealed_ = false;
            sf.maximized = maximized;
            const int top_y = maximized ? 8 : 1;
            sf.bar_bounds = gfx::Rect(0, top_y, 1280, 32);
            sf.cap_btns_storage.b = gfx::Rect(1142, top_y, 138, 32);
            sf.cap_btns_storage.vis = true;

            // Visual x coordinates of caption buttons and blank strip.
            // LTR: min [1142,1188), max [1188,1234), close [1234,1280), blank x=600.
            // RTL: mirrored to [0,138) with close [0,46), max [46,92), min [92,138), blank x=600.
            const int x_min = rtl ? 115 : 1165;
            const int x_max = rtl ? 69 : 1211;
            const int x_close = rtl ? 23 : 1257;
            const int y_mid = top_y + 16;

            // ClientView fallback always returns HTCLIENT (simulating 0-height toolbar).
            check(sf.EvalNonClientHitTest({{x_min, y_mid}}, HTCLIENT) == HTMINBUTTON,
                  "Static strip min button returns HTMINBUTTON");
            check(sf.EvalNonClientHitTest({{x_max, y_mid}}, HTCLIENT) == HTMAXBUTTON,
                  "Static strip max button returns HTMAXBUTTON (Win11 Snap Layouts)");
            check(sf.EvalNonClientHitTest({{x_close, y_mid}}, HTCLIENT) == HTCLOSE,
                  "Static strip close button returns HTCLOSE");
            check(sf.EvalNonClientHitTest({{600, y_mid}}, HTCLIENT) == HTCAPTION,
                  "Static strip blank area returns HTCAPTION");
            check(sf.EvalNonClientHitTest({{600, top_y + 32}}, HTCLIENT) == HTCLIENT,
                  "First pixel below 32 DIP static strip stays HTCLIENT");

            if (!maximized) {{
              // Restored top resize border (y=0 and y=WindowTopY()) stays HTTOP.
              check(sf.EvalNonClientHitTest({{600, 0}}, HTCLIENT) == HTTOP,
                    "Static strip restored y=0 returns HTTOP");
              check(sf.EvalNonClientHitTest({{x_max, top_y}}, HTCLIENT) == HTTOP,
                    "Static strip restored 1 DIP edge over Max button returns HTTOP");
            }} else {{
              // Maximized top-of-screen (y=0) preserves HTCAPTION + Fitts caption buttons.
              check(sf.EvalNonClientHitTest({{600, 0}}, HTCLIENT) == HTCAPTION,
                    "Static strip maximized y=0 blank returns HTCAPTION");
              check(sf.EvalNonClientHitTest({{x_close, 0}}, HTCLIENT) == HTCLOSE,
                    "Static strip maximized y=0 over Close returns HTCLOSE");
              check(sf.EvalNonClientHitTest({{x_max, 0}}, HTCLIENT) == HTMAXBUTTON,
                    "Static strip maximized y=0 over Max returns HTMAXBUTTON");
              check(sf.EvalNonClientHitTest({{x_min, 0}}, HTCLIENT) == HTMINBUTTON,
                    "Static strip maximized y=0 over Min returns HTMINBUTTON");
            }}
          }}
        }}
      }}
      base::i18n::g_is_rtl = false;
    }}
  }}

  // === Part B: Real ZanCompactHoverMonitor (enter/move/exit, 0ms instant drop, mixed-DPI, Snap) ===
  {{
    BrowserFrameViewWin frame;
    ZanCompactHoverMonitor mon(&frame);
    mon.Start(&frame);
    const auto& events = mon.monitor_->events;
    for (auto type : {{ui::EventType::kMouseEntered, ui::EventType::kMouseMoved}}) {{
      check(std::find(events.begin(), events.end(), type) != events.end(),
            "Hover monitor subscribes to enter and move");
      auto reveal = [&](int x, int y, int flags = 0, bool down = false) {{
        frame.zan_compact_revealed_ = false;
        frame.widget_storage.button_down = down;
        ui::LocatedEvent event(type, {{x, y}});
        event.event_flags = flags;
        mon.OnEvent(event);
        return frame.zan_compact_revealed_;
      }};
      // LTR top-trailing trigger [1042, 1280) x [0, 8)
      check(reveal(1042, 2) && reveal(1150, 2) && reveal(1279, 7),
            "LTR capsule + 64 DIP leading trigger reveals");
      check(!reveal(1041, 2) && !reveal(600, 2) && !reveal(1150, 8),
            "Outside trigger band or below 8 DIP bezel does not reveal");
      check(!reveal(1150, 2, ui::EF_LEFT_MOUSE_BUTTON) && !reveal(1150, 2, 0, true),
            "Mouse drag suppresses reveal");

      // RTL top-leading trigger [0, 238) x [0, 8)
      base::i18n::g_is_rtl = true;
      check(reveal(0, 2) && reveal(150, 2) && reveal(237, 7),
            "RTL capsule + 64 DIP trailing trigger reveals");
      check(!reveal(238, 2) && !reveal(1200, 2),
            "RTL outside trigger does not reveal");
      base::i18n::g_is_rtl = false;

      // 0ms instant dismiss when dropping straight down from drag grip into web page!
      frame.zan_compact_revealed_ = false;
      frame.hide_calls = 0;
      g_win32_over_hwnd = g_win32_self_hwnd;
      mon.OnEvent(ui::LocatedEvent(type, {{1120, 2}}));
      check(frame.zan_compact_revealed_, "Hover over drag grip reveals capsule");
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1120, 16}}));
      check(!mon.last_hovered_max_button_, "Drag grip does not set Maximize hover flag");
      // Still inside 6 DIP grace band (y=38): arms 50ms timer, does NOT hide instantly.
      display::Screen::Get()->cursor = {{1120, 38}};
      g_win32_cursor = {{1120, 38}};
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1120, 38}}));
      check(frame.zan_compact_revealed_ && mon.hide_timer_.IsRunning() &&
            mon.hide_timer_.delay == 50,
            "Grace band arms 50ms timer");
      // Drop below grace band (y=42) into web content -> 0ms instant dismiss!
      display::Screen::Get()->cursor = {{1120, 42}};
      g_win32_cursor = {{1120, 42}};
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1120, 42}}));
      check(!frame.zan_compact_revealed_ && !mon.hide_timer_.IsRunning() && frame.hide_calls == 1,
            "Dropping from capsule down into webpage dismisses immediately (0ms debounce)");

      // Mixed-DPI multi-monitor sideways exit never falsely reveals or locks open.
      frame.zan_compact_revealed_ = false;
      frame.hide_calls = 0;
      g_win32_use_client_coords = true;
      g_win32_client_origin_px = {{1000, 200}};
      g_win32_hwnd_scale = 1.0f;
      g_win32_cursor = {{2302, 410}};
      g_win32_over_hwnd = reinterpret_cast<HWND>(0x9999);
      display::Screen::Get()->cursor = {{1200, 5}};  // poisoned cross-DPI DIP
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{1200, 5}}));
      check(!frame.zan_compact_revealed_,
            "Mixed-DPI sideways exit onto 200% monitor does not falsely reveal");
      g_win32_cursor = {{2150, 199}};  // true top-edge exit at (1150, -1) DIP
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{1150, -1}}));
      check(frame.zan_compact_revealed_,
            "Mixed-DPI true top-edge exit over capsule trigger reveals");
      g_win32_use_client_coords = false;
    }}
  }}

  // === Part C: Astra R1 exact Win11 Snap Layouts trace (with 50ms debounce) ===
  {{
    BrowserFrameViewWin frame;
    ZanCompactHoverMonitor mon(&frame);
    mon.reveal_source_ = zan::CompactRevealSource::kHover;

    // 1. Hover Maximize (x=1210, y=16 -> HTMAXBUTTON)
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1210, 16}}));
    check(frame.zan_compact_revealed_ && mon.last_hovered_max_button_,
          "Hovering Maximize sets last_hovered_max_button_");

    // 2. Move down to y=42 inside browser window while crossing gap to Snap flyout:
    //    because last_hovered_max_button_ is true, arms 50ms hide_timer_ (does NOT 0ms-dismiss!).
    g_win32_cursor = {{1210, 42}};
    g_win32_over_hwnd = g_win32_self_hwnd;
    display::Screen::Get()->cursor = {{1210, 42}};
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1210, 42}}));
    check(frame.zan_compact_revealed_ && mon.hide_timer_.IsRunning() &&
          mon.hide_timer_.delay == 50,
          "Leaving Maximize downward arms 50ms timer so Win11 Snap flyout gap is bridged");

    // 3. Pointer enters external Win11 Snap Layouts popup at (1210, 60).
    g_win32_cursor = {{1210, 60}};
    g_win32_over_hwnd = reinterpret_cast<HWND>(0x9999);
    display::Screen::Get()->cursor = {{1210, 60}};
    mon.hide_timer_.Fire();
    check(frame.zan_compact_revealed_ && frame.hide_calls == 0,
          "OnHideTimerFired live re-adjudication keeps capsule open in Snap Layouts");

    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1210, 42}}));
    check(mon.hide_timer_.IsRunning(), "Re-armed hide_timer_");
    mon.CheckCompactExit();
    check(!mon.hide_timer_.IsRunning() && frame.zan_compact_revealed_,
          "CheckCompactExit in Snap zone cancels pending hide_timer_");

    // 4. Native child HWND (our own root) is NOT a Snap flyout -> closes after 50ms.
    g_win32_over_hwnd = g_ntp_child;
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{1210, 60}}));
    check(mon.hide_timer_.IsRunning() && mon.hide_timer_.delay == 50,
          "Native child exit arms 50ms timer");
    mon.hide_timer_.Fire();
    check(!frame.zan_compact_revealed_, "Own-root child HWND is not Snap Layouts");

    // 5. Upward exit above window (y=-30, external desktop) closes after 50ms.
    frame.zan_compact_revealed_ = true;
    frame.hide_calls = 0;
    mon.reveal_source_ = zan::CompactRevealSource::kHover;
    g_win32_cursor = {{1210, -30}};
    g_win32_over_hwnd = reinterpret_cast<HWND>(0x9999);
    display::Screen::Get()->cursor = {{1210, -30}};
    mon.CheckCompactExit();
    check(mon.hide_timer_.IsRunning() && mon.hide_timer_.delay == 50,
          "Upward exit arms 50ms timer");
    mon.hide_timer_.Fire();
    check(!frame.zan_compact_revealed_ && frame.hide_calls == 1,
          "Upward exit hides capsule after 50ms");

    // 6. Keyboard Alt+Shift+Y and Touch reveal never auto-dismiss on stationary mouse.
    for (bool touch : {{false, true}}) {{
      BrowserFrameViewWin fnm;
      fnm.zan_compact_revealed_ = false;
      ZanCompactHoverMonitor mnm(&fnm);
      if (touch) {{
        mnm.OnEvent(ui::LocatedEvent(ui::EventType::kTouchPressed, {{1150, 3}}));
      }} else {{
        ui::KeyEvent k;
        k.t = ui::EventType::kKeyPressed;
        k.code = ui::VKEY_Y;
        k.alt = k.shift = true;
        mnm.OnEvent(k);
      }}
      check(fnm.zan_compact_revealed_, "Keyboard/Touch reveals capsule");
      mnm.StartExitPoll();
      check(!mnm.exit_poll_timer_.IsRunning(), "Keyboard/Touch does not arm mouse poll");
      mnm.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{600, 400}}));
      check(!mnm.hide_timer_.IsRunning() && fnm.zan_compact_revealed_,
            "Mouse exit does not dismiss Keyboard/Touch reveal");
      display::Screen::Get()->cursor = {{600, 400}};
      g_win32_cursor = {{600, 400}};
      g_win32_over_hwnd = g_win32_self_hwnd;
      mnm.CheckCompactExit();
      check(fnm.zan_compact_revealed_, "Stationary mouse does not dismiss Keyboard/Touch reveal");
    }}
  }}

  std::printf("COMPACT_HEADER_EXTRACTED_PROBES_PASS checks=%d\\n", g_probe_checks);
  return 0;
}}
"""
    idx_mon = probe_src.index("class ZanCompactHoverMonitor")
    idx_priv = probe_src.index(" private:", idx_mon)
    probe_src = probe_src[:idx_priv] + " public:" + probe_src[idx_priv + len(" private:"):]

    cc_path = tmp_path / "compact_header_extracted_probe.cc"
    exe_path = tmp_path / (
        "compact_header_extracted_probe.exe"
        if platform.system() == "Windows"
        else "compact_header_extracted_probe"
    )
    cc_path.write_text(probe_src, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, exe_path)
    print(out)
    assert "COMPACT_HEADER_EXTRACTED_PROBES_PASS" in out


def run_capsule_lifecycle_and_layout_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Verifies Option 3 architecture invariants:
    1. `browser_caption_button_container_win.{h,cc}` are NO LONGER patched in
       manifest.json and `zan_compact_topbar_clip.{h,cc}` are retired.
    2. Real `EnsureCaptionButtonsParent`, `GetBrowserLayoutParams`, and
       `GetCaptionButtonBounds` reparent caption buttons once into the capsule
       in compact mode and reserve trailing_exclusion in static strip mode.
    3. Real `ZanCompactTopbarView::SetTargetRevealed` + `OnLayerAnimationEnded` +
       `FinishAnimation` implement crisp opacity fade with reduced-motion instant
       toggle, mid-flight preemption, and WeakPtr-safe post-task teardown.
    """
    manifest = json.loads(
        (REPO_ROOT / "engine" / "patches" / "manifest.json").read_text(encoding="utf-8")
    )
    upstream_files = set(manifest["upstreamPatches"])
    assert "chrome/browser/ui/views/frame/browser_caption_button_container_win.h" not in upstream_files
    assert "chrome/browser/ui/views/frame/browser_caption_button_container_win.cc" not in upstream_files
    retired = set(manifest.get("retiredZanOverlayFiles", []))
    assert "zan_compact_topbar_clip.h" in retired
    assert "zan_compact_topbar_clip.cc" in retired

    frame_cc = patch_source(FRAME_WIN_CC)
    topbar_cls = cpp_method(frame_cc, "class BrowserFrameViewWin::ZanCompactTopbarView")
    set_target_fn = cpp_method(topbar_cls, "void SetTargetRevealed(")
    ended_fn = cpp_method(topbar_cls, "void OnLayerAnimationEnded(")
    aborted_fn = cpp_method(topbar_cls, "void OnLayerAnimationAborted(")
    sched_fn = cpp_method(topbar_cls, "void ScheduleAnimationCompletion(")
    finish_fn = cpp_method(topbar_cls, "void FinishAnimation(")
    ensure_fn = cpp_method(frame_cc, "void BrowserFrameViewWin::EnsureCaptionButtonsParent(")
    params_start = frame_cc.index("  if (IsZanCompactTopbarMode()) {\n    return params;\n  }")
    params_end = frame_cc.index("  // In some cases, the top of the client area", params_start)
    params_body = frame_cc[params_start:params_end]

    probe = r"""
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <functional>
#include <memory>
#include <vector>
#include "zan_compact_header_policy.h"
namespace zan { inline constexpr int kZanCompactTopbarHeight = 32; }

#define FROM_HERE 0

namespace base {
struct TimeDelta { int ms = 0; };
constexpr TimeDelta Milliseconds(int ms) { return {ms}; }

struct TaskQueue {
  std::vector<std::function<void()>> tasks;
  void PostTask(int, std::function<void()> cb) { tasks.push_back(std::move(cb)); }
  void RunAll() {
    auto q = std::move(tasks);
    tasks.clear();
    for (auto& f : q) f();
  }
};
static TaskQueue g_tasks;
struct SequencedTaskRunner {
  static TaskQueue* GetCurrentDefault() { return &g_tasks; }
};

template <typename T>
struct WeakPtr {
  std::shared_ptr<T*> slot;
  explicit operator bool() const { return slot && *slot != nullptr; }
  T* get() const { return slot ? *slot : nullptr; }
};
template <typename T>
class WeakPtrFactory {
 public:
  explicit WeakPtrFactory(T* ptr) : slot_(std::make_shared<T*>(ptr)) {}
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{slot_}; }
  void InvalidateWeakPtrs() { *slot_ = nullptr; }
 private:
  std::shared_ptr<T*> slot_;
};
template <typename M, typename T>
std::function<void()> BindOnce(M m, WeakPtr<T> self) {
  return [m, self]() { if (self) (self.get()->*m)(); };
}
}  // namespace base

namespace gfx {
struct Size { int w = 0, h = 0; int width() const { return w; } int height() const { return h; } };
struct SizeF {
  float w = 0, h = 0;
  SizeF() = default;
  SizeF(float width, float height) : w(width), h(height) {}
  bool IsEmpty() const { return w <= 0.0f || h <= 0.0f; }
};
struct Rect {
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
  int right() const { return x_ + w_; }
  int bottom() const { return y_ + h_; }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
};
struct Animation {
  static inline bool rich = true;
  static bool ShouldRenderRichAnimation() { return rich; }
};
struct Tween { enum Type { FAST_OUT_SLOW_IN }; };
}  // namespace gfx

namespace ui {
struct LayerAnimationSequence {};
struct LayerAnimationObserver {
  virtual ~LayerAnimationObserver() = default;
  virtual void OnLayerAnimationEnded(LayerAnimationSequence*) = 0;
  virtual void OnLayerAnimationAborted(LayerAnimationSequence*) = 0;
  virtual void OnLayerAnimationScheduled(LayerAnimationSequence*) = 0;
};
struct LayerAnimator {
  enum PreemptionStrategy { IMMEDIATELY_ANIMATE_TO_NEW_TARGET };
  bool animating = false;
  int stop_calls = 0;
  int last_duration_ms = -1;
  PreemptionStrategy last_preemption = IMMEDIATELY_ANIMATE_TO_NEW_TARGET;
  bool is_animating() const { return animating; }
  void StopAnimating() { animating = false; ++stop_calls; }
};
struct ScopedLayerAnimationSettings {
  LayerAnimator* anim;
  explicit ScopedLayerAnimationSettings(LayerAnimator* a) : anim(a) { anim->animating = true; }
  void SetPreemptionStrategy(LayerAnimator::PreemptionStrategy s) { anim->last_preemption = s; }
  void SetTransitionDuration(base::TimeDelta d) { anim->last_duration_ms = d.ms; }
  void SetTweenType(gfx::Tween::Type) {}
};
struct Layer {
  float opacity = 0.0f;
  LayerAnimator animator;
  LayerAnimator* GetAnimator() { return &animator; }
  void SetOpacity(float o) { opacity = o; }
};
}  // namespace ui

namespace views {
struct View {
  View* parent_ = nullptr;
  std::vector<View*> children_;
  gfx::Rect bounds_;
  gfx::Size pref_{138, 32};
  bool visible_ = false;
  bool events_ = true;
  View* parent() const { return parent_; }
  const gfx::Rect& bounds() const { return bounds_; }
  gfx::Size GetPreferredSize() const { return pref_; }
  bool GetVisible() const { return visible_; }
  void SetVisible(bool v) { visible_ = v; }
  void SetCanProcessEventsWithinSubtree(bool v) { events_ = v; }
  void RemoveChildView(View* c) {
    children_.erase(std::remove(children_.begin(), children_.end(), c), children_.end());
    if (c->parent_ == this) c->parent_ = nullptr;
  }
  void AddChildViewRaw(View* c) {
    c->parent_ = this;
    children_.push_back(c);
  }
  static gfx::Rect ConvertRectToTarget(const View* src, const View* dst, const gfx::Rect& r) {
    int dx = 0, dy = 0;
    for (const View* v = src; v && v != dst; v = v->parent_) {
      dx += v->bounds_.x();
      dy += v->bounds_.y();
    }
    return gfx::Rect(r.x() + dx, r.y() + dy, r.width(), r.height());
  }
};
}  // namespace views

struct Exclusion { gfx::SizeF content; };
struct BrowserLayoutParams {
  gfx::Rect visual_client_area;
  Exclusion trailing_exclusion;
};

struct ZanCompactTopbarView : public views::View, public ui::LayerAnimationObserver {
  ui::Layer layer_;
  zan::CompactControlsState state_ = zan::CompactControlsState::kHidden;
  base::WeakPtrFactory<ZanCompactTopbarView> weak_factory_{this};
  ~ZanCompactTopbarView() override { weak_factory_.InvalidateWeakPtrs(); }
  ui::Layer* layer() { return &layer_; }
  void OnLayerAnimationScheduled(ui::LayerAnimationSequence*) override {}
""" + set_target_fn + "\n" + ended_fn + "\n" + aborted_fn + "\n" + sched_fn + "\n" + finish_fn + r"""
};

struct BrowserFrameViewWin : public views::View {
  bool compact_mode = false;
  bool static_strip_mode = false;
  int top_y = 1;
  gfx::Rect client_view_bounds_{0, 1, 1280, 799};
  std::unique_ptr<ZanCompactTopbarView> zan_compact_topbar_ = std::make_unique<ZanCompactTopbarView>();
  std::unique_ptr<views::View> caption_button_container_ = std::make_unique<views::View>();

  BrowserFrameViewWin() {
    AddChildViewRaw(zan_compact_topbar_.get());
    AddChildViewRaw(caption_button_container_.get());
  }
  bool IsZanCompactTopbarMode() const { return compact_mode; }
  bool IsZanStaticControlsStripMode() const { return static_strip_mode; }
  int WindowTopY() const { return top_y; }
  void EnsureCaptionButtonsParent(bool in_compact_capsule);
  BrowserLayoutParams GetBrowserLayoutParams() const;
};
""" + ensure_fn + r"""
BrowserLayoutParams BrowserFrameViewWin::GetBrowserLayoutParams() const {
  BrowserLayoutParams params;
  params.visual_client_area = client_view_bounds_;
  const int top = params.visual_client_area.y();
""" + params_body + r"""
  if (top < caption.bottom()) {
    params.trailing_exclusion.content =
        gfx::SizeF(caption.width(), caption.bottom() - top);
  }
  return params;
}
""" + r"""
int main() {
  // 1. Reparenting & GetBrowserLayoutParams across floating / static-strip / standard modes.
  {
    BrowserFrameViewWin frame;
    frame.zan_compact_topbar_->bounds_ = gfx::Rect(1106, 1, 174, 32);
    frame.caption_button_container_->bounds_ = gfx::Rect(1142, 1, 138, 32);

    // Floating compact capsule: reparents ONCE, empty trailing_exclusion.
    frame.compact_mode = true;
    frame.EnsureCaptionButtonsParent(true);
    assert(frame.caption_button_container_->parent() == frame.zan_compact_topbar_.get());
    frame.EnsureCaptionButtonsParent(true);  // idempotent
    assert(frame.zan_compact_topbar_->children_.size() == 1);
    const auto p_compact = frame.GetBrowserLayoutParams();
    assert(p_compact.trailing_exclusion.content.IsEmpty());

    // Static child-HWND strip: restores parent to frame, reserves 138 x 32 trailing_exclusion.
    frame.compact_mode = false;
    frame.static_strip_mode = true;
    frame.EnsureCaptionButtonsParent(false);
    assert(frame.caption_button_container_->parent() == &frame);
    const auto p_static = frame.GetBrowserLayoutParams();
    assert(p_static.trailing_exclusion.content.w == 138.0f &&
           p_static.trailing_exclusion.content.h == 32.0f);

    // Standard toolbar mode: uses caption button container bounds relative to frame.
    frame.static_strip_mode = false;
    frame.caption_button_container_->bounds_ = gfx::Rect(1142, 1, 138, 39);
    const auto p_std = frame.GetBrowserLayoutParams();
    assert(p_std.trailing_exclusion.content.w == 138.0f &&
           p_std.trailing_exclusion.content.h == 39.0f);
  }

  // 2. Animation lifecycle: 90ms reveal -> settle -> 75ms hide -> FinishAnimation hides.
  {
    gfx::Animation::rich = true;
    auto bar = std::make_unique<ZanCompactTopbarView>();
    bar->SetTargetRevealed(true, false);
    assert(bar->state_ == zan::CompactControlsState::kRevealing);
    assert(bar->GetVisible() && bar->events_ && bar->layer_.opacity == 1.0f);
    assert(bar->layer_.animator.last_duration_ms == zan::kZanCompactRevealAnimMs);

    // Mid-flight hide preemption: events turn off immediately while still visible for fade-out.
    bar->SetTargetRevealed(false, false);
    assert(bar->state_ == zan::CompactControlsState::kHiding);
    assert(bar->GetVisible() && !bar->events_ && bar->layer_.opacity == 0.0f);
    assert(bar->layer_.animator.last_duration_ms == zan::kZanCompactHideAnimMs);

    // Stale OnLayerAnimationAborted while a newer animation is still running does NOT hide!
    bar->OnLayerAnimationAborted(nullptr);
    base::g_tasks.RunAll();
    assert(bar->GetVisible() && bar->state_ == zan::CompactControlsState::kHiding);

    // Real end of hide animation settles to kHidden and hides view.
    bar->layer_.animator.animating = false;
    bar->OnLayerAnimationEnded(nullptr);
    base::g_tasks.RunAll();
    assert(!bar->GetVisible() && !bar->events_ &&
           bar->state_ == zan::CompactControlsState::kHidden);

    // Reduced-motion mode jumps instantly with zero animation.
    gfx::Animation::rich = false;
    bar->SetTargetRevealed(true, false);
    assert(bar->state_ == zan::CompactControlsState::kVisible &&
           bar->GetVisible() && bar->events_ && !bar->layer_.animator.is_animating());
    bar->SetTargetRevealed(false, false);
    assert(bar->state_ == zan::CompactControlsState::kHidden &&
           !bar->GetVisible() && !bar->events_);
    gfx::Animation::rich = true;

    // Destroy with queued completion task safely no-ops via WeakPtr.
    bar->SetTargetRevealed(true, false);
    bar->layer_.animator.animating = false;
    bar->OnLayerAnimationEnded(nullptr);
    bar.reset();
    base::g_tasks.RunAll();
  }

  std::printf("COMPACT_CAPSULE_LIFECYCLE_AND_LAYOUT_PASS\n");
  return 0;
}
"""
    cc_path = tmp_path / "capsule_lifecycle.cc"
    cc_path.write_text(probe, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, tmp_path / "capsule_lifecycle")
    print(out)
    assert "COMPACT_CAPSULE_LIFECYCLE_AND_LAYOUT_PASS" in out


def run_caption_contrast_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    src = patch_source(FRAME_WIN_CC)
    method = cpp_method(src, "std::optional<SkColor> BrowserFrameViewWin::GetZanCompactCaptionBackground(")
    coordinates = cpp_method((ZAN_DIR / "zan_frame_theme_view.cc").read_text(encoding="utf-8"),
                             "void GetViewWindowCoordinates(")
    button = patch_source("chrome/browser/ui/views/frame/windows_caption_button.cc")
    assert "frame_view_->GetZanCompactCaptionBackground(this)" in button
    assert "return color_utils::GetColorWithMaxContrast(*bg);" in button
    probe = r"""
#include <cassert>
#include <optional>
#include "zan_frame_theme_policy.h"
using SkColor = uint32_t;
namespace gfx {
struct Point {
  int px = 0, py = 0;
  void Offset(int dx, int dy) { px += dx; py += dy; }
  int x() const { return px; }
  int y() const { return py; }
};
struct Size {
  int w = 0, h = 0;
  bool IsEmpty() const { return w <= 0 || h <= 0; }
  int width() const { return w; }
  int height() const { return h; }
};
}
namespace views {
struct View;
struct Widget {
  const View* root = nullptr;
  const View* GetRootView() const { return root; }
};
struct View {
  const Widget* widget;
  const View* owner;
  int left, top, w, h, slide_y;
  bool rtl;
  const Widget* GetWidget() const { return widget; }
  const View* parent() const { return owner; }
  int GetMirroredX() const { return rtl ? owner->w - left - w : left; }
  int y() const { return top; }
  int width() const { return w; }
  int height() const { return h; }
  gfx::Size size() const { return {w, h}; }
};
}
namespace zan {
std::optional<FrameThemeSpec> theme;
auto GetFrameThemeForBrowser(int) { return theme; }
""" + coordinates + r"""
}
struct BrowserFrameViewWin {
  bool compact = true;
  bool static_strip = false;
  bool IsZanCompactTopbarMode() const { return compact; }
  bool IsZanStaticControlsStripMode() const { return static_strip; }
  const BrowserFrameViewWin* GetBrowserView() const { return this; }
  int browser() const { return 1; }
  std::optional<SkColor> GetZanCompactCaptionBackground(const views::View*) const;
};
""" + method + r"""
int main() {
  BrowserFrameViewWin frame;
  views::Widget widget;
  views::View root{&widget, nullptr, 100, 100, 1000, 800, 0, false};
  widget.root = &root;
  views::View capsule{&widget, &root, 826, 1, 174, 32, 0, false};
  views::View button{&widget, &capsule, 36, 0, 46, 32, 0, false};
  auto sample = [&] { return frame.GetZanCompactCaptionBackground(&button); };
  assert(!sample());
  zan::theme = zan::MakeSolidFrameTheme(0xff0d0f13u);
  assert(sample() == 0xff0d0f13u);
  auto white_contrast = [](SkColor bg) {
    const auto linear = [](int c) { return zan::detail::SrgbToLinear(c / 255.0); };
    double y = 0.2126 * linear(zan::ArgbR(bg)) + 0.7152 * linear(zan::ArgbG(bg)) +
               0.0722 * linear(zan::ArgbB(bg));
    return 1.05 / (y + 0.05);
  };
  assert(white_contrast(*sample()) > 18);
  zan::theme->paper = true;
  zan::theme->dark = false;
  assert(white_contrast(*sample()) < 2);
  // Static strip mode also provides Space/Paper contrast!
  frame.compact = false;
  frame.static_strip = true;
  assert(sample().has_value() && white_contrast(*sample()) < 2);
  // Standard toolbar mode returns nullopt.
  frame.static_strip = false;
  assert(!sample());
}
"""
    _compile_and_run(probe, "caption_contrast", tmp_dir=tmp_path,
                     include_dirs=[ZAN_DIR], cxx=compiler)
    print("COMPACT_CAPTION_CONTRAST_PASS")


def run_compact_topbar_opaque_and_acrylic_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Extracts the real ZanCompactTopbarView::UpdateAppearance/OnPaint and
    PaintZanFrameTheme to prove:
    1. Floating capsule ALWAYS forces opaque fallback on translucent Paper/Space
       themes so window controls stay crisp over any webpage with zero web clip.
    2. Capsule sets bottom-leading 10 DIP rounded corner (mirrored in RTL), draws
       a subtle drag grip pill and exposed-edge hairline border.
    3. PaintZanFrameTheme keeps Windows translucent Paper tint and macOS vibrancy
       clear, and non-compact LayoutCaptionButtons aligns caption height to the
       40 DIP native top toolbar.
    """
    frame_cc = patch_source(FRAME_WIN_CC)
    topbar_cls = cpp_method(frame_cc, "class BrowserFrameViewWin::ZanCompactTopbarView")
    host = patch_source("chrome/browser/ui/views/frame/browser_desktop_window_tree_host_win.cc")
    insets_fn = cpp_method(host, "if (zan::IsWindowBackdropTranslucent(")
    assert "return zan::IsWindowBackdropTranslucent(browser_view_->browser());" in host
    update_fn = cpp_method(topbar_cls, "void UpdateAppearance(")
    paint_fn = cpp_method(topbar_cls, "void OnPaint(")

    topbar_probe = r"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include "zan_compact_header_policy.h"
#include "zan_frame_theme_policy.h"
#include "zan_win_layout_policy.h"

using SkColor = uint32_t;
constexpr SkColor SK_ColorTRANSPARENT = 0x00000000u;
inline constexpr SkColor SkColorSetA(SkColor c, uint8_t a) {
  return (c & 0x00FFFFFFu) | (static_cast<SkColor>(a) << 24);
}
struct SkVector { float fX = 0, fY = 0; };
struct SkRect {
  float l = 0, t = 0, r = 0, b = 0;
  static SkRect MakeLTRB(float l, float t, float r, float b) { return {l, t, r, b}; }
};
struct SkRRect {
  SkRect rect;
  SkVector radii[4]{};
  void setRectRadii(const SkRect& r, const SkVector rad[4]) {
    rect = r;
    for (int i = 0; i < 4; ++i) radii[i] = rad[i];
  }
};

namespace base::i18n {
inline bool g_rtl = false;
inline bool IsRTL() { return g_rtl; }
}

namespace cc {
struct PaintFlags {
  enum Style { kFill_Style, kStroke_Style };
  Style style = kFill_Style;
  SkColor color = 0;
  float stroke_w = 0.0f;
  void setAntiAlias(bool) {}
  void setStyle(Style s) { style = s; }
  void setStrokeWidth(float w) { stroke_w = w; }
  void setColor(SkColor c) { color = c; }
};
struct PaintCanvas {
  int rrect_draws = 0;
  SkRRect last_rrect{};
  PaintFlags last_flags{};
  void drawRRect(const SkRRect& r, const PaintFlags& f) {
    ++rrect_draws;
    last_rrect = r;
    last_flags = f;
  }
};
}  // namespace cc

namespace gfx {
struct Point { int x_ = 0, y_ = 0; int x() const { return x_; } int y() const { return y_; } };
struct Size { int w_ = 0, h_ = 0; int width() const { return w_; } int height() const { return h_; } bool IsEmpty() const { return w_ <= 0 || h_ <= 0; } };
struct Rect {
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
};
struct RectF {
  float x, y, w, h;
  explicit RectF(const Rect& r)
      : x(static_cast<float>(r.x())), y(static_cast<float>(r.y())),
        w(static_cast<float>(r.width())), h(static_cast<float>(r.height())) {}
};
struct Insets {
  int t, l, b, r;
  explicit Insets(int v) : t(v), l(v), b(v), r(v) {}
  static Insets TLBR(int top, int left, int bottom, int right) {
    Insets out(top);
    out.l = left; out.b = bottom; out.r = right;
    return out;
  }
};
struct RoundedCornersF {
  float ul = 0, ur = 0, lr = 0, ll = 0;
  RoundedCornersF() = default;
  RoundedCornersF(float a, float b, float c, float d) : ul(a), ur(b), lr(c), ll(d) {}
};
struct Canvas {
  cc::PaintCanvas sk;
  int fill_rect_calls = 0;
  int round_rect_calls = 0;
  SkColor last_fill = 0;
  RectF last_round_rect{Rect{}};
  cc::PaintCanvas* sk_canvas() { return &sk; }
  void FillRect(const Rect&, SkColor c) { ++fill_rect_calls; last_fill = c; }
  void DrawRoundRect(const RectF& r, float, const cc::PaintFlags&) {
    ++round_rect_calls;
    last_round_rect = r;
  }
};
}  // namespace gfx

namespace ui {
struct Layer {
  gfx::RoundedCornersF corners;
  bool fast_rounded = false;
  void SetRoundedCornerRadius(const gfx::RoundedCornersF& r) { corners = r; }
  void SetIsFastRoundedCorner(bool v) { fast_rounded = v; }
};
}  // namespace ui

namespace zan {
bool IsWindowBackdropTranslucent(bool enabled) { return enabled; }
struct PaintedCall { bool called = false; FrameThemeSpec spec{}; };
static PaintedCall g_last_paint;
void GetViewWindowCoordinates(const void*, gfx::Point* o, gfx::Size* s) {
  *o = {1106, 1};
  *s = {1280, 800};
}
void PaintZanFrameTheme(gfx::Canvas*, const FrameThemeSpec& spec,
                        const gfx::Point&, const gfx::Size&, const gfx::Rect&) {
  g_last_paint = {true, spec};
}
}  // namespace zan

constexpr int GWL_EXSTYLE = -20;
constexpr int WS_EX_NOREDIRECTIONBITMAP = 0x00200000;
int GetWindowLongPtr(int hwnd, int index) { assert(index == GWL_EXSTYLE); return hwnd; }
struct Host {
  int style;
  bool enabled;
  int GetHWND() const { return style; }
  bool browser() const { return enabled; }
  bool InsetsForWindow(gfx::Insets* insets) const {
    auto* browser_view_ = this;
""" + insets_fn + r"""
    return false;
  }
};

struct BaseView { virtual ~BaseView() = default; virtual void OnPaint(gfx::Canvas*) {} };
struct ZanCompactTopbarViewHarness : BaseView {
  ui::Layer layer_;
  int width_ = 174;
  int schedule_paint_calls = 0;
  SkColor bg_color_ = SK_ColorTRANSPARENT;
  std::optional<zan::FrameThemeSpec> theme_;
  ui::Layer* layer() { return &layer_; }
  gfx::Rect GetLocalBounds() const { return {0, 0, width_, 32}; }
  gfx::Rect GetMirroredRect(const gfx::Rect& r) const {
    if (!base::i18n::IsRTL()) return r;
    return {width_ - r.x() - r.width(), r.y(), r.width(), r.height()};
  }
  void SchedulePaint() { ++schedule_paint_calls; }
""" + update_fn + "\n" + paint_fn + r"""
};

int main() {
  // 1. DWM frame insets check.
  gfx::Insets insets(0);
  Host host{WS_EX_NOREDIRECTIONBITMAP | 8, true};
  assert(host.InsetsForWindow(&insets) && insets.t == 1 && insets.l == 0 && insets.b == 0 && insets.r == 0);
  host.style = 8;
  assert(host.InsetsForWindow(&insets) && insets.t == -1 && insets.l == -1 && insets.b == -1 && insets.r == -1);
  host.enabled = false;
  assert(!host.InsetsForWindow(&insets));

  // 2. Translucent Paper & custom Space themes force opaque fallback on floating capsule.
  ZanCompactTopbarViewHarness bar;
  zan::FrameThemeSpec light_paper = zan::MakeFrameThemeSpec(
      0xEC, 0xEA, 0xE4, /*paper=*/true, /*dark=*/false, 0.0, {},
      /*translucent=*/true, /*alpha=*/0.39);
  bar.UpdateAppearance(0xFFECEAE4u, light_paper);
  assert(bar.theme_.has_value() && !bar.theme_->IsTranslucent() &&
         bar.theme_->translucent_surface_fallback);
  assert(bar.layer_.fast_rounded &&
         bar.layer_.corners.ll == 10.0f && bar.layer_.corners.lr == 0.0f &&
         bar.layer_.corners.ul == 0.0f && bar.layer_.corners.ur == 0.0f);

  gfx::Canvas canvas;
  zan::g_last_paint = {};
  bar.OnPaint(&canvas);
  assert(zan::g_last_paint.called && !zan::g_last_paint.spec.IsTranslucent());
  assert(canvas.round_rect_calls == 1 && canvas.last_round_rect.x == 9.0f);
  assert(canvas.sk.rrect_draws == 1 && canvas.sk.last_rrect.rect.l == 0.5f &&
         canvas.sk.last_rrect.rect.r == 175.0f &&
         canvas.sk.last_rrect.radii[3].fX == 10.0f &&
         canvas.sk.last_rrect.radii[2].fX == 0.0f);

  // 3. RTL mirrors bottom-leading corner radius, drag pill, and exposed hairline border!
  base::i18n::g_rtl = true;
  bar.UpdateAppearance(0xFF191919u, zan::MakeFrameThemeSpec(
      0x19, 0x19, 0x19, true, true, 0.0, {}, true, 0.39));
  assert(bar.layer_.corners.lr == 10.0f && bar.layer_.corners.ll == 0.0f);
  gfx::Canvas rtl_canvas;
  bar.OnPaint(&rtl_canvas);
  assert(rtl_canvas.round_rect_calls == 1 && rtl_canvas.last_round_rect.x == 174.0f - 27.0f);
  assert(rtl_canvas.sk.last_rrect.rect.l == -1.0f &&
         rtl_canvas.sk.last_rrect.rect.r == 173.5f &&
         rtl_canvas.sk.last_rrect.radii[2].fX == 10.0f &&
         rtl_canvas.sk.last_rrect.radii[3].fX == 0.0f);
  base::i18n::g_rtl = false;

  // 4. No-theme fallback fills bg_color directly and still paints grip pill + hairline.
  bar.UpdateAppearance(0xFFECEAE4u, std::nullopt);
  gfx::Canvas no_theme;
  bar.OnPaint(&no_theme);
  assert(no_theme.fill_rect_calls == 1 && no_theme.last_fill == 0xFFECEAE4u &&
         no_theme.round_rect_calls == 1 && no_theme.sk.rrect_draws == 1);
  return 0;
}
"""
    _compile_and_run(topbar_probe, "compact_topbar_opaque", tmp_dir=tmp_path,
                     include_dirs=[ZAN_DIR], include_overlay=True, cxx=compiler)

    # Verify real PaintZanFrameTheme under both Windows (IS_WIN=1) and macOS (IS_WIN=0).
    paint_frame_fn = cpp_method(
        (ZAN_DIR / "zan_frame_theme_view.cc").read_text(encoding="utf-8"),
        "void PaintZanFrameTheme(",
    )
    for is_win in (0, 1):
        acrylic_probe = f"#define ZAN_TEST_IS_WIN {is_win}\n" + r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <utility>
#include "zan_frame_theme_policy.h"

#define BUILDFLAG(flag) (ZAN_TEST_##flag)
using SkColor = uint32_t;
using SkScalar = float;
struct SkRect {
  float x, y, w, h;
  static SkRect MakeXYWH(float x, float y, float w, float h) { return {x, y, w, h}; }
};
struct SkMatrix {
  float sx = 1.0f, sy = 1.0f, tx = 0.0f, ty = 0.0f;
  void setScaleTranslate(float a, float b, float c, float d) { sx = a; sy = b; tx = c; ty = d; }
};
enum class SkTileMode { kClamp, kRepeat };

namespace cc {
struct PaintImage { int tag = 0; };
struct PaintShader {
  int tag = 0;
  SkMatrix matrix{};
  static PaintShader MakeImage(const PaintImage& img, SkTileMode, SkTileMode, const SkMatrix* m) {
    return {img.tag, m ? *m : SkMatrix{}};
  }
};
struct PaintFlags {
  enum Style { kFill_Style };
  enum class FilterQuality { kLow, kMedium };
  SkColor color = 0;
  float alpha = 1.0f;
  FilterQuality filter_quality = FilterQuality::kLow;
  PaintShader shader{};
  void setStyle(Style) {}
  void setColor(SkColor c) { color = c; }
  void setFilterQuality(FilterQuality q) { filter_quality = q; }
  void setAlphaf(float a) { alpha = a; }
  void setShader(PaintShader s) { shader = s; }
};
struct PaintCanvas {
  int draw_count = 0;
  PaintFlags last_flags{};
  PaintFlags draws[8]{};
  void drawRect(const SkRect&, const PaintFlags& f) {
    if (draw_count < 8) draws[draw_count] = f;
    ++draw_count;
    last_flags = f;
  }
};
}  // namespace cc

namespace gfx {
struct Point { int x_ = 0, y_ = 0; int x() const { return x_; } int y() const { return y_; } };
struct Size { int w_ = 1280, h_ = 800; int width() const { return w_; } int height() const { return h_; } };
struct Rect {
  int x_ = 0, y_ = 0, w_ = 1280, h_ = 8;
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
};
struct Canvas {
  cc::PaintCanvas sk;
  cc::PaintCanvas* sk_canvas() { return &sk; }
};
}  // namespace gfx

namespace zan {
struct FrameThemeImageCache {
  cc::PaintImage paper_light{101};
  cc::PaintImage paper_dark{102};
  cc::PaintImage custom{103};
  cc::PaintImage paper_grain{201};
  cc::PaintImage custom_grain{202};
  static FrameThemeImageCache& Get() { static FrameThemeImageCache c; return c; }
  const cc::PaintImage& GetPaperGradient(bool dark) { return dark ? paper_dark : paper_light; }
  const cc::PaintImage& GetCustomGradient(const FrameThemeSpec&) { return custom; }
  const cc::PaintImage& GetPaperGrain() { return paper_grain; }
  const cc::PaintImage& GetCustomGrain() { return custom_grain; }
};

""" + paint_frame_fn + r"""
}  // namespace zan

int main() {
  using namespace zan;
  const gfx::Point origin{0, 0};
  const gfx::Size win{1280, 800};
  const gfx::Rect top_gap{0, 0, 1280, 8};

  FrameThemeSpec light_paper = MakeFrameThemeSpec(0xEC, 0xEA, 0xE4, true, false, 0.0, {}, true, 0.39);
  gfx::Canvas c_light;
  PaintZanFrameTheme(&c_light, light_paper, origin, win, top_gap);
#if ZAN_TEST_IS_WIN
  assert(c_light.sk.draw_count == 1 && c_light.sk.last_flags.shader.tag == 101);
#else
  assert(c_light.sk.draw_count == 0);
#endif

  FrameThemeSpec fallback_light = light_paper;
  fallback_light.translucent_surface_fallback = true;
  fallback_light.translucent = false;
  gfx::Canvas c_fb_light;
  PaintZanFrameTheme(&c_fb_light, fallback_light, {1106, 1}, win, {0, 0, 174, 32});
#if ZAN_TEST_IS_WIN
  assert(c_fb_light.sk.draw_count == 2);
  assert(c_fb_light.sk.draws[0].color == ResolveForcedOpaqueBackdropBaseArgb(false));
  assert(c_fb_light.sk.draws[1].filter_quality == cc::PaintFlags::FilterQuality::kMedium);
#else
  assert(c_fb_light.sk.draw_count == 1);
#endif
  return 0;
}
"""
        _compile_and_run(acrylic_probe, f"paint_frame_theme_win_{is_win}",
                         tmp_dir=tmp_path, include_dirs=[ZAN_DIR], cxx=compiler)

    print("COMPACT_TOPBAR_OPAQUE_AND_ACRYLIC_PASS")

    lcb_start = frame_cc.index("void BrowserFrameViewWin::LayoutCaptionButtons(")
    lcb_end = frame_cc.index("void BrowserFrameViewWin::LayoutClientView(", lcb_start)
    layout_fn = frame_cc[lcb_start:lcb_end]
    assert "IsNativeTopToolbarActiveForBrowser(" in layout_fn
    assert "zan::ComputeTopToolbarCaptionHeight(" in layout_fn


def run_child_hwnd_obstruction_hooks_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compile and run real multi-source `SetWinChildHwndTopObstruction` /
    `HasWinChildHwndTopObstruction` extracted from `zan_hooks.cc`."""
    hooks_src = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
    map_start = hooks_src.index("std::map<const BrowserWindowInterface*, std::set<const void*>>&\nWinChildHwndTopObstructions()")
    map_end = hooks_src.index("using FrameColorCallbackEntry", map_start)
    fns_start = hooks_src.index("void SetWinChildHwndTopObstruction(")
    fns_end = hooks_src.index("void NotifyFrameColorChanged(", fns_start)

    hooks_probe = f"""
#include <cassert>
#include <cstdio>
#include <map>
#include <set>

struct BrowserWindowInterface {{ virtual ~BrowserWindowInterface() = default; }};
struct OtherBase {{ int pad = 42; virtual ~OtherBase() = default; }};
struct MockBrowser : OtherBase, BrowserWindowInterface {{}};

namespace base {{
template <typename T>
class NoDestructor {{
 public:
  T& operator*() {{ return val_; }}
 private:
  T val_;
}};
}}  // namespace base

namespace zan {{
{hooks_src[map_start:map_end]}
{hooks_src[fns_start:fns_end]}
}}  // namespace zan

int main() {{
  MockBrowser b1, b2;
  int ntp = 0, split = 0;
  // Multiple-inheritance check: static_cast<const BrowserWindowInterface*>(&b1)
  // differs from static_cast<const void*>(&b1), so typed APIs avoid offset bugs.
  const BrowserWindowInterface* b1_bwi = &b1;
  assert(static_cast<const void*>(b1_bwi) != static_cast<const void*>(&b1));
  assert(!zan::HasWinChildHwndTopObstruction(nullptr));
  assert(!zan::HasWinChildHwndTopObstruction(&b1));

  // Null keys are safe no-ops.
  zan::SetWinChildHwndTopObstruction(nullptr, &ntp, true);
  zan::SetWinChildHwndTopObstruction(&b1, nullptr, true);
  assert(!zan::HasWinChildHwndTopObstruction(&b1));

  // Overlapping sources on b1 keep obstruction active until ALL sources clear.
  zan::SetWinChildHwndTopObstruction(&b1, &ntp, true);
  assert(zan::HasWinChildHwndTopObstruction(b1_bwi));
  assert(!zan::HasWinChildHwndTopObstruction(&b2));

  zan::SetWinChildHwndTopObstruction(b1_bwi, &split, true);
  zan::SetWinChildHwndTopObstruction(&b1, &ntp, false);
  assert(zan::HasWinChildHwndTopObstruction(&b1));

  zan::SetWinChildHwndTopObstruction(b1_bwi, &split, false);
  assert(!zan::HasWinChildHwndTopObstruction(&b1));
  assert(zan::WinChildHwndTopObstructions().empty());

  // Clearing an already-absent source is idempotent.
  zan::SetWinChildHwndTopObstruction(&b1, &split, false);
  assert(!zan::HasWinChildHwndTopObstruction(&b1));

  std::printf("WIN_CHILD_HWND_OBSTRUCTION_HOOKS_PASS\\n");
  return 0;
}}
"""
    out = _compile_and_run(
        hooks_probe,
        "win_child_hwnd_obstruction_hooks_test",
        tmp_dir=tmp_path,
        capture_output=True,
        cxx=compiler,
    )
    print(out.strip())
    assert "WIN_CHILD_HWND_OBSTRUCTION_HOOKS_PASS" in out


def run_zen_policy_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    src = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
// Simulate Windows headers without NOMINMAX to verify zero min/max macro clashes.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "zan_compact_header_policy.h"
#undef min
#undef max

static int g_checks = 0;
static void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

int main() {
  using namespace zan;

  // 1. Exact Zen constants.
  static_assert(kZanCompactIdleHeightDip == 8);
  static_assert(kZanCompactOpenHeightDip == 34);
  static_assert(kZanCompactCurtainTravelDip == 26);
  static_assert(kZanCompactRevealDelayMs == 200);
  static_assert(kZanCompactHideDelayMs == 50);
  static_assert(kZanCompactAnimDurationMs == 150);
  static_assert(kZanCompactOvershootTopDip == 150);
  static_assert(kZanCompactOvershootHorizontalSlopDip == 7);

  // 2. Exact CSS cubic-bezier(0.42, 0, 0.58, 1) ease-in-out curve.
  check(EvalCompactEaseInOut(-0.5) == 0.0 && EvalCompactEaseInOut(0.0) == 0.0,
        "EaseInOut clamps <= 0 to 0");
  check(EvalCompactEaseInOut(1.0) == 1.0 && EvalCompactEaseInOut(1.5) == 1.0,
        "EaseInOut clamps >= 1 to 1");
  check(std::fabs(EvalCompactEaseInOut(0.5) - 0.5) < 1e-6,
        "EaseInOut(0.5) == 0.5");
  double prev = 0.0;
  for (int i = 1; i <= 100; ++i) {
    const double t = static_cast<double>(i) / 100.0;
    const double v = EvalCompactEaseInOut(t);
    check(v >= prev, "EaseInOut is monotonically increasing");
    const double sym = EvalCompactEaseInOut(1.0 - t);
    check(std::fabs((v + sym) - 1.0) < 1e-6, "EaseInOut is symmetric around 0.5");
    prev = v;
  }
  // CSS cubic-bezier(0.42, 0, 0.58, 1) starts slower than linear at t=0.25 (~0.129).
  check(EvalCompactEaseInOut(0.25) > 0.12 && EvalCompactEaseInOut(0.25) < 0.14,
        "EaseInOut(0.25) matches CSS cubic-bezier(0.42, 0, 0.58, 1)");

  // 3. Single-timeline animation with mid-flight CSS reversal shortening.
  CompactCurtainAnimation anim;
  anim.Start(1000.0, 0.0, 1.0, false);
  check(anim.active && std::fabs(anim.duration_ms - 150.0) < 1e-6,
        "Full reveal duration is 150ms");
  auto s_mid = anim.Sample(1075.0);
  check(!s_mid.finished && std::fabs(s_mid.progress - 0.5) < 1e-6,
        "Halfway through 150ms reveal is 0.5");
  // Reverse mid-flight from 0.5 back to 0.0: duration shortens to 75ms.
  anim.Start(1075.0, s_mid.progress, 0.0, false);
  check(anim.active && std::fabs(anim.duration_ms - 75.0) < 1e-6,
        "Mid-flight reversal from 0.5 shortens duration to 75ms");
  auto s_rev0 = anim.Sample(1075.0);
  check(std::fabs(s_rev0.progress - 0.5) < 1e-6,
        "Mid-flight reversal starts continuously at 0.5 without jump");
  auto s_rev_mid = anim.Sample(1112.5);
  check(!s_rev_mid.finished && std::fabs(s_rev_mid.progress - 0.25) < 1e-6,
        "Mid-flight reversal halfway reaches 0.25");
  auto s_rev_end = anim.Sample(1150.0);
  check(s_rev_end.finished && s_rev_end.progress == 0.0,
        "Mid-flight reversal finishes cleanly at 0.0");
  // Reduced Motion immediate snap.
  anim.Start(2000.0, 0.0, 1.0, true);
  check(!anim.active && anim.Sample(2000.0).progress == 1.0 &&
            anim.Sample(2000.0).finished,
        "Immediate snap settles directly at endpoint");

  // 4. Full-width web-area logical bounds + LTR/RTL symmetry.
  static_assert(ComputeCompactVisibleTopY(1, false) == 0);
  static_assert(ComputeCompactVisibleTopY(0, false) == 0);
  static_assert(ComputeCompactVisibleTopY(8, true) == 8);
  const CompactHeaderRect ltr_sidebar{0, 0, 240, 800};
  const CompactHeaderRect rtl_sidebar{1040, 0, 240, 800};
  const CompactHeaderRect ltr_logical = ComputeCompactTopbarLogicalBounds(
      1280, 0, ltr_sidebar, true, false);
  const CompactHeaderRect rtl_logical = ComputeCompactTopbarLogicalBounds(
      1280, 0, rtl_sidebar, true, true);
  const CompactHeaderRect ltr_visual = MirrorCompactHeaderRect(ltr_logical, 1280, false);
  const CompactHeaderRect rtl_visual = MirrorCompactHeaderRect(rtl_logical, 1280, true);
  check(ltr_logical == (CompactHeaderRect{240, 0, 1040, 34}),
        "LTR docked sidebar leaves full web width [240, 1280) x 34");
  check(ltr_visual == (CompactHeaderRect{240, 0, 1040, 34}),
        "LTR visual matches logical");
  check(rtl_logical == (CompactHeaderRect{240, 0, 1040, 34}),
        "RTL logical mirrors cleanly via Views GetMirroredRect");
  check(rtl_visual == (CompactHeaderRect{0, 0, 1040, 34}),
        "RTL visual spans [0, 1040) to the left of the trailing sidebar");
  // Floating flyout does NOT shrink the full-width topbar.
  const CompactHeaderRect flyout_card{4, 4, 232, 792};
  const CompactHeaderRect flyout_bar = ComputeCompactTopbarLogicalBounds(
      1280, 0, ltr_sidebar, true, false, flyout_card);
  check(flyout_bar == (CompactHeaderRect{0, 0, 1280, 34}),
        "Floating flyout keeps full window width [0, 1280)");
  // Collapsed/no sidebar spans full window width.
  check(ComputeCompactTopbarLogicalBounds(1280, 8, {}, false, false) ==
            (CompactHeaderRect{0, 8, 1280, 34}),
        "Maximized collapsed sidebar spans [0, 1280) at y=8..42");

  // 5. Full-width 8 DIP top trigger band & Zen 150 DIP outside-window overshoot.
  for (bool maximized : {false, true}) {
    const int win_top = maximized ? 8 : 1;
    const int vis_top = ComputeCompactVisibleTopY(win_top, maximized);
    const CompactHeaderRect bar{240, vis_top, 1040, 34};
    const CompactHeaderRect trig = ComputeCompactRevealTriggerRect(bar, vis_top);
    check(trig == (CompactHeaderRect{240, vis_top, 1040, 8}),
          "Trigger spans full web width x 8 DIP");
    // Top-center and top-left of web area both trigger (NOT capsule-only).
    check(ShouldRevealCompactHeaderOnMouseHover(240, vis_top, vis_top, bar, false),
          "Leading edge of web area triggers reveal");
    check(ShouldRevealCompactHeaderOnMouseHover(700, vis_top + 7, vis_top, bar, false),
          "Top-center of web area triggers reveal");
    check(!ShouldRevealCompactHeaderOnMouseHover(700, vis_top + 8, vis_top, bar, false),
          "y == vis_top + 8 is below 8 DIP trigger band");
    check(!ShouldRevealCompactHeaderOnMouseHover(239, vis_top, vis_top, bar, false),
          "Over docked sidebar does not trigger topbar");
    check(!ShouldRevealCompactHeaderOnMouseHover(700, vis_top, vis_top, bar, true),
          "Mouse button held suppresses hover reveal");

    // Outside-window top overshoot (150 DIP above vis_top, 7 DIP initial slop).
    check(ShouldArmCompactTopOvershoot(233, vis_top - 1, vis_top, bar, false, true),
          "Initial exit honors 7 DIP leading slop");
    check(!ShouldArmCompactTopOvershoot(232, vis_top - 1, vis_top, bar, false, true),
          "8 DIP outside trigger does not arm overshoot");
    check(!ShouldArmCompactTopOvershoot(700, vis_top - 1, vis_top, bar, false, false),
          "Inactive window never arms overshoot");
    check(ShouldKeepCompactOutsideTopOvershoot(true, true, 10, vis_top - 150, vis_top, 1280),
          "Armed overshoot keeps open up to 150 DIP across full window width");
    check(!ShouldKeepCompactOutsideTopOvershoot(true, true, 10, vis_top - 151, vis_top, 1280),
          "151 DIP above window exits overshoot");
    check(!ShouldKeepCompactOutsideTopOvershoot(false, true, 700, vis_top - 10, vis_top, 1280),
          "Without crossing top edge, cursor above window never activates overshoot");
    check(!ShouldKeepCompactOutsideTopOvershoot(true, false, 700, vis_top - 10, vis_top, 1280),
          "Window deactivation cancels overshoot");
  }

  // 6. Hard geometry invariants across 36 frames (240Hz) + Split View.
  const CompactHeaderRect card_orig{240, 8, 1032, 784};
  const CompactHeaderRect split_a{240, 8, 512, 784};
  const CompactHeaderRect split_b{760, 8, 512, 784};
  const CompactHeaderRect full_bar{240, 0, 1040, 34};
  for (int step = 0; step <= 36; ++step) {
    const double p = EvalCompactEaseInOut(static_cast<double>(step) / 36.0);
    const CompactTopbarState st =
        step == 0 ? CompactTopbarState::kHidden
                  : (step == 36 ? CompactTopbarState::kVisible
                                : CompactTopbarState::kRevealing);
    const CompactFrameGeometry geom =
        ComputeCompactFrameGeometry(0, full_bar, p, st);
    const CompactCardClip clip = ComputeCompactCardClip(geom.edge_y, card_orig);
    const CompactCardClip ca = ComputeCompactCardClip(geom.edge_y, split_a);
    const CompactCardClip cb = ComputeCompactCardClip(geom.edge_y, split_b);

    // Web card bounds/origin never change; clip bottom == card bottom; shadow/caption lockstep.
    check(clip.clip_local.bottom() == card_orig.height,
          "CCV clip bottom stays anchored to card height");
    check(clip.visible_card_in_frame.bottom() == card_orig.bottom(),
          "Visible card bottom never shifts");
    check(clip.visible_card_in_frame.y == geom.edge_y,
          "Visible card top equals exact curtain edge_y");
    check(geom.caption_clip_local.bottom() == geom.edge_y - geom.visible_top_y,
          "Caption clip bottom equals exact exposed titlebar height");
    check(ca.visible_card_in_frame.y == cb.visible_card_in_frame.y &&
              ca.visible_card_in_frame.y == geom.edge_y,
          "Split View panes share exact edge_y");
    if (step == 0) {
      check(geom.edge_y == 8 && clip.cut == 0 && !geom.bar_visible &&
                !geom.buttons_interactive && geom.web_intercept_visual.IsEmpty(),
            "Hidden state has cut=0, bar hidden, no intercept");
    }
    if (step == 36) {
      check(geom.edge_y == 34 && clip.cut == 26 && geom.bar_visible &&
                geom.buttons_interactive &&
                geom.web_intercept_visual == full_bar,
            "Visible state has cut=26, edge_y=34, full bar intercept");
    }
  }
  // Hiding mid-flight STILL protects clipped web pixels while disabling buttons.
  const CompactFrameGeometry hiding_mid =
      ComputeCompactFrameGeometry(0, full_bar, 0.5, CompactTopbarState::kHiding);
  check(hiding_mid.edge_y == 21 && hiding_mid.bar_visible &&
            !hiding_mid.buttons_interactive &&
            hiding_mid.web_intercept_visual == (CompactHeaderRect{240, 0, 1040, 21}),
        "kHiding at 50% blocks clicks on clipped web [0, 21) while buttons are non-interactive");
  // RevealPending (200ms hover delay) exposes 0px and intercepts 0px.
  const CompactFrameGeometry pending =
      ComputeCompactFrameGeometry(0, full_bar, 0.0, CompactTopbarState::kRevealPending);
  check(pending.edge_y == 8 && !pending.bar_visible &&
            !pending.buttons_interactive && pending.web_intercept_visual.IsEmpty(),
        "kRevealPending keeps bar invisible and non-intercepting");
  // Tiny card fully clipped by curtain.
  const CompactCardClip tiny = ComputeCompactCardClip(34, {240, 8, 100, 20});
  check(tiny.fully_clipped && tiny.cut == 20, "Card shorter than cut reports fully_clipped");
  // Split header fade-out removes 6 DIP sliver before progress == 1.0.
  check(ComputeCompactSplitHeaderOpacity(0.0) == 1.0f &&
            ComputeCompactSplitHeaderOpacity(0.25) == 0.5f &&
            ComputeCompactSplitHeaderOpacity(0.5) == 0.0f &&
            ComputeCompactSplitHeaderOpacity(1.0) == 0.0f,
        "Split header fades smoothly to 0 by midpoint");

  // 7. Static strip reservation, Snap Layouts, and top toolbar caption height.
  check(!ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false, false, false),
        "Normal web page uses Zen curtain, not static strip");
  check(ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false, true, false) &&
            ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false, false, true),
        "Legacy HWND / Route D reserve static strip");
  check(!ShouldReserveStaticWinControlsStrip(true, true, true, false, false, false, true, true) &&
            !ShouldReserveStaticWinControlsStrip(true, true, false, true, false, false, true, true),
        "Toolbar visible or fullscreen disables static strip");
  const CompactHeaderRect ltr_cap{1142, 0, 138, 34};
  const CompactHeaderRect rtl_cap{0, 0, 138, 34};
  check(IsInWin11SnapLayoutsZone(true, true, ltr_cap, 34, 1000, 120, false) &&
            !IsInWin11SnapLayoutsZone(false, true, ltr_cap, 34, 1000, 120, false) &&
            !IsInWin11SnapLayoutsZone(true, false, ltr_cap, 34, 1000, 120, false) &&
            IsInWin11SnapLayoutsZone(true, true, rtl_cap, 34, 280, 120, true),
        "Win11 Snap Layouts keep-open works in LTR and RTL");
  check(ComputeTopToolbarCaptionHeight(0, 1) == 39 &&
            ComputeTopToolbarCaptionHeight(8, 8) == 40,
        "Top toolbar caption height stays aligned");

  std::printf("POLICY_PROBE_PASS checks=%d\n", g_checks);
  return 0;
}
"""
    src_path = tmp_path / "zen_policy_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "zen_policy_probe")
    assert "POLICY_PROBE_PASS checks=" in out, out


def run_curtain_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compiles and runs the REAL zan_compact_curtain.cc with mock ui::Layer,
    ui::LayerNinePatch, and views::View."""
    curtain_h = (ZAN_DIR / "zan_compact_curtain.h").read_text(encoding="utf-8")
    curtain_h_body = curtain_h[curtain_h.index("namespace zan {") : curtain_h.rindex("#endif")]
    curtain_h_body = curtain_h_body.replace("raw_ptr<", "base::raw_ptr<")
    curtain_cc = (ZAN_DIR / "zan_compact_curtain.cc").read_text(encoding="utf-8")
    body_start = curtain_cc.index("namespace zan {")
    curtain_body = curtain_cc[body_start:]

    src = f"""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "zan_compact_header_policy.h"
#include "zan_inset_corner_policy.h"

using SkColor = uint32_t;
using SkScalar = float;
inline constexpr SkColor SK_ColorBLACK = 0xFF000000u;
inline constexpr SkColor SK_ColorTRANSPARENT = 0x00000000u;
inline uint8_t SkColorGetR(SkColor c) {{ return (c >> 16) & 0xFF; }}
inline uint8_t SkColorGetG(SkColor c) {{ return (c >> 8) & 0xFF; }}
inline uint8_t SkColorGetB(SkColor c) {{ return c & 0xFF; }}
inline SkColor SkColorSetA(SkColor c, uint8_t a) {{ return (c & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24); }}
struct SkColor4f {{ static SkColor4f FromColor(SkColor) {{ return {{}}; }} }};
struct SkPoint {{ static SkPoint Make(float, float) {{ return {{}}; }} }};
struct SkRect {{ static SkRect MakeLTRB(float, float, float, float) {{ return {{}}; }} }};
struct SkRRect {{ static SkRRect MakeRectXY(SkRect, float, float) {{ return {{}}; }} }};
enum class SkClipOp {{ kDifference }};

namespace cc {{
struct DrawLooper {{ static constexpr int kOverrideAlphaFlag = 1; }};
struct DrawLooperBuilder {{
  void AddShadow(SkPoint, float, SkColor4f, int) {{}}
  int Detach() {{ return 0; }}
}};
struct PaintFlags {{
  enum Style {{ kFill_Style }};
  void setAntiAlias(bool) {{}}
  void setStyle(Style) {{}}
  void setColor(SkColor) {{}}
  void setLooper(int) {{}}
}};
struct PaintCanvas {{
  void save() {{}}
  void restore() {{}}
  void clipRRect(SkRRect, SkClipOp, bool) {{}}
  void drawRRect(SkRRect, PaintFlags) {{}}
}};
}}  // namespace cc

namespace base {{
template <class T> struct raw_ptr {{
  T* p = nullptr;
  raw_ptr() = default;
  raw_ptr(T* ptr) : p(ptr) {{}}
  raw_ptr(std::nullptr_t) : p(nullptr) {{}}
  T* get() const {{ return p; }}
  T* operator->() const {{ return p; }}
  operator T*() const {{ return p; }}
  explicit operator bool() const {{ return p != nullptr; }}
}};
template <class Sig>
struct RepeatingCallback {{
  std::function<Sig> fn;
  RepeatingCallback() = default;
  RepeatingCallback(const RepeatingCallback&) = default;
  RepeatingCallback(RepeatingCallback&&) = default;
  RepeatingCallback& operator=(const RepeatingCallback&) = default;
  RepeatingCallback& operator=(RepeatingCallback&&) = default;
  template <class F>
    requires (!std::is_same_v<std::decay_t<F>, RepeatingCallback>)
  RepeatingCallback(F&& f) : fn(std::forward<F>(f)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn); }}
  void Reset() {{ fn = nullptr; }}
  template <class... Args> void Run(Args&&... args) const {{
    if (fn) fn(std::forward<Args>(args)...);
  }}
}};
}}  // namespace base
using base::raw_ptr;

namespace gfx {{
struct Point {{
  int x_ = 0, y_ = 0;
  Point() = default;
  Point(int x, int y) : x_(x), y_(y) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
}};
struct Size {{
  int w_ = 0, h_ = 0;
  Size() = default;
  Size(int w, int h) : w_(w), h_(h) {{}}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
}};
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  int bottom() const {{ return y_ + h_; }}
  bool IsEmpty() const {{ return w_ <= 0 || h_ <= 0; }}
  void Outset(int d) {{ x_ -= d; y_ -= d; w_ += 2 * d; h_ += 2 * d; }}
  bool operator==(const Rect&) const = default;
}};
struct RoundedCornersF {{
  float ul = 0, ur = 0, lr = 0, ll = 0;
  RoundedCornersF() = default;
  explicit RoundedCornersF(float r) : ul(r), ur(r), lr(r), ll(r) {{}}
  bool IsEmpty() const {{ return ul == 0 && ur == 0 && lr == 0 && ll == 0; }}
  bool operator==(const RoundedCornersF&) const = default;
}};
struct Transform {{
  float ty = 0.0f;
  void Translate(float, float y) {{ ty += y; }}
  bool operator==(const Transform&) const = default;
}};
struct Canvas {{
  cc::PaintCanvas sk;
  cc::PaintCanvas* sk_canvas() {{ return &sk; }}
}};
struct ImageSkia {{}};
struct CanvasImageSource {{
  Size sz;
  explicit CanvasImageSource(const Size& s) : sz(s) {{}}
  virtual ~CanvasImageSource() = default;
  const Size& size() const {{ return sz; }}
  virtual void Draw(Canvas*) = 0;
  template <class T, class... Args>
  static ImageSkia MakeImageSkia(Args&&... args) {{
    T src(std::forward<Args>(args)...);
    Canvas c;
    src.Draw(&c);
    return ImageSkia{{}};
  }}
}};
}}  // namespace gfx

namespace ui {{
enum LayerType {{ LAYER_NOT_DRAWN, LAYER_TEXTURED, LAYER_NINE_PATCH }};
struct LayerNinePatch;
struct Layer {{
  LayerType t;
  bool fills_opaquely = true;
  bool masks_to_bounds = false;
  bool fast_rc = false;
  float op = 1.0f;
  gfx::Rect clip;
  gfx::RoundedCornersF rc;
  gfx::Transform tr;
  std::vector<Layer*> child_layers;
  int np_image_updates = 0;
  gfx::Rect np_aperture;
  gfx::Rect np_border;
  explicit Layer(LayerType type) : t(type) {{}}
  virtual ~Layer() = default;
  LayerType type() const {{ return t; }}
  void SetFillsBoundsOpaquely(bool v) {{ fills_opaquely = v; }}
  void SetMasksToBounds(bool v) {{ masks_to_bounds = v; }}
  bool GetMasksToBounds() const {{ return masks_to_bounds; }}
  void SetRoundedCornerRadius(const gfx::RoundedCornersF& r) {{ rc = r; }}
  const gfx::RoundedCornersF& rounded_corner_radii() const {{ return rc; }}
  void SetIsFastRoundedCorner(bool v) {{ fast_rc = v; }}
  bool is_fast_rounded_corner() const {{ return fast_rc; }}
  void SetOpacity(float v) {{ op = v; }}
  float opacity() const {{ return op; }}
  void SetClipRect(const gfx::Rect& r) {{ clip = r; }}
  const gfx::Rect& clip_rect() const {{ return clip; }}
  void SetTransform(const gfx::Transform& x) {{ tr = x; }}
  const std::vector<Layer*>& children() const {{ return child_layers; }}
  LayerNinePatch* AsNinePatch();
}};
struct LayerNinePatch : Layer {{
  LayerNinePatch() : Layer(LAYER_NINE_PATCH) {{}}
  void UpdateNinePatchLayerImage(const gfx::ImageSkia&) {{ ++np_image_updates; }}
  void UpdateNinePatchLayerAperture(const gfx::Rect& r) {{ np_aperture = r; }}
  void UpdateNinePatchLayerBorder(const gfx::Rect& r) {{ np_border = r; }}
}};
inline LayerNinePatch* Layer::AsNinePatch() {{
  return t == LAYER_NINE_PATCH ? static_cast<LayerNinePatch*>(this) : nullptr;
}}
}}  // namespace ui

namespace views {{
inline constexpr int kViewIgnoredByLayoutKey = 1;
struct View;
struct ViewObserver {{
  virtual ~ViewObserver() = default;
  virtual void OnViewBoundsChanged(View*) {{}}
  virtual void OnViewLayerBoundsSet(View*) {{}}
  virtual void OnViewVisibilityChanged(View*, View*, bool) {{}}
  virtual void OnViewIsDeleting(View*) {{}}
}};
struct ViewAccessibility {{ void SetIsInvisible(bool) {{}} }};
struct Widget;
struct View {{
  int id_ = 0;
  bool visible_ = true;
  bool events_ = true;
  bool clip_to_visible_ = false;
  int layer_create_count = 0;
  gfx::Rect bounds_;
  View* parent_ = nullptr;
  Widget* widget_ = nullptr;
  std::unique_ptr<ui::Layer> layer_;
  std::vector<std::unique_ptr<View>> owned_children_;
  std::vector<View*> child_ptrs_;
  std::vector<ViewObserver*> observers_;
  ViewAccessibility a11y_;
  ~View() {{
    // Match M159 ui/views/view.cc:284-333: children are destroyed before
    // notifying observers of the parent view.
    child_ptrs_.clear();
    owned_children_.clear();
    auto obs = observers_;
    for (auto* o : obs) o->OnViewIsDeleting(this);
  }}
  void DestroyChild(View* child) {{
    std::erase(child_ptrs_, child);
    std::erase_if(owned_children_,
                  [child](const std::unique_ptr<View>& p) {{ return p.get() == child; }});
  }}
  void SetID(int id) {{ id_ = id; }}
  int GetID() const {{ return id_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  bool GetVisible() const {{ return visible_; }}
  void SetCanProcessEventsWithinSubtree(bool v) {{ events_ = v; }}
  bool GetCanProcessEventsWithinSubtree() const {{ return events_; }}
  void SetProperty(int, bool) {{}}
  ViewAccessibility& GetViewAccessibility() {{ return a11y_; }}
  bool GetClipLayerToVisibleBounds() const {{ return clip_to_visible_; }}
  void SetPaintToLayer(ui::LayerType t) {{
    ++layer_create_count;
    layer_ = (t == ui::LAYER_NINE_PATCH)
                 ? std::unique_ptr<ui::Layer>(std::make_unique<ui::LayerNinePatch>())
                 : std::make_unique<ui::Layer>(t);
  }}
  void DestroyLayer() {{ layer_.reset(); }}
  ui::Layer* layer() {{ return layer_.get(); }}
  void SetBoundsRect(const gfx::Rect& r) {{ bounds_ = r; }}
  const gfx::Rect& bounds() const {{ return bounds_; }}
  int width() const {{ return bounds_.width(); }}
  int height() const {{ return bounds_.height(); }}
  const std::vector<View*>& children() const {{ return child_ptrs_; }}
  Widget* GetWidget() const {{ return widget_; }}
  template <class T> T* AddChildView(std::unique_ptr<T> v) {{
    T* raw = v.get();
    raw->parent_ = this;
    raw->widget_ = widget_;
    child_ptrs_.push_back(raw);
    owned_children_.push_back(std::move(v));
    return raw;
  }}
  View* GetViewByID(int id) {{
    if (id_ == id) return this;
    for (auto* c : child_ptrs_) {{
      if (View* f = c->GetViewByID(id)) return f;
    }}
    return nullptr;
  }}
  void AddObserver(ViewObserver* o) {{ observers_.push_back(o); }}
  void RemoveObserver(ViewObserver* o) {{ std::erase(observers_, o); }}
  static void ConvertPointToWidget(const View* v, gfx::Point* p) {{
    int x = 0, y = 0;
    while (v) {{ x += v->bounds_.x(); y += v->bounds_.y(); v = v->parent_; }}
    *p = gfx::Point(x, y);
  }}
}};
struct Widget {{
  View* root = nullptr;
  View* GetRootView() {{ return root; }}
}};
}}  // namespace views

namespace zan {{
class ZanInsetCornerMasks {{
 public:
  bool curtain_suppressed = false;
  void SetCurtainSuppressed(bool s) {{ curtain_suppressed = s; }}
}};
}}  // namespace zan

{curtain_h_body}
{curtain_body}

static int g_checks = 0;
static void check(bool cond, const char* msg) {{
  ++g_checks;
  if (!cond) {{
    std::fprintf(stderr, "FAIL: %s\\n", msg);
    std::exit(1);
  }}
}}

int main() {{
  using namespace zan;
  views::View root;
  views::Widget widget;
  widget.root = &root;
  root.widget_ = &widget;
  root.bounds_ = gfx::Rect(0, 0, 1280, 800);

  views::View* side_shadow = root.AddChildView(std::make_unique<views::View>());
  side_shadow->SetID(kZanCardSideShadowViewId);
  side_shadow->bounds_ = gfx::Rect(232, 0, 8, 800);
  side_shadow->SetPaintToLayer(ui::LAYER_TEXTURED);

  views::View* mcv = root.AddChildView(std::make_unique<views::View>());
  mcv->bounds_ = gfx::Rect(240, 0, 1040, 800);

  ZanInsetCornerMasks masks;
  ZanCompactCurtain curtain;
  curtain.AttachShadowToHost(mcv);
  views::View* shadow_view = mcv->children().front();
  views::View* ccv = mcv->AddChildView(std::make_unique<views::View>());
  ccv->bounds_ = gfx::Rect(0, 8, 1032, 784);
  views::View* empty_canvas = mcv->AddChildView(std::make_unique<views::View>());
  empty_canvas->bounds_ = gfx::Rect(0, 8, 1032, 784);
  empty_canvas->SetVisible(false);
  views::View* empty_ntp_host = mcv->AddChildView(std::make_unique<views::View>());
  empty_ntp_host->bounds_ = gfx::Rect(0, 8, 1032, 784);
  empty_ntp_host->SetVisible(false);
  empty_ntp_host->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
  ui::Layer remote_ntp_child(ui::LAYER_TEXTURED);
  remote_ntp_child.SetRoundedCornerRadius(gfx::RoundedCornersF(10.0f));
  empty_ntp_host->layer()->child_layers.push_back(&remote_ntp_child);

  gfx::RoundedCornersF last_ccv_radii(6.0f);
  int ccv_corner_calls = 0;
  curtain.SetHostDeps(&masks, nullptr, [&](views::View*, const gfx::RoundedCornersF& r) {{
    last_ccv_radii = r;
    ++ccv_corner_calls;
  }});

  const std::vector<ZanCompactCurtain::Target> single_targets = {{
      {{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(6.0f)}},
      {{empty_canvas, ZanCompactCurtain::TargetKind::kEmptyCanvas,
        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f)}},
      {{empty_ntp_host, ZanCompactCurtain::TargetKind::kEmptyNtpHost,
        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f)}},
  }};
  curtain.SetTargets(single_targets, /*is_in_split=*/false, /*draw_card_shadow=*/true,
                     10.0f, 0xFFEBEBEBu);

  // 1. Entering compact mode attaches LAYER_NOT_DRAWN once & suppresses inner CCV corners.
  curtain.UpdateEdge(/*compact_active=*/true, /*edge_y=*/8, /*progress=*/0.0);
  check(ccv->layer() && ccv->layer()->type() == ui::LAYER_NOT_DRAWN &&
            ccv->layer_create_count == 1,
        "CCV gets LAYER_NOT_DRAWN attached once on compact entry");
  check(curtain.IsSuppressingContainerCorners(ccv) && last_ccv_radii.IsEmpty(),
        "Inner CCV rounded corners suppressed to eliminate nested mask conflict");
  check(masks.curtain_suppressed, "ZanInsetCornerMasks suppressed while curtain owns shadow");
  check(shadow_view->GetVisible() && shadow_view->layer()->np_image_updates == 1 &&
            shadow_view->bounds() == gfx::Rect(-8, 0, 1048, 800),
        "Nine-patch shadow built once and positioned around visible card");

  // 2. 36-frame 240Hz sweep: 0 layer recreations, 0 nine-patch rebuilds, 0px CCV shift.
  for (int i = 0; i <= 36; ++i) {{
    const double p = EvalCompactEaseInOut(static_cast<double>(i) / 36.0);
    const int edge = 8 + static_cast<int>(std::lround(26.0 * p));
    curtain.UpdateEdge(true, edge, p);
    check(ccv->bounds() == gfx::Rect(0, 8, 1032, 784),
          "CCV layout bounds NEVER move during curtain animation");
    check(ccv->layer()->clip_rect() == gfx::Rect(0, edge - 8, 1032, 784 - (edge - 8)),
          "CCV clip_rect moves down smoothly in lockstep with edge_y");
    check(shadow_view->bounds() ==
              gfx::Rect(-8, edge - 8, 1048, 784 - (edge - 8) + 16),
          "Nine-patch shadow top tracks visible card top");
  }}
  check(ccv->layer_create_count == 1 && shadow_view->layer()->np_image_updates == 1,
        "Zero layer recreations and zero nine-patch raster rebuilds across 36 frames");
  check(std::fabs(side_shadow->layer()->tr.ty - 26.0f) < 1e-3f &&
            side_shadow->layer()->clip_rect() == gfx::Rect(0, 0, 8, 774),
        "Sidebar side shadow shifts +26 DIP and bottom-clips with zero repaint");

  // 3. Remote NTP child layer rounded corners cleared while active, restored on teardown.
  empty_ntp_host->SetVisible(true);
  curtain.UpdateEdge(true, 34, 1.0);
  check(remote_ntp_child.rounded_corner_radii().IsEmpty() &&
            empty_ntp_host->layer()->clip_rect() == gfx::Rect(0, 26, 1032, 758),
        "Remote NTP clips outer host and clears inner child rounded corners");

  // 4. Split drop preview mutual exclusion cleanly tears down & restores curtain.
  curtain.SetSplitDropPreviewActive(true);
  check(!curtain.IsActive() && !ccv->layer() && !masks.curtain_suppressed,
        "Split drop preview cleanly releases CCV layer ownership");
  curtain.SetSplitDropPreviewActive(false);
  check(curtain.IsActive() && ccv->layer() && ccv->layer()->clip_rect().y() == 26,
        "Exiting split drop preview re-attaches curtain cleanly");

  // 5. Split View: dual CCVs + split header fades out + divider clipped from top.
  views::View* ccv2 = mcv->AddChildView(std::make_unique<views::View>());
  ccv2->bounds_ = gfx::Rect(520, 8, 512, 784);
  views::View* split_hdr = ccv->AddChildView(std::make_unique<views::View>());
  split_hdr->SetID(0x5A414E53);
  split_hdr->bounds_ = gfx::Rect(0, 0, 512, 32);
  views::View* divider = mcv->AddChildView(std::make_unique<views::View>());
  divider->bounds_ = gfx::Rect(512, 8, 8, 784);
  curtain.SetHostDeps(&masks, divider, [&](views::View*, const gfx::RoundedCornersF& r) {{
    last_ccv_radii = r;
  }});
  const std::vector<ZanCompactCurtain::Target> split_targets = {{
      {{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
        gfx::RoundedCornersF(6.0f), gfx::RoundedCornersF(6.0f)}},
      {{ccv2, ZanCompactCurtain::TargetKind::kContentsContainer,
        gfx::RoundedCornersF(6.0f), gfx::RoundedCornersF(6.0f)}},
  }};
  curtain.SetTargets(split_targets, /*is_in_split=*/true, /*draw_card_shadow=*/false,
                     6.0f, 0xFFEBEBEBu);
  curtain.UpdateEdge(true, 34, 1.0);
  check(ccv->layer()->clip_rect().y() == 26 && ccv2->layer()->clip_rect().y() == 26 &&
            ccv->layer()->rounded_corner_radii() == gfx::RoundedCornersF(6.0f),
        "Split View clips both panes to shared edge_y with 6 DIP split radius");
  check(split_hdr->layer() && split_hdr->layer()->opacity() == 0.0f &&
            !split_hdr->GetCanProcessEventsWithinSubtree(),
        "Split header fades to 0 and disables input at progress==1.0");
  check(divider->layer() && divider->layer()->clip_rect() == gfx::Rect(0, 26, 8, 758),
        "Split divider is top-clipped below open titlebar");
  curtain.UpdateEdge(true, 8, 0.0);
  check(!split_hdr->layer() && split_hdr->GetCanProcessEventsWithinSubtree() &&
            !divider->layer(),
        "Returning to progress==0 restores split header and divider cleanly");

  // 6. Exiting compact mode restores inner CCV corners and clears layers.
  curtain.UpdateEdge(false, 8, 0.0);
  check(!ccv->layer() && !ccv2->layer() && last_ccv_radii == gfx::RoundedCornersF(6.0f),
        "Exiting compact mode destroys owned CCV layers and restores inner radii");

  // 7. P1-1: Texture NTP child view destroyed before host must not UAF, and
  //    observers must cover clipped_view / split_header / shadow_view_ / split_divider_ / host_.
  views::View* tex_ntp_host = mcv->AddChildView(std::make_unique<views::View>());
  tex_ntp_host->bounds_ = gfx::Rect(0, 8, 1032, 784);
  views::View* tex_ntp_child = tex_ntp_host->AddChildView(std::make_unique<views::View>());
  tex_ntp_child->bounds_ = gfx::Rect(0, 0, 1032, 784);
  tex_ntp_child->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
  curtain.SetTargets({{{{tex_ntp_host, ZanCompactCurtain::TargetKind::kEmptyNtpHost,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f)}}}},
                     /*is_in_split=*/false, /*draw_card_shadow=*/true,
                     10.0f, 0xFFEBEBEBu);
  curtain.UpdateEdge(true, 34, 1.0);
  check(!tex_ntp_child->observers_.empty() &&
            tex_ntp_child->layer()->clip_rect().y() == 26,
        "EmptyNtpHost child clipped_view is actively observed and clipped");
  // Destroy child while host survives (mirrors Windows zan_empty_ntp_controller.cc).
  tex_ntp_host->DestroyChild(tex_ntp_child);
  tex_ntp_child = nullptr;
  curtain.UpdateEdge(true, 24, 0.6);
  check(tex_ntp_host->layer() && tex_ntp_host->layer()->clip_rect().y() == 16,
        "After child deletion, next UpdateEdge cleanly falls back to host without UAF");
  curtain.UpdateEdge(false, 8, 0.0);

  // 8. P1-1: Callback re-entrancy inside set_container_corners_cb_ must not
  //    invalidate slots_ iteration or overwrite newer corner state.
  bool reentered = false;
  curtain.SetHostDeps(&masks, nullptr, [&](views::View* v, const gfx::RoundedCornersF& r) {{
    last_ccv_radii = r;
    if (!reentered && v == ccv && r.IsEmpty()) {{
      reentered = true;
      // Mutate targets & collapse re-entrantly from inside corner callback.
      curtain.SetTargets({{{{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
                            gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(6.0f)}}}},
                         false, true, 10.0f, 0xFFEBEBEBu);
      curtain.UpdateEdge(false, 8, 0.0);
    }}
  }});
  curtain.SetTargets({{{{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(6.0f)}},
                       {{ccv2, ZanCompactCurtain::TargetKind::kContentsContainer,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(6.0f)}}}},
                     false, true, 10.0f, 0xFFEBEBEBu);
  curtain.UpdateEdge(true, 34, 1.0);
  check(reentered && !curtain.IsActive() && last_ccv_radii == gfx::RoundedCornersF(6.0f),
        "Callback re-entrancy mutating slots_ and collapsing leaves restored corners intact");
  curtain.SetHostDeps(&masks, nullptr, [&](views::View*, const gfx::RoundedCornersF& r) {{
    last_ccv_radii = r;
  }});

  // 9. P2-1: Leaving Split View to single tab restores split_header, and
  //    pre-existing split_divider_ layer properties are saved and restored.
  divider->SetPaintToLayer(ui::LAYER_TEXTURED);
  divider->layer()->SetOpacity(0.65f);
  divider->layer()->SetMasksToBounds(false);
  divider->layer()->SetClipRect(gfx::Rect(1, 2, 3, 4));
  curtain.SetHostDeps(&masks, divider, [&](views::View*, const gfx::RoundedCornersF& r) {{
    last_ccv_radii = r;
  }});
  curtain.SetTargets(split_targets, /*is_in_split=*/true, /*draw_card_shadow=*/false,
                     6.0f, 0xFFEBEBEBu);
  curtain.UpdateEdge(true, 34, 1.0);
  check(split_hdr->layer() && split_hdr->layer()->opacity() == 0.0f &&
            !split_hdr->GetCanProcessEventsWithinSubtree(),
        "Split header hidden while in split mode at progress==1.0");
  check(!split_hdr->observers_.empty() && !divider->observers_.empty(),
        "split_header and split_divider_ are both observed while tracked");
  check(divider->layer()->GetMasksToBounds() &&
            divider->layer()->clip_rect() == gfx::Rect(0, 26, 8, 758) &&
            std::fabs(divider->layer()->opacity() - 0.65f) < 1e-3f,
        "Borrowed split_divider_ layer preserves original opacity while top-clipped");
  // Leave split directly to single tab keeping the same ccv while still expanded.
  curtain.SetTargets({{{{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(6.0f)}}}},
                     /*is_in_split=*/false, /*draw_card_shadow=*/true,
                     10.0f, 0xFFEBEBEBu);
  check(!split_hdr->layer() && split_hdr->GetCanProcessEventsWithinSubtree(),
        "Exiting Split View to single tab restores split_header opacity/layer/events");
  check(divider->layer() && std::fabs(divider->layer()->opacity() - 0.65f) < 1e-3f &&
            !divider->layer()->GetMasksToBounds() &&
            divider->layer()->clip_rect() == gfx::Rect(1, 2, 3, 4),
        "Borrowed split_divider_ layer restores exact original opacity/masks/clip_rect");

  // 10. P2-2: Small card NinePatch guard hides shadow_view_ when output_bounds < border.
  ccv->bounds_ = gfx::Rect(0, 8, 1032, 27);
  curtain.UpdateEdge(true, 34, 1.0);  // cut=26 -> visible h=1 -> shadow h=17 < border 36
  check(!shadow_view->GetVisible(),
        "NinePatch shadow hidden when outset height (17) < border height (36)");
  ccv->bounds_ = gfx::Rect(0, 8, 1032, 784);
  curtain.UpdateEdge(true, 34, 1.0);
  check(shadow_view->GetVisible(),
        "NinePatch shadow returns visible once card exceeds minimum border size");

  // 11. P2-3: Detach() + re-attach with identical radius & color rebuilds NinePatch image.
  curtain.Detach();
  views::View new_host;
  new_host.widget_ = &widget;
  new_host.bounds_ = gfx::Rect(240, 0, 1040, 800);
  curtain.AttachShadowToHost(&new_host);
  views::View* new_shadow = new_host.children().front();
  curtain.SetHostDeps(&masks, nullptr, [&](views::View*, const gfx::RoundedCornersF& r) {{
    last_ccv_radii = r;
  }});
  curtain.SetTargets({{{{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(6.0f)}}}},
                     false, true, 10.0f, 0xFFEBEBEBu);
  curtain.UpdateEdge(true, 34, 1.0);
  check(new_shadow->GetVisible() && new_shadow->layer()->np_image_updates == 1,
        "Re-attaching shadow_view_ after Detach uploads NinePatch image even with same key");
  // Deleting shadow_view_ and host_ while active must not UAF.
  new_host.DestroyChild(new_shadow);
  curtain.UpdateEdge(true, 20, 0.5);

  curtain.Detach();
  std::printf("CURTAIN_PROBE_PASS checks=%d\\n", g_checks);
  return 0;
}}
"""
    src_path = tmp_path / "curtain_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "curtain_probe")
    assert "CURTAIN_PROBE_PASS checks=" in out, out


def run_curtain_split_preview_interop_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compiles and runs BOTH real zan_compact_curtain.cc AND real
    zan_split_drop_preview.cc together to verify takeover ownership order,
    teardown handback, active_container deletion recovery, and attach failure
    rollback (Astra R1 P1-2)."""
    curtain_h = (ZAN_DIR / "zan_compact_curtain.h").read_text(encoding="utf-8")
    curtain_h_body = curtain_h[curtain_h.index("namespace zan {") : curtain_h.rindex("#endif")]
    curtain_h_body = curtain_h_body.replace("raw_ptr<", "base::raw_ptr<")
    curtain_cc = (ZAN_DIR / "zan_compact_curtain.cc").read_text(encoding="utf-8")
    curtain_body = curtain_cc[curtain_cc.index("namespace zan {") :]

    preview_h = (ZAN_DIR / "zan_split_drop_preview.h").read_text(encoding="utf-8")
    preview_h_body = preview_h[preview_h.index("namespace zan {") : preview_h.rindex("#endif")]
    preview_h_body = preview_h_body.replace("raw_ptr<", "base::raw_ptr<")
    preview_cc = (ZAN_DIR / "zan_split_drop_preview.cc").read_text(encoding="utf-8")
    preview_body = preview_cc[preview_cc.index("namespace zan {") :]

    src = f"""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "zan_compact_header_policy.h"
#include "zan_inset_corner_policy.h"
#include "zan_split_drop_preview_policy.h"

#define BUILDFLAG_IS_MAC 0
#define BUILDFLAG(x) BUILDFLAG_##x
#define FROM_HERE 0

using SkColor = uint32_t;
using SkScalar = float;
inline constexpr SkColor SK_ColorBLACK = 0xFF000000u;
inline constexpr SkColor SK_ColorTRANSPARENT = 0x00000000u;
inline uint8_t SkColorGetR(SkColor c) {{ return (c >> 16) & 0xFF; }}
inline uint8_t SkColorGetG(SkColor c) {{ return (c >> 8) & 0xFF; }}
inline uint8_t SkColorGetB(SkColor c) {{ return c & 0xFF; }}
inline SkColor SkColorSetA(SkColor c, uint8_t a) {{
  return (c & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
}}
struct SkColor4f {{ static SkColor4f FromColor(SkColor) {{ return {{}}; }} }};
struct SkPoint {{ static SkPoint Make(float, float) {{ return {{}}; }} }};
struct SkRect {{ static SkRect MakeLTRB(float, float, float, float) {{ return {{}}; }} }};
struct SkRRect {{ static SkRRect MakeRectXY(SkRect, float, float) {{ return {{}}; }} }};
enum class SkClipOp {{ kDifference }};

namespace cc {{
struct DrawLooper {{ static constexpr int kOverrideAlphaFlag = 1; }};
struct DrawLooperBuilder {{
  void AddShadow(SkPoint, float, SkColor4f, int) {{}}
  int Detach() {{ return 0; }}
}};
struct PaintFlags {{
  enum Style {{ kFill_Style, kStroke_Style }};
  void setAntiAlias(bool) {{}}
  void setStyle(Style) {{}}
  void setStrokeWidth(float) {{}}
  void setColor(SkColor) {{}}
  void setLooper(int) {{}}
}};
struct PaintCanvas {{
  void save() {{}}
  void restore() {{}}
  void clipRRect(SkRRect, SkClipOp, bool) {{}}
  void drawRRect(SkRRect, PaintFlags) {{}}
}};
}}  // namespace cc

namespace base {{
struct TimeDelta {{ int ms = 0; }};
constexpr TimeDelta Milliseconds(int ms) {{ return {{ms}}; }}
template <class T> struct raw_ptr {{
  T* p = nullptr;
  raw_ptr() = default;
  raw_ptr(T* ptr) : p(ptr) {{}}
  raw_ptr(std::nullptr_t) : p(nullptr) {{}}
  T* get() const {{ return p; }}
  T* operator->() const {{ return p; }}
  operator T*() const {{ return p; }}
  explicit operator bool() const {{ return p != nullptr; }}
}};
template <class Sig>
struct RepeatingCallback {{
  std::function<Sig> fn;
  RepeatingCallback() = default;
  RepeatingCallback(const RepeatingCallback&) = default;
  RepeatingCallback(RepeatingCallback&&) = default;
  RepeatingCallback& operator=(const RepeatingCallback&) = default;
  RepeatingCallback& operator=(RepeatingCallback&&) = default;
  template <class F>
    requires (!std::is_same_v<std::decay_t<F>, RepeatingCallback>)
  RepeatingCallback(F&& f) : fn(std::forward<F>(f)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn); }}
  void Reset() {{ fn = nullptr; }}
  template <class... Args> void Run(Args&&... args) const {{
    if (fn) fn(std::forward<Args>(args)...);
  }}
}};
template <class T> struct WeakPtr {{ T* p = nullptr; }};
template <class T> struct WeakPtrFactory {{
  T* p;
  explicit WeakPtrFactory(T* ptr) : p(ptr) {{}}
  WeakPtr<T> GetWeakPtr() {{ return {{p}}; }}
  void InvalidateWeakPtrs() {{}}
}};
template <class Method, class T>
std::function<void()> BindOnce(Method m, WeakPtr<T> w) {{
  return [m, w]() {{ if (w.p) (w.p->*m)(); }};
}}
struct SequencedTaskRunner {{
  static SequencedTaskRunner* GetCurrentDefault() {{
    static SequencedTaskRunner r;
    return &r;
  }}
  void PostTask(int, std::function<void()> fn) {{ if (fn) fn(); }}
}};
template <class Source, class Observer>
class ScopedObservation {{
 public:
  explicit ScopedObservation(Observer* o) : obs_(o) {{}}
  ~ScopedObservation() {{ Reset(); }}
  void Observe(Source* s) {{
    Reset();
    src_ = s;
    if (src_) src_->AddObserver(obs_);
  }}
  void Reset() {{
    if (src_) src_->RemoveObserver(obs_);
    src_ = nullptr;
  }}
 private:
  Observer* obs_;
  Source* src_ = nullptr;
}};
}}  // namespace base
using base::raw_ptr;

namespace gfx {{
namespace Animation {{
inline bool g_rich_anim = false;
inline bool ShouldRenderRichAnimation() {{ return g_rich_anim; }}
inline bool PrefersReducedMotion() {{ return false; }}
}}  // namespace Animation
namespace Tween {{
enum Type {{ EASE_IN, FAST_OUT_SLOW_IN }};
}}  // namespace Tween
struct Point {{
  int x_ = 0, y_ = 0;
  Point() = default;
  Point(int x, int y) : x_(x), y_(y) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
}};
struct Size {{
  int w_ = 0, h_ = 0;
  Size() = default;
  Size(int w, int h) : w_(w), h_(h) {{}}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
}};
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  Rect(const Point& o, const Size& s) : x_(o.x()), y_(o.y()), w_(s.width()), h_(s.height()) {{}}
  explicit Rect(const Size& s) : w_(s.width()), h_(s.height()) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  int bottom() const {{ return y_ + h_; }}
  Point origin() const {{ return Point(x_, y_); }}
  Size size() const {{ return Size(w_, h_); }}
  bool IsEmpty() const {{ return w_ <= 0 || h_ <= 0; }}
  void Outset(int d) {{ x_ -= d; y_ -= d; w_ += 2 * d; h_ += 2 * d; }}
  bool operator==(const Rect&) const = default;
}};
struct RoundedCornersF {{
  float ul = 0, ur = 0, lr = 0, ll = 0;
  RoundedCornersF() = default;
  explicit RoundedCornersF(float r) : ul(r), ur(r), lr(r), ll(r) {{}}
  float upper_left() const {{ return ul; }}
  bool IsEmpty() const {{ return ul == 0 && ur == 0 && lr == 0 && ll == 0; }}
  bool operator==(const RoundedCornersF&) const = default;
}};
struct Transform {{
  float tx = 0.0f, ty = 0.0f;
  void Translate(float x, float y) {{ tx += x; ty += y; }}
  bool operator==(const Transform&) const = default;
}};
struct Canvas {{
  cc::PaintCanvas sk;
  cc::PaintCanvas* sk_canvas() {{ return &sk; }}
}};
struct ImageSkia {{}};
struct CanvasImageSource {{
  Size sz;
  explicit CanvasImageSource(const Size& s) : sz(s) {{}}
  virtual ~CanvasImageSource() = default;
  const Size& size() const {{ return sz; }}
  virtual void Draw(Canvas*) = 0;
  template <class T, class... Args>
  static ImageSkia MakeImageSkia(Args&&... args) {{
    T src(std::forward<Args>(args)...);
    Canvas c;
    src.Draw(&c);
    return ImageSkia{{}};
  }}
}};
}}  // namespace gfx

namespace ui {{
enum LayerType {{ LAYER_NOT_DRAWN, LAYER_TEXTURED, LAYER_NINE_PATCH }};
struct LayerNinePatch;
struct LayerAnimationSequence;
struct LayerAnimationObserver {{
  virtual ~LayerAnimationObserver() = default;
  virtual void OnLayerAnimationEnded(LayerAnimationSequence*) = 0;
  virtual void OnLayerAnimationAborted(LayerAnimationSequence*) = 0;
  virtual void OnLayerAnimationScheduled(LayerAnimationSequence*) = 0;
  void StopObserving() {{}}
}};
struct LayerAnimationElement {{
  void set_tween_type(gfx::Tween::Type) {{}}
  static std::unique_ptr<LayerAnimationElement> CreateTransformElement(
      const gfx::Transform&, base::TimeDelta) {{
    return std::make_unique<LayerAnimationElement>();
  }}
  static std::unique_ptr<LayerAnimationElement> CreateOpacityElement(
      float, base::TimeDelta) {{
    return std::make_unique<LayerAnimationElement>();
  }}
}};
struct LayerAnimationSequence {{
  void AddElement(std::unique_ptr<LayerAnimationElement>) {{}}
  void AddObserver(LayerAnimationObserver*) {{}}
}};
struct LayerAnimator {{
  enum PreemptionStrategy {{ IMMEDIATELY_ANIMATE_TO_NEW_TARGET }};
  void set_preemption_strategy(PreemptionStrategy) {{}}
  void StartAnimation(LayerAnimationSequence* s) {{ delete s; }}
  void AbortAllAnimations() {{}}
}};
struct Layer {{
  LayerType t;
  Layer* parent_ = nullptr;
  gfx::Rect bounds_;
  bool fills_opaquely = true;
  bool masks_to_bounds = false;
  bool fast_rc = false;
  float op = 1.0f;
  gfx::Rect clip;
  gfx::RoundedCornersF rc;
  gfx::Transform tr;
  std::vector<Layer*> child_layers;
  LayerAnimator animator_;
  int np_image_updates = 0;
  gfx::Rect np_aperture;
  gfx::Rect np_border;
  explicit Layer(LayerType type) : t(type) {{}}
  virtual ~Layer() {{
    if (parent_) std::erase(parent_->child_layers, this);
    for (Layer* c : child_layers) c->parent_ = nullptr;
  }}
  static std::unique_ptr<Layer> Create(LayerType type) {{
    return std::make_unique<Layer>(type);
  }}
  LayerType type() const {{ return t; }}
  Layer* parent() const {{ return parent_; }}
  void Add(Layer* child) {{
    if (!child) return;
    if (child->parent_) std::erase(child->parent_->child_layers, child);
    child->parent_ = this;
    child_layers.push_back(child);
  }}
  void StackAbove(Layer*, Layer*) {{}}
  void SetBounds(const gfx::Rect& r) {{ bounds_ = r; }}
  const gfx::Rect& bounds() const {{ return bounds_; }}
  void SetFillsBoundsOpaquely(bool v) {{ fills_opaquely = v; }}
  void SetMasksToBounds(bool v) {{ masks_to_bounds = v; }}
  bool GetMasksToBounds() const {{ return masks_to_bounds; }}
  void SetRoundedCornerRadius(const gfx::RoundedCornersF& r) {{ rc = r; }}
  const gfx::RoundedCornersF& rounded_corner_radii() const {{ return rc; }}
  void SetIsFastRoundedCorner(bool v) {{ fast_rc = v; }}
  bool is_fast_rounded_corner() const {{ return fast_rc; }}
  void SetOpacity(float v) {{ op = v; }}
  float opacity() const {{ return op; }}
  void SetClipRect(const gfx::Rect& r) {{ clip = r; }}
  const gfx::Rect& clip_rect() const {{ return clip; }}
  void SetTransform(const gfx::Transform& x) {{ tr = x; }}
  const gfx::Transform& transform() const {{ return tr; }}
  const std::vector<Layer*>& children() const {{ return child_layers; }}
  LayerAnimator* GetAnimator() {{ return &animator_; }}
  LayerNinePatch* AsNinePatch();
}};
struct LayerNinePatch : Layer {{
  LayerNinePatch() : Layer(LAYER_NINE_PATCH) {{}}
  void UpdateNinePatchLayerImage(const gfx::ImageSkia&) {{ ++np_image_updates; }}
  void UpdateNinePatchLayerAperture(const gfx::Rect& r) {{ np_aperture = r; }}
  void UpdateNinePatchLayerBorder(const gfx::Rect& r) {{ np_border = r; }}
}};
inline LayerNinePatch* Layer::AsNinePatch() {{
  return t == LAYER_NINE_PATCH ? static_cast<LayerNinePatch*>(this) : nullptr;
}}
}}  // namespace ui

namespace views {{
inline constexpr int kViewIgnoredByLayoutKey = 1;
struct View;
struct ViewObserver {{
  virtual ~ViewObserver() = default;
  virtual void OnViewBoundsChanged(View*) {{}}
  virtual void OnViewLayerBoundsSet(View*) {{}}
  virtual void OnViewVisibilityChanged(View*, View*, bool) {{}}
  virtual void OnViewIsDeleting(View*) {{}}
}};
struct ViewAccessibility {{ void SetIsInvisible(bool) {{}} }};
struct Widget;
struct View {{
  int id_ = 0;
  bool visible_ = true;
  bool events_ = true;
  bool clip_to_visible_ = false;
  int layer_create_count = 0;
  int layer_destroy_count = 0;
  gfx::Rect bounds_;
  View* parent_ = nullptr;
  Widget* widget_ = nullptr;
  std::unique_ptr<ui::Layer> layer_;
  std::vector<std::unique_ptr<View>> owned_children_;
  std::vector<View*> child_ptrs_;
  std::vector<ViewObserver*> observers_;
  ViewAccessibility a11y_;
  virtual ~View() {{
    child_ptrs_.clear();
    owned_children_.clear();
    auto obs = observers_;
    for (auto* o : obs) o->OnViewIsDeleting(this);
  }}
  virtual void OnPaint(gfx::Canvas*) {{}}
  void SchedulePaint() {{}}
  void DestroyChild(View* child) {{
    std::erase(child_ptrs_, child);
    std::erase_if(owned_children_,
                  [child](const std::unique_ptr<View>& p) {{ return p.get() == child; }});
  }}
  void SetID(int id) {{ id_ = id; }}
  int GetID() const {{ return id_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  bool GetVisible() const {{ return visible_; }}
  void SetCanProcessEventsWithinSubtree(bool v) {{ events_ = v; }}
  bool GetCanProcessEventsWithinSubtree() const {{ return events_; }}
  void SetProperty(int, bool) {{}}
  ViewAccessibility& GetViewAccessibility() {{ return a11y_; }}
  bool GetClipLayerToVisibleBounds() const {{ return clip_to_visible_; }}
  ui::Layer* FindAncestorLayer() const {{
    for (View* p = parent_; p; p = p->parent_) {{
      if (p->layer_) return p->layer_.get();
    }}
    return nullptr;
  }}
  void SetPaintToLayer(ui::LayerType t) {{
    ++layer_create_count;
    layer_ = (t == ui::LAYER_NINE_PATCH)
                 ? std::unique_ptr<ui::Layer>(std::make_unique<ui::LayerNinePatch>())
                 : std::make_unique<ui::Layer>(t);
    layer_->SetBounds(bounds_);
    if (ui::Layer* p = FindAncestorLayer()) p->Add(layer_.get());
  }}
  void DestroyLayer() {{
    if (layer_) {{
      ++layer_destroy_count;
      layer_.reset();
    }}
  }}
  ui::Layer* layer() {{ return layer_.get(); }}
  void SetBoundsRect(const gfx::Rect& r) {{
    bounds_ = r;
    if (layer_) layer_->SetBounds(r);
  }}
  const gfx::Rect& bounds() const {{ return bounds_; }}
  int width() const {{ return bounds_.width(); }}
  int height() const {{ return bounds_.height(); }}
  const std::vector<View*>& children() const {{ return child_ptrs_; }}
  Widget* GetWidget() const {{ return widget_; }}
  template <class T> T* AddChildView(std::unique_ptr<T> v) {{
    T* raw = v.get();
    raw->parent_ = this;
    raw->widget_ = widget_;
    child_ptrs_.push_back(raw);
    owned_children_.push_back(std::move(v));
    return raw;
  }}
  View* GetViewByID(int id) {{
    if (id_ == id) return this;
    for (auto* c : child_ptrs_) {{
      if (View* f = c->GetViewByID(id)) return f;
    }}
    return nullptr;
  }}
  void AddObserver(ViewObserver* o) {{ observers_.push_back(o); }}
  void RemoveObserver(ViewObserver* o) {{ std::erase(observers_, o); }}
  static void ConvertPointToWidget(const View* v, gfx::Point* p) {{
    int x = 0, y = 0;
    while (v) {{ x += v->bounds_.x(); y += v->bounds_.y(); v = v->parent_; }}
    *p = gfx::Point(x, y);
  }}
}};
struct Widget {{
  View* root = nullptr;
  View* GetRootView() {{ return root; }}
}};
}}  // namespace views

namespace zan {{
class ZanInsetCornerMasks {{
 public:
  bool curtain_suppressed = false;
  bool preview_suppressed = false;
  void SetCurtainSuppressed(bool s) {{ curtain_suppressed = s; }}
  void SetPreviewSuppressed(bool s) {{ preview_suppressed = s; }}
}};
}}  // namespace zan

{curtain_h_body}
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
{preview_h_body}
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
{curtain_body}
{preview_body}

static int g_checks = 0;
static void check(bool cond, const char* msg) {{
  ++g_checks;
  if (!cond) {{
    std::fprintf(stderr, "FAIL: %s\\n", msg);
    std::exit(1);
  }}
}}

int main() {{
  using namespace zan;
  views::View root;
  views::Widget widget;
  widget.root = &root;
  root.widget_ = &widget;
  root.bounds_ = gfx::Rect(0, 0, 1280, 800);
  root.SetPaintToLayer(ui::LAYER_NOT_DRAWN);

  views::View* mcv = root.AddChildView(std::make_unique<views::View>());
  mcv->bounds_ = gfx::Rect(240, 0, 1040, 800);
  views::View* ccv = mcv->AddChildView(std::make_unique<views::View>());
  ccv->bounds_ = gfx::Rect(0, 8, 1032, 784);

  ZanInsetCornerMasks masks;
  ZanCompactCurtain curtain;
  ZanSplitDropPreviewController preview;

  gfx::RoundedCornersF last_corners(10.0f);
  auto set_corners = [&](views::View*, const gfx::RoundedCornersF& r) {{
    last_corners = r;
  }};

  curtain.AttachShadowToHost(mcv);
  curtain.SetHostDeps(&masks, nullptr, set_corners);
  preview.AttachToHost(mcv, &masks, set_corners);
  views::View* ph = mcv->children().back();

  std::vector<bool> active_events;
  preview.SetActiveChangedCallback([&](bool active) {{
    active_events.push_back(active);
    curtain.SetSplitDropPreviewActive(active);
  }});

  curtain.SetTargets({{{{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f)}}}},
                     false, true, 10.0f, 0xFFEBEBEBu);
  curtain.UpdateEdge(true, 34, 1.0);
  check(curtain.IsActive() && ccv->layer() && ccv->layer()->clip_rect().y() == 26 &&
            masks.curtain_suppressed,
        "Curtain starts active and owns CCV layer");

  // 1. Preview takes over while curtain is active: curtain MUST release BEFORE
  //    preview attaches its layer so preview's layer survives intact!
  preview.SetTarget(SplitDropPreviewTarget::kRight, /*suppress_animation=*/true,
                    ccv, ccv->bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(!curtain.IsActive() && preview.IsActive(),
        "Preview suppresses curtain cleanly");
  check(ccv->layer() != nullptr && ccv->layer()->parent() != nullptr &&
            ccv->layer()->parent() != root.layer(),
        "Preview container layer is ALIVE and reparented inside slide_clip_layer_");
  check(ccv->layer()->transform().tx > 0.0f && masks.preview_suppressed &&
            !masks.curtain_suppressed,
        "Preview counter-translate and corner mask suppression are active");
  check(active_events.size() == 1 && active_events[0] == true,
        "ActiveChangedCallback fired true exactly once");

  // 2. Preview ends -> curtain cleanly resumes ownership & re-applies clip.
  preview.SetTarget(SplitDropPreviewTarget::kNone, /*suppress_animation=*/true,
                    ccv, ccv->bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(!preview.IsActive() && curtain.IsActive() && ccv->layer() &&
            ccv->layer()->clip_rect().y() == 26 &&
            masks.curtain_suppressed && !masks.preview_suppressed,
        "Ending preview restores curtain ownership cleanly");
  check(active_events.size() == 2 && active_events[1] == false,
        "ActiveChangedCallback fired false cleanly on teardown");

  // 3. Mid-preview deletion of active_container MUST notify Run(false) so
  //    curtain is not permanently stuck suppressed.
  views::View* ccv_keep = mcv->AddChildView(std::make_unique<views::View>());
  ccv_keep->bounds_ = gfx::Rect(0, 8, 1032, 784);
  curtain.SetTargets({{{{ccv, ZanCompactCurtain::TargetKind::kContentsContainer,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f)}},
                       {{ccv_keep, ZanCompactCurtain::TargetKind::kContentsContainer,
                        gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f)}}}},
                     false, true, 10.0f, 0xFFEBEBEBu);
  preview.SetTarget(SplitDropPreviewTarget::kLeft, true, ccv, ccv->bounds(), 8,
                    gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f),
                    0xFFEBEBEBu);
  check(!curtain.IsActive() && preview.IsActive() && active_events.size() == 3,
        "Second preview takeover suppresses curtain");
  mcv->DestroyChild(ccv);
  ccv = nullptr;
  check(!preview.IsActive() && curtain.IsActive() &&
            active_events.size() == 4 && active_events[3] == false,
        "Deleting active_container mid-preview fires Run(false) and revives curtain");
  check(!ph->GetVisible() && ph->children()[0]->layer()->opacity() == 0.0f &&
            ph->children()[1]->layer()->opacity() == 0.0f,
        "Deleting active_container mid-preview hides placeholders cleanly");
  check(ccv_keep->layer() && ccv_keep->layer()->clip_rect().y() == 26,
        "Surviving target is re-clipped by revived curtain");

  // 4. Attach failure rollback (detached container with no ancestor layer):
  //    preview cleans up owned layer, clears target, hides placeholders, and
  //    rolls back Run(false) so curtain stays active without corrupting its layer.
  views::View detached_ccv;
  detached_ccv.bounds_ = gfx::Rect(0, 8, 1032, 784);
  preview.SetTarget(SplitDropPreviewTarget::kRight, true, &detached_ccv,
                    detached_ccv.bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(!detached_ccv.layer() && !preview.IsActive() && curtain.IsActive() &&
            !ph->GetVisible() && ph->children()[0]->layer()->opacity() == 0.0f &&
            ph->children()[1]->layer()->opacity() == 0.0f &&
            active_events.size() == 6 && active_events[4] == true &&
            active_events[5] == false,
        "Attach failure clears target, hides placeholders, and rolls back Run(false)");
  preview.SetTarget(SplitDropPreviewTarget::kNone, true, &detached_ccv,
                    detached_ccv.bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(!preview.IsActive() && !ph->GetVisible(),
        "Follow-up kNone after attach failure keeps preview inactive and placeholders hidden");

  // 5. Attach failure when curtain ALSO targets the same detached view:
  //    curtain's revived layer must keep tx==0 and cut==26 untouched.
  using Kind = ZanCompactCurtain::TargetKind;
  auto make_target = [](views::View* v, float r) {{
    return ZanCompactCurtain::Target{{v, Kind::kContentsContainer,
                                      gfx::RoundedCornersF(10.0f),
                                      gfx::RoundedCornersF(r)}};
  }};
  curtain.SetTargets({{make_target(&detached_ccv, 6.0f)}}, false, false, 10.0f, 0xFFEBEBEBu);
  preview.SetTarget(SplitDropPreviewTarget::kRight, true, &detached_ccv,
                    detached_ccv.bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(!preview.IsActive() && curtain.IsActive() && !ph->GetVisible() &&
            detached_ccv.layer() && detached_ccv.layer()->transform().tx == 0.0f &&
            detached_ccv.layer()->clip_rect().y() == 26,
        "Same-view attach failure leaves curtain's revived layer untouched (tx=0, cut=26)");
  preview.SetTarget(SplitDropPreviewTarget::kNone, true, &detached_ccv,
                    detached_ccv.bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(detached_ccv.layer() && detached_ccv.layer()->transform().tx == 0.0f,
        "Follow-up kNone on same-view failure leaves tx=0 intact");
  // Also test the animated SetTarget branch failing EnsureLayersAttached().
  gfx::Animation::g_rich_anim = true;
  preview.SetTarget(SplitDropPreviewTarget::kRight, /*suppress_animation=*/false,
                    &detached_ccv, detached_ccv.bounds(), 8,
                    gfx::RoundedCornersF(10.0f), gfx::RoundedCornersF(10.0f),
                    0xFFEBEBEBu);
  gfx::Animation::g_rich_anim = false;
  check(!preview.IsActive() && curtain.IsActive() && !ph->GetVisible() &&
            detached_ccv.layer() && detached_ccv.layer()->transform().tx == 0.0f &&
            detached_ccv.layer()->clip_rect().y() == 26,
        "Animated-branch attach failure also clears target, hides placeholders, and keeps curtain layer intact");

  // 6. Detach while preview is active fires paired Run(false) and revives curtain.
  curtain.SetTargets({{make_target(ccv_keep, 6.0f)}}, false, true, 10.0f, 0xFFEBEBEBu);
  preview.SetTarget(SplitDropPreviewTarget::kRight, true, ccv_keep,
                    ccv_keep->bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  const size_t ev_before_detach = active_events.size();
  preview.Detach();
  check(active_events.size() == ev_before_detach + 1 && !active_events.back() &&
            curtain.IsActive(),
        "preview.Detach() while active fires Run(false) and revives curtain");
  curtain.Detach();

  // 7. Re-entrant corner callback epoch invalidation + isolated death tracker
  //    (Astra R2 P1: mode 0 destroys B, mode 1 Detach()+rebind B(9), mode 2 SetTargets B(9)).
  for (int mode = 0; mode < 3; ++mode) {{
    views::View box;
    views::View* a = box.AddChildView(std::make_unique<views::View>());
    views::View* b = box.AddChildView(std::make_unique<views::View>());
    a->bounds_ = b->bounds_ = gfx::Rect(0, 8, 1032, 784);
    ZanCompactCurtain c;
    bool once = false;
    std::vector<float> b_radii;
    auto bcb = [&](views::View* v, const gfx::RoundedCornersF& r) {{
      if (v == b) b_radii.push_back(r.ul);
    }};
    c.SetHostDeps(nullptr, nullptr, [&](views::View* v, const gfx::RoundedCornersF& r) {{
      if (v == b && once) bcb(v, r);
      if (v != a || r.IsEmpty() || once) return;
      once = true;
      if (mode == 0) {{
        box.DestroyChild(b);
        b = nullptr;
        return;
      }}
      if (mode == 1) {{
        c.Detach();
        c.SetHostDeps(nullptr, nullptr, bcb);
      }}
      c.SetTargets({{make_target(b, 9.0f)}}, false, false, 10.0f, 0xFFEBEBEBu);
      c.UpdateEdge(true, 34, 1.0);
      c.UpdateEdge(false, 8, 0.0);
    }});
    c.SetTargets({{make_target(a, 6.0f), make_target(b, 6.0f)}}, true, false, 10.0f, 0xFFEBEBEBu);
    c.UpdateEdge(true, 34, 1.0);
    c.UpdateEdge(false, 8, 0.0);
    check(once, "Re-entrant A callback ran");
    if (mode == 0) {{
      check(b_radii.empty(), "Destroyed sibling B receives no stale callback");
    }} else {{
      check(!b_radii.empty() && b_radii.back() == 9.0f &&
                std::find(b_radii.begin(), b_radii.end(), 6.0f) == b_radii.end(),
            "Re-bound B ends at 9.0 without any stale 6.0 delivery");
      check(b->observers_.size() == 1,
            "B retains its long-lived curtain observer after outer FlushPendingCorners exits");
    }}
    c.Detach();
  }}

  // 8. Re-entrant UpdateEdge / SetTargets / SetHostDeps / OnViewBoundsChanged
  //    during A's callback must never drop sibling B's corner delivery or leak
  //    old corner_masks_ suppression (Astra R3 edge.py modes 0..6).
  for (int mode = 0; mode < 7; ++mode) {{
    views::View box;
    views::View* a = box.AddChildView(std::make_unique<views::View>());
    views::View* b = box.AddChildView(std::make_unique<views::View>());
    a->bounds_ = b->bounds_ = gfx::Rect(0, 8, 512, 784);
    ZanInsetCornerMasks m1, m2;
    ZanCompactCurtain c;
    bool once = false;
    float last_b = 6.0f;
    int b_calls = 0, new_calls = 0;
    auto bind2 = [&](views::View* v, const gfx::RoundedCornersF& r) {{
      if (v == b) {{ ++new_calls; ++b_calls; last_b = r.ul; }}
    }};
    auto targets = std::vector<ZanCompactCurtain::Target>{{make_target(a, 6.0f), make_target(b, 6.0f)}};
    c.SetHostDeps(&m1, nullptr, [&](views::View* v, const gfx::RoundedCornersF& r) {{
      if (v == b) {{ last_b = r.ul; ++b_calls; }}
      const bool on_restore = (mode == 1 || mode == 3);
      if (v != a || (r.IsEmpty() == on_restore) || once) return;
      once = true;
      if (mode <= 1) c.UpdateEdge(!on_restore, on_restore ? 8 : 30, on_restore ? 0.0 : 0.85);
      if (mode == 2 || mode == 3) c.SetTargets(targets, true, false, 10.0f, 0xFFEBEBEBu);
      if (mode == 4) c.SetHostDeps(&m2, nullptr, bind2);
      if (mode == 5 || mode == 6) {{
        b->bounds_ = gfx::Rect(0, 8, 512, mode == 5 ? 600 : 0);
        c.OnViewBoundsChanged(b);
      }}
    }});
    c.SetTargets(targets, mode != 4, mode == 4, 10.0f, 0xFFEBEBEBu);
    c.UpdateEdge(true, 34, 1.0);
    if (mode == 1 || mode == 3) c.UpdateEdge(false, 8, 0.0);
    c.UpdateEdge(c.IsActive(), c.IsActive() ? 29 : 8, c.IsActive() ? 0.8 : 0.0);
    check(once, "Edge re-entrancy callback ran");
    const bool expect_suppressed = (mode == 0 || mode == 2 || mode == 4 || mode == 5);
    check(c.IsSuppressingContainerCorners(b) == expect_suppressed,
          "Sibling B suppression state matches expected mode");
    check(last_b == (expect_suppressed ? 0.0f : 6.0f) && b_calls >= 1,
          "Sibling B receives its final corner radius without being dropped");
    if (mode == 4) {{
      check(new_calls == 1 && !m1.curtain_suppressed && m2.curtain_suppressed,
            "SetHostDeps swaps corner_masks_ cleanly and delivers pending B to new callback");
    }}
    c.Detach();
    if (mode == 4) {{
      check(!m1.curtain_suppressed && !m2.curtain_suppressed,
            "Detach clears swapped corner_masks_ suppression without leaking old mask");
    }}
  }}

  std::printf("CURTAIN_PREVIEW_INTEROP_PASS checks=%d\\n", g_checks);
  return 0;
}}
"""
    src_path = tmp_path / "curtain_preview_interop_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "curtain_preview_interop_probe")
    print(out)
    assert "CURTAIN_PREVIEW_INTEROP_PASS checks=" in out, out


def run_zen_hooks_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    hooks_src = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
    for sym in (
        "SetWinStaticControlsStripActiveForBrowser",
        "IsWinStaticControlsStripActiveForBrowser",
        "RegisterCompactCurtainHandler",
        "UnregisterCompactCurtainHandler",
        "UpdateCompactCurtainForBrowser",
        "SetCompactInterceptRectForBrowser",
        "IsPointInCompactInterceptRectForBrowser",
    ):
        assert sym in hooks_src, f"missing {sym} in zan_hooks.cc"
    assert "WinStaticControlsStripActive().erase(browser);" in hooks_src
    assert "CompactCurtainHandlers().erase(browser);" in hooks_src
    assert "CompactInterceptRects().erase(browser);" in hooks_src

    s_map = hooks_src.index("std::set<const BrowserWindowInterface*>& WinStaticControlsStripActive()")
    e_map = hooks_src.index("const Profile*& PendingMemberProfile()", s_map)
    s_fn = hooks_src.index("void SetWinStaticControlsStripActiveForBrowser(")
    e_fn = hooks_src.index("}  // namespace zan", s_fn)

    probe = f"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <utility>
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"

struct BrowserWindowInterface {{ virtual ~BrowserWindowInterface() = default; }};
namespace base {{
template <typename T>
class NoDestructor {{ public: T& operator*() {{ return v_; }} private: T v_; }};
template <typename Sig> class RepeatingCallback;
template <typename R, typename... Args>
class RepeatingCallback<R(Args...)> {{
 public:
  RepeatingCallback() = default;
  RepeatingCallback(std::function<R(Args...)> fn) : fn_(std::move(fn)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn_); }}
  R Run(Args... args) const {{ return fn_(std::forward<Args>(args)...); }}
 private:
  std::function<R(Args...)> fn_;
}};
}}  // namespace base

namespace zan {{
using CompactCurtainCallback = base::RepeatingCallback<void(bool, int, double)>;
{hooks_src[s_map:e_map]}
{hooks_src[s_fn:e_fn]}
}}  // namespace zan

int main() {{
  BrowserWindowInterface b1, b2;
  assert(!zan::IsWinStaticControlsStripActiveForBrowser(&b1));
  zan::SetWinStaticControlsStripActiveForBrowser(&b1, true);
  assert(zan::IsWinStaticControlsStripActiveForBrowser(&b1));
  assert(!zan::IsWinStaticControlsStripActiveForBrowser(&b2));
  zan::SetWinStaticControlsStripActiveForBrowser(&b1, false);
  assert(!zan::IsWinStaticControlsStripActiveForBrowser(&b1));

  bool got_active = false;
  int got_edge = 0;
  double got_prog = 0.0;
  int calls = 0;
  const uint64_t tok1 = zan::RegisterCompactCurtainHandler(
      &b1, std::function<void(bool, int, double)>([&](bool a, int e, double p) {{
        got_active = a; got_edge = e; got_prog = p; ++calls;
      }}));
  assert(tok1 > 0);
  zan::UpdateCompactCurtainForBrowser(&b1, true, 34, 1.0);
  assert(calls == 1 && got_active && got_edge == 34 && got_prog == 1.0);
  // Stale token unregister must not remove a newer registration.
  const uint64_t tok2 = zan::RegisterCompactCurtainHandler(
      &b1, std::function<void(bool, int, double)>([&](bool a, int e, double p) {{
        got_active = a; got_edge = e; got_prog = p; calls += 10;
      }}));
  zan::UnregisterCompactCurtainHandler(&b1, tok1);
  zan::UpdateCompactCurtainForBrowser(&b1, false, 8, 0.0);
  assert(calls == 11 && !got_active && got_edge == 8);
  zan::UnregisterCompactCurtainHandler(&b1, tok2);
  zan::UpdateCompactCurtainForBrowser(&b1, true, 20, 0.5);
  assert(calls == 11);

  assert(!zan::IsPointInCompactInterceptRectForBrowser(&b1, 300, 15));
  zan::SetCompactInterceptRectForBrowser(&b1, {{260, 0, 1020, 34}});
  assert(zan::IsPointInCompactInterceptRectForBrowser(&b1, 300, 15));
  assert(!zan::IsPointInCompactInterceptRectForBrowser(&b1, 300, 35));
  assert(!zan::IsPointInCompactInterceptRectForBrowser(&b2, 300, 15));
  zan::SetCompactInterceptRectForBrowser(&b1, {{}});
  assert(!zan::IsPointInCompactInterceptRectForBrowser(&b1, 300, 15));

  std::printf("ZEN_COMPACT_HOOKS_PROBE_PASS\\n");
  return 0;
}}
"""
    cc_path = tmp_path / "zen_hooks_probe.cc"
    cc_path.write_text(probe, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, tmp_path / "zen_hooks_probe")
    print(out)
    assert "ZEN_COMPACT_HOOKS_PROBE_PASS" in out


def main() -> None:
    compiler = cxx_compiler()
    with tempfile.TemporaryDirectory(prefix="zan_compact_hdr_") as td:
        td_path = pathlib.Path(td)
        run_policy_probe(compiler, td_path)
        run_extracted_descent_and_snap_probes(compiler, td_path)
        run_capsule_lifecycle_and_layout_probe(compiler, td_path)
        run_caption_contrast_probe(compiler, td_path)
        run_compact_topbar_opaque_and_acrylic_probe(compiler, td_path)
        run_child_hwnd_obstruction_hooks_probe(compiler, td_path)
        run_zen_policy_probe(compiler, td_path)
        run_curtain_probe(compiler, td_path)
        run_curtain_split_preview_interop_probe(compiler, td_path)
        run_zen_hooks_probe(compiler, td_path)
    print("COMPACT_HEADER_POLICY_TEST_PASS")


if __name__ == "__main__":
    main()
