#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_OCCLUSION_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_OCCLUSION_POLICY_H_

namespace zan {

// Pure C++20 policy helpers for Windows native occlusion wakeups across
// pre-show DWMWA_CLOAK, unseen onboarding reveal, and browser Show().
// Zero Chromium or Windows SDK dependencies so offline unit tests run cleanly
// on every platform.

// Never apply DWMWA_CLOAK to an invalid, already-visible, or minimized HWND.
inline constexpr bool ShouldEngageWinPreShowCloak(bool has_hwnd,
                                                  bool is_window,
                                                  bool window_visible,
                                                  bool window_iconic) {
  return has_hwnd && is_window && !window_visible && !window_iconic;
}

// Wake Chromium's NativeWindowOcclusionTrackerWin only when the HWND is live,
// visible, non-minimized, uncloaked, and actively observed by the tracker.
inline constexpr bool ShouldWakeWinOcclusionTracker(
    bool has_hwnd,
    bool is_window,
    bool window_visible,
    bool window_iconic,
    bool window_cloaked,
    bool feature_enabled,
    bool host_occlusion_enabled,
    bool root_is_root,
    bool root_visible,
    bool tracker_observing_root) {
  return has_hwnd && is_window && window_visible && !window_iconic &&
         !window_cloaked && feature_enabled && host_occlusion_enabled &&
         root_is_root && root_visible && tracker_observing_root;
}

// After BrowserDesktopWindowTreeHostWin::Show() makes the HWND visible, wake
// occlusion tracking for every non-minimized show state so any pre-show pass
// that ran while WS_VISIBLE was false cannot leave the window stuck OCCLUDED.
inline constexpr bool ShouldWakeWinOcclusionAfterShow(
    bool minimized_show_state) {
  return !minimized_show_state;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_OCCLUSION_POLICY_H_
