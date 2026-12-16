#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_mac_sidebar_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

int main() {
  for (bool normal : {false, true}) {
    for (bool fullscreen : {false, true}) {
      for (bool toolbar_hidden : {false, true}) {
        for (bool collapsed : {false, true}) {
          for (bool hover : {false, true}) {
            const bool flyout = collapsed && hover;
            const auto layout = zan::ComputeSidebarShellLayout(
                collapsed && !hover ? 0 : 260, 720, 0, 4, 260, 6,
                false, flyout, false, false, 0, 0);
            for (auto mode : {zan::SidebarMode::kArc,
                              zan::SidebarMode::kIconRail}) {
              const bool hide = zan::ShouldHideMacWindowButtons(
                  normal, fullscreen, toolbar_hidden, mode, layout.visible);
              assert(hide == (mode == zan::SidebarMode::kArc && normal &&
                              !fullscreen && toolbar_hidden && collapsed &&
                              !hover));
            }
          }
        }
      }
    }
  }
  std::puts("mac_sidebar_policy_test: PASS (64 Arc and Icon Rail states)");
}
