// Standalone C++20 unit tests for Route A-Mac spanning top toolbar policy,
// macOS Remote GPU capability whitelist, 3-slot top toolbar drag-rect
// hit-testing, and bubble anchor nav_gap / DRM offsets.
// Build & run:
//   clang++ -std=c++20 -Wall -Wextra -Werror -Wunsafe-buffer-usage \
//     -fsanitize=address,undefined -Iengine/overlay \
//     ui/scripts/zan_top_toolbar_span_policy_test.cc -o /tmp/zan_span_test && /tmp/zan_span_test

#include <cstdlib>
#include <iostream>
#include <string_view>

#include "chrome/browser/ui/zan/zan_bubble_anchor_policy.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_span_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

int g_failures = 0;

void ExpectTrue(bool cond, std::string_view msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_failures;
  }
}

void ExpectEqInt(int got, int want, std::string_view msg) {
  if (got != want) {
    std::cerr << "FAIL: " << msg << " (got=" << got << ", want=" << want << ")\n";
    ++g_failures;
  }
}

struct FakeView {
  int w = 1200;
  int width() const { return w; }
  int GetMirroredXInView(int x) const { return x; }
};

void TestMacRemoteUiCapabilitiesMask() {
  ExpectTrue((zan::kMacRemoteUiCapabilitiesMask & ZAN_INVAR_CAP_LIVE_PAGES) != 0u,
             "Mac Remote GPU whitelist retains CAP_LIVE_PAGES (bit 29)");
  ExpectTrue((zan::kMacRemoteUiCapabilitiesMask & ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN) != 0u,
             "Mac Remote GPU whitelist includes CAP_TOP_TOOLBAR_SPAN (bit 30)");

  const uint32_t with_span = zan::FilterMacRemoteUiCapabilities(
      ZAN_INVAR_CAP_RAIL_IN_PLACE | ZAN_INVAR_CAP_LIVE_PAGES |
      ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN);
  ExpectTrue((with_span & ZAN_INVAR_CAP_LIVE_PAGES) != 0u,
             "Mac Remote GPU whitelist forwards CAP_LIVE_PAGES when UI reports it");
  ExpectTrue((with_span & ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN) != 0u,
             "Mac Remote GPU whitelist forwards CAP_TOP_TOOLBAR_SPAN when UI reports it");
  ExpectTrue((with_span & ZAN_INVAR_CAP_RAIL_IN_PLACE) != 0u,
             "Mac Remote GPU whitelist preserves existing UI capabilities");

  const uint32_t without_span =
      zan::FilterMacRemoteUiCapabilities(ZAN_INVAR_CAP_RAIL_IN_PLACE);
  ExpectTrue((without_span & ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN) == 0u,
             "Mac Remote GPU whitelist never synthesizes CAP_TOP_TOOLBAR_SPAN for old UI");

  const uint32_t unknown_bit =
      zan::FilterMacRemoteUiCapabilities(ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN);
  ExpectTrue(unknown_bit == 0u,
             "Mac Remote GPU whitelist strips Win-only bit 31");

  ExpectTrue(
      (zan::kWinRemoteUiCapabilitiesMask & ZAN_INVAR_CAP_LIVE_PAGES) != 0u,
      "Win Remote GPU whitelist retains CAP_LIVE_PAGES (bit 29)");
  ExpectTrue(
      (zan::kWinRemoteUiCapabilitiesMask &
       ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN) != 0u,
      "Win Remote GPU whitelist includes CAP_WIN_TOP_TOOLBAR_SPAN (bit 31)");
  ExpectTrue(
      (zan::kWinRemoteUiCapabilitiesMask & ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN) ==
          0u,
      "Win Remote GPU whitelist excludes Mac-only bit 30");
  const uint32_t win_with_span = zan::FilterWinRemoteUiCapabilities(
      ZAN_INVAR_CAP_RAIL_IN_PLACE | ZAN_INVAR_CAP_LIVE_PAGES |
      ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN | ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN);
  ExpectTrue((win_with_span & ZAN_INVAR_CAP_LIVE_PAGES) != 0u,
             "Win Remote GPU whitelist forwards CAP_LIVE_PAGES");
  ExpectTrue((win_with_span & ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN) != 0u,
             "Win Remote GPU whitelist forwards CAP_WIN_TOP_TOOLBAR_SPAN");
  ExpectTrue((win_with_span & ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN) == 0u,
             "Win Remote GPU whitelist drops Mac-only bit 30");
  // Mixed-version b483ec42 old Windows DLL reports bit 29 + bit 30 (no bit 31).
  const uint32_t win_old_b483 = zan::FilterWinRemoteUiCapabilities(
      ZAN_INVAR_CAP_RAIL_IN_PLACE | ZAN_INVAR_CAP_LIVE_PAGES |
      ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN);
  ExpectTrue((win_old_b483 & ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN) == 0u,
             "Win Remote GPU whitelist never synthesizes bit 31 for b483 DLL");
}

