#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_FLOATING_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_FLOATING_POLICY_H_

#include <climits>
#include <cstddef>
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

inline constexpr int kMruSwitcherMinItems = 1;
inline constexpr size_t kMruSwitcherMaxItems = 5;
inline constexpr int kMruSwitcherTrayBaseWidth = 8;
inline constexpr int kMruSwitcherCardPitch = 164;
inline constexpr int kMruSwitcherTrayHeight = 154;
inline constexpr int kMruSwitcherShadowMargin = 64;

inline constexpr int SaturatingInt64ToInt(int64_t value) {
  const int64_t kMin = static_cast<int64_t>(INT_MIN);
  const int64_t kMax = static_cast<int64_t>(INT_MAX);
  if (value < kMin) {
    return INT_MIN;
  }
  if (value > kMax) {
    return INT_MAX;
  }
  return static_cast<int>(value);
}

inline constexpr int SaturatingAddInt(int origin, int64_t offset) {
  return SaturatingInt64ToInt(static_cast<int64_t>(origin) + offset);
}

inline constexpr FloatingOverlayRect ComputeFloatingBoostBounds(
    FloatingOverlayRect browser_client,
    int right_rail_inset_dip = 0) {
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

  const int rail_inset = right_rail_inset_dip > 0 ? right_rail_inset_dip : 0;
  int64_t x_offset = static_cast<int64_t>(client_w) -
                     static_cast<int64_t>(width) -
                     static_cast<int64_t>(kFloatingBoostRightInset) -
                     static_cast<int64_t>(rail_inset);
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

inline constexpr FloatingOverlayRect ComputeMruSwitcherBounds(
    FloatingOverlayRect browser_client,
    FloatingOverlayRect work_area,
    int item_count) {
  if (work_area.width <= 0 || work_area.height <= 0) {
    return browser_client;
  }

  constexpr int kMaxItems = static_cast<int>(kMruSwitcherMaxItems);
  int count = item_count;
  if (count < kMruSwitcherMinItems) {
    count = kMruSwitcherMinItems;
  }
  if (count > kMaxItems) {
    count = kMaxItems;
  }

  const int tray_w = kMruSwitcherTrayBaseWidth + count * kMruSwitcherCardPitch;
  const int tray_h = kMruSwitcherTrayHeight;
  const int needed_w = tray_w + 2 * kMruSwitcherShadowMargin;
  const int needed_h = tray_h + 2 * kMruSwitcherShadowMargin;

  const int client_w = browser_client.width > 0 ? browser_client.width : 0;
  const int client_h = browser_client.height > 0 ? browser_client.height : 0;

  int w = client_w > needed_w ? client_w : needed_w;
  if (w > work_area.width) {
    w = work_area.width;
  }
  int h = client_h > needed_h ? client_h : needed_h;
  if (h > work_area.height) {
    h = work_area.height;
  }

  const int64_t raw_x =
      static_cast<int64_t>(browser_client.x) +
      (static_cast<int64_t>(client_w) - static_cast<int64_t>(w)) / 2;
  const int64_t min_x = static_cast<int64_t>(work_area.x);
  const int64_t max_x = static_cast<int64_t>(work_area.x) +
                        static_cast<int64_t>(work_area.width) -
                        static_cast<int64_t>(w);
  int64_t clamped_x = raw_x;
  if (clamped_x < min_x) {
    clamped_x = min_x;
  }
  if (clamped_x > max_x) {
    clamped_x = max_x;
  }

  const int64_t raw_y =
      static_cast<int64_t>(browser_client.y) +
      (static_cast<int64_t>(client_h) - static_cast<int64_t>(h)) / 2;
  const int64_t min_y = static_cast<int64_t>(work_area.y);
  const int64_t max_y = static_cast<int64_t>(work_area.y) +
                        static_cast<int64_t>(work_area.height) -
                        static_cast<int64_t>(h);
  int64_t clamped_y = raw_y;
  if (clamped_y < min_y) {
    clamped_y = min_y;
  }
  if (clamped_y > max_y) {
    clamped_y = max_y;
  }

  return FloatingOverlayRect{SaturatingInt64ToInt(clamped_x),
                             SaturatingInt64ToInt(clamped_y), w, h};
}

inline constexpr bool ShouldAutoDismissOverlayOnFocusLoss(
    bool is_popup,
    bool is_floating_boost) {
  (void)is_popup;
  return !is_floating_boost;
}

inline constexpr bool ShouldUseFloatingWindowStyle(
    bool is_popup,
    bool is_floating_boost,
    bool is_mru_switcher = false) {
  return is_popup || is_floating_boost || is_mru_switcher;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_FLOATING_POLICY_H_
