#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MAC_HIDDEN_POINTER_DRAG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MAC_HIDDEN_POINTER_DRAG_H_

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>

#include <cstdint>

#include "chrome/browser/ui/zan/zan_remote_pointer_policy.h"

namespace zan {

// INFRA-WORKAROUND(invar): AppKit drops mouseDragged:/mouseUp: to IVInputView
// once an ancestor NSView is hidden during hover-flyout collapse; Zan relays
// captured gestures using IVInputView's flipped/buttonNumber conventions. Exit
// condition: remove once Invar preserves captured pointer drag/release across
// ancestor hide natively.
class MacHiddenPointerDragRelay {
 public:
  void WillRunNativeEvent(NSView* box, NSEvent* event) {
    if (ReentrantForwarding() || !event) {
      return;
    }
    const NSEventType type = event.type;
    switch (type) {
      case NSEventTypeLeftMouseDown:
      case NSEventTypeRightMouseDown:
      case NSEventTypeOtherMouseDown:
        HandleMouseDown(box, event);
        return;
      case NSEventTypeLeftMouseDragged:
      case NSEventTypeRightMouseDragged:
      case NSEventTypeOtherMouseDragged:
        HandleMouseDragged(box, event);
        return;
      case NSEventTypeLeftMouseUp:
      case NSEventTypeRightMouseUp:
      case NSEventTypeOtherMouseUp:
        HandleMouseUp(box, event);
        return;
      default:
        return;
    }
  }

  void Reset() {
    drag_target_ = nil;
    drag_window_ = nil;
    last_drawn_frame_in_window_ = NSZeroRect;
    pressed_buttons_ = 0;
    has_dragged_ = false;
    hidden_continuation_ = false;
  }

 private:
  // Main-thread-only re-entry guard kept off `this` so synchronous relay
  // teardown during a dispatched release never touches a freed member.
  static bool& ReentrantForwarding() {
    static bool active = false;
    return active;
  }

  static uint32_t ButtonMaskForEvent(NSEvent* event) {
    switch (event.type) {
      case NSEventTypeLeftMouseDown:
      case NSEventTypeLeftMouseDragged:
      case NSEventTypeLeftMouseUp:
        return 1u << 0;
      case NSEventTypeRightMouseDown:
      case NSEventTypeRightMouseDragged:
      case NSEventTypeRightMouseUp:
        return 1u << 1;
      case NSEventTypeOtherMouseDown:
      case NSEventTypeOtherMouseDragged:
      case NSEventTypeOtherMouseUp:
        return event.buttonNumber == 2 ? (1u << 2) : 0u;
      default:
        return 0u;
    }
  }

  static int64_t ButtonNumberForEvent(NSEvent* event) {
    switch (event.type) {
      case NSEventTypeLeftMouseDown:
      case NSEventTypeLeftMouseDragged:
      case NSEventTypeLeftMouseUp:
        return 0;
      case NSEventTypeRightMouseDown:
      case NSEventTypeRightMouseDragged:
      case NSEventTypeRightMouseUp:
        return event.buttonNumber > 0 ? static_cast<int64_t>(event.buttonNumber)
                                      : 1;
      case NSEventTypeOtherMouseDown:
      case NSEventTypeOtherMouseDragged:
      case NSEventTypeOtherMouseUp:
        return event.buttonNumber > 0 ? static_cast<int64_t>(event.buttonNumber)
                                      : 2;
      default:
        return static_cast<int64_t>(event.buttonNumber);
    }
  }

  static NSEvent* MakeMouseEventWithButton(NSEventType type,
                                           NSPoint location,
                                           NSEventModifierFlags mods,
                                           NSTimeInterval timestamp,
                                           NSInteger window_number,
                                           NSInteger event_number,
                                           NSInteger click_count,
                                           float pressure,
                                           int64_t button_number) {
    NSEvent* synth = [NSEvent mouseEventWithType:type
                                        location:location
                                   modifierFlags:mods
                                       timestamp:timestamp
                                    windowNumber:window_number
                                         context:nil
                                     eventNumber:event_number
                                      clickCount:click_count
                                        pressure:pressure];
    if (!synth || button_number <= 0) {
      return synth;
    }
    // +[NSEvent mouseEventWithType:...] leaves buttonNumber == 0 even for
    // RightMouse*/OtherMouse*. Copy the underlying CGEvent to set the exact
    // buttonNumber expected by IVInputView::button_mask() while preserving
    // type, windowNumber, locationInWindow, modifierFlags, and timestamp.
    CGEventRef cg = CGEventCreateCopy(synth.CGEvent);
    if (cg) {
      CGEventSetIntegerValueField(cg, kCGMouseEventButtonNumber, button_number);
      NSEvent* fixed = [NSEvent eventWithCGEvent:cg];
      CFRelease(cg);
      if (fixed) {
        synth = fixed;
      }
    }
    return synth;
  }

