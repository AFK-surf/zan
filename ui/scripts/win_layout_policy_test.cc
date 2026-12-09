// Pure C++20 offline unit tests for Windows shell layout, DPI endpoint
// rounding, Arc/Zen 3-state sidebar visibility/flyout trigger, Space-color
// header contrast, and snapshot coalesce/dedupe policy.
#include <cassert>
#include <cstdio>
#include <string>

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
  const auto hidden0 = zan::ComputeSidebarShellLayout(0, 800, 0, 2, 240, 240, false, false, false, 12, 6);
  assert(!hidden0.visible);
  const auto member = zan::ComputeSidebarShellLayout(240, 800, 0, 5, 240, 240, true, false, false, 12, 6);
  assert(!member.visible);

  // 2) Stationary docked wide (320 DIP): 1:1 width minus resize area, square corners.
  const auto docked = zan::ComputeSidebarShellLayout(320, 800, 32, 5, 320, 240, false, false, false, 12, 6);
  assert(docked.visible && docked.x == 0 && docked.y == 32 && docked.w == 315 &&
         docked.h == 768 && docked.flyout_top_corner_radius_dip == 0 &&
         docked.flyout_bottom_corner_radius_dip == 0);

  // 3) Mid-collapse tail (< 80 DIP, e.g. 40 DIP): stays visible at full docked
  //    width and slides off the leading edge (no squishing, no < 80 DIP pop).
  const auto mid_collapse = zan::ComputeSidebarShellLayout(40, 800, 0, 2, 240, 240, false, false, true, 12, 6);
  assert(mid_collapse.visible && mid_collapse.w == 238 &&
         mid_collapse.x == 38 - 238 && mid_collapse.x + mid_collapse.w == 38 &&
         mid_collapse.flyout_top_corner_radius_dip == 0 &&
         mid_collapse.flyout_bottom_corner_radius_dip == 0);

  // 4) Hover flyout after user resized docked sidebar wider (320 DIP):
  //    flyout targets default 240 DIP so full flyout lands at x=0 (not -80!)
  //    and preserves independent top/bottom trailing corner radii (e.g. 12 / 6).
  const auto flyout_full = zan::ComputeSidebarShellLayout(240, 800, 0, 2, 320, 240, false, true, false, 12, 6);
  assert(flyout_full.visible && flyout_full.x == 0 && flyout_full.w == 240 &&
         flyout_full.flyout_top_corner_radius_dip == 12 &&
         flyout_full.flyout_bottom_corner_radius_dip == 6);

  // 5) Hover flyout closing tail (30 DIP): stays rounded & slides smoothly to 0.
  const auto flyout_tail = zan::ComputeSidebarShellLayout(30, 800, 0, 2, 320, 240, false, true, true, 12, 6);
  assert(flyout_tail.visible && flyout_tail.w == 240 && flyout_tail.x == -210 &&
         flyout_tail.x + flyout_tail.w == 30 &&
         flyout_tail.flyout_top_corner_radius_dip == 12 &&
         flyout_tail.flyout_bottom_corner_radius_dip == 6);

  // 6) Physical trailing corner extraction from CustomCornersBackground::GetRoundedCornerRadii()
  //    for asymmetric kTopCorner=-1 (12 DIP) vs kBottomCorner=-0.5 (6 DIP) in LTR & RTL:
  const auto ltr_asym = zan::SelectTrailingCornerRadiiDip(0.0, 12.0, 6.0, 0.0, /*is_rtl=*/false);
  assert(ltr_asym.top == 12 && ltr_asym.bottom == 6);
  const auto rtl_asym = zan::SelectTrailingCornerRadiiDip(12.0, 0.0, 0.0, 6.0, /*is_rtl=*/true);
  assert(rtl_asym.top == 12 && rtl_asym.bottom == 6);
  const auto rtl_zero = zan::SelectTrailingCornerRadiiDip(0.0, 12.0, 6.0, 0.0, /*is_rtl=*/true);
  assert(rtl_zero.top == 0 && rtl_zero.bottom == 0);
}

void TestLeftEdgeFlyoutTrigger() {
  assert(zan::IsPointInLeftEdgeTrigger(0, 0, 800, false));
  assert(zan::IsPointInLeftEdgeTrigger(1, 400, 800, false));
  assert(zan::IsPointInLeftEdgeTrigger(1, 799, 800, false));
  // Strictly inside [0, 2) DIP: x=2 and negative x are rejected.
  assert(!zan::IsPointInLeftEdgeTrigger(2, 400, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(-1, 400, 800, false));
  // Out-of-height bounds rejected.
  assert(!zan::IsPointInLeftEdgeTrigger(0, -1, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(0, 800, 800, false));
  assert(!zan::IsPointInLeftEdgeTrigger(0, 0, 0, false));
  // Dragging text across the left edge MUST NOT pop flyout.
  assert(!zan::IsPointInLeftEdgeTrigger(0, 400, 800, true));
  assert(!zan::IsPointInLeftEdgeTrigger(1, 400, 800, true));

  // RTL leading edge is the RIGHT edge [width - 2, width): x=999 triggers, x=1 does NOT.
  assert(zan::IsPointInLeadingEdgeTrigger(999, 400, 1000, 800, false, true));
  assert(zan::IsPointInLeadingEdgeTrigger(998, 400, 1000, 800, false, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(997, 400, 1000, 800, false, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(1, 400, 1000, 800, false, true));
  assert(!zan::IsPointInLeadingEdgeTrigger(999, 400, 1000, 800, true, true));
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

}  // namespace

int main() {
  TestEndpointRoundingZeroSeam();
  TestSidebarThreeStateAndOccupiedWidth();
  TestLeftEdgeFlyoutTrigger();
  TestCompactHeaderContrast();
  TestSnapshotCoalesceAndDedupe();
  std::printf("win_layout_policy_test: PASS (endpoint rounding, 3-state sidebar, 2 DIP trigger, header contrast, 16ms snapshot gate)\n");
  return 0;
}
