#!/usr/bin/env python3
"""Offline C++20 regression test for Windows Compact Header policy, Aura targeter
lifecycle across M159 frame replacement, Snap Layouts live re-adjudication, and
LTR/RTL symmetry.

Compiles and executes three layers under `-std=c++20 -Wall -Wextra -Werror`
(plus ASan/UBSan on POSIX):
  1. Pure `zan_compact_header_policy.h`:
     - Upward/left/right/downward cursor exits, nonzero WindowTopY, empty rect.
     - Mirrored LTR & RTL pair for `ComputeCompactHeaderLogicalBounds` +
       `MirrorCompactHeaderRect` (verifying RTL 240 DIP sidebar in 1280 DIP
       window produces 1040 DIP header at visual `[0, 1040)`, never width 0!).
     - Mirrored LTR & RTL pair for `IsInWin11SnapLayoutsZone`.
     - `ShouldRunCompactHoverExitWatchdog` & `ComputeCompactSlideOffsetY`.
  2. Real extracted `BrowserView::ShouldDescendIntoChildForEventHandling`
     Windows Compact Header descent guard (wired into an M159-accurate
     `aura::WindowTargeter::SubtreeCanAcceptEvent` harness):
     - Leaves the window's existing `WindowTargeter` completely untouched
       (clipped insets, equal-width shifted insets, custom event routing, outer
       `ScopedWindowTargeter` all preserved).
     - Handles M159 `SetFrameView` rebuilds, LTR/RTL mirroring, slide-out
       click passthrough (`visible=1, revealed=0`), and hidden passthrough.
  3. Real extracted `BrowserFrameViewWin::ZanCompactHoverMonitor` (`OnEvent`,
     `EvaluateLiveCursorShouldKeepOpen`, `OnHideTimerFired`, `CheckCompactExit`):
     - Replays Astra R1's exact Snap Layouts sequence: browser mouse move at
       `y=42` arms `hide_timer_`, cursor moves into external Snap flyout at
       `y=60` -> `CheckCompactExit()` stops `hide_timer_` (`timer_still_armed=0`),
       AND even if `OnHideTimerFired()` fires directly while cursor is in Snap,
       live re-adjudication keeps the header open; leaving Snap hides it.
"""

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
#include <cmath>
#include <initializer_list>
#include <cstdio>
#include <cstdlib>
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
  check(CompactSlideTravel(32, 0, 4) == 32 &&
        CompactSlideTravel(32, 1, 4) == 36 &&
        CompactSlideTravel(44, 1, 4) == 48 &&
        CompactSlideTravel(56, 1, 4) == 60, "Bare, partial and full cutout travel");
  for (bool rtl : {false, true}) {
    CompactHeaderRect region{rtl ? 1040 : 0, 0, 240, 800};
    CompactHeaderRect flyout{rtl ? 1044 : 4, 4, 232, 792};
    check(ComputeCompactHeaderLogicalBounds(1280, 1, 32, region, true, rtl,
                                           false, flyout).x == 236,
          "Flyout stops at the card, excluding the resize strip");
    check(ComputeCompactHeaderLogicalBounds(1280, 1, 32, region, true, rtl).x == 240,
          "Docked sidebar owns the seam");
    check(ComputeCompactHeaderLogicalBounds(1280, 1, 32, region, true, rtl,
                                           true, flyout).x == 0,
          "Trailing flyout keeps the full caption strip");
  }
  check(ComputeEmptyNtpTopClipPx(8, 0, 1, 600) == 0, "hidden or fullscreen");
  check(ComputeEmptyNtpTopClipPx(-8, 0, 1, 600) == 0, "hidden with negative origin");
  check(ComputeEmptyNtpTopClipPx(32, 32, 1, 600) == 0, "touching edges");
  check(ComputeEmptyNtpTopClipPx(40, 32, 1, 600) == 0, "no overlap");
  check(ComputeEmptyNtpTopClipPx(8, 32, 1, 600) == 24, "100%");
  check(ComputeEmptyNtpTopClipPx(8, 32, 1.25f, 600) == 30, "125%");
  check(ComputeEmptyNtpTopClipPx(8, 32, 1.5f, 600) == 36, "150%");
  check(ComputeEmptyNtpTopClipPx(8, 32, 2, 600) == 48, "200%");
  check(ComputeEmptyNtpTopClipPx(8, 40, 1.5f, 600) == 48, "nonzero offset");
  check(ComputeEmptyNtpTopClipPx(9, 33, 1.25f, 600) == 31, "enclosing edges");
  check(ComputeEmptyNtpTopClipPx(8, 32, 2, 10) == 10, "tiny window");
  check(ComputeEmptyNtpTopClipPx(8, 32, 1, 0) == 0, "empty height");
  check(ComputeEmptyNtpTopClipPx(8, 32, 1, -1) == 0, "negative height");
  check(ComputeEmptyNtpTopClipPx(8, 32, 0, 600) == 0, "invalid scale");
  const CompactHeaderRect bar{240, 0, 1040, 38};
  const CompactHeaderRect cap_btns{1142, 0, 138, 38};

  static_assert(ComputeCompactMouseRevealEdgeY(0) == 0);
  static_assert(ComputeCompactMouseRevealEdgeY(1) == 0);
  static_assert(ComputeCompactMouseRevealEdgeY(8) == 8);
  // M160 maximized and restored frames both start the page at y=8.
  for (int top : {0, 1, 8}) {
    const int first = top == 8 ? 8 : 0;
    const int last = top == 8 ? 15 : 7;
    for (int y = first - 1; y <= last + 1; ++y) {
      check(ShouldRevealCompactHeaderOnMouseHover(600, y, top, bar, false) ==
                (first <= y && y <= last), "Reveal only on the exposed bezel");
      check(!ShouldRevealCompactHeaderOnMouseHover(600, y, top, bar, true),
            "Dragging cannot reveal the header");
    }
  }
  check(!ShouldRevealCompactHeaderOnMouseHover(600, 1, 1, {240, 1, 1040, 0}, false),
        "Empty header cannot reveal");

  // 1. Inside bar & hysteresis -> keep open
  check(ShouldKeepCompactHeaderOpen({600, 16, 0, bar, 8, false}),
        "Inside revealed compact header keeps bar open");
  check(ShouldKeepCompactHeaderOpen({600, 46, 0, bar, 8, false}),
        "Inside 8 DIP bottom hysteresis keeps bar open");

  // 2. P1 #2: Moving cursor UPWARD above window -> MUST close
  check(!ShouldKeepCompactHeaderOpen({600, -1, 0, bar, 8, false}),
        "Cursor 1 DIP above window must close compact header");
  check(!ShouldKeepCompactHeaderOpen({600, -30, 0, bar, 8, false}),
        "Cursor 30 DIP (45px @ 150%) above window must close compact header");
  const CompactHeaderRect offset_bar{240, 8, 1040, 38};
  check(!ShouldKeepCompactHeaderOpen({600, 7, 8, offset_bar, 8, false}),
        "Cursor above nonzero WindowTopY must close compact header");
  check(ShouldKeepCompactHeaderOpen({600, 8, 8, offset_bar, 8, false}),
        "Cursor at nonzero WindowTopY keeps bar open");

  // 3. Left/right/downward exits -> close
  check(!ShouldKeepCompactHeaderOpen({239, 16, 0, bar, 8, false}),
        "Cursor moving left into sidebar closes compact header");
  check(!ShouldKeepCompactHeaderOpen({1280, 16, 0, bar, 8, false}),
        "Cursor moving right past window edge closes compact header");
  check(!ShouldKeepCompactHeaderOpen({600, 47, 0, bar, 8, false}),
        "Cursor below hysteresis band closes compact header");
  check(!ShouldKeepCompactHeaderOpen({600, 16, 0, CompactHeaderRect{}, 8, false}),
        "Empty bar rect never stays open");

  // 4. Mirrored LTR & RTL compact header bounds (1280 DIP window, 240 DIP sidebar)
  const CompactHeaderRect ltr_sidebar{0, 0, 240, 800};
  const CompactHeaderRect rtl_sidebar{1040, 0, 240, 800};
  const CompactHeaderRect ltr_logical =
      ComputeCompactHeaderLogicalBounds(1280, 1, 32, ltr_sidebar, true, false);
  const CompactHeaderRect rtl_logical =
      ComputeCompactHeaderLogicalBounds(1280, 1, 32, rtl_sidebar, true, true);
  const CompactHeaderRect ltr_visual = MirrorCompactHeaderRect(ltr_logical, 1280, false);
  const CompactHeaderRect rtl_visual = MirrorCompactHeaderRect(rtl_logical, 1280, true);
  check(ltr_logical.x == 240 && ltr_logical.width == 1040 && ltr_logical.y == 1 && ltr_logical.height == 32,
        "LTR logical bounds start after 240 DIP sidebar with width 1040");
  check(ltr_visual.x == 240 && ltr_visual.width == 1040,
        "LTR visual bounds span [240, 1280)");
  check(rtl_logical.x == 240 && rtl_logical.width == 1040,
        "RTL logical bounds match LTR inset so Views GetMirroredRect places it left of RTL sidebar");
  check(rtl_visual.x == 0 && rtl_visual.width == 1040 && rtl_visual.right() == 1040,
        "RTL visual bounds span [0, 1040) (never width 0!)");
  // Hidden sidebar -> full width in both LTR & RTL
  const CompactHeaderRect rtl_hidden =
      ComputeCompactHeaderLogicalBounds(1280, 1, 32, CompactHeaderRect{}, false, true);
  check(rtl_hidden.x == 0 && rtl_hidden.width == 1280,
        "RTL collapsed sidebar produces full 1280 DIP header");
  // Zan's right icon rail (60 DIP at the trailing edge, under the caption
  // buttons): the header spans the whole window in LTR and RTL.
  const CompactHeaderRect right_rail{1220, 0, 60, 800};
  const CompactHeaderRect ltr_right =
      ComputeCompactHeaderLogicalBounds(1280, 1, 32, right_rail, true, false, true);
  check(ltr_right.x == 0 && ltr_right.width == 1280 && ltr_right.y == 1 && ltr_right.height == 32,
        "Right rail keeps the full 1280 DIP header with the caption buttons in its corner");
  const CompactHeaderRect rtl_right = ComputeCompactHeaderLogicalBounds(
      1280, 1, 32, CompactHeaderRect{0, 0, 60, 800}, true, true, true);
  check(rtl_right.x == 0 && rtl_right.width == 1280,
        "RTL trailing rail keeps the full header too");
  check(ComputeCompactHeaderLogicalBounds(1280, 1, 32, ltr_sidebar, true, false, false).x == 240,
        "Left sidebar default is unchanged");

  // 5. Mirrored LTR & RTL Win11 Snap Layouts keep-open zone
  check(IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 1100, 120, false),
        "LTR external Win11 Snap Layouts flyout beneath Maximize stays open");
  check(!IsInWin11SnapLayoutsZone(false, true, cap_btns, 38, 1100, 120, false),
        "Snap zone ignored if Maximize was not hovered");
  check(!IsInWin11SnapLayoutsZone(true, false, cap_btns, 38, 1100, 120, false),
        "Cursor over our own browser window is NOT Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 1100, -30, false),
        "Moving upward above window is NEVER Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 600, 120, false),
        "LTR external window far left of caption buttons is NOT Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 1100, 400, false),
        "External window far below Snap Layouts reach is NOT Snap Layouts");
  // RTL mirrored buttons at [0, 138): Snap flyout extends rightward to 138 + 240 = 378
  const CompactHeaderRect rtl_cap_btns{0, 0, 138, 38};
  check(IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 38, 180, 120, true),
        "RTL external Win11 Snap Layouts flyout extending right of top-left Maximize stays open");
  check(IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 38, 378, 120, true),
        "RTL Snap Layouts right edge (+240 DIP) accepted");
  check(!IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 38, 420, 120, true),
        "RTL external window far right of Snap Layouts reach is rejected");
  check(ShouldKeepCompactHeaderOpen({180, 120, 0, rtl_visual, 8, true}),
        "Snap Layouts keep-open flag keeps compact header open in RTL");

  // 6. Both mouse sources run the exit watchdog.
  check(ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kEmptyPageCaptionHover),
        "Empty-only caption reveal also runs the watchdog");
  check(ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kHover),
        "Hover reveal enables mouse-exit watchdog");
  check(!ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kKeyboard),
        "Keyboard Alt+Shift+Y reveal does NOT auto-dismiss on stationary mouse");
  check(!ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kTouch),
        "Touch edge reveal does NOT auto-dismiss on stationary mouse");
  check(!ShouldRunCompactHoverExitWatchdog(CompactRevealSource::kNone),
        "kNone does not run watchdog");

  // 7. Slide animation offset math
  check(ComputeCompactSlideOffsetY(true, 38) == 0.0f, "Revealed slide offset is 0");
  check(ComputeCompactSlideOffsetY(false, 38) == -38.0f, "Hidden slide offset is -height");
  check(ComputeCompactSlideOffsetY(false, 0) == 0.0f, "Zero height slide offset is 0");

  // 8. Full-bar top-edge exit reveal (fast upward flicks past the 8 DIP bezel)
  const CompactHeaderRect full_bar{0, 1, 1280, 32};
  for (int top : {0, 1, 8}) {
    const int edge = top == 8 ? 8 : 0;
    const CompactHeaderRect b{240, top, 1040, 32};
    check(ShouldRevealCompactHeaderOnMouseExit(600, edge, top, b, false, true),
          "Top-center exit at bezel edge reveals full bar");
    check(ShouldRevealCompactHeaderOnMouseExit(600, edge - kZanCompactTopExitOuterSlopDip, top, b, false, true),
          "Fast upward exit within 2 DIP top outer slop reveals full bar");
    check(ShouldRevealCompactHeaderOnMouseExit(600, edge + kPageFrameInsetDip - 1, top, b, false, true),
          "Exit inside 8 DIP bezel reveals full bar");
    check(!ShouldRevealCompactHeaderOnMouseExit(600, edge - kZanCompactTopExitOuterSlopDip - 1, top, b, false, true),
          "Cursor beyond 2 DIP outer slop (e.g. moved up to desktop/other app) does not reveal");
    check(!ShouldRevealCompactHeaderOnMouseExit(600, edge + kPageFrameInsetDip, top, b, false, true),
          "Exit below bezel does not reveal");
    check(!ShouldRevealCompactHeaderOnMouseExit(239, edge, top, b, false, true) &&
              !ShouldRevealCompactHeaderOnMouseExit(1280, edge, top, b, false, true),
          "Exit outside bar horizontal span does not reveal");
    check(!ShouldRevealCompactHeaderOnMouseExit(600, edge, top, b, true, true),
          "Dragging exit never reveals");
    check(!ShouldRevealCompactHeaderOnMouseExit(600, edge, top, b, false, false),
          "Inactive window exit never reveals");
  }
  check(ShouldRevealCompactHeaderOnMouseHover(4, 1, 1, full_bar, false) &&
            ShouldRevealCompactHeaderOnMouseHover(600, 1, 1, full_bar, false) &&
            ShouldRevealCompactHeaderOnMouseHover(1210, 1, 1, full_bar, false),
        "Collapsed sidebar full-bar hover reveals across top-left, top-center, and top-right");
  check(!ShouldRevealCompactHeaderOnMouseExit(600, 0, 1, CompactHeaderRect{}, false, true),
        "Empty bar_rect never reveals on exit");

  // 9. Compositor-only top clip geometry for translucent Windows compact header
  {
    const auto g = ComputeCompactTopbarWebClip(
        /*topbar_bottom_dip=*/33, /*card_top_in_widget_dip=*/9,
        /*card_width=*/1024, /*card_height=*/783,
        /*is_translucent_theme=*/true, /*split_drop_preview_active=*/false);
    check(g.active && g.top_inset == 24, "Revealed bar clips 24 DIP from card top");
    check(g.clip_rect.x == 0 && g.clip_rect.y == 24 &&
              g.clip_rect.width == 1024 && g.clip_rect.height == 759,
          "Local DIP clip_rect starts at top_inset and shrinks height by top_inset");
    check(!ComputeCompactTopbarWebClip(0, 9, 1024, 783, true, false).active,
          "Hidden bar (topbar_bottom=0) disables clip");
    check(!ComputeCompactTopbarWebClip(9, 9, 1024, 783, true, false).active,
          "Bar above or touching card top disables clip");
    check(!ComputeCompactTopbarWebClip(33, 9, 1024, 783, false, false).active,
          "Opaque theme disables compositor web clip");
    check(!ComputeCompactTopbarWebClip(33, 9, 1024, 783, true, true).active,
          "Active split drop preview disables compact topbar web clip");
    check(!ComputeCompactTopbarWebClip(900, 9, 1024, 783, true, false).active,
          "Inset >= card_height disables clip rather than creating empty layer");
    check(!ComputeCompactTopbarWebClip(33, 9, 0, 783, true, false).active,
          "Zero-width card disables clip");
  }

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
    """Compile and run REAL `BrowserView::ShouldDescendIntoChildForEventHandling`
    Win compact-header descent guard + REAL `ZanCompactHoverMonitor` extracted
    directly from the declared browser_view.cc and browser_frame_view_win.cc patches."""
    js = patch_source(BROWSER_VIEW, FRAME_WIN_CC)

    # Extract real BrowserView::ShouldDescendIntoChildForEventHandling #if BUILDFLAG(IS_WIN) block
    d_anchor = "  // Keep native caption events"
    d_start = js.index("#if BUILDFLAG(IS_WIN)\n" + d_anchor)
    d_end = js.index("#endif", d_start) + len("#endif")
    descent_cpp = js[d_start:d_end]

    # Extract real BrowserFrameViewWin::NonClientHitTest revealed + slide-out branches
    nc_start = js.index("  if (IsZanCompactTopbarMode() && zan_compact_revealed_ &&")
    nc_end = js.index("\n\n  // If the point isn't within our bounds", nc_start)
    stale_start = js.index("  if (zan_compact_hover_monitor_) {",
                           js.index("int BrowserFrameViewWin::NonClientHitTest("))
    stale_cpp = js[stale_start:js.index("  int super_component", stale_start)]
    assert "DismissStaleCaptionHover()" in stale_cpp
    nchit_revealed_cpp = js[nc_start:nc_end]
    v7_hit = (
        "    const gfx::Point topbar_point =\n"
        "        ConvertPointToTarget(parent(), zan_compact_topbar_, point);\n"
        "    if (zan_compact_topbar_->GetLocalBounds().Contains(topbar_point)) {"
    )
    assert v7_hit in nchit_revealed_cpp, "Expected the transformed NonClientHitTest check in browser_frame_view_win.cc"

    # Include the fallback caption hit test and any interception before it.
    fallback = js.index("    return frame_component;", nc_end)
    fallback = js.index("\n  }", fallback) + len("\n  }")
    controls = js.index("  if (!IsZanCompactTopbarMode() || zan_compact_revealed_)", fallback)
    fallback_cpp = js[fallback:js.index("\n  }", controls) + len("\n  }")]
    # Exercise the actual event flags before either animation branch runs.
    transition = js.index("  zan_compact_revealed_ = revealed;")
    transition_cpp = js[transition:js.index("  if (revealed) {", transition)]

    # Extract ZanCompactHoverMonitor
    m_start = js.index("class BrowserFrameViewWin::ZanCompactHoverMonitor")
    m_end = js.index("\n};", m_start) + len("\n};")
    monitor_cpp = js[m_start:m_end].replace(
        "class BrowserFrameViewWin::ZanCompactHoverMonitor",
        "class ZanCompactHoverMonitor",
    )

    probe_src = f"""
{stubs.STD_INCLUDES}
#include "zan_compact_header_policy.h"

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
struct Insets {{
  int top = 0, left = 0, bottom = 0, right = 0;
  static Insets TLBR(int t, int l, int b, int r) {{ return {{t, l, b, r}}; }}
  // Exact M159 ui/gfx/geometry/insets_outsets_base.h:49 semantics!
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
  gfx::Rect b{{1142, 1, 138, 32}};
  bool vis = true;
  bool GetVisible() const {{ return vis; }}
  gfx::Rect bounds() const {{ return b; }}
  bool HitTestPoint(const gfx::Point& p) const {{
    return p.x() >= 0 && p.x() < b.width() && p.y() >= 0 && p.y() < b.height();
  }}
  int NonClientHitTest(const gfx::Point& p) const {{
    return p.x() < 46 ? HTMINBUTTON : (p.x() < 92 ? HTMAXBUTTON : HTCLOSE);
  }}
}};
struct View : EventGate {{
  int view_id = 0;
  bool visible = false;
  int layer_dy = 0;  // Models M159 layer()->transform() vertical translation (view.cc:3730)
  gfx::Rect logical_bounds{{0, 0, 1280, 800}};
  int parent_width = 1280;
  std::vector<View*> children;
  bool GetVisible() const {{ return visible; }}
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
    *p = gfx::Point(p->x() - dst->b.x(), p->y() - dst->b.y());
  }}
  static gfx::Point ConvertPointToTarget(const void* src, const CaptionButtons* dst, const gfx::Point& p) {{
    gfx::Point out = p;
    ConvertPointToTarget(src, dst, &out);
    return out;
  }}
  // Exact Views RootView/NonClientView -> child visual-to-local conversion
  // (LTR/RTL mirroring + inverse layer translation per M159 ui/views/view.cc:3730).
  static gfx::Point ConvertPointToTarget(const void* /*root*/, const View* target,
                                         const gfx::Point& p) {{
    const gfx::Rect visual = target->GetMirroredBounds();
    return gfx::Point(p.x() - visual.x(), p.y() - visual.y() - target->layer_dy);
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
  using HitTestRects = std::vector<gfx::Rect>;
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
  // Exact M159 ui/aura/window_targeter.cc:273-278 SubtreeCanAcceptEvent!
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

{js[js.index("constexpr int kZanCompactHideHysteresis"):js.index(";", js.index("constexpr base::TimeDelta kZanCompactHideDelay"))+1]}

struct BrowserFrameViewWin : public views::View {{
  int id = 0;
  bool compact_mode = true;
  bool zan_compact_revealed_ = true;
  int hide_calls = 0;
  gfx::Rect bar_bounds{{240, 1, 1040, 32}};
  views::CaptionButtons cap_btns_storage;
  views::CaptionButtons* caption_button_container_ = &cap_btns_storage;
  views::Widget widget_storage;

  bool IsZanCompactTopbarMode() const {{ return compact_mode; }}
  int WindowTopY() const {{ return bar_bounds.y(); }}
  gfx::Rect GetZanCompactTopbarBounds() const {{ return bar_bounds; }}
  gfx::Rect GetMirroredRect(const gfx::Rect& r) const {{
    if (!base::i18n::IsRTL()) return r;
    return gfx::Rect(1280 - r.right(), r.y(), r.width(), r.height());
  }}
  views::Widget* GetWidget() {{ return &widget_storage; }}
  views::View* zan_compact_topbar_ = nullptr;
  bool empty = false;
  bool immediate = false;
  bool IsZanEmptyPage() const {{ return empty; }}
  void SetZanCompactTopbarRevealed(bool r, bool settle = false) {{
    immediate = settle;
    cap_btns_storage.vis = r;
    SetRevealed(r);
    if (!r) ++hide_calls;
  }}
  void SetRevealed(bool revealed) {{
{transition_cpp}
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
  // === Part A: Real BrowserView::ShouldDescendIntoChildForEventHandling + untouched WindowTargeter ===
  {{
    views::View root_view;
    views::Widget widget;
    widget.root_view = &root_view;

    views::View frame1, frame2;
    views::View header1, header2;
    header1.view_id = zan::kZanCompactHeaderViewId;
    header1.logical_bounds = gfx::Rect(240, 1, 1040, 32);
    header1.visible = true;
    frame1.children.push_back(&header1);

    header2.view_id = zan::kZanCompactHeaderViewId;
    header2.logical_bounds = gfx::Rect(240, 1, 1040, 32);
    header2.visible = true;
    frame2.children.push_back(&header2);

    HarnessBrowserView bv;
    bv.widget_ = &widget;
    bv.frame_view_ = &frame1;

    aura::Window content_win, web_child, custom_child;
    content_win.delegate_ = &bv;
    content_win.AddChild(&web_child);
    content_win.AddChild(&custom_child);

    // Astra R2 P2-1 + P2-2 combined: original targeter has BOTH base insets (left=20,
    // plus clip x=1000 AND equal-width shift left=+20,right=-20) AND custom FindTargetForLocatedEvent!
    auto orig = std::make_unique<CustomInsetsAndRoutingTargeter>();
    orig->custom_page_child = &custom_child;
    orig->SetInsets(gfx::Insets::TLBR(0, 20, 0, 0), gfx::Insets::TLBR(0, 20, 0, 0));
    auto* orig_raw = orig.get();
    content_win.SetEventTargeter(std::move(orig));
    content_win.layer_clip_ = gfx::Rect(0, 0, 1000, 800);

    // 1. Original targeter pointer & clipped hit-test rect are 100% UNTOUCHED!
    check(content_win.targeter() == orig_raw, "Window targeter is never replaced");
    gfx::Rect m, t;
    content_win.targeter()->GetHitTestRects(&content_win, &m, &t);
    check(m.x() == 20 && m.right() == 1000, "Clipped left=20 inset preserved (20..1000)");
    content_win.layer_clip_.reset();
    content_win.targeter()->GetHitTestRects(&content_win, &m, &t);
    check(m.x() == 20 && m.right() == 1280, "Unclipped left=20 inset preserved after clip removed");

    // Equal-width shift (left=+20, right=-20 -> IsEmpty()==true in M159) preserved!
    orig_raw->SetInsets(gfx::Insets::TLBR(0, 20, 0, -20), gfx::Insets::TLBR(0, 20, 0, -20));
    content_win.targeter()->GetHitTestRects(&content_win, &m, &t);
    check(m.x() == 20 && m.right() == 1300, "Equal-width shifted insets preserved");

    // 2. Click on revealed compact header stays on root widget!
    ui::LocatedEvent hit_bar(ui::EventType::kMousePressed, {{600, 16}});
    ui::LocatedEvent hit_btn(ui::EventType::kMousePressed, {{1210, 10}});
    ui::LocatedEvent hit_page(ui::EventType::kMousePressed, {{600, 500}});
    ui::LocatedEvent hit_sidebar(ui::EventType::kMousePressed, {{100, 16}});
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_bar) == &content_win,
          "Revealed compact header refuses descent into WebContents");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_btn) == &content_win,
          "Caption button area refuses descent into WebContents during reveal");

    // 3. Page point (600, 500) STILL hits custom targeter's custom_child (Astra R2 P2-2)!
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_page) == &custom_child,
          "Page point (600,500) preserves custom targeter event routing");
    // Docked LTR sidebar point (100, 16) is outside header [240,1280) -> descends normally!
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_sidebar) == &custom_child,
          "Docked LTR sidebar point is not intercepted by compact header");
    // The card's corner tiles hang under the bar at y [33, 57), x [240, 260) and [1260, 1280).
    // They are outside the header's bounds: every point there goes to the page.
    for (int x : {{240, 248, 259, 600, 1260, 1271, 1279}}) {{
      for (int y : {{33, 38, 44, 56}}) {{
        ui::LocatedEvent under_bar(ui::EventType::kMousePressed, {{x, y}});
        check(content_win.targeter()->FindTargetForEvent(&content_win, &under_bar) == &custom_child,
              "Rows under the bar, corner tiles included, descend to the page");
      }}
    }}
    ui::LocatedEvent last_bar_row(ui::EventType::kMousePressed, {{248, 32}});
    check(content_win.targeter()->FindTargetForEvent(&content_win, &last_bar_row) == &content_win,
          "The bar's own last row still stays on the root widget");

    // 4. Hidden header (visible=false after slide-out completes) allows normal descent everywhere!
    header1.visible = false;
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_bar) == &custom_child,
          "Hidden compact header allows full descent to webpage");

    // 5. Frame rebuild (GetFrameView switches from frame1 -> frame2) immediately uses new frame!
    bv.frame_view_ = &frame2;
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_bar) == &content_win,
          "Frame rebuild seamlessly routes through new frame2 compact header");

    // 6. RTL mirroring: logical [240, 1280) mirrors visually to [0, 1040); right sidebar at [1040, 1280) untouched!
    base::i18n::g_is_rtl = true;
    ui::LocatedEvent rtl_bar(ui::EventType::kMousePressed, {{100, 16}});
    ui::LocatedEvent rtl_sidebar(ui::EventType::kMousePressed, {{1150, 16}});
    check(content_win.targeter()->FindTargetForEvent(&content_win, &rtl_bar) == &content_win,
          "RTL visual bar [0,1040) intercepts compact header events");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &rtl_sidebar) == &custom_child,
          "RTL right-docked sidebar [1040,1280) is not intercepted");
    base::i18n::g_is_rtl = false;

    // 7. Disabled Zan shell never blocks descent even if view visible.
    zan::g_shell_enabled = false;
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_bar) == &custom_child,
          "Disabled Zan shell never blocks event descent");
    zan::g_shell_enabled = true;

    {{
      HarnessNativeFrame frame;
      frame.zan_compact_topbar_ = &header2;
      ZanCompactHoverMonitor mon(&frame);
      frame.zan_compact_hover_monitor_ = &mon;
      ui::LocatedEvent click(ui::EventType::kMousePressed, {{1256, 20}});
      auto over_page = [&] {{
        return frame.EvalNonClientHitTest(click.location()) == HTCLIENT &&
               content_win.targeter()->FindTargetForEvent(&content_win, &click) == &custom_child;
      }};
      auto switch_page = [&](int y) {{
        frame.SetRevealed(false);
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
            "A click before the first poll belongs to the web page");
      switch_page(20);
      mon.CheckCompactExit();
      check(!frame.zan_compact_revealed_ && over_page(),
            "Stationary cursor must release native and Aura hits after switching tabs");
      check(!mon.exit_poll_timer_.IsRunning(), "The stale reveal stops polling");
      switch_page(7);
      mon.CheckCompactExit();
      check(frame.zan_compact_revealed_ && !over_page(),
            "The regular top bezel survives the same page switch");
      frame.SetRevealed(true);
    }}

    // 8. Astra R3 P2 matrix: BrowserView::ShouldDescendIntoChildForEventHandling AND
    //    BrowserFrameViewWin::NonClientHitTest MUST agree across LTR/RTL and layer slide
    //    translations dy in {{-32, -16, 0}} (zero exposed-webpage HTCAPTION mismatch!).
    HarnessNativeFrame native;
    native.zan_compact_topbar_ = &header2;
    native.cap_btns_storage.vis = false;  // isolate blank strip + top resize edge
    for (bool rtl : {{false, true}}) {{
      base::i18n::g_is_rtl = rtl;
      for (int dy : {{-32, -16, 0}}) {{
        header2.layer_dy = dy;
        native.zan_compact_revealed_ = true;
        // Exposed-during-slide point (600, 24): covered ONLY when dy == 0!
        const gfx::Point pt_lower(600, 24);
        ui::LocatedEvent ev_lower(ui::EventType::kMousePressed, pt_lower);
        const bool aura_to_page =
            content_win.targeter()->FindTargetForEvent(&content_win, &ev_lower) == &custom_child;
        const int win_nc = native.EvalNonClientHitTest(pt_lower);
        const bool expected_page = (dy < 0);
        check(aura_to_page == expected_page, "Aura descent follows transformed strip at (600,24)");
        check((win_nc == HTCAPTION) == !expected_page,
              "Win32 NonClientHitTest agrees with Aura at (600,24) (zero HTCAPTION leak on exposed page)");

        // Upper-half point (600, 8): covered when dy == -16 or 0, exposed when dy == -32!
        const gfx::Point pt_upper(600, 8);
        ui::LocatedEvent ev_upper(ui::EventType::kMousePressed, pt_upper);
        const bool upper_page =
            content_win.targeter()->FindTargetForEvent(&content_win, &ev_upper) == &custom_child;
        const int upper_nc = native.EvalNonClientHitTest(pt_upper);
        const bool expected_upper_page = (dy <= -32);
        check(upper_page == expected_upper_page, "Aura descent follows transformed strip at (600,8)");
        check((upper_nc == HTCAPTION) == !expected_upper_page,
              "Win32 NonClientHitTest agrees with Aura at (600,8)");

        native.SetRevealed(false);
        check(header2.GetVisible() && !header2.GetCanProcessEventsWithinSubtree() &&
                  !native.cap_btns_storage.GetCanProcessEventsWithinSubtree(),
              "Both subtrees stop handling input before the strip disappears");
        for (auto* event : {{&ev_upper, &ev_lower, &hit_btn}}) {{
          check(content_win.targeter()->FindTargetForEvent(&content_win, event) == &custom_child,
                "First slide-out click reaches the page");
          // A sentinel distinguishes normal fallthrough from an early HTCLIENT.
          check(native.EvalNonClientHitTest(event->location(), HTNOWHERE) == HTNOWHERE,
                "Slide-out does not claim the native hit");
        }}
        native.SetRevealed(true);
        check(header2.GetCanProcessEventsWithinSubtree() &&
                  native.cap_btns_storage.GetCanProcessEventsWithinSubtree() &&
                  (content_win.targeter()->FindTargetForEvent(&content_win, &ev_upper) == &custom_child)
                      == expected_upper_page,
              "Reversing the slide restores input immediately");
      }}
      // Restored window top resize edge (y=2 < 4 DIP) preserved when settled (dy=0)!
      header2.layer_dy = 0;
      native.zan_compact_revealed_ = true;
      check(native.EvalNonClientHitTest({{600, 2}}) == HTTOP,
            "Restored window top resize edge preserved over revealed compact header");
    }}
    base::i18n::g_is_rtl = false;
    native.cap_btns_storage.vis = true;
    native.SetRevealed(false);
    for (int x : {{1160, 1210, 1260}}) {{
      check(native.EvalNonClientHitTest({{x, 8}}) == HTCLIENT,
            "Slide-out disables caption buttons");
    }}
    native.SetRevealed(true);
    check(native.EvalNonClientHitTest({{1160, 8}}) == HTMINBUTTON &&
          native.EvalNonClientHitTest({{1210, 8}}) == HTMAXBUTTON &&
          native.EvalNonClientHitTest({{1260, 8}}) == HTCLOSE &&
          native.EvalNonClientHitTest({{1210, 1}}) == HTTOP &&
          native.EvalNonClientHitTest({{600, 8}}) == HTCAPTION,
          "Re-reveal preserves buttons, Snap Layouts, top resize and caption drag");
  }}

  // Exercise the actual subscription and hidden-state handler in frame coordinates.
  {{
    BrowserFrameViewWin frame;
    ZanCompactHoverMonitor mon(&frame);
    mon.Start(&frame);
    const auto& events = mon.monitor_->events;
    for (auto type : {{ui::EventType::kMouseEntered, ui::EventType::kMouseMoved}}) {{
      check(std::find(events.begin(), events.end(), type) != events.end(),
            "Hover monitor subscribes to both enter and move");
      auto reveal = [&](int x, int y, int flags = 0, bool down = false) {{
        frame.zan_compact_revealed_ = false;
        frame.widget_storage.button_down = down;
        ui::LocatedEvent event(type, {{x, y}});
        event.event_flags = flags;
        mon.OnEvent(event);
        return frame.zan_compact_revealed_;
      }};
      for (int top : {{0, 1, 8}}) {{
        const int first = top == 8 ? 8 : 0;
        const int last = top == 8 ? 15 : 7;
        frame.cap_btns_storage.b = {{1142, top, 138, 32}};
        for (bool rtl : {{false, true}}) {{
          base::i18n::g_is_rtl = rtl;
          frame.bar_bounds = {{240, top, 1040, 32}};
          const int left = rtl ? 0 : 240;
          for (int y = first - 1; y <= last + 1; ++y) {{
            check(reveal(600, y) == (first <= y && y <= last),
                  "Enter and move over top-center cover the full-bar bezel");
            check(reveal(rtl ? 50 : 1210, y) == (first <= y && y <= last),
                  "Enter and move over caption corner cover the bezel");
          }}
          check(!reveal(left - 1, last) && reveal(left, last) &&
                    reveal(left + 1039, last) && !reveal(left + 1040, last),
                "Reveal respects both full-bar visual edges");
          for (int flag : {{ui::EF_LEFT_MOUSE_BUTTON, ui::EF_RIGHT_MOUSE_BUTTON,
                           ui::EF_MIDDLE_MOUSE_BUTTON}}) {{
            check(!reveal(600, first, flag), "Event button suppresses reveal");
          }}
          check(!reveal(600, last, 0, true), "Widget button suppresses reveal");
        }}
        base::i18n::g_is_rtl = false;
      }}
      frame.empty = true;
      frame.bar_bounds = {{240, 1, 1040, 32}};
      frame.cap_btns_storage.b = {{1142, 1, 138, 32}};
      frame.cap_btns_storage.vis = false;
      int moves = frame.widget_storage.hover_refreshes;
      check(!reveal(1141, 20) && !reveal(1210, 33) && !reveal(1280, 20),
            "Empty page drag remains outside the actual caption bounds");
      check(!reveal(1210, 20, ui::EF_LEFT_MOUSE_BUTTON) &&
            !reveal(1210, 20, 0, true), "Caption cannot interrupt a drag");
      check(reveal(1210, 20) && frame.immediate && mon.last_hovered_max_button_ &&
            frame.widget_storage.hover_refreshes == moves + 1,
            "Stationary maximize hover settles both layers and seeds Snap");
      check(reveal(1279, 32) && frame.immediate && !mon.last_hovered_max_button_ &&
            frame.widget_storage.hover_refreshes == moves + 2,
            "Last close pixel refreshes hover without inheriting Snap");
      check(reveal(1142, 8) && !reveal(600, 8) && reveal(600, 7) && !frame.immediate,
            "Extra trigger covers only buttons and preserves normal edge slide");
      base::i18n::g_is_rtl = true;
      check(reveal(10, 20) && !reveal(138, 20), "Mirrored empty caption");
      base::i18n::g_is_rtl = false;
      frame.empty = false;
      check(!reveal(1210, 20), "Web page does not reveal under the bezel");
      // Moving across full bar while revealed keeps header open; leaving horizontally hides.
      frame.bar_bounds = {{240, 1, 1040, 32}};
      frame.cap_btns_storage.b = {{1142, 1, 138, 32}};
      frame.zan_compact_revealed_ = false;
      frame.widget_storage.button_down = false;
      frame.hide_calls = 0;
      mon.OnEvent(ui::LocatedEvent(type, {{600, 2}}));
      check(frame.zan_compact_revealed_, "Top-center hover reveals compact header");
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{260, 16}}));
      check(!mon.hide_timer_.IsRunning(), "Staying anywhere in full bar keeps header open");
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{200, 16}}));
      check(mon.hide_timer_.IsRunning(), "Moving left into sidebar arms hide timer");
      display::Screen::Get()->cursor = {{200, 16}};
      mon.hide_timer_.Fire();
      check(!frame.zan_compact_revealed_ && frame.hide_calls == 1,
            "Header hides after leaving full bar into sidebar");
      frame.empty = true;
      display::Screen::Get()->cursor = {{1210, 20}};
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{600, 50}}));
      check(frame.zan_compact_revealed_ && frame.immediate &&
                mon.last_hovered_max_button_, "Exit into empty caption uses live cursor");
      mon.StopExitPoll();
      frame.empty = false;
      // Fast upward flick producing kMouseExited directly at top edge reveals header.
      frame.zan_compact_revealed_ = false;
      frame.widget_storage.active = true;
      frame.widget_storage.button_down = false;
      display::Screen::Get()->cursor = {{600, -1}};
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{600, -1}}));
      check(frame.zan_compact_revealed_,
            "Fast upward exit at top resize edge reveals compact header");
      // Moving far above window (y=-30) on kMouseExited does NOT falsely reveal.
      frame.zan_compact_revealed_ = false;
      display::Screen::Get()->cursor = {{600, -30}};
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{600, -30}}));
      check(!frame.zan_compact_revealed_,
            "Exit far above window does not reveal compact header");
      // Inactive window must NOT reveal on kMouseEntered, kMouseMoved, or kMouseExited.
      frame.zan_compact_revealed_ = false;
      frame.widget_storage.active = false;
      display::Screen::Get()->cursor = {{600, 0}};
      mon.OnEvent(ui::LocatedEvent(type, {{600, 2}}));
      check(!frame.zan_compact_revealed_,
            "Inactive window does not reveal on hover enter/move");
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{600, 0}}));
      check(!frame.zan_compact_revealed_,
            "Inactive window does not reveal on top-edge exit");
      frame.widget_storage.active = true;

      // Mixed-DPI multi-monitor regression (left 100%, right 200% top-aligned):
      // restored window at (1000, 200)px, width 1300px, scale 1.0. Moving cursor
      // sideways outside the right edge to (2302, 410)px yields a bogus right-
      // monitor screen DIP of (1111, 5) that would falsely hit the full-width bar.
      // GetLiveCursorInFrame converts via ScreenToClient + ClientToDIPPoint(hwnd)
      // to (1302, 210) DIP -> neither reveals on exit nor locks open in poll.
      frame.bar_bounds = {{0, 1, 1300, 32}};
      frame.zan_compact_revealed_ = false;
      frame.hide_calls = 0;
      g_win32_use_client_coords = true;
      g_win32_client_origin_px = {{1000, 200}};
      g_win32_hwnd_scale = 1.0f;
      g_win32_cursor = {{2302, 410}};
      g_win32_over_hwnd = reinterpret_cast<HWND>(0x9999);
      display::Screen::Get()->cursor = {{1111, 5}};  // poisoned cross-DPI screen DIP
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{1111, 5}}));
      check(!frame.zan_compact_revealed_,
            "Mixed-DPI sideways exit onto 200% monitor does not falsely reveal header");
      // Even if header was already revealed, CheckCompactExit must retract instead of locking.
      frame.zan_compact_revealed_ = true;
      mon.reveal_source_ = zan::CompactRevealSource::kHover;
      mon.CheckCompactExit();
      check(mon.hide_timer_.IsRunning(),
            "Mixed-DPI sideways exit arms hide timer");
      mon.hide_timer_.Fire();
      check(!frame.zan_compact_revealed_ && frame.hide_calls == 1,
            "Mixed-DPI sideways exit hides revealed header (never locks open)");
      // True top-edge exit above the same window at (1600, 199)px -> (600, -1) DIP DOES reveal.
      g_win32_cursor = {{1600, 199}};
      frame.zan_compact_revealed_ = false;
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {{600, -1}}));
      check(frame.zan_compact_revealed_,
            "Mixed-DPI true top-edge exit over window still reveals header");
      g_win32_use_client_coords = false;
    }}
  }}

  // === Part B: Real ZanCompactHoverMonitor Snap Layouts trace (Astra R1 exact sequence) ===
  {{
    BrowserFrameViewWin frame;
    ZanCompactHoverMonitor mon(&frame);
    mon.reveal_source_ = zan::CompactRevealSource::kHover;

    // Step 1: Hover Maximize button (x=1210, y=16 -> inside cap_btns [1142,1280) local x=68 -> HTMAXBUTTON)
    ui::LocatedEvent hover_max(ui::EventType::kMouseMoved, {{1210, 16}});
    mon.OnEvent(hover_max);
    check(frame.zan_compact_revealed_, "Hovering Maximize keeps header revealed");

    // Step 1b (Astra R1 P1): Slow pixel-by-pixel travel crosses exact y == bar_bounds.bottom() (33)!
    ui::LocatedEvent exact_bottom(ui::EventType::kMouseMoved, {{1210, frame.bar_bounds.bottom()}});
    mon.OnEvent(exact_bottom);

    check(mon.hide_timer_.IsRunning() && mon.hide_timer_.delay == 140,
          "Start the 140ms timer at the visual edge");
    display::Screen::Get()->cursor = {{1210, 40}};
    mon.hide_timer_.Fire();
    check(frame.zan_compact_revealed_, "Hysteresis protects the first eight DIP");

    // Step 2: Pointer crosses bottom hysteresis inside browser window (y=42) -> arms 140ms hide_timer_
    ui::LocatedEvent move_below(ui::EventType::kMouseMoved, {{1210, 42}});
    mon.OnEvent(move_below);
    check(frame.zan_compact_revealed_, "Header still revealed immediately after y=42");

    // Step 3: Pointer enters external Win11 Snap Layouts popup at (1210, 60)
    g_win32_cursor = {{1210, 60}};
    g_win32_over_hwnd = reinterpret_cast<HWND>(0x9999);
    display::Screen::Get()->cursor = {{1210, 60}};

    mon.StartExitPoll();
    base::g_now_ms = 100;
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1210, 42}}));
    check(frame.hide_calls == 0, "No premature hide before Snap poll");
  }}

  std::printf("COMPACT_HEADER_EXTRACTED_PROBES_PASS checks=%d\\n", g_probe_checks);
  return 0;
}}
"""
    # Expose private methods of ZanCompactHoverMonitor to main() in the probe ONLY
    # so we can directly invoke BOTH CheckCompactExit() and hide_timer_.Fire()!
    probe_src = probe_src.replace(
        "class ZanCompactHoverMonitor : public ui::EventObserver {\n public:",
        "class ZanCompactHoverMonitor : public ui::EventObserver {\n public:",
    )
    # Replace private: inside ZanCompactHoverMonitor with public: in probe copy
    # and add direct Snap trace checks invoking hide_timer_.Fire() AND CheckCompactExit().
    idx_mon = probe_src.index("class ZanCompactHoverMonitor")
    idx_priv = probe_src.index(" private:", idx_mon)
    probe_src = probe_src[:idx_priv] + " public:" + probe_src[idx_priv + len(" private:"):]

    snap_extra = """
    // 3a. Direct hide_timer_.Fire() while cursor is in external Snap popup MUST NOT hide!
    check(mon.hide_timer_.IsRunning(), "y=42 armed hide_timer_");
    mon.hide_timer_.Fire();
    check(frame.zan_compact_revealed_ && frame.hide_calls == 0,
          "OnHideTimerFired re-adjudicates live Snap Layouts cursor and keeps header open");

    // 3b. Re-arm at y=42, then CheckCompactExit() in Snap zone MUST stop hide_timer_!
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {1210, 42}));
    check(mon.hide_timer_.IsRunning(), "Second y=42 move re-arms hide_timer_");
    mon.CheckCompactExit();
    check(!mon.hide_timer_.IsRunning(),
          "CheckCompactExit in Snap zone cancels pending hide_timer_ (timer_still_armed=0)");
    check(frame.zan_compact_revealed_ && frame.hide_calls == 0,
          "Header stays revealed in Snap zone");

    // No Aura moves inside the NTP child. The live cursor lies in the Snap
    // rectangle but has our own root, even after hovering Maximize.
    g_win32_over_hwnd = g_ntp_child;
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {1210, 60}));
    check(mon.hide_timer_.IsRunning() && mon.hide_timer_.delay == 140,
          "Native child exit arms the shared deadline");
    mon.hide_timer_.Fire();
    check(!frame.zan_compact_revealed_, "NTP child is not a Snap flyout");
    for (int y : {0, 5}) {
      frame.zan_compact_revealed_ = false;
      mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {600, y}));
      display::Screen::Get()->cursor = {600, y};
      check(frame.zan_compact_revealed_ && mon.EvaluateLiveCursorShouldKeepOpen(),
            "Return to the exposed top edge anywhere on bar reveals and keeps the bar");
    }
    frame.hide_calls = 0;
    g_win32_over_hwnd = reinterpret_cast<HWND>(0x9999);

    // 3c. Cursor moves UPWARD above window (y=-30, external desktop) -> watchdog hides after 140ms!
    g_win32_cursor = {1210, -30};
    display::Screen::Get()->cursor = {1210, -30};
    base::g_now_ms = 200;
    mon.CheckCompactExit();
    check(frame.zan_compact_revealed_, "First outside tick starts 140ms grace window");
    check(mon.hide_timer_.IsRunning() && mon.hide_timer_.delay == 140,
          "Watchdog starts the same deadline when there was no exit event");
    base::g_now_ms = 340;
    mon.hide_timer_.Fire();
    check(!frame.zan_compact_revealed_ && frame.hide_calls == 1,
          "Upward exit above window hides compact header after 140ms");

    // 3d (Astra R1 P2-2): Keyboard Alt+Shift+Y and top-edge Touch reveal MUST NOT
    // be auto-dismissed at 400ms by a stationary mouse cursor sitting on the page!
    for (bool touch : {false, true}) {
      BrowserFrameViewWin fnm;
      fnm.zan_compact_revealed_ = false;
      ZanCompactHoverMonitor mnm(&fnm);
      if (touch) {
        mnm.OnEvent(ui::LocatedEvent(ui::EventType::kTouchPressed, {600, 3}));
      } else {
        ui::KeyEvent k;
        k.t = ui::EventType::kKeyPressed;
        k.code = ui::VKEY_Y;
        k.alt = k.shift = true;
        mnm.OnEvent(k);
      }
      check(fnm.zan_compact_revealed_, "Keyboard/Touch reveals compact header");
      mnm.StartExitPoll();
      check(!mnm.exit_poll_timer_.IsRunning(), "Keyboard/Touch reveal does not arm mouse exit poll");
      mnm.OnEvent(ui::LocatedEvent(ui::EventType::kMouseExited, {600, 400}));
      check(mnm.reveal_source_ == (touch ? zan::CompactRevealSource::kTouch
                                        : zan::CompactRevealSource::kKeyboard),
            "Mouse exit preserves the non-hover reveal source");
      check(!mnm.hide_timer_.IsRunning() && !mnm.exit_poll_timer_.IsRunning(),
            "Mouse exit cannot arm a keyboard or touch dismissal");
      display::Screen::Get()->cursor = {600, 400};
      g_win32_cursor = {600, 400};
      g_win32_over_hwnd = g_win32_self_hwnd;
      for (int ms : {100, 200, 300, 400}) {
        base::g_now_ms = ms;
        mnm.CheckCompactExit();
      }
      check(fnm.zan_compact_revealed_, "Keyboard/Touch reveal stays open at 400ms with stationary mouse");
    }
"""
    probe_src = probe_src.replace(
        '    check(frame.hide_calls == 0, "No premature hide before Snap poll");',
        '    check(frame.hide_calls == 0, "No premature hide before Snap poll");\n' + snap_extra,
    )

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


