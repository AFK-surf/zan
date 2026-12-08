#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_

#include <cmath>
#include <cstdint>
#include <string>

namespace zan {

// Physical pixel rectangle computed by shared-endpoint rounding so adjacent
// Views/HWNDs never open a 1px seam on fractional DPI (e.g. 150% odd DIPs).
struct ScaledPixelRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

inline ScaledPixelRect ComputeScaledChildRect(int dip_x,
                                              int dip_y,
                                              int dip_w,
                                              int dip_h,
                                              double scale) {
  if (dip_w <= 0 || dip_h <= 0 || scale <= 0.0) {
    return ScaledPixelRect{0, 0, 0, 0};
  }
  const int x0 = static_cast<int>(std::lround(static_cast<double>(dip_x) * scale));
  const int y0 = static_cast<int>(std::lround(static_cast<double>(dip_y) * scale));
  const int x1 =
      static_cast<int>(std::lround(static_cast<double>(dip_x + dip_w) * scale));
  const int y1 =
      static_cast<int>(std::lround(static_cast<double>(dip_y + dip_h) * scale));
  return ScaledPixelRect{x0, y0, x1 > x0 ? (x1 - x0) : 0,
                         y1 > y0 ? (y1 - y0) : 0};
}

// Minimum visible width (DIP) for mounting/showing ZanShellView; below this
// threshold (0 DIP collapsed / mid-collapse tail), the child HWND is hidden so
// no truncated rail or stray click surface remains.
inline constexpr int kZanMinVisibleSidebarWidthDip = 80;

// Inner left-edge hover trigger strip width (DIP) when the sidebar is hidden.
inline constexpr int kZanLeftEdgeHoverTriggerWidthDip = 2;

inline bool ShouldShowSidebarShell(int region_width_dip, bool is_member) {
  return !is_member && region_width_dip >= kZanMinVisibleSidebarWidthDip;
}

// Occupied docked width reported to overlay surfaces (Command Bar / Omnibox /
// Tab Search) for centering. Collapsed or flyout states occupy 0 DIP of the
// page, so overlays center on the full page rather than shifting right by
// half the uncollapsed width.
inline int OccupiedSidebarWidthDip(bool is_collapsed, int uncollapsed_width_dip) {
  if (is_collapsed || uncollapsed_width_dip <= 0) {
    return 0;
  }
  return uncollapsed_width_dip;
}

inline bool IsPointInLeftEdgeTrigger(int x_dip,
                                     int y_dip,
                                     int view_height_dip,
                                     bool has_mouse_button_down) {
  if (has_mouse_button_down || view_height_dip <= 0) {
    return false;
  }
  return x_dip >= 0 && x_dip < kZanLeftEdgeHoverTriggerWidthDip && y_dip >= 0 &&
         y_dip < view_height_dip;
}

// Luminance-matched foreground (0xAARRGGBB) and subtle bottom hairline border
// for the Windows hover-reveal compact topbar given a Space frame background.
inline uint32_t PickCompactHeaderForegroundArgb(uint32_t bg_argb) {
  const int r = static_cast<int>((bg_argb >> 16) & 0xFFu);
  const int g = static_cast<int>((bg_argb >> 8) & 0xFFu);
  const int b = static_cast<int>(bg_argb & 0xFFu);
  const int luma = r * 299 + g * 587 + b * 114;
  return luma >= 128000 ? 0xFF1C1B1Au : 0xFFF2F0EEu;
}

inline uint32_t PickCompactHeaderBorderArgb(uint32_t bg_argb) {
  const uint32_t fg = PickCompactHeaderForegroundArgb(bg_argb);
  return (fg & 0x00FFFFFFu) | 0x1A000000u;
}

// Coalescing & deduplication policy for snapshot pushes (sidebar & overlay).
// Coalesced bursts (e.g. OnTabChangedAt during heavy page loads) mark pending
// and flush at most once per timer tick; identical serialized JSON is dropped.
struct ZanSnapshotGate {
  bool pending_coalesced = false;
  std::string last_pushed_json;

  // Returns true if the caller should arm the 16ms coalesce timer.
  bool RequestCoalesced() {
    if (pending_coalesced) {
      return false;
    }
    pending_coalesced = true;
    return true;
  }

  void ClearPending() { pending_coalesced = false; }

  // Returns true if `encoded_json` differs from the last pushed payload and
  // should be transmitted to the native surface.
  bool ShouldPush(const std::string& encoded_json) {
    pending_coalesced = false;
    if (encoded_json.empty() || encoded_json == last_pushed_json) {
      return false;
    }
    last_pushed_json = encoded_json;
    return true;
  }

  void Reset() {
    pending_coalesced = false;
    last_pushed_json.clear();
  }
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
