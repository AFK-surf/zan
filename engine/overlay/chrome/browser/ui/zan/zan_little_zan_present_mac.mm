// How a Little Zan window comes on screen and goes: it grows out of the place
// of the link that opened it and shrinks back into it when it closes, and one
// opened by the link that started Zan keeps the front, and one opened by a
// link from another app leaves a running Zan's other windows behind that app.
// AppKit and the policy only, so `ui/scripts/little_zan_present_test.mm` runs this file as it is on
// a real window.

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include <unistd.h>

#include <algorithm>
#include <cstdint>

#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

// The window server draws each window through a transform of its own. Moving
// that draws the window itself small: its rounded corners, its shadow and its
// key look are the window's own from the first frame to the last, and nothing
// is put back when the motion ends. (A layer scaled inside a window made clear
// has square corners and no shadow, and both jump in as the window is
// restored.)
extern "C" {
int CGSMainConnectionID(void);
CGError CGSSetWindowTransform(int connection,
                              uint32_t window,
                              CGAffineTransform transform);
}

// What one Little Zan window keeps between its opening and its closing.
@interface ZanLittleMotion : NSObject
// Where the link is, in screen coordinates.
@property(nonatomic) NSPoint link;
// How many times slower than the policy's clock (a test's screenshots).
@property(nonatomic) double slow;
@property(nonatomic, readonly) BOOL zooming;
@property(nonatomic, readonly) BOOL shrinking;
// Waits for the window to be seen, then zooms.
- (void)waitForWindow:(NSWindow*)window;
- (void)zoom:(NSWindow*)window;
- (void)shrink:(NSWindow*)window done:(void (^)())done;
@end

namespace {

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

zan::LittleZanZoom AtRest(NSWindow* window) {
  return {1, NSMidX(window.frame), NSMidY(window.frame), 1};
}

// Draws the window `at.scale` times its size with its middle at (at.cx,
// at.cy), `at.opacity` of it. Its frame stays where it is. False when the
// window server refuses.
bool Draw(NSWindow* window, const zan::LittleZanZoom& at) {
  const NSRect frame = window.frame;
  // The window server counts from the top left of the first screen, downwards,
  // and takes the transform from the screen to the window.
  const double left = at.cx - at.scale * NSWidth(frame) / 2;
  const double top = NSMaxY(NSScreen.screens.firstObject.frame) - at.cy -
                     at.scale * NSHeight(frame) / 2;
  const CGAffineTransform to_window = CGAffineTransformMake(
      1 / at.scale, 0, 0, 1 / at.scale, -left / at.scale, -top / at.scale);
  if (CGSSetWindowTransform(CGSMainConnectionID(),
                            static_cast<uint32_t>(window.windowNumber),
                            to_window) != kCGErrorSuccess) {
    return false;
  }
  window.alphaValue = at.opacity;
  return true;
}

}  // namespace