def caption_container_patch_cpp() -> str:
    """The C++ that the declared patch writes into browser_caption_button_container_win.cc."""
    src = patch_source("chrome/browser/ui/views/frame/browser_caption_button_container_win.cc")
    return src


def run_caption_fill_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Replays the real patched BrowserCaptionButtonContainer methods against a layer that,
    like M160's, claims to be opaque when it is created. On the compact bar the buttons have
    no fill, so their layer must not claim to be opaque, or the compositor drops the bar and
    the card's shadow behind them. Window Controls Overlay keeps its solid, opaque fill."""
    cap = caption_container_patch_cpp()
    assert cap.count("views::CreateSolidBackground(") == 1, "Caption container may fill itself in one place only"
    added = cap[cap.index("    // BrowserView paints to a layer, so this must do the same"):]
    assert added.index("SetPaintToLayer();") < added.index("SetZanOverlayBackground("), (
        "AddedToWidget must create the layer before the fill is decided")
    methods = "\n".join(
        cpp_method(cap, f"void BrowserCaptionButtonContainer::{name}(")
        for name in ("OnWindowControlsOverlayEnabledChanged", "SetZanCompactMode",
                     "SetZanOverlayBackground", "OnThemeChanged"))
    probe = r"""
#include <cstddef>
#include <cstdio>
#include <cstdlib>
using SkColor = unsigned;
constexpr SkColor SK_ColorTRANSPARENT = 0;
namespace views {
struct View { void OnThemeChanged() {} };
inline int CreateSolidBackground(SkColor) { return 1; }
}
struct Frame {
  bool overlay = false;
  Frame* GetBrowserView() { return this; }
  bool IsWindowControlsOverlayEnabled() { return overlay; }
  SkColor GetTitlebarColor() { return color; }
  SkColor color = 0xffcccccc;
};
// M160: a new layer fills its bounds opaquely until told otherwise.
struct Layer {
  bool opaque = true;
  void SetFillsBoundsOpaquely(bool v) { opaque = v; }
};
struct BrowserCaptionButtonContainer : views::View {
  Frame storage;
  Frame* frame_view_ = &storage;
  bool zan_compact_mode_ = false;
  SkColor zan_compact_bg_color_ = 0;
  bool has_layer = false, fill = false;
  Layer state;
  Layer* layer() { return has_layer ? &state : nullptr; }
  void SetBackground(int) { fill = true; }
  void SetBackground(std::nullptr_t) { fill = false; }
  void SetPaintToLayer() { has_layer = true; state = Layer{}; }
  void DestroyLayer() { has_layer = false; }
  void SchedulePaint() {}
  void UpdateButtonToolTipsForWindowControlsOverlay() {}
  void OnThemeChanged();
  void OnWindowControlsOverlayEnabledChanged();
  void SetZanCompactMode(bool);
  void SetZanOverlayBackground(SkColor);
};
""" + methods + r"""
static int g_checks = 0;
static void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) { std::fprintf(stderr, "CAPTION FAIL: %s\n", msg); std::exit(1); }
}
int main() {
  BrowserCaptionButtonContainer b;
  auto wco = [&](bool on) {
    b.storage.overlay = on;
    b.OnWindowControlsOverlayEnabledChanged();
  };
  // BrowserFrameViewWin::SetZanCompactTopbarRevealed: only a layer it creates itself is
  // told it is not opaque.
  auto reveal = [&] {
    if (!b.layer()) { b.SetPaintToLayer(); b.layer()->SetFillsBoundsOpaquely(false); }
  };
  auto is = [&](bool fill, bool has_layer, bool opaque) {
    return b.fill == fill && b.has_layer == has_layer && (!has_layer || b.state.opaque == opaque);
  };

  check(is(false, false, false), "Outside compact and WCO: no fill, no layer");
  // First entry into compact mode: the layer is created here, opaque by default.
  b.SetZanCompactMode(true);
  check(is(false, true, false), "First compact entry: no fill and the new layer is not opaque");
  reveal();
  check(is(false, true, false), "Revealed: still no fill, not opaque");
  b.SetZanCompactMode(true);
  check(is(false, true, false), "Repeated compact sync changes nothing");
  b.storage.color = 0xff202020;
  b.SetZanCompactMode(true);
  check(is(false, true, false), "Space colour change in compact: still no fill, not opaque");
  b.OnThemeChanged();
  check(is(false, true, false), "Theme change in compact: still no fill, not opaque");

  // WCO on -> off -> on with compact mode staying on: the same layer goes through it all.
  wco(true);
  check(is(true, true, true), "WCO on: solid fill, opaque layer");
  b.OnThemeChanged();
  check(is(true, true, true), "Theme change in WCO: solid fill, opaque layer");
  wco(false);
  check(is(false, true, false), "WCO off, back on the compact bar: no fill and the existing layer is not opaque");
  reveal();
  check(is(false, true, false), "Revealed after WCO off: not opaque");
  wco(true);
  check(is(true, true, true), "WCO on again: solid fill, opaque layer");
  wco(false);
  check(is(false, true, false), "WCO off again: no fill, not opaque");

  // Leaving compact mode destroys the layer; coming back creates a fresh, opaque-by-default one.
  b.SetZanCompactMode(false);
  check(is(false, false, false), "Out of compact: no fill, no layer");
  b.SetZanCompactMode(true);
  check(is(false, true, false), "Compact again: the fresh layer is not opaque");

  // WCO alone, never compact.
  b.SetZanCompactMode(false);
  wco(true);
  check(is(true, true, true), "WCO without compact: solid fill, opaque layer, as upstream");
  wco(false);
  check(is(false, false, false), "WCO off without compact: no fill, no layer, as upstream");

  std::printf("COMPACT_HEADER_CAPTION_FILL_PASS checks=%d\n", g_checks);
  return 0;
}
"""
    cc_path = tmp_path / "caption_fill.cc"
    cc_path.write_text(probe, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, tmp_path / "caption_fill")
    print(out)
    assert "COMPACT_HEADER_CAPTION_FILL_PASS" in out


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
  // Model M160's visual conversion including the current layer translations.
  static void ConvertPointToTarget(const View* v, const View* root, gfx::Point* pt) {
    for (; v && v != root; v = v->parent())
      pt->Offset(v->GetMirroredX(), v->y() + v->slide_y);
  }
};
}
namespace zan {
std::optional<FrameThemeSpec> theme;
auto GetFrameThemeForBrowser(int) { return theme; }
""" + coordinates + r"""
}
struct BrowserFrameViewWin {
  bool compact = true;
  bool IsZanCompactTopbarMode() const { return compact; }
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
  views::View bar{&widget, &root, 200, 8, 800, 32, -60, false};
  views::View button{&widget, &bar, 20, 0, 40, 32, -4, true};
  gfx::Point origin, visual;
  gfx::Size size;
  views::View::ConvertPointToTarget(&button, &root, &visual);
  assert(visual.x() == 940 && visual.y() == -56);
  for (int offset : {-60, -28, 0}) {
    bar.slide_y = offset;
    zan::GetViewWindowCoordinates(&button, &origin, &size);
    assert(origin.x() == 940 && origin.y() == 8);
    assert(size.width() == 1000 && size.height() == 800);
  }
  views::View detached{nullptr, nullptr, 20, 8, 40, 32, -60, false};
  zan::GetViewWindowCoordinates(&detached, &origin, &size);
  assert(origin.x() == 0 && origin.y() == 0 && size.width() == 40);
  zan::GetViewWindowCoordinates(nullptr, &origin, &size);
  assert(origin.x() == 0 && origin.y() == 0 && size.IsEmpty());
  auto sample = [&] { return frame.GetZanCompactCaptionBackground(&button); };
  assert(!sample());
  zan::theme = zan::MakeSolidFrameTheme(0xff0d0f13u);
  assert(sample() == 0xff0d0f13u);
  // A light OS toolbar would supply a dark glyph. Compare white and dark
  // endpoints on the actual Space sample passed to Chromium's contrast API.
  auto white_contrast = [](SkColor bg) {
    const auto linear = [](int c) { return zan::detail::SrgbToLinear(c / 255.0); };
    double y = 0.2126 * linear(zan::ArgbR(bg)) + 0.7152 * linear(zan::ArgbG(bg)) +
               0.0722 * linear(zan::ArgbB(bg));
    return 1.05 / (y + 0.05);
  };
  assert(white_contrast(*sample()) > 18);
  zan::theme->paper = true;
  zan::theme->dark = true;
  assert(white_contrast(*sample()) > 12);
  zan::theme->dark = false;
  assert(white_contrast(*sample()) < 2);
  zan::theme = zan::MakeSolidFrameTheme(0xffffffffu);
  zan::theme->stop_count = 2;
  zan::theme->stops[1] = 0xff000000u;
  assert(white_contrast(*sample()) > 18);  // right end, not solid_argb
  {
    const double u = (940 + 40 * 0.5) / 1000.0;
    const double v = (8 + 32 * 0.5) / 800.0;
    zan::theme = zan::MakeFrameThemeSpec(
        0xEC, 0xEA, 0xE4, /*paper=*/true, /*dark=*/false, 0.0, {},
        /*translucent=*/true, 0.39);
    assert(*sample() ==
           zan::EvaluateForcedOpaqueCompactBackdropArgb(*zan::theme, u, v, true));
    assert(white_contrast(*sample()) < 2);
    zan::theme = zan::MakeFrameThemeSpec(
        0x19, 0x19, 0x19, /*paper=*/true, /*dark=*/true, 0.0, {},
        /*translucent=*/true, 0.39);
    assert(*sample() ==
           zan::EvaluateForcedOpaqueCompactBackdropArgb(*zan::theme, u, v, true));
    assert(white_contrast(*sample()) > 15);
    zan::theme = zan::MakeFrameThemeSpec(
        0x10, 0x20, 0x60, /*paper=*/false, /*dark=*/true, 0.0,
        {0x102060, 0x203080}, /*translucent=*/true, 0.45);
    assert(*sample() ==
           zan::EvaluateForcedOpaqueCompactBackdropArgb(*zan::theme, u, v, true));
  }
  frame.compact = false;
  assert(!sample());
}
"""
    _compile_and_run(probe, "caption_contrast", tmp_dir=tmp_path,
                     include_dirs=[ZAN_DIR], cxx=compiler)
    print("COMPACT_CAPTION_CONTRAST_PASS")


def run_compact_topbar_opaque_and_acrylic_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Extracts the real ZanCompactTopbarView::UpdateAppearance/OnPaint and
    PaintZanFrameTheme to prove:
    1. ZanCompactTopbarView forces opacity only over web content
       and keeps SetFillsBoundsOpaquely strictly consistent with OnPaint (never
       paints 0 pixels while claiming opaque).
    2. SetZanCompactTopbarRevealed aligns caption_button_container_ bounds and
       snap_start with zan_compact_topbar_.
    3. PaintZanFrameTheme paints a translucent Paper gradient on Windows light
       Paper Acrylic while keeping macOS light Paper vibrancy clear (0 draws).
    """
    frame_cc = patch_source(FRAME_WIN_CC)
    topbar_cls = cpp_method(frame_cc, "class BrowserFrameViewWin::ZanCompactTopbarView")
    slide_fn = cpp_method(topbar_cls, "int PrepareSlide(")
    host = patch_source("chrome/browser/ui/views/frame/browser_desktop_window_tree_host_win.cc")
    insets_fn = cpp_method(host, "if (zan::IsWindowBackdropTranslucent(")
    assert "return zan::IsWindowBackdropTranslucent(browser_view_->browser());" in host
    update_fn = cpp_method(topbar_cls, "void UpdateAppearance(")
    paint_fn = cpp_method(topbar_cls, "void OnPaint(")
    reveal_fn = cpp_method(frame_cc, "void BrowserFrameViewWin::SetZanCompactTopbarRevealed(")

    assert "caption_button_container_->SetBounds(" in reveal_fn, (
        "SetZanCompactTopbarRevealed must align caption_button_container_ bounds "
        "with bar_bounds before animating"
    )
    assert "bar_bounds.y()" in reveal_fn and "bar_bounds.height()" in reveal_fn, (
        "SetZanCompactTopbarRevealed must use bar_bounds.y()/height() for caption buttons"
    )
    assert "!caption_was_visible" in reveal_fn, (
        "SetZanCompactTopbarRevealed must snap caption_button_container_ start "
        "transform when it was hidden or newly layered"
    )

    topbar_probe = r"""
#include <cassert>
#include <vector>
#include "zan_compact_header_policy.h"
#include "zan_inset_corner_policy.h"
#include <cstdint>
#include <optional>
#include <utility>
#include "zan_frame_theme_policy.h"

using SkColor = uint32_t;
constexpr uint8_t SK_AlphaOPAQUE = 0xFFu;
constexpr SkColor SK_ColorTRANSPARENT = 0x00000000u;
inline uint8_t SkColorGetA(SkColor c) { return static_cast<uint8_t>((c >> 24) & 0xFFu); }

namespace gfx {
struct Point { int x = 0, y = 0; };
struct Size { int w = 0, h = 0; };
struct Rect { int x = 0, y = 0, w = 0, h = 0; };
struct Insets {
  int t, l, b, r;
  explicit Insets(int v) : t(v), l(v), b(v), r(v) {}
  static Insets TLBR(int top, int left, int bottom, int right) {
    Insets out(top);
    out.l = left;
    out.b = bottom;
    out.r = right;
    return out;
  }
};
struct Canvas {
  int fill_rect_calls = 0;
  SkColor last_fill = 0;
  void FillRect(const Rect&, SkColor c) { ++fill_rect_calls; last_fill = c; }
};
}  // namespace gfx

namespace ui {
struct Layer {
  gfx::Rect clip;
  void SetClipRect(gfx::Rect value) { clip = value; }
  bool fills_opaque = false;
  void SetFillsBoundsOpaquely(bool v) { fills_opaque = v; }
};
}  // namespace ui

namespace zan {
bool IsWindowBackdropTranslucent(bool enabled) { return enabled; }
}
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

namespace zan {
struct PaintedCall {
  bool called = false;
  FrameThemeSpec spec{};
};
static PaintedCall g_last_paint;

struct ZanBarCardCutout {
  int sync_calls = 0;
  SkColor last_bg = 0;
  std::optional<FrameThemeSpec> last_theme;
  void Sync(SkColor bg, std::optional<FrameThemeSpec> theme) {
    ++sync_calls;
    last_bg = bg;
    last_theme = std::move(theme);
  }
};

void GetViewWindowCoordinates(const void*, gfx::Point* o, gfx::Size* s) {
  *o = {240, 0};
  *s = {1280, 800};
}

void PaintZanFrameTheme(gfx::Canvas*, const FrameThemeSpec& spec,
                        const gfx::Point&, const gfx::Size&, const gfx::Rect&) {
  g_last_paint = {true, spec};
}
}  // namespace zan

struct BaseView {
  virtual ~BaseView() = default;
  virtual void OnPaint(gfx::Canvas*) {}
};

namespace views {
struct View {
  int edge;
  bool visible;
  float alpha;
  bool GetVisible() const { return visible; }
  const View* layer() const { return this; }
  float opacity() const { return alpha; }
  const View& bounds() const { return *this; }
  int bottom() const { return edge; }
};
}

struct ZanCompactTopbarViewHarness : BaseView {
  std::vector<views::View*> pieces;
  const auto& children() const { return pieces; }
  int height() const { return 32; }
  int width() const { return 800; }
  int y() const { return 1; }
""" + slide_fn + r"""
  ui::Layer layer_;
  int schedule_paint_calls = 0;
  SkColor bg_color_ = SK_ColorTRANSPARENT;
  std::optional<zan::FrameThemeSpec> theme_;
  zan::ZanBarCardCutout card_cutout_;

  ui::Layer* layer() { return &layer_; }
  gfx::Rect GetLocalBounds() const { return {0, 0, 800, 32}; }
  void SchedulePaint() { ++schedule_paint_calls; }

""" + update_fn + "\n" + paint_fn + r"""
};

int main() {
  ZanCompactTopbarViewHarness bar;
  views::View hidden{56, false, 1.0f}, suppressed{56, true, 0.0f}, strip{32, true, 1.0f};
  bar.pieces = {&hidden, &suppressed, &strip};
  assert(bar.PrepareSlide(false) == 36);
  hidden.visible = true;
  suppressed.alpha = 1.0f;
  assert(bar.layer_.clip.h == 32 && bar.layer_.clip.w == 800);
  assert(bar.PrepareSlide(true) == 60 && bar.layer_.clip.h == 0);
  suppressed.alpha = 0.0f;
  hidden.edge = 44;
  assert(bar.PrepareSlide(false) == 48);
  hidden.edge = 56;
  assert(bar.layer_.clip.h == 44);
  assert(bar.PrepareSlide(true) == 60 && bar.layer_.clip.h == 0);

  gfx::Insets insets(0);
  Host host{WS_EX_NOREDIRECTIONBITMAP | 8, true};
  assert(host.InsetsForWindow(&insets) && insets.t == 1 &&
         insets.l == 0 && insets.b == 0 && insets.r == 0);
  host.style = 8;
  assert(host.InsetsForWindow(&insets) && insets.t == -1 &&
         insets.l == -1 && insets.b == -1 && insets.r == -1);
  host.enabled = false;
  assert(!host.InsetsForWindow(&insets));
  gfx::Canvas canvas;

  // 1. Light Paper + Win11 Acrylic (translucent=true): stays translucent so
  //    BrowserView paints live Acrylic + Space tint once (0 solid fill, 0 cutout patch).
  zan::FrameThemeSpec light_paper = zan::MakeFrameThemeSpec(
      0xEC, 0xEA, 0xE4, /*paper=*/true, /*dark=*/false, 0.0, {},
      /*translucent=*/true, /*alpha=*/0.39);
  bar.UpdateAppearance(0xFFECEAE4u, light_paper);
  assert(bar.card_cutout_.sync_calls == 1);
  assert(bar.card_cutout_.last_theme.has_value());
  assert(bar.card_cutout_.last_theme->IsTranslucent());
  assert(!bar.card_cutout_.last_theme->translucent_surface_fallback);
  assert(!bar.layer_.fills_opaque);
  zan::g_last_paint = {};
  bar.OnPaint(&canvas);
  assert(!zan::g_last_paint.called && canvas.fill_rect_calls == 0);

  // 2. Dark Paper + Win11 Acrylic (translucent=true): also stays translucent.
  zan::FrameThemeSpec dark_paper = zan::MakeFrameThemeSpec(
      0x19, 0x19, 0x19, /*paper=*/true, /*dark=*/true, 0.0, {},
      /*translucent=*/true, /*alpha=*/0.39);
  bar.UpdateAppearance(0xFF191919u, dark_paper);
  assert(bar.card_cutout_.last_theme->IsTranslucent());
  assert(!bar.layer_.fills_opaque);
  zan::g_last_paint = {};
  bar.OnPaint(&canvas);
  assert(!zan::g_last_paint.called && canvas.fill_rect_calls == 0);

  // 2b. Truly opaque Paper theme: claims opaque and paints via PaintZanFrameTheme.
  zan::FrameThemeSpec opaque_paper = light_paper;
  opaque_paper.translucent = false;
  bar.UpdateAppearance(0xFFECEAE4u, opaque_paper);
  assert(!bar.card_cutout_.last_theme->IsTranslucent());
  assert(bar.layer_.fills_opaque);
  zan::g_last_paint = {};
  bar.OnPaint(&canvas);
  assert(zan::g_last_paint.called && !zan::g_last_paint.spec.IsTranslucent());
  assert(zan::g_last_paint.spec.paper && !zan::g_last_paint.spec.dark);

  // 3. No theme + translucent fallback color: must NOT claim opaque.
  bar.UpdateAppearance(0x80ECEAE4u, std::nullopt);
  assert(!bar.layer_.fills_opaque);
  bar.OnPaint(&canvas);
  assert(canvas.fill_rect_calls == 1 && canvas.last_fill == 0x80ECEAE4u);

  // 4. No theme + opaque fallback color: claims opaque and fills rect.
  bar.UpdateAppearance(0xFFECEAE4u, std::nullopt);
  assert(bar.layer_.fills_opaque);
  bar.OnPaint(&canvas);
  assert(canvas.fill_rect_calls == 2 && canvas.last_fill == 0xFFECEAE4u);
  return 0;
}
"""
    _compile_and_run(topbar_probe, "compact_topbar_opaque", tmp_dir=tmp_path,
                     include_dirs=[ZAN_DIR], include_overlay=True, cxx=compiler)

    # Also verify real PaintZanFrameTheme under both Windows (IS_WIN=1) and
    # macOS (IS_WIN=0) for light/dark translucent Paper.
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
  void setScaleTranslate(float a, float b, float c, float d) {
    sx = a; sy = b; tx = c; ty = d;
  }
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

  // Light Paper translucent:
  FrameThemeSpec light_paper = MakeFrameThemeSpec(0xEC, 0xEA, 0xE4, true, false, 0.0, {}, true, 0.39);
  gfx::Canvas c_light;
  PaintZanFrameTheme(&c_light, light_paper, origin, win, top_gap);
