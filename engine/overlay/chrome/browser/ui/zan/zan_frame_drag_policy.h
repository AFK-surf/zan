#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FRAME_DRAG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FRAME_DRAG_POLICY_H_

namespace zan {

// Pure C++20 policy deciding whether a point in MultiContentsView local DIP
// coordinates should be treated as HTCAPTION (window drag) in Zan's inset
// frame. Zero Chromium header dependencies so offline ASan/UBSan tests compile
// and exercise the exact production logic.

struct FrameDragRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;

  constexpr bool empty() const noexcept { return w <= 0 || h <= 0; }

  constexpr bool contains(int px, int py) const noexcept {
    return !empty() && px >= x && px < x + w && py >= y && py < y + h;
  }
};

struct FrameDragInput {
  bool shell_enabled = false;
  bool is_normal_type = false;
  bool is_member_browser = false;
  bool is_fullscreen = false;
  bool drop_target_visible = false;
  bool widget_owned_by_anchor_hit = false;
  bool active_is_placeholder = false;
  bool empty_ntp_mounted = false;
  bool empty_ntp_drag_hit = false;
  bool has_sidebar_resize_gap = false;
  bool is_in_split = false;
  bool has_split_resize_area = false;
  int point_x = 0;
  int point_y = 0;
  FrameDragRect mcv_bounds{};
  FrameDragRect start_card_rect{};
  FrameDragRect end_card_rect{};
  FrameDragRect sidebar_resize_gap_rect{};
  FrameDragRect split_resize_area_rect{};
};

// Returns true when `BrowserView::NonClientHitTest` should return `HTCAPTION`
// for a point inside `MultiContentsView`:
// - Only in normal, non-member, non-fullscreen Zan windows while no split
//   drop-target preview or anchored child widget covers the point.
// - Never steals `sidebar_resize_gap` (8 DIP sidebar width grip when owned by
//   MultiContentsView) or split view's `resize_area_` divider. When the docked
//   left Arc sidebar claims the 8 DIP leading gap into VerticalTabStripRegionView,
//   MultiContentsView starts at the web card's leading edge (`start_card_rect.x == 0`,
//   `has_sidebar_resize_gap == false`) and the remaining 3 outer borders still drag.
// - All 8 DIP frame border gutters (top, right, bottom, left) around the
//   active web card (or both split cards) return true.
// - In empty placeholder state (`active_is_placeholder && !is_in_split`):
//   - A texture reports its background strips, excluding the command bar.
//   - When the native Invar `ntp` surface is mounted over `start_card_rect`,
//     clicks inside `start_card_rect` stay `HTCLIENT` so the `ntp` surface
//     handles its search input, suggestion rows, and `moves_window(true)`
//     background drag natively; the surrounding 8 DIP frame border gutters
//     return true (`HTCAPTION`).
//   - When falling back to `ZanEmptyCanvasView` (`!empty_ntp_mounted`), every
//     pixel inside `mcv_bounds` outside `sidebar_resize_gap` returns true
//     (`HTCAPTION`).
constexpr bool ShouldTreatMultiContentsPointAsWindowCaption(
    const FrameDragInput& in) noexcept {
  if (!in.shell_enabled || !in.is_normal_type || in.is_member_browser ||
      in.is_fullscreen || in.drop_target_visible ||
      in.widget_owned_by_anchor_hit) {
    return false;
  }
  if (!in.mcv_bounds.contains(in.point_x, in.point_y)) {
    return false;
  }
  if (in.has_sidebar_resize_gap &&
      in.sidebar_resize_gap_rect.contains(in.point_x, in.point_y)) {
    return false;
  }
  if (in.is_in_split && in.has_split_resize_area &&
      in.split_resize_area_rect.contains(in.point_x, in.point_y)) {
    return false;
  }
  if (in.active_is_placeholder && !in.is_in_split) {
    return !in.empty_ntp_mounted ||
           !in.start_card_rect.contains(in.point_x, in.point_y) ||
           in.empty_ntp_drag_hit;
  }
  if (in.start_card_rect.contains(in.point_x, in.point_y)) {
    return false;
  }
  if (in.is_in_split && in.end_card_rect.contains(in.point_x, in.point_y)) {
    return false;
  }
  return true;
}

// On Windows (`BrowserFrameViewWin::NonClientHitTest`), upstream Chromium only
// lets `HTTOP` override a client-view hit; diagonal `HTTOPLEFT`/`HTTOPRIGHT`
// corners (16 DIP wide) would be eaten when `BrowserView::NonClientHitTest`
// returns `HTCAPTION` for the top 8 DIP inset border. Keep top and both top
// diagonal resize corners winning over `HTCAPTION` whenever the window is not
// maximized.
constexpr bool ShouldPreferWindowTopResizeOverClientHit(
    bool shell_enabled,
    bool is_maximized,
    int frame_component,
    int window_component,
    int ht_caption,
    int ht_top,
    int ht_top_left,
    int ht_top_right) noexcept {
  if (is_maximized) {
    return false;
  }
  if (window_component == ht_top) {
    return true;
  }
  return shell_enabled && frame_component == ht_caption &&
         (window_component == ht_top_left || window_component == ht_top_right);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FRAME_DRAG_POLICY_H_
