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
                                         selector:@selector(windowWillClose)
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
      void (^done)() = _done;
      _done = nil;
      [self stop];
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
- (void)windowWillClose {
  [self stop];
  _done = nil;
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

// Tracks the external app that Little Zan opened over so closing Little Zan
// returns activation to it instead of letting AppKit pull Zan's main window
// to the front over it.
@interface ZanLittleReturn : NSObject
@property(nonatomic) pid_t originPid;
@property(nonatomic) BOOL armed;
@property(nonatomic) BOOL released;
- (instancetype)initWithWindow:(NSWindow*)window originPid:(pid_t)pid;
- (void)disarm;
@end

// A link another app opens makes Zan the active app, and the system brings
// every window of an app it makes active to the front. Zan's other windows go
// back behind the window of that app, so Little Zan alone comes up over it.
@interface ZanLittleAlone : NSObject
+ (void)keep:(NSWindow*)window;
@end

namespace {

char kLittleFrontKey;
char kLittleReturnKey;

NSHashTable<NSWindow*>* LiveLittleZanWindows() {
  static NSHashTable<NSWindow*>* windows = [NSHashTable weakObjectsHashTable];
  return windows;
}

// When Zan last became the active app, and windows a link opened just before
// it did (the link and the activation come in either order). In
// NSProcessInfo.systemUptime.
NSTimeInterval g_active_since = -3600;
pid_t g_pending_origin_pid = 0;
NSTimeInterval g_pending_origin_at = -3600;
bool g_pending_origin_from_workspace = false;

NSMapTable<NSWindow*, NSNumber*>* PendingOpenedWindows() {
  static NSMapTable<NSWindow*, NSNumber*>* pending =
      [NSMapTable weakToStrongObjectsMapTable];
  return pending;
}

// Orders every other non-Little-Zan window of the app that lies over the
// frontmost window of another app behind that window, in the order they are in.
// Returns that other app's PID, or 0 if none was found.
pid_t PutOthersBack(NSWindow* window) {
  NSHashTable<NSWindow*>* live = LiveLittleZanWindows();
  NSArray* on_screen = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID));
  NSMutableArray<NSWindow*>* raised = [NSMutableArray array];
  NSInteger other = 0;
  pid_t other_pid = 0;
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
    const pid_t pid =
        static_cast<pid_t>([info[(__bridge id)kCGWindowOwnerPID] intValue]);
    if (pid != getpid()) {
      other = number;
      other_pid = pid;
      break;
    }
    NSWindow* own = [NSApp windowWithWindowNumber:number];
    // (a child window goes with its parent; never push another live Little Zan
    // window behind the origin app when a batch opens multiple links at once)
    if (own && own != window && !own.parentWindow &&
        ![live containsObject:own]) {
      [raised addObject:own];
    }
  }
  if (!other) {
    return 0;
  }
  for (NSWindow* own in raised.reverseObjectEnumerator) {
    [own orderWindow:NSWindowBelow relativeTo:other];
  }
  return other_pid;
}

bool OtherLittleZanAbove(NSWindow* closing, pid_t origin_pid) {
  NSHashTable<NSWindow*>* live = LiveLittleZanWindows();
  if (live.count <= 1) {
    return false;
  }
  NSArray* on_screen = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID));
  for (NSDictionary* info in on_screen) {
    CGRect bounds = CGRectZero;
    CGRectMakeWithDictionaryRepresentation(
        (__bridge CFDictionaryRef)info[(__bridge id)kCGWindowBounds], &bounds);
    if ([info[(__bridge id)kCGWindowLayer] integerValue] != 0 ||
        [info[(__bridge id)kCGWindowAlpha] doubleValue] <= 0 ||
        bounds.size.width < 64 || bounds.size.height < 64) {
      continue;
    }
    const pid_t pid =
        static_cast<pid_t>([info[(__bridge id)kCGWindowOwnerPID] intValue]);
    if (pid == origin_pid) {
      return false;
    }
    if (pid != getpid()) {
      continue;
    }
    const NSInteger number =
        [info[(__bridge id)kCGWindowNumber] integerValue];
    NSWindow* own = [NSApp windowWithWindowNumber:number];
    if (own && own != closing && [live containsObject:own] && own.visible &&
        !own.miniaturized) {
      return true;
    }
  }
  return false;
}

