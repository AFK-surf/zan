// Pure C++20 offline unit tests for Windows shell layout, DPI endpoint
// rounding, Arc/Zen 3-state sidebar visibility/flyout trigger, Space-color
// header contrast, and snapshot coalesce/dedupe policy.
#include <array>
#include <cassert>
#include <cstdio>
#include <span>
#include <string>

#include "chrome/browser/ui/zan/zan_extensions_policy.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_updater_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

void TestEndpointRoundingZeroSeam() {
  // 150% DPI odd DIP widths: adjacent tiles [0, 235) and [235, 1280) MUST share
  // an exact pixel boundary with zero 1px seam!
  const auto left = zan::ComputeScaledChildRect(0, 0, 235, 801, 1.5);
  const auto right = zan::ComputeScaledChildRect(235, 0, 1045, 801, 1.5);
  assert(left.x == 0 && left.y == 0);
  assert(left.x + left.w == right.x);
  assert(right.x + right.w == 1920);
  assert(left.h == 1202 && right.h == 1202);

  // Odd origin + odd width across 125%, 150%, 175%, 225% scales:
  const double scales[] = {1.0, 1.25, 1.5, 1.75, 2.0, 2.25};
  for (double s : scales) {
    const auto a = zan::ComputeScaledChildRect(1, 3, 239, 597, s);
    const auto b = zan::ComputeScaledChildRect(240, 3, 801, 597, s);
    assert(a.w > 0 && a.h > 0);
    assert(a.x + a.w == b.x);
    assert(a.y == b.y && a.h == b.h);
  }

  // Degenerate / empty rects clamp to zero size cleanly.
  const auto z1 = zan::ComputeScaledChildRect(0, 0, 0, 800, 1.5);
  assert(z1.w == 0 && z1.h == 0);
  const auto z2 = zan::ComputeScaledChildRect(0, 0, 240, -10, 1.5);
  assert(z2.w == 0 && z2.h == 0);
  // Invalid scale clamps to zero size safely.
  const auto z3 = zan::ComputeScaledChildRect(5, 7, 100, 50, 0.0);
  assert(z3.w == 0 && z3.h == 0);
}

void TestSidebarThreeStateAndOccupiedWidth() {
  // Hidden (0 DIP) and narrow collapse tail (< 80 DIP): hide child HWND.
  assert(!zan::ShouldShowSidebarShell(0, false));
  assert(!zan::ShouldShowSidebarShell(56, false));
  assert(!zan::ShouldShowSidebarShell(79, false));
  assert(zan::ShouldShowSidebarShell(80, false));
  assert(zan::ShouldShowSidebarShell(240, false));
  // Route D member browsers NEVER show sidebar shell.
  assert(!zan::ShouldShowSidebarShell(240, true));

  // Collapsed sidebar occupies 0 DIP so Command Palette centers on the full
  // window instead of shifting +120 DIP to the right.
  assert(zan::OccupiedSidebarWidthDip(/*is_collapsed=*/true, 240) == 0);
  assert(zan::OccupiedSidebarWidthDip(/*is_collapsed=*/false, 240) == 240);
  assert(zan::OccupiedSidebarWidthDip(/*is_collapsed=*/false, -10) == 0);

  // Rapid Toggle Sidebar policy: kExpanded collapses; BOTH kCollapsed and
  // mid-flight kCollapsing resolve to expanded so the 2nd click never drops.
  assert(zan::ComputeNextCollapsedOnToggle(zan::SidebarCollapseState::kExpanded) == true);
  assert(zan::ComputeNextCollapsedOnToggle(zan::SidebarCollapseState::kCollapsing) == false);
  assert(zan::ComputeNextCollapsedOnToggle(zan::SidebarCollapseState::kCollapsed) == false);

  // Smooth slide-out & flyout card geometry (including unequal top/bottom radii):
  // 1) Collapsed 0 DIP or member browser -> hidden cleanly.
  const auto hidden0 = zan::ComputeSidebarShellLayout(0, 800, 0, 2, 240, 6, false, false, false, false, 12, 6);
  assert(!hidden0.visible);
  const auto member = zan::ComputeSidebarShellLayout(240, 800, 0, 5, 240, 6, true, false, false, false, 12, 6);
  assert(!member.visible);

  // 2) Stationary docked wide (320 DIP): 1:1 width minus resize area, square corners.
  const auto docked = zan::ComputeSidebarShellLayout(320, 800, 32, 5, 320, 6, false, false, false, false, 12, 6);
  assert(docked.visible && docked.x == 0 && docked.y == 32 && docked.w == 315 &&
         docked.h == 768 && docked.flyout_top_corner_radius_dip == 0 &&
         docked.flyout_bottom_corner_radius_dip == 0);

  // 2b) Docked left Arc sidebar gap claim: transfers 8 DIP from MultiContentsView
  //     to VerticalTabStripRegionView (240 + 8 = 248) while keeping ZanShellView
  //     strictly left of the 4 DIP Views resize strip ([0, 244) shell, [244, 248)
  //     resize_area_, card_left = 248, trailingSeamInset = 9) for both web pages
  //     and the empty placeholder card. Saved uncollapsed_width stays 240.
  assert(zan::ComputeDockedSidebarClaimedGapDip(true, false, true, false, false) ==
         zan::kPageFrameInsetDip);
  assert(zan::ComputeDockedSidebarHandleWidthDip(5, zan::kPageFrameInsetDip) == 4);
  assert(zan::ComputeDockedSidebarHandleWidthDip(5, 0) == 5);
  assert(zan::ComputeDockedSidebarHandleWidthDip(0, zan::kPageFrameInsetDip) == 0);
  assert(zan::ComputeDockedSidebarContentOverlapDip(1, zan::kPageFrameInsetDip) == 0);
  assert(zan::ComputeDockedSidebarContentOverlapDip(0, zan::kPageFrameInsetDip) == 0);
  assert(zan::ComputeDockedSidebarContentOverlapDip(1, 0) == 1);
  assert(zan::ComputeDockedSidebarContentOverlapDip(0, 0) == 0);
  assert(zan::ComputeDockedSidebarContentOverlapDip(-1, 0) == 0);
  assert(zan::ComputeDockedSidebarTrailingSeamDip(5, zan::kPageFrameInsetDip) == 9);
  assert(zan::ComputeDockedSidebarTrailingSeamDip(5, 0) == 0);
  // Every non-docked-single-Arc state keeps 0 claimed gap:
  assert(zan::ComputeDockedSidebarClaimedGapDip(false, false, true, false, false) == 0);  // fullscreen / non-inset
  assert(zan::ComputeDockedSidebarClaimedGapDip(true, true, true, false, false) == 0);    // member browser
  assert(zan::ComputeDockedSidebarClaimedGapDip(true, false, false, false, false) == 0);  // collapsed / flyout / animating
  assert(zan::ComputeDockedSidebarClaimedGapDip(true, false, true, true, false) == 0);    // side panel between
  assert(zan::ComputeDockedSidebarClaimedGapDip(true, false, true, false, true) == 0);    // drop target visible
  // Whoever owns the gap, the card (or the Split View panes) keeps its bounds:
  // the sidebar's side trades its inset for the claim, the far side keeps it.
  for (const int claimed : {0, zan::ComputeDockedSidebarClaimedGapDip(true, false, true, false, false)}) {
    for (const bool sidebar_right : {false, true}) {
      const int left = zan::ComputeCardSideInsetDip(zan::kPageFrameInsetDip, claimed, !sidebar_right);
      const int right = zan::ComputeCardSideInsetDip(zan::kPageFrameInsetDip, claimed, sidebar_right);
      assert(left + right + claimed == 2 * zan::kPageFrameInsetDip);
      assert((sidebar_right ? right : left) + claimed == zan::kPageFrameInsetDip);
      assert((sidebar_right ? left : right) == zan::kPageFrameInsetDip);
    }
  }
  // With claimed gap (240 + 8 = 248) and 4 DIP handle, shell is [0, 244) and resize_area_ is [244, 248) (disjoint & adjacent):
  const auto claimed_settled = zan::ComputeSidebarShellLayout(248, 760, 0, 4, 248, 6, false, false, false, false, 0, 0);
  assert(claimed_settled.visible && claimed_settled.x == 0 && claimed_settled.w == 244 && claimed_settled.h == 760);
  const auto claimed_resizing = zan::ComputeSidebarShellLayout(268, 760, 0, 4, 268, 6, false, false, true, false, 0, 0);
  assert(claimed_resizing.visible && claimed_resizing.x == 0 && claimed_resizing.w == 264 && claimed_resizing.h == 760);

  // Inward resize hit-target extension (4 -> 8 DIP docked claimed & rail-in-place
  // floating; 5 -> 8 DIP legacy floating; unclaimed stays 5 DIP + 8 DIP MCV gap = 13 DIP):
  assert(zan::ComputeSidebarResizeInnerPassthroughDip(4, true) == 4);
  assert(zan::ComputeSidebarResizeInnerPassthroughDip(5, true) == 3);
  assert(zan::ComputeSidebarResizeInnerPassthroughDip(8, true) == 0);
  assert(zan::ComputeSidebarResizeInnerPassthroughDip(4, false) == 0);
  assert(zan::ComputeSidebarResizeInnerPassthroughDip(0, true) == 0);
  {
    // Left docked claimed: outer [244, 248) -> hit [240, 248), uncovered local [4, 8).
    const auto g_left = zan::ComputeSidebarResizeAreaGeometry(244, 4, false, true);
    assert(g_left.x == 240 && g_left.width == 8 && g_left.outer_width == 4 &&
           g_left.inner_passthrough == 4 && g_left.visual_x_in_area == 4);
    // Right docked claimed: outer [0, 4) -> hit [0, 8), uncovered local [0, 4).
    const auto g_right = zan::ComputeSidebarResizeAreaGeometry(0, 4, true, true);
    assert(g_right.x == 0 && g_right.width == 8 && g_right.outer_width == 4 &&
           g_right.inner_passthrough == 4 && g_right.visual_x_in_area == 0);
    // Right rail-in-place floating (shadowRoom=40): outer [40, 44) -> hit [40, 48).
    const auto g_rip_right = zan::ComputeSidebarResizeAreaGeometry(40, 4, true, true);
    assert(g_rip_right.x == 40 && g_rip_right.width == 8 &&
           g_rip_right.outer_width == 4 && g_rip_right.inner_passthrough == 4 &&
           g_rip_right.visual_x_in_area == 0);
    // Left legacy floating: outer [241, 246) (5 DIP) -> hit [238, 246) (8 DIP), visual [3, 8).
    const auto g_float_left = zan::ComputeSidebarResizeAreaGeometry(241, 5, false, true);
    assert(g_float_left.x == 238 && g_float_left.width == 8 &&
           g_float_left.outer_width == 5 && g_float_left.inner_passthrough == 3 &&
           g_float_left.visual_x_in_area == 3);
    // Right legacy floating: outer [0, 5) -> hit [0, 8), visual [0, 5).
    const auto g_float_right = zan::ComputeSidebarResizeAreaGeometry(0, 5, true, true);
    assert(g_float_right.x == 0 && g_float_right.width == 8 &&
           g_float_right.outer_width == 5 && g_float_right.inner_passthrough == 3 &&
           g_float_right.visual_x_in_area == 0);
    // Docked unclaimed (Split View / Side Panel): no inward extension (5 DIP + 8 DIP MCV gap = 13 DIP).
    const auto g_unclaimed = zan::ComputeSidebarResizeAreaGeometry(235, 5, false, false);
    assert(g_unclaimed.x == 235 && g_unclaimed.width == 5 &&
           g_unclaimed.outer_width == 5 && g_unclaimed.inner_passthrough == 0 &&
           g_unclaimed.visual_x_in_area == 0);
  }

  // Drop-target visibility flips (false -> true -> false): live query + synchronous
  // BrowserView layout invalidation keeps region width, MCV leading inset, top_container.x, shell,
  // resize_area_, and trailingSeamInset strictly consistent within one layout pass,
  // and cleanly returns to the claimed state after hiding.
  {
    constexpr int kUserW = 240;
    constexpr int kResizeW = 5;
    bool drop_target_visible = false;
    int browser_layout_invalidations = 0;
    const auto flip_drop_target = [&](bool next) {
      if (drop_target_visible != next) {
        drop_target_visible = next;
        ++browser_layout_invalidations;
      }
    };
    const auto run_single_layout = [&]() {
      const int claimed = zan::ComputeDockedSidebarClaimedGapDip(
          true, false, true, false, drop_target_visible);
      const int region_w = kUserW + claimed;
      const int handle_w = zan::ComputeDockedSidebarHandleWidthDip(kResizeW, claimed);
      const int mcv_left_inset = zan::ComputeCardSideInsetDip(
          zan::kPageFrameInsetDip, claimed, true);
      const int trailing_seam = zan::ComputeDockedSidebarTrailingSeamDip(kResizeW, claimed);
      const int top_container_x = region_w;
      const int toolbar_lead_pad = std::max(0, zan::kPageFrameInsetDip - claimed);
      const auto shell = zan::ComputeSidebarShellLayout(
          region_w, 760, 0, handle_w, region_w, 6,
          false, false, false, false, 0, 0);
      const int resize_x = region_w - handle_w;
      // Invariants: shell & resize_area_ are disjoint and adjacent; page card leading edge and
      // top toolbar first button x both stay at 248 DIP across claimed/unclaimed transitions.
      assert(shell.x + shell.w == resize_x);
      assert(region_w + mcv_left_inset == kUserW + zan::kPageFrameInsetDip);
      assert(top_container_x + toolbar_lead_pad == kUserW + zan::kPageFrameInsetDip);
      if (drop_target_visible) {
        assert(claimed == 0 && region_w == 240 && handle_w == 5 && mcv_left_inset == 8 &&
               trailing_seam == 0 && shell.w == 235 && resize_x == 235 &&
               top_container_x == 240 && toolbar_lead_pad == 8);
      } else {
        assert(claimed == 8 && region_w == 248 && handle_w == 4 && mcv_left_inset == 0 &&
               trailing_seam == 9 && shell.w == 244 && resize_x == 244 &&
               resize_x + handle_w == kUserW + zan::kPageFrameInsetDip &&
               top_container_x == 248 && toolbar_lead_pad == 0);
      }
    };
    run_single_layout();
    flip_drop_target(true);
    assert(browser_layout_invalidations == 1);
    run_single_layout();
    flip_drop_target(false);
    assert(browser_layout_invalidations == 2);
    run_single_layout();
  }

  // 2c) While it slides, the shell covers the seam it covers at rest; a pinned
  //     floating card grows into it, its rows' trailing edge only moving out.
  assert(zan::ComputeSlidingSidebarSeamDip(9, 1.0, 4, 0) == 9);
  assert(zan::ComputeSlidingSidebarSeamDip(9, 1.0, 4, -120) == 9);
  assert(zan::ComputeSlidingSidebarSeamDip(0, 1.0, 4, 0) == 0);  // split view, side panel, fullscreen
  assert(zan::ComputeSlidingSidebarSeamDip(0, 0.5, 4, 2) == 0);
  assert(zan::ComputeSlidingSidebarSeamDip(9, 0.0, 4, 4) == 0);
  for (int step = 1, previous = 4; step <= 100; ++step) {
    const double progress = step / 100.0;
    const int x = static_cast<int>(4 * (1.0 - progress) + 0.5);
    const int right = x + std::min(7, zan::ComputeSlidingSidebarSeamDip(9, progress, 4, x));
    assert(right >= previous && right <= previous + 1);
    previous = right;
  }
  //     Pinned with its leading edge still out, it owes nothing for the way in.
  for (const int x : {-120, -1, 0}) {
    assert(zan::ComputeSlidingSidebarSeamDip(9, 0.0, -1, x) == 0);
    assert(zan::ComputeSlidingSidebarSeamDip(9, 0.5, -1, x) == 4);
  }
  //     Turned back on the way, nothing steps as the leading edge goes out.
  assert(zan::ComputeSlidingSidebarSeamDip(9, 0.25, 4, 0) ==
         zan::ComputeSlidingSidebarSeamDip(9, 0.25, 4, -1));

  // 3) Mid-collapse tail (< 80 DIP, e.g. 40 DIP): stays visible at full docked
  //    width and slides off the leading edge (no squishing, no < 80 DIP pop).
  const auto mid_collapse = zan::ComputeSidebarShellLayout(40, 800, 0, 2, 240, 6, false, false, true, false, 12, 6);
  assert(mid_collapse.visible && mid_collapse.w == 238 &&
         mid_collapse.x == 38 - 238 && mid_collapse.x + mid_collapse.w == 38 &&
         mid_collapse.flyout_top_corner_radius_dip == 0 &&
         mid_collapse.flyout_bottom_corner_radius_dip == 0);

  // 3b) PDR-008 resting 52 DIP collapsed icon rail: handle_width=0 gives full
  //     [0, 52) square surface with zero negative-x overhang; OccupiedSidebarWidthDip
  //     reports 52 while collapsed so overlays center on the web page and the
  //     top toolbar suppresses its fold icon (2B).
  const auto resting_rail = zan::ComputeSidebarShellLayout(
      52, 760, 0, 0, 240, 6, false, false, false, false, 0, 0, 0);
  assert(resting_rail.visible && resting_rail.x == 0 && resting_rail.y == 0 &&
         resting_rail.w == 52 && resting_rail.h == 760 &&
         resting_rail.flyout_top_corner_radius_dip == 0 &&
         resting_rail.flyout_bottom_corner_radius_dip == 0);
  assert(zan::OccupiedSidebarWidthDip(true, 240, 52) == 52);
  assert(zan::OccupiedSidebarWidthDip(true, 240, 0) == 0);
  assert(zan::OccupiedSidebarWidthDip(false, 240, 52) == 240);

  for (const int user_width : {160, 200, 240, 320, 400}) {
    const int margin = zan::kFlyoutWindowInsetDip;
    const int outer = user_width + margin + 6;
    const int docked_inner = user_width - 5 - 8 - 2;
    for (const int region : {30, outer, outer + 3}) {
      const auto card = zan::ComputeSidebarShellLayout(
          region, 800, 0, 5, user_width, 6, false, true, true, false, 18, 6);
      assert(card.visible && card.w - 8 - 8 == docked_inner);
      assert(card.x + card.w == region - 5 && card.y == 4 && card.h == 792);
      assert(card.flyout_top_corner_radius_dip == 18 && card.flyout_bottom_corner_radius_dip == 12);
      if (region == outer) assert(card.x == margin);
    }
    const auto short_card = zan::ComputeSidebarShellLayout(
        outer, 96, 0, 5, user_width, 6, false, true, false, false, 0, 0);
    assert(short_card.h == 88 && short_card.y == 4);
  }
  // 6) Physical trailing corner extraction from CustomCornersBackground::GetRoundedCornerRadii()
  //    for asymmetric kTopCorner=-1 (12 DIP) vs kBottomCorner=-0.5 (6 DIP) in LTR & RTL:
  const auto settled = zan::FlyoutCardRadii(true, 8, 8);
  assert(settled.top == 12 && settled.bottom == 12);
  const auto asymmetric = zan::FlyoutCardRadii(true, 18, 3);
  assert(asymmetric.top == 18 && asymmetric.bottom == 12);
  const auto docked_radii = zan::FlyoutCardRadii(false, 18, 12);
  assert(docked_radii.top == 0 && docked_radii.bottom == 0);
  const auto ltr_asym = zan::SelectTrailingCornerRadiiDip(0.0, 12.0, 6.0, 0.0, /*is_rtl=*/false);
  assert(ltr_asym.top == 12 && ltr_asym.bottom == 6);
  const auto rtl_asym = zan::SelectTrailingCornerRadiiDip(12.0, 0.0, 0.0, 6.0, /*is_rtl=*/true);
  assert(rtl_asym.top == 12 && rtl_asym.bottom == 6);
  const auto rtl_zero = zan::SelectTrailingCornerRadiiDip(0.0, 12.0, 6.0, 0.0, /*is_rtl=*/true);
  assert(rtl_zero.top == 0 && rtl_zero.bottom == 0);
}

