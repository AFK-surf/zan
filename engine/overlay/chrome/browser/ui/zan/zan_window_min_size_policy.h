#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_MIN_SIZE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_MIN_SIZE_POLICY_H_

#include <algorithm>

#include "chrome/browser/ui/zan/zan_frame_spacing.h"

namespace zan {

constexpr int TopToolbarMinimumWidth(bool visible, int exclusion = 0) {
  return visible ? 200 + exclusion : 0;
}

// MultiContentsView divides the available space after removing its insets.
// Keep Chromium's full content floor for a split, including its divider.
constexpr int WindowContentMinimumWidth(bool split, int single, int browser) {
  return split ? browser : single + 2 * kPageFrameInsetDip;
}

constexpr int WindowMinimumWidth(bool vertical_shell, bool collapsed,
                                 int sidebar, int required, int chromium_floor) {
  return vertical_shell ? std::max(collapsed ? 360 : 380, sidebar + required)
                        : sidebar + std::max(required, chromium_floor);
}

constexpr int SidebarWidthBudget(int available, int content,
                                 int toolbar, int exclusion) {
  return available - std::max(content, toolbar ? toolbar + exclusion : 0);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_MIN_SIZE_POLICY_H_