#if ZAN_TEST_IS_WIN
  assert(c_light.sk.draw_count == 1);
  assert(c_light.sk.last_flags.shader.tag == 101);
  assert(c_light.sk.last_flags.filter_quality == cc::PaintFlags::FilterQuality::kLow);
  assert(std::fabs(c_light.sk.last_flags.alpha - static_cast<float>(kWinLightPaperTranslucentAlpha)) < 1e-5f);
#else
  assert(c_light.sk.draw_count == 0);
#endif

  // Dark Paper translucent: 40% black scrim on both platforms.
  FrameThemeSpec dark_paper = MakeFrameThemeSpec(0x19, 0x19, 0x19, true, true, 0.0, {}, true, 0.39);
  gfx::Canvas c_dark;
  PaintZanFrameTheme(&c_dark, dark_paper, origin, win, top_gap);
  assert(c_dark.sk.draw_count == 1);
  assert(c_dark.sk.last_flags.color == kDarkPaperTranslucentScrimArgb);
  assert(c_dark.sk.last_flags.shader.tag == 0);

  // Explicitly opaque light Paper (normal Frame/Sidebar, non-fallback):
  // gradient + paper grain strictly keep FilterQuality::kLow.
  FrameThemeSpec opaque_light = light_paper;
  opaque_light.translucent = false;
  gfx::Canvas c_opaque;
  PaintZanFrameTheme(&c_opaque, opaque_light, origin, win, top_gap);
  assert(c_opaque.sk.draw_count == 2);
  assert(c_opaque.sk.draws[0].filter_quality == cc::PaintFlags::FilterQuality::kLow);
  assert(c_opaque.sk.draws[1].filter_quality == cc::PaintFlags::FilterQuality::kLow);

  // Forced-opaque fallback light Paper (used by ZanCompactTopbarView):
  // neutral opaque backdrop base + smooth 0.35 Paper tint (kMedium) on Windows
  // (0 extra draws on macOS), zero coarse Paper grain; verify origin/window_size mapping.
  FrameThemeSpec fallback_light = light_paper;
  fallback_light.translucent_surface_fallback = true;
  fallback_light.translucent = false;
  for (const auto& geom : std::array<std::pair<gfx::Point, gfx::Size>, 2>{{
           {{240, 0}, {1920, 1080}},
           {{0, 8}, {800, 600}},
       }}) {
    gfx::Canvas c_fb_light;
    PaintZanFrameTheme(&c_fb_light, fallback_light, geom.first, geom.second, top_gap);
#if ZAN_TEST_IS_WIN
    assert(c_fb_light.sk.draw_count == 2);
    assert(c_fb_light.sk.draws[0].color == ResolveForcedOpaqueBackdropBaseArgb(false));
    assert(c_fb_light.sk.draws[1].shader.tag == 101);
    assert(c_fb_light.sk.draws[1].filter_quality == cc::PaintFlags::FilterQuality::kMedium);
    assert(std::fabs(c_fb_light.sk.draws[1].alpha - static_cast<float>(kWinLightPaperTranslucentAlpha)) < 1e-5f);
    assert(std::fabs(c_fb_light.sk.draws[1].shader.matrix.sx -
                     static_cast<float>(geom.second.width()) / kFrameThemeGradientWidth) < 1e-4f);
    assert(std::fabs(c_fb_light.sk.draws[1].shader.matrix.sy -
                     static_cast<float>(geom.second.height()) / kFrameThemeGradientHeight) < 1e-4f);
    assert(std::fabs(c_fb_light.sk.draws[1].shader.matrix.tx -
                     static_cast<float>(-geom.first.x())) < 1e-4f);
    assert(std::fabs(c_fb_light.sk.draws[1].shader.matrix.ty -
                     static_cast<float>(-geom.first.y())) < 1e-4f);
#else
    assert(c_fb_light.sk.draw_count == 1);
    assert(c_fb_light.sk.draws[0].color == ResolveForcedOpaqueBackdropBaseArgb(false));
#endif
  }

  // Forced-opaque fallback dark Paper: dark opaque backdrop base + 40% black scrim, zero grain.
  FrameThemeSpec fallback_dark = dark_paper;
  fallback_dark.translucent_surface_fallback = true;
  fallback_dark.translucent = false;
  gfx::Canvas c_fb_dark;
  PaintZanFrameTheme(&c_fb_dark, fallback_dark, origin, win, top_gap);
  assert(c_fb_dark.sk.draw_count == 2);
  assert(c_fb_dark.sk.draws[0].color == ResolveForcedOpaqueBackdropBaseArgb(true));
  assert(c_fb_dark.sk.draws[1].color == kDarkPaperTranslucentScrimArgb);

  // Translucent custom Space gradient: normal sidebar uses kLow, compact fallback uses kMedium.
  FrameThemeSpec custom_grad = MakeFrameThemeSpec(
      0x3A, 0x58, 0xC8, false, false, 0.3, {0x3A58C8, 0x80A0F0}, true, 0.45, 0.0);
  gfx::Canvas c_custom_sidebar;
  PaintZanFrameTheme(&c_custom_sidebar, custom_grad, origin, win, top_gap);
  assert(c_custom_sidebar.sk.draw_count == 2);
  assert(c_custom_sidebar.sk.draws[0].filter_quality == cc::PaintFlags::FilterQuality::kLow);
  assert(c_custom_sidebar.sk.draws[1].filter_quality == cc::PaintFlags::FilterQuality::kLow);
  FrameThemeSpec custom_fb = custom_grad;
  custom_fb.translucent_surface_fallback = true;
  custom_fb.translucent = false;
  gfx::Canvas c_custom_fb;
  PaintZanFrameTheme(&c_custom_fb, custom_fb, origin, win, top_gap);
  assert(c_custom_fb.sk.draw_count == 3);
  assert(c_custom_fb.sk.draws[0].color == ResolveForcedOpaqueBackdropBaseArgb(false));
  assert(c_custom_fb.sk.draws[1].filter_quality == cc::PaintFlags::FilterQuality::kMedium);
  assert(c_custom_fb.sk.draws[2].filter_quality == cc::PaintFlags::FilterQuality::kMedium);

  // Bidirectional cross-threshold swipe between tinted Space and light Paper:
  // paper_alpha = 0.001 (tinted endpoint), 0.002, 0.5, 0.998, 0.999 (Paper endpoint).
  auto run_swipe_sample = [&](double pa) -> float {
    const bool is_paper = pa >= 0.999;
    const double eff_pa = (pa <= 0.001 || pa >= 0.999) ? 0.0 : pa;
    const double eff_alpha = is_paper ? 0.45 : (pa <= 0.001 ? 0.45 : 0.45 * (1.0 - pa));
    FrameThemeSpec s = MakeFrameThemeSpec(
        0x3A, 0x58, 0xC8, is_paper, false, 0.0, {0x3A58C8}, true, eff_alpha, eff_pa);
    gfx::Canvas c;
    PaintZanFrameTheme(&c, s, origin, win, top_gap);
    if (c.sk.draw_count > 0 && c.sk.last_flags.shader.tag == 101) {
      return c.sk.last_flags.alpha;
    }
    return 0.0f;
  };
  const float a_001 = run_swipe_sample(0.001);
  const float a_002 = run_swipe_sample(0.002);
  const float a_500 = run_swipe_sample(0.500);
  const float a_998 = run_swipe_sample(0.998);
  const float a_999 = run_swipe_sample(0.999);
