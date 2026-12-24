#!/usr/bin/env python3
"""Offline C++20 regression test for Windows Zen-style Compact Topbar (fixed web
layout + outer CCV dynamic rounded-corner curtain + cached nine-patch shadow +
transparent native Acrylic/Mica caption host + single BeginMainFrame controller).

Compiles and executes five probes under `-std=c++20 -Wall -Wextra -Werror`
(plus ASan/UBSan on POSIX):
  1. Pure `zan_compact_header_policy.h`:
     - Exact Zen constants (8 -> 34 DIP, 26 DIP travel, 200ms reveal/hide delay,
       150ms CSS cubic-bezier(0.42, 0, 0.58, 1) ease-in-out, 150 DIP overshoot).
     - Mid-flight CSS reversal shortening (`CompactCurtainAnimation`).
     - Full-width web-area bounds & trigger band across restored/maximized,
       LTR/RTL, docked sidebar vs floating flyout vs collapsed sidebar.
     - Hard geometry invariants across all 240Hz steps & Split View:
       0px web bounds/origin shift, clip bottom == card bottom,
       visible_card.top == edge_y, caption clip == edge_y - visible_top,
       web_intercept protects all clipped pixels even during kHiding.
     - Static 34 DIP controls strip reservation & Win11 Snap Layouts keep-open.
  2. Real extracted `BrowserView::ShouldDescendIntoChildForEventHandling`,
     `BrowserFrameViewWin::NonClientHitTest`, and `ZanCompactCaptionHost`:
     - Shared live geometry blocks clicks on still-clipped web pixels during
       kRevealing, kVisible, kHidePending, and kHiding; passes through at kHidden.
     - Full-width transparent caption bar returns HTCAPTION / HTMINBUTTON /
       HTMAXBUTTON / HTCLOSE / HTTOP* across restored/maximized & LTR/RTL.
     - Static 34 DIP strip hit-test matrix across 3 sources x restored/maximized
       x LTR/RTL (6/6 + RTL mirrored).
  3. Real production `zan_compact_topbar_controller.cc` state machine:
     - 200ms cancelable reveal delay (quick pass-through produces 0 animation).
     - 150ms cubic-bezier opening & closing on BeginMainFrame timestamps.
     - 200ms cancelable hide delay & mid-flight reversal shortening.
     - 150 DIP outside-window top overshoot (requires prior top-edge crossing
       on active window) + Win11 Snap Layouts keep-open + Alt+Shift+Y / Esc /
       Touch 16 DIP / Reduced Motion / inactive window dismissal.
  4. Real production `zan_compact_curtain.cc`:
     - Single-attach LAYER_NOT_DRAWN outer CCV clip with 0px view bounds change,
       inner CCV corner suppression & restore, 0 nine-patch rebuilds across
       36-frame animation sweep, side shadow shift+clip sync, tiny-card opacity
       guard, Split View dual CCV + split header fade-out + divider top clip,
       Empty NTP (empty_canvas + Texture NTP + Remote NTP child radii clear),
       and mutual exclusion with ZanSplitDropPreviewController.
  5. Real extracted `GetBrowserLayoutParams`, `GetCaptionButtonBounds`,
     `GetZanCompactCaptionBackground`, `zan_hooks.cc` compact/obstruction/static
     strip registries, and manifest hygiene (transparent host, no OnPaint,
     no translucent_surface_fallback on topbar, retired clip files stay retired).
"""