void TestEmptyTabFloatingSidebarLock() {
  using zan::ShouldHoldEmptyTabFloatingSidebarLock;
  // The only eligible combination is a collapsed top-level shell on its
  // placeholder. Check every exclusion alone and in combination.
  for (unsigned bits = 0; bits < 64; ++bits) {
    const bool hold = ShouldHoldEmptyTabFloatingSidebarLock(
        bits & 1, bits & 2, bits & 4, bits & 8, bits & 16, bits & 32);
    assert(hold == (bits == (1 | 2 | 16 | 32)));
  }
}

void TestLeftEdgeFlyoutTrigger() {
  // Zen compact-mode parity: 0ms instant dwell on leading-edge touch (button-down
  // drags remain rejected); both window modes use the page inset.
  assert(zan::kZanLeftEdgeHoverDwellMs == 0);
  assert(zan::kZanFlyoutExitDebounceMs == 150);
  assert(zan::IsPointInLeftEdgeTrigger(0, 0, 800, false));
  assert(zan::IsPointInLeftEdgeTrigger(1, 400, 800, false));
  assert(zan::IsPointInLeftEdgeTrigger(7, 799, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(8, 400, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(9, 400, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(-1, 400, 800, false));
  // Out-of-height bounds rejected.
  assert(!zan::IsPointInLeftEdgeTrigger(0, -1, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(0, 800, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(0, 0, 0, false));
  // Dragging text across the left edge MUST NOT pop flyout.
  assert(!zan::IsPointInLeftEdgeTrigger(0, 400, 800, true));
  assert(!zan::IsPointInLeftEdgeTrigger(5, 400, 800, true));

  // Maximized outer slop allows [-2, 8) during dwell confirmation for subpixel/
  // multi-monitor edge clamping, while rejecting x=-3 and x=8.
  assert(zan::IsPointInLeadingEdgeTrigger(-2, 400, 1000, 800, false, false,
                                          /*is_maximized_or_fullscreen=*/true,
                                          /*allow_outer_slop=*/true));
  assert(!zan::IsPointInLeadingEdgeTrigger(-3, 400, 1000, 800, false, false,
                                           /*is_maximized_or_fullscreen=*/true,
                                           /*allow_outer_slop=*/true));
  assert(!zan::IsPointInLeadingEdgeTrigger(8, 400, 1000, 800, false, false,
                                           /*is_maximized_or_fullscreen=*/true,
                                           /*allow_outer_slop=*/true));
  // Fullscreen has no webpage inset -> tight 4 DIP trigger [0, 4), rejecting x=4/5:
  assert(zan::IsPointInLeadingEdgeTrigger(3, 400, 1000, 800, false, false,
                                          true, false, /*is_fullscreen=*/true));
  assert(!zan::IsPointInLeadingEdgeTrigger(4, 400, 1000, 800, false, false,
                                           true, false, /*is_fullscreen=*/true));
  assert(!zan::IsPointInLeadingEdgeTrigger(5, 400, 1000, 800, false, false,
                                           true, false, /*is_fullscreen=*/true));
  assert(zan::IsPointInLeadingEdgeTrigger(-2, 400, 1000, 800, false, false,
                                          true, true, /*is_fullscreen=*/true));
  assert(!zan::IsPointInLeadingEdgeTrigger(-3, 400, 1000, 800, false, false,
                                           true, true, /*is_fullscreen=*/true));

  // Flyout card bounds exclude the 4 DIP vertical margin:
  assert(zan::IsPointInsideFlyoutCard(120, 8, 100, 0, 240, 800));
  assert(zan::IsPointInsideFlyoutCard(120, 791, 100, 0, 240, 800));
  assert(!zan::IsPointInsideFlyoutCard(120, 3, 100, 0, 240, 800));
  assert(!zan::IsPointInsideFlyoutCard(120, 796, 100, 0, 240, 800));
  assert(zan::IsPointInsideFlyoutCard(120, 4, 100, 0, 240, 96));

  // Windowed mode: 8 DIP inner trigger [0, 8) for arming; dwell confirmation
  // allows 4 DIP outer-border slop [-4, 8) so resting on Win32 HTLEFT border
  // still reveals the flyout, while moving outside (x=-5) cancels cleanly.
  assert(zan::IsPointInLeadingEdgeTrigger(0, 400, 1000, 800, false, false, false, false));
  assert(zan::IsPointInLeadingEdgeTrigger(7, 400, 1000, 800, false, false, false, false));
  assert(!zan::IsPointInLeadingEdgeTrigger(8, 400, 1000, 800, false, false, false, false));
  assert(!zan::IsPointInLeadingEdgeTrigger(-1, 400, 1000, 800, false, false, false, false));
  assert(zan::IsPointInLeadingEdgeTrigger(-4, 400, 1000, 800, false, false, false, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(-5, 400, 1000, 800, false, false, false, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(5, 400, 1000, 800, true, false, false, false));
  // Tiny view width clamps effective trigger width to view_width_dip.
  assert(zan::IsPointInLeadingEdgeTrigger(5, 400, 6, 800, false, false, false, false));
  assert(!zan::IsPointInLeadingEdgeTrigger(6, 400, 6, 800, false, false, false, false));

  // RTL leading edge is the RIGHT edge: maximized [width - 8, width) and dwell
  // slop [width - 8, width + 2); windowed dwell slop [width - 8, width + 4).
  assert(zan::IsPointInLeadingEdgeTrigger(999, 400, 1000, 800, false, true, true, false));
  assert(zan::IsPointInLeadingEdgeTrigger(992, 400, 1000, 800, false, true, true, false));
  assert(!zan::IsPointInLeadingEdgeTrigger(991, 400, 1000, 800, false, true, true, false));
  assert(zan::IsPointInLeadingEdgeTrigger(1001, 400, 1000, 800, false, true, true, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(1002, 400, 1000, 800, false, true, true, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(1, 400, 1000, 800, false, true, true, false));
  assert(!zan::IsPointInLeadingEdgeTrigger(999, 400, 1000, 800, true, true, true, false));
  assert(zan::IsPointInLeadingEdgeTrigger(992, 400, 1000, 800, false, true, false, false));
  assert(!zan::IsPointInLeadingEdgeTrigger(991, 400, 1000, 800, false, true, false, false));
  assert(zan::IsPointInLeadingEdgeTrigger(1003, 400, 1000, 800, false, true, false, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(1004, 400, 1000, 800, false, true, false, true));

  // Win32 child-HWND input VSync pump renewal throttle & message filter:
  assert(zan::ShouldKickInputVsyncPump(-1, 50));
  assert(!zan::ShouldKickInputVsyncPump(50, 149));
  assert(zan::ShouldKickInputVsyncPump(50, 150));
  assert(zan::ShouldKickInputVsyncPump(500, 100));  // monotonic guard
  assert(zan::IsVsyncKickInputMessage(0x020Au));  // WM_MOUSEWHEEL
  assert(zan::IsVsyncKickInputMessage(0x020Eu));  // WM_MOUSEHWHEEL
  assert(zan::IsVsyncKickInputMessage(0x0200u));  // WM_MOUSEMOVE
  assert(zan::IsVsyncKickInputMessage(0x0201u));  // WM_LBUTTONDOWN
  assert(zan::IsVsyncKickInputMessage(0x0245u));  // WM_POINTERUPDATE
  assert(zan::IsVsyncKickInputMessage(0x0100u));  // WM_KEYDOWN
  assert(!zan::IsVsyncKickInputMessage(0x000Fu)); // WM_PAINT
  assert(!zan::IsVsyncKickInputMessage(0x0113u)); // WM_TIMER

  // Zen asymmetric curves: 250ms damped-spring reveal (exact 7 keyframes with
  // ~1.1% overshoot at t=0.73) vs 150ms crisp CSS ease hide + mid-flight reversal.
  auto near = [](double a, double b, double eps = 1e-4) {
    return std::fabs(a - b) <= eps;
  };
  assert(near(zan::EvaluateZenFlyoutRevealCurve(0.00), 0.0000));
  assert(near(zan::EvaluateZenFlyoutRevealCurve(0.10), 0.1890));
  assert(near(zan::EvaluateZenFlyoutRevealCurve(0.20), 0.4970));
  assert(near(zan::EvaluateZenFlyoutRevealCurve(0.30), 0.7430));
  assert(near(zan::EvaluateZenFlyoutRevealCurve(0.50), 0.9710));
  assert(near(zan::EvaluateZenFlyoutRevealCurve(0.73), 1.0109));
  assert(near(zan::EvaluateZenFlyoutRevealCurve(1.00), 1.0000));
  assert(near(zan::EvaluateZenFlyoutHideCurve(0.0), 0.0));
  assert(zan::EvaluateZenFlyoutHideCurve(0.5) > 0.75);  // CSS ease is front-loaded
  assert(near(zan::EvaluateZenFlyoutHideCurve(1.0), 1.0));
  assert(near(zan::EvaluateZenFlyoutTransition(0.0, true, 0.0), 0.0));
  assert(near(zan::EvaluateZenFlyoutTransition(0.0, true, 182.5), 1.0109));
  assert(near(zan::EvaluateZenFlyoutTransition(0.0, true, 250.0), 1.0));
  assert(near(zan::EvaluateZenFlyoutTransition(1.0, false, 0.0), 1.0));
  assert(near(zan::EvaluateZenFlyoutTransition(1.0, false, 150.0), 0.0));
  assert(near(zan::EvaluateZenFlyoutTransition(0.4, true, 0.0), 0.4));
  assert(near(zan::EvaluateZenFlyoutTransition(0.4, false, 0.0), 0.4));

  // Zen windowed leading-edge exit reveal (_getCrossedEdge parity):
  // Top/bottom corners within 10 DIP take priority over leading edge.
  assert(zan::IsLeadingEdgeExitReveal(-2, 400, 1000, 800, false, false, false));
  assert(zan::IsLeadingEdgeExitReveal(7, 400, 1000, 800, false, false, false));
  assert(!zan::IsLeadingEdgeExitReveal(8, 400, 1000, 800, false, false, false));
  assert(!zan::IsLeadingEdgeExitReveal(-2, 5, 1000, 800, false, false, false));
  assert(!zan::IsLeadingEdgeExitReveal(-2, 10, 1000, 800, false, false, false));
  assert(zan::IsLeadingEdgeExitReveal(-2, 11, 1000, 800, false, false, false));
  assert(zan::IsLeadingEdgeExitReveal(-2, 789, 1000, 800, false, false, false));
  assert(!zan::IsLeadingEdgeExitReveal(-2, 790, 1000, 800, false, false, false));
  assert(!zan::IsLeadingEdgeExitReveal(-2, 795, 1000, 800, false, false, false));
  assert(!zan::IsLeadingEdgeExitReveal(-2, 400, 1000, 800, true, false, false));
  assert(!zan::IsLeadingEdgeExitReveal(-2, 400, 1000, 800, false, false, true));
  assert(zan::IsLeadingEdgeExitReveal(1002, 400, 1000, 800, false, true, false));
  assert(zan::IsLeadingEdgeExitReveal(992, 400, 1000, 800, false, true, false));
  assert(!zan::IsLeadingEdgeExitReveal(991, 400, 1000, 800, false, true, false));
  assert(!zan::IsLeadingEdgeExitReveal(1002, 5, 1000, 800, false, true, false));
  assert(!zan::IsLeadingEdgeExitReveal(1002, 795, 1000, 800, false, true, false));

  // Flyout keep-alive zone covers card, 4 DIP leading margin at x=0, and
  // windowed 120 DIP outside-leading-edge buffer (while active):
  // Card at screen (104, 54, 232x792) inside window (100, 50, 1280x800).
  assert(zan::IsPointInFlyoutKeepAliveZone(200, 400, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));
  assert(zan::IsPointInFlyoutKeepAliveZone(100, 400, 104, 54, 232, 792, 50, 800, 100, 1280, false, true, true));   // 4 DIP gap
  assert(zan::IsPointInFlyoutKeepAliveZone(100 - 120, 400, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));  // windowed outer
  assert(!zan::IsPointInFlyoutKeepAliveZone(100 - 121, 400, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));
  assert(!zan::IsPointInFlyoutKeepAliveZone(100 - 50, 400, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, false)); // inactive
  assert(!zan::IsPointInFlyoutKeepAliveZone(341, 400, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));      // past trailing
  // The 4 DIP floating margin above and below the card is part of the flyout
  // (window edge to the card's trailing edge). Win11 0.3.6 maximized: the
  // pointer thrown at the screen top (y = 0, card top at y = 4) on its way to
  // the card's first-row buttons rested there 183 ms and collapsed the card.
  for (const bool maximized : {false, true}) {
    assert(zan::IsPointInFlyoutKeepAliveZone(226, 0, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, true));
    assert(zan::IsPointInFlyoutKeepAliveZone(0, 0, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, true));
    assert(zan::IsPointInFlyoutKeepAliveZone(235, 3, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, true));
    assert(zan::IsPointInFlyoutKeepAliveZone(226, 1079, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, true));
    assert(zan::IsPointInFlyoutKeepAliveZone(0, 1079, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, true));
    // Past the card's trailing edge the margin is ordinary page / caption.
    assert(!zan::IsPointInFlyoutKeepAliveZone(240, 0, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, true));
    assert(!zan::IsPointInFlyoutKeepAliveZone(240, 1079, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, true));
    // An inactive window keeps only the card itself alive.
    assert(!zan::IsPointInFlyoutKeepAliveZone(226, 0, 4, 4, 232, 1072, 0, 1080, 0, 1920, false, maximized, false));
  }
  assert(zan::IsPointInFlyoutKeepAliveZone(200, 50, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));
  assert(zan::IsPointInFlyoutKeepAliveZone(200, 849, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));
  // Beyond that margin (outside the window, or a taller caption strip above
  // the card such as the macOS traffic-light row) still collapses:
  assert(!zan::IsPointInFlyoutKeepAliveZone(200, 49, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));
  assert(!zan::IsPointInFlyoutKeepAliveZone(200, 850, 104, 54, 232, 792, 50, 800, 100, 1280, false, false, true));
  assert(!zan::IsPointInFlyoutKeepAliveZone(200, 49, 104, 54, 232, 792, 50, 800, 100, 1280, false, true, true));
  // Small windows keep the same four-DIP margin; the keep-alive zone
  // stops at the client's top and bottom.
  for (const bool maximized : {false, true}) {
    assert(zan::IsPointInFlyoutKeepAliveZone(200, 0, 104, 4, 232, 88, 0, 96, 100, 1280, false, maximized, true));
    assert(zan::IsPointInFlyoutKeepAliveZone(200, 95, 104, 4, 232, 88, 0, 96, 100, 1280, false, maximized, true));
    assert(!zan::IsPointInFlyoutKeepAliveZone(200, 96, 104, 4, 232, 88, 0, 96, 100, 1280, false, maximized, true));
  }
  // macOS: card below a 32 DIP traffic-light strip (region y=[50, 850), card
  // y=[86, 846)): only the 4 DIP directly above the card is margin.
  assert(zan::IsPointInFlyoutKeepAliveZone(200, 82, 104, 86, 232, 760, 50, 800, 100, 1280, false, false, true));
  assert(!zan::IsPointInFlyoutKeepAliveZone(200, 81, 104, 86, 232, 760, 50, 800, 100, 1280, false, false, true));
  // RTL keep-alive: card at (1040, 54, 232x792) inside window (100, 50, 1280x800, right=1380):
  assert(zan::IsPointInFlyoutKeepAliveZone(1380 + 119, 400, 1040, 54, 232, 792, 50, 800, 100, 1280, true, false, true));
  assert(!zan::IsPointInFlyoutKeepAliveZone(1380 + 120, 400, 1040, 54, 232, 792, 50, 800, 100, 1280, true, false, true));
  assert(!zan::IsPointInFlyoutKeepAliveZone(1150, 45, 1040, 54, 232, 792, 50, 800, 100, 1280, true, false, true));
  // RTL margin spans the card's trailing (left) edge to the window's right edge.
  assert(zan::IsPointInFlyoutKeepAliveZone(1379, 50, 1040, 54, 232, 792, 50, 800, 100, 1280, true, false, true));
  assert(zan::IsPointInFlyoutKeepAliveZone(1040, 849, 1040, 54, 232, 792, 50, 800, 100, 1280, true, false, true));
  assert(!zan::IsPointInFlyoutKeepAliveZone(1039, 50, 1040, 54, 232, 792, 50, 800, 100, 1280, true, false, true));
}

void TestCompactHeaderContrast() {
  // Warm Paper light ground (#EFEBE8) -> dark ink + subtle dark alpha border.
  const uint32_t light_fg = zan::PickCompactHeaderForegroundArgb(0xFFEFEBE8u);
  const uint32_t light_bd = zan::PickCompactHeaderBorderArgb(0xFFEFEBE8u);
  assert(light_fg == 0xFF1C1B1Au);
  assert(light_bd == 0x1A1C1B1Au);

  // Dark Graphite ground (#1A1B1E) -> light ink + subtle light alpha border.
  const uint32_t dark_fg = zan::PickCompactHeaderForegroundArgb(0xFF1A1B1Eu);
  const uint32_t dark_bd = zan::PickCompactHeaderBorderArgb(0xFF1A1B1Eu);
  assert(dark_fg == 0xFFF2F0EEu);
  assert(dark_bd == 0x1AF2F0EEu);
}

void TestSnapshotCoalesceAndDedupe() {
  zan::ZanSnapshotGate gate;
  // 100 rapid OnTabChangedAt bursts arm only 1 timer!
  int timers_armed = 0;
  for (int i = 0; i < 100; ++i) {
    if (gate.RequestCoalesced()) {
      ++timers_armed;
    }
  }
  assert(timers_armed == 1);
  assert(gate.pending_coalesced);

  // Pushing clears pending flag and dedupes identical JSON payloads.
  assert(gate.ShouldPush("{\"tabs\":[1],\"seq\":1}"));
  assert(!gate.pending_coalesced);
  assert(!gate.ShouldPush("{\"tabs\":[1],\"seq\":1}"));

  // Next burst arms cleanly again; distinct JSON pushes immediately.
  assert(gate.RequestCoalesced());
  assert(gate.ShouldPush("{\"tabs\":[1],\"seq\":2}"));
  assert(!gate.pending_coalesced);

  // Reset clears dedupe cache (e.g. after Detach/Reattach) so same JSON pushes.
  gate.Reset();
  assert(!gate.pending_coalesced);
  assert(gate.ShouldPush("{\"tabs\":[1],\"seq\":2}"));
}

void TestChildHwndPlacementPlanner() {
  using zan::ChildHwndMoveAction;
  using zan::ChildHwndPlacement;
  using zan::PlanChildHwndMove;

  const ChildHwndPlacement empty{};
  const ChildHwndPlacement docked{true, false, 0, 0, 360, 1200};
  const ChildHwndPlacement docked_moved{true, false, -60, 0, 360, 1200};
  const ChildHwndPlacement flyout{true, true, 0, 0, 360, 1200};
  const ChildHwndPlacement flyout_slide{true, true, -90, 0, 360, 1200};
  const ChildHwndPlacement hidden{false, false, 0, 0, 0, 0};

  // Initial show raises once.
  assert(PlanChildHwndMove(false, empty, docked) == ChildHwndMoveAction::kShowAndRaise);
  // Duplicate Layout() + OnBoundsChanged() calls with identical pixels -> 0 syscalls!
  for (int i = 0; i < 100; ++i) {
    assert(PlanChildHwndMove(true, docked, docked) == ChildHwndMoveAction::kNone);
  }
  // Steady-state visible move -> SWP_NOZORDER (kMoveOnly), zero HWND_TOP churn.
  assert(PlanChildHwndMove(true, docked, docked_moved) == ChildHwndMoveAction::kMoveOnly);
  // Entering flyout raises once above webpage/member HWND; subsequent flyout
  // slide frames stay kMoveOnly (SWP_NOZORDER).
  assert(PlanChildHwndMove(true, docked, flyout) == ChildHwndMoveAction::kShowAndRaise);
  assert(PlanChildHwndMove(true, flyout, flyout_slide) == ChildHwndMoveAction::kMoveOnly);
  assert(PlanChildHwndMove(true, flyout_slide, flyout_slide) == ChildHwndMoveAction::kNone);
  // Multi-Profile member HWND raise bumps member_z_epoch: active flyout MUST
  // re-raise (kShowAndRaise) on both identical and shifted bounds!
  ChildHwndPlacement flyout_after_member = flyout;
  flyout_after_member.member_z_epoch = 1;
  assert(PlanChildHwndMove(true, flyout, flyout_after_member) ==
         ChildHwndMoveAction::kShowAndRaise);
  ChildHwndPlacement flyout_slide_after_member = flyout_slide;
  flyout_slide_after_member.member_z_epoch = 1;
  assert(PlanChildHwndMove(true, flyout, flyout_slide_after_member) ==
         ChildHwndMoveAction::kShowAndRaise);
  // Once re-raised at epoch 1, subsequent identical calls return kNone and
  // shifted frames return kMoveOnly again.
  assert(PlanChildHwndMove(true, flyout_after_member, flyout_after_member) ==
         ChildHwndMoveAction::kNone);
  assert(PlanChildHwndMove(true, flyout_after_member, flyout_slide_after_member) ==
         ChildHwndMoveAction::kMoveOnly);
  // Simulated SetWindowPos failure leaves cached placement at `prev`, so
  // retrying with identical `next` emits kMoveOnly instead of kNone.
  ChildHwndPlacement cached = flyout_after_member;
  const bool move_ok = false;
  if (PlanChildHwndMove(true, cached, flyout_slide_after_member) ==
          ChildHwndMoveAction::kMoveOnly &&
      move_ok) {
    cached = flyout_slide_after_member;
  }
  assert(PlanChildHwndMove(true, cached, flyout_slide_after_member) ==
         ChildHwndMoveAction::kMoveOnly);
  // Hiding calls ShowWindow(SW_HIDE) once, then 0 syscalls while already hidden.
  assert(PlanChildHwndMove(true, flyout_slide, hidden) == ChildHwndMoveAction::kHide);
  assert(PlanChildHwndMove(true, hidden, hidden) == ChildHwndMoveAction::kNone);
  // Re-showing from hidden raises cleanly.
  assert(PlanChildHwndMove(true, hidden, docked) == ChildHwndMoveAction::kShowAndRaise);
  // Explicit force_raise overrides identical geometry (e.g. re-attach).
  assert(PlanChildHwndMove(true, docked, docked, /*force_raise=*/true) ==
         ChildHwndMoveAction::kShowAndRaise);
}

void TestOverlayFlushPreventsStaleTitle() {
  // Mirrors A -> B (pending) -> cold overlay Show flushes B through sidebar gate
  // -> A returns: sidebar gate MUST see A != B and notify overlay!
  zan::ZanSnapshotGate sidebar_gate;
  std::string model = "A";
  assert(sidebar_gate.ShouldPush(model));
  model = "B";
  assert(sidebar_gate.RequestCoalesced());
  // FlushAndBuildOverlaySnapshot pushes B through the canonical sidebar gate!
  sidebar_gate.ClearPending();
  assert(sidebar_gate.ShouldPush(model));
  std::string overlay = model;
  // Model returns to A: sidebar_gate.last_pushed_json is "B", so A pushes & notifies!
  model = "A";
  assert(sidebar_gate.RequestCoalesced());
  sidebar_gate.ClearPending();
  const bool notified = sidebar_gate.ShouldPush(model);
  if (notified) {
    overlay = model;
  }
  assert(notified && overlay == "A");
}

void TestChildHwndShortcutForwardingPolicy() {
  using zan::ShouldForwardChildHwndKeyToParent;
  // Core browser shortcuts MUST forward from focused sidebar child HWND:
  assert(!ShouldForwardChildHwndKeyToParent('K', true, false, false, false));  // Ctrl+K belongs to web apps
  assert(ShouldForwardChildHwndKeyToParent('L', true, false, false, false));   // Ctrl+L
  assert(ShouldForwardChildHwndKeyToParent('N', true, false, false, false));   // Ctrl+N (New Window)
  assert(ShouldForwardChildHwndKeyToParent('T', true, false, false, false));   // Ctrl+T
  assert(ShouldForwardChildHwndKeyToParent('W', true, false, false, false));   // Ctrl+W
  assert(ShouldForwardChildHwndKeyToParent('R', true, false, false, false));   // Ctrl+R
  assert(ShouldForwardChildHwndKeyToParent(0x74, true, false, false, false));  // Ctrl+F5 (Hard Reload)
  assert(!ShouldForwardChildHwndKeyToParent(0x74, true, true, false, false));  // Ctrl+Alt+F5
  assert(!ShouldForwardChildHwndKeyToParent(0x74, true, false, true, false));  // Ctrl+Shift+F5
  assert(!ShouldForwardChildHwndKeyToParent(0x74, false, false, true, false)); // Shift+F5
  assert(ShouldForwardChildHwndKeyToParent('F', true, false, false, false));   // Ctrl+F
  assert(ShouldForwardChildHwndKeyToParent('S', true, false, false, false));   // Ctrl+S (Save Page)
  assert(ShouldForwardChildHwndKeyToParent('S', true, false, true, false));    // Ctrl+Shift+S (Toggle Sidebar)
  assert(ShouldForwardChildHwndKeyToParent('C', true, false, true, false));    // Ctrl+Shift+C (Quick Copy URL)
  assert(ShouldForwardChildHwndKeyToParent(0xBC, true, false, false, false));  // Ctrl+,
  assert(ShouldForwardChildHwndKeyToParent(0xBB, true, false, false, false));  // Ctrl+=
  assert(ShouldForwardChildHwndKeyToParent(0xBB, true, false, true, false));   // Ctrl+Shift+= (US Zoom In)
  assert(ShouldForwardChildHwndKeyToParent(0xBD, true, false, false, false));  // Ctrl+-
  assert(ShouldForwardChildHwndKeyToParent('0', true, false, false, false));   // Ctrl+0
  assert(ShouldForwardChildHwndKeyToParent('1', true, false, false, false));   // Ctrl+1
  assert(ShouldForwardChildHwndKeyToParent('9', true, false, false, false));   // Ctrl+9
  assert(ShouldForwardChildHwndKeyToParent(0x09, true, false, false, false));  // Ctrl+Tab
  assert(ShouldForwardChildHwndKeyToParent(0x09, true, false, true, false));   // Ctrl+Shift+Tab
  assert(ShouldForwardChildHwndKeyToParent('A', true, false, true, false));    // Ctrl+Shift+A
  assert(ShouldForwardChildHwndKeyToParent('T', true, false, true, false));    // Ctrl+Shift+T
  assert(ShouldForwardChildHwndKeyToParent('I', true, false, true, false));    // Ctrl+Shift+I
  assert(ShouldForwardChildHwndKeyToParent('B', true, false, true, false));    // Ctrl+Shift+B
  assert(ShouldForwardChildHwndKeyToParent('N', true, false, true, false));    // Ctrl+Shift+N
  assert(ShouldForwardChildHwndKeyToParent('Y', false, true, true, true));     // Alt+Shift+Y (SYSKEYDOWN)
  assert(ShouldForwardChildHwndKeyToParent('Y', false, true, true, false));    // Alt+Shift+Y (KEYDOWN)
  assert(ShouldForwardChildHwndKeyToParent('D', false, true, false, true));    // Alt+D
  assert(ShouldForwardChildHwndKeyToParent(0x74, false, false, false, false)); // F5
  assert(ShouldForwardChildHwndKeyToParent(0x7A, false, false, false, false)); // F11
  assert(ShouldForwardChildHwndKeyToParent(0x7B, false, false, false, false)); // F12

  // Inline text-editing, clipboard/undo, IME, Escape, and AltGr MUST NOT be stolen!
  for (uint32_t vk : {'A', 'C', 'V', 'X', 'Z', 'Y'}) {
    assert(!ShouldForwardChildHwndKeyToParent(vk, true, false, false, false));
  }
  assert(!ShouldForwardChildHwndKeyToParent('Z', true, false, true, false));   // Ctrl+Shift+Z
  assert(!ShouldForwardChildHwndKeyToParent(0x1B, false, false, false, false));// Escape
  assert(!ShouldForwardChildHwndKeyToParent(0x0D, false, false, false, false));// Enter
  assert(!ShouldForwardChildHwndKeyToParent(0x08, false, false, false, false));// Backspace
  assert(!ShouldForwardChildHwndKeyToParent('K', false, false, false, false)); // Plain 'k'
  assert(!ShouldForwardChildHwndKeyToParent(0x79, false, false, true, false)); // Shift+F10
  // The Zan Menu: Alt+F / Alt+E (SYSKEYDOWN and KEYDOWN, and the WM_SYSCHAR
  // check that keeps them from the default beep) and F10 alone, whether it
  // comes as WM_SYSKEYDOWN or WM_KEYDOWN (the texture host's route).
  for (uint32_t vk : {'F', 'E'}) {
    assert(ShouldForwardChildHwndKeyToParent(vk, false, true, false, true));
    assert(ShouldForwardChildHwndKeyToParent(vk, false, true, false, false));
    assert(!ShouldForwardChildHwndKeyToParent(vk, false, true, true, true));  // Alt+Shift+F/E
    assert(!ShouldForwardChildHwndKeyToParent(vk, true, true, false, true));  // AltGr
    assert(!ShouldForwardChildHwndKeyToParent(vk, false, false, false, false)); // plain f/e
  }
  assert(ShouldForwardChildHwndKeyToParent(0x79, false, false, false, true));   // F10 (SYSKEYDOWN)
  assert(ShouldForwardChildHwndKeyToParent(0x79, false, false, false, false));  // F10 (KEYDOWN)
  assert(!ShouldForwardChildHwndKeyToParent(0x79, false, false, true, true));   // Shift+F10 (SYSKEYDOWN)
  assert(!ShouldForwardChildHwndKeyToParent(0x79, false, true, false, true));   // Alt+F10
  assert(!ShouldForwardChildHwndKeyToParent(0x79, true, false, false, false));  // Ctrl+F10
  // European AltGr (Ctrl+Alt) printable combinations must NEVER be stolen!
  for (uint32_t vk : {'K', 'L', 'N', 'T', 'W', 'S', 'C', '2', '7', '8', '9', '0'}) {
    assert(!ShouldForwardChildHwndKeyToParent(vk, true, true, false, false));
    assert(!ShouldForwardChildHwndKeyToParent(vk, true, true, false, true));
    assert(!ShouldForwardChildHwndKeyToParent(vk, true, true, true, false));
  }
  // Alt+F4 belongs to OS DefWindowProc, not swallowed here
  assert(!ShouldForwardChildHwndKeyToParent(0x73, false, true, false, true));

  // Overlay navigation-commit invokes hand focus back to active WebContents on hide;
  // cancel / query / non-navigation invokes must preserve prior focus.
  assert(zan::OverlayInvokeCommitsNavigation("navigate"));
  assert(zan::OverlayInvokeCommitsNavigation("createTab"));
  assert(zan::OverlayInvokeCommitsNavigation("activateTab"));
  assert(zan::OverlayInvokeCommitsNavigation("restoreArchivedTab"));
  assert(!zan::OverlayInvokeCommitsNavigation("overlayClose"));
  assert(!zan::OverlayInvokeCommitsNavigation("omniboxQuery"));
  assert(!zan::OverlayInvokeCommitsNavigation("omniboxStop"));
  assert(!zan::OverlayInvokeCommitsNavigation("copyText"));
  assert(!zan::OverlayInvokeCommitsNavigation("executeCommand"));
  assert(!zan::OverlayInvokeCommitsNavigation(""));

  // ForwardedChildKeyTracker: paired keyup forwarding (even if modifiers were
  // released first, or after key-repeat downs) prevents M159 KeyEvent::IsRepeated
  // from synthesizing EF_IS_REPEAT on a quick second press within 2 seconds.
  zan::ForwardedChildKeyTracker tracker;
  assert(tracker.empty());
  assert(!tracker.ConsumeForwardedUp('S'));
  // Initial down + 3 auto-repeat downs deduplicate to one tracked 'S':
  tracker.RecordForwardedDown('S', 42);
  tracker.RecordForwardedDown('S', 42);
  tracker.RecordForwardedDown('S', 42);
  assert(!tracker.empty());
  // Releasing 'S' (even after Ctrl/Shift released) consumes exactly once:
  assert(tracker.ConsumeForwardedUp('S') == 42);
  assert(tracker.empty());
  assert(!tracker.ConsumeForwardedUp('S'));
  // Quick second press-release cycle works identically:
  tracker.RecordForwardedDown('S', 42);
  assert(tracker.ConsumeForwardedUp('S') == 42);
  // Focus loss / detach clears any lingering down state:
  tracker.RecordForwardedDown('K', 37);
  tracker.Clear();
  assert(tracker.empty() && !tracker.ConsumeForwardedUp('K'));
  // Capacity overflow retains most recent keys cleanly without OOB:
  for (uint32_t k = 'A'; k < 'A' + 12; ++k) {
    tracker.RecordForwardedDown(k, 37);
  }
  assert(tracker.ConsumeForwardedUp('L'));
  assert(!tracker.ConsumeForwardedUp('A'));
}

void TestFaviconHostKeyAndHashParity() {
  using zan::ComputeFaviconHash64Hex;
  using zan::NormalizeFaviconHostKey;

  // Parity with ui/packages/proto/favicon.pion::favicon_host_key:
  assert(NormalizeFaviconHostKey("https://www.bilibili.com/video/BV1xx/") == "bilibili.com");
  assert(NormalizeFaviconHostKey("HTTPS://WWW.GitHub.COM:443/AFK-surf/zan?q=1#top") == "github.com");
  assert(NormalizeFaviconHostKey("https://user:pass@accounts.google.com./signin") == "accounts.google.com");
  assert(NormalizeFaviconHostKey("http://[::1]:8080/test") == "[::1]:8080");
  assert(NormalizeFaviconHostKey("https://www./") == "www");
  assert(NormalizeFaviconHostKey("https://www.a/path") == "a");
  assert(NormalizeFaviconHostKey("https://www.www.example.com/") == "www.example.com");
  assert(NormalizeFaviconHostKey("chrome://settings/") == "chrome:settings");
  assert(NormalizeFaviconHostKey("chrome://newtab/") == "");
  assert(NormalizeFaviconHostKey("chrome-extension://AEBLFDK/app.html") == "chrome-extension:aeblfdk");
  assert(NormalizeFaviconHostKey("about:blank") == "");
  assert(NormalizeFaviconHostKey("file:///tmp/index.html") == "");
  assert(NormalizeFaviconHostKey("   ") == "");

  // Scoped wire/cache keys isolate profiles and OTR windows cleanly:
  assert(zan::MakeScopedFaviconKey("p:Default", "www.example.com") ==
         std::string("p:Default\x1f" "www.example.com"));
  assert(zan::MakeScopedFaviconKey("otr:win-1", "bilibili.com") ==
         std::string("otr:win-1\x1f" "bilibili.com"));
  assert(zan::MakeScopedFaviconKey("", "bilibili.com") == "bilibili.com");
  assert(zan::MakeScopedFaviconKey("p:Default", "").empty());

  // Exact FNV-1a 64-bit parity with ui/packages/proto/favicon.pion::favicon_hash:
  const std::array<uint8_t, 0> empty{};
  assert(ComputeFaviconHash64Hex(empty) == "cbf29ce484222325");
  const std::array<uint8_t, 8> png_sig = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  assert(ComputeFaviconHash64Hex(png_sig) == "5a727b3689d1f7ac");

  // Exact 515-step FIFO lockstep with Pion FAV_MAX_ENTRIES (512):
  // Insert site0..512 (evicts site0), re-sync site1 with updated hash (must NOT
  // move site1 to the back of FIFO), insert site513 -> site1 MUST be evicted so
  // re-activating site1 pushes again (instead of being falsely considered hit).
  zan::FaviconFifoMap fifo;
  for (int i = 0; i <= 512; ++i) {
    const std::string k = zan::MakeScopedFaviconKey("p:Default", "site" + std::to_string(i) + ".example");
    assert(fifo.RecordAndShouldPush(k, "h" + std::to_string(i), true));
  }
  assert(fifo.size() == zan::kMaxFaviconCacheEntries);
  const std::string k0 = zan::MakeScopedFaviconKey("p:Default", "site0.example");
  const std::string k1 = zan::MakeScopedFaviconKey("p:Default", "site1.example");
  const std::string k513 = zan::MakeScopedFaviconKey("p:Default", "site513.example");
  assert(!fifo.Contains(k0));
  assert(fifo.Contains(k1));
  // Updating site1 preserves its original FIFO position (next in line after site0):
  assert(!fifo.RecordAndShouldPush(k1, "h1", true));  // identical hash deduped
  assert(!fifo.RecordAndShouldPush(k1, "h1-stale-history", false));  // no-overwrite blocked
  assert(fifo.RecordAndShouldPush(k1, "h1-updated", true));  // live overwrite allowed
  assert(fifo.RecordAndShouldPush(k513, "h513", true));
  assert(!fifo.Contains(k1));  // evicted in lockstep with Pion FIFO!
  assert(fifo.RecordAndShouldPush(k1, "h1-updated", true));  // re-activation re-pushes once!
  // Scope erasure drops only matching scope entries:
  const std::string kotr = zan::MakeScopedFaviconKey("otr:win-1", "site1.example");
  assert(fifo.RecordAndShouldPush(kotr, "hotr", true));
  fifo.ErasePrefix("otr:win-1\x1f");
  assert(!fifo.Contains(kotr));
  assert(fifo.Contains(k1));
}

void TestOmniboxPolicyClassificationAndStaleGuard() {
  using zan::ClassifyOmniboxMatchType;
  using zan::FormatOmniboxRowTitleAndSubtitle;
  using zan::ShouldAcceptOmniboxResult;
  using zan::ZanOmniMatchCategoryName;
  using zan::ZanOmniMatchKind;

  assert(ClassifyOmniboxMatchType(zan::kM159MatchCalculator, false, true) == ZanOmniMatchKind::kCalc);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchBookmarkTitle, false, true) == ZanOmniMatchKind::kBookmark);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchHistoryUrl, false, true) == ZanOmniMatchKind::kHistory);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchUrlWhatYouTyped, false, true) == ZanOmniMatchKind::kDirectUrl);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchSearchWhatYouTyped, true, true) == ZanOmniMatchKind::kSearch);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchSearchSuggest, true, true) == ZanOmniMatchKind::kSearchSuggest);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchOpenTab, false, true) == ZanOmniMatchKind::kSkip);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchNullResultMessage, false, true) == ZanOmniMatchKind::kSkip);
  assert(ClassifyOmniboxMatchType(zan::kM159MatchHistoryUrl, false, false) == ZanOmniMatchKind::kSkip);

  assert(ZanOmniMatchCategoryName(ZanOmniMatchKind::kBookmark) == "bookmark");
  assert(ZanOmniMatchCategoryName(ZanOmniMatchKind::kHistory) == "history");
  assert(ZanOmniMatchCategoryName(ZanOmniMatchKind::kSearchSuggest) == "searchSuggest");

  auto [ht, hs] = FormatOmniboxRowTitleAndSubtitle(
      ZanOmniMatchKind::kHistory, "github.com/AFK-surf/zan", "Zan Browser", "https://github.com/AFK-surf/zan");
  assert(ht == "Zan Browser" && hs == "https://github.com/AFK-surf/zan");
  auto [st, ss] = FormatOmniboxRowTitleAndSubtitle(
      ZanOmniMatchKind::kSearchSuggest, "rust async", "Google Search", "https://www.google.com/search?q=rust+async");
  assert(st == "rust async" && ss == "Google Search");
  auto [ct, cs] = FormatOmniboxRowTitleAndSubtitle(
      ZanOmniMatchKind::kCalc, "2 + 2", "= 4", "https://www.google.com/search?q=2+%2B+2");
  assert(ct == "= 4" && cs == "2 + 2");

  // Cross-Profile and stale-seq rejection:
  assert(ShouldAcceptOmniboxResult("Default", "Default", 5, 5));
  assert(!ShouldAcceptOmniboxResult("Default", "Default", 5, 4));
  assert(!ShouldAcceptOmniboxResult("Profile 2", "Default", 5, 5));
  assert(!ShouldAcceptOmniboxResult("Default", "Default", 0, 0));
}

