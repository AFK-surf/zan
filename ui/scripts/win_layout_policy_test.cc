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