import concurrent.futures
import json
import pathlib
import tempfile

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
  static_assert(kZanCompactHideDelayMs == 200);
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
    if (geom.bar_visible) {
      check(geom.caption_clip_local.bottom() == geom.edge_y - geom.visible_top_y,
            "Caption clip bottom equals exact exposed titlebar height");
      check(geom.web_intercept_visual == geom.revealed_bar_visual,
            "web_intercept_visual matches revealed_bar_visual whenever bar is open");
    } else {
      check(geom.caption_clip_local.IsEmpty() &&
                geom.revealed_bar_visual.IsEmpty() &&
                geom.web_intercept_visual.IsEmpty() &&
                !geom.buttons_interactive && geom.caption_opacity == 0.0f,
            "Zero-travel frame keeps clip/intercept empty and buttons non-interactive");
    }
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
  // First frame of kRevealing at progress==0 must NEVER expose interactive buttons.
  const CompactFrameGeometry reveal_zero =
      ComputeCompactFrameGeometry(0, full_bar, 0.0, CompactTopbarState::kRevealing);
  check(!reveal_zero.bar_visible && !reveal_zero.buttons_interactive &&
            reveal_zero.revealed_bar_visual.IsEmpty() &&
            reveal_zero.web_intercept_visual.IsEmpty() &&
            reveal_zero.caption_opacity == 0.0f,
        "kRevealing at progress==0 keeps bar hidden and buttons non-interactive");
  // Early reveal (progress==0.25) intercepts clipped pixels but keeps buttons disabled.
  const CompactFrameGeometry reveal_early =
      ComputeCompactFrameGeometry(0, full_bar, 0.25, CompactTopbarState::kRevealing);
  check(reveal_early.bar_visible && !reveal_early.buttons_interactive &&
            reveal_early.web_intercept_visual == reveal_early.revealed_bar_visual &&
            !reveal_early.web_intercept_visual.IsEmpty(),
        "kRevealing at progress==0.25 intercepts clipped pixels without enabling buttons");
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
  check(!ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                             false, false),
        "Normal web page uses Zen curtain, not static strip");
  check(ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                            true, false) &&
            ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                                false, true),
        "Legacy HWND / Route D reserve static 34 DIP strip");
  check(!ShouldReserveStaticWinControlsStrip(true, true, true, false, false, false,
                                             true, true) &&
            !ShouldReserveStaticWinControlsStrip(true, true, false, true, false, false,
                                                 true, true),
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
    src_path = tmp_path / "policy_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "policy_probe")
    assert "POLICY_PROBE_PASS checks=" in out, out


def run_hittest_and_host_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Extracts REAL BrowserView::ShouldDescendIntoChildForEventHandling,
    BrowserFrameViewWin::NonClientHitTest, and ZanCompactCaptionHost directly
    from 0004 & 0005 and tests live geometry routing + static 34 DIP strip."""
    bv_src = patch_source(BROWSER_VIEW)
    fw_src = patch_source(FRAME_WIN_CC)

    win_idx = bv_src.index(
        "#if BUILDFLAG(IS_WIN)\n  // Protect every currently-clipped web pixel"
    )
    end_idx = bv_src.index("  return true;\n}", win_idx) + len("  return true;\n}")
    should_descend_body = bv_src[win_idx:end_idx]

    nc_start = fw_src.index("int BrowserFrameViewWin::NonClientHitTest(")
    nc_open = fw_src.index("{", nc_start) + 1
    nc_end = fw_src.index("  // If the point isn", nc_open)
    nc_body = fw_src[nc_open:nc_end]
    host_cls = cpp_method(fw_src, "class BrowserFrameViewWin::ZanCompactCaptionHost")
    host_cls = host_cls.replace("BrowserFrameViewWin::", "").replace(
        "  METADATA_HEADER(ZanCompactCaptionHost, views::View)\n", ""
    )

    assert "OnPaint" not in host_cls, "ZanCompactCaptionHost must stay 100% transparent (no OnPaint)"
    assert "translucent_surface_fallback" not in fw_src, (
        "browser_frame_view_win.cc must not force translucent surfaces opaque"
    )

    src = f"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include "zan_compact_header_policy.h"
#include "zan_frame_drag_policy.h"

#define BUILDFLAG(X) 1
#define HTNOWHERE 0
#define HTCLIENT 1
#define HTCAPTION 2
#define HTMINBUTTON 8
#define HTMAXBUTTON 9
#define HTTOP 12
#define HTTOPLEFT 13
#define HTTOPRIGHT 14
#define HTCLOSE 20

struct BrowserWindowInterface {{}};
namespace ui {{
enum LayerType {{ LAYER_TEXTURED, LAYER_NOT_DRAWN }};
struct Layer {{
  bool fills_opaquely = true;
  bool masks_to_bounds = false;
  float opacity = 1.0f;
  int clip_x = 0, clip_y = 0, clip_w = 0, clip_h = 0;
  void SetFillsBoundsOpaquely(bool v) {{ fills_opaquely = v; }}
  void SetMasksToBounds(bool v) {{ masks_to_bounds = v; }}
  void SetOpacity(float v) {{ opacity = v; }}
  template <class R>
  void SetClipRect(const R& r) {{
    clip_x = r.x(); clip_y = r.y(); clip_w = r.width(); clip_h = r.height();
  }}
}};
}}  // namespace ui

namespace gfx {{
struct Point {{
  int x_ = 0, y_ = 0;
  Point() = default;
  Point(int x, int y) : x_(x), y_(y) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
}};
struct Insets {{
  int t = 0, l = 0, b = 0, r = 0;
  static Insets TLBR(int t, int l, int b, int r) {{ return {{t, l, b, r}}; }}
}};
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  bool Contains(const Point& p) const {{
    return p.x() >= x_ && p.x() < x_ + w_ && p.y() >= y_ && p.y() < y_ + h_;
  }}
}};
}}  // namespace gfx

namespace views {{
class View {{
 public:
  virtual ~View() = default;
  int id_ = 0;
  bool visible_ = true;
  bool events_ = true;
  gfx::Rect bounds_;
  View* parent_ = nullptr;
  std::unique_ptr<ui::Layer> layer_;
  void SetID(int id) {{ id_ = id; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  bool GetVisible() const {{ return visible_; }}
  void SetCanProcessEventsWithinSubtree(bool v) {{ events_ = v; }}
  bool GetCanProcessEventsWithinSubtree() const {{ return events_; }}
  void SetPaintToLayer(ui::LayerType) {{ layer_ = std::make_unique<ui::Layer>(); }}
  ui::Layer* layer() {{ return layer_.get(); }}
  int width() const {{ return bounds_.width(); }}
  int height() const {{ return bounds_.height(); }}
  gfx::Rect bounds() const {{ return bounds_; }}
  View* parent() const {{ return parent_; }}
  virtual bool HitTestPoint(const gfx::Point& p) const {{
    return p.x() >= 0 && p.x() < bounds_.width() &&
           p.y() >= 0 && p.y() < bounds_.height();
  }}
  static gfx::Point ConvertPointToTarget(const View* src, const View* dst, gfx::Point p) {{
    auto origin = [](const View* v) {{
      int x = 0, y = 0;
      while (v) {{ x += v->bounds_.x(); y += v->bounds_.y(); v = v->parent_; }}
      return gfx::Point(x, y);
    }};
    auto s = origin(src), d = origin(dst);
    return gfx::Point(p.x() + s.x() - d.x(), p.y() + s.y() - d.y());
  }}
}};
struct Widget {{
  View root;
  View* GetRootView() {{ return &root; }}
}};
}}  // namespace views

namespace zan {{
inline constexpr int kZanCompactTopbarHeight = 34;
inline bool g_shell = true;
inline bool g_member = false;
inline CompactHeaderRect g_intercept;
inline bool IsShellEnabled() {{ return g_shell; }}
inline bool IsMemberBrowser(const BrowserWindowInterface*) {{ return g_member; }}
inline bool IsPointInCompactInterceptRectForBrowser(
    const BrowserWindowInterface*, int x, int y) {{
  return g_intercept.Contains(x, y);
}}
}}  // namespace zan

{host_cls};

struct CaptionButtons : views::View {{
  bool is_rtl = false;
  int NonClientHitTest(const gfx::Point& p) const {{
    if (!HitTestPoint(p)) return HTNOWHERE;
    // 3 buttons x 46 DIP = 138 DIP: LTR [Min|Max|Close], RTL [Close|Max|Min].
    int idx = p.x() / 46;
    if (is_rtl) {{
      if (idx == 0) return HTCLOSE;
      if (idx == 1) return HTMAXBUTTON;
      return HTMINBUTTON;
    }}
    if (idx == 0) return HTMINBUTTON;
    if (idx == 1) return HTMAXBUTTON;
    return HTCLOSE;
  }}
}};

enum class LayoutConstant {{ kTabStripPadding }};
struct WidgetDelegate {{ bool CanResize() const {{ return true; }} }};
struct BrowserWidget {{
  WidgetDelegate del;
  WidgetDelegate* widget_delegate() {{ return &del; }}
}};
struct BrowserViewStub {{
  BrowserWindowInterface bwi;
  BrowserWindowInterface* browser() {{ return &bwi; }}
  int NonClientHitTest(const gfx::Point&) {{ return HTCLIENT; }}
}};
struct BrowserFrameView : views::View {{
  int NonClientHitTest(const gfx::Point&) {{ return HTNOWHERE; }}
}};

struct BrowserFrameViewWin : BrowserFrameView {{
  BrowserWidget bw;
  BrowserViewStub bv;
  CaptionButtons cap_btns;
  CaptionButtons* caption_button_container_ = &cap_btns;
  ZanCompactCaptionHost host_view;
  ZanCompactCaptionHost* zan_compact_topbar_ = &host_view;
  zan::CompactFrameGeometry zan_compact_geometry_;
  bool compact_mode = true;
  bool static_strip_mode = false;
  bool maximized = false;
  int window_top_y = 1;
  bool IsZanCompactTopbarMode() const {{ return compact_mode; }}
  bool IsZanStaticControlsStripMode() const {{ return static_strip_mode; }}
  bool IsMaximized() const {{ return maximized; }}
  int WindowTopY() const {{ return window_top_y; }}
  int FrameBorderThickness() const {{ return 0; }}
  int GetLayoutConstant(LayoutConstant) const {{ return 6; }}
  BrowserWidget* browser_widget() {{ return &bw; }}
  BrowserViewStub* GetBrowserView() {{ return &bv; }}
  int GetHTComponentForFrame(const gfx::Point& p, gfx::Insets border, int top_b, int corner_w, bool can_resize) {{
    if (!can_resize) return HTNOWHERE;
    if (p.y() >= 0 && p.y() < border.t && p.y() < top_b) {{
      if (p.x() < corner_w) return HTTOPLEFT;
      if (p.x() >= width() - corner_w) return HTTOPRIGHT;
      return HTTOP;
    }}
    return HTNOWHERE;
  }}
  int NonClientHitTest(const gfx::Point& point);
  int RemainingTail(const gfx::Point&) {{ return HTCLIENT; }}
}};

// Splice only the compact + static strip + resize portion of NonClientHitTest.
int BrowserFrameViewWin::NonClientHitTest(const gfx::Point& point) {{
{nc_body}
  return HTCLIENT;
}}

struct BrowserViewEventHarness {{
  views::Widget widget;
  BrowserFrameViewWin frame;
  BrowserWindowInterface bwi;
  BrowserWindowInterface* browser_ = &bwi;
  views::Widget* GetWidget() {{ return &widget; }}
  views::View* GetFrameView() {{ return &frame; }}
  bool ShouldDescend(const gfx::Point& location) {{
{should_descend_body}
}};

static int g_checks = 0;
static void check(bool cond, const char* msg) {{
  ++g_checks;
  if (!cond) {{
    std::fprintf(stderr, "FAIL: %s\\n", msg);
    std::exit(1);
  }}
}}

int main() {{
  BrowserViewEventHarness h;
  h.widget.root.bounds_ = gfx::Rect(0, 0, 1280, 800);
  h.frame.parent_ = &h.widget.root;
  h.frame.bounds_ = gfx::Rect(0, 0, 1280, 800);
  h.frame.host_view.parent_ = &h.frame;
  h.frame.host_view.bounds_ = gfx::Rect(240, 0, 1040, 34);
  h.frame.cap_btns.parent_ = &h.frame.host_view;
  h.frame.cap_btns.bounds_ = gfx::Rect(902, 1, 138, 33);

  // 1. Transparent host never fills opaquely.
  check(h.frame.host_view.layer() && !h.frame.host_view.layer()->fills_opaquely,
        "ZanCompactCaptionHost layer is transparent");

  // 2. Hidden state passes all clicks through to web content.
  const zan::CompactHeaderRect bar{{240, 0, 1040, 34}};
  auto g_hidden = zan::ComputeCompactFrameGeometry(0, bar, 0.0, zan::CompactTopbarState::kHidden);
  h.frame.zan_compact_geometry_ = g_hidden;
  h.frame.host_view.ApplyGeometry(g_hidden);
  zan::g_intercept = g_hidden.web_intercept_visual;
  check(h.ShouldDescend({{600, 15}}) && h.ShouldDescend({{1250, 15}}),
        "Hidden curtain lets web receive clicks");
  check(h.frame.NonClientHitTest({{600, 15}}) == HTCLIENT,
        "Hidden curtain returns HTCLIENT over web");

  // 2b. First frame of kRevealing at progress==0 (Astra R1 P1-1):
  //     transparent bar must NOT return HTCLOSE or enable button events.
  auto g_rev0 = zan::ComputeCompactFrameGeometry(0, bar, 0.0, zan::CompactTopbarState::kRevealing);
  h.frame.zan_compact_geometry_ = g_rev0;
  h.frame.host_view.ApplyGeometry(g_rev0);
  zan::g_intercept = g_rev0.web_intercept_visual;
  check(!h.frame.host_view.GetVisible() &&
            !h.frame.host_view.GetCanProcessEventsWithinSubtree() &&
            h.frame.host_view.layer()->opacity == 0.0f,
        "kRevealing progress==0 keeps caption host hidden and non-interactive");
  check(h.frame.NonClientHitTest({{1260, 5}}) == HTCLIENT &&
            h.ShouldDescend({{1260, 5}}),
        "kRevealing progress==0 never hits invisible Close button");
  // Early kRevealing (progress==0.25, edge_y==15): protects clipped pixels without firing HTCLOSE.
  auto g_rev25 = zan::ComputeCompactFrameGeometry(0, bar, 0.25, zan::CompactTopbarState::kRevealing);
  h.frame.zan_compact_geometry_ = g_rev25;
  h.frame.host_view.ApplyGeometry(g_rev25);
  zan::g_intercept = g_rev25.web_intercept_visual;
  check(h.frame.NonClientHitTest({{1260, 5}}) == HTTOP &&
            h.frame.NonClientHitTest({{1260, 10}}) == HTCAPTION &&
            !h.ShouldDescend({{1260, 5}}) && !h.ShouldDescend({{1260, 10}}),
        "Early kRevealing protects clipped pixels (HTTOP/HTCAPTION) without firing HTCLOSE");

  // 3. Visible state: full-width HTCAPTION, native buttons, top 1 DIP HTTOP, web protected.
  auto g_open = zan::ComputeCompactFrameGeometry(0, bar, 1.0, zan::CompactTopbarState::kVisible);
  h.frame.zan_compact_geometry_ = g_open;
  h.frame.host_view.ApplyGeometry(g_open);
  zan::g_intercept = g_open.web_intercept_visual;
  check(!h.ShouldDescend({{240, 15}}) && !h.ShouldDescend({{700, 33}}) &&
            !h.ShouldDescend({{1260, 15}}) && h.ShouldDescend({{700, 34}}) &&
            h.ShouldDescend({{100, 15}}),
        "Visible curtain protects [240,1280)x[0,34) and leaves web>=34 & sidebar untouched");
  check(h.frame.NonClientHitTest({{600, 20}}) == HTCAPTION,
        "Full-width transparent titlebar returns HTCAPTION");
  check(h.frame.NonClientHitTest({{1160, 15}}) == HTMINBUTTON &&
            h.frame.NonClientHitTest({{1200, 15}}) == HTMAXBUTTON &&
            h.frame.NonClientHitTest({{1260, 15}}) == HTCLOSE,
        "Caption buttons return HTMINBUTTON/HTMAXBUTTON/HTCLOSE");
  check(h.frame.NonClientHitTest({{600, 0}}) == HTTOP &&
            h.frame.NonClientHitTest({{1275, 0}}) == HTTOPRIGHT,
        "Restored outermost top 1 DIP preserves HTTOP / HTTOPRIGHT resize");

  // 4. Hiding at 50% (edge_y = 21): STILL protects clipped web [0,21) & disables buttons!
  auto g_hide = zan::ComputeCompactFrameGeometry(0, bar, 0.5, zan::CompactTopbarState::kHiding);
  h.frame.zan_compact_geometry_ = g_hide;
  h.frame.host_view.ApplyGeometry(g_hide);
  zan::g_intercept = g_hide.web_intercept_visual;
  check(!h.ShouldDescend({{600, 20}}) && h.ShouldDescend({{600, 21}}),
        "kHiding protects clipped pixels y<21 and releases unclipped y>=21");
  check(!h.frame.host_view.GetCanProcessEventsWithinSubtree(),
        "Buttons disabled during kHiding");
  check(h.frame.NonClientHitTest({{1260, 15}}) == HTCAPTION,
        "kHiding returns HTCAPTION over clipped area (never clicks hiding Close button)");

  // 4b. Compact-mode RTL hit-testing (trailing sidebar [1040,1280), caption host [0,1040)).
  h.frame.host_view.bounds_ = gfx::Rect(0, 0, 1040, 34);
  h.frame.cap_btns.is_rtl = true;
  h.frame.cap_btns.bounds_ = gfx::Rect(0, 1, 138, 33);
  const zan::CompactHeaderRect rtl_bar{{0, 0, 1040, 34}};
  auto g_rtl0 = zan::ComputeCompactFrameGeometry(0, rtl_bar, 0.0, zan::CompactTopbarState::kRevealing);
  h.frame.zan_compact_geometry_ = g_rtl0;
  h.frame.host_view.ApplyGeometry(g_rtl0);
  zan::g_intercept = g_rtl0.web_intercept_visual;
  check(h.frame.NonClientHitTest({{10, 5}}) == HTCLIENT && h.ShouldDescend({{10, 5}}),
        "Compact RTL progress==0 never hits invisible Close button");
  auto g_rtl_open = zan::ComputeCompactFrameGeometry(0, rtl_bar, 1.0, zan::CompactTopbarState::kVisible);
  h.frame.zan_compact_geometry_ = g_rtl_open;
  h.frame.host_view.ApplyGeometry(g_rtl_open);
  zan::g_intercept = g_rtl_open.web_intercept_visual;
  check(h.frame.NonClientHitTest({{10, 15}}) == HTCLOSE &&
            h.frame.NonClientHitTest({{60, 15}}) == HTMAXBUTTON &&
            h.frame.NonClientHitTest({{110, 15}}) == HTMINBUTTON &&
            h.frame.NonClientHitTest({{600, 15}}) == HTCAPTION &&
            h.frame.NonClientHitTest({{1100, 15}}) == HTCLIENT,
        "Compact RTL routes top-left Close/Max/Min, center HTCAPTION, trailing sidebar HTCLIENT");
  check(!h.ShouldDescend({{10, 15}}) && !h.ShouldDescend({{600, 33}}) &&
            h.ShouldDescend({{600, 34}}) && h.ShouldDescend({{1100, 15}}),
        "Compact RTL web intercept protects [0,1040)x[0,34) and leaves web>=34 & sidebar open");
  h.frame.cap_btns.is_rtl = false;

  // 5. Static 34 DIP strip matrix: 3 sources x restored/maximized x LTR/RTL.
  h.frame.compact_mode = false;
  h.frame.static_strip_mode = true;
  h.frame.cap_btns.parent_ = &h.frame;
  for (bool rtl : {{false, true}}) {{
    for (bool maxd : {{false, true}}) {{
      h.frame.maximized = maxd;
      h.frame.window_top_y = maxd ? 8 : 1;
      const int vis_top = zan::ComputeCompactVisibleTopY(h.frame.window_top_y, maxd);
      h.frame.cap_btns.is_rtl = rtl;
      h.frame.cap_btns.bounds_ =
          gfx::Rect(rtl ? 0 : 1142, h.frame.window_top_y, 138,
                    vis_top + 34 - h.frame.window_top_y);
      const int close_x = rtl ? 10 : 1265;
      const int max_x = rtl ? 60 : 1205;
      const int min_x = rtl ? 110 : 1155;
      const int cap_x = 640;
      const int mid_y = vis_top + 16;
      check(h.frame.NonClientHitTest({{cap_x, mid_y}}) == HTCAPTION,
            "Static strip blank area returns HTCAPTION");
      check(h.frame.NonClientHitTest({{min_x, mid_y}}) == HTMINBUTTON &&
                h.frame.NonClientHitTest({{max_x, mid_y}}) == HTMAXBUTTON &&
                h.frame.NonClientHitTest({{close_x, mid_y}}) == HTCLOSE,
            "Static strip buttons route HTMINBUTTON/HTMAXBUTTON/HTCLOSE");
      if (maxd) {{
        check(h.frame.NonClientHitTest({{close_x, 0}}) == HTCLOSE &&
                  h.frame.NonClientHitTest({{cap_x, 0}}) == HTCAPTION,
              "Maximized static strip y=0 preserves Fitts Close & HTCAPTION");
      }} else {{
        check(h.frame.NonClientHitTest({{cap_x, 0}}) == HTTOP,
              "Restored static strip y=0 preserves HTTOP resize");
      }}
      check(h.frame.NonClientHitTest({{cap_x, vis_top + 34}}) == HTCLIENT,
            "Below static 34 DIP strip returns HTCLIENT");
    }}
  }}

  std::printf("HITTEST_HOST_PROBE_PASS checks=%d\\n", g_checks);
  return 0;
}}
"""
    src_path = tmp_path / "hittest_host_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "hittest_host_probe")
    assert "HITTEST_HOST_PROBE_PASS checks=" in out, out


def run_controller_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compiles and runs the REAL zan_compact_topbar_controller.cc state machine."""
    ctrl_cc = (ZAN_DIR / "zan_compact_topbar_controller.cc").read_text(encoding="utf-8")
    body_start = ctrl_cc.index("namespace zan {")
    ctrl_body = ctrl_cc[body_start:]

    src = f"""
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#include "zan_compact_header_policy.h"

#define FROM_HERE 0
struct POINT {{ long x = 0; long y = 0; }};
using HWND = void*;
inline constexpr int GA_ROOT = 2;

namespace mock_win {{
inline POINT g_cursor{{0, 0}};
inline HWND g_self_hwnd = reinterpret_cast<HWND>(0x1001);
inline HWND g_over_hwnd = reinterpret_cast<HWND>(0x1001);
inline HWND g_capture_hwnd = nullptr;
}}  // namespace mock_win

inline int GetCursorPos(POINT* p) {{ *p = mock_win::g_cursor; return 1; }}
inline int ScreenToClient(HWND, POINT*) {{ return 1; }}
inline HWND WindowFromPoint(POINT) {{ return mock_win::g_over_hwnd; }}
inline HWND GetAncestor(HWND h, int) {{ return h; }}
inline HWND GetCapture() {{ return mock_win::g_capture_hwnd; }}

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
namespace i18n {{
inline bool g_rtl = false;
inline bool IsRTL() {{ return g_rtl; }}
}}  // namespace i18n
struct TimeDelta {{
  double ms = 0.0;
  double InMillisecondsF() const {{ return ms; }}
}};
inline constexpr TimeDelta Milliseconds(int ms) {{ return TimeDelta{{static_cast<double>(ms)}}; }}
struct TimeTicks {{
  double ms = 0.0;
  static inline double g_now_ms = 1000.0;
  static TimeTicks Now() {{ return TimeTicks{{g_now_ms}}; }}
}};
inline TimeDelta operator-(TimeTicks a, TimeTicks b) {{ return TimeDelta{{a.ms - b.ms}}; }}

template <class F, class Obj>
auto BindOnce(F fn, Obj* obj) {{
  return [fn, obj]() {{ (obj->*fn)(); }};
}}
template <class F, class Obj>
auto BindRepeating(F fn, Obj* obj) {{
  return [fn, obj]() {{ (obj->*fn)(); }};
}}
template <class T> T* Unretained(T* p) {{ return p; }}

struct OneShotTimer {{
  bool running = false;
  double due_ms = 0.0;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  void Start(int, TimeDelta d, std::function<void()> f) {{
    running = true;
    due_ms = TimeTicks::g_now_ms + d.ms;
    cb = std::move(f);
  }}
  void FireIfDue() {{
    if (running && TimeTicks::g_now_ms >= due_ms) {{
      auto f = std::move(cb);
      running = false;
      if (f) f();
    }}
  }}
}};
struct RepeatingTimer {{
  bool running = false;
  double period_ms = 50.0;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  void Start(int, TimeDelta d, std::function<void()> f) {{
    running = true;
    period_ms = d.ms;
    cb = std::move(f);
  }}
  void Tick() {{
    if (running && cb) cb();
  }}
}};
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
struct Animation {{
  static inline bool g_rich = true;
  static inline bool g_reduced = false;
  static bool ShouldRenderRichAnimation() {{ return g_rich; }}
  static bool PrefersReducedMotion() {{ return g_reduced; }}
}};
}}  // namespace gfx

