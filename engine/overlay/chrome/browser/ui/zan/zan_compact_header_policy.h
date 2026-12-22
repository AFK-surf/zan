#ifndef CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_HEADER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_HEADER_POLICY_H_

#include <cmath>

#include "chrome/browser/ui/zan/zan_frame_spacing.h"

namespace zan {

// ScreenWin::DIPToClientRect encloses the DIP rect. Round the two edges
// separately so a fractional child origin cannot leave a hit-testable row.
inline int ComputeEmptyNtpTopClipPx(int ntp_top_in_window_dip,
                                    int compact_topbar_bottom_dip,
                                    float scale_factor,
                                    int hwnd_height_px) {
  if (compact_topbar_bottom_dip <= 0 ||
      compact_topbar_bottom_dip <= ntp_top_in_window_dip ||
      hwnd_height_px <= 0 || !std::isfinite(scale_factor) || scale_factor <= 0) {
    return 0;
  }
  const double scale = scale_factor;
  const double rows = std::ceil(compact_topbar_bottom_dip * scale) -
                      std::floor(ntp_top_in_window_dip * scale);
  return rows >= hwnd_height_px ? hwnd_height_px : static_cast<int>(rows);
}


// Pure header-only geometry & interaction policy for Windows Compact Header
// (auto-reveal topbar, cursor-exit watchdog, Win11 Snap Layouts keep-open zone,
// BrowserView::ShouldDescendIntoChildForEventHandling interception, and slide
// animation offset). Kept free of Chromium headers so it compiles in offline
// C++20 unit tests.
inline constexpr int kZanCompactHeaderViewId = 0x5A414E43;  // 'ZANC'
struct CompactHeaderRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  constexpr int right() const { return x + width; }
  constexpr int bottom() const { return y + height; }
  constexpr bool IsEmpty() const { return width <= 0 || height <= 0; }
  constexpr bool Contains(int px, int py) const {
    return !IsEmpty() && px >= x && px < right() && py >= y && py < bottom();
  }
  constexpr bool operator==(const CompactHeaderRect&) const = default;
};

// Include the restored frame's 1 DIP top resize edge. For all other
// frames, start at WindowTopY().
inline constexpr int ComputeCompactMouseRevealEdgeY(int window_top_y) {
  return window_top_y == 1 ? 0 : window_top_y;
}

inline constexpr int kZanCompactTopExitOuterSlopDip = 2;

inline constexpr bool ShouldRevealCompactHeaderOnMouseHover(
    int cursor_x,
    int cursor_y,
    int window_top_y,
    const CompactHeaderRect& bar_rect,
    bool has_mouse_button_down,
    const CompactHeaderRect& empty_caption = {}) {
  if (has_mouse_button_down || bar_rect.IsEmpty()) {
    return false;
  }
  const int edge = ComputeCompactMouseRevealEdgeY(window_top_y);
  return cursor_x >= bar_rect.x && cursor_x < bar_rect.right() &&
         ((cursor_y >= edge && cursor_y < edge + kPageFrameInsetDip) ||
          empty_caption.Contains(cursor_x, cursor_y));
}

// Fast upward mouse flicks to the screen top or restored top resize border can
// skip the 8 DIP bezel and deliver kMouseExited directly; reveal when the live
// cursor rests on the top edge of an active window (without button drag).
inline constexpr bool ShouldRevealCompactHeaderOnMouseExit(
    int cursor_x,
    int cursor_y,
    int window_top_y,
    const CompactHeaderRect& bar_rect,
    bool has_mouse_button_down,
    bool window_active,
    const CompactHeaderRect& empty_caption = {}) {
  if (!window_active || has_mouse_button_down || bar_rect.IsEmpty()) {
    return false;
  }
  const int edge = ComputeCompactMouseRevealEdgeY(window_top_y);
  return ShouldRevealCompactHeaderOnMouseHover(
             cursor_x, cursor_y, window_top_y, bar_rect, has_mouse_button_down,
             empty_caption) ||
         (cursor_x >= bar_rect.x && cursor_x < bar_rect.right() &&
          cursor_y >= edge - kZanCompactTopExitOuterSlopDip && cursor_y < edge);
}

struct CompactHeaderExitInput {
  int cursor_x = 0;
  int cursor_y = 0;
  int window_top_y = 0;
  CompactHeaderRect bar_rect;
  int hide_hysteresis = 8;
  bool in_snap_layouts_zone = false;
};