#if ZAN_TEST_IS_WIN
  assert(a_001 == 0.0f);
  assert(std::fabs(a_002 - static_cast<float>(kWinLightPaperTranslucentAlpha * 0.002)) < 1e-5f);
  assert(std::fabs(a_500 - static_cast<float>(kWinLightPaperTranslucentAlpha * 0.500)) < 1e-5f);
  assert(std::fabs(a_998 - static_cast<float>(kWinLightPaperTranslucentAlpha * 0.998)) < 1e-5f);
  assert(std::fabs(a_999 - static_cast<float>(kWinLightPaperTranslucentAlpha)) < 1e-5f);
  // No alpha jump across either threshold (<= 0.001 step).
  assert(std::fabs(a_002 - a_001) < 0.001f);
  assert(std::fabs(a_999 - a_998) < 0.001f);
#else
  assert(a_001 == 0.0f && a_002 == 0.0f && a_500 == 0.0f && a_998 == 0.0f && a_999 == 0.0f);
#endif
  return 0;
}
"""
        _compile_and_run(acrylic_probe, f"paint_frame_theme_win_{is_win}",
                         tmp_dir=tmp_path, include_dirs=[ZAN_DIR], cxx=compiler)

    # End-to-end probe: real ZanCompactTopbarView::UpdateAppearance + OnPaint
    # calling real PaintZanFrameTheme across a light translucent Space<->Paper
    # swipe (0.001 / 0.002 / 0.5 / 0.998 / 0.999).
    e2e_probe = r"""