void TestExtensionsPolicyOrderingBudgetAndAnchor() {
  using zan::CanToggleExtensionPin;
  using zan::ClampExtensionAnchorRectInBounds;
  using zan::ExtensionActionMeta;
  using zan::FormatExtensionIconKey;
  using zan::FormatWindowExtensionIconKey;
  using zan::OrderExtensionActions;

  assert(FormatExtensionIconKey("aeblfdkhhhdcdjpifhhbdiojplfjncoa") ==
         "ext:aeblfdkhhhdcdjpifhhbdiojplfjncoa");
  assert(FormatWindowExtensionIconKey("win-1", "ext-1p") == "ext:win-1:ext-1p");
  assert(FormatWindowExtensionIconKey("win-2", "ext-1p") == "ext:win-2:ext-1p");
  assert(FormatWindowExtensionIconKey("", "ext-1p") == "ext:ext-1p");
  assert(CanToggleExtensionPin(/*is_otr=*/false, /*is_force_pinned=*/false));
  assert(!CanToggleExtensionPin(/*is_otr=*/true, /*is_force_pinned=*/false));
  assert(!CanToggleExtensionPin(/*is_otr=*/false, /*is_force_pinned=*/true));

  std::vector<ExtensionActionMeta> raw = {
      {"ext-z", "Zeta", "Zeta", "", false, true, true, true},
      {"ext-1p", "1Password", "1Password – Locked", "!", false, true, true, true},
      {"ext-a", "Alpha", "Alpha", "", false, true, true, false},
      {"ext-b", "bitwarden", "Bitwarden", "2", false, true, true, true},
  };
  auto ordered = OrderExtensionActions(raw, {"ext-1p", "missing-id", "ext-1p", "ext-b"});
  assert(ordered.size() == 4);
  assert(ordered[0].id == "ext-1p" && ordered[0].pinned);
  assert(ordered[1].id == "ext-b" && ordered[1].pinned);
  assert(ordered[2].id == "ext-a" && !ordered[2].pinned);
  assert(ordered[3].id == "ext-z" && !ordered[3].pinned);

  // Work-area bounds clamping (popupV1 anchors outside narrow/right sidebars):
  // 1) Narrow left sidebar (host_w=120, window 1400x900, min_x=-8): x=210 stays 210 (not 92).
  auto narrow_left = ClampExtensionAnchorRectInBounds(-8, 0, 1400, 900, 120, 210, 52, 28, 28);
  assert(narrow_left.x == 210 && narrow_left.y == 52 &&
         narrow_left.w == 28 && narrow_left.h == 28);
  // 2) Right sidebar (host_w=180, window 1400x900, min_x=-1220): negative x=-140 stays -140 (not 0).
  auto right_bar = ClampExtensionAnchorRectInBounds(-1220, 0, 1400, 900, 180, -140, 64, 28, 28);
  assert(right_bar.x == -140 && right_bar.y == 64 &&
         right_bar.w == 28 && right_bar.h == 28);
  // 3) Clamps to browser window left/right/top/bottom edges when out of bounds.
  auto out_left_top = ClampExtensionAnchorRectInBounds(-1220, -12, 1400, 900, 180, -1500, -80, 28, 28);
  assert(out_left_top.x == -1220 && out_left_top.y == -12 &&
         out_left_top.w == 28 && out_left_top.h == 28);
  auto out_right_bot = ClampExtensionAnchorRectInBounds(-1220, -12, 1400, 900, 180, 500, 2000, 28, 28);
  assert(out_right_bot.x == 152 && out_right_bot.y == 860 &&
         out_right_bot.w == 28 && out_right_bot.h == 28);
  // 4) Ultra-narrow area_w/area_h < 16 does not trigger std::clamp UB.
  auto tiny_area = ClampExtensionAnchorRectInBounds(-4, -2, 8, 10, 8, 50, 50, 28, 28);
  assert(tiny_area.x == -4 && tiny_area.y == -2 &&
         tiny_area.w == 16 && tiny_area.h == 16);
  // 4b) Oversized w > area_w / h > area_h clamps to area_w x area_h at (min_x, min_y).
  auto huge_anchor = ClampExtensionAnchorRectInBounds(-8, -12, 1400, 900, 120, 300, 200, 2000, 1500);
  assert(huge_anchor.x == -8 && huge_anchor.y == -12 &&
         huge_anchor.w == 1400 && huge_anchor.h == 900);
  // 4c) Small positive w/h in [1, 15] DIP clamps up to 16x16.
  auto small_anchor = ClampExtensionAnchorRectInBounds(-8, 0, 1400, 900, 120, 210, 52, 1, 15);
  assert(small_anchor.x == 210 && small_anchor.y == 52 &&
         small_anchor.w == 16 && small_anchor.h == 16);
  auto small_anchor2 = ClampExtensionAnchorRectInBounds(-8, 0, 1400, 900, 120, 210, 52, 12, 4);
  assert(small_anchor2.x == 210 && small_anchor2.y == 52 &&
         small_anchor2.w == 16 && small_anchor2.h == 16);
  // 5) Fallback when w <= 0 || h <= 0 stays at sidebar top-trailing using fallback_host_w.
  auto fb_narrow = ClampExtensionAnchorRectInBounds(-8, 0, 1400, 900, 120, 0, 0, 0, 28);
  assert(fb_narrow.x == 84 && fb_narrow.y == 8 && fb_narrow.w == 28 && fb_narrow.h == 28);
  auto fb_tiny = ClampExtensionAnchorRectInBounds(-8, 0, 1400, 900, 24, 10, 10, 28, 0);
  assert(fb_tiny.x == 0 && fb_tiny.y == 8 && fb_tiny.w == 28 && fb_tiny.h == 28);

  // Extension popups use the Zan floating rim: 12pt corners, elevation-16
  // shadow and an explicit 1px theme stroke (MD elevation drops it otherwise).
  constexpr zan::ExtensionPopupStyle popup_style = zan::GetExtensionPopupStyle();
  static_assert(popup_style.corner_radius_dip == 12);
  static_assert(popup_style.shadow_elevation == 16);
  static_assert(popup_style.draw_border_stroke);
  assert(zan::GetExtensionPopupStyle().corner_radius_dip == 12);
}

