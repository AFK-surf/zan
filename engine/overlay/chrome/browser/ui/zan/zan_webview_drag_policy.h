#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WEBVIEW_DRAG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WEBVIEW_DRAG_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

// Pure, Chromium-free hit-testing, hysteresis, and drop-action planning for
// dragging a sidebar tab over the WebView's outer 25% edges (Zen-parity Split
// View via native MultiContentsView::drop_target_view_), its middle 50% (Arc:
// accent frame around the page, let go activates the tab), another Zan
// window, or outside the window (Tab Tear-off into a new window).

inline constexpr double kWebViewSplitEdgeRatio = 0.25;
inline constexpr double kWebViewSplitEdgeHysteresisDip = 18.0;
inline constexpr double kTabTearOffMarginDip = 28.0;

enum class WebViewDragZone {
  kSidebar,
  kWebViewLeft,
  kWebViewRight,
  kWebViewBlocked,
  kWebViewCenter,
  kOtherWindow,
  kDetachNewWindow,
  kCancel,
};

inline std::string_view WebViewDragZoneToString(WebViewDragZone zone) {
  switch (zone) {
    case WebViewDragZone::kSidebar: return "sidebar";
    case WebViewDragZone::kWebViewLeft: return "webview_left";
    case WebViewDragZone::kWebViewRight: return "webview_right";
    case WebViewDragZone::kWebViewBlocked: return "webview_blocked";
    case WebViewDragZone::kWebViewCenter: return "webview_center";
    case WebViewDragZone::kOtherWindow: return "other_window";
    case WebViewDragZone::kDetachNewWindow: return "detach_new_window";
    case WebViewDragZone::kCancel: return "cancel";
  }
  return "cancel";
}

struct WebViewDragPoint {
  double x = 0.0;
  double y = 0.0;
};

struct WebViewDragRect {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;

  bool IsEmpty() const { return !std::isfinite(w) || !std::isfinite(h) || w <= 0.0 || h <= 0.0; }
  bool Contains(double px, double py) const {
    return !IsEmpty() && std::isfinite(px) && std::isfinite(py) &&
           px >= x && px < x + w && py >= y && py < y + h;
  }
  bool Contains(const WebViewDragPoint& p) const { return Contains(p.x, p.y); }
  bool IsOutsideByAtLeast(double px, double py, double margin) const {
    if (IsEmpty() || !std::isfinite(px) || !std::isfinite(py)) return false;
    const double m = std::max(0.0, margin);
    const double dx = std::max(0.0, std::max(x - px, px - (x + w)));
    const double dy = std::max(0.0, std::max(y - py, py - (y + h)));
    return dx >= m || dy >= m;
  }
};

// Eligibility refers to the visible host and its *current* profile. Never
// switch a destination to an inactive profile merely because it has one.
struct TearInWindowState {
  bool self = false;
  bool normal = false;
  bool member = false;
  bool closing = false;
  bool visible = false;
  // Even between two OTR windows, a pointer hover must not expose a
  // private window's active title on another window's drag card.
  bool off_the_record = false;
  bool same_profile = false;
};

inline bool CanTearInto(const TearInWindowState& w) {
  return !w.self && w.normal && !w.member && !w.closing && w.visible &&
         !w.off_the_record && w.same_profile;
}

struct WebViewDragOtherWindow {
  std::string window_id;
  std::string title;
  WebViewDragRect bounds_screen;
  WebViewDragRect sidebar_screen = {};
};

struct WebViewDragZoneInput {
  WebViewDragPoint cursor_screen;
  WebViewDragRect browser_client_screen;
  WebViewDragRect sidebar_screen;
  WebViewDragRect webview_screen;
  WebViewDragZone prev_zone = WebViewDragZone::kSidebar;
  bool can_split_with_active = false;
  // The dragged tab is already the active one: the middle has nothing to do.
  bool source_is_active = false;
  bool can_detach_to_new_window = false;
  bool occluded_by_other_local_window = false;
  std::vector<WebViewDragOtherWindow> other_windows;
  double edge_hysteresis_dip = kWebViewSplitEdgeHysteresisDip;
  double tear_off_margin_dip = kTabTearOffMarginDip;
};

