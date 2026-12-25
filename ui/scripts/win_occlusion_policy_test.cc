#include <cassert>

#include "chrome/browser/ui/zan/zan_win_occlusion_policy.h"

int main() {
  // 1) ShouldEngageWinPreShowCloak: exhaustive check over all 16 input
  // combinations — only valid, hidden, non-iconic HWNDs may be cloaked.
  for (int mask = 0; mask < 16; ++mask) {
    const bool has_hwnd = (mask & 1) != 0;
    const bool is_window = (mask & 2) != 0;
    const bool window_visible = (mask & 4) != 0;
    const bool window_iconic = (mask & 8) != 0;
    const bool expected =
        has_hwnd && is_window && !window_visible && !window_iconic;
    assert(zan::ShouldEngageWinPreShowCloak(has_hwnd, is_window, window_visible,
                                            window_iconic) == expected);
  }

  // 2) ShouldWakeWinOcclusionTracker: exhaustive check over all 1024 input
  // combinations — every safety precondition must hold simultaneously.
  for (int mask = 0; mask < 1024; ++mask) {
    const bool has_hwnd = (mask & (1 << 0)) != 0;
    const bool is_window = (mask & (1 << 1)) != 0;
    const bool window_visible = (mask & (1 << 2)) != 0;
    const bool window_iconic = (mask & (1 << 3)) != 0;
    const bool window_cloaked = (mask & (1 << 4)) != 0;
    const bool feature_enabled = (mask & (1 << 5)) != 0;
    const bool host_occlusion_enabled = (mask & (1 << 6)) != 0;
    const bool root_is_root = (mask & (1 << 7)) != 0;
    const bool root_visible = (mask & (1 << 8)) != 0;
    const bool tracker_observing_root = (mask & (1 << 9)) != 0;
    const bool expected = has_hwnd && is_window && window_visible &&
                          !window_iconic && !window_cloaked &&
                          feature_enabled && host_occlusion_enabled &&
                          root_is_root && root_visible &&
                          tracker_observing_root;
    assert(zan::ShouldWakeWinOcclusionTracker(
               has_hwnd, is_window, window_visible, window_iconic,
               window_cloaked, feature_enabled, host_occlusion_enabled,
               root_is_root, root_visible, tracker_observing_root) == expected);
  }

  // 3) ShouldWakeWinOcclusionAfterShow: wake for non-minimized Show(),
  // suppress for minimized Show().
  assert(zan::ShouldWakeWinOcclusionAfterShow(/*minimized_show_state=*/false));
  assert(!zan::ShouldWakeWinOcclusionAfterShow(/*minimized_show_state=*/true));

  return 0;
}