@implementation ZanLittleMotion {
  __weak NSWindow* _waiting;
  __weak NSWindow* _moving;
  id _ticker;  // CADisplayLink, or NSTimer before macOS 14
  // When the motion began, in CACurrentMediaTime.
  CFTimeInterval _began;
  zan::LittleZanZoom _from;
  void (^_done)();
}
- (instancetype)init {
  if ((self = [super init])) {
    _slow = 1;
  }
  return self;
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
}
- (void)windowChanged:(NSNotification*)note {
  NSWindow* window = _waiting;
  if (window && (!window.visible || window.alphaValue <= 0)) {
    return;
  }
  [NSNotificationCenter.defaultCenter
      removeObserver:self
                name:NSWindowDidChangeOcclusionStateNotification
              object:nil];
  _waiting = nil;
  if (window) {
    [self zoom:window];
  }
}
- (void)zoom:(NSWindow*)window {
  if (ReduceMotion() || _shrinking) {
    return;
  }
  _zooming = YES;
  [self move:window for:zan::kLittleZanZoomMs];
}
- (void)shrink:(NSWindow*)window done:(void (^)())done {
  // From where the window is drawn now: mid-zoom, or at rest.
  _from = _zooming ? [self zoomNow:window] : AtRest(window);
  _zooming = NO;
  _shrinking = YES;
  _done = [done copy];
  [self move:window for:zan::kLittleZanShrinkMs];
}
- (zan::LittleZanZoom)zoomNow:(NSWindow*)window {
  auto at = zan::LittleZanZoomAt(
      (CACurrentMediaTime() - _began) * 1000 / _slow, _link.x, _link.y,
      NSMidX(window.frame), NSMidY(window.frame));
  // (a window nothing of which is seen counts as hidden, and its page stops
  // drawing)
  at.opacity = std::max(at.opacity, 0.02);
  return at;
}
// Steps on each frame of the window's screen for `ms`.
- (void)move:(NSWindow*)window for:(double)ms {
  [self stop];
  _moving = window;
  _began = CACurrentMediaTime();
  if (@available(macOS 14.0, *)) {
    CADisplayLink* frames = [window displayLinkWithTarget:self
                                                 selector:@selector(step)];
    [frames addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    _ticker = frames;
  } else {
    NSTimer* frames = [NSTimer timerWithTimeInterval:1.0 / 120
                                              target:self
                                            selector:@selector(step)
                                            userInfo:nil
                                             repeats:YES];
    [NSRunLoop.mainRunLoop addTimer:frames forMode:NSRunLoopCommonModes];
    _ticker = frames;
  }
  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(stop)
                                             name:NSWindowWillCloseNotification
                                           object:window];
  // A screen that gives no frames (asleep, or none) must not leave the window
  // small.
  [self performSelector:@selector(end)
             withObject:nil
             afterDelay:ms * _slow / 1000 + 0.05
                inModes:@[ NSRunLoopCommonModes ]];
  [self step];
}
- (void)step {
  NSWindow* window = _moving;
  if (!window) {
    [self stop];
    return;
  }
  const double ms = (CACurrentMediaTime() - _began) * 1000 / _slow;
  if (_shrinking) {
    Draw(window, zan::LittleZanShrinkAt(zan::LittleZanShrinkProgress(ms), _from,
                                        _link.x, _link.y));
    if (ms >= zan::kLittleZanShrinkMs) {
      // (it stays gone until the window closes)
      [self stop];
      void (^done)() = _done;
      _done = nil;
      if (done) {
        done();
      }
    }
  } else if (ms >= zan::kLittleZanZoomMs ||
             !Draw(window, [self zoomNow:window])) {
    [self stop];
    _zooming = NO;
    Draw(window, AtRest(window));
  }
}
- (void)end {
  _began -= 3600;
  [self step];
}
- (void)stop {
  // (either kind stops on the same message)
  [static_cast<NSTimer*>(_ticker) invalidate];
  _ticker = nil;
  _moving = nil;
  [NSObject cancelPreviousPerformRequestsWithTarget:self
                                           selector:@selector(end)
                                             object:nil];
  [NSNotificationCenter.defaultCenter
      removeObserver:self
                name:NSWindowWillCloseNotification
              object:nil];
}
@end

// Takes the front back from a window that took it by itself while Zan starts.
@interface ZanLittleFront : NSObject
- (instancetype)initWithWindow:(NSWindow*)window;
- (void)releaseHold;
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
- (void)releaseHold {
  _window = nil;
  [NSNotificationCenter.defaultCenter removeObserver:self];
}
- (void)dealloc {
  [NSNotificationCenter.defaultCenter removeObserver:self];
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
  __weak ZanLittleFront* weakSelf = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    ZanLittleFront* strongSelf = weakSelf;
    NSWindow* target = strongSelf ? strongSelf->_window : nil;
    if (target.visible && !target.miniaturized) {
      [target makeKeyAndOrderFront:nil];
    }
  });
}
@end

// A link another app opens makes Zan the active app, and the system brings
// every window of an app it makes active to the front. Zan's other windows go
// back behind the window of that app, so Little Zan alone comes up over it.
@interface ZanLittleAlone : NSObject
+ (void)keep:(NSWindow*)window;
@end

