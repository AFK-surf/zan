#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_COMMAND_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_COMMAND_POLICY_H_

namespace zan {

// Pure C++20 policy for macOS menu commands dispatched while ZanOverlayWidget
// is showing. Zero Chromium header dependencies so offline tests exercise it;
// the command ids are checked against chrome/app/chrome_command_ids.h (M160)
// by static_asserts in zan_overlay_widget.cc.
inline constexpr int kZanIdcFind = 37000;          // IDC_FIND
inline constexpr int kZanIdcFindNext = 37001;      // IDC_FIND_NEXT
inline constexpr int kZanIdcFindPrevious = 37002;  // IDC_FIND_PREVIOUS

// Commands that interact with a browser-window surface obscured by the floating
// overlay (e.g., FindBar) must dismiss the overlay before executing. Commands
// that reuse or reopen the overlay (e.g., IDC_FOCUS_LOCATION, IDC_FOCUS_SEARCH,
// IDC_NEW_TAB) must NOT dismiss beforehand, preserving zero-focus-ping-pong
// overlay transitions.
constexpr bool ShouldDismissOverlayBeforeBrowserCommand(
    int command_id) noexcept {
  return command_id == kZanIdcFind || command_id == kZanIdcFindNext ||
         command_id == kZanIdcFindPrevious;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_COMMAND_POLICY_H_
