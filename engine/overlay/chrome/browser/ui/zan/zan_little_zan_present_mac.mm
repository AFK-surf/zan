// How a Little Zan window comes on screen: it grows out of the place of the
// link that opened it, and one opened by the link that started Zan keeps the
// front. AppKit and the policy only, so `ui/scripts/little_zan_present_test.m`
// runs this file as it is on a real window.

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include <cstdint>

#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

namespace {

// The frame view's layer carries every pixel of the window: the page, the bar
// and the window buttons. Only an animation is added to it; its own values
// are AppKit's and stay as they are.
CALayer* WindowLayer(NSWindow* window) {
  return window.contentView.superview.layer;
}

void ZoomFromLink(NSWindow* window, uint32_t frame_argb, NSPoint link) {
  CALayer* layer = WindowLayer(window);
  if (!layer || NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
    return;
  }
  const NSRect frame = window.frame;
  const double mid_x = NSMidX(frame), mid_y = NSMidY(frame);
  // A layer is scaled about its anchor, here in screen coordinates.
  CALayer* root = layer;
  while (root.superlayer) {
    root = root.superlayer;
  }
  const CGRect in_window = [layer convertRect:layer.bounds toLayer:root];
  const double anchor_x = NSMinX(frame) + CGRectGetMinX(in_window) +
                          layer.anchorPoint.x * CGRectGetWidth(in_window);
  const double anchor_y = NSMinY(frame) + CGRectGetMinY(in_window) +
                          layer.anchorPoint.y * CGRectGetHeight(in_window);
  constexpr int kSteps = 24;
  NSMutableArray* moves = [NSMutableArray arrayWithCapacity:kSteps + 1];
  NSMutableArray* fades = [NSMutableArray arrayWithCapacity:kSteps + 1];
  for (int i = 0; i <= kSteps; ++i) {
    const auto at = zan::LittleZanZoomAt(zan::kLittleZanZoomMs * i / kSteps,
                                         link.x, link.y, mid_x, mid_y);
    CATransform3D move = CATransform3DMakeScale(at.scale, at.scale, 1);
    move.m41 = at.cx - mid_x + (1 - at.scale) * (mid_x - anchor_x);
    move.m42 = at.cy - mid_y + (1 - at.scale) * (mid_y - anchor_y);
    [moves addObject:[NSValue valueWithCATransform3D:move]];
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

  // The small window shows the desktop around it: for these 240 ms the
  // window is clear outside its layer and casts no full-size shadow. A page
  // that has drawn nothing yet shows the frame's color.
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
  [CATransaction begin];
  [CATransaction setCompletionBlock:^{
    [fill removeFromSuperlayer];
    NSWindow* shown = weak;
    if (shown) {
      shown.backgroundColor = ground;
      shown.opaque = opaque;
      shown.hasShadow = shadow;
      [shown invalidateShadow];
    }
  }];
  [layer addAnimation:zoom forKey:@"zanLittleZoom"];
  [CATransaction commit];
}

}  // namespace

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
  ZoomFromLink(window, frame_argb, NSEvent.mouseLocation);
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

}  // namespace zan
