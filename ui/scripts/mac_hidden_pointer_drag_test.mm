// Real AppKit NSWindow sendEvent: regression test for
// `zan::MacHiddenPointerDragRelay` (Fixes #1502).
// Exercises real NSWindow / NSView / NSEvent delivery across:
//   1. visible: normal single delivery (1 down / 2 drags / 1 up)
//   2. hidden_only: setHidden:YES mid-drag continues drags & up with exact coords
//   3. hidden_and_zero: setHidden:YES + NSZeroRect continues drags & up with
//      accurate flipped local coords and rewrites points inside last_drawn_frame
//      to kHiddenRemotePointerCoord (-1, -1)
//   4. press_without_drag_then_hide: cancels capture once at (-1, -1), no stuck
//      captured bit, ignores subsequent events
//   5. hide_then_unhide: AppKit resumes delivery after setHidden:NO with zero
//      double-delivery and zero missed events
//   6. chorded_release_while_hidden: releasing primary button while secondary is
//      held cancels remaining button with real buttonNumber == 1 so captured == 0
//   7. right_button_hidden_drag_and_release: right-button drag across hide/zero
//      delivers buttonNumber == 1 and clears captured == 0 on release
//   8. duplicate_down_resets_stale_drag: a missed up followed by a fresh down
//      clears stale has_dragged_ so immediate hide cancels instead of continuing
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "chrome/browser/ui/zan/zan_mac_hidden_pointer_drag.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* expr, int line) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, line, expr);
    std::exit(1);
  }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

bool Near(double a, double b) {
  return std::fabs(a - b) < 1e-4;
}

struct RecordedEvent {
  NSEventType type;
  double x;
  double y;
  NSEventModifierFlags mods;
  NSInteger event_number;
  NSInteger button_number;
};

}  // namespace

// Mirrors IVInputView's flipped coordinate conversion and `captured` bitmask
// (reading event.buttonNumber directly, matching invar/packages/host/remote/iv_mac.m).
@interface RealFlippedInputView : NSView {
 @public
  std::vector<RecordedEvent> events;
  int downs;
  int drags;
  int ups;
  NSUInteger captured;
}
@end

@implementation RealFlippedInputView

