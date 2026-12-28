#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TIP_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TIP_POLICY_H_

#include <cstdint>

namespace zan {

// Pure C++20 placement & capability policy for the Space switcher tooltip
// floating popup (`kind = "space_tip"`). Zero Chromium dependencies so it can
// be unit-tested offline on Linux, macOS, and Windows.

inline constexpr int kSpaceTipPadDip = 12;
inline constexpr int kSpaceTipCardHeightDip = 32;
inline constexpr int kSpaceTipOffsetDip = 6;
inline constexpr int kSpaceTipMinCardWidthDip = 32;
inline constexpr int kSpaceTipMaxCardWidthDip = 320;

struct SpaceTipRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;

  constexpr bool empty() const { return w <= 0 || h <= 0; }
  constexpr bool operator==(const SpaceTipRect&) const = default;
};

struct SpaceTipPlacement {
  SpaceTipRect popup_screen;
  int anchor_in_popup_x = 0;
  int anchor_in_popup_w = 0;
  int max_card_w = kSpaceTipMaxCardWidthDip;
  int pad = kSpaceTipPadDip;
  bool place_above = true;

  constexpr bool valid() const { return !popup_screen.empty(); }
};

namespace detail {

inline constexpr int SpaceTipMin(int a, int b) { return a < b ? a : b; }
inline constexpr int SpaceTipMax(int a, int b) { return a > b ? a : b; }
inline constexpr int SpaceTipClamp(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace detail

// Whether the Space tooltip should use the native floating glass popup instead
// of the in-sidebar opaque fallback.
inline constexpr bool ShouldUseSpaceTipPopup(bool shell_enabled,
                                             uint32_t loader_caps,
                                             uint32_t cap_space_tip) {
  return shell_enabled && (loader_caps & cap_space_tip) != 0;
}

// Computes the screen-space bounds of the transparent click-through popup
// window and the anchor's X span inside it. The popup window adds
// `kSpaceTipPadDip` on all 4 sides for the outer drop shadow, while the UI
// clips the native OS glass (`set_window_backdrop_rect`) tightly to the inner
// 32pt capsule.
inline constexpr SpaceTipPlacement ComputeSpaceTipPlacement(
    SpaceTipRect anchor_screen,
    SpaceTipRect work_area_screen,
    int requested_max_card_w,
    bool prefer_top = true) {
  SpaceTipPlacement out;
  if (anchor_screen.empty() || work_area_screen.empty()) {
    return out;
  }

  const int pad = kSpaceTipPadDip;
  const int card_h = kSpaceTipCardHeightDip;
  const int offset = kSpaceTipOffsetDip;
  const int clamped_card_w = detail::SpaceTipClamp(
      requested_max_card_w > 0 ? requested_max_card_w : kSpaceTipMaxCardWidthDip,
      kSpaceTipMinCardWidthDip, kSpaceTipMaxCardWidthDip);

  const int desired_w = clamped_card_w + 2 * pad;
  const int popup_w = detail::SpaceTipMin(desired_w, work_area_screen.w);
  const int popup_h = card_h + 2 * pad;
  if (popup_w <= 2 * pad || popup_h <= 0) {
    return out;
  }

  const int anchor_cx = anchor_screen.x + anchor_screen.w / 2;
  const int min_x = work_area_screen.x;
  const int max_x =
      detail::SpaceTipMax(min_x, work_area_screen.x + work_area_screen.w - popup_w);
  const int popup_x = detail::SpaceTipClamp(anchor_cx - popup_w / 2, min_x, max_x);

  const int top_y = anchor_screen.y - offset - card_h - pad;
  const int bot_y = anchor_screen.y + anchor_screen.h + offset - pad;
  const bool top_fits = (top_y + pad) >= work_area_screen.y;
  const bool bot_fits =
      (bot_y + pad + card_h) <= (work_area_screen.y + work_area_screen.h);

  bool place_above = prefer_top;
  int popup_y = top_y;
  if (prefer_top) {
    if (top_fits) {
      place_above = true;
      popup_y = top_y;
    } else if (bot_fits) {
      place_above = false;
      popup_y = bot_y;
    } else {
      place_above = true;
      const int min_y = work_area_screen.y - pad;
      const int max_y = detail::SpaceTipMax(
          min_y, work_area_screen.y + work_area_screen.h - popup_h + pad);
      popup_y = detail::SpaceTipClamp(top_y, min_y, max_y);
    }
  } else {
    if (bot_fits) {
      place_above = false;
      popup_y = bot_y;
    } else if (top_fits) {
      place_above = true;
      popup_y = top_y;
    } else {
      place_above = false;
      const int min_y = work_area_screen.y - pad;
      const int max_y = detail::SpaceTipMax(
          min_y, work_area_screen.y + work_area_screen.h - popup_h + pad);
      popup_y = detail::SpaceTipClamp(bot_y, min_y, max_y);
    }
  }

  out.popup_screen = SpaceTipRect{popup_x, popup_y, popup_w, popup_h};
  out.anchor_in_popup_x = anchor_screen.x - popup_x;
  out.anchor_in_popup_w = anchor_screen.w;
  out.max_card_w = detail::SpaceTipMax(kSpaceTipMinCardWidthDip, popup_w - 2 * pad);
  out.pad = pad;
  out.place_above = place_above;
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TIP_POLICY_H_