struct WebViewDragZoneResult {
  WebViewDragZone zone = WebViewDragZone::kCancel;
  std::string target_window_id;
  std::string target_window_title;
};

inline WebViewDragZoneResult PlanWebViewDragZone(const WebViewDragZoneInput& in) {
  WebViewDragZoneResult out;
  if (in.occluded_by_other_local_window || !std::isfinite(in.cursor_screen.x) ||
      !std::isfinite(in.cursor_screen.y)) {
    out.zone = WebViewDragZone::kCancel;
    return out;
  }
  // Native hit testing supplies unobscured candidates front to back. A
  // foreground destination can overlap the source (including its sidebar).
  for (const auto& win : in.other_windows) {
    if (!win.window_id.empty() &&
        (win.bounds_screen.Contains(in.cursor_screen) ||
         win.sidebar_screen.Contains(in.cursor_screen))) {
      out.zone = WebViewDragZone::kOtherWindow;
      out.target_window_id = win.window_id;
      out.target_window_title = win.title;
      return out;
    }
  }
  if (in.sidebar_screen.Contains(in.cursor_screen)) {
    out.zone = WebViewDragZone::kSidebar;
    return out;
  }
  if (in.webview_screen.Contains(in.cursor_screen)) {
    const double left_edge =
        in.webview_screen.x + in.webview_screen.w * kWebViewSplitEdgeRatio;
    const double right_edge =
        in.webview_screen.x + in.webview_screen.w * (1.0 - kWebViewSplitEdgeRatio);
    // Clamp hysteresis so left (<=0.40*w) and right (>=0.60*w) bands never overlap.
    const double hyst = std::min(std::max(0.0, in.edge_hysteresis_dip),
                                 in.webview_screen.w * 0.15);
    const bool in_left =
        in.cursor_screen.x < left_edge ||
        (in.prev_zone == WebViewDragZone::kWebViewLeft &&
         in.cursor_screen.x < left_edge + hyst);
    const bool in_right =
        in.cursor_screen.x > right_edge ||
        (in.prev_zone == WebViewDragZone::kWebViewRight &&
         in.cursor_screen.x > right_edge - hyst);
    if (in_left || in_right) {
      if (!in.can_split_with_active) {
        out.zone = WebViewDragZone::kWebViewBlocked;
        return out;
      }
      out.zone = in_left ? WebViewDragZone::kWebViewLeft
                         : WebViewDragZone::kWebViewRight;
      return out;
    }
    out.zone = in.source_is_active ? WebViewDragZone::kCancel
                                   : WebViewDragZone::kWebViewCenter;
    return out;
  }
  if (in.browser_client_screen.Contains(in.cursor_screen)) {
    out.zone = WebViewDragZone::kCancel;
    return out;
  }
  if (in.can_detach_to_new_window &&
      in.browser_client_screen.IsOutsideByAtLeast(
          in.cursor_screen.x, in.cursor_screen.y, in.tear_off_margin_dip)) {
    out.zone = WebViewDragZone::kDetachNewWindow;
    return out;
  }
  out.zone = WebViewDragZone::kCancel;
  return out;
}

enum class WebViewDragDropActionKind {
  kNone,
  kPairLeft,
  kPairRight,
  kActivate,
  kMoveToWindow,
  kDetachNewWindow,
};

struct WebViewDragDropAction {
  WebViewDragDropActionKind kind = WebViewDragDropActionKind::kNone;
  int source_tab_id = -1;
  int target_tab_id = -1;
  std::string target_window_id;
};

