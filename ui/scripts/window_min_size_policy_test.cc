#include "chrome/browser/ui/zan/zan_window_min_size_policy.h"

#include <algorithm>
#include <cassert>

namespace {

constexpr int kSidebar = 126;
constexpr int kChromiumFloor = 500;
constexpr int kSingle = zan::WindowContentMinimumWidth(false, 200, kChromiumFloor);
constexpr int kSplit = zan::WindowContentMinimumWidth(true, 200, kChromiumFloor);

constexpr int Minimum(int sidebar, bool visible, int exclusion,
                      int panel = 0, int content = kSingle) {
  const int main = std::max(content, zan::TopToolbarMinimumWidth(visible, exclusion));
  return zan::WindowMinimumWidth(true, sidebar == 0, sidebar, panel + main,
                                 kChromiumFloor);
}

static_assert(kSingle == 216 && kSplit == 500);
static_assert(zan::TopToolbarMinimumWidth(false) == 0);
static_assert(zan::TopToolbarMinimumWidth(true) == 200);
static_assert(Minimum(0, false, 120) == 360);
static_assert(Minimum(0, true, 120) == 360);
static_assert(Minimum(0, true, 180) == 380);
static_assert(Minimum(kSidebar, false, 120) == 380);
static_assert(Minimum(kSidebar, true, 0) == 380);
static_assert(Minimum(kSidebar, true, 120) == 446);
static_assert(Minimum(60, false, 0) == 380);
static_assert(Minimum(60, true, 120) == 380);
static_assert(Minimum(0, false, 120, 320) == 536);
static_assert(Minimum(kSidebar, true, 120, 320) == 766);
static_assert(Minimum(0, false, 0, 0, kSplit) == 500);
static_assert(Minimum(kSidebar, false, 0, 0, kSplit) == 626);
static_assert(Minimum(kSidebar, true, 120, 320, kSplit) == 946);
// M160 removes two 8 DIP insets and a 10 DIP divider before splitting.
static_assert((kSplit - 2 * 8 - 10) / 2 >= 200);

// The hidden Views toolbar and trailing caption controls cannot push a
// 240 DIP sidebar inward while there is still room for the page.
static_assert(zan::SidebarWidthBudget(740, kSingle, 0, 120) >= 240);
static_assert(zan::SidebarWidthBudget(456, kSingle, 0, 120) == 240);
static_assert(zan::SidebarWidthBudget(380, kSingle, 0, 120) == 164);
static_assert(zan::SidebarWidthBudget(446, kSingle, 200, 120) == kSidebar);
static_assert(zan::SidebarWidthBudget(626, kSplit, 200, 120) == kSidebar);

}  // namespace

int main() {
  for (bool collapsed : {false, true}) {
    for (int required = 0; required <= 1200; ++required) {
      assert(zan::WindowMinimumWidth(false, collapsed, kSidebar, required,
                                     kChromiumFloor) ==
             kSidebar + std::max(required, kChromiumFloor));
    }
  }
  for (int content : {kSingle, kSplit}) {
    for (bool visible : {false, true}) {
      for (int panel : {0, 320}) {
        const int toolbar = zan::TopToolbarMinimumWidth(visible);
        int previous = 240;
        for (int w = 1200; w >= Minimum(kSidebar, visible, 120, panel, content);
             --w) {
          const int budget = zan::SidebarWidthBudget(w, content, toolbar, 120);
          // Chromium allocates remaining space to the sidebar before the panel.
          const int sidebar = std::min({240, budget, w - panel - content});
          assert(sidebar >= kSidebar && sidebar <= previous);
          assert(previous - sidebar <= 1);
          assert(w - panel - sidebar >= content);
          assert(w - panel - sidebar - 2 * zan::kPageFrameInsetDip >= 200);
          previous = sidebar;
        }
      }
    }
  }
}
