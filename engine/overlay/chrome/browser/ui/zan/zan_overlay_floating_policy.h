#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_FLOATING_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_FLOATING_POLICY_H_

#include <climits>
#include <cstdint>

namespace zan {

// Pure C++20 policy for the non-modal right-side floating Boosts overlay.
// Deliberately avoids std::min/std::max and std::numeric_limits::min/max so
// it remains safe under Windows headers compiled without NOMINMAX.
struct FloatingOverlayRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  constexpr bool operator==(const FloatingOverlayRect&) const = default;
};

inline constexpr int kFloatingBoostWidth = 284;
inline constexpr int kFloatingBoostMaxHeight = 560;
inline constexpr int kFloatingBoostMinHeight = 240;
inline constexpr int kFloatingBoostRightInset = 4;
inline constexpr int kFloatingBoostVerticalInset = 24;

inline constexpr int SaturatingAddInt(int origin, int64_t offset) {
  const int64_t sum = static_cast<int64_t>(origin) + offset;
  const int64_t kMin = static_cast<int64_t>(INT_MIN);
  const int64_t kMax = static_cast<int64_t>(INT_MAX);
  if (sum < kMin) {
    return INT_MIN;
  }
  if (sum > kMax) {
    return INT_MAX;
  }
  return static_cast<int>(sum);
}

inline constexpr FloatingOverlayRect ComputeFloatingBoostBounds(
    FloatingOverlayRect browser_client) {
  const int client_w = browser_client.width > 0 ? browser_client.width : 0;
  const int client_h = browser_client.height > 0 ? browser_client.height : 0;

  const int width =
      client_w < kFloatingBoostWidth ? client_w : kFloatingBoostWidth;

  int height = client_h - kFloatingBoostVerticalInset;
  if (height < kFloatingBoostMinHeight) {
    height = kFloatingBoostMinHeight;
  }
  if (height > kFloatingBoostMaxHeight) {
    height = kFloatingBoostMaxHeight;
  }
  if (height > client_h) {
    height = client_h;
  }

  int64_t x_offset = static_cast<int64_t>(client_w) -
                     static_cast<int64_t>(width) -
                     static_cast<int64_t>(kFloatingBoostRightInset);
  if (x_offset < 0) {
    x_offset = 0;
  }
  const int x = SaturatingAddInt(browser_client.x, x_offset);

  const int64_t max_y_offset =
      static_cast<int64_t>(client_h) - static_cast<int64_t>(height);
  int64_t y_offset = max_y_offset / 2;
  if (y_offset < 0) {
    y_offset = 0;
  }
  if (y_offset > max_y_offset) {
    y_offset = max_y_offset;
  }
  const int y = SaturatingAddInt(browser_client.y, y_offset);

  return FloatingOverlayRect{x, y, width, height};
}

inline constexpr bool ShouldAutoDismissOverlayOnFocusLoss(
    bool is_popup,
    bool is_floating_boost) {
  (void)is_popup;
  return !is_floating_boost;
}

inline constexpr bool ShouldUseFloatingWindowStyle(bool is_popup,
                                                   bool is_floating_boost) {
  return is_popup || is_floating_boost;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_FLOATING_POLICY_H_
