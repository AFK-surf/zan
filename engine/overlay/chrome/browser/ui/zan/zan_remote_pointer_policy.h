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

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_POINTER_POLICY_H_
