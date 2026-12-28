#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTENT_WINDOW_DRAG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTENT_WINDOW_DRAG_POLICY_H_

namespace zan {

// Pure C++20 policy and state machine for Arc-style window dragging from the
// top strip of web content (DOM pages and full-viewport <canvas> apps alike).
//
// Core mechanism (verified against real Arc's WindowContentGrabber):
// 1. Only activates inside the top `kContentWindowDragStripHeightDip` strip of
//    a top-aligned web pane (`RenderWidgetHostView`) when the OS cursor is the
//    default arrow cursor (`NSCursor.arrowCursor` on macOS / `IDC_ARROW` on
//    Windows). Hovering any interactive DOM or <canvas> element switches the
//    cursor away from the default arrow, so interactive controls are never
//    hijacked.
// 2. On primary left mouse down, enters `pending` state and ALWAYS passes the
//    event through to the page so single clicks never get swallowed.
// 3. Only when left-mouse-dragged beyond `kContentWindowDragThresholdDip` while
//    the cursor is still the default arrow does it consume the drag event and
//    hand off native window dragging (`performWindowDragWithEvent:` on macOS,
//    `WM_NCLBUTTONDOWN`/`HTCAPTION` on Windows).
//
// Zero Chromium header dependencies so offline ASan/UBSan tests compile and
// exercise the exact production logic.

constexpr int kContentWindowDragStripHeightDip = 40;
constexpr int kContentWindowDragMaxTopInsetDip = 16;
constexpr double kContentWindowDragThresholdDip = 2.0;

struct ContentWindowDragRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;

  constexpr bool empty() const noexcept { return w <= 0 || h <= 0; }

  constexpr bool contains(int px, int py) const noexcept {
    return !empty() && px >= x && px < x + w && py >= y && py < y + h;
  }
};

struct ContentWindowDragStartInput {
  bool window_movable = false;
  bool is_normal_window = false;
  bool overlay_or_modal_open = false;
  bool is_empty_ntp = false;
  bool is_left_button_only = false;
  bool hit_web_content = false;
  bool is_arrow_cursor = false;
  int click_count = 1;
  int point_x = 0;
  int point_y = 0;
  // Bounds of the hit web content pane (RenderWidgetHostView) in the same
  // top-down DIP coordinate space as `viewport_bounds` and `(point_x, point_y)`.
  ContentWindowDragRect pane_bounds{};
  // Bounds of the browser's MultiContentsView viewport in the same coordinate
  // space. Used to exclude bottom-docked DevTools panes whose top edge is far
  // below the top of the main viewport.
  ContentWindowDragRect viewport_bounds{};
  int strip_height_dip = kContentWindowDragStripHeightDip;
  int max_top_inset_dip = kContentWindowDragMaxTopInsetDip;
};

constexpr bool CanStartContentWindowDrag(
    const ContentWindowDragStartInput& in) noexcept {
  if (!in.window_movable || !in.is_normal_window || in.overlay_or_modal_open ||
      in.is_empty_ntp || !in.is_left_button_only || !in.hit_web_content ||
      !in.is_arrow_cursor || in.click_count != 1) {
    return false;
  }
  if (in.strip_height_dip <= 0 || in.max_top_inset_dip < 0) {
    return false;
  }
  if (in.pane_bounds.empty() || in.viewport_bounds.empty()) {
    return false;
  }
  if (!in.viewport_bounds.contains(in.point_x, in.point_y) ||
      !in.pane_bounds.contains(in.point_x, in.point_y)) {
    return false;
  }
  // Reject panes anchored far below the viewport top (e.g., bottom-docked
  // DevTools) while allowing normal inset frame margins (e.g., 8 DIP).
  const int pane_top_offset = in.pane_bounds.y - in.viewport_bounds.y;
  if (pane_top_offset < 0 || pane_top_offset > in.max_top_inset_dip) {
    return false;
  }
  const int local_y = in.point_y - in.pane_bounds.y;
  return local_y >= 0 && local_y < in.strip_height_dip;
}

enum class ContentWindowDragAction {
  kPassThrough,
  kStartWindowDrag,
};

class ContentWindowDragStateMachine {
 public:
  constexpr bool is_pending() const noexcept { return pending_; }

  constexpr void Reset() noexcept {
    pending_ = false;
    accum_dx_ = 0.0;
    accum_dy_ = 0.0;
  }

  // Always returns kPassThrough so clicks are never swallowed.
  constexpr ContentWindowDragAction OnMouseDown(
      const ContentWindowDragStartInput& in) noexcept {
    Reset();
    if (CanStartContentWindowDrag(in)) {
      pending_ = true;
    }
    return ContentWindowDragAction::kPassThrough;
  }

  constexpr ContentWindowDragAction OnMouseDragged(
      double delta_x,
      double delta_y,
      bool cursor_still_arrow,
      double threshold_dip = kContentWindowDragThresholdDip) noexcept {
    if (!pending_) {
      return ContentWindowDragAction::kPassThrough;
    }
    if (!cursor_still_arrow) {
      Reset();
      return ContentWindowDragAction::kPassThrough;
    }
    accum_dx_ += delta_x;
    accum_dy_ += delta_y;
    const double threshold = threshold_dip > 0.0 ? threshold_dip : 0.0;
    const double dist_sq = accum_dx_ * accum_dx_ + accum_dy_ * accum_dy_;
    if (dist_sq > threshold * threshold) {
      Reset();
      return ContentWindowDragAction::kStartWindowDrag;
    }
    return ContentWindowDragAction::kPassThrough;
  }

  constexpr ContentWindowDragAction OnMouseUp() noexcept {
    Reset();
    return ContentWindowDragAction::kPassThrough;
  }

  constexpr void OnWindowFocusLost() noexcept { Reset(); }

 private:
  bool pending_ = false;
  double accum_dx_ = 0.0;
  double accum_dy_ = 0.0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTENT_WINDOW_DRAG_POLICY_H_
