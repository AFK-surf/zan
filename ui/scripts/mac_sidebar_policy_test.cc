#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_mac_sidebar_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

using zan::ComputeMacWindowButtonsState;
using zan::MacWindowButtonsFollowSidebar;
using zan::SidebarMode;

void CheckOwnership() {
  for (bool normal : {false, true}) {
    for (bool fullscreen : {false, true}) {
      for (bool toolbar_hidden : {false, true}) {
        for (bool right : {false, true}) {
          for (auto mode : {SidebarMode::kArc, SidebarMode::kIconRail}) {
            const bool follow = MacWindowButtonsFollowSidebar(
                normal, fullscreen, toolbar_hidden, mode, right);
            assert(follow == (normal && !fullscreen && toolbar_hidden &&
                              !right && mode == SidebarMode::kArc));
            for (bool rtl : {false, true}) {
              for (bool visible : {false, true}) {
                const auto state = ComputeMacWindowButtonsState(
                    follow, visible, -20, 4, rtl, 70);
                assert(state.hidden == (follow && !visible));
                assert(state.offset_x_dip ==
                       (follow && visible ? (rtl ? 20 : -20) : 0));
                assert(state.offset_y_dip == (follow && visible ? 1 : 0));
              }
            }
          }
        }
      }
    }
  }
}

void CheckSlide(bool rtl, bool flyout, int step) {
  constexpr int kWidth = 260;
  constexpr int kHandle = 4;
  constexpr int kPadding = 6;
  constexpr int kInset = zan::FlyoutWindowInset(false, false);
  static_assert(kInset == 4);  // Resting flyout keeps the native hit centers.
  const int max_width = kWidth + (flyout ? kPadding + kInset : 0);
  for (int width = step > 0 ? 0 : max_width;
       width >= 0 && width <= max_width; width += step) {
    const auto layout = zan::ComputeSidebarShellLayout(
        width, 720, 0, kHandle, kWidth, kPadding, false, flyout,
        width != max_width, false, 0, 0);
    const int x = width - kWidth - (flyout ? kPadding : 0);
    assert(layout.visible == (width > kHandle));
    if (layout.visible) {
      assert(layout.x == x);
    }
    // Exercise both an exact edge and a partially visible last DIP.
    for (double span : {69.0, 74.5}) {
      const auto state = ComputeMacWindowButtonsState(
          true, layout.visible, layout.x, layout.y, rtl, span);
      assert(state.hidden == (x <= -span));
      assert(state.offset_x_dip == (rtl ? -layout.x : layout.x));
      assert(state.offset_y_dip == (layout.visible && flyout ? 1 : 0));
    }
  }
}

}  // namespace

int main() {
  CheckOwnership();
  for (bool rtl : {false, true}) {
    for (bool flyout : {false, true}) {
      CheckSlide(rtl, flyout, -1);
      CheckSlide(rtl, flyout, 1);
    }
  }
  std::puts("mac_sidebar_policy_test: PASS (ownership, dock, hover, RTL)");
}