inline WebViewDragDropAction PlanWebViewDragDropAction(
    WebViewDragZone zone,
    int source_tab_id,
    int active_tab_id,
    std::string_view target_window_id) {
  WebViewDragDropAction action;
  if (source_tab_id <= 0) return action;
  if ((zone == WebViewDragZone::kWebViewLeft ||
       zone == WebViewDragZone::kWebViewRight) &&
      active_tab_id > 0 && active_tab_id != source_tab_id) {
    action.kind = (zone == WebViewDragZone::kWebViewLeft)
                      ? WebViewDragDropActionKind::kPairLeft
                      : WebViewDragDropActionKind::kPairRight;
    action.source_tab_id = source_tab_id;
    action.target_tab_id = active_tab_id;
  } else if (zone == WebViewDragZone::kWebViewCenter &&
             active_tab_id != source_tab_id) {
    action.kind = WebViewDragDropActionKind::kActivate;
    action.source_tab_id = source_tab_id;
  } else if (zone == WebViewDragZone::kOtherWindow &&
             !target_window_id.empty()) {
    action.kind = WebViewDragDropActionKind::kMoveToWindow;
    action.source_tab_id = source_tab_id;
    action.target_window_id = std::string(target_window_id);
  } else if (zone == WebViewDragZone::kDetachNewWindow) {
    action.kind = WebViewDragDropActionKind::kDetachNewWindow;
    action.source_tab_id = source_tab_id;
  }
  return action;
}

// Arc's follow card: portrait over this window, landscape outside it.
inline constexpr double kDragCardPortraitW = 135.0;
inline constexpr double kDragCardPortraitH = 175.0;
inline constexpr double kDragCardLandscapeW = 210.0;
inline constexpr double kDragCardLandscapeH = 140.0;

inline constexpr int kDragThumbnailWidth = 420;
inline constexpr int kDragThumbnailHeight = 280;
inline constexpr size_t kMaxDragThumbnailUrlBytes = 64 * 1024;
inline constexpr std::string_view kDragThumbnailPrefix = "data:image/jpeg;base64,";

struct DragThumbnail {
  std::string data_url;
  int width = 0;
  int height = 0;

  bool operator==(const DragThumbnail&) const = default;
};

// Keep the page aspect ratio. A hidden view can have a surface but no
// usable bounds, in which case request the full box.
inline std::pair<int, int> PlanDragThumbnailSize(int width, int height) {
  if (width <= 0 || height <= 0) {
    return {kDragThumbnailWidth, kDragThumbnailHeight};
  }
  const double scale = std::min(static_cast<double>(kDragThumbnailWidth) / width,
                                static_cast<double>(kDragThumbnailHeight) / height);
  return {std::max(1, static_cast<int>(std::lround(width * scale))),
          std::max(1, static_cast<int>(std::lround(height * scale)))};
}

// Viz clips the selection to the available frame, including on fractional DPI.
inline bool ValidDragThumbnailSize(int width, int height) {
  return width > 0 && height > 0 && width <= kDragThumbnailWidth &&
         height <= kDragThumbnailHeight;
}

// Reserve room for the prefix and padded base64 before allocating the URL.
inline bool DragThumbnailFits(size_t jpeg_bytes) {
  return jpeg_bytes > 0 &&
         jpeg_bytes <= (kMaxDragThumbnailUrlBytes - kDragThumbnailPrefix.size()) / 4 * 3;
}

inline bool IsCurrentDragThumbnail(bool active, uint64_t current_seq,
                                   int current_tab, uint64_t seq, int tab) {
  return active && current_seq == seq && tab > 0 && current_tab == tab;
}

inline bool DragCardIsLandscape(WebViewDragZone zone) {
  return zone == WebViewDragZone::kDetachNewWindow ||
         zone == WebViewDragZone::kOtherWindow;
}

// Sidebar row geometry carried over the handover from the sidebar ghost to
// `ZanDragCardWidget`, so the floating popup opens at the exact same screen
// rect (0pt jump) and morphs smoothly into upright/landscape card shapes.
struct DragCardRowGeometry {
  double row_w = 0.0;
  double row_h = 0.0;
  double grab_x = 0.0;
  double grab_y = 0.0;