#define ZAN_TEST_IS_WIN 1
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include "zan_frame_theme_policy.h"

#define BUILDFLAG(flag) (ZAN_TEST_##flag)
using SkColor = uint32_t;
using SkScalar = float;
constexpr uint8_t SK_AlphaOPAQUE = 0xFFu;
constexpr SkColor SK_ColorTRANSPARENT = 0x00000000u;
inline uint8_t SkColorGetA(SkColor c) { return static_cast<uint8_t>((c >> 24) & 0xFFu); }
struct SkRect {
  float x, y, w, h;
  static SkRect MakeXYWH(float x, float y, float w, float h) { return {x, y, w, h}; }
};
struct SkMatrix {
  float sx = 1.0f, sy = 1.0f, tx = 0.0f, ty = 0.0f;
  void setScaleTranslate(float a, float b, float c, float d) {
    sx = a; sy = b; tx = c; ty = d;
  }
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
  PaintFlags draws[8]{};
  void drawRect(const SkRect&, const PaintFlags& f) {
    if (draw_count < 8) draws[draw_count] = f;
    ++draw_count;
  }
};
}  // namespace cc

namespace gfx {
struct Point { int x_ = 0, y_ = 0; int x() const { return x_; } int y() const { return y_; } };
struct Size { int w_ = 1280, h_ = 800; int width() const { return w_; } int height() const { return h_; } };
struct Rect {
  int x_ = 0, y_ = 0, w_ = 800, h_ = 32;
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
};
struct Canvas {
  cc::PaintCanvas sk;
  int fill_rect_calls = 0;
  SkColor last_fill = 0;
  cc::PaintCanvas* sk_canvas() { return &sk; }
  void FillRect(const Rect&, SkColor c) { ++fill_rect_calls; last_fill = c; }
};
}  // namespace gfx