namespace {

char kLittleFrontKey;

// When Zan last became the active app, and the window a link opened just
// before it did (the link and the activation come in either order). In
// NSProcessInfo.systemUptime.
NSTimeInterval g_active_since = -3600;
__weak NSWindow* g_opened = nil;
NSTimeInterval g_opened_at = 0;

// Orders every other window of the app that lies over the frontmost window of
// another app behind that window, in the order they are in.
void PutOthersBack(NSWindow* window) {
  NSArray* on_screen = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID));
  NSMutableArray<NSWindow*>* raised = [NSMutableArray array];
  NSInteger other = 0;
  // (front to back)
  for (NSDictionary* info in on_screen) {
    CGRect bounds = CGRectZero;
    CGRectMakeWithDictionaryRepresentation(
        (__bridge CFDictionaryRef)info[(__bridge id)kCGWindowBounds], &bounds);
    // Ordinary windows a person sees: not a menu bar item, a panel above the
    // rest or an app's unseen helper window.
    if ([info[(__bridge id)kCGWindowLayer] integerValue] != 0 ||
        [info[(__bridge id)kCGWindowAlpha] doubleValue] <= 0 ||
        bounds.size.width < 64 || bounds.size.height < 64) {
      continue;
    }
    const NSInteger number =
        [info[(__bridge id)kCGWindowNumber] integerValue];
    if ([info[(__bridge id)kCGWindowOwnerPID] integerValue] != getpid()) {
      other = number;
      break;
    }
    NSWindow* own = [NSApp windowWithWindowNumber:number];
    // (a child window goes with its parent)
    if (own && own != window && !own.parentWindow) {
      [raised addObject:own];
    }
  }
  if (!other) {
    return;
  }
  for (NSWindow* own in raised.reverseObjectEnumerator) {
    [own orderWindow:NSWindowBelow relativeTo:other];
  }
}

void PutOthersBackSoon(NSWindow* window) {
  __weak NSWindow* weak = window;
  // (the system is still ordering the app's windows in, and Little Zan itself)
  dispatch_async(dispatch_get_main_queue(), ^{
    NSWindow* strong = weak;
    if (strong.visible && !strong.miniaturized) {
      PutOthersBack(strong);
    }
  });
}

}  // namespace

@implementation ZanLittleAlone
// From the start of the process: the first link must know when Zan became the
// active app.
+ (void)load {
  [NSNotificationCenter.defaultCenter
      addObserverForName:NSApplicationDidBecomeActiveNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification*) {
                g_active_since = NSProcessInfo.processInfo.systemUptime;
                NSWindow* opened = g_opened;
                g_opened = nil;
                if (opened &&
                    zan::LittleZanActivatedByLink(
                        (g_opened_at - g_active_since) * 1000)) {
                  PutOthersBackSoon(opened);
                }
              }];
}
+ (void)keep:(NSWindow*)window {
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  if (!NSApp.active) {
    g_opened = window;
    g_opened_at = now;
  } else if (zan::LittleZanActivatedByLink((now - g_active_since) * 1000)) {
    PutOthersBackSoon(window);
  }
}
@end

namespace zan {

void PresentLittleZanWindow(NSWindow* window, bool from_outside) {
  ZanLittleMotion* motion = MotionOf(window);
  motion.link = NSEvent.mouseLocation;
  if (window.visible && window.alphaValue > 0) {
    [motion zoom:window];
  } else {
    [motion waitForWindow:window];
  }
  if (!from_outside) {
    return;
  }
  // Zan was running if it shows a window of its own already.
  for (NSWindow* other in NSApp.windows) {
    if (other != window && other.visible && other.canBecomeMainWindow) {
      [ZanLittleAlone keep:window];
      return;
    }
  }
  objc_setAssociatedObject(window, &kLittleFrontKey,
                           [[ZanLittleFront alloc] initWithWindow:window],
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

void ReleaseLittleZanFrontWindow(NSWindow* window) {
  if (!window) {
    return;
  }
  ZanLittleFront* front = objc_getAssociatedObject(window, &kLittleFrontKey);
  [front releaseHold];
  objc_setAssociatedObject(window, &kLittleFrontKey, nil,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

bool DismissLittleZanWindow(NSWindow* window, void (^done)()) {
  ZanLittleMotion* motion = MotionOf(window);
  if (ReduceMotion() || motion.shrinking || !window.visible ||
      (window.alphaValue <= 0 && !motion.zooming) || window.miniaturized ||
      (window.styleMask & NSWindowStyleMaskFullScreen)) {
    return false;
  }
  // Nothing in it answers the pointer any more.
  window.ignoresMouseEvents = YES;
  [motion shrink:window done:done];
  return true;
}

}  // namespace zan
