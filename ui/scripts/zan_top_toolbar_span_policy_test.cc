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
#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_span_policy.h"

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
      zan::FilterMacRemoteUiCapabilities(1u << 31);
  ExpectTrue(unknown_bit == 0u,
             "Mac Remote GPU whitelist strips unapproved capability bits");
}

void TestShouldSpanMacTopToolbar() {
  zan::TopToolbarSpanInput base;
  base.is_mac = true;
  base.is_right_side = false;
  base.is_fullscreen = false;
  base.is_member_browser = false;
  base.native_top_toolbar_mounted = true;
  base.top_toolbar_visible = true;
  base.rail_in_place = false;
  base.ui_capabilities = ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN;

  ExpectTrue(zan::ShouldSpanMacTopToolbar(base), "mac left normal visible toolbar with cap spans");

  {
    auto x = base;
    x.is_mac = false;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "Windows never enters Route A-Mac");
  }
  {
    auto x = base;
    x.is_right_side = true;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "right side stays on rail_in_place path");
  }
  {
    auto x = base;
    x.is_fullscreen = true;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "fullscreen never enters Route A-Mac");
  }
  {
    auto x = base;
    x.is_member_browser = true;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "member browser never enters Route A-Mac");
  }
  {
    auto x = base;
    x.native_top_toolbar_mounted = false;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "unmounted top toolbar never enters Route A-Mac");
  }
  {
    auto x = base;
    x.top_toolbar_visible = false;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "hidden top toolbar never enters Route A-Mac");
  }
  {
    auto x = base;
    x.rail_in_place = true;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "rail_in_place is never hijacked");
  }
  {
    auto x = base;
    x.ui_capabilities = 0;
    ExpectTrue(!zan::ShouldSpanMacTopToolbar(x), "old UI without CAP_TOP_TOOLBAR_SPAN stays on baseline");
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
  ExpectEqInt(zan::ComputeSpanningTopToolbarNavGapDip(0, 80, 32, 8, 1200, pref_plain), 0,
              "collapsed nav_gap=0");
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
}

}  // namespace

int main() {
  TestMacRemoteUiCapabilitiesMask();
  TestShouldSpanMacTopToolbar();
  TestNavWindowEdgeAndGap();
  TestDragRects3SlotsAndBubbleAnchor();
  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "zan_top_toolbar_span_policy_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