void TestUpdaterPolicyPathResolutionAndDeltaSavings() {
  // Go zan-updater wire vocabulary (underscores) maps cleanly to UI states:
  assert(zan::NormalizeUpdateState("ready") == "ready");
  assert(zan::NormalizeUpdateState("staged_app") == "ready");
  assert(zan::NormalizeUpdateState("staged_shell") == "ready");
  assert(zan::NormalizeUpdateState("up-to-date") == "up-to-date");
  assert(zan::NormalizeUpdateState("up_to_date") == "up-to-date");
  assert(zan::NormalizeUpdateState("manifest_expired") == "error");
  assert(zan::NormalizeUpdateState("permission_required") == "error");
  assert(zan::NormalizeUpdateState("readonly_install") == "error");
  assert(zan::NormalizeUpdateState("unsupported") == "unsupported");
  assert(zan::NormalizeUpdateState("bogus") == "idle");
  assert(zan::NormalizeUpdateLayer("delta") == "delta");
  assert(zan::NormalizeUpdateLayer("shell") == "shell");
  assert(zan::NormalizeUpdateLayer("full") == "full");
  assert(zan::NormalizeUpdateLayer("other").empty());

  // SemVer 2.0.0 numeric prerelease ordering (including >64-bit / 15-digit identifiers):
  assert(zan::CompareSemverSimple("0.3.4-preview.10", "0.3.4-preview.2") > 0);
  assert(zan::CompareSemverSimple("0.3.4-preview.100000000000000", "0.3.4-preview.99999999999999") > 0);
  assert(zan::CompareSemverSimple("0.3.4-preview.4", "0.3.4") < 0);
  assert(zan::CompareSemverSimple("0.3.5", "0.3.4") > 0);
  assert(zan::CompareSemverSimple("0.3.5", "0.3.5") == 0);

  assert(zan::ComputeUpdateSavingsPercent(12'000'000, 180'000'000) == 93);
  assert(zan::ComputeUpdateSavingsPercent(0, 180'000'000) == 0);
  assert(zan::ComputeUpdateSavingsPercent(180'000'000, 180'000'000) == 0);
  assert(zan::ComputeUpdateSavingsPercent(200'000'000, 180'000'000) == 0);

  // macOS staged app requires valid StagedAppTarget (pending.json + staged bundle);
  // valid pending.json survives subsequent manifest_expired check errors while
  // preserving the error message in Settings.
  zan::UpdateStatusInfo staged;
  staged.state = "ready";
  staged.current_version = "0.3.4";
  staged.available_version = "0.3.5";
  staged.layer = "delta";
  staged.downloaded_bytes = 12'000'000;
  staged.full_archive_bytes = 180'000'000;
  zan::StagedAppTarget mac_pending{true, "0.3.5", "delta", 12'000'000, 180'000'000};
  zan::StagedAppTarget no_staged{};
  const auto mac_ready = zan::ReconcileUpdateStatus("0.3.4", staged, mac_pending, /*is_macos=*/true);
  assert(mac_ready.state == "ready" && mac_ready.current_version == "0.3.4");
  const auto mac_pending_gone = zan::ReconcileUpdateStatus("0.3.4", staged, no_staged, /*is_macos=*/true);
  assert(mac_pending_gone.state == "up-to-date" && mac_pending_gone.available_version.empty());
  const auto mac_upgraded = zan::ReconcileUpdateStatus("0.3.5", staged, no_staged, /*is_macos=*/true);
  assert(mac_upgraded.state == "up-to-date" && mac_upgraded.current_version == "0.3.5");
  assert(mac_upgraded.available_version.empty() && mac_upgraded.layer.empty());

  // Subsequent background check error (source="") MUST NOT hide a verified staged update
  // and must NOT leak offline check error text into ready.message; only relaunch errors
  // (source="relaunch") persist their message alongside ready.
  zan::UpdateStatusInfo check_err;
  check_err.state = "error";
  check_err.current_version = "0.3.4";
  check_err.message = "manifest expired";
  const auto mac_err_with_pending = zan::ReconcileUpdateStatus("0.3.4", check_err, mac_pending, /*is_macos=*/true);
  assert(mac_err_with_pending.state == "ready" && mac_err_with_pending.available_version == "0.3.5");
  assert(mac_err_with_pending.message.empty() && mac_err_with_pending.source.empty());

  zan::UpdateStatusInfo relaunch_err = check_err;
  relaunch_err.source = "relaunch";
  relaunch_err.message = "Another Zan window is still open.";
  const auto mac_relaunch_err_with_pending = zan::ReconcileUpdateStatus("0.3.4", relaunch_err, mac_pending, /*is_macos=*/true);
  assert(mac_relaunch_err_with_pending.state == "ready" && mac_relaunch_err_with_pending.available_version == "0.3.5");
  assert(mac_relaunch_err_with_pending.message == "Another Zan window is still open." && mac_relaunch_err_with_pending.source == "relaunch");

  // Once the user manually reinstalls/repairs to the failed target version (or newer),
  // stale relaunch errors for <= bundle_version clear to up-to-date; newer targets remain error.
  zan::UpdateStatusInfo stale_relaunch_eq;
  stale_relaunch_eq.state = "error";
  stale_relaunch_eq.source = "relaunch";
  stale_relaunch_eq.available_version = "0.5.17";
  stale_relaunch_eq.message = "Permission denied updating Zan.app.";
  const auto cleared_eq = zan::ReconcileUpdateStatus("0.5.17", stale_relaunch_eq, no_staged, /*is_macos=*/true);
  assert(cleared_eq.state == "up-to-date" && cleared_eq.available_version.empty() &&
         cleared_eq.message.empty() && cleared_eq.source.empty());
  zan::UpdateStatusInfo stale_relaunch_old = stale_relaunch_eq;
  stale_relaunch_old.available_version = "0.5.16";
  const auto cleared_old = zan::ReconcileUpdateStatus("0.5.17", stale_relaunch_old, no_staged, /*is_macos=*/true);
  assert(cleared_old.state == "up-to-date" && cleared_old.available_version.empty() &&
         cleared_old.message.empty() && cleared_old.source.empty());
  zan::UpdateStatusInfo active_relaunch_new = stale_relaunch_eq;
  active_relaunch_new.available_version = "0.5.18";
  const auto kept_new = zan::ReconcileUpdateStatus("0.5.17", active_relaunch_new, no_staged, /*is_macos=*/true);
  assert(kept_new.state == "error" && kept_new.available_version == "0.5.18" &&
         kept_new.message == "Permission denied updating Zan.app." && kept_new.source == "relaunch");

  // Windows installed mode requires a verified current.json + app-<ver>/chrome.exe
  // target (`win_promoted.valid == true`); missing target drops stale `ready`.
  zan::StagedAppTarget win_promoted{true, "0.3.5", "", 0, 0};
  const auto win_delta_ready = zan::ReconcileUpdateStatus("0.3.4", staged, win_promoted, /*is_macos=*/false);
  assert(win_delta_ready.state == "ready" && win_delta_ready.available_version == "0.3.5" && win_delta_ready.layer == "delta");
  zan::UpdateStatusInfo win_full = staged;
  win_full.layer = "full";
  const auto win_full_ready = zan::ReconcileUpdateStatus("0.3.4", win_full, win_promoted, /*is_macos=*/false);
  assert(win_full_ready.state == "ready" && win_full_ready.available_version == "0.3.5" && win_full_ready.layer == "full");
  const auto win_missing_exe = zan::ReconcileUpdateStatus("0.3.4", staged, no_staged, /*is_macos=*/false);
  assert(win_missing_exe.state == "up-to-date" && win_missing_exe.available_version.empty());
  const auto win_upgraded = zan::ReconcileUpdateStatus("0.3.5", staged, win_promoted, /*is_macos=*/false);
  assert(win_upgraded.state == "up-to-date" && win_upgraded.current_version == "0.3.5" && win_upgraded.available_version.empty());

  // Retired WebUI Layer A shell records MUST NOT promote current_version above
  // the running native GPU bundle_version or claim an unbootable shell restart:
  zan::UpdateStatusInfo shell_staged = staged;
  shell_staged.layer = "shell";
  const auto shell_ignored = zan::ReconcileUpdateStatus("0.3.4", shell_staged, no_staged, /*is_macos=*/true);
  assert(shell_ignored.state == "up-to-date" && shell_ignored.current_version == "0.3.4" && shell_ignored.available_version.empty());
  zan::UpdateStatusInfo stale_shell;
  stale_shell.state = "up-to-date";
  stale_shell.current_version = "0.3.5";
  stale_shell.layer = "shell";
  const auto bundle_authoritative = zan::ReconcileUpdateStatus("0.3.4", stale_shell, no_staged, /*is_macos=*/true);
  assert(bundle_authoritative.state == "up-to-date" && bundle_authoritative.current_version == "0.3.4");

  const auto mac = zan::ResolveUpdaterPaths("/Applications/Zan.app/Contents/MacOS", true);
  assert(mac.updater_exe == "/Applications/Zan.app/Contents/MacOS/zan-updater");
  assert(mac.bundle_dir == "/Applications/Zan.app");
  assert(mac.install_root == "/Applications/Zan.app");
  assert(mac.version_file == "/Applications/Zan.app/Contents/Resources/zan-version.json");
  assert(mac.relaunch_target == "/Applications/Zan.app");

  assert(zan::MacPendingMatchesInstallRoot("/Applications/Zan.app", "/Applications/Zan.app"));
  assert(zan::MacPendingMatchesInstallRoot("/Applications/Zan.app/", "/Applications/Zan.app"));
  assert(zan::MacPendingMatchesInstallRoot("/Applications/Zan.app", "/Applications/Zan.app///"));
  assert(!zan::MacPendingMatchesInstallRoot("/Users/lin/Applications/Zan.app", "/Applications/Zan.app"));
  assert(!zan::MacPendingMatchesInstallRoot("", "/Applications/Zan.app"));
  assert(!zan::MacPendingMatchesInstallRoot("/Applications/Zan.app", ""));
  assert(!zan::MacPendingMatchesInstallRoot("", ""));

  const auto win = zan::ResolveUpdaterPaths("C:\\Users\\user\\AppData\\Local\\Programs\\Zan\\app-0.3.4", false);
  assert(win.updater_exe == "C:\\Users\\user\\AppData\\Local\\Programs\\Zan\\app-0.3.4\\zan-updater.exe");
  assert(win.bundle_dir == "C:\\Users\\user\\AppData\\Local\\Programs\\Zan\\app-0.3.4");
  assert(win.install_root == "C:\\Users\\user\\AppData\\Local\\Programs\\Zan");
  assert(win.version_file == "C:\\Users\\user\\AppData\\Local\\Programs\\Zan\\app-0.3.4\\zan-version.json");
  assert(win.relaunch_target == "C:\\Users\\user\\AppData\\Local\\Programs\\Zan\\ZanLauncher.exe");

  // Portable Windows flat package root resolves sibling ZanLauncher.exe:
  const auto portable = zan::ResolveUpdaterPaths("C:\\Zan-Portable", false);
  assert(portable.relaunch_target == "C:\\Zan-Portable\\ZanLauncher.exe");
  assert(portable.install_root == "C:\\Zan-Portable");
  assert(!portable.is_machine_install);

  // Confirmed PF64 machine install selects protected root zan-updater.exe & ZanLauncher.exe:
  const auto pf64 = zan::ResolveUpdaterPaths(
      "C:\\Program Files\\Zan\\Application", false, "C:\\Program Files\\Zan");
  assert(pf64.is_machine_install);
  assert(pf64.updater_exe == "C:\\Program Files\\Zan\\zan-updater.exe");
  assert(pf64.bundle_dir == "C:\\Program Files\\Zan\\Application");
  assert(pf64.install_root == "C:\\Program Files\\Zan");
  assert(pf64.version_file == "C:\\Program Files\\Zan\\Application\\zan-version.json");
  assert(pf64.relaunch_target == "C:\\Program Files\\Zan\\ZanLauncher.exe");

  assert(zan::HasMachineLayoutMarker("zan=0.5.12\r\nlayout=machine-versioned-v2\r\n"));
  assert(!zan::HasMachineLayoutMarker("layout=machine-versioned-v2-fake"));
  auto v2 = zan::ResolveUpdaterPaths("C:\\Program Files\\Zan\\app-0.5.12", false, "C:\\Program Files\\Zan");
  assert(v2.is_machine_install);
  assert(v2.updater_exe == "C:\\Program Files\\Zan\\zan-updater.exe");
  assert(v2.relaunch_target == "C:\\Program Files\\Zan\\ZanLauncher.exe");
  assert(zan::IsNewerMachineApp("0.5.11", "0.5.12", "app-0.5.12"));
  assert(zan::IsNewerMachineApp("0.5.14", "0.5.15", "Application"));
  assert(zan::IsNewerMachineApp("0.5.14", "0.5.15", "application"));
  assert(!zan::IsNewerMachineApp("0.5.15", "0.5.15", "Application"));
  assert(!zan::IsNewerMachineApp("0.5.15", "0.5.14", "Application"));
  assert(!zan::IsNewerMachineApp("0.5.12", "0.5.12", "app-0.5.12"));
  assert(!zan::IsNewerMachineApp("0.5.11", "0.5.12", "app-0.5.13"));
  assert(!zan::IsNewerMachineApp("0.5.11", "0.5.12", "app-../bad"));
  assert(!zan::IsNewerMachineApp("0.5.11", "xyz", "app-xyz"));
  assert(!zan::IsNewerMachineApp("0.5.11", "xyz", "Application"));
  assert(!zan::IsNewerMachineApp("0.5.11", "1.2.3.4", "app-1.2.3.4"));
  assert(!zan::IsNewerMachineApp("0.5.11", "1.2.3.4", "Application"));
  // Last recognized layout= line wins (v1 followed by v2 -> v2, not v1).
  const auto v1_then_v2 = zan::ParseMachineInstalledMarker(
      "layout=machine-application-v1\r\nlayout=machine-versioned-v2\r\nzan=0.5.15\r\n");
  assert(v1_then_v2.layout == zan::MachineInstallLayout::kVersionedV2 &&
         v1_then_v2.version == "0.5.15");
  // SelectMachineStagedTarget prioritizes valid pending.json over committed Application,
  // enforces completeness, ignores leftover current.json in v1, and avoids cross-version metadata bleed.
  {
    const auto v1_marker = zan::ParseMachineInstalledMarker(
        "zan=0.5.15\r\nlayout=machine-application-v1\r\n");
    zan::StagedAppTarget pend16{true, "0.5.16", "installer", 123, 456, false};
    const auto picked_pending = zan::SelectMachineStagedTarget(
        "0.5.14", pend16, false, v1_marker, "0.5.15", true, "", "", false);
    assert(picked_pending.valid && picked_pending.version == "0.5.16" &&
           picked_pending.method == "installer" && picked_pending.downloaded_bytes == 123);

    zan::StagedAppTarget no_pend{};
    const auto incomplete = zan::SelectMachineStagedTarget(
        "0.5.14", no_pend, false, v1_marker, "0.5.15", false, "", "", false);
    assert(!incomplete.valid);
    zan::UpdateStatusInfo err_status;
    err_status.state = "error";
    err_status.message = "Incomplete machine installation.";
    const auto stays_err = zan::ReconcileUpdateStatus("0.5.14", err_status, incomplete, false);
    assert(stays_err.state == "error");

    const auto v2_not_app = zan::SelectMachineStagedTarget(
        "0.5.14", no_pend, false, v1_then_v2, "0.5.15", true, "", "", false);
    assert(!v2_not_app.valid);

    const auto v1_16 = zan::ParseMachineInstalledMarker(
        "zan=0.5.16\r\nlayout=machine-application-v1\r\n");
    const auto ignores_current = zan::SelectMachineStagedTarget(
        "0.5.14", no_pend, false, v1_16, "0.5.16", true, "0.5.15", "app-0.5.15", true);
    assert(ignores_current.valid && ignores_current.version == "0.5.16");

    const auto committed15 = zan::SelectMachineStagedTarget(
        "0.5.14", no_pend, false, v1_marker, "0.5.15", true, "", "", false);
    assert(committed15.valid && committed15.version == "0.5.15");
    zan::UpdateStatusInfo stale16;
    stale16.state = "ready";
    stale16.available_version = "0.5.16";
    stale16.layer = "delta";
    stale16.downloaded_bytes = 123;
    stale16.full_archive_bytes = 456;
    stale16.total_bytes = 34567;
    const auto no_bleed = zan::ReconcileUpdateStatus("0.5.14", stale16, committed15, false);
    assert(no_bleed.state == "ready" && no_bleed.available_version == "0.5.15" &&
           no_bleed.layer.empty() && no_bleed.downloaded_bytes == 0 &&
           no_bleed.full_archive_bytes == 0 && no_bleed.total_bytes == 0);

    // In-flight download/install of a newer release (0.5.16) must not be
    // masked by a lower committed Application (0.5.15) while check_running=true.
    zan::UpdateStatusInfo dl16;
    dl16.state = "downloading";
    dl16.available_version = "0.5.16";
    dl16.layer = "delta";
    dl16.downloaded_bytes = 456;
    dl16.total_bytes = 34567;
    const auto keep_dl = zan::ReconcileUpdateStatus("0.5.14", dl16, committed15, false, /*check_running=*/true);
    assert(keep_dl.state == "downloading" && keep_dl.available_version == "0.5.16" &&
           keep_dl.layer == "delta" && keep_dl.downloaded_bytes == 456 &&
           keep_dl.total_bytes == 34567);
    const auto settled_dl = zan::ReconcileUpdateStatus("0.5.14", dl16, committed15, false, /*check_running=*/false);
    assert(settled_dl.state == "ready" && settled_dl.available_version == "0.5.15" &&
           settled_dl.layer.empty() && settled_dl.downloaded_bytes == 0 &&
           settled_dl.full_archive_bytes == 0 && settled_dl.total_bytes == 0);
    zan::UpdateStatusInfo err16 = dl16;
    err16.state = "error";
    err16.message = "network error";
    const auto fallback_err = zan::ReconcileUpdateStatus("0.5.14", err16, committed15, false, /*check_running=*/true);
    assert(fallback_err.state == "ready" && fallback_err.available_version == "0.5.15" &&
           fallback_err.layer.empty() && fallback_err.downloaded_bytes == 0 &&
           fallback_err.full_archive_bytes == 0 && fallback_err.total_bytes == 0 &&
           fallback_err.message.empty() && fallback_err.source.empty());
  }
  // Portable directory also named "Application" outside PF64 keeps in-bundle updater:
  const auto portable_app = zan::ResolveUpdaterPaths(
      "D:\\Portable\\Zan\\Application", false, "C:\\Program Files\\Zan");
  assert(!portable_app.is_machine_install);
  assert(portable_app.updater_exe == "D:\\Portable\\Zan\\Application\\zan-updater.exe");
  assert(portable_app.install_root == "D:\\Portable\\Zan\\Application");

  // PF64 staged installer pending.json (method="installer") reconciles to ready/full:
  zan::UpdateStatusInfo pf64_status;
  pf64_status.state = zan::NormalizeUpdateState("staged_app");
  pf64_status.current_version = "0.4.6";
  pf64_status.available_version = "0.4.7";
  pf64_status.layer = zan::NormalizeUpdateLayer("full");
  zan::StagedAppTarget pf64_staged;
  pf64_staged.valid = true;
  pf64_staged.version = "0.4.7";
  pf64_staged.method = "installer";
  pf64_staged.downloaded_bytes = 95000000;
  pf64_staged.full_archive_bytes = 95000000;
  const auto pf64_ready = zan::ReconcileUpdateStatus("0.4.6", pf64_status, pf64_staged, /*is_macos=*/false);
  assert(pf64_ready.state == "ready");
  assert(pf64_ready.current_version == "0.4.6");
  assert(pf64_ready.available_version == "0.4.7");
  assert(pf64_ready.layer == "full");
}