namespace ui {
struct Layer {
  bool fills_opaque = false;
  void SetFillsBoundsOpaquely(bool v) { fills_opaque = v; }
};
}  // namespace ui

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

struct ZanBarCardCutout {
  std::optional<FrameThemeSpec> last_theme;
  void Sync(SkColor, std::optional<FrameThemeSpec> theme) { last_theme = std::move(theme); }
};

void GetViewWindowCoordinates(const void*, gfx::Point* o, gfx::Size* s) {
  *o = {240, 0};
  *s = {1280, 800};
}

""" + paint_frame_fn + r"""
}  // namespace zan

struct BaseView {
  virtual ~BaseView() = default;
  virtual void OnPaint(gfx::Canvas*) {}
};

struct CompactTopbarE2E : BaseView {
  ui::Layer layer_;
  SkColor bg_color_ = SK_ColorTRANSPARENT;
  std::optional<zan::FrameThemeSpec> theme_;
  zan::ZanBarCardCutout card_cutout_;
  ui::Layer* layer() { return &layer_; }
  gfx::Rect GetLocalBounds() const { return {0, 0, 800, 32}; }
  void SchedulePaint() {}
""" + update_fn + "\n" + paint_fn + r"""
};

int main() {
  for (bool dark : {false, true}) {
    const auto custom = zan::MakeFrameThemeSpec(
        245, 212, 184, false, dark, 0.35,
        dark ? std::vector<int>{0x102060, 0x203080}
             : std::vector<int>{0xffc590, 0xf5d4b8}, true, 0.45);
    const auto paper = zan::MakeFrameThemeSpec(235, 235, 235, true, dark, 0, {}, true);
    for (auto theme : {custom, paper}) {
      CompactTopbarE2E bar;
      // Translucent themes stay translucent (0 bar fills; BrowserView paints backdrop).
      bar.UpdateAppearance(theme.solid_argb, theme);
      gfx::Canvas c;
      bar.OnPaint(&c);
      assert(!bar.layer_.fills_opaque);
      assert(bar.card_cutout_.last_theme == theme);
      assert(bar.theme_->IsTranslucent());
      assert(!bar.theme_->translucent_surface_fallback);
      assert(c.sk.draw_count == 0 && c.fill_rect_calls == 0);

      // Opaque themes stay opaque and paint via PaintZanFrameTheme.
      theme.translucent = false;
      bar.UpdateAppearance(theme.solid_argb, theme);
      gfx::Canvas opaque;
      bar.OnPaint(&opaque);
      assert(bar.layer_.fills_opaque && bar.card_cutout_.last_theme == theme);
      assert(opaque.sk.draw_count > 0 && opaque.sk.draws[0].alpha == 1.0f);
    }
  }
  // Translucent swipe steps stay translucent (0 solid draws, live theme forwarded to cutout).
  for (double pa : {0.001, 0.002, 0.500, 0.998, 0.999}) {
    const bool is_paper = pa >= 0.999;
    const double eff_pa = (pa <= 0.001 || pa >= 0.999) ? 0.0 : pa;
    const double eff_alpha = is_paper ? 0.45 : (pa <= 0.001 ? 0.45 : 0.45 * (1.0 - pa));
    zan::FrameThemeSpec incoming = zan::MakeFrameThemeSpec(
        0xEB, 0xEB, 0xEB, is_paper, false, 0.0, {0xEBEBEB}, true, eff_alpha, eff_pa);

    CompactTopbarE2E bar;
    bar.UpdateAppearance(0xFFEBEBEBu, incoming);
    assert(!bar.layer_.fills_opaque);
    assert(bar.card_cutout_.last_theme.has_value());
    assert(bar.card_cutout_.last_theme->IsTranslucent());
    assert(!bar.card_cutout_.last_theme->translucent_surface_fallback);
    assert(std::fabs(bar.card_cutout_.last_theme->paper_alpha - eff_pa) < 1e-6);

    gfx::Canvas c;
    bar.OnPaint(&c);
    assert(c.sk.draw_count == 0 && c.fill_rect_calls == 0);
  }

  // No-theme (std::nullopt) fallback path: paints FillRect with bg_color and
  // tracks opacity from bg_color alpha without touching PaintZanFrameTheme.
  {
    CompactTopbarE2E bar;
    bar.UpdateAppearance(0xFFEBEAE6u, std::nullopt);
    assert(bar.layer_.fills_opaque && !bar.card_cutout_.last_theme.has_value());
    gfx::Canvas c_opaque;
    bar.OnPaint(&c_opaque);
    assert(c_opaque.fill_rect_calls == 1 && c_opaque.last_fill == 0xFFEBEAE6u &&
           c_opaque.sk.draw_count == 0);

    bar.UpdateAppearance(0x80EBEAE6u, std::nullopt);
    assert(!bar.layer_.fills_opaque);
    gfx::Canvas c_alpha;
    bar.OnPaint(&c_alpha);
    assert(c_alpha.fill_rect_calls == 1 && c_alpha.last_fill == 0x80EBEAE6u &&
           c_alpha.sk.draw_count == 0);
  }
  return 0;
}
"""
    _compile_and_run(e2e_probe, "compact_topbar_opaque_swipe_e2e",
                     tmp_dir=tmp_path, include_dirs=[ZAN_DIR], cxx=compiler)
    print("COMPACT_TOPBAR_OPAQUE_AND_ACRYLIC_PASS")

    # Verify Windows non-compact LayoutCaptionButtons aligns caption button height
    # to the 40 DIP native top toolbar (restored: 39 DIP, maximized: 40 DIP).
    frame_src = patch_source("chrome/browser/ui/views/frame/browser_frame_view_win.cc")
    lcb_start = frame_src.index("void BrowserFrameViewWin::LayoutCaptionButtons(")
    lcb_end = frame_src.index("void BrowserFrameViewWin::LayoutClientView(", lcb_start)
    layout_fn = frame_src[lcb_start:lcb_end]
    assert "IsNativeTopToolbarActiveForBrowser(" in layout_fn, (
        "LayoutCaptionButtons must check IsNativeTopToolbarActiveForBrowser"
    )
    assert "zan::ComputeTopToolbarCaptionHeight(" in layout_fn, (
        "LayoutCaptionButtons must align caption height via ComputeTopToolbarCaptionHeight"
    )


def run_web_clip_and_observer_probes(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compile and run real `zan_compact_topbar_clip.cc` and extracted multi-observer
    `RegisterCompactTopbarObserver` / `SetCompactTopbarBottom` from `zan_hooks.cc`."""
    mock_headers = {
        "base/functional/callback.h": """
#pragma once
#include <functional>
namespace base {
template <typename Sig>
class RepeatingCallback {
 public:
  RepeatingCallback() = default;
  template <typename F>
  RepeatingCallback(F&& f) : fn_(std::forward<F>(f)) {}
  explicit operator bool() const { return static_cast<bool>(fn_); }
  template <typename... Args>
  void Run(Args&&... args) const { fn_(std::forward<Args>(args)...); }
  void Reset() { fn_ = nullptr; }
 private:
  std::function<Sig> fn_;
};
}  // namespace base
""",
        "base/memory/raw_ptr.h": """
#pragma once
template <typename T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {}
  raw_ptr& operator=(T* p) { ptr_ = p; return *this; }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  operator T*() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }
 private:
  T* ptr_ = nullptr;
};
""",
        "ui/gfx/geometry/point.h": """
#pragma once
namespace gfx {
class Point {
 public:
  Point() = default;
  Point(int x, int y) : x_(x), y_(y) {}
  int x() const { return x_; }
  int y() const { return y_; }
  bool operator==(const Point&) const = default;
 private:
  int x_ = 0, y_ = 0;
};
}  // namespace gfx
""",
        "ui/gfx/geometry/size.h": """
#pragma once
namespace gfx {
class Size {
 public:
  Size() = default;
  Size(int w, int h) : w_(w), h_(h) {}
  int width() const { return w_; }
  int height() const { return h_; }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  bool operator==(const Size&) const = default;
 private:
  int w_ = 0, h_ = 0;
};
}  // namespace gfx
""",
        "ui/gfx/geometry/rect.h": """
#pragma once
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/size.h"
namespace gfx {
class Rect {
 public:
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  Rect(const Point& p, const Size& s) : x_(p.x()), y_(p.y()), w_(s.width()), h_(s.height()) {}
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
  Point origin() const { return Point(x_, y_); }
  Size size() const { return Size(w_, h_); }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  bool operator==(const Rect&) const = default;
 private:
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
};
}  // namespace gfx
""",
        "ui/gfx/geometry/rounded_corners_f.h": """
#pragma once
namespace gfx {
class RoundedCornersF {
 public:
  constexpr RoundedCornersF() = default;
  constexpr explicit RoundedCornersF(float r) : ul_(r), ur_(r), lr_(r), ll_(r) {}
  constexpr RoundedCornersF(float ul, float ur, float lr, float ll)
      : ul_(ul), ur_(ur), lr_(lr), ll_(ll) {}
  float upper_left() const { return ul_; }
  bool IsEmpty() const { return ul_ == 0.0f && ur_ == 0.0f && lr_ == 0.0f && ll_ == 0.0f; }
  bool operator==(const RoundedCornersF&) const = default;
 private:
  float ul_ = 0.0f, ur_ = 0.0f, lr_ = 0.0f, ll_ = 0.0f;
};
}  // namespace gfx
""",
        "ui/gfx/geometry/transform.h": """
#pragma once
namespace gfx {
class Transform {
 public:
  constexpr Transform() = default;
  static constexpr Transform MakeTranslation(float tx, float ty) {
    Transform t;
    t.tx_ = tx;
    t.ty_ = ty;
    return t;
  }
  constexpr float tx() const { return tx_; }
  constexpr float ty() const { return ty_; }
  constexpr bool IsIdentity() const { return tx_ == 0.0f && ty_ == 0.0f; }
  constexpr bool operator==(const Transform&) const = default;
 private:
  float tx_ = 0.0f, ty_ = 0.0f;
};
}  // namespace gfx
""",
        "ui/compositor/layer_type.h": """
#pragma once
namespace ui {
enum LayerType { LAYER_NOT_DRAWN, LAYER_TEXTURED };
}  // namespace ui
""",
        "ui/compositor/layer_observer.h": """
#pragma once
namespace ui {
class Layer;
class LayerObserver {
 public:
  virtual ~LayerObserver() = default;
  virtual void LayerDestroyed(Layer*) {}
};
}  // namespace ui
""",
        "ui/compositor/layer.h": """
#pragma once
#include <algorithm>
#include <memory>
#include <vector>
#include "ui/compositor/layer_observer.h"
#include "ui/compositor/layer_type.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/transform.h"
namespace ui {
class Layer {
 public:
  explicit Layer(LayerType t = LAYER_NOT_DRAWN) : type_(t) {}
  ~Layer() {
    auto obs = observers_;
    for (LayerObserver* o : obs) o->LayerDestroyed(this);
    if (parent_) parent_->Remove(this);
    for (Layer* c : children_) c->parent_ = nullptr;
  }
  static std::unique_ptr<Layer> Create(LayerType t) { return std::make_unique<Layer>(t); }
  void AddObserver(LayerObserver* o) { observers_.push_back(o); }
  void RemoveObserver(LayerObserver* o) {
    observers_.erase(std::remove(observers_.begin(), observers_.end(), o), observers_.end());
  }
  void Add(Layer* child) {
    if (!child) return;
    if (child->parent_) child->parent_->Remove(child);
    child->parent_ = this;
    children_.push_back(child);
  }
  void Remove(Layer* child) {
    auto it = std::find(children_.begin(), children_.end(), child);
    if (it != children_.end()) {
      (*it)->parent_ = nullptr;
      children_.erase(it);
    }
  }
  Layer* parent() const { return parent_; }
  const std::vector<Layer*>& children() const { return children_; }
  void SetBounds(const gfx::Rect& b) { bounds_ = b; }
  const gfx::Rect& bounds() const { return bounds_; }
  void SetClipRect(const gfx::Rect& r) { clip_rect_ = r; }
  const gfx::Rect& clip_rect() const { return clip_rect_; }
  void SetMasksToBounds(bool m) { masks_to_bounds_ = m; }
  bool GetMasksToBounds() const { return masks_to_bounds_; }
  void SetRoundedCornerRadius(const gfx::RoundedCornersF& r) { rounded_corners_ = r; }
  const gfx::RoundedCornersF& rounded_corner_radii() const { return rounded_corners_; }
  void SetIsFastRoundedCorner(bool f) { is_fast_rounded_corner_ = f; }
  bool is_fast_rounded_corner() const { return is_fast_rounded_corner_; }
  void SetTransform(const gfx::Transform& t) { transform_ = t; }
  const gfx::Transform& transform() const { return transform_; }
  LayerType type_ = LAYER_NOT_DRAWN;
  Layer* parent_ = nullptr;
  std::vector<Layer*> children_;
  std::vector<LayerObserver*> observers_;
  gfx::Rect bounds_;
  gfx::Rect clip_rect_;
  bool masks_to_bounds_ = false;
  gfx::RoundedCornersF rounded_corners_;
  bool is_fast_rounded_corner_ = false;
  gfx::Transform transform_;
};
}  // namespace ui
""",
        "ui/views/view_observer.h": """
#pragma once
namespace views {
class View;
struct ViewHierarchyChangedDetails {};
class ViewObserver {
 public:
  virtual ~ViewObserver() = default;
  virtual void OnViewBoundsChanged(View*) {}
  virtual void OnViewLayerBoundsSet(View*) {}
  virtual void OnViewHierarchyChanged(View*, const ViewHierarchyChangedDetails&) {}
  virtual void OnViewVisibilityChanged(View*, View*, bool) {}
  virtual void OnViewIsDeleting(View*) {}
};
}  // namespace views
""",
        "ui/views/view.h": """
#pragma once
#include <algorithm>
#include <memory>
#include <vector>
#include "ui/compositor/layer.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view_observer.h"
namespace views {
class View {
 public:
  virtual ~View() {
    auto snap = observers_;
    for (ViewObserver* o : snap) o->OnViewIsDeleting(this);
  }
  void AddObserver(ViewObserver* o) { observers_.push_back(o); }
  void RemoveObserver(ViewObserver* o) {
    observers_.erase(std::remove(observers_.begin(), observers_.end(), o), observers_.end());
  }
  void SetPaintToLayer(ui::LayerType t = ui::LAYER_NOT_DRAWN) {
    layer_ = ui::Layer::Create(t);
    layer_->SetBounds(gfx::Rect(layer_origin_in_parent_, bounds_.size()));
    if (parent_layer_) parent_layer_->Add(layer_.get());
  }
  void DestroyLayer() { layer_.reset(); }
  ui::Layer* layer() { return layer_.get(); }
  const ui::Layer* layer() const { return layer_.get(); }
  void SetVisible(bool v) {
    if (visible_ == v) return;
    visible_ = v;
    auto snap = observers_;
    for (ViewObserver* o : snap) o->OnViewVisibilityChanged(this, this, v);
  }
  bool GetVisible() const { return visible_; }
  void SetBoundsRect(const gfx::Rect& r) {
    bounds_ = r;
    if (layer_) {
      layer_->SetBounds(gfx::Rect(layer_origin_in_parent_, bounds_.size()));
      auto snap = observers_;
      for (ViewObserver* o : snap) o->OnViewLayerBoundsSet(this);
    }
    auto snap = observers_;
    for (ViewObserver* o : snap) o->OnViewBoundsChanged(this);
  }
  void NotifyHierarchyChanged() {
    ViewHierarchyChangedDetails details;
    auto snap = observers_;
    for (ViewObserver* o : snap) o->OnViewHierarchyChanged(this, details);
  }
  void SimulateParentLayerMove(const gfx::Point& new_layer_origin, const gfx::Point& new_widget_origin) {
    layer_origin_in_parent_ = new_layer_origin;
    widget_origin_ = new_widget_origin;
    if (layer_) {
      layer_->SetBounds(gfx::Rect(new_layer_origin, bounds_.size()));
      auto snap = observers_;
      for (ViewObserver* o : snap) o->OnViewLayerBoundsSet(this);
    }
  }
  const gfx::Rect& bounds() const { return bounds_; }
  static void ConvertPointToWidget(const View* v, gfx::Point* pt) {
    if (!v || !pt) return;
    *pt = gfx::Point(pt->x() + v->widget_origin_.x(), pt->y() + v->widget_origin_.y());
  }
  // Mirrors M159 ui/views/view.cc:782-793, 1393-1406: child layer transform
  // shifts ConvertRectToWidget while parent container uses view bounds.
  static gfx::Rect ConvertChildToWidget(const View* container,
                                        const ui::Layer* child_layer,
                                        const gfx::Rect& local_rect) {
    int dx = container->widget_origin_.x();
    int dy = container->widget_origin_.y();
    if (child_layer) {
      dx += static_cast<int>(child_layer->transform().tx());
      dy += static_cast<int>(child_layer->transform().ty());
    }
    return gfx::Rect(local_rect.x() + dx, local_rect.y() + dy,
                     local_rect.width(), local_rect.height());
  }

  ui::Layer* parent_layer_ = nullptr;
  gfx::Point layer_origin_in_parent_;
  gfx::Point widget_origin_;
  gfx::Rect bounds_;
  bool visible_ = true;
  std::unique_ptr<ui::Layer> layer_;
  std::vector<ViewObserver*> observers_;
};
}  // namespace views
""",
    }
    clip_harness = r"""
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "chrome/browser/ui/zan/zan_compact_topbar_clip.h"
#undef min
#undef max
#include <cassert>
#include <cstdio>
#include <map>

int main() {
  ui::Layer root_layer(ui::LAYER_NOT_DRAWN);
  std::map<views::View*, gfx::RoundedCornersF> applied_corners;

  zan::ZanCompactTopbarWebClip clip;
  clip.SetContainerCornersCallback(
      [&](views::View* v, const gfx::RoundedCornersF& r) {
        applied_corners[v] = r;
      });

  // 1. Single-pane translucent reveal via native ui::Layer::SetClipRect:
  //    zero layer reparenting, zero container->layer()->bounds() mutation,
  //    zero child-layer transform mutation, zero ConvertRectToWidget shift (9->9->9),
  //    zero View layout reflow, and preserves pre-existing child transform (3, 7).
  auto c0 = std::make_unique<views::View>();
  c0->parent_layer_ = &root_layer;
  c0->layer_origin_in_parent_ = gfx::Point(248, 9);
  c0->widget_origin_ = gfx::Point(248, 9);
  c0->bounds_ = gfx::Rect(8, 9, 1024, 783);
  c0->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
  const gfx::Rect kPrevClip(1, 2, 100, 200);
  c0->layer()->SetClipRect(kPrevClip);
  c0->layer()->SetRoundedCornerRadius(gfx::RoundedCornersF(4.0f));
  ui::Layer web0(ui::LAYER_TEXTURED);
  c0->layer()->Add(&web0);
  ui::Layer transformed_child(ui::LAYER_TEXTURED);
  const gfx::Transform kExistingTransform = gfx::Transform::MakeTranslation(3.0f, 7.0f);
  transformed_child.SetTransform(kExistingTransform);
  c0->layer()->Add(&transformed_child);

  const gfx::RoundedCornersF kVisual(10.0f);
  const gfx::RoundedCornersF kRestore(10.0f);
  const gfx::Rect kLocalWeb(0, 0, 1024, 783);

  // Before clip: NativeViewHost widget y == 9.
  assert(views::View::ConvertChildToWidget(c0.get(), &web0, kLocalWeb).y() == 9);

  clip.Sync(33, /*is_translucent=*/true, /*split_drop_preview=*/false,
            {{c0.get(), kVisual, kRestore}});
  assert(clip.IsSuppressingContainerCorners(c0.get()));
  assert(applied_corners[c0.get()].IsEmpty());
  assert(c0->bounds() == gfx::Rect(8, 9, 1024, 783));          // 0 reflow!
  assert(c0->layer()->parent() == &root_layer);                // 0 reparenting!
  assert(c0->layer()->bounds() == gfx::Rect(248, 9, 1024, 783));  // bounds untouched!
  assert(c0->layer()->clip_rect() == gfx::Rect(0, 24, 1024, 759));
  assert(c0->layer()->GetMasksToBounds());
  assert(c0->layer()->rounded_corner_radii() == kVisual);
  assert(c0->layer()->is_fast_rounded_corner());
  // During clip: NativeViewHost widget y STILL 9 (zero -24 DIP shift)!
  assert(views::View::ConvertChildToWidget(c0.get(), &web0, kLocalWeb).y() == 9);
  assert(web0.transform().IsIdentity());
  assert(transformed_child.transform() == kExistingTransform);

  // 2. Sidebar drag / resize updates clip_rect live without touching layer bounds.
  c0->SimulateParentLayerMove(gfx::Point(288, 9), gfx::Point(288, 9));
  assert(c0->layer()->bounds() == gfx::Rect(288, 9, 1024, 783));
  assert(c0->layer()->clip_rect() == gfx::Rect(0, 24, 1024, 759));
  c0->SetBoundsRect(gfx::Rect(8, 9, 984, 740));
  assert(c0->layer()->bounds() == gfx::Rect(288, 9, 984, 740));
  assert(c0->layer()->clip_rect() == gfx::Rect(0, 24, 984, 716));

  // 3. Split view (2 visible containers) + overlay: real M159 CollectChildLayers
  //    sees parent_mismatches == 0 and collects both panes + overlay in Views Z-order!
  auto c1 = std::make_unique<views::View>();
  c1->parent_layer_ = &root_layer;
  c1->layer_origin_in_parent_ = gfx::Point(780, 9);
  c1->widget_origin_ = gfx::Point(780, 9);
  c1->bounds_ = gfx::Rect(500, 9, 492, 740);
  c1->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
  ui::Layer web1(ui::LAYER_TEXTURED);
  c1->layer()->Add(&web1);

  auto overlay = std::make_unique<views::View>();
  overlay->parent_layer_ = &root_layer;
  overlay->bounds_ = gfx::Rect(0, 0, 1280, 800);
  overlay->SetPaintToLayer(ui::LAYER_TEXTURED);

  const gfx::RoundedCornersF kSplit(6.0f);
  clip.Sync(33, true, false,
            {{c0.get(), kSplit, kSplit}, {c1.get(), kSplit, kSplit}});
  assert(clip.IsSuppressingContainerCorners(c0.get()));
  assert(clip.IsSuppressingContainerCorners(c1.get()));
  assert(c0->layer()->parent() == &root_layer);
  assert(c1->layer()->parent() == &root_layer);
  assert(c1->layer()->bounds() == gfx::Rect(780, 9, 492, 740));
  assert(c1->layer()->clip_rect() == gfx::Rect(0, 24, 492, 716));
  assert(c1->layer()->rounded_corner_radii() == kSplit);
  assert(web1.transform().IsIdentity());

  // Real M159 View::CollectChildLayers invariant:
  std::vector<views::View*> mcv_children = {c0.get(), c1.get(), overlay.get()};
  std::vector<ui::Layer*> collected;
  int parent_mismatches = 0;
  for (views::View* child : mcv_children) {
    if (ui::Layer* l = child->layer()) {
      if (l->parent() != &root_layer) {
        ++parent_mismatches;
        continue;
      }
      collected.push_back(l);
    }
  }
  assert(parent_mismatches == 0);
  assert(collected.size() == 3);
  assert(collected[0] == c0->layer() && collected[1] == c1->layer() &&
         collected[2] == overlay->layer());

  // 4. Reparenting container->layer() to a new parent layer while clipped:
  //    stays under new_parent, keeps clip_rect & radii, and TearDown restores
  //    exact prev_clip_rect + prev_rounded_corners without touching parent or transforms!
  {
    ui::Layer new_parent(ui::LAYER_NOT_DRAWN);
    new_parent.Add(c0->layer());
    c0->parent_layer_ = &new_parent;
    c0->SimulateParentLayerMove(gfx::Point(120, 9), gfx::Point(120, 9));
    assert(c0->layer()->parent() == &new_parent);
    assert(c0->layer()->bounds() == gfx::Rect(120, 9, 984, 740));
    assert(c0->layer()->clip_rect() == gfx::Rect(0, 24, 984, 716));
    assert(c0->layer()->rounded_corner_radii() == kSplit);

    clip.TearDown();
    assert(c0->layer()->parent() == &new_parent);
    assert(c0->layer()->bounds() == gfx::Rect(120, 9, 984, 740));
    assert(c0->layer()->clip_rect() == kPrevClip);
    assert(!c0->layer()->GetMasksToBounds());
    assert(c0->layer()->rounded_corner_radii() == gfx::RoundedCornersF(4.0f));
    assert(!c0->layer()->is_fast_rounded_corner());
    assert(views::View::ConvertChildToWidget(c0.get(), &web0, kLocalWeb).y() == 9);
    assert(web0.transform().IsIdentity());
    assert(transformed_child.transform() == kExistingTransform);
    assert(applied_corners[c0.get()] == kSplit);
    assert(applied_corners[c1.get()] == kSplit);

    // Move c0 back to root_layer for subsequent checks.
    root_layer.Add(c0->layer());
    c0->parent_layer_ = &root_layer;
    c0->SimulateParentLayerMove(gfx::Point(288, 9), gfx::Point(288, 9));
  }

  // 5. Dynamic ui::Layer::Add(&late) without ViewObserver notification, plus
  //    M159-order removal (notify before Remove): zero residual transform!
  clip.Sync(33, true, false, {{c0.get(), kVisual, kRestore}});
  {
    ui::Layer late(ui::LAYER_TEXTURED);
    c0->layer()->Add(&late);  // no ViewObserver fired
    assert(late.transform().IsIdentity());
    // M159 order: hierarchy/removed notification fires BEFORE OrphanLayers removes layer.
    c0->NotifyHierarchyChanged();
    c0->layer()->Remove(&late);
    assert(late.transform().IsIdentity());
  }

  // 6. Split drop preview activation tears down clip and restores prev_clip_rect/corners.
  clip.Sync(33, true, /*split_drop_preview=*/true,
            {{c0.get(), kVisual, kRestore}});
  assert(!clip.IsSuppressingContainerCorners(c0.get()));
  assert(c0->layer()->clip_rect() == kPrevClip);
  assert(applied_corners[c0.get()] == kRestore);

  // 7. Split drop preview exit re-attaches clip; opaque theme switch tears down cleanly.
  clip.Sync(33, true, /*split_drop_preview=*/false,
            {{c0.get(), kVisual, kRestore}});
  assert(clip.IsSuppressingContainerCorners(c0.get()));
  assert(c0->layer()->clip_rect() == gfx::Rect(0, 24, 984, 716));
  clip.Sync(33, /*is_translucent=*/false, false,
            {{c0.get(), kVisual, kRestore}});
  assert(!clip.IsSuppressingContainerCorners(c0.get()));
  assert(c0->layer()->clip_rect() == kPrevClip);
  assert(applied_corners[c0.get()] == kRestore);

  // 8. Container starting without a layer (owns_container_layer=true): creates on
  //    activate and destroys on TearDown.
  {
    auto c_nolayer = std::make_unique<views::View>();
    c_nolayer->parent_layer_ = &root_layer;
    c_nolayer->layer_origin_in_parent_ = gfx::Point(248, 9);
    c_nolayer->widget_origin_ = gfx::Point(248, 9);
    c_nolayer->bounds_ = gfx::Rect(8, 9, 1024, 783);
    assert(c_nolayer->layer() == nullptr);
    clip.Sync(33, true, false, {{c_nolayer.get(), kVisual, kRestore}});
    assert(c_nolayer->layer() != nullptr);
    assert(c_nolayer->layer()->parent() == &root_layer);
    assert(c_nolayer->layer()->bounds() == gfx::Rect(248, 9, 1024, 783));
    assert(c_nolayer->layer()->clip_rect() == gfx::Rect(0, 24, 1024, 759));
    clip.Sync(0, true, false, {{c_nolayer.get(), kVisual, kRestore}});
    assert(c_nolayer->layer() == nullptr);
    assert(applied_corners[c_nolayer.get()] == kRestore);
  }

  // 9. Container destruction while attached leaves surviving child layer with
  //    zero residual transform and zero dangling pointers (ASan).
  clip.Sync(33, true, false, {{c0.get(), kVisual, kRestore}});
  assert(clip.IsSuppressingContainerCorners(c0.get()));
  c0.reset();
  assert(web0.transform().IsIdentity());
  assert(transformed_child.transform() == kExistingTransform);
  clip.TearDown();

  std::printf("COMPACT_TOPBAR_WEB_CLIP_RUNTIME_PASS\n");
  return 0;
}
"""
    clip_dir = tmp_path / "web_clip"
    clip_dir.mkdir()
    out = _compile_and_run(
        clip_harness,
        "compact_topbar_web_clip_test",
        tmp_dir=clip_dir,
        extra_sources=[ZAN_DIR / "zan_compact_topbar_clip.cc"],
        mock_headers=mock_headers,
        capture_output=True,
        cxx=compiler,
    )
    print(out.strip())
    assert "COMPACT_TOPBAR_WEB_CLIP_RUNTIME_PASS" in out

    # Multi-observer RegisterCompactTopbarObserver / SetCompactTopbarBottom probe
    hooks_src = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
    state_start = hooks_src.index("struct CompactTopbarState {")
    state_end = hooks_src.index("using FrameColorCallbackEntry", state_start)
    fns_start = hooks_src.index("void SetCompactTopbarBottom(")
    fns_end = hooks_src.index("void NotifyFrameColorChanged(", fns_start)
    hooks_probe = f"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <type_traits>