void TestShouldSpanTopToolbar() {
  zan::TopToolbarSpanInput base;
  base.is_mac = true;
  base.is_win = false;
  base.is_right_side = false;
  base.is_fullscreen = false;
  base.is_member_browser = false;
  base.native_top_toolbar_mounted = true;
  base.top_toolbar_visible = true;
  base.rail_in_place = false;
  base.ui_capabilities = ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN;

  ExpectTrue(zan::ShouldSpanTopToolbar(base),
             "mac left normal visible toolbar with cap spans");

  {
    auto x = base;
    x.is_mac = false;
    x.is_win = true;
    // Mixed-version b483ec42 Windows DLL: bit 29 + bit 30 only (no bit 31).
    x.ui_capabilities =
        ZAN_INVAR_CAP_LIVE_PAGES | ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Old Windows DLL (bit 30 only, no bit 31) fails open safely");
    x.ui_capabilities =
        ZAN_INVAR_CAP_LIVE_PAGES | ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN;
    ExpectTrue(zan::ShouldSpanTopToolbar(x),
               "Windows left normal visible toolbar with bit 31 spans");
    x.is_right_side = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Windows right side stays on rail_in_place path");
    x.is_right_side = false;
    x.is_rtl = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Windows RTL stays on baseline");
    x.is_rtl = false;
    x.is_fullscreen = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Windows fullscreen never spans");
    x.is_fullscreen = false;
    x.is_member_browser = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Windows member browser never spans");
    x.is_member_browser = false;
    x.top_toolbar_visible = false;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Windows hidden top toolbar never spans");
    x.top_toolbar_visible = true;
    x.rail_in_place = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Windows rail_in_place is never hijacked");
    x.rail_in_place = false;
    x.ui_capabilities = 0;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "Windows old UI without bit 31 stays on baseline");
  }
  {
    auto x = base;
    x.ui_capabilities = ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "macOS requires bit 30, never activates from Win-only bit 31");
  }
  {
    auto x = base;
    x.is_mac = false;
    x.is_win = false;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "non-Mac non-Windows stays on baseline");
  }
  {
    auto x = base;
    x.is_rtl = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "macOS RTL stays on baseline");
  }
  {
    auto x = base;
    x.is_right_side = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "right side stays on rail_in_place path");
  }
  {
    auto x = base;
    x.is_fullscreen = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "fullscreen never enters spanning mode");
  }
  {
    auto x = base;
    x.is_member_browser = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "member browser never enters spanning mode");
  }
  {
    auto x = base;
    x.native_top_toolbar_mounted = false;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "unmounted top toolbar never enters spanning mode");
  }
  {
    auto x = base;
    x.top_toolbar_visible = false;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "hidden top toolbar never enters spanning mode");
  }
  {
    auto x = base;
    x.rail_in_place = true;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "rail_in_place is never hijacked");
  }
  {
    auto x = base;
    x.ui_capabilities = 0;
    ExpectTrue(!zan::ShouldSpanTopToolbar(x),
               "old UI without CAP_TOP_TOOLBAR_SPAN stays on baseline");
  }
}

