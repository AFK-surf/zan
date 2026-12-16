#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MAC_SIDEBAR_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MAC_SIDEBAR_POLICY_H_

#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"

namespace zan {

// Only Arc shares the window button row. Icon Rail has a dedicated strip.
// Use the final layout, since the controller stays collapsed during hover.
constexpr bool ShouldHideMacWindowButtons(bool normal_host,
                                          bool fullscreen,
                                          bool top_toolbar_hidden,
                                          SidebarMode mode,
                                          bool sidebar_visible) {
  return normal_host && !fullscreen && top_toolbar_hidden &&
         mode == SidebarMode::kArc && !sidebar_visible;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MAC_SIDEBAR_POLICY_H_