#include <utility>
#include <vector>

struct BrowserWindowInterface {{}};
namespace base {{
template <typename T>
class NoDestructor {{
 public:
  T& operator*() {{ return val_; }}
 private:
  T val_;
}};
template <typename Sig>
class RepeatingCallback {{
 public:
  RepeatingCallback() = default;
  RepeatingCallback(const RepeatingCallback&) = default;
  RepeatingCallback(RepeatingCallback&&) = default;
  RepeatingCallback& operator=(const RepeatingCallback&) = default;
  RepeatingCallback& operator=(RepeatingCallback&&) = default;
  template <typename F,
            typename = std::enable_if_t<!std::is_same_v<std::decay_t<F>, RepeatingCallback>>>
  RepeatingCallback(F&& f) : fn_(std::forward<F>(f)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn_); }}
  template <typename... Args>
  void Run(Args&&... args) const {{ fn_(std::forward<Args>(args)...); }}
  void Reset() {{ fn_ = nullptr; }}
 private:
  std::function<Sig> fn_;
}};
}}  // namespace base

namespace zan {{
{hooks_src[state_start:state_end]}
{hooks_src[fns_start:fns_end]}
}}  // namespace zan

int main() {{
  BrowserWindowInterface b1;
  int seen1 = -1, seen2 = -1, count1 = 0, count2 = 0;
  int cur1 = -1, cur2 = -1;
  uint64_t t1 = zan::RegisterCompactTopbarObserver(&b1, &cur1, [&](int b) {{
    seen1 = b;
    ++count1;
  }});
  assert(t1 != 0 && cur1 == 0);
  zan::SetCompactTopbarBottom(&b1, 33);
  assert(seen1 == 33 && count1 == 1);

  // Second simultaneous observer gets current_bottom and subsequent updates.
  uint64_t t2 = zan::RegisterCompactTopbarObserver(&b1, &cur2, [&](int b) {{
    seen2 = b;
    ++count2;
  }});
  assert(t2 != 0 && t2 != t1 && cur2 == 33);
  zan::SetCompactTopbarBottom(&b1, 41);
  assert(seen1 == 41 && count1 == 2 && seen2 == 41 && count2 == 1);

  // Reentrant unregistration during notification must not crash or skip other observer.
  uint64_t t3 = 0;
  int seen3 = -1;
  t3 = zan::RegisterCompactTopbarObserver(&b1, nullptr, [&](int b) {{
    seen3 = b;
    zan::UnregisterCompactTopbarObserver(t3);
  }});
  zan::SetCompactTopbarBottom(&b1, 0);
  assert(seen1 == 0 && seen2 == 0 && seen3 == 0);

  // t3 was removed; t1 and t2 still fire.
  seen3 = -99;
  zan::SetCompactTopbarBottom(&b1, 32);
  assert(seen1 == 32 && seen2 == 32 && seen3 == -99);

  zan::UnregisterCompactTopbarObserver(t1);
  zan::SetCompactTopbarBottom(&b1, 0);
  assert(seen1 == 32 && seen2 == 0);
  zan::UnregisterCompactTopbarObserver(t2);

  // Reentrancy regression 1: Observer A unregisters Observer B during dispatch
  // -> B MUST NOT be called (called_after_unregister == 0).
  {{
    BrowserWindowInterface b2;
    uint64_t tb = 0;
    int called_after_unregister = 0;
    uint64_t ta = zan::RegisterCompactTopbarObserver(&b2, nullptr, [&](int) {{
      zan::UnregisterCompactTopbarObserver(tb);
    }});
    tb = zan::RegisterCompactTopbarObserver(&b2, nullptr, [&](int) {{
      ++called_after_unregister;
    }});
    zan::SetCompactTopbarBottom(&b2, 33);
    assert(called_after_unregister == 0);
    zan::UnregisterCompactTopbarObserver(ta);
    zan::SetCompactTopbarBottom(&b2, 0);
  }}

  // Reentrancy regression 2: Observer A reentrantly sets bottom=0 while
  // dispatching 33 -> subsequent Observer B must see final 0, never stale 33!
  {{
    BrowserWindowInterface b3;
    int last_observer_bottom = -1;
    uint64_t ta = zan::RegisterCompactTopbarObserver(&b3, nullptr, [&](int v) {{
      if (v == 33) zan::SetCompactTopbarBottom(&b3, 0);
    }});
    uint64_t tb = zan::RegisterCompactTopbarObserver(&b3, nullptr, [&](int v) {{
      last_observer_bottom = v;
    }});
    zan::SetCompactTopbarBottom(&b3, 33);
    int stored_bottom = -1;
    uint64_t tc = zan::RegisterCompactTopbarObserver(&b3, &stored_bottom, nullptr);
    assert(tc == 0);
    assert(stored_bottom == 0 && last_observer_bottom == 0);
    zan::UnregisterCompactTopbarObserver(ta);
    zan::UnregisterCompactTopbarObserver(tb);
  }}

  std::printf("COMPACT_TOPBAR_MULTI_OBSERVER_PASS\\n");
  return 0;
}}
"""
    obs_out = _compile_and_run(
        hooks_probe,
        "compact_topbar_multi_observer_test",
        tmp_dir=tmp_path,
        capture_output=True,
        cxx=compiler,
    )
    print(obs_out.strip())
    assert "COMPACT_TOPBAR_MULTI_OBSERVER_PASS" in obs_out


def main() -> None:
    compiler = cxx_compiler()
    with tempfile.TemporaryDirectory(prefix="zan_compact_hdr_") as td:
        td_path = pathlib.Path(td)
        run_policy_probe(compiler, td_path)
        run_extracted_descent_and_snap_probes(compiler, td_path)
        run_caption_fill_probe(compiler, td_path)
        run_caption_contrast_probe(compiler, td_path)
        run_compact_topbar_opaque_and_acrylic_probe(compiler, td_path)
        run_web_clip_and_observer_probes(compiler, td_path)
    print("COMPACT_HEADER_POLICY_TEST_PASS")


if __name__ == "__main__":
    main()
