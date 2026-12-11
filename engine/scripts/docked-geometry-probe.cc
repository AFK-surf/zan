// Compile against each policy, then compare the complete fixed-state traces.
#include <algorithm>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

int main() {
  for (const int user : {126, 159, 240, 300, 400}) {
    for (const int cap : {150, 260, 520}) {
      for (const bool moving : {true, false}) {
        for (const int handle : {2, 5}) {
          for (int region = 0; region <= std::min(cap, user); ++region) {
            const auto child = zan::ComputeSidebarShellLayout(
                region, 800, 0, handle, user, 0, false, false, moving, false, 0, 0);
            std::printf("%d %d %d %d %d\n", child.visible, child.x, child.y,
                        child.w, child.h);
          }
        }
      }
    }
  }
}