namespace ui {{
enum class EventType {{
  kMouseEntered, kMouseMoved, kMousePressed, kMouseExited,
  kTouchPressed, kTouchMoved, kKeyPressed,
}};
enum {{
  EF_LEFT_MOUSE_BUTTON = 1,
  EF_RIGHT_MOUSE_BUTTON = 2,
  EF_MIDDLE_MOUSE_BUTTON = 4,
}};
enum KeyboardCode {{ VKEY_Y = 89, VKEY_ESCAPE = 27 }};

struct KeyEvent;
struct LocatedEvent;
struct Event {{
  EventType t = EventType::kMouseMoved;
  int fl = 0;
  gfx::Point loc;
  bool located = true;
  KeyboardCode kc = VKEY_Y;
  bool repeat = false, alt = false, shift = false, ctrl = false;
  EventType type() const {{ return t; }}
  int flags() const {{ return fl; }}
  bool IsLocatedEvent() const {{ return located; }}
  const KeyEvent* AsKeyEvent() const;
  const LocatedEvent* AsLocatedEvent() const;
}};
struct KeyEvent : Event {{
  bool is_repeat() const {{ return repeat; }}
  KeyboardCode key_code() const {{ return kc; }}
  bool IsAltDown() const {{ return alt; }}
  bool IsShiftDown() const {{ return shift; }}
  bool IsControlDown() const {{ return ctrl; }}
}};
struct LocatedEvent : Event {{
  gfx::Point root_location() const {{ return loc; }}
}};
inline const KeyEvent* Event::AsKeyEvent() const {{ return static_cast<const KeyEvent*>(this); }}
inline const LocatedEvent* Event::AsLocatedEvent() const {{ return static_cast<const LocatedEvent*>(this); }}

struct EventObserver {{
  virtual ~EventObserver() = default;
  virtual void OnEvent(const Event& event) = 0;
}};

struct Compositor;
struct CompositorAnimationObserver {{
  virtual ~CompositorAnimationObserver() = default;
  virtual void OnAnimationStep(base::TimeTicks timestamp) = 0;
  virtual void OnCompositingShuttingDown(Compositor* compositor) = 0;
}};
struct Compositor {{
  std::vector<CompositorAnimationObserver*> observers;
  void AddAnimationObserver(CompositorAnimationObserver* o) {{ observers.push_back(o); }}
  void RemoveAnimationObserver(CompositorAnimationObserver* o) {{
    std::erase(observers, o);
  }}
  void Step(double ms) {{
    base::TimeTicks::g_now_ms = ms;
    auto copy = observers;
    for (auto* o : copy) o->OnAnimationStep(base::TimeTicks{{ms}});
  }}
}};
}}  // namespace ui