void TestNavWindowEdgeAndGap() {
  // Exact VerticalTabStripRegionView right edge + max(0, 8 - claimedGap).
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavWindowXDip(240, 0, false, false), 248,
              "docked 240 with 0 claimed gap yields 248");
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavWindowXDip(248, 8, false, false), 248,
              "docked 248 with 8 claimed gap yields 248");
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavWindowXDip(150, 0, false, false), 158,
              "mid-slide 150 yields 158");
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavWindowXDip(0, 0, false, false), 0,
              "collapsed yields 0");
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavWindowXDip(240, 0, true, false), 0,
              "RTL disables left-edge nav gap");
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavWindowXDip(250, 0, false, true), 0,
              "collapsed hover flyout never pushes top toolbar nav");

  // Preferred content width without extensions/DRM:
  // (3 nav + Copy + Split + Site) * 32 + 6 gap_l + 88 URL + 8 spacer = 294 DIP.
  const int pref_plain = 6 * 32 + 6 + 88 + 8;
  // 1200 / 900 / 600 DIP: full 136 DIP nav_gap so Back aligns at 248 DIP (80 + 32 + 136).
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavGapDip(248, 80, 32, 8, 1200, pref_plain), 136,
              "1200 DIP expanded nav_gap=136");
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavGapDip(248, 80, 32, 8, 900, pref_plain), 136,
              "900 DIP expanded nav_gap=136");
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavGapDip(248, 80, 32, 8, 600, pref_plain), 136,
              "600 DIP expanded nav_gap=136");

  // 480 DIP narrow window: nav_gap shrinks FIRST to protect URL + right controls.
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavGapDip(248, 80, 32, 8, 480, pref_plain), 66,
              "480 DIP shrinks nav_gap to 66 before shrinking URL/controls");
  const int pref_dense = pref_plain + 2 * 32 + 26;
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavGapDip(248, 80, 32, 8, 480, pref_dense), 0,
              "480 DIP with 2 extensions + DRM shrinks nav_gap to 0");

  // Collapsed -> 0.
  ExpectEqInt(
      zan::ComputeSpanningTopToolbarNavGapDip(0, 80, 32, 8, 1200, pref_plain),
      0, "collapsed nav_gap=0");

  // Windows: lead=8, leading_fixed_w=64 (Zan Menu + Toggle), trail=138.
  ExpectEqInt(
      zan::ComputeSpanningTopToolbarNavGapDip(248, 8, 64, 138, 1200,
                                              pref_plain),
      176, "Win 1200 DIP expanded nav_gap=176 (8+64+176=248)");
  ExpectEqInt(
      zan::ComputeSpanningTopToolbarNavGapDip(158, 8, 64, 138, 1200,
                                              pref_plain),
      86, "Win 1200 DIP mid-slide 158 nav_gap=86");
  ExpectEqInt(
      zan::ComputeSpanningTopToolbarNavGapDip(72, 8, 64, 138, 1200, pref_plain),
      0, "Win 1200 DIP docked at 72 nav_gap=0");
  ExpectEqInt(
      zan::ComputeSpanningTopToolbarNavGapDip(0, 8, 64, 138, 1200, pref_plain),
      0, "Win collapsed nav_gap=0");
  ExpectEqInt(
      zan::ComputeSpanningTopToolbarNavGapDip(248, 8, 64, 138, 540, pref_plain),
      36, "Win 540 DIP narrow shrinks nav_gap to 36 first");
  ExpectEqInt(
      zan::ComputeSpanningTopToolbarNavGapDip(248, 8, 64, 138, 480, pref_dense),
      0, "Win 480 DIP dense shrinks nav_gap to 0 first");
}

