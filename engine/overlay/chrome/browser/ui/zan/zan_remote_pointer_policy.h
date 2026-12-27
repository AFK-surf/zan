#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_POINTER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_POINTER_POLICY_H_

#include <cstdint>

namespace zan {

// Off-surface sentinel coordinates forwarded when a hidden remote input view
// must keep Pion outside the collapsed sidebar (matching OnMouseExited /
// POINTER_CANCEL).
inline constexpr int kHiddenRemotePointerCoord = -1;

// One-frame delay (> 8ms Pion external-drag throttle) before emitting a
// post-collapse pointer sync so an uncovered drop zone refreshes even if the
// cursor stops moving right as the hover flyout hides.
inline constexpr int kHiddenRemotePointerSyncDelayMs = 16;

enum class HiddenRemotePointerAction {
  kNone = 0,
  kContinueHiddenGesture,
  kCancelCapture,
};

// Decides what `ZanRemoteInputViewWin` must do when `!IsDrawn()` during an
// active press. Only a real drag on a browser-shortcut-forwarding surface
// (e.g. hover-flyout sidebar) inside a live visible window continues across
// hide, matching Win32 WS_CHILD SetCapture semantics; all other hidden presses
// cancel capture so `invar` never strands a pressed button.
inline constexpr HiddenRemotePointerAction DecideHiddenRemotePointerAction(
    bool has_active_press,
    bool has_dragged,
    bool forward_shortcuts,
    bool widget_visible) {
  if (!has_active_press) {
    return HiddenRemotePointerAction::kNone;
  }
  if (has_dragged && forward_shortcuts && widget_visible) {
    return HiddenRemotePointerAction::kContinueHiddenGesture;
  }
  return HiddenRemotePointerAction::kCancelCapture;
}

// `ui::EventDispatcher::ProcessEvent` gates delivery on `View::CanAcceptEvent`,
// which defaults to `IsDrawn() && GetCanProcessEventsWithinSubtree()`. Allow
// hidden dragged/release events through only while hidden-gesture continuation
// is active so `RootView`'s active `mouse_pressed_handler_` completes the drag
// cleanly instead of dropping both moves and release.
inline constexpr bool ShouldAcceptHiddenRemotePointerEvent(
    bool has_active_press,
    bool has_dragged,
    bool forward_shortcuts,
    bool is_drag_or_release,
    bool widget_visible) {
  return is_drag_or_release &&
         DecideHiddenRemotePointerAction(has_active_press, has_dragged,
                                         forward_shortcuts, widget_visible) ==
             HiddenRemotePointerAction::kContinueHiddenGesture;
}

// Passes real view-local coordinates through untouched when the pointer is
// already outside the hidden surface (matching the verified Win32 WS_CHILD
// path); only rewrites to `kHiddenRemotePointerCoord` when the event location
// would otherwise land inside the hidden sidebar's last drawn bounds, so Pion
// does not mistake dragging over the uncovered area for re-entering the sidebar.
inline constexpr bool ShouldRewriteHiddenRemotePointerLocation(
    bool is_drawn,
    bool is_drag_or_release,
    bool point_inside_surface) {
  return !is_drawn && is_drag_or_release && point_inside_surface;
}

// When a chorded release arrives while hidden with another mouse button still
// held, cancel capture so no secondary button remains stranded in `invar` once
// `OnMouseReleased` clears `pointer_focus_.pressed`.
inline constexpr bool ShouldCancelRemainingButtonsOnHiddenRelease(
    bool is_drawn,
    uint32_t remaining_button_mask) {
  return !is_drawn && remaining_button_mask != 0u;
}

struct HiddenRemotePointerPoint {
  double x = 0.0;
  double y = 0.0;
  bool rewritten_off_surface = false;
};

// Maps a Cocoa window-space pointer location (bottom-left origin, Y-up) to
// view-local coordinates relative to the view's last drawn frame in window
// coordinates. When `!is_drawn` and the event would land inside the hidden
// surface's last drawn bounds (or no valid drawn frame was recorded), rewrites
// to `kHiddenRemotePointerCoord` so Pion does not mistake dragging over the
// uncovered webview area for re-entering the collapsed sidebar.
inline constexpr HiddenRemotePointerPoint
ResolveMacHiddenRemotePointerLocalPoint(double frame_x,
                                        double frame_y,
                                        double frame_w,
                                        double frame_h,
                                        double win_x,
                                        double win_y,
                                        bool is_drawn,
                                        bool is_drag_or_release,
                                        bool is_flipped = true) {
  const bool valid_frame = frame_w > 0.0 && frame_h > 0.0;
  const double local_x = win_x - frame_x;
  const double local_y =
      is_flipped ? (frame_y + frame_h) - win_y : win_y - frame_y;
  if (!valid_frame) {
    if (!is_drawn && is_drag_or_release) {
      return {static_cast<double>(kHiddenRemotePointerCoord),
              static_cast<double>(kHiddenRemotePointerCoord), true};
    }
    return {local_x, local_y, false};
  }
  const bool point_inside_surface =
      local_x >= 0.0 && local_x < frame_w && local_y >= 0.0 &&
      local_y < frame_h;
  if (ShouldRewriteHiddenRemotePointerLocation(is_drawn, is_drag_or_release,
                                               point_inside_surface)) {
    return {static_cast<double>(kHiddenRemotePointerCoord),
            static_cast<double>(kHiddenRemotePointerCoord), true};
  }
  return {local_x, local_y, false};
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_POINTER_POLICY_H_