// Maximum horizontal/vertical reach of the Windows 11 Snap Layouts flyout
// anchored beneath the caption button container's Maximize button.
inline constexpr int kZanSnapFlyoutLeftReachDip = 240;
inline constexpr int kZanSnapFlyoutRightReachDip = 40;
inline constexpr int kZanSnapFlyoutHeightDip = 260;

// Slide animation durations (ms) for Zen-style compact header reveal/hide.
inline constexpr int kZanCompactRevealAnimMs = 140;
inline constexpr int kZanCompactHideAnimMs = 140;

// Computes the LOGICAL (unmirrored) compact header rect in `BrowserFrameViewWin`
// coordinates from the sidebar's VISUAL rect in the frame (as returned by
// `View::ConvertRectToTarget`). Views' `GetMirroredRect()` then maps this
// logical rect to `[leading_inset, frame_w)` in LTR and `[0, frame_w - leading_inset)`
// in RTL, preventing the RTL 0-width bug where `sidebar_visual.right() == frame_w`.
inline constexpr CompactHeaderRect ComputeCompactHeaderLogicalBounds(
    int frame_width,
    int window_top_y,
    int bar_height,
    const CompactHeaderRect& sidebar_visual_in_frame,
    bool has_visible_sidebar,
    bool is_rtl,
    bool sidebar_on_right = false,
    const CompactHeaderRect& floating_card = {}) {
  if (frame_width <= 0 || bar_height <= 0) {
    return CompactHeaderRect{0, window_top_y, 0, bar_height > 0 ? bar_height : 0};
  }
  // A rail on the trailing edge sits under the caption buttons: the header
  // spans the whole window so they stay in its corner when it slides out.
  int leading_inset = 0;
  if (has_visible_sidebar && !sidebar_on_right &&
      !sidebar_visual_in_frame.IsEmpty()) {
    // Exclude the flyout's resize strip. A docked sidebar owns its seam.
    const auto& edge =
        floating_card.IsEmpty() ? sidebar_visual_in_frame : floating_card;
    const int raw_inset = is_rtl ? frame_width - edge.x : edge.right();
    leading_inset = raw_inset < 0 ? 0
                                  : (raw_inset > frame_width ? frame_width : raw_inset);
  }
  return CompactHeaderRect{leading_inset, window_top_y,
                           frame_width - leading_inset, bar_height};
}

// Mirrors a logical rect inside `frame_width` to visual frame coordinates
// (exact equivalent of `views::View::GetMirroredRect`).
inline constexpr CompactHeaderRect MirrorCompactHeaderRect(
    const CompactHeaderRect& logical,
    int frame_width,
    bool is_rtl) {
  if (!is_rtl) {
    return logical;
  }
  return CompactHeaderRect{frame_width - logical.right(), logical.y,
                           logical.width, logical.height};
}

// Returns true ONLY when the cursor moved from Maximize (HTMAXBUTTON) down into
// an external Windows 11 Snap Layouts popup directly beneath the caption strip.
// Mirrors the horizontal reach in RTL (where caption buttons sit at top-left).
// Never returns true when the cursor moves upward above the bar or stays over
// our own browser window.
inline constexpr bool IsInWin11SnapLayoutsZone(
    bool last_hovered_max_button,
    bool cursor_on_external_window,
    const CompactHeaderRect& caption_buttons_rect,
    int bar_bottom_y,
    int cursor_x,
    int cursor_y,
    bool is_rtl = false) {
  if (!last_hovered_max_button || !cursor_on_external_window ||
      caption_buttons_rect.IsEmpty()) {
    return false;
  }
  const int min_x = caption_buttons_rect.x -
                    (is_rtl ? kZanSnapFlyoutRightReachDip
                            : kZanSnapFlyoutLeftReachDip);
  const int max_x = caption_buttons_rect.right() +
                    (is_rtl ? kZanSnapFlyoutLeftReachDip
                            : kZanSnapFlyoutRightReachDip);
  return cursor_y >= bar_bottom_y &&
         cursor_y <= bar_bottom_y + kZanSnapFlyoutHeightDip &&
         cursor_x >= min_x && cursor_x <= max_x;
}