bool HasFreshPendingOrigin(NSTimeInterval now) {
  // Allow up to kLittleZanFrontHoldMs between PrepareLittleZanExternalOpen and
  // PresentLittleZan in case WebContents/Widget init crosses the 1s activation
  // window.
  return g_pending_origin_pid > 0 && g_pending_origin_pid != getpid() &&
         (now - g_pending_origin_at) * 1000 >= 0 &&
         (now - g_pending_origin_at) * 1000 <= zan::kLittleZanFrontHoldMs;
}

void RecordOrigin(NSWindow* window, pid_t other_pid, BOOL arm) {
  if (!window) {
    return;
  }
  ZanLittleReturn* existing =
      objc_getAssociatedObject(window, &kLittleReturnKey);
  if (existing && existing.released) {
    // Once explicitly released (Promote, OAuth popup, or user switched to a
    // Zan window), never re-arm or recreate from a queued async pass.
    return;
  }
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  const bool has_pending = HasFreshPendingOrigin(now);
  pid_t pid = 0;
  if (has_pending && g_pending_origin_from_workspace) {
    // When Prepare captured NSWorkspace.frontmostApplication before Zan
    // became active, prefer it even if that app is a floating panel.
    pid = g_pending_origin_pid;
  } else if (other_pid > 0 && other_pid != getpid()) {
    pid = other_pid;
  } else if (has_pending) {
    pid = g_pending_origin_pid;
  }
  if (existing) {
    if (existing.originPid <= 0 && pid > 0 && pid != getpid()) {
      existing.originPid = pid;
    }
    if (arm) {
      existing.armed = YES;
    }
    return;
  }
  if (pid <= 0 || pid == getpid()) {
    return;
  }
  ZanLittleReturn* ret = [[ZanLittleReturn alloc] initWithWindow:window
                                                       originPid:pid];
  ret.armed = arm;
  objc_setAssociatedObject(window, &kLittleReturnKey, ret,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

void ApplyAlone(NSWindow* window) {
  if (!window) {
    return;
  }
  // Push other Zan windows behind the origin app synchronously right now so
  // they do not flash over it while waiting for the next runloop turn.
  const pid_t sync_pid = PutOthersBack(window);
  RecordOrigin(window, sync_pid, /*arm=*/NO);
  g_pending_origin_pid = 0;
  g_pending_origin_from_workspace = false;
  __weak NSWindow* weak = window;
  // Belt-and-suspenders pass in case the system finishes ordering the app's
  // windows asynchronously on the next turn.
  dispatch_async(dispatch_get_main_queue(), ^{
    NSWindow* strong = weak;
    if (!strong || !strong.visible || strong.miniaturized) {
      return;
    }
    ZanLittleReturn* existing =
        objc_getAssociatedObject(strong, &kLittleReturnKey);
    if (existing && existing.released) {
      return;
    }
    const pid_t async_pid = PutOthersBack(strong);
    RecordOrigin(strong, async_pid, /*arm=*/YES);
  });
}

NSRunningApplication* ResolveOriginAppToReturn(NSWindow* window) {
  ZanLittleReturn* ret = objc_getAssociatedObject(window, &kLittleReturnKey);
  if (!ret) {
    return nil;
  }
  const pid_t origin_pid = ret.originPid;
  NSRunningApplication* origin_app =
      origin_pid > 0 ? [NSRunningApplication
                           runningApplicationWithProcessIdentifier:origin_pid]
                     : nil;
  const bool has_origin = origin_app != nil && !origin_app.terminated;
  const bool has_other_lz =
      has_origin && OtherLittleZanAbove(window, origin_pid);
  if (!zan::LittleZanShouldReturnToOrigin(has_origin, NSApp.active,
                                          has_other_lz, ret.released)) {
    return nil;
  }
  return origin_app;
}

void FinishDismiss(NSWindow* window, void (^done)()) {
  if (!done) {
    return;
  }
  NSRunningApplication* origin_app = ResolveOriginAppToReturn(window);
  ZanLittleReturn* ret = objc_getAssociatedObject(window, &kLittleReturnKey);
  [ret disarm];
  objc_setAssociatedObject(window, &kLittleReturnKey, nil,
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  if (!origin_app) {
    done();
    return;
  }
  // Keep Little Zan unseen and click-through while cooperatively yielding
  // activation to the origin app. Once NSApp resigns active, -[NSWindow close]
  // will not promote Zan's main browser window to the front over it.
  window.alphaValue = 0;
  window.ignoresMouseEvents = YES;
  __weak NSWindow* weak_window = window;
  __block void (^pending)() = [done copy];
  __block id resign_observer = nil;
  __block id main_observer = nil;
  __block BOOL user_chose_zan = NO;
  void (^complete)(BOOL) = ^(BOOL timed_out) {
    if (!pending) {
      return;
    }
    void (^cb)() = pending;
    pending = nil;
    if (resign_observer) {
      [NSNotificationCenter.defaultCenter removeObserver:resign_observer];
      resign_observer = nil;
    }
    if (main_observer) {
      [NSNotificationCenter.defaultCenter removeObserver:main_observer];
      main_observer = nil;
    }
    NSWindow* closing = weak_window;
    if (timed_out && !user_chose_zan && NSApp.active && closing) {
      // Bind the fallback to the actual -[NSWindow close] rather than a blind
      // dispatch_async that could race with LittleZan::OnShrunk's PostTask,
      // and cancel it if the user selects another Zan window before close.
      __block id close_observer = nil;
      __block id late_main_observer = nil;
      __block BOOL late_user_chose = NO;
      void (^cleanup_late)() = ^{
        if (close_observer) {
          [NSNotificationCenter.defaultCenter removeObserver:close_observer];
          close_observer = nil;
        }
        if (late_main_observer) {
          [NSNotificationCenter.defaultCenter
              removeObserver:late_main_observer];
          late_main_observer = nil;
        }
      };
      late_main_observer = [NSNotificationCenter.defaultCenter
          addObserverForName:NSWindowDidBecomeMainNotification
                      object:nil
                       queue:NSOperationQueue.mainQueue
                  usingBlock:^(NSNotification* note) {
                    NSWindow* front = note.object;
                    if (front && front != closing &&
                        front.canBecomeMainWindow &&
                        ![LiveLittleZanWindows() containsObject:front]) {
                      late_user_chose = YES;
                      cleanup_late();
                    }
                  }];
      close_observer = [NSNotificationCenter.defaultCenter
          addObserverForName:NSWindowWillCloseNotification
                      object:closing
                       queue:NSOperationQueue.mainQueue
                  usingBlock:^(NSNotification*) {
                    const BOOL should_push = !late_user_chose && NSApp.active;
                    cleanup_late();
                    if (should_push) {
                      dispatch_async(dispatch_get_main_queue(), ^{
                        if (NSApp.active) {
                          PutOthersBack(nil);
                        }
                      });
                    }
                  }];
    }
    cb();
  };
  resign_observer = [NSNotificationCenter.defaultCenter
      addObserverForName:NSApplicationDidResignActiveNotification
                  object:nil
                   queue:NSOperationQueue.mainQueue
              usingBlock:^(NSNotification*) {
                complete(NO);
              }];
  main_observer = [NSNotificationCenter.defaultCenter
      addObserverForName:NSWindowDidBecomeMainNotification
                  object:nil
                   queue:NSOperationQueue.mainQueue
              usingBlock:^(NSNotification* note) {
                NSWindow* front = note.object;
                NSWindow* closing = weak_window;
                if (front && front != closing && front.parentWindow != closing &&
                    front.sheetParent != closing &&
                    front.canBecomeMainWindow &&
                    ![LiveLittleZanWindows() containsObject:front]) {
                  // The user explicitly focused a Zan window during the
                  // handoff window: stay in Zan and close immediately.
                  user_chose_zan = YES;
                  complete(NO);
                }
              }];
  if (@available(macOS 14.0, *)) {
    [NSApp yieldActivationToApplication:origin_app];
    [origin_app activateWithOptions:0];
  } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [origin_app activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
  }
  dispatch_after(
      dispatch_time(DISPATCH_TIME_NOW,
                    static_cast<int64_t>(zan::kLittleZanReturnTimeoutMs *
                                         NSEC_PER_MSEC)),
      dispatch_get_main_queue(), ^{
        complete(YES);
      });
}

}  // namespace

@implementation ZanLittleReturn {
  __weak NSWindow* _window;
}
- (instancetype)initWithWindow:(NSWindow*)window originPid:(pid_t)pid {
  if ((self = [super init])) {
    _window = window;
    _originPid = pid;
    [NSNotificationCenter.defaultCenter
        addObserver:self
           selector:@selector(otherBecameMain:)
               name:NSWindowDidBecomeMainNotification
             object:nil];
  }
  return self;
}
- (void)otherBecameMain:(NSNotification*)note {
  if (!_armed || _released) {
    return;
  }
  NSWindow* window = _window;
  NSWindow* front = note.object;
  if (!window || !front || front == window || front.parentWindow == window ||
      front.sheetParent == window || !front.canBecomeMainWindow ||
      [LiveLittleZanWindows() containsObject:front]) {
    return;
  }
  // The person explicitly focused another Zan window: stay in Zan on close.
  [self disarm];
}
- (void)disarm {
  _released = YES;
  _originPid = 0;
  _window = nil;
  [NSNotificationCenter.defaultCenter removeObserver:self];
}
- (void)dealloc {
  [NSNotificationCenter.defaultCenter removeObserver:self];
}
@end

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
                NSMapTable<NSWindow*, NSNumber*>* pending =
                    PendingOpenedWindows();
                NSMutableArray<NSWindow*>* ready = [NSMutableArray array];
                for (NSWindow* opened in pending) {
                  NSNumber* opened_at = [pending objectForKey:opened];
                  if (opened_at &&
                      zan::LittleZanActivatedByLink(
                          (opened_at.doubleValue - g_active_since) * 1000)) {
                    [ready addObject:opened];
                  }
                }
                [pending removeAllObjects];
                for (NSWindow* opened in ready) {
                  ApplyAlone(opened);
                }
              }];
}
+ (void)keep:(NSWindow*)window {
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  if (!NSApp.active) {
    [PendingOpenedWindows() setObject:@(now) forKey:window];
  } else if (zan::LittleZanActivatedByLink((now - g_active_since) * 1000) ||
             HasFreshPendingOrigin(now)) {
    ApplyAlone(window);
  }
}
@end