namespace display {{
struct Screen {{
  static Screen* Get() {{ static Screen s; return &s; }}
  gfx::Point GetCursorScreenPoint() const {{
    return gfx::Point(mock_win::g_cursor.x, mock_win::g_cursor.y);
  }}
}};
namespace win {{
struct ScreenWin {{
  gfx::Point ClientToDIPPoint(HWND, const gfx::Point& p) const {{ return p; }}
}};
inline ScreenWin* GetScreenWin() {{ static ScreenWin s; return &s; }}
}}  // namespace win
}}  // namespace display

namespace views {{
struct EventMonitor {{
  static std::unique_ptr<EventMonitor> CreateWindowMonitor(
      ui::EventObserver*, gfx::NativeWindow, std::initializer_list<ui::EventType>) {{
    return std::make_unique<EventMonitor>();
  }}
}};
struct View {{
  int w = 1280;
  int width() const {{ return w; }}
  static void ConvertPointFromScreen(const View*, gfx::Point*) {{}}
  static void ConvertPointFromWidget(const View*, gfx::Point*) {{}}
}};
struct Widget {{
  bool active = true;
  bool mouse_down = false;
  bool capture = false;
  ui::Compositor comp;
  ui::Compositor* comp_ptr = &comp;
  bool IsActive() const {{ return active; }}
  bool IsMouseButtonDown() const {{ return mouse_down; }}
  bool HasCapture() const {{ return capture; }}
  ui::Compositor* GetCompositor() {{ return comp_ptr; }}
}};
inline HWND HWNDForWidget(Widget*) {{ return mock_win::g_self_hwnd; }}
}}  // namespace views