  void UpdateLastDrawnFrame(NSView* target) {
    if (target && !NSIsEmptyRect(target.bounds)) {
      last_drawn_frame_in_window_ =
          [target convertRect:target.bounds toView:nil];
    }
  }

  void HandleMouseDown(NSView* box, NSEvent* event) {
    const uint32_t mask = ButtonMaskForEvent(event);
    if (mask == 0u) {
      return;
    }
    if (pressed_buttons_ != 0u &&
        (!box || event.window != drag_window_ ||
         box.hiddenOrHasHiddenAncestor)) {
      CancelCapture(event);
    }
    if (!box || !box.window || event.window != box.window ||
        box.hiddenOrHasHiddenAncestor) {
      return;
    }
    NSView* root = box.window.contentView;
    NSView* hit =
        root ? [root hitTest:[root.superview
                                 convertPoint:event.locationInWindow
                                     fromView:nil]]
             : nil;
    if (!hit || ![hit isDescendantOf:box]) {
      return;
    }
    // A duplicate down for an already-tracked button means a prior release was
    // missed; reset before recording the new press so stale `has_dragged_`
    // cannot turn a press-without-drag hide into a hidden continuation.
    if ((pressed_buttons_ & mask) != 0u) {
      Reset();
    }
    if (pressed_buttons_ == 0u) {
      drag_target_ = hit;
      drag_window_ = box.window;
      has_dragged_ = false;
      hidden_continuation_ = false;
      UpdateLastDrawnFrame(hit);
    }
    pressed_buttons_ |= mask;
  }

  void HandleMouseDragged(NSView* box, NSEvent* event) {
    if (pressed_buttons_ == 0u) {
      return;
    }
    const uint32_t mask = ButtonMaskForEvent(event);
    if ((pressed_buttons_ & mask) == 0u) {
      return;
    }
    NSView* target = drag_target_;
    NSWindow* win = drag_window_;
    if (!box || !target || !win) {
      Reset();
      return;
    }
    if (event.window && event.window != win) {
      return;
    }
    if (target.window != win) {
      CancelCapture(event);
      return;
    }
    const bool is_drawn =
        !box.hiddenOrHasHiddenAncestor && !target.hiddenOrHasHiddenAncestor;
    if (is_drawn) {
      has_dragged_ = true;
      hidden_continuation_ = false;
      UpdateLastDrawnFrame(target);
      return;
    }
    const bool widget_visible = win.isVisible != NO;
    switch (DecideHiddenRemotePointerAction(/*has_active_press=*/true,
                                            has_dragged_,
                                            /*forward_shortcuts=*/true,
                                            widget_visible)) {
      case HiddenRemotePointerAction::kContinueHiddenGesture: {
        hidden_continuation_ = true;
        const NSRect last_frame = last_drawn_frame_in_window_;
        ForwardHiddenEvent(target, win, last_frame, event);
        return;
      }
      case HiddenRemotePointerAction::kCancelCapture:
        CancelCapture(event);
        return;
      case HiddenRemotePointerAction::kNone:
        Reset();
        return;
    }
  }

  void HandleMouseUp(NSView* box, NSEvent* event) {
    if (pressed_buttons_ == 0u) {
      return;
    }
    const uint32_t mask = ButtonMaskForEvent(event);
    if ((pressed_buttons_ & mask) == 0u) {
      return;
    }
    NSView* target = drag_target_;
    NSWindow* win = drag_window_;
    if (!box || !target || !win) {
      Reset();
      return;
    }
    if (event.window && event.window != win) {
      return;
    }
    if (target.window != win) {
      CancelCapture(event);
      return;
    }
    const uint32_t remaining = pressed_buttons_ & ~mask;
    const bool is_drawn =
        !box.hiddenOrHasHiddenAncestor && !target.hiddenOrHasHiddenAncestor;
    if (is_drawn) {
      pressed_buttons_ = remaining;
      if (pressed_buttons_ == 0u) {
        Reset();
      }
      return;
    }
    const bool widget_visible = win.isVisible != NO;
    switch (DecideHiddenRemotePointerAction(/*has_active_press=*/true,
                                            has_dragged_,
                                            /*forward_shortcuts=*/true,
                                            widget_visible)) {
      case HiddenRemotePointerAction::kContinueHiddenGesture: {
        const NSRect last_frame = last_drawn_frame_in_window_;
        const bool cancel_remaining =
            ShouldCancelRemainingButtonsOnHiddenRelease(/*is_drawn=*/false,
                                                        remaining);
        // Update/clear all member state BEFORE dispatching so synchronous
        // teardown of the sidebar observer during mouseUp: cannot UAF `this`.
        if (cancel_remaining || remaining == 0u) {
          Reset();
        } else {
          pressed_buttons_ = remaining;
        }
        ForwardHiddenEvent(target, win, last_frame, event);
        if (cancel_remaining) {
          DispatchCancelButtons(target, win, remaining, event);
        }
        return;
      }
      case HiddenRemotePointerAction::kCancelCapture:
        CancelCapture(event);
        return;
      case HiddenRemotePointerAction::kNone:
        Reset();
        return;
    }
  }