- (BOOL)isFlipped {
  return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event {
  (void)event;
  return YES;
}

- (void)record:(NSEvent*)event {
  const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  events.push_back({event.type, p.x, p.y, event.modifierFlags,
                    event.eventNumber, event.buttonNumber});
}

static NSUInteger MaskFor(NSEvent* event) {
  const NSUInteger b = static_cast<NSUInteger>(event.buttonNumber);
  return b < sizeof(NSUInteger) * 8 ? (static_cast<NSUInteger>(1) << b) : 0;
}

- (void)mouseDown:(NSEvent*)event {
  captured |= MaskFor(event);
  ++downs;
  [self record:event];
}

- (void)mouseDragged:(NSEvent*)event {
  ++drags;
  [self record:event];
}

- (void)mouseUp:(NSEvent*)event {
  captured &= ~MaskFor(event);
  ++ups;
  [self record:event];
}

- (void)rightMouseDown:(NSEvent*)event {
  captured |= MaskFor(event);
  ++downs;
  [self record:event];
}

- (void)rightMouseDragged:(NSEvent*)event {
  ++drags;
  [self record:event];
}

- (void)rightMouseUp:(NSEvent*)event {
  captured &= ~MaskFor(event);
  ++ups;
  [self record:event];
}

@end

namespace {

int64_t DefaultButtonNumberForType(NSEventType type) {
  switch (type) {
    case NSEventTypeRightMouseDown:
    case NSEventTypeRightMouseDragged:
    case NSEventTypeRightMouseUp:
      return 1;
    case NSEventTypeOtherMouseDown:
    case NSEventTypeOtherMouseDragged:
    case NSEventTypeOtherMouseUp:
      return 2;
    default:
      return 0;
  }
}

struct Harness {
  NSWindow* win = nil;
  NSView* box = nil;
  RealFlippedInputView* iv = nil;
  zan::MacHiddenPointerDragRelay relay;
  NSInteger next_event_num = 1;

  Harness() {
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 800, 600)
                                      styleMask:NSWindowStyleMaskTitled
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
    win.releasedWhenClosed = NO;
    box = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 240, 600)];
    box.autoresizesSubviews = YES;
    iv = [[RealFlippedInputView alloc] initWithFrame:box.bounds];
    iv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [box addSubview:iv];
    [win.contentView addSubview:box];
    [win orderFront:nil];
    [win displayIfNeeded];
  }

  ~Harness() {
    relay.Reset();
    [win orderOut:nil];
    [win close];
  }

  // Mirrors BrowserCrApplication::sendEvent: invoking NativeEventProcessorObserver
  // right before [super sendEvent:event] -> [win sendEvent:event].
  void Send(NSEventType type,
            NSPoint win_pt,
            NSEventModifierFlags mods = 0) {
    const NSInteger num = next_event_num++;
    NSEvent* ev = [NSEvent mouseEventWithType:type
                                     location:win_pt
                                modifierFlags:mods
                                    timestamp:num * 0.01
                                 windowNumber:win.windowNumber
                                      context:nil
                                  eventNumber:num
                                   clickCount:1
                                     pressure:1.0];
    const int64_t btn = DefaultButtonNumberForType(type);
    if (ev && btn > 0) {
      CGEventRef cg = CGEventCreateCopy(ev.CGEvent);
      if (cg) {
        CGEventSetIntegerValueField(cg, kCGMouseEventButtonNumber, btn);
        NSEvent* fixed = [NSEvent eventWithCGEvent:cg];
        CFRelease(cg);
        if (fixed) {
          ev = fixed;
        }
      }
    }
    relay.WillRunNativeEvent(box, ev);
    [win sendEvent:ev];
  }
};

void TestVisibleSingleDelivery() {
  Harness h;
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(60, 480));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(300, 450));
  h.Send(NSEventTypeLeftMouseUp, NSMakePoint(300, 450));

  CHECK(h.iv->downs == 1);
  CHECK(h.iv->drags == 2);
  CHECK(h.iv->ups == 1);
  CHECK(h.iv->captured == 0);
  CHECK(h.iv->events.size() == 4);
  CHECK(Near(h.iv->events[0].x, 50.0) && Near(h.iv->events[0].y, 100.0));
  CHECK(Near(h.iv->events[1].x, 60.0) && Near(h.iv->events[1].y, 120.0));
  CHECK(Near(h.iv->events[2].x, 300.0) && Near(h.iv->events[2].y, 150.0));
  CHECK(Near(h.iv->events[3].x, 300.0) && Near(h.iv->events[3].y, 150.0));
}

void TestHiddenOnlyContinuesDragAndUp() {
  Harness h;
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(60, 500));

  [h.box setHidden:YES];
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(300, 500),
         NSEventModifierFlagShift);
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(100, 500));
  h.Send(NSEventTypeLeftMouseUp, NSMakePoint(320, 460));

  CHECK(h.iv->downs == 1);
  CHECK(h.iv->drags == 3);
  CHECK(h.iv->ups == 1);
  CHECK(h.iv->captured == 0);
  // Outside hidden frame -> exact flipped coords, preserving modifierFlags.
  CHECK(Near(h.iv->events[2].x, 300.0) && Near(h.iv->events[2].y, 100.0));
  CHECK((h.iv->events[2].mods & NSEventModifierFlagShift) != 0);
  // Back inside last_drawn_frame -> rewritten to (-1, -1).
  CHECK(Near(h.iv->events[3].x, zan::kHiddenRemotePointerCoord) &&
        Near(h.iv->events[3].y, zan::kHiddenRemotePointerCoord));
  // Release outside hidden frame -> exact flipped coords.
  CHECK(Near(h.iv->events[4].x, 320.0) && Near(h.iv->events[4].y, 140.0));
}