namespace zan {{
class ZanCompactTopbarController : public ui::EventObserver,
                                   public ui::CompositorAnimationObserver {{
 public:
  class Delegate {{
   public:
    virtual ~Delegate() = default;
    virtual views::View* GetFrameView() = 0;
    virtual views::Widget* GetFrameWidget() = 0;
    virtual bool IsCompactTopbarMode() const = 0;
    virtual bool IsFrameMaximized() const = 0;
    virtual int GetFrameWindowTopY() const = 0;
    virtual CompactHeaderRect GetCompactBarVisualRect() const = 0;
    virtual CompactHeaderRect GetCaptionButtonsVisualRect() const = 0;
    virtual bool IsPointOnMaximizeButton(const gfx::Point& pt_in_frame) const = 0;
    virtual void OnCompactGeometryUpdated(const CompactFrameGeometry& geom) = 0;
  }};
  explicit ZanCompactTopbarController(Delegate* delegate);
  ~ZanCompactTopbarController() override;
  void Start(gfx::NativeWindow native_window);
  void Stop();
  void SyncModeAndLayout();
  void OnWindowActivationChanged(bool active);
  void ResetImmediate();
  CompactTopbarState state() const {{ return state_; }}
  double progress() const {{ return progress_; }}
  const CompactFrameGeometry& geometry() const {{ return geometry_; }}
  void OnEvent(const ui::Event& event) override;
  void OnAnimationStep(base::TimeTicks timestamp) override;
  void OnCompositingShuttingDown(ui::Compositor* compositor) override;

  // Test accessors for timers.
  void FireTimers() {{ reveal_delay_timer_.FireIfDue(); hide_delay_timer_.FireIfDue(); }}
  void TickExitPoll() {{ exit_poll_timer_.Tick(); }}
  bool IsObservingCompositor() const {{ return compositor_ != nullptr; }}

 private:
  static double NowMs();
  static bool ShouldAnimate();
  void StartRevealDelay();
  void OnRevealDelayFired();
  void StartHideDelay();
  void OnHideDelayFired();
  void BeginRevealAnimation(CompactRevealSource source, bool immediate);
  void BeginHideAnimation(bool immediate);
  void FinishHiddenState();
  void AttachCompositorObserver();
  void DetachCompositorObserver();
  void StartExitPoll();
  void StopExitPoll();
  void CheckExitPoll();
  void PushGeometry(bool force = false);
  void UpdateMaxButtonHoverState(const gfx::Point& pt_in_frame);
  gfx::Point GetLiveCursorInFrame(bool* out_on_external_window = nullptr) const;
  bool EvaluateLiveCursorKeepOpen(bool* out_on_trigger = nullptr) const;
  bool IsMouseButtonDown(const ui::Event* event = nullptr) const;
  bool IsNativeDragOrCaptureActive() const;

  base::raw_ptr<Delegate> delegate_;
  std::unique_ptr<views::EventMonitor> monitor_;
  base::raw_ptr<ui::Compositor> compositor_ = nullptr;
  CompactTopbarState state_ = CompactTopbarState::kHidden;
  CompactRevealSource reveal_source_ = CompactRevealSource::kNone;
  CompactCurtainAnimation animation_;
  CompactFrameGeometry geometry_;
  double progress_ = 0.0;
  bool crossed_top_edge_ = false;
  bool last_hovered_max_button_ = false;
  bool suppress_hover_until_exit_ = false;
  bool suppress_touch_move_reveal_ = false;
  bool has_pushed_geometry_ = false;
  base::OneShotTimer reveal_delay_timer_;
  base::OneShotTimer hide_delay_timer_;
  base::RepeatingTimer exit_poll_timer_;
}};
}}  // namespace zan

{ctrl_body}

struct MockDelegate : zan::ZanCompactTopbarController::Delegate {{
  views::View frame;
  views::Widget widget;
  bool compact = true;
  bool maximized = false;
  int win_top_y = 1;
  zan::CompactHeaderRect bar{{240, 0, 1040, 34}};
  zan::CompactHeaderRect cap{{1142, 0, 138, 34}};
  zan::CompactFrameGeometry last_geom;
  int geom_updates = 0;

