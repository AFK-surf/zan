#include <cstdlib>
#include <iostream>
#include <string_view>

#include "chrome/browser/ui/zan/zan_sidebar_slide_policy.h"

namespace {

int g_failures = 0;

void ExpectEq(std::string_view actual,
              std::string_view expected,
              std::string_view label) {
  if (actual != expected) {
    std::cerr << "FAIL [" << label << "]: actual='" << actual << "' expected='"
              << expected << "'\n";
    ++g_failures;
  }
}

void ExpectIntEq(int actual, int expected, std::string_view label) {
  if (actual != expected) {
    std::cerr << "FAIL [" << label << "]: actual=" << actual
              << " expected=" << expected << "\n";
    ++g_failures;
  }
}

void ExpectBoolEq(bool actual, bool expected, std::string_view label) {
  if (actual != expected) {
    std::cerr << "FAIL [" << label << "]: actual=" << (actual ? 1 : 0)
              << " expected=" << (expected ? 1 : 0) << "\n";
    ++g_failures;
  }
}

}  // namespace

int main() {
  using zan::ComputeSidebarEdgeXDip;
  using zan::ComputeSidebarSlideWire;
  using zan::ShouldDeferTopToolbarInsetPush;
  using zan::ShouldPushSidebarSlideSync;
  using zan::SidebarSlideCollapseState;
  using zan::SidebarSlideInput;

  // 1. Resting states emit empty wire value and edge_x == -1.
  {
    SidebarSlideInput in;
    in.collapse_state = SidebarSlideCollapseState::kExpanded;
    in.shell_x_dip = 0;
    in.shell_width_dip = 245;
    ExpectEq(ComputeSidebarSlideWire(in), "", "expanded_rest");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), -1, "expanded_rest_edge");

    in.collapse_state = SidebarSlideCollapseState::kCollapsed;
    in.shell_visible = false;
    ExpectEq(ComputeSidebarSlideWire(in), "", "collapsed_rest");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), -1, "collapsed_rest_edge");
  }

  // 2. Collapsing left docked sidebar emits "out" and visible right edge.
  {
    SidebarSlideInput in;
    in.collapse_state = SidebarSlideCollapseState::kCollapsing;
    in.shell_x_dip = 0;
    in.shell_width_dip = 245;
    ExpectEq(ComputeSidebarSlideWire(in), "out", "collapsing_frame0");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 245, "collapsing_frame0_edge");

    in.shell_x_dip = -57;
    ExpectEq(ComputeSidebarSlideWire(in), "out", "collapsing_50ms");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 188, "collapsing_50ms_edge");

    in.shell_x_dip = -97;
    ExpectEq(ComputeSidebarSlideWire(in), "out", "collapsing_past_25pct");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 148, "collapsing_past_25pct_edge");

    in.shell_x_dip = -260;
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 0, "collapsing_clamped_zero_edge");

    in.shell_width_dip = 400;
    in.uncollapsed_width_dip = 400;
    in.shell_x_dip = -24;
    ExpectEq(ComputeSidebarSlideWire(in), "out", "collapsing_400dip");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 376, "collapsing_400dip_edge");
  }

  // 3. Expanding stays "in" until shell_x_dip == 0 (remaining == 0 DIP).
  {
    SidebarSlideInput in;
    in.collapse_state = SidebarSlideCollapseState::kExpanded;
    in.shell_visible = false;
    in.shell_x_dip = 0;
    in.shell_width_dip = 245;
    in.uncollapsed_width_dip = 245;
    ExpectEq(ComputeSidebarSlideWire(in), "in", "expand_frame0_hidden");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 0, "expand_frame0_hidden_edge");

    in.shell_visible = true;
    in.shell_x_dip = -157;
    ExpectEq(ComputeSidebarSlideWire(in), "in", "expand_mid_flight");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 88, "expand_mid_flight_edge");

    in.shell_x_dip = -12;
    ExpectEq(ComputeSidebarSlideWire(in), "in", "expand_12dip_still_in");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), 233, "expand_12dip_edge");

    in.shell_x_dip = -1;
    ExpectEq(ComputeSidebarSlideWire(in), "in", "expand_1dip_still_in");

    in.shell_x_dip = 0;
    ExpectEq(ComputeSidebarSlideWire(in), "", "expand_settled_reveals");
    ExpectIntEq(ComputeSidebarEdgeXDip(in), -1, "expand_settled_edge");
  }

  // 4. Right-side, rail-in-place, flyout, docking, and unlaid-out windows emit
  //    empty wire and edge_x == -1.
  {
    SidebarSlideInput base;
    base.collapse_state = SidebarSlideCollapseState::kCollapsing;
    base.shell_x_dip = -40;
    base.shell_width_dip = 245;

    auto right = base;
    right.sidebar_right = true;
    ExpectEq(ComputeSidebarSlideWire(right), "", "right_side");
    ExpectIntEq(ComputeSidebarEdgeXDip(right), -1, "right_side_edge");

    auto rail = base;
    rail.rail_in_place = true;
    ExpectEq(ComputeSidebarSlideWire(rail), "", "rail_in_place");

    auto flyout = base;
    flyout.flyout_active = true;
    ExpectEq(ComputeSidebarSlideWire(flyout), "", "flyout_active");

    auto docking = base;
    docking.docking_flyout = true;
    ExpectEq(ComputeSidebarSlideWire(docking), "", "docking_flyout");

    auto unlaid = base;
    unlaid.window_laid_out = false;
    ExpectEq(ComputeSidebarSlideWire(unlaid), "", "window_not_laid_out");
  }

  // 5. Synchronous sidebar origin push while visible right edge > 64 DIP
  //    during both "out" and "in" (keeps toggle pixel-locked with 0 lag).
  {
    ExpectBoolEq(ShouldPushSidebarSlideSync("out", 0, 245), true, "sync_out_0");
    ExpectBoolEq(ShouldPushSidebarSlideSync("out", -17, 245), true,
                 "sync_out_17");
    ExpectBoolEq(ShouldPushSidebarSlideSync("out", -180, 245), true,
                 "sync_out_edge65");
    ExpectBoolEq(ShouldPushSidebarSlideSync("out", -181, 245), false,
                 "sync_out_edge64");
    ExpectBoolEq(ShouldPushSidebarSlideSync("out", -24, 400), true,
                 "sync_out_400dip");
    ExpectBoolEq(ShouldPushSidebarSlideSync("in", -180, 245), true,
                 "sync_in_edge65");
    ExpectBoolEq(ShouldPushSidebarSlideSync("in", -17, 245), true,
                 "sync_in_17");
    ExpectBoolEq(ShouldPushSidebarSlideSync("in", -181, 245), false,
                 "sync_in_edge64");
    ExpectBoolEq(ShouldPushSidebarSlideSync("out", 0, 0), false,
                 "sync_zero_width");
    ExpectBoolEq(ShouldPushSidebarSlideSync("", 0, 245), false, "sync_rest");
  }

  // 6. Top toolbar inset push deferral prevents Adjust-before-bounds mixed
  //    frames (leading_caption_inset > 0 while origin_x > 0).
  {
    ExpectBoolEq(ShouldDeferTopToolbarInsetPush(80, 188), true,
                 "defer_mac_adjust_before_bounds");
    ExpectBoolEq(ShouldDeferTopToolbarInsetPush(80, 0), false,
                 "allow_mac_after_bounds_zero");
    ExpectBoolEq(ShouldDeferTopToolbarInsetPush(0, 188), false,
                 "allow_win_or_fullscreen");
    ExpectBoolEq(ShouldDeferTopToolbarInsetPush(0, 0), false,
                 "allow_zero_zero");
  }

  if (g_failures != 0) {
    std::cerr << "ZAN_SIDEBAR_SLIDE_POLICY_TEST_FAIL (" << g_failures << ")\n";
    return EXIT_FAILURE;
  }
  std::cout << "ZAN_SIDEBAR_SLIDE_POLICY_TEST_OK\n";
  return EXIT_SUCCESS;
}