void TestHiddenAndZeroRectContinuesWithAccurateFlippedCoords() {
  Harness h;
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(60, 500));

  // NativeViewHostMac::HideWidget hides and collapses frame to NSZeroRect.
  [h.box setHidden:YES];
  h.box.frame = NSZeroRect;

  // Drag over webview right of collapsed sidebar.
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(300, 500));
  // Drag outside window bounds (past right edge and negative left).
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(900, 400));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(-40, 400));
  // Drag back over the uncovered sidebar footprint -> must rewrite to (-1, -1).
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(80, 500));
  // Release over uncovered sidebar footprint -> must rewrite to (-1, -1).
  h.Send(NSEventTypeLeftMouseUp, NSMakePoint(80, 500));

  CHECK(h.iv->downs == 1);
  CHECK(h.iv->drags == 5);
  CHECK(h.iv->ups == 1);
  CHECK(h.iv->captured == 0);
  CHECK(Near(h.iv->events[2].x, 300.0) && Near(h.iv->events[2].y, 100.0));
  CHECK(Near(h.iv->events[3].x, 900.0) && Near(h.iv->events[3].y, 200.0));
  CHECK(Near(h.iv->events[4].x, -40.0) && Near(h.iv->events[4].y, 200.0));
  CHECK(Near(h.iv->events[5].x, zan::kHiddenRemotePointerCoord) &&
        Near(h.iv->events[5].y, zan::kHiddenRemotePointerCoord));
  CHECK(Near(h.iv->events[6].x, zan::kHiddenRemotePointerCoord) &&
        Near(h.iv->events[6].y, zan::kHiddenRemotePointerCoord));
}

void TestPressWithoutDragThenHideCancelsCleanly() {
  Harness h;
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));

  [h.box setHidden:YES];
  h.box.frame = NSZeroRect;

  // First hidden event after press-without-drag must cancel capture once at (-1, -1).
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(300, 500));
  // Subsequent release must be a no-op (no double mouseUp:).
  h.Send(NSEventTypeLeftMouseUp, NSMakePoint(300, 500));

  CHECK(h.iv->downs == 1);
  CHECK(h.iv->drags == 0);
  CHECK(h.iv->ups == 1);
  CHECK(h.iv->captured == 0);
  CHECK(h.iv->events[1].type == NSEventTypeLeftMouseUp);
  CHECK(Near(h.iv->events[1].x, zan::kHiddenRemotePointerCoord) &&
        Near(h.iv->events[1].y, zan::kHiddenRemotePointerCoord));
}

void TestHideThenUnhideNoDoubleDelivery() {
  Harness h;
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(60, 500));  // drag #1 (AppKit)

  [h.box setHidden:YES];
  h.box.frame = NSZeroRect;
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(300, 500));  // drag #2 (relay)
  CHECK(h.iv->drags == 2);

  // Restore visibility and frame mid-drag: AppKit resumes delivery itself.
  h.box.frame = NSMakeRect(0, 0, 240, 600);
  [h.box setHidden:NO];
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(350, 480));  // drag #3 (AppKit only)
  h.Send(NSEventTypeLeftMouseUp, NSMakePoint(120, 460));       // up #1 (AppKit only)

  CHECK(h.iv->downs == 1);
  CHECK(h.iv->drags == 3);
  CHECK(h.iv->ups == 1);
  CHECK(h.iv->captured == 0);
  CHECK(Near(h.iv->events[2].x, 300.0) && Near(h.iv->events[2].y, 100.0));
  CHECK(Near(h.iv->events[3].x, 350.0) && Near(h.iv->events[3].y, 120.0));
  CHECK(Near(h.iv->events[4].x, 120.0) && Near(h.iv->events[4].y, 140.0));
}