  bool IsValid() const {
    return std::isfinite(row_w) && std::isfinite(row_h) && row_w > 0.0 &&
           row_h > 0.0 && std::isfinite(grab_x) && std::isfinite(grab_y);
  }
};

struct DragCardPopupBounds {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;

  bool operator==(const DragCardPopupBounds&) const = default;
};

// Show the floating drag card whenever the pointer leaves the sidebar, OR while
// still in the sidebar when UI explicitly requests a row-handover card (row
// geometry is valid and UI emitted start/move because the ghost overflows the
// sidebar surface bounds).
inline bool ShouldShowDragCard(WebViewDragZone zone,
                               const DragCardRowGeometry& row) {
  return zone != WebViewDragZone::kSidebar || row.IsValid();
}

// Computes screen bounds for `ZanDragCardWidget`, centred on `cursor` with
// even dimensions when row geometry is supplied so `popup_w / 2 == popup_w / 2.0`
// and the grab-anchored row aligns to 0pt with the sidebar ghost at handover.
inline DragCardPopupBounds PlanDragCardPopupBounds(
    const WebViewDragPoint& cursor,
    const DragCardRowGeometry& row,
    int room_dip) {
  const int room = std::max(0, room_dip);
  const int cx = std::isfinite(cursor.x) ? static_cast<int>(std::lround(cursor.x)) : 0;
  const int cy = std::isfinite(cursor.y) ? static_cast<int>(std::lround(cursor.y)) : 0;
  if (!row.IsValid()) {
    const int w = static_cast<int>(kDragCardLandscapeW) + 2 * room;
    const int h = static_cast<int>(kDragCardPortraitH) + 2 * room;
    return {cx - w / 2, cy - h / 2, w, h};
  }
  const double rw = std::clamp(row.row_w, 1.0, 640.0);
  const double rh = std::clamp(row.row_h, 1.0, 160.0);
  const double gx = std::clamp(row.grab_x, 0.0, rw);
  const double gy = std::clamp(row.grab_y, 0.0, rh);
  const double max_rx = std::max({gx, rw - gx, kDragCardLandscapeW / 2.0});
  const double max_ry = std::max({gy, rh - gy, kDragCardPortraitH / 2.0});
  const int half_w = static_cast<int>(std::ceil(max_rx)) + room;
  const int half_h = static_cast<int>(std::ceil(max_ry)) + room;
  return {cx - half_w, cy - half_h, 2 * half_w, 2 * half_h};
}

// Where a torn-off tab's new window opens: `w`x`h` (shrunk to fit) with its
// top-left where the landscape card's was (centred on the cursor), kept
// whole inside the drop display's work area.
inline WebViewDragRect PlanTearOffWindowBounds(const WebViewDragPoint& cursor,
                                               double w,
                                               double h,
                                               const WebViewDragRect& work) {
  WebViewDragRect out;
  if (work.IsEmpty() || !(w > 0.0) || !(h > 0.0) ||
      !std::isfinite(cursor.x) || !std::isfinite(cursor.y)) {
    return out;
  }
  out.w = std::min(w, work.w);
  out.h = std::min(h, work.h);
  out.x = std::clamp(cursor.x - kDragCardLandscapeW / 2.0, work.x,
                     work.x + work.w - out.w);
  out.y = std::clamp(cursor.y - kDragCardLandscapeH / 2.0, work.y,
                     work.y + work.h - out.h);
  return out;
}

inline bool ShouldShowNativeDropTarget(WebViewDragZone zone, bool active) {
  return active && (zone == WebViewDragZone::kWebViewLeft ||
                    zone == WebViewDragZone::kWebViewRight ||
                    zone == WebViewDragZone::kWebViewCenter);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WEBVIEW_DRAG_POLICY_H_
