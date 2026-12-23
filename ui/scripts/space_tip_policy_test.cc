#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_space_tip_policy.h"

#include <cassert>
#include <cstdio>

namespace {

void TestCapabilityGate() {
  static_assert(ZAN_INVAR_CAP_SPACE_TIP == (1u << 18));
  assert(!zan::ShouldUseSpaceTipPopup(false, ZAN_INVAR_CAP_SPACE_TIP,
                                      ZAN_INVAR_CAP_SPACE_TIP));
  assert(!zan::ShouldUseSpaceTipPopup(true, 0u, ZAN_INVAR_CAP_SPACE_TIP));
  assert(!zan::ShouldUseSpaceTipPopup(true, ZAN_INVAR_CAP_SPLIT_HEADER,
                                      ZAN_INVAR_CAP_SPACE_TIP));
  assert(zan::ShouldUseSpaceTipPopup(
      true, ZAN_INVAR_CAP_SPLIT_HEADER | ZAN_INVAR_CAP_SPACE_TIP,
      ZAN_INVAR_CAP_SPACE_TIP));
}

void TestPlacementNormal() {
  const zan::SpaceTipRect work{0, 0, 1440, 900};
  const zan::SpaceTipRect anchor{400, 840, 28, 28};
  const auto p = zan::ComputeSpaceTipPlacement(anchor, work, 280, true);
  assert(p.valid());
  assert(p.place_above);
  assert(p.pad == 12);
  assert(p.max_card_w == 280);
  assert(p.popup_screen.w == 280 + 24);
  assert(p.popup_screen.h == 32 + 24);
  // Centered on anchor center (414): 414 - 152 = 262.
  assert(p.popup_screen.x == 262);
  // Card bottom sits 6pt above anchor.y (840 - 6 = 834); card top = 802; popup_y = 802 - 12 = 790.
  assert(p.popup_screen.y == 790);
  assert(p.anchor_in_popup_x == anchor.x - p.popup_screen.x);
  assert(p.anchor_in_popup_w == anchor.w);
}

void TestPlacementLeftAndRightClamp() {
  const zan::SpaceTipRect work{100, 50, 1000, 700};
  // Far left Space icon: popup clamps to work.x while anchor_in_popup_x stays exact.
  const zan::SpaceTipRect left_anchor{110, 700, 24, 24};
  const auto pl = zan::ComputeSpaceTipPlacement(left_anchor, work, 280, true);
  assert(pl.valid());
  assert(pl.popup_screen.x == 100);
  assert(pl.anchor_in_popup_x == 10);
  assert(pl.anchor_in_popup_w == 24);

  // Far right Space icon: popup clamps to right edge of work area.
  const zan::SpaceTipRect right_anchor{1070, 700, 24, 24};
  const auto pr = zan::ComputeSpaceTipPlacement(right_anchor, work, 280, true);
  assert(pr.valid());
  assert(pr.popup_screen.x + pr.popup_screen.w == work.x + work.w);
  assert(pr.anchor_in_popup_x == right_anchor.x - pr.popup_screen.x);
}

void TestPlacementFlipToBottom() {
  const zan::SpaceTipRect work{0, 0, 1440, 900};
  // Anchor near top of screen: no room above, must flip below.
  const zan::SpaceTipRect top_anchor{400, 10, 28, 28};
  const auto p = zan::ComputeSpaceTipPlacement(top_anchor, work, 280, true);
  assert(p.valid());
  assert(!p.place_above);
  // Card top sits 6pt below anchor bottom (38 + 6 = 44); popup_y = 44 - 12 = 32.
  assert(p.popup_screen.y == 32);
}

void TestPlacementInvalidInputs() {
  const zan::SpaceTipRect work{0, 0, 1440, 900};
  assert(!zan::ComputeSpaceTipPlacement(zan::SpaceTipRect{0, 0, 0, 24}, work, 280).valid());
  assert(!zan::ComputeSpaceTipPlacement(zan::SpaceTipRect{10, 10, 24, 24},
                                        zan::SpaceTipRect{0, 0, 0, 0}, 280)
              .valid());
}

}  // namespace

int main() {
  TestCapabilityGate();
  TestPlacementNormal();
  TestPlacementLeftAndRightClamp();
  TestPlacementFlipToBottom();
  TestPlacementInvalidInputs();
  std::puts("space_tip_policy_test: ok");
  return 0;
}