void TestCopyUrlToastPolicy() {
  // 1. URL filtering rejects blank / New Tab so clipboard is never clobbered.
  assert(!zan::ShouldCopyTabUrl(""));
  assert(!zan::ShouldCopyTabUrl("about:blank"));
  assert(!zan::ShouldCopyTabUrl("chrome://newtab/"));
  assert(!zan::ShouldCopyTabUrl("chrome://newtab"));
  assert(zan::ShouldCopyTabUrl("https://example.com/post/123"));
  assert(zan::ShouldCopyTabUrl("http://localhost:3000/app"));
  assert(zan::ShouldCopyTabUrl("chrome://settings"));

  // 2. WCAG AA (>= 4.5:1) contrast guaranteed across fallback, light, dark, and
  //    adversarial mid-luminance Space colors (both fill and badge composite).
  const std::optional<uint32_t> palettes[] = {
      std::nullopt,
      0xFF000000u,
      0xFFFFFFFFu,
      0xFFE87A14u,
      0xFF7D7568u,
      0xFF767676u,
      0xFF3A7BD5u,
      0xFF2EA043u,
      0xFFD946EFu,
      0xFFF5C542u,
      0xFFF03004u,
      0x00FFFFFFu,
  };
  for (const auto& color : palettes) {
    const auto tc = zan::ComputeToastColors(color);
    assert(((tc.fill_argb >> 24) & 0xFFu) == 0xFFu);
    assert(tc.ink_argb == zan::kZanToastDarkInkArgb ||
           tc.ink_argb == zan::kZanToastLightInkArgb);
    assert(zan::ToastContrastRatio(tc.fill_argb, tc.ink_argb) >= 4.5);
    assert(zan::ArgbToRgba(0xFFE87A14u) == 0xE87A14FFu);
    assert(zan::ArgbToRgba(0x26FFFFFFu) == 0xFFFFFF26u);
  }
  assert(zan::EstimateToastPillWidthDip("Copied current URL!") >= zan::kZanToastMinWidthDip);
  assert(zan::EstimateToastPillWidthDip("Copied current URL!") <= zan::kZanToastMaxWidthDip);

  // 3. LTR top-right & RTL top-left positioning with top inset and strict small-window clamps.
  assert(zan::kZanToastHeightDip == 44);
  assert(zan::kZanToastCornerRadiusDip == 14);
  assert(zan::kZanToastShadowPadDip == 28);
  assert(zan::kZanToastMarginTrailingDip == 28);
  assert(zan::kZanToastMarginTopDip == 28);
  const auto ltr = zan::ComputeToastBoundsInScreen(100, 50, 1280, 800, 210, 0, false);
  assert(ltr.pill_w == 210 && ltr.pill_h == zan::kZanToastHeightDip);
  assert(ltr.widget_x + ltr.pill_x == 100 + 1280 - zan::kZanToastMarginTrailingDip - 210);
  assert(ltr.widget_y + ltr.pill_y == 50 + zan::kZanToastMarginTopDip);
  assert(ltr.widget_w == 210 + 2 * zan::kZanToastShadowPadDip);
  assert(ltr.widget_h == zan::kZanToastHeightDip + 2 * zan::kZanToastShadowPadDip);

  const auto rtl = zan::ComputeToastBoundsInScreen(100, 50, 1280, 800, 210, 32, true);
  assert(rtl.widget_x + rtl.pill_x == 100 + zan::kZanToastMarginTrailingDip);
  assert(rtl.widget_y + rtl.pill_y == 50 + 32 + zan::kZanToastMarginTopDip);

  // Adversarial tiny/narrow/short anchors on negative coordinates: BOTH outer widget
  // and inner pill MUST stay strictly inside [anchor_x, anchor_x+w] x [anchor_y, anchor_y+h].
  for (bool is_rtl : {false, true}) {
    for (auto [w, h] : std::initializer_list<std::pair<int, int>>{
             {10, 10}, {1, 1}, {180, 30}, {240, 52}, {1280, 800}}) {
      const auto b = zan::ComputeToastBoundsInScreen(-100, -50, w, h, 210, 40, is_rtl);
      assert(b.widget_w > 0 && b.widget_h > 0);
      assert(b.pill_w > 0 && b.pill_h > 0);
      assert(b.widget_x >= -100 && b.widget_x + b.widget_w <= -100 + w);
      assert(b.widget_y >= -50 && b.widget_y + b.widget_h <= -50 + h);
      assert(b.pill_x >= 0 && b.pill_x + b.pill_w <= b.widget_w);
      assert(b.pill_y >= 0 && b.pill_y + b.pill_h <= b.widget_h);
    }
  }
  const auto empty = zan::ComputeToastBoundsInScreen(0, 0, 0, 800, 200, 0, false);
  assert(empty.widget_w == 0 && empty.widget_h == 0);

  // Extreme top_inset_dip values (INT_MAX / INT_MIN) must clamp cleanly without
  // signed integer overflow under UBSan.
  const auto extreme = zan::ComputeToastBoundsInScreen(
      0, 100, 800, 600, 200, std::numeric_limits<int>::max(), false);
  const int expected_widget_h =
      zan::kZanToastHeightDip + 2 * zan::kZanToastShadowPadDip;
  assert(extreme.widget_y == 700 - expected_widget_h);
  assert(extreme.widget_y + extreme.widget_h == 700);
  const auto extreme_neg = zan::ComputeToastBoundsInScreen(
      0, 100, 800, 600, 200, std::numeric_limits<int>::min(), true);
  assert(extreme_neg.widget_y ==
         100 + zan::kZanToastMarginTopDip - zan::kZanToastShadowPadDip);
}