namespace zan {

void PrepareLittleZanExternalOpenWindow() {
  const NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
  bool has_other_visible = false;
  for (NSWindow* other in NSApp.windows) {
    if (other.visible && other.canBecomeMainWindow) {
      has_other_visible = true;
      break;
    }
  }
  if (!has_other_visible) {
    return;
  }
  if (!NSApp.active) {
    NSRunningApplication* front =
        NSWorkspace.sharedWorkspace.frontmostApplication;
    if (front && front.processIdentifier != getpid()) {
      g_pending_origin_pid = front.processIdentifier;
      g_pending_origin_at = now;
      g_pending_origin_from_workspace = true;
    }
    return;
  }
  if (zan::LittleZanActivatedByLink((now - g_active_since) * 1000)) {
    const pid_t other_pid = PutOthersBack(nil);
    if (other_pid > 0 && other_pid != getpid()) {
      g_pending_origin_pid = other_pid;
      g_pending_origin_at = now;
      g_pending_origin_from_workspace = false;
    }
  }
}

void RegisterLittleZanWindow(NSWindow* window) {
  if (window) {
    [LiveLittleZanWindows() addObject:window];
  }
}

void PresentLittleZanWindow(NSWindow* window, bool from_outside) {
  RegisterLittleZanWindow(window);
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
  ZanLittleReturn* ret = objc_getAssociatedObject(window, &kLittleReturnKey);
  if (!ret) {
    ret = [[ZanLittleReturn alloc] initWithWindow:window originPid:0];
    objc_setAssociatedObject(window, &kLittleReturnKey, ret,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  }
  [ret disarm];
}

bool DismissLittleZanWindow(NSWindow* window, void (^done)()) {
  ZanLittleMotion* motion = MotionOf(window);
  if (motion.shrinking || !window.visible || window.miniaturized ||
      (window.styleMask & NSWindowStyleMaskFullScreen)) {
    return false;
  }
  if (ReduceMotion() || (window.alphaValue <= 0 && !motion.zooming)) {
    if (!ResolveOriginAppToReturn(window)) {
      return false;
    }
    window.ignoresMouseEvents = YES;
    FinishDismiss(window, done);
    return true;
  }
  // Nothing in it answers the pointer any more.
  window.ignoresMouseEvents = YES;
  __weak NSWindow* weak_window = window;
  [motion shrink:window
            done:^{
              NSWindow* strong_window = weak_window;
              if (strong_window) {
                FinishDismiss(strong_window, done);
              }
            }];
  return true;
}

}  // namespace zan