  static void ForwardHiddenEvent(NSView* target,
                                 NSWindow* win,
                                 NSRect last_drawn_frame,
                                 NSEvent* event) {
    const HiddenRemotePointerPoint local =
        ResolveMacHiddenRemotePointerLocalPoint(
            last_drawn_frame.origin.x, last_drawn_frame.origin.y,
            last_drawn_frame.size.width, last_drawn_frame.size.height,
            event.locationInWindow.x, event.locationInWindow.y,
            /*is_drawn=*/false, /*is_drag_or_release=*/true,
            /*is_flipped=*/target.isFlipped != NO);
    const NSPoint synth_loc =
        [target convertPoint:NSMakePoint(local.x, local.y) toView:nil];
    NSEvent* synth = MakeMouseEventWithButton(
        event.type, synth_loc, event.modifierFlags, event.timestamp,
        win.windowNumber, event.eventNumber, event.clickCount, event.pressure,
        ButtonNumberForEvent(event));
    if (!synth) {
      return;
    }
    ReentrantForwarding() = true;
    DispatchMouseEvent(target, synth);
    ReentrantForwarding() = false;
  }

  void CancelCapture(NSEvent* source_event) {
    NSView* target = drag_target_;
    NSWindow* win = drag_window_;
    const uint32_t buttons = pressed_buttons_;
    Reset();
    DispatchCancelButtons(target, win, buttons, source_event);
  }

  static void DispatchCancelButtons(NSView* target,
                                    NSWindow* win,
                                    uint32_t buttons,
                                    NSEvent* source_event) {
    if (!target || buttons == 0u) {
      return;
    }
    const NSPoint synth_loc =
        [target convertPoint:NSMakePoint(kHiddenRemotePointerCoord,
                                         kHiddenRemotePointerCoord)
                      toView:nil];
    const NSTimeInterval ts =
        source_event ? source_event.timestamp
                     : NSProcessInfo.processInfo.systemUptime;
    const NSInteger win_num = win ? win.windowNumber : 0;
    const NSEventModifierFlags mods =
        source_event ? source_event.modifierFlags : 0;
    const NSInteger event_num = source_event ? source_event.eventNumber : 0;
    const NSEventType release_types[3] = {NSEventTypeLeftMouseUp,
                                          NSEventTypeRightMouseUp,
                                          NSEventTypeOtherMouseUp};
    ReentrantForwarding() = true;
    for (uint32_t i = 0; i < 3; ++i) {
      if ((buttons & (1u << i)) == 0u) {
        continue;
      }
      NSEvent* synth = MakeMouseEventWithButton(
          release_types[i], synth_loc, mods, ts, win_num, event_num,
          /*click_count=*/1, /*pressure=*/0.0f, static_cast<int64_t>(i));
      if (synth) {
        DispatchMouseEvent(target, synth);
      }
    }
    ReentrantForwarding() = false;
  }

  static void DispatchMouseEvent(NSView* target, NSEvent* event) {
    switch (event.type) {
      case NSEventTypeLeftMouseDragged:
        [target mouseDragged:event];
        return;
      case NSEventTypeLeftMouseUp:
        [target mouseUp:event];
        return;
      case NSEventTypeRightMouseDragged:
        [target rightMouseDragged:event];
        return;
      case NSEventTypeRightMouseUp:
        [target rightMouseUp:event];
        return;
      case NSEventTypeOtherMouseDragged:
        [target otherMouseDragged:event];
        return;
      case NSEventTypeOtherMouseUp:
        [target otherMouseUp:event];
        return;
      default:
        return;
    }
  }

  __weak NSView* drag_target_ = nil;
  __weak NSWindow* drag_window_ = nil;
  NSRect last_drawn_frame_in_window_ = NSZeroRect;
  uint32_t pressed_buttons_ = 0;
  bool has_dragged_ = false;
  bool hidden_continuation_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MAC_HIDDEN_POINTER_DRAG_H_