void TestBackgroundTabToastPolicy() {
  zan::BackgroundTabToastInput ok;
  ok.is_insert = true;
  ok.inserted_count = 1;
  ok.active_tab_changed = false;
  ok.inserted_is_placeholder = false;
  ok.has_other_real_active_tab = true;
  ok.is_normal_browser = true;
  ok.is_active_window = true;
  ok.is_restoring_session = false;
  ok.initial_snapshot_pushed = true;
  ok.sidebar_collapsed = true;
  assert(zan::ShouldShowBackgroundTabToast(ok));

  // Sidebar pinned/expanded: new tab visibly slides into sidebar -> no toast.
  { auto t = ok; t.sidebar_collapsed = false; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  // Foreground tab open -> no toast.
  { auto t = ok; t.active_tab_changed = true; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  // Batch / session restore / non-insert -> no toast.
  { auto t = ok; t.is_insert = false; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  { auto t = ok; t.inserted_count = 0; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  { auto t = ok; t.inserted_count = 2; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  { auto t = ok; t.is_restoring_session = true; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  { auto t = ok; t.initial_snapshot_pushed = false; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  // Empty placeholder / first tab / non-normal / inactive window -> no toast.
  { auto t = ok; t.inserted_is_placeholder = true; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  { auto t = ok; t.has_other_real_active_tab = false; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  { auto t = ok; t.is_normal_browser = false; assert(!zan::ShouldShowBackgroundTabToast(t)); }
  { auto t = ok; t.is_active_window = false; assert(!zan::ShouldShowBackgroundTabToast(t)); }

  // Action toast duration vs plain notification toast duration (Zen: 2000ms default, 3000ms action).
  assert(zan::kZanToastDurationMs == 2000);
  assert(zan::kZanToastActionDurationMs == 3000);
  assert(zan::ToastDurationMs(/*has_action=*/false) == zan::kZanToastDurationMs);
  assert(zan::ToastDurationMs(/*has_action=*/true) == zan::kZanToastActionDurationMs);
  assert(zan::kZanToastActionDurationMs > zan::kZanToastDurationMs);

  // Width estimator accommodates "New background tab opened!" with 66 DIP base width (12+8+28+8+10).
  const int bg_w = zan::EstimateToastPillWidthDip(zan::kZanBackgroundTabToastMessage);
  assert(bg_w == 262 && bg_w >= 240 && bg_w <= zan::kZanToastMaxWidthDip);

  // Consecutive background tab opens update target; switching to or closing
  // that target dismisses the toast, while unrelated tabs do not.
  std::optional<int> tracked = 101;
  assert(!zan::ShouldDismissBackgroundTabToastOnActivate(tracked, 99));
  assert(!zan::ShouldDismissBackgroundTabToastOnRemove(tracked, 99));
  tracked = 102;  // second Ctrl/Cmd+Click refreshes target
  assert(!zan::ShouldDismissBackgroundTabToastOnActivate(tracked, 101));
  assert(zan::ShouldDismissBackgroundTabToastOnActivate(tracked, 102));
  assert(zan::ShouldDismissBackgroundTabToastOnRemove(tracked, 102));
  assert(!zan::ShouldDismissBackgroundTabToastOnActivate(std::nullopt, 102));
  assert(!zan::ShouldDismissBackgroundTabToastOnRemove(tracked, 0));
}

void TestFlyoutPresentNowPolicy() {
  using zan::DecideFlyoutPresentNow;
  using zan::FlyoutPresentNowDecisionInput;
  using zan::FlyoutPresentNowSkipReason;
  using zan::ShouldPresentFlyoutBeforeShow;

  const FlyoutPresentNowDecisionInput ok{
      .flyout_active = true,
      .using_texture_host = false,
      .host_drawn_and_non_empty = true,
      .parent_visible_and_not_iconic = true,
      .child_currently_visible = false,
      .has_surface_id = true,
      .has_present_now_fn = true,
      .in_composed = false,
      .in_present_now = false,
      .hwnd_sync_in_flight = false,
  };
  assert(DecideFlyoutPresentNow(ok) == FlyoutPresentNowSkipReason::kPresentNow);
  assert(ShouldPresentFlyoutBeforeShow(ok));

  { auto t = ok; t.flyout_active = false; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kNotFlyout && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.using_texture_host = true; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kUsingTextureHost && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.host_drawn_and_non_empty = false; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kHostNotDrawnOrEmpty && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.parent_visible_and_not_iconic = false; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kParentHiddenOrIconic && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.child_currently_visible = true; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kAlreadyVisible && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.has_surface_id = false; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kNoSurfaceId && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.has_present_now_fn = false; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kMissingPresentNowExport && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.in_composed = true; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kInComposed && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.in_present_now = true; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kReentrantPresentNow && !ShouldPresentFlyoutBeforeShow(t)); }
  { auto t = ok; t.hwnd_sync_in_flight = true; assert(DecideFlyoutPresentNow(t) == FlyoutPresentNowSkipReason::kHwndSyncInFlight && !ShouldPresentFlyoutBeforeShow(t)); }
}

void TestWinZeroVblankPopupAndFlyoutPolicy() {
  using zan::ChooseFlyoutPresentExport;
  using zan::DecideWinPopupPresentMode;
  using zan::ShouldClearFlyoutVisualAfterHide;
  using zan::WinFlyoutPresentExport;
  using zan::WinPopupPresentInput;
  using zan::WinPopupPresentMode;

  // 1. Both new symbols present + clean visual (cold fresh window or after
  //    successful clear_visual on warm hide) -> 0-VBlank without DWMWA_CLOAK.
  const WinPopupPresentInput clean_new{
      .visual_is_clean = true,
      .has_clear_visual = true,
      .has_present_now_ex = true,
      .has_present_now = true,
  };
  assert(DecideWinPopupPresentMode(clean_new) ==
         WinPopupPresentMode::kZeroVblankNoCloak);
  // Even if legacy present_now were somehow absent, clean_new still uses ex.
  {
    auto t = clean_new;
    t.has_present_now = false;
    assert(DecideWinPopupPresentMode(t) ==
           WinPopupPresentMode::kZeroVblankNoCloak);
  }

  // 2. Boundary safety: NEVER skip cloak when visual_is_clean == false
  //    (e.g. clear_visual() was never called or returned 0 on hide).
  {
    auto t = clean_new;
    t.visual_is_clean = false;
    assert(DecideWinPopupPresentMode(t) ==
           WinPopupPresentMode::kCloakWithPresentNow);
    t.has_present_now = false;
    assert(DecideWinPopupPresentMode(t) ==
           WinPopupPresentMode::kCloakWithTickFallback);
  }

  // 3. Missing either new symbol (partial or 0.4.12 legacy UI DLL) -> always
  //    fall back to DWMWA_CLOAK + present_now (or tick fallback).
  {
    auto t = clean_new;
    t.has_clear_visual = false;
    assert(DecideWinPopupPresentMode(t) ==
           WinPopupPresentMode::kCloakWithPresentNow);
  }
  {
    auto t = clean_new;
    t.has_present_now_ex = false;
    assert(DecideWinPopupPresentMode(t) ==
           WinPopupPresentMode::kCloakWithPresentNow);
  }
  {
    auto t = clean_new;
    t.has_clear_visual = false;
    t.has_present_now_ex = false;
    assert(DecideWinPopupPresentMode(t) ==
           WinPopupPresentMode::kCloakWithPresentNow);
    t.has_present_now = false;
    assert(DecideWinPopupPresentMode(t) ==
           WinPopupPresentMode::kCloakWithTickFallback);
  }

  // 4. Flyout pre-show export selection requires visual_is_clean &&
  //    has_clear_visual && has_present_now_ex for NO_DWM_FLUSH; otherwise
  //    safely falls back to legacy present_now or kNone.
  assert(ChooseFlyoutPresentExport(/*visual_is_clean=*/true,
                                   /*has_clear_visual=*/true,
                                   /*has_present_now_ex=*/true,
                                   /*has_present_now=*/true) ==
         WinFlyoutPresentExport::kPresentNowExNoDwmFlush);
  assert(ChooseFlyoutPresentExport(true, true, true, false) ==
         WinFlyoutPresentExport::kPresentNowExNoDwmFlush);
  // Uncleared visual (e.g. clear_visual returned 0, INVAR_NO_DCOMP=1, or
  // docked->flyout transition) MUST fall back to legacy present_now.
  assert(ChooseFlyoutPresentExport(false, true, true, true) ==
         WinFlyoutPresentExport::kPresentNowLegacy);
  assert(ChooseFlyoutPresentExport(false, true, true, false) ==
         WinFlyoutPresentExport::kNone);
  // Missing either new symbol falls back to legacy present_now.
  assert(ChooseFlyoutPresentExport(true, false, true, true) ==
         WinFlyoutPresentExport::kPresentNowLegacy);
  assert(ChooseFlyoutPresentExport(true, true, false, true) ==
         WinFlyoutPresentExport::kPresentNowLegacy);
  assert(ChooseFlyoutPresentExport(true, false, false, true) ==
         WinFlyoutPresentExport::kPresentNowLegacy);
  assert(ChooseFlyoutPresentExport(true, false, false, false) ==
         WinFlyoutPresentExport::kNone);

  // 5. Flyout clear_visual after hide requires re-probed post-sync state:
  //    non-texture, visible -> hidden, post-sync NOT visible / NOT drawn /
  //    NOT in_flight, outside OnComposed, FlyoutActive(), clear_visual loaded.
  const zan::FlyoutClearVisualInput clear_ok{
      .using_texture_host = false,
      .child_was_visible = true,
      .post_child_visible = false,
      .post_host_drawn_and_non_empty = false,
      .post_hwnd_sync_in_flight = false,
      .in_composed = false,
      .flyout_active = true,
      .has_clear_visual = true,
      .has_surface_id = true,
  };
  assert(ShouldClearFlyoutVisualAfterHide(clear_ok));
  { auto t = clear_ok; t.using_texture_host = true; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.child_was_visible = false; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.post_child_visible = true; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.post_host_drawn_and_non_empty = true; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.post_hwnd_sync_in_flight = true; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.in_composed = true; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.flyout_active = false; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.has_clear_visual = false; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
  { auto t = clear_ok; t.has_surface_id = false; assert(!ShouldClearFlyoutVisualAfterHide(t)); }
}

void TestFlyoutFocusKeepOpenPolicy() {
  using zan::ShouldKeepFlyoutOpenForFocusedView;
  // Focus outside region never pins flyout open.
  assert(!ShouldKeepFlyoutOpenForFocusedView(false, false, false, false));
  assert(!ShouldKeepFlyoutOpenForFocusedView(false, true, true, true));
  // Passive pointer focus left on Windows ZanInvarTextureViewWin (no active
  // text input, no transient sidebar menu) must NOT pin the hover flyout open
  // after pointer exit.
  assert(!ShouldKeepFlyoutOpenForFocusedView(true, true, false, false));
  // Active inline text editing / IME inside ZanInvarTextureViewWin DOES keep
  // the flyout open so renaming a tab/folder never collapses mid-typing.
  assert(ShouldKeepFlyoutOpenForFocusedView(true, true, true, false));
  // Open transient sidebar menu (e.g. Alt+F / F10 Zan Menu) DOES keep the
  // flyout open until dismissed.
  assert(ShouldKeepFlyoutOpenForFocusedView(true, true, false, true));
  // Other focused child views inside region (e.g. keyboard resize handle) still
  // keep the flyout open.
  assert(ShouldKeepFlyoutOpenForFocusedView(true, false, false, false));

  // Windows texture view focusability tracks drawn visibility transitions:
  // first frame arriving before SetVisible(true) leaves focus NEVER until
  // VisibilityChanged(drawn=true) resyncs to ALWAYS, and hiding returns NEVER.
  using zan::ShouldTextureViewAcceptKeyboardFocus;
  assert(!ShouldTextureViewAcceptKeyboardFocus(
      /*pointer_input_ready=*/true, /*is_drawn=*/false,
      /*has_text_input_support=*/true));
  assert(ShouldTextureViewAcceptKeyboardFocus(
      /*pointer_input_ready=*/true, /*is_drawn=*/true,
      /*has_text_input_support=*/true));
  assert(!ShouldTextureViewAcceptKeyboardFocus(
      /*pointer_input_ready=*/true, /*is_drawn=*/false,
      /*has_text_input_support=*/true));
  assert(!ShouldTextureViewAcceptKeyboardFocus(
      /*pointer_input_ready=*/false, /*is_drawn=*/true,
      /*has_text_input_support=*/true));
  assert(!ShouldTextureViewAcceptKeyboardFocus(
      /*pointer_input_ready=*/true, /*is_drawn=*/true,
      /*has_text_input_support=*/false));

  // Sidebar-owned host popup ownership (pending, presented, A->B handoff,
  // window/profile isolation, and non-popup overlays like Cmd+K/Settings).
  const zan::PopupOrigin current{"win-1", "prof-1", {1, 10}, 1};
  const zan::PopupOrigin other_win{"win-2", "prof-1", {1, 10}, 1};
  const zan::PopupOrigin other_prof{"win-1", "prof-2", {1, 10}, 1};
  zan::PopupOwner owner;
  assert(!owner.HasSidebarPopupFor(current, "win-1"));
  owner.pending_origin = current;
  owner.pending_keep_open = true;
  assert(owner.HasSidebarPopupFor(current, "win-1"));
  assert(!owner.HasSidebarPopupFor(other_win, "win-1"));
  assert(!owner.HasSidebarPopupFor(other_prof, "win-1"));
  owner = {current, "tab-menu-a", 1};
  assert(!owner.pending_origin.has_value() && !owner.pending_keep_open);
  assert(owner.HasSidebarPopupFor(current, "win-1"));
  assert(!owner.HasSidebarPopupFor(current, "win-2"));
  // A -> B handoff: close A, arm pending B, then open B.
  owner = {};
  assert(!owner.HasSidebarPopupFor(current, "win-1"));
  owner.pending_origin = current;
  owner.pending_keep_open = true;
  assert(owner.HasSidebarPopupFor(current, "win-1"));
  owner = {current, "tab-menu-b", 2};
  assert(owner.HasSidebarPopupFor(current, "win-1"));
  owner = {};
  assert(!owner.HasSidebarPopupFor(current, "win-1"));
  // Pending keep-open expiry drops flyout keep-open WITHOUT marking cancelled;
  // a subsequent CancelPending() still records cancelled_pending_id.
  owner.pending_origin = current;
  owner.pending_id = "menu-1";
  owner.pending_keep_open = true;
  owner.ExpirePendingKeepOpen();
  assert(!owner.HasSidebarPopupFor(current, "win-1"));
  assert(owner.HasPendingOrPresentedSidebarPopupFor(current, "win-1"));
  assert(owner.pending_origin == current && owner.pending_id == "menu-1");
  assert(!owner.ConsumeCancelledPending("menu-1"));
  owner.CancelPending();
  assert(!owner.pending_origin.has_value() && owner.pending_id.empty());
  assert(owner.cancelled_pending_id == "menu-1");
  assert(!owner.HasSidebarPopupFor(current, "win-1"));
  assert(!owner.HasPendingOrPresentedSidebarPopupFor(current, "win-1"));
  owner.pending_origin = current;
  owner.pending_id = "menu-2";
  owner.pending_keep_open = true;
  assert(owner.ConsumeCancelledPending("menu-1"));
  assert(owner.pending_origin == current && owner.pending_id == "menu-2" &&
         owner.pending_keep_open);
  assert(!owner.ConsumeCancelledPending("menu-2"));
  owner.ClearPendingMatching("menu-2");
  assert(!owner.pending_origin.has_value() && owner.pending_id.empty() &&
         !owner.pending_keep_open);
  owner.origin = current;
  owner.id = "menu-2";
  owner.generation = 2;
  owner.cancelled_pending_id = "menu-3";
  owner.ClearPresented();
  assert(owner.generation == 0 && owner.id.empty() && owner.cancelled_pending_id == "menu-3");
}

void TestWinHostFocusReclaimPolicy() {
  using zan::IsWinMouseOrPointerDownMessage;
  using zan::ShouldReclaimWinHostFocusOnInput;
  // Client mouse button down / dblclk and pointer down trigger reclaim; move/up do not.
  assert(IsWinMouseOrPointerDownMessage(0x0201u));  // WM_LBUTTONDOWN
  assert(IsWinMouseOrPointerDownMessage(0x0203u));  // WM_LBUTTONDBLCLK
  assert(IsWinMouseOrPointerDownMessage(0x0204u));  // WM_RBUTTONDOWN
  assert(IsWinMouseOrPointerDownMessage(0x0206u));  // WM_RBUTTONDBLCLK
  assert(IsWinMouseOrPointerDownMessage(0x0207u));  // WM_MBUTTONDOWN
  assert(IsWinMouseOrPointerDownMessage(0x0209u));  // WM_MBUTTONDBLCLK
  assert(IsWinMouseOrPointerDownMessage(0x020Bu));  // WM_XBUTTONDOWN
  assert(IsWinMouseOrPointerDownMessage(0x020Du));  // WM_XBUTTONDBLCLK
  assert(IsWinMouseOrPointerDownMessage(0x0246u));  // WM_POINTERDOWN
  assert(!IsWinMouseOrPointerDownMessage(0x0200u));  // WM_MOUSEMOVE
  assert(!IsWinMouseOrPointerDownMessage(0x0202u));  // WM_LBUTTONUP
  assert(!IsWinMouseOrPointerDownMessage(0x0247u));  // WM_POINTERUP

  // Reclaim only when host is valid+enabled, root matches active window,
  // focus is not already on host, and focus is null or inside the same root.
  assert(ShouldReclaimWinHostFocusOnInput(true, true, true, false, true));
  assert(!ShouldReclaimWinHostFocusOnInput(false, true, true, false, true));
  assert(!ShouldReclaimWinHostFocusOnInput(true, false, true, false, true));
  assert(!ShouldReclaimWinHostFocusOnInput(true, true, false, false, true));
  assert(!ShouldReclaimWinHostFocusOnInput(true, true, true, true, true));
  assert(!ShouldReclaimWinHostFocusOnInput(true, true, true, false, false));

  using zan::ShouldFallbackToActiveWebContentsAfterReclaim;
  // Lost focus (nullptr) or passive Windows Invar view -> fall back to active WebContents.
  assert(ShouldFallbackToActiveWebContentsAfterReclaim(false, false));
  assert(ShouldFallbackToActiveWebContentsAfterReclaim(true, true));
  // Legitimate restored/focused non-passive control (DevTools, Find Bar, Omnibox,
  // active inline rename) -> NEVER clobber with WebContents::Focus().
  assert(!ShouldFallbackToActiveWebContentsAfterReclaim(true, false));
}

void TestShellInvarHostPostLayoutBoundsSyncPolicy() {
  using zan::ShellHostLocalRect;
  using zan::ShouldSyncShellInvarHostBounds;

  // Visible resize where Layout() already updated invar_host_ to contents
  // bounds: subsequent OnBoundsChanged() skips redundant SetBoundsRect().
  const ShellHostLocalRect docked{0, 0, 240, 514};
  assert(!docked.IsEmpty());
  assert(!ShouldSyncShellInvarHostBounds(docked, docked));

  // Collapse under top_toolbar_visible=false (0 DIP): SetVisible(false) runs
  // before SetBoundsRect(0x0), so View::BoundsChanged skips Layout();
  // OnBoundsChanged() must shrink invar_host_ from 240x514 -> 0x0 immediately.
  const ShellHostLocalRect collapsed{0, 0, 0, 0};
  assert(collapsed.IsEmpty());
  assert(ShouldSyncShellInvarHostBounds(docked, collapsed));

  // Hover-expand from 0 DIP after accessibility/UIA flushed Layout() at 0x0:
  // SetBoundsRect(flyout_x, y, 401, 514) runs while !GetVisible() and later
  // slide frames only move x (size_changed == false); OnBoundsChanged() /
  // VisibilityChanged() must widen invar_host_ from 0x0 -> 401x514 before
  // OnHostBoundsChanged() so ShadowFrameView never reveals an empty box.
  const ShellHostLocalRect flyout{0, 0, 401, 514};
  assert(ShouldSyncShellInvarHostBounds(collapsed, flyout));
  assert(!ShouldSyncShellInvarHostBounds(flyout, flyout));

  // Local contents-origin / inset change also triggers synchronization.
  const ShellHostLocalRect inset_flyout{2, 4, 399, 510};
  assert(ShouldSyncShellInvarHostBounds(flyout, inset_flyout));
}

}  // namespace

int main() {
  TestEndpointRoundingZeroSeam();
  TestSidebarThreeStateAndOccupiedWidth();
  TestEmptyTabFloatingSidebarLock();
  TestLeftEdgeFlyoutTrigger();
  TestCompactHeaderContrast();
  TestSnapshotCoalesceAndDedupe();
  TestChildHwndPlacementPlanner();
  TestOverlayFlushPreventsStaleTitle();
  TestChildHwndShortcutForwardingPolicy();
  TestFaviconHostKeyAndHashParity();
  TestOmniboxPolicyClassificationAndStaleGuard();
  TestExtensionsPolicyOrderingBudgetAndAnchor();
  TestUpdaterPolicyPathResolutionAndDeltaSavings();
  TestCopyUrlToastPolicy();
  TestBackgroundTabToastPolicy();
  TestFlyoutPresentNowPolicy();
  TestWinZeroVblankPopupAndFlyoutPolicy();
  TestFlyoutFocusKeepOpenPolicy();
  TestWinHostFocusReclaimPolicy();
  TestShellInvarHostPostLayoutBoundsSyncPolicy();
  std::printf("win_layout_policy_test: PASS (endpoint rounding, 3-state sidebar, page-inset trigger, header contrast, 16ms snapshot gate, child HWND placement + member Z-epoch + retry, overlay base flush, child HWND shortcut forwarding, favicon host/hash parity, omnibox policy, extensions policy, updater policy, copy-url & background-tab toast policy, flyout present_now policy, win 0-vblank popup/flyout policy, win host focus reclaim policy, shell invar host post-layout bounds sync)\n");
  return 0;
}
