// How a Little Zan window comes on screen and goes: it grows out of the place
// of the link that opened it and shrinks back into it when it closes, and one
// opened by the link that started Zan keeps the front. AppKit and the policy
// only, so `ui/scripts/little_zan_present_test.mm` runs this file as it is on
// a real window.

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include <cstdint>

#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

// What one Little Zan window keeps between its opening and its closing.
@interface ZanLittleMotion : NSObject
@property(nonatomic) NSPoint link;
@property(nonatomic) uint32_t frameArgb;
// While the zoom runs: when it began, in CACurrentMediaTime.
@property(nonatomic) CFTimeInterval zoomBegan;
@property(nonatomic) BOOL zooming;
@property(nonatomic) BOOL shrinking;
// Waits for the window to be seen.
- (void)waitForWindow:(NSWindow*)window;
@end

namespace {

NSString* const kZoomKey = @"zanLittleZoom";
NSString* const kShrinkKey = @"zanLittleShrink";

// The frame view's layer carries every pixel of the window: the page, the bar
// and the window buttons. Only an animation is added to it; its own values
// are AppKit's and stay as they are.
CALayer* WindowLayer(NSWindow* window) {
  return window.contentView.superview.layer;
}

ZanLittleMotion* MotionOf(NSWindow* window) {
  static char key;
  ZanLittleMotion* motion = objc_getAssociatedObject(window, &key);
  if (!motion) {
    motion = [[ZanLittleMotion alloc] init];
    objc_setAssociatedObject(window, &key, motion,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  }
  return motion;
}

bool ReduceMotion() {
  return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
}

// The layer's transform that draws the window `at.scale` times its size with
// its middle at (at.cx, at.cy). A layer is scaled about its anchor, here in
// screen coordinates.
CATransform3D TransformFor(CALayer* layer,
                           NSRect frame,
                           const zan::LittleZanZoom& at) {
  CALayer* root = layer;
  while (root.superlayer) {
    root = root.superlayer;
  }
  const CGRect in_window = [layer convertRect:layer.bounds toLayer:root];
  const double anchor_x = NSMinX(frame) + CGRectGetMinX(in_window) +
                          layer.anchorPoint.x * CGRectGetWidth(in_window);
  const double anchor_y = NSMinY(frame) + CGRectGetMinY(in_window) +
                          layer.anchorPoint.y * CGRectGetHeight(in_window);
  const double mid_x = NSMidX(frame), mid_y = NSMidY(frame);
  CATransform3D move = CATransform3DMakeScale(at.scale, at.scale, 1);
  move.m41 = at.cx - mid_x + (1 - at.scale) * (mid_x - anchor_x);
  move.m42 = at.cy - mid_y + (1 - at.scale) * (mid_y - anchor_y);
  return move;
}

// The small window shows the desktop around it: while it moves the window is
// clear outside its layer and casts no full-size shadow. A page that has drawn
// nothing yet shows the frame's color. Gives back what puts the window as it
// was.
void (^ClearWindow(NSWindow* window, CALayer* layer, uint32_t frame_argb))() {
  const BOOL opaque = window.opaque;
  const BOOL shadow = window.hasShadow;
  NSColor* ground = window.backgroundColor;
  CALayer* fill = [CALayer layer];
  fill.frame = layer.bounds;
  fill.zPosition = -1;
  fill.backgroundColor =
      [NSColor colorWithSRGBRed:((frame_argb >> 16) & 0xFF) / 255.0
                          green:((frame_argb >> 8) & 0xFF) / 255.0
                           blue:(frame_argb & 0xFF) / 255.0
                          alpha:1]
          .CGColor;
  [layer addSublayer:fill];
  window.opaque = NO;
  window.hasShadow = NO;
  window.backgroundColor = NSColor.clearColor;
  __weak NSWindow* weak = window;
  return ^{
    [fill removeFromSuperlayer];
    NSWindow* shown = weak;
    if (shown) {
      shown.backgroundColor = ground;
      shown.opaque = opaque;
      shown.hasShadow = shadow;
      [shown invalidateShadow];
    }
  };
}

void ZoomFromLink(NSWindow* window, uint32_t frame_argb, NSPoint link) {
  CALayer* layer = WindowLayer(window);
  if (!layer || ReduceMotion()) {
    return;
  }
  ZanLittleMotion* motion = MotionOf(window);
  const NSRect frame = window.frame;
  constexpr int kSteps = 24;
  NSMutableArray* moves = [NSMutableArray arrayWithCapacity:kSteps + 1];
  NSMutableArray* fades = [NSMutableArray arrayWithCapacity:kSteps + 1];
  for (int i = 0; i <= kSteps; ++i) {
    const auto at =
        zan::LittleZanZoomAt(zan::kLittleZanZoomMs * i / kSteps, link.x,
                             link.y, NSMidX(frame), NSMidY(frame));
    [moves addObject:[NSValue valueWithCATransform3D:TransformFor(layer, frame,
                                                                   at)]];
    [fades addObject:@(at.opacity)];
  }
  CAKeyframeAnimation* move =
      [CAKeyframeAnimation animationWithKeyPath:@"transform"];
  move.values = moves;
  CAKeyframeAnimation* fade =
      [CAKeyframeAnimation animationWithKeyPath:@"opacity"];
  fade.values = fades;
  CAAnimationGroup* zoom = [CAAnimationGroup animation];
  zoom.animations = @[ move, fade ];
  zoom.duration = zan::kLittleZanZoomMs / 1000;

  auto restore = ClearWindow(window, layer, frame_argb);
  motion.zooming = YES;
  motion.zoomBegan = CACurrentMediaTime();
  __weak ZanLittleMotion* weak = motion;
  [CATransaction begin];
  [CATransaction setCompletionBlock:^{
    ZanLittleMotion* done = weak;
    // (a window shrinking already stays clear until it closes)
    if (done && done.shrinking) {
      return;
    }
    done.zooming = NO;
    restore();
  }];
  [layer addAnimation:zoom forKey:kZoomKey];
  [CATransaction commit];
}

}  // namespace

@implementation ZanLittleMotion {
  __weak NSWindow* _waiting;
}
- (void)waitForWindow:(NSWindow*)window {
  _waiting = window;
  // Chromium keeps a window it shows at alphaValue 0 until the compositor has
  // drawn it at its size (kAlphaInsteadOfCATransaction in
  // NativeWidgetNSWindowBridge::SetVisibilityState), often longer than the
  // zoom lasts. It posts this notification as it lets the window be seen.
  [NSNotificationCenter.defaultCenter
      addObserver:self
         selector:@selector(windowChanged:)
             name:NSWindowDidChangeOcclusionStateNotification
           object:window];
  [NSNotificationCenter.defaultCenter
      addObserver:self
         selector:@selector(windowChanged:)
             name:NSWindowWillCloseNotification
           object:window];
}
- (void)windowChanged:(NSNotification*)note {
  NSWindow* window = _waiting;
  if (!window || [note.name isEqual:NSWindowWillCloseNotification]) {
    [NSNotificationCenter.defaultCenter removeObserver:self];
    return;
  }
  if (!window.visible || window.alphaValue <= 0) {
    return;
  }
  [NSNotificationCenter.defaultCenter removeObserver:self];
  _waiting = nil;
  ZoomFromLink(window, self.frameArgb, self.link);
}
@end

// Takes the front back from a window that took it by itself while Zan starts.
@interface ZanLittleFront : NSObject
- (instancetype)initWithWindow:(NSWindow*)window;
@end
@implementation ZanLittleFront {
  __weak NSWindow* _window;
  NSTimeInterval _since;
}
- (instancetype)initWithWindow:(NSWindow*)window {
  if ((self = [super init])) {
    _window = window;
    _since = NSProcessInfo.processInfo.systemUptime;
    // Another window of the app taking the front, however it is told.
    for (NSNotificationName name in @[
           NSWindowDidBecomeKeyNotification, NSWindowDidBecomeMainNotification
         ]) {
      [NSNotificationCenter.defaultCenter addObserver:self
                                             selector:@selector(lost:)
                                                 name:name
                                               object:nil];
    }
  }
  return self;
}
- (void)lost:(NSNotification*)note {
  NSWindow* window = _window;
  NSWindow* front = note.object;
  // (its own return to the front, or a sheet or panel of its own)
  if (window && (front == window || front.parentWindow == window ||
                 front.sheetParent == window || !front.canBecomeMainWindow)) {
    return;
  }
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  // A press outside this window a moment ago: the person chose another one.
  NSEvent* event = NSApp.currentEvent;
  const bool press = event.type == NSEventTypeLeftMouseDown ||
                     event.type == NSEventTypeRightMouseDown ||
                     event.type == NSEventTypeOtherMouseDown ||
                     event.type == NSEventTypeKeyDown;
  const bool by_person =
      press && event.window != window && now - event.timestamp < 0.25;
  if (!window || zan::LittleZanFrontLost((now - _since) * 1000, by_person,
                                         NSApp.active) ==
                     zan::LittleZanFront::kRelease) {
    [NSNotificationCenter.defaultCenter removeObserver:self];
    return;
  }
  // (the window taking the front is still being ordered in)
  dispatch_async(dispatch_get_main_queue(), ^{
    if (window.visible && !window.miniaturized) {
      [window makeKeyAndOrderFront:nil];
    }
  });
}
@end

namespace zan {

void PresentLittleZanWindow(NSWindow* window,
                            uint32_t frame_argb,
                            bool from_outside) {
  ZanLittleMotion* motion = MotionOf(window);
  motion.link = NSEvent.mouseLocation;
  motion.frameArgb = frame_argb;
  if (window.visible && window.alphaValue > 0) {
    ZoomFromLink(window, frame_argb, motion.link);
  } else {
    [motion waitForWindow:window];
  }
  if (!from_outside) {
    return;
  }
  // Zan was running if it shows a window of its own already.
  for (NSWindow* other in NSApp.windows) {
    if (other != window && other.visible && other.canBecomeMainWindow) {
      return;
    }
  }
  static char key;
  objc_setAssociatedObject(window, &key,
                           [[ZanLittleFront alloc] initWithWindow:window],
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

bool DismissLittleZanWindow(NSWindow* window, void (^done)()) {
  CALayer* layer = WindowLayer(window);
  ZanLittleMotion* motion = MotionOf(window);
  if (!layer || ReduceMotion() || motion.shrinking || !window.visible ||
      window.alphaValue <= 0 || window.miniaturized ||
      (window.styleMask & NSWindowStyleMaskFullScreen)) {
    return false;
  }
  const NSRect frame = window.frame;
  const NSPoint link = motion.link;
  // From where the window is drawn now: mid-zoom, or at rest.
  zan::LittleZanZoom from{1, NSMidX(frame), NSMidY(frame), 1};
  const bool zooming = motion.zooming;
  if (zooming) {
    from = zan::LittleZanZoomAt(
        (CACurrentMediaTime() - motion.zoomBegan) * 1000, link.x, link.y,
        NSMidX(frame), NSMidY(frame));
  }
  motion.shrinking = YES;
  [layer removeAnimationForKey:kZoomKey];
  if (!zooming) {
    ClearWindow(window, layer, motion.frameArgb);
  }
  // Nothing in it answers the pointer any more.
  window.ignoresMouseEvents = YES;
  const auto to = zan::LittleZanShrinkAt(1, from, link.x, link.y);
  CABasicAnimation* move = [CABasicAnimation animationWithKeyPath:@"transform"];
  move.fromValue =
      [NSValue valueWithCATransform3D:TransformFor(layer, frame, from)];
  move.toValue = [NSValue valueWithCATransform3D:TransformFor(layer, frame, to)];
  CABasicAnimation* fade = [CABasicAnimation animationWithKeyPath:@"opacity"];
  fade.fromValue = @(from.opacity);
  fade.toValue = @(to.opacity);
  CAAnimationGroup* shrink = [CAAnimationGroup animation];
  shrink.animations = @[ move, fade ];
  shrink.duration = zan::kLittleZanShrinkMs / 1000;
  const auto* ease = zan::kLittleZanShrinkEase;
  shrink.timingFunction =
      [CAMediaTimingFunction functionWithControlPoints:ease[0]
                                                      :ease[1]
                                                      :ease[2]
                                                      :ease[3]];
  // (it stays gone until the window closes)
  shrink.fillMode = kCAFillModeForwards;
  shrink.removedOnCompletion = NO;
  [CATransaction begin];
  [CATransaction setCompletionBlock:done];
  [layer addAnimation:shrink forKey:kShrinkKey];
  [CATransaction commit];
  return true;
}

}  // namespace zan