// Returns true while the revealed compact header should remain open.
// Moving the cursor above `window_top_y`, outside the horizontal span of the
// bar, or below `bar_rect.bottom() + hide_hysteresis` (outside Snap Layouts)
// returns false so the watchdog reliably hides the bar.
inline constexpr bool ShouldKeepCompactHeaderOpen(
    const CompactHeaderExitInput& in) {
  if (in.bar_rect.IsEmpty()) {
    return false;
  }
  if (in.in_snap_layouts_zone) {
    return true;
  }
  const int min_y =
      in.window_top_y > in.bar_rect.y ? in.window_top_y : in.bar_rect.y;
  const bool in_x =
      in.cursor_x >= in.bar_rect.x && in.cursor_x < in.bar_rect.right();
  const bool in_y =
      in.cursor_y >= min_y &&
      in.cursor_y <= in.bar_rect.bottom() + in.hide_hysteresis;
  return in_x && in_y;
}

// Only mouse hover sources activate the
// screen-cursor exit watchdog so `Alt+Shift+Y` keyboard toggles and top-edge
// touch reveals are never auto-dismissed by a stationary mouse cursor.
enum class CompactRevealSource {
  kNone,
  kHover,
  kEmptyPageCaptionHover,
  kKeyboard,
  kTouch,
};

inline constexpr bool ShouldRunCompactHoverExitWatchdog(
    CompactRevealSource source) {
  return source == CompactRevealSource::kHover ||
         source == CompactRevealSource::kEmptyPageCaptionHover;
}

// Children can hang below the bar. Align the last visible row to the
// same pixel grid as the inset tiles, including the restored top border.
inline constexpr int CompactSlideTravel(int bottom, int top, int grid) {
  const int extent = bottom + (top > 0 ? top : 0);
  return (extent + grid - 1) / grid * grid;
}

// Vertical translation offset (DIP) for compact header slide-in/out layer
// animation (`0` when revealed, `-bar_height` when hidden).
inline constexpr float ComputeCompactSlideOffsetY(bool revealed,
                                                  int bar_height) {
  if (revealed || bar_height <= 0) {
    return 0.0f;
  }
  return -static_cast<float>(bar_height);
}

// Height (DIP) for Windows caption buttons aligned to the native top toolbar
// so their bottom stays flush with the toolbar (and web card) in both restored
// (`top_inset=0, window_top_y=1 -> 39`) and maximized (`top_inset==window_top_y -> 40`)
// states instead of Chromium's taller `toolbar_minimum_height + 2` titlebar.
inline constexpr int ComputeTopToolbarCaptionHeight(
    int top_inset,
    int window_top_y,
    int toolbar_height = kTopToolbarHeight) {
  if (toolbar_height <= 0) {
    return 0;
  }
  const int bottom = top_inset + toolbar_height;
  return bottom > window_top_y ? bottom - window_top_y : 0;
}

// Compositor-only top clip geometry for a web card beneath a translucent
// Windows compact header (zero WebContents layout reflow, zero layer
// reparenting, zero child-layer transform mutation).
struct CompactTopbarWebClipGeometry {
  bool active = false;
  int top_inset = 0;
  // Local DIP clip rect applied directly via ui::Layer::SetClipRect on the
  // container's layer: (0, top_inset, width, height - top_inset).
  CompactHeaderRect clip_rect;

  constexpr bool operator==(const CompactTopbarWebClipGeometry&) const = default;
};

inline constexpr CompactTopbarWebClipGeometry ComputeCompactTopbarWebClip(
    int topbar_bottom_dip,
    int card_top_in_widget_dip,
    int card_width,
    int card_height,
    bool is_translucent_theme,
    bool split_drop_preview_active) {
  if (!is_translucent_theme || split_drop_preview_active ||
      topbar_bottom_dip <= 0 || card_width <= 0 || card_height <= 0) {
    return CompactTopbarWebClipGeometry{};
  }
  const int raw_inset = topbar_bottom_dip - card_top_in_widget_dip;
  const int clamped = raw_inset < 0
                          ? 0
                          : (raw_inset > card_height ? card_height : raw_inset);
  if (clamped <= 0 || clamped >= card_height) {
    return CompactTopbarWebClipGeometry{};
  }
  return CompactTopbarWebClipGeometry{
      /*active=*/true,
      /*top_inset=*/clamped,
      /*clip_rect=*/
      CompactHeaderRect{0, clamped, card_width, card_height - clamped},
  };
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_HEADER_POLICY_H_
