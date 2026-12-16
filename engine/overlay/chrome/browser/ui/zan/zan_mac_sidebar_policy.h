#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MAC_SIDEBAR_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MAC_SIDEBAR_POLICY_H_

#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"

namespace zan {

constexpr bool MacWindowButtonsFollowSidebar(bool normal_host,
                                            bool fullscreen,
                                            bool top_toolbar_hidden,
                                            SidebarMode mode,
                                            bool sidebar_on_right) {
  return normal_host && !fullscreen && top_toolbar_hidden &&
         mode == SidebarMode::kArc && !sidebar_on_right;
}

struct MacWindowButtonsState {
  bool hidden = false;
  int offset_x_dip = 0;
  int offset_y_dip = 0;  // Positive down, as in Views.
};

// Use the final shell layout. The controller stays collapsed during hover.
// Measure the far edge of the native buttons from the titlebar's leading edge.
constexpr MacWindowButtonsState ComputeMacWindowButtonsState(
    bool follow_sidebar,
    bool sidebar_visible,
    int shell_x,
    int shell_y,
    bool rtl,
    double buttons_span_dip) {
  if (!follow_sidebar) {
    return {};
  }
  if (!sidebar_visible) {
    return {.hidden = true};
  }
  // shell_frame.pion's lights_pad centers the docked 40 DIP row in the
  // 46 DIP caption. The floating row drops that padding inside its inset.
  constexpr int kDockedRowPadding = (46 - 40) / 2;
  return {shell_x <= -buttons_span_dip, rtl ? -shell_x : shell_x,
          shell_y > 0 ? shell_y - kDockedRowPadding : 0};
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MAC_SIDEBAR_POLICY_H_
