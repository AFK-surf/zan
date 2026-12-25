#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_POLICY_H_

#include <climits>
#include <cmath>
#include <cstdint>
#include <string_view>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {

inline constexpr std::string_view kDrmInvarSurfaceKind = "drm_container";

// Window property registered on the top-level browser HWND for the auto-hidden
// flyout sidebar (shared contract with `zan_invar_view_win.cc:kFlyoutProperty`).
inline constexpr wchar_t kDrmWinFlyoutSidebarProp[] = L"Zan.FlyoutSidebar";

struct DrmInvarPixelRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool operator==(const DrmInvarPixelRect&) const = default;
};

struct DrmWinPlaceDecision {
  bool show = false;
  bool insert_after_flyout = false;
  bool no_zorder = false;

  bool operator==(const DrmWinPlaceDecision&) const = default;
};

namespace detail {

inline int ClampRoundToInt(double v) {
  if (!std::isfinite(v)) {
    return 0;
  }
  constexpr double kMinInt = static_cast<double>(INT_MIN);
  constexpr double kMaxInt = static_cast<double>(INT_MAX);
  if (v <= kMinInt) {
    return INT_MIN;
  }
  if (v >= kMaxInt) {
    return INT_MAX;
  }
  return static_cast<int>(std::lround(v));
}

inline int EdgeExtentToPixels(int origin_dip,
                              double origin_px_d,
                              int origin_px,
                              int extent_dip,
                              double scale) {
  if (extent_dip <= 0) {
    return 0;
  }
  const double far_d =
      (static_cast<double>(origin_dip) + static_cast<double>(extent_dip)) *
      scale;
  constexpr double kMinInt = static_cast<double>(INT_MIN);
  constexpr double kMaxInt = static_cast<double>(INT_MAX);
  if (std::isfinite(origin_px_d) && std::isfinite(far_d) &&
      origin_px_d > kMinInt && origin_px_d < kMaxInt && far_d > kMinInt &&
      far_d < kMaxInt) {
    const int far_px = ClampRoundToInt(far_d);
    const int64_t diff =
        static_cast<int64_t>(far_px) - static_cast<int64_t>(origin_px);
    if (diff <= 0) {
      return 0;
    }
    return diff > INT_MAX ? INT_MAX : static_cast<int>(diff);
  }
  const int raw = ClampRoundToInt(static_cast<double>(extent_dip) * scale);
  return raw > 0 ? raw : 0;
}

}  // namespace detail

// Converts top-left DIP bounds to physical pixels for Win32 `SetWindowPos`
// using edge-based rounding (`right = round((x + w) * scale)`) so fractional
// DPI does not drift right/bottom edges by 1px. Uses live window `dpi` when
// non-zero; otherwise falls back to `bounds.device_scale_factor` (or 1.0 if
// non-finite or non-positive). Negative sizes clamp to 0.
inline DrmInvarPixelRect DrmDipToWinPixels(const DrmContainerBounds& bounds,
                                           uint32_t dpi) {
  const double scale =
      dpi != 0 ? (static_cast<double>(dpi) / 96.0)
               : ((std::isfinite(bounds.device_scale_factor) &&
                   bounds.device_scale_factor > 0.0f)
                      ? static_cast<double>(bounds.device_scale_factor)
                      : 1.0);
  const double left_d = static_cast<double>(bounds.x) * scale;
  const double top_d = static_cast<double>(bounds.y) * scale;
  const int left = detail::ClampRoundToInt(left_d);
  const int top = detail::ClampRoundToInt(top_d);
  return DrmInvarPixelRect{
      .x = left,
      .y = top,
      .width = detail::EdgeExtentToPixels(bounds.x, left_d, left, bounds.width,
                                          scale),
      .height = detail::EdgeExtentToPixels(bounds.y, top_d, top, bounds.height,
                                           scale),
  };
}

// Decides Win32 `SetWindowPos` show/hide and Z-order policy so an active
// auto-hidden flyout sidebar stays above the DRM child HWND, matching
// `zan_invar_view_win.cc` (`IsWindowVisible(flyout)` required).
inline constexpr DrmWinPlaceDecision ComputeDrmWinPlaceDecision(
    bool visible,
    bool flyout_exists,
    bool flyout_is_not_self,
    bool flyout_is_window,
    bool flyout_same_parent,
    bool flyout_is_visible) {
  if (!visible) {
    return DrmWinPlaceDecision{
        .show = false,
        .insert_after_flyout = false,
        .no_zorder = true,
    };
  }
  const bool below_flyout = flyout_exists && flyout_is_not_self &&
                            flyout_is_window && flyout_same_parent &&
                            flyout_is_visible;
  return DrmWinPlaceDecision{
      .show = true,
      .insert_after_flyout = below_flyout,
      .no_zorder = false,
  };
}

// Mixed-version safety gate: an older UI library without
// `ZAN_INVAR_CAP_DRM_CONTAINER` or without any required surface symbol causes
// `ZanDrmInvarSurface::Create` to fail open to Chromium.
inline constexpr bool DrmInvarSurfaceCapsReady(uint32_t capabilities,
                                               bool has_attach_ex,
                                               bool has_detach,
                                               bool has_push_snapshot,
                                               bool has_native_view) {
  return (capabilities & ZAN_INVAR_CAP_DRM_CONTAINER) != 0 && has_attach_ex &&
         has_detach && has_push_snapshot && has_native_view;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_POLICY_H_