  views::View* GetFrameView() override {{ return &frame; }}
  views::Widget* GetFrameWidget() override {{ return &widget; }}
  bool IsCompactTopbarMode() const override {{ return compact; }}
  bool IsFrameMaximized() const override {{ return maximized; }}
  int GetFrameWindowTopY() const override {{ return win_top_y; }}
  zan::CompactHeaderRect GetCompactBarVisualRect() const override {{ return bar; }}
  zan::CompactHeaderRect GetCaptionButtonsVisualRect() const override {{ return cap; }}
  bool IsPointOnMaximizeButton(const gfx::Point& p) const override {{
    return p.x() >= 1188 && p.x() < 1234 && p.y() >= 1 && p.y() < 34;
  }}
  void OnCompactGeometryUpdated(const zan::CompactFrameGeometry& g) override {{
    last_geom = g;
    ++geom_updates;
  }}
}};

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
  MockDelegate del;
  ZanCompactTopbarController ctrl(&del);
  ctrl.Start(reinterpret_cast<gfx::NativeWindow>(0x2002));
  ctrl.SyncModeAndLayout();

  auto move = [&](int x, int y) {{
    mock_win::g_cursor = {{x, y}};
    ui::Event ev;
    ev.t = ui::EventType::kMouseMoved;
    ev.loc = gfx::Point(x, y);
    ctrl.OnEvent(ev);
  }};

  // 1. Quick brush across top 8 DIP (<200ms) produces ZERO animation.
  base::TimeTicks::g_now_ms = 1000.0;
  move(600, 4);
  check(ctrl.state() == CompactTopbarState::kRevealPending && ctrl.progress() == 0.0 &&
            !ctrl.IsObservingCompositor(),
        "Entering top 8 DIP enters kRevealPending with 0 progress");
  base::TimeTicks::g_now_ms = 1100.0;
  move(600, 120);
  check(ctrl.state() == CompactTopbarState::kHidden && ctrl.progress() == 0.0,
        "Leaving before 200ms cancels reveal cleanly with zero animation");

  // 2. Sustained hover for 200ms starts 150ms cubic-bezier opening on BeginMainFrame.
  base::TimeTicks::g_now_ms = 2000.0;
  move(600, 3);
  base::TimeTicks::g_now_ms = 2200.0;
  ctrl.FireTimers();
  check(ctrl.state() == CompactTopbarState::kRevealing && ctrl.IsObservingCompositor(),
        "200ms hover delay transitions into kRevealing with compositor observer");
  del.widget.comp.Step(2275.0);
  check(ctrl.state() == CompactTopbarState::kRevealing &&
            std::fabs(ctrl.progress() - 0.5) < 1e-5 && del.last_geom.edge_y == 21,
        "Midpoint of 150ms animation reaches progress 0.5 and edge_y=21");
  del.widget.comp.Step(2350.0);
  check(ctrl.state() == CompactTopbarState::kVisible && ctrl.progress() == 1.0 &&
            del.last_geom.edge_y == 34 && !ctrl.IsObservingCompositor(),
        "End of 150ms animation settles in kVisible, edge_y=34, observer detached");

  // 3. Outside-window top overshoot (up to 150 DIP) keeps open; 151 DIP hides after 200ms.
  base::TimeTicks::g_now_ms = 2400.0;
  mock_win::g_cursor = {{600, -100}};
  {{
    ui::Event ex; ex.t = ui::EventType::kMouseExited; ex.located = false;
    ctrl.OnEvent(ex);
  }}
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kVisible,
        "Cursor 100 DIP above top edge keeps topbar open");
  mock_win::g_cursor = {{600, -151}};
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kHidePending,
        "Cursor 151 DIP above top edge arms 200ms hide delay");
  base::TimeTicks::g_now_ms = 2600.0;
  ctrl.FireTimers();
  check(ctrl.state() == CompactTopbarState::kHiding && ctrl.IsObservingCompositor(),
        "200ms hide delay enters kHiding");

  // 4. Mid-flight reversal during kHiding smoothly reverses without 200ms delay.
  del.widget.comp.Step(2675.0);
  check(ctrl.state() == CompactTopbarState::kHiding && std::fabs(ctrl.progress() - 0.5) < 1e-5,
        "kHiding reaches 0.5 at 75ms");
  move(600, 10);
  check(ctrl.state() == CompactTopbarState::kRevealing,
        "Re-entering during kHiding reverses immediately to kRevealing");
  del.widget.comp.Step(2750.0);
  check(ctrl.state() == CompactTopbarState::kVisible && ctrl.progress() == 1.0,
        "Shortened reversal completes in 75ms back to kVisible");

  // 5. Win11 Snap Layouts keep-open on external window beneath Maximize.
  move(1205, 16);
  mock_win::g_over_hwnd = reinterpret_cast<HWND>(0x9999);
  mock_win::g_cursor = {{1100, 120}};
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kVisible,
        "Hovering Maximize then moving to external Snap popup keeps topbar open");
  mock_win::g_over_hwnd = mock_win::g_self_hwnd;
  move(600, 200);
  check(ctrl.state() == CompactTopbarState::kHidePending,
        "Returning to web content arms 200ms hide delay");
  base::TimeTicks::g_now_ms = 2950.0;
  ctrl.FireTimers();
  del.widget.comp.Step(3100.0);
  check(ctrl.state() == CompactTopbarState::kHidden && ctrl.progress() == 0.0,
        "Hide completes to kHidden");

  // 6. Alt+Shift+Y skips 200ms delay & ignores stationary mouse; Esc dismisses.
  base::TimeTicks::g_now_ms = 4000.0;
  mock_win::g_cursor = {{600, 300}};
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  check(ctrl.state() == CompactTopbarState::kRevealing, "Alt+Shift+Y skips 200ms delay");
  del.widget.comp.Step(4150.0);
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kVisible,
        "Keyboard reveal is never dismissed by stationary mouse");
  {{
    ui::Event esc; esc.t = ui::EventType::kKeyPressed; esc.located = false;
    esc.kc = ui::VKEY_ESCAPE;
    ctrl.OnEvent(esc);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding, "Esc starts hiding");
  del.widget.comp.Step(4300.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Esc hide completes");

  // 7. Reduced Motion snaps immediately.
  gfx::Animation::g_reduced = true;
  base::TimeTicks::g_now_ms = 5000.0;
  {{
    ui::Event touch; touch.t = ui::EventType::kTouchPressed;
    touch.loc = gfx::Point(600, 12);
    ctrl.OnEvent(touch);
  }}
  check(ctrl.state() == CompactTopbarState::kVisible && ctrl.progress() == 1.0 &&
            !ctrl.IsObservingCompositor(),
        "Reduced Motion touch reveal snaps straight to kVisible with 0 observer");
  ctrl.OnWindowActivationChanged(false);
  check(ctrl.state() == CompactTopbarState::kHidden && ctrl.progress() == 0.0,
        "Deactivation dismisses immediately under Reduced Motion");
  gfx::Animation::g_reduced = false;
  del.widget.active = true;

  // 8. P2-1a: Alt+Shift+Y active hide suppresses hover reversal on 1-DIP move at y=10.
  base::TimeTicks::g_now_ms = 6000.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(6150.0);
  check(ctrl.state() == CompactTopbarState::kVisible, "Alt+Shift+Y opened topbar");
  move(600, 10);
  base::TimeTicks::g_now_ms = 6200.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding, "Alt+Shift+Y starts hiding");
  del.widget.comp.Step(6250.0);
  move(601, 10);
  check(ctrl.state() == CompactTopbarState::kHiding,
        "1-DIP move at y=10 50ms after Alt+Shift+Y hide does not reverse into reveal");
  del.widget.comp.Step(6400.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Alt+Shift+Y hide completes");
  move(600, 120);

  // 9. P2-1b: Escape + mouse exit outside window (y=-180) clears suppression on re-entry.
  base::TimeTicks::g_now_ms = 7000.0;
  move(600, 4);
  base::TimeTicks::g_now_ms = 7200.0;
  ctrl.FireTimers();
  del.widget.comp.Step(7350.0);
  check(ctrl.state() == CompactTopbarState::kVisible, "Hover opened topbar");
  {{
    ui::Event esc; esc.t = ui::EventType::kKeyPressed; esc.located = false;
    esc.kc = ui::VKEY_ESCAPE;
    ctrl.OnEvent(esc);
  }}
  del.widget.comp.Step(7500.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Escape finished hiding");
  // Still inside bar: stays suppressed until exiting trigger & bar.
  move(601, 4);
  check(ctrl.state() == CompactTopbarState::kHidden,
        "Post-Escape hover inside trigger stays suppressed");
  // Exit window far above (y=-180): clears suppression so re-entering y=4 arms reveal.
  mock_win::g_cursor = {{600, -180}};
  {{
    ui::Event ex; ex.t = ui::EventType::kMouseExited; ex.located = false;
    ctrl.OnEvent(ex);
  }}
  move(600, 4);
  check(ctrl.state() == CompactTopbarState::kRevealPending,
        "Re-entering y=4 after exiting window (y=-180) arms reveal again");
  move(600, 120);
  check(ctrl.state() == CompactTopbarState::kHidden, "Cancelled pending reveal");

  // 10. P2-1c: Mid-animation click on exposed web (y=30 when edge_y=21) dismisses topbar.
  base::TimeTicks::g_now_ms = 8000.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(8075.0);
  check(ctrl.state() == CompactTopbarState::kRevealing && del.last_geom.edge_y == 21,
        "Mid-reveal reached edge_y=21");
  // Clicking inside revealed bar (y=10) keeps revealing.
  {{
    ui::Event press; press.t = ui::EventType::kMousePressed;
    press.loc = gfx::Point(600, 10);
    ctrl.OnEvent(press);
  }}
  check(ctrl.state() == CompactTopbarState::kRevealing,
        "Click inside revealed_bar_visual (y=10 < 21) does not dismiss");
  // Clicking exposed web below edge_y (y=30 >= 21, still < full bar 34) dismisses!
  {{
    ui::Event press; press.t = ui::EventType::kMousePressed;
    press.loc = gfx::Point(600, 30);
    ctrl.OnEvent(press);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding,
        "Click on exposed web (y=30 when edge_y=21) dismisses animating topbar");
  del.widget.comp.Step(8200.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Outside-click hide completes");

  // 11. P2-2: Null compositor during mid-flight reversal detaches previous observer.
  base::TimeTicks::g_now_ms = 9000.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(9075.0);
  check(ctrl.state() == CompactTopbarState::kRevealing &&
            ctrl.IsObservingCompositor() && del.widget.comp.observers.size() == 1,
        "Animating topbar holds 1 observer on active compositor");
  del.widget.comp_ptr = nullptr;
  {{
    ui::Event esc; esc.t = ui::EventType::kKeyPressed; esc.located = false;
    esc.kc = ui::VKEY_ESCAPE;
    ctrl.OnEvent(esc);
  }}
  check(ctrl.state() == CompactTopbarState::kHidden &&
            !ctrl.IsObservingCompositor() && del.widget.comp.observers.empty(),
        "Null compositor reversal snaps to kHidden AND detaches prior compositor observer");
  del.widget.comp_ptr = &del.widget.comp;

  // 12. R2 P2-1a: Esc / Alt+Shift+Y -> single top-edge kMouseExited(y=-1) ->
  //     wait outside -> kMouseEntered + kMouseMoved(y=4) for 200ms reveals again.
  for (bool use_alt_y : {{false, true}}) {{
    base::TimeTicks::g_now_ms += 1000.0;
    ctrl.ResetImmediate();
    move(600, 120);
    {{
      ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
      key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
      ctrl.OnEvent(key);
    }}
    del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
    check(ctrl.state() == CompactTopbarState::kVisible, "Opened topbar for near-exit test");
    move(600, 4);
    {{
      ui::Event dismiss; dismiss.t = ui::EventType::kKeyPressed; dismiss.located = false;
      dismiss.kc = use_alt_y ? ui::VKEY_Y : ui::VKEY_ESCAPE;
      dismiss.alt = use_alt_y; dismiss.shift = use_alt_y;
      ctrl.OnEvent(dismiss);
    }}
    del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
    check(ctrl.state() == CompactTopbarState::kHidden, "Keyboard dismiss finished hiding");
    // Single top-edge exit at y=-1 (within 150 DIP overshoot): must NOT immediately re-open,
    // AND must clear suppression so returning from above reveals after 200ms!
    mock_win::g_cursor = {{600, -1}};
    {{
      ui::Event ex; ex.t = ui::EventType::kMouseExited; ex.located = false;
      ctrl.OnEvent(ex);
    }}
    check(ctrl.state() == CompactTopbarState::kHidden,
          "Top-edge exit at y=-1 right after keyboard dismiss stays hidden");
    base::TimeTicks::g_now_ms += 300.0;
    mock_win::g_cursor = {{600, 4}};
    {{
      ui::Event en; en.t = ui::EventType::kMouseEntered; en.loc = gfx::Point(600, 4);
      ctrl.OnEvent(en);
    }}
    move(600, 4);
    check(ctrl.state() == CompactTopbarState::kRevealPending,
          "Returning from above to y=4 after near-edge exit arms reveal");
    base::TimeTicks::g_now_ms += 200.0;
    ctrl.FireTimers();
    check(ctrl.state() == CompactTopbarState::kRevealing,
          "Hovering 200ms after returning from above opens topbar");
    del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
    check(ctrl.state() == CompactTopbarState::kVisible, "Near-exit return reached kVisible");
  }}

  // 13. R2 P2-1b: Outside mouse press at y=160 dismisses WITHOUT setting hover suppression,
  //     so moving straight to y=4 next reveals normally.
  base::TimeTicks::g_now_ms += 500.0;
  {{
    ui::Event press; press.t = ui::EventType::kMousePressed;
    press.loc = gfx::Point(600, 160);
    ctrl.OnEvent(press);
  }}
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Outside press at y=160 dismissed topbar");
  move(600, 4);
  check(ctrl.state() == CompactTopbarState::kRevealPending,
        "Moving to y=4 right after outside click at y=160 arms reveal");
  base::TimeTicks::g_now_ms += 200.0;
  ctrl.FireTimers();
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
  check(ctrl.state() == CompactTopbarState::kVisible, "Post-outside-click hover opened topbar");

  // 14. R2 P2-2: Same-finger touch dismiss at y=14 (edge=13) + 8ms kTouchMoved(y=15)
  //     must stay hiding; a subsequent fresh kTouchPressed(y=10) reveals normally.
  base::TimeTicks::g_now_ms += 500.0;
  ctrl.ResetImmediate();
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 45.0);
  check(ctrl.state() == CompactTopbarState::kRevealing && del.last_geom.edge_y < 14,
        "45ms reveal has edge_y < 14 (exposed web at y=14)");
  {{
    ui::Event tp; tp.t = ui::EventType::kTouchPressed; tp.loc = gfx::Point(600, 14);
    ctrl.OnEvent(tp);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding,
        "Touch press on exposed web at y=14 starts hiding");
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 8.0);
  {{
    ui::Event tm; tm.t = ui::EventType::kTouchMoved; tm.loc = gfx::Point(600, 15);
    ctrl.OnEvent(tm);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding,
        "Same-finger kTouchMoved drift to y=15 stays hiding");
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Touch-dismiss hide completes");
  {{
    ui::Event tp2; tp2.t = ui::EventType::kTouchPressed; tp2.loc = gfx::Point(600, 10);
    ctrl.OnEvent(tp2);
  }}
  check(ctrl.state() == CompactTopbarState::kRevealing,
        "Fresh kTouchPressed at y=10 opens topbar normally");

  std::printf("CONTROLLER_PROBE_PASS checks=%d\\n", g_checks);
  return 0;
}}
"""
    src_path = tmp_path / "controller_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "controller_probe")
    assert "CONTROLLER_PROBE_PASS checks=" in out, out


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

  // 5b. P1-2: Empty rect or null active_container SetTarget failure -> cancel kNone
  //     -> curtain must remain active (never stranded by pre-SetTarget suppression).
  curtain.SetTargets({{make_target(ccv_keep, 6.0f)}}, false, true, 10.0f, 0xFFEBEBEBu);
  curtain.UpdateEdge(true, 34, 1.0);
  const size_t ev_before_invalid = active_events.size();
  preview.SetTarget(SplitDropPreviewTarget::kRight, true, ccv_keep,
                    gfx::Rect(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  preview.SetTarget(SplitDropPreviewTarget::kNone, true, ccv_keep,
                    gfx::Rect(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(!preview.IsActive() && curtain.IsActive() && ccv_keep->layer() &&
            active_events.size() == ev_before_invalid,
        "Empty active_rect SetTarget failure + kNone keeps curtain active with 0 notifications");
  preview.SetTarget(SplitDropPreviewTarget::kLeft, true, nullptr,
                    ccv_keep->bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  preview.SetTarget(SplitDropPreviewTarget::kNone, true, nullptr,
                    ccv_keep->bounds(), 8, gfx::RoundedCornersF(10.0f),
                    gfx::RoundedCornersF(10.0f), 0xFFEBEBEBu);
  check(!preview.IsActive() && curtain.IsActive() && ccv_keep->layer() &&
            active_events.size() == ev_before_invalid,
        "Null active_container SetTarget failure + kNone keeps curtain active with 0 notifications");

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


def run_hooks_and_manifest_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Checks real zan_hooks.cc registries, GetZanCompactCaptionBackground, and
    patch manifest invariants."""
    manifest = json.loads(
        (REPO_ROOT / "engine/patches/manifest.json").read_text(encoding="utf-8")
    )
    assert "chrome/browser/ui/views/frame/browser_caption_button_container_win.cc" not in manifest["upstreamPatches"]
    assert "chrome/browser/ui/views/frame/browser_caption_button_container_win.h" not in manifest["upstreamPatches"]
    assert "zan_compact_topbar_clip.cc" in manifest["retiredZanOverlayFiles"]
    assert "zan_compact_topbar_clip.h" in manifest["retiredZanOverlayFiles"]

    fw_src = patch_source(FRAME_WIN_CC)
    bg_method = cpp_method(
        fw_src, "std::optional<SkColor> BrowserFrameViewWin::GetZanCompactCaptionBackground("
    )
    assert "EvaluateForcedOpaqueCompactBackdropArgb" in bg_method
    btn_src = patch_source("chrome/browser/ui/views/frame/windows_caption_button.cc")
    assert "frame_view_->GetZanCompactCaptionBackground(this)" in btn_src
    mcv_src = patch_source("chrome/browser/ui/views/frame/multi_contents_view.cc")
    assert "#if BUILDFLAG(IS_WIN)\n#include \"chrome/browser/ui/zan/zan_compact_curtain.h\"\n#endif" in mcv_src, (
        "multi_contents_view.cc must guard zan_compact_curtain.h under BUILDFLAG(IS_WIN)"
    )
    assert "compact_curtain->SetSplitDropPreviewActive(true)" not in mcv_src, (
        "multi_contents_view.cc must not manually pre-suppress compact_curtain before SetTarget"
    )

    hooks_cc = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
    obs_fn = cpp_method(hooks_cc, "void SetWinChildHwndTopObstruction(")
    has_fn = cpp_method(hooks_cc, "bool HasWinChildHwndTopObstruction(")
    st_set = cpp_method(hooks_cc, "void SetWinStaticControlsStripActiveForBrowser(")
    st_get = cpp_method(hooks_cc, "bool IsWinStaticControlsStripActiveForBrowser(")
    reg_fn = cpp_method(hooks_cc, "uint64_t RegisterCompactCurtainHandler(")
    unreg_fn = cpp_method(hooks_cc, "void UnregisterCompactCurtainHandler(")
    state_struct = hooks_cc[hooks_cc.index("struct CompactCurtainState {"):]
    state_struct = state_struct[: state_struct.index("};") + 2]
    run_fn = cpp_method(hooks_cc, "static void RunCompactCurtain(")
    upd_fn = cpp_method(hooks_cc, "void UpdateCompactCurtainForBrowser(")
    hold_fn = cpp_method(hooks_cc, "void HoldCompactCurtainForBrowser(")
    int_set = cpp_method(hooks_cc, "void SetCompactInterceptRectForBrowser(")
    int_get = cpp_method(hooks_cc, "bool IsPointInCompactInterceptRectForBrowser(")

    src = f"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <utility>
#include "zan_compact_header_policy.h"

struct BrowserWindowInterface {{}};
namespace base {{
template <class T> struct NoDestructor {{
  T v;
  T& operator*() {{ return v; }}
}};
template <class Sig> struct RepeatingCallback {{
  std::function<Sig> fn;
  RepeatingCallback() = default;
  template <class F> RepeatingCallback(F&& f) : fn(std::forward<F>(f)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn); }}
  template <class... A> void Run(A&&... a) const {{ if (fn) fn(std::forward<A>(a)...); }}
}};
}}  // namespace base

namespace zan {{
using CompactCurtainCallback = base::RepeatingCallback<void(bool, int, double)>;
static std::map<const BrowserWindowInterface*, std::set<const void*>>& WinChildHwndTopObstructions() {{
  static base::NoDestructor<std::map<const BrowserWindowInterface*, std::set<const void*>>> m;
  return *m;
}}
static std::set<const BrowserWindowInterface*>& WinStaticControlsStripActive() {{
  static base::NoDestructor<std::set<const BrowserWindowInterface*>> s;
  return *s;
}}
using CompactCurtainEntry = std::pair<uint64_t, CompactCurtainCallback>;
static std::map<const BrowserWindowInterface*, CompactCurtainEntry>& CompactCurtainHandlers() {{
  static base::NoDestructor<std::map<const BrowserWindowInterface*, CompactCurtainEntry>> m;
  return *m;
}}
{state_struct}
static std::map<const BrowserWindowInterface*, CompactCurtainState>& CompactCurtainStates() {{
  static base::NoDestructor<std::map<const BrowserWindowInterface*, CompactCurtainState>> m;
  return *m;
}}
static std::map<const BrowserWindowInterface*, CompactHeaderRect>& CompactInterceptRects() {{
  static base::NoDestructor<std::map<const BrowserWindowInterface*, CompactHeaderRect>> m;
  return *m;
}}

{obs_fn}
{has_fn}
{st_set}
{st_get}
{reg_fn}
{unreg_fn}
{run_fn}
{upd_fn}
{hold_fn}
{int_set}
{int_get}
}}  // namespace zan

int main() {{
  using namespace zan;
  BrowserWindowInterface b1, b2;
  int src1 = 0, src2 = 0;

  assert(!HasWinChildHwndTopObstruction(&b1));
  SetWinChildHwndTopObstruction(&b1, &src1, true);
  SetWinChildHwndTopObstruction(&b1, &src2, true);
  assert(HasWinChildHwndTopObstruction(&b1) && !HasWinChildHwndTopObstruction(&b2));
  SetWinChildHwndTopObstruction(&b1, &src1, false);
  assert(HasWinChildHwndTopObstruction(&b1));
  SetWinChildHwndTopObstruction(&b1, &src2, false);
  assert(!HasWinChildHwndTopObstruction(&b1));

  assert(!IsWinStaticControlsStripActiveForBrowser(&b1));
  SetWinStaticControlsStripActiveForBrowser(&b1, true);
  assert(IsWinStaticControlsStripActiveForBrowser(&b1));
  SetWinStaticControlsStripActiveForBrowser(&b1, false);
  assert(!IsWinStaticControlsStripActiveForBrowser(&b1));

  bool got_active = false;
  int got_edge = 0;
  double got_p = 0.0;
  uint64_t tok = RegisterCompactCurtainHandler(&b1, [&](bool a, int e, double p) {{
    got_active = a; got_edge = e; got_p = p;
  }});
  UpdateCompactCurtainForBrowser(&b1, true, 34, 1.0);
  assert(got_active && got_edge == 34 && got_p == 1.0);
  // Held for a pane drag: off at once, silent meanwhile, then as last asked for.
  HoldCompactCurtainForBrowser(&b1, true);
  assert(!got_active);
  UpdateCompactCurtainForBrowser(&b1, true, 21, 0.5);
  assert(!got_active);
  HoldCompactCurtainForBrowser(&b1, false);
  assert(got_active && got_edge == 21 && got_p == 0.5);
  got_active = false;
  HoldCompactCurtainForBrowser(&b1, false);  // not held: nothing to let go of
  assert(!got_active);
  HoldCompactCurtainForBrowser(&b2, false);
  assert(!CompactCurtainStates().contains(&b2));
  // Compact mode first turns on during the hold.
  int b2_runs = 0;
  RegisterCompactCurtainHandler(&b2, [&](bool, int, double) {{ ++b2_runs; }});
  HoldCompactCurtainForBrowser(&b2, true);
  UpdateCompactCurtainForBrowser(&b2, true, 34, 1.0);
  assert(b2_runs == 0);
  HoldCompactCurtainForBrowser(&b2, false);
  assert(b2_runs == 1);
  UnregisterCompactCurtainHandler(&b1, tok);
  got_edge = 0;
  UpdateCompactCurtainForBrowser(&b1, true, 21, 0.5);
  assert(got_edge == 0);

  SetCompactInterceptRectForBrowser(&b1, CompactHeaderRect{{240, 0, 1040, 21}});
  assert(IsPointInCompactInterceptRectForBrowser(&b1, 500, 20));
  assert(!IsPointInCompactInterceptRectForBrowser(&b1, 500, 21));
  SetCompactInterceptRectForBrowser(&b1, CompactHeaderRect{{}});
  assert(!IsPointInCompactInterceptRectForBrowser(&b1, 500, 20));

  std::puts("HOOKS_MANIFEST_PROBE_PASS");
  return 0;
}}
"""
    src_path = tmp_path / "hooks_manifest_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "hooks_manifest_probe")
    assert "HOOKS_MANIFEST_PROBE_PASS" in out, out


def check_m159_overlay_headers() -> None:
    """Verify no overlay source includes the removed M159 native_widget_types.h header."""
    overlay_root = REPO_ROOT / "engine/overlay"
    bad_hits: list[str] = []
    for suffix in (".h", ".cc", ".mm"):
        for path in sorted(overlay_root.rglob(f"*{suffix}")):
            if not path.is_file():
                continue
            for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                if '#include "ui/gfx/native_widget_types.h"' in line:
                    bad_hits.append(f"{path.relative_to(REPO_ROOT)}:{lineno}")
    assert not bad_hits, (
        "Chromium M159 removed ui/gfx/native_widget_types.h; "
        "use ui/gfx/native_ui_types.h instead: " + ", ".join(bad_hits)
    )


def main() -> None:
    check_m159_overlay_headers()
    compiler = cxx_compiler()
    probes = (
        run_policy_probe,
        run_hittest_and_host_probe,
        run_controller_probe,
        run_curtain_probe,
        run_curtain_split_preview_interop_probe,
        run_hooks_and_manifest_probe,
    )
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)

        def _run(probe):
            probe_dir = tmp / probe.__name__
            probe_dir.mkdir()
            probe(compiler, probe_dir)

        # Cap at 2 workers so Lane B stays within 4 CPUs alongside Lane A on Windows runners.
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            futs = [pool.submit(_run, probe) for probe in probes]
            for fut in futs:
                fut.result()
    print("COMPACT_HEADER_POLICY_TEST_PASS")


if __name__ == "__main__":
    main()
