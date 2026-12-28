#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_CORNER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_CORNER_POLICY_H_

#include <algorithm>
#include <cmath>
#include <optional>

namespace zan {

// AppKit reports points. A valid zero (a square window) takes precedence
// over Chromium's estimate, just like a positive system radius.
inline double OverlayCornerRadius(bool is_popup,
                                  bool is_fullscreen,
                                  std::optional<double> system_radius,
                                  double frame_radius,
                                  double scale,
                                  double short_side) {
  if (is_popup || is_fullscreen || !std::isfinite(short_side) || short_side <= 0)
    return 0;
  const bool measured = system_radius && std::isfinite(*system_radius) &&
                        *system_radius >= 0;
  const double radius = measured ? *system_radius : frame_radius;
  if (!std::isfinite(radius) || radius <= 0)
    return 0;

  // At 1x on macOS 27 a continuous clip at the reported radius still
  // covers two transparent pixels per corner. The closest alpha match
  // in a quarter-pixel sweep was 0.75 physical pixels further in.
  const double adjustment =
      measured && std::isfinite(scale) && scale >= 1 ? 0.75 / scale : 0;
  return std::min(radius + adjustment, short_side / 2);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_CORNER_POLICY_H_