void TestDragRects3SlotsAndBubbleAnchor() {
  FakeView view{1200};
  zan::ToolbarInsets insets{80, 8};
  zan::ToolbarDragRects rects{{
      ZanInvarRect{112.0, 0.0, 136.0, 40.0},  // nav_gap between [|] and Back
      ZanInvarRect{344.0, 0.0, 6.0, 40.0},    // gap_l
      ZanInvarRect{820.0, 0.0, 200.0, 40.0},  // flexible spacer
  }};

  ExpectTrue(zan::TopToolbarHitAt(view, rects, insets, 96, 20) == zan::ToolbarHit::kClient,
             "toggle button [80..112] is never covered by drag rects");
  ExpectTrue(zan::TopToolbarHitAt(view, rects, insets, 180, 20) == zan::ToolbarHit::kCaption,
             "empty band [112..248] between toggle and Back is draggable");
  ExpectTrue(zan::TopToolbarHitAt(view, rects, insets, 264, 20) == zan::ToolbarHit::kClient,
             "Back button [248..280] is never covered by drag rects");
  ExpectTrue(zan::TopToolbarHitAt(view, rects, insets, 900, 20) == zan::ToolbarHit::kCaption,
             "3rd slot spacer [820..1020] is draggable");

  zan::TopToolbarGeometryInput g;
  g.toolbar_bounds = zan::BubbleRect{0, 0, 1200, 40};
  g.leading_caption_inset = 80;
  g.trailing_caption_inset = 8;
  g.sidebar_visible = true;
  g.spans_window = true;
  g.is_mac = true;
  g.nav_gap_dip = 136;
  g.has_sidebar_edge = true;
  g.drm_badge_w_dip = 0;

  const auto back_expanded = zan::ComputeTopToolbarBackButtonRect(g);
  ExpectEqInt(back_expanded.x, 248, "expanded Back bubble anchor x == 248");
  ExpectEqInt(back_expanded.w, 32, "expanded Back bubble anchor width == 32");

  const auto addr_expanded = zan::ComputeTopToolbarAddressRect(g);
  ExpectEqInt(addr_expanded.x, 350, "expanded Address bubble anchor x == 350");

  // DRM badge shifts address bar right by 26 DIP.
  g.drm_badge_w_dip = 26;
  const auto addr_with_drm = zan::ComputeTopToolbarAddressRect(g);
  ExpectEqInt(addr_with_drm.x, 376, "DRM badge shifts Address bubble anchor by +26 DIP");

  // Legacy Mac rail-in-place compact mode (has_sidebar_edge == false) keeps 28 DIP toggle.
  zan::TopToolbarGeometryInput legacy_compact;
  legacy_compact.toolbar_bounds = zan::BubbleRect{0, 0, 280, 40};
  legacy_compact.leading_caption_inset = 80;
  legacy_compact.trailing_caption_inset = 8;
  legacy_compact.sidebar_visible = true;
  legacy_compact.spans_window = true;
  legacy_compact.is_mac = true;
  legacy_compact.nav_gap_dip = 0;
  legacy_compact.has_sidebar_edge = false;
  const auto legacy_back = zan::ComputeTopToolbarBackButtonRect(legacy_compact);
  ExpectEqInt(legacy_back.x, 80 + 28, "legacy Mac rail-in-place compact keeps 28 DIP toggle");

  g.nav_gap_dip = 0;
  g.drm_badge_w_dip = 0;
  g.sidebar_visible = false;
  const auto back_collapsed = zan::ComputeTopToolbarBackButtonRect(g);
  ExpectEqInt(back_collapsed.x, 112, "collapsed Back bubble anchor x == 112");

  // DRM badge predicate mirrors `drm_badge.pion` including nested `prompt.id`
  // and `remembered == "never"` suppression.
  ExpectTrue(zan::IsTopToolbarDrmBadgeVisible(false, false, false, 1.0, false, ""),
             "nested activeDrm.prompt.id=1.0 alone makes DRM badge visible");
  ExpectTrue(!zan::IsTopToolbarDrmBadgeVisible(false, false, false, 0.0, true, "never"),
             "canReenter with remembered=='never' hides DRM badge");
  ExpectTrue(zan::IsTopToolbarDrmBadgeVisible(false, false, false, 0.0, true, "always"),
             "canReenter with remembered!='never' shows DRM badge");
  ExpectTrue(!zan::IsTopToolbarDrmBadgeVisible(true, true, true, 1.0, true, ""),
             "split view suppresses top-toolbar DRM badge");

  // Non-span / Windows geometry stays identical to baseline even if fields set.
  zan::TopToolbarGeometryInput win_tb;
  win_tb.toolbar_bounds = zan::BubbleRect{0, 0, 540, 40};
  win_tb.leading_caption_inset = 8;
  win_tb.trailing_caption_inset = 138;
  win_tb.sidebar_visible = true;
  win_tb.spans_window = false;
  win_tb.is_mac = false;
  win_tb.has_sidebar_edge = false;
  win_tb.drm_badge_w_dip = 26;
  win_tb.extension_count = 3;
  const auto win_addr = zan::ComputeTopToolbarAddressRect(win_tb);
  // inner = 540 - 8 - 138 = 394; left_n = 3, btn_w = 32 -> avail = 394 - 128 - 6 - 8 = 252.
  ExpectEqInt(win_addr.x, 8 + 3 * 32 + 6, "Windows non-span address x unchanged");
  ExpectEqInt(win_addr.w, 252, "Windows non-span address w unchanged");

  // Spanning macOS right-group budget parity with `top_toolbar.pion` at w=540 & w=900.
  const int pref_no_ext = 6 * 32 + 6 + 88 + 8;  // 294 DIP
  zan::TopToolbarGeometryInput w540;
  w540.toolbar_bounds = zan::BubbleRect{0, 0, 540, 40};
  w540.leading_caption_inset = 80;
  w540.trailing_caption_inset = 8;
  w540.sidebar_visible = true;
  w540.spans_window = true;
  w540.is_mac = true;
  w540.has_sidebar_edge = true;
  w540.nav_gap_dip =
      zan::ComputeSpanningTopToolbarNavGapDip(240, 80, 32, 8, 540, pref_no_ext);
  ExpectEqInt(w540.nav_gap_dip, 126, "w=540 nav_gap shrinks to 126 DIP");
  const auto back540 = zan::ComputeTopToolbarBackButtonRect(w540);
  const auto addr540 = zan::ComputeTopToolbarAddressRect(w540);
  ExpectEqInt(back540.x, 238, "w=540 Back x == 238");
  ExpectEqInt(addr540.x, 340, "w=540 Address x == 340");
  ExpectEqInt(addr540.w, 88, "w=540 Address w == 88 (matches top_toolbar.pion right-group budget)");

  zan::TopToolbarGeometryInput w900 = w540;
  w900.toolbar_bounds = zan::BubbleRect{0, 0, 900, 40};
  w900.nav_gap_dip =
      zan::ComputeSpanningTopToolbarNavGapDip(240, 80, 32, 8, 900, pref_no_ext);
  ExpectEqInt(w900.nav_gap_dip, 128, "w=900 nav_gap keeps full 128 DIP");
  const auto back900 = zan::ComputeTopToolbarBackButtonRect(w900);
  const auto addr900 = zan::ComputeTopToolbarAddressRect(w900);
  ExpectEqInt(back900.x, 240, "w=900 Back x == 240");
  ExpectEqInt(addr900.x, 342, "w=900 Address x == 342");
  ExpectEqInt(addr900.w, 382, "w=900 Address w == 382 (includes 64 DIP drag reserve)");

  // w=900 with visible DRM badge: prompt/offer keeps full 356 DIP budget,
  // while playing/activating reserves 98 DIP pill label width (322 DIP).
  zan::TopToolbarGeometryInput w900_drm = w900;
  w900_drm.drm_badge_w_dip = 26;
  w900_drm.drm_may_expand = false;
  const auto addr900_prompt = zan::ComputeTopToolbarAddressRect(w900_drm);
  ExpectEqInt(addr900_prompt.x, 368, "w=900 DRM prompt/offer Address x == 368");
  ExpectEqInt(addr900_prompt.w, 356, "w=900 DRM prompt/offer Address w == 356");

  w900_drm.drm_may_expand = true;
  const auto addr900_playing = zan::ComputeTopToolbarAddressRect(w900_drm);
  ExpectEqInt(addr900_playing.x, 368, "w=900 DRM playing/activating Address x == 368");
  ExpectEqInt(addr900_playing.w, 322, "w=900 DRM playing/activating Address w == 322");

  // Windows spanning mode: 3-slot drag rects + bubble anchor parity.
  zan::ToolbarInsets win_insets{0, 138};
  zan::ToolbarDragRects win_rects{{
      ZanInvarRect{72.0, 0.0, 176.0, 40.0},   // nav_gap between [|] and Back
      ZanInvarRect{344.0, 0.0, 6.0, 40.0},    // gap_l
      ZanInvarRect{820.0, 0.0, 150.0, 40.0},  // flexible spacer
  }};
  ExpectTrue(zan::TopToolbarHitAt(view, win_rects, win_insets, 24, 20) ==
                 zan::ToolbarHit::kClient,
             "Win Zan Menu [8..40] is never covered by drag rects");
  ExpectTrue(zan::TopToolbarHitAt(view, win_rects, win_insets, 56, 20) ==
                 zan::ToolbarHit::kClient,
             "Win toggle [40..72] is never covered by drag rects");
  ExpectTrue(zan::TopToolbarHitAt(view, win_rects, win_insets, 160, 20) ==
                 zan::ToolbarHit::kCaption,
             "Win empty band [72..248] is draggable");
  ExpectTrue(zan::TopToolbarHitAt(view, win_rects, win_insets, 264, 20) ==
                 zan::ToolbarHit::kClient,
             "Win Back [248..280] is never covered by drag rects");
  ExpectTrue(zan::TopToolbarHitAt(view, win_rects, win_insets, 900, 20) ==
                 zan::ToolbarHit::kCaption,
             "Win 3rd slot spacer [820..970] is draggable");

  zan::TopToolbarGeometryInput win_span;
  win_span.toolbar_bounds = zan::BubbleRect{0, 0, 1200, 40};
  win_span.leading_caption_inset = 0;
  win_span.trailing_caption_inset = 138;
  win_span.leading_seam_inset = 8;  // ignored when spans_window=true
  win_span.sidebar_visible = true;
  win_span.spans_window = true;
  win_span.is_mac = false;
  win_span.has_sidebar_edge = true;
  win_span.nav_gap_dip = 176;
  const auto win_back = zan::ComputeTopToolbarBackButtonRect(win_span);
  const auto win_addr_span = zan::ComputeTopToolbarAddressRect(win_span);
  ExpectEqInt(win_back.x, 248, "Win expanded Back x == 248 (8+32+32+176)");
  ExpectEqInt(win_addr_span.x, 350, "Win expanded Address x == 350");

  win_span.drm_badge_w_dip = 26;
  const auto win_addr_drm = zan::ComputeTopToolbarAddressRect(win_span);
  ExpectEqInt(win_addr_drm.x, 376,
              "Win spanning DRM badge shifts Address x by +26 DIP");

  // Win spanning compact keeps BOTH Zan Menu and Toggle locked at 32 DIP.
  zan::TopToolbarGeometryInput win_compact = win_span;
  win_compact.toolbar_bounds = zan::BubbleRect{0, 0, 380, 40};
  win_compact.nav_gap_dip = 0;
  win_compact.drm_badge_w_dip = 0;
  const auto win_compact_back =
      zan::ComputeTopToolbarBackButtonRect(win_compact);
  ExpectEqInt(win_compact_back.x, 8 + 32 + 32,
              "Win spanning compact locks Zan Menu + Toggle at 64 DIP");

  // Legacy Win rail-in-place compact (has_sidebar_edge=false) keeps 28+28 DIP
  // and preserves leading_seam_inset=8 -> lead=0 (no +8 DIP rightward shift).
  win_compact.has_sidebar_edge = false;
  const auto win_legacy_back =
      zan::ComputeTopToolbarBackButtonRect(win_compact);
  ExpectEqInt(win_legacy_back.x, 0 + 28 + 28,
              "Legacy Win rail-in-place keeps lead=0 with seam=8 and 28+28");

  zan::TopToolbarGeometryInput win_legacy_wide = win_span;
  win_legacy_wide.has_sidebar_edge = false;
  win_legacy_wide.nav_gap_dip = 0;
  win_legacy_wide.drm_badge_w_dip = 0;
  win_legacy_wide.leading_seam_inset = 8;
  const auto win_legacy_wide_back =
      zan::ComputeTopToolbarBackButtonRect(win_legacy_wide);
  ExpectEqInt(win_legacy_wide_back.x, 0 + 32 + 32,
              "Legacy Win rail-in-place wide keeps lead=0 with seam=8");

  // Hover flyout under spanning top toolbar starts at bar_bottom (y=40),
  // never intruding upward into the [0..40) stationary leading controls.
  ExpectEqInt(zan::ComputeRailInPlaceSidebarTopDip(true, 0, 40, 0), 40,
              "Spanning hover flyout starts at bar_bottom=40 (zero intrusion)");

  // Collapsed spanning mode excludes [0..8) x [0..40) from the leading-edge
  // hover trigger so moving to [Zan Menu] never misfires 0ms flyout.
  const int top_excl = zan::ComputeLeadingEdgeTriggerTopExclusionDip(true, 40);
  ExpectEqInt(top_excl, 40, "Spanning top_excl equals vts_top=40");
  ExpectTrue(!zan::IsPointInLeadingEdgeTrigger(
                 4, 20, 1200, 800, false, false, false, false, false, top_excl),
             "Spanning [0..8)x[0..40) never triggers leading-edge flyout");
  ExpectTrue(!zan::IsLeadingEdgeExitReveal(0, 20, 1200, 800, false, false,
                                           false, top_excl),
             "Spanning [0..8)x[0..40) never triggers exit reveal");
  ExpectTrue(zan::IsPointInLeadingEdgeTrigger(
                 4, 120, 1200, 800, false, false, false, false, false,
                 top_excl),
             "Spanning leading edge below y=40 still triggers hover flyout");

  // Alt+F / F10 in 0 DIP collapsed spanning mode with visible top-level window
  // is allowed, while hidden window or non-spanning 0 DIP remains blocked.
  ExpectTrue(zan::CanShowSidebarAppMenuShortcut(false, 0, true, false, false,
                                                true, true),
             "0 DIP collapsed spanning with visible window allows Alt+F/F10");
  ExpectTrue(!zan::CanShowSidebarAppMenuShortcut(false, 0, true, false, false,
                                                 true, false),
             "0 DIP collapsed spanning with hidden window blocks Alt+F/F10");
  ExpectTrue(!zan::CanShowSidebarAppMenuShortcut(false, 0, true, false, false,
                                                 false, true),
             "0 DIP collapsed non-spanning still blocks Alt+F/F10");
}

}  // namespace

int main() {
  TestMacRemoteUiCapabilitiesMask();
  TestShouldSpanTopToolbar();
  TestNavWindowEdgeAndGap();
  TestDragRects3SlotsAndBubbleAnchor();
  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "zan_top_toolbar_span_policy_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