void TestChordedReleaseWhileHiddenCancelsRemainingButtons() {
  Harness h;
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeRightMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(60, 500));
  CHECK(h.iv->captured == 0x3u);

  [h.box setHidden:YES];
  h.box.frame = NSZeroRect;
  h.Send(NSEventTypeLeftMouseUp, NSMakePoint(300, 500));

  // Primary left release (button 0) + synthesized right cancel release (button 1).
  CHECK(h.iv->downs == 2);
  CHECK(h.iv->ups == 2);
  CHECK(h.iv->captured == 0);
  CHECK(h.iv->events[3].type == NSEventTypeLeftMouseUp);
  CHECK(h.iv->events[3].button_number == 0);
  CHECK(Near(h.iv->events[3].x, 300.0) && Near(h.iv->events[3].y, 100.0));
  CHECK(h.iv->events[4].type == NSEventTypeRightMouseUp);
  CHECK(h.iv->events[4].button_number == 1);
  CHECK(Near(h.iv->events[4].x, zan::kHiddenRemotePointerCoord) &&
        Near(h.iv->events[4].y, zan::kHiddenRemotePointerCoord));
}

void TestRightButtonHiddenDragAndReleaseClearsCapture() {
  Harness h;
  h.Send(NSEventTypeRightMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeRightMouseDragged, NSMakePoint(60, 500));
  CHECK(h.iv->captured == 0x2u);

  [h.box setHidden:YES];
  h.box.frame = NSZeroRect;
  h.Send(NSEventTypeRightMouseDragged, NSMakePoint(300, 500));
  h.Send(NSEventTypeRightMouseUp, NSMakePoint(320, 460));

  CHECK(h.iv->downs == 1);
  CHECK(h.iv->drags == 2);
  CHECK(h.iv->ups == 1);
  CHECK(h.iv->captured == 0);
  CHECK(h.iv->events[2].type == NSEventTypeRightMouseDragged);
  CHECK(h.iv->events[2].button_number == 1);
  CHECK(Near(h.iv->events[2].x, 300.0) && Near(h.iv->events[2].y, 100.0));
  CHECK(h.iv->events[3].type == NSEventTypeRightMouseUp);
  CHECK(h.iv->events[3].button_number == 1);
  CHECK(Near(h.iv->events[3].x, 320.0) && Near(h.iv->events[3].y, 140.0));
}

void TestDuplicateDownResetsStaleDraggedState() {
  Harness h;
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(60, 500));
  // Simulate a missed mouseUp: followed by a fresh LeftMouseDown on the sidebar.
  h.Send(NSEventTypeLeftMouseDown, NSMakePoint(50, 500));

  [h.box setHidden:YES];
  h.box.frame = NSZeroRect;
  // Because the new press has not dragged yet, hiding must cancel instead of
  // continuing a hidden gesture.
  h.Send(NSEventTypeLeftMouseDragged, NSMakePoint(300, 500));

  CHECK(h.iv->downs == 2);
  CHECK(h.iv->drags == 1);
  CHECK(h.iv->ups == 1);
  CHECK(h.iv->captured == 0);
  CHECK(h.iv->events.back().type == NSEventTypeLeftMouseUp);
  CHECK(Near(h.iv->events.back().x, zan::kHiddenRemotePointerCoord) &&
        Near(h.iv->events.back().y, zan::kHiddenRemotePointerCoord));
}

}  // namespace

int main() {
  @autoreleasepool {
    [NSApplication sharedApplication];
    TestVisibleSingleDelivery();
    TestHiddenOnlyContinuesDragAndUp();
    TestHiddenAndZeroRectContinuesWithAccurateFlippedCoords();
    TestPressWithoutDragThenHideCancelsCleanly();
    TestHideThenUnhideNoDoubleDelivery();
    TestChordedReleaseWhileHiddenCancelsRemainingButtons();
    TestRightButtonHiddenDragAndReleaseClearsCapture();
    TestDuplicateDownResetsStaleDraggedState();
    std::printf("mac_hidden_pointer_drag_test: OK (%d checks passed)\n",
                g_checks);
  }
  return 0;
}
