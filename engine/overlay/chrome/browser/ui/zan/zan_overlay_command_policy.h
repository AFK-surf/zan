#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_COMMAND_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_COMMAND_POLICY_H_

namespace zan {

// Pure C++20 policy for macOS menu commands dispatched while ZanOverlayWidget
// is showing. Zero Chromium header dependencies so offline tests exercise it;
// the command ids are checked against chrome/app/chrome_command_ids.h (M159)
// by static_asserts in zan_overlay_widget.cc.
inline constexpr int kZanIdcNewTab = 34014;          // IDC_NEW_TAB
inline constexpr int kZanIdcFind = 37000;            // IDC_FIND
inline constexpr int kZanIdcFindNext = 37001;        // IDC_FIND_NEXT
inline constexpr int kZanIdcFindPrevious = 37002;    // IDC_FIND_PREVIOUS
inline constexpr int kZanIdcFocusToolbar = 39000;    // IDC_FOCUS_TOOLBAR
inline constexpr int kZanIdcFocusLocation = 39001;   // IDC_FOCUS_LOCATION
inline constexpr int kZanIdcOptions = 40015;         // IDC_OPTIONS
inline constexpr int kZanIdcTabSearch = 52500;       // IDC_TAB_SEARCH

// Default to dismissing the floating overlay before executing a browser
// command (e.g., Cmd+W close tab, Cmd+R reload, Cmd+P print, Cmd+F find) so
// the overlay never lingers over the affected page or native dialog. Only
// commands that reuse or retarget the overlay itself via ShowFromHost
// (IDC_NEW_TAB, IDC_FOCUS_TOOLBAR, IDC_FOCUS_LOCATION, IDC_OPTIONS,
// IDC_TAB_SEARCH) skip pre-dismissal to preserve zero-focus-ping-pong
// transitions.
constexpr bool ShouldDismissOverlayBeforeBrowserCommand(
    int command_id) noexcept {
  return command_id != kZanIdcNewTab && command_id != kZanIdcFocusToolbar &&
         command_id != kZanIdcFocusLocation && command_id != kZanIdcOptions &&
         command_id != kZanIdcTabSearch;
}

// Non-reserved macOS menu shortcuts that open or retarget Zan's floating
// overlay (Cmd+L, Cmd+Shift+A, Cmd+,, Focus Toolbar). In stock Chromium,
// ChromeCommandDispatcherDelegate::postPerformKeyEquivalent: returns
// kPassToMainMenu for any non-reserved command present in NSMenu, which
// routes through -[NSMenu performKeyEquivalent:] -> _NSHighlightMenu ->
// NSMENU_IS_THROTTLING_REPEATED_MENU_ITEM_INVOCATIONS (a ~100-180ms
// synchronous usleep on CrBrowserMain when reopened within AppKit's ~250-300ms
// highlight throttle window). Executing these commands directly inside
// postPerformKeyEquivalent: preserves webpage shortcut priority while
// eliminating the rapid-reopen stall.
constexpr bool ShouldBypassMainMenuThrottleInPostKeyEquivalent(
    int command_id) noexcept {
  return command_id == kZanIdcFocusToolbar ||
         command_id == kZanIdcFocusLocation || command_id == kZanIdcOptions ||
         command_id == kZanIdcTabSearch;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_COMMAND_POLICY_H_
