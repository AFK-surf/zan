// Runs zan_little_zan_present_mac.mm, the file the browser builds, on a real
// AppKit window shaped as Little Zan's (a full-size content view under a clear
// title bar): the window itself, corners and shadow, grows out of the link's
// place and comes to rest on its frame, one opened by the link that started the app takes the
// front back from a window that opens by itself after it, and one opened by a
// link from another app sends the running app's other windows back behind
// that app's window.
//
//   little_zan_present_test [--shots <dir>]
//   little_zan_present_test --other     (the other app: a window of its own)
//
// --shots slows the zoom ten times and saves what is on screen at each tenth
// of it.
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

// Deterministic clock hook for curve verification (default: real media time).
static bool g_fake_clock = false;
static CFTimeInterval g_fake_now = 1000.0;
static CFTimeInterval TestMediaTime() {
  return g_fake_clock ? g_fake_now : CACurrentMediaTime();
}

#define CACurrentMediaTime() TestMediaTime()
#include "chrome/browser/ui/zan/zan_little_zan_present_mac.mm"
#undef CACurrentMediaTime

@interface ZanLittleMotion (TestStep)
- (void)step;
@end

@interface DisplayLinkProbe : NSObject
@property(nonatomic) int ticks;
@end
@implementation DisplayLinkProbe
- (void)onTick {
  ++_ticks;
}
@end

// Independent analytic reference curves (not sharing LittleZanZoomAt /
// LittleZanShrinkProgress with policy.h) so regressions that swap damping for
// linear interpolation are caught directly.
static double ExpectedZoomProgress(double t_ms) {
  const double u = 8.0 * std::clamp(t_ms / 240.0, 0.0, 1.0);
  return (1.0 - (1.0 + u) * std::exp(-u)) / (1.0 - 9.0 * std::exp(-8.0));
}
static double ExpectedZoomOpacity(double t_ms) {
  const double fade = std::clamp(t_ms / 85.0, 0.0, 1.0);
  return std::max(1.0 - (1.0 - fade) * (1.0 - fade), 0.02);
}
static double ExpectedShrinkProgress(double t_ms) {
  const double x = std::clamp(t_ms / 180.0, 0.0, 1.0);
  // Solve cubic-bezier(0, 0, 0.58, 1) for y(x).
  const auto bezier = [](double a, double b, double s) {
    return 3.0 * (1.0 - s) * (1.0 - s) * s * a + 3.0 * (1.0 - s) * s * s * b +
           s * s * s;
  };
  double lo = 0.0, hi = 1.0;
  for (int i = 0; i < 40; ++i) {
    const double mid = 0.5 * (lo + hi);
    (bezier(0.0, 0.58, mid) < x ? lo : hi) = mid;
  }
  return bezier(0.0, 1.0, 0.5 * (lo + hi));
}

// A test process is not let to the front of other apps. The front is a matter
// between this app's own windows: the app counts as the active one. (An app
// that is not the active one calls each window it last made key its key
// window, so the front is read from the order of the windows.)
@interface FrontApp : NSApplication
@end
static bool g_app_active = true;
@implementation FrontApp
- (BOOL)isActive {
  return g_app_active;
}
@end

// The ordinary windows on screen, front to back, as the window server has them.
static NSArray<NSNumber*>* OnScreen() {
  NSArray* list = CFBridgingRelease(CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID));
  NSMutableArray<NSNumber*>* numbers = [NSMutableArray array];
  for (NSDictionary* info in list) {
    if ([info[(__bridge id)kCGWindowLayer] integerValue] == 0) {
      [numbers addObject:info[(__bridge id)kCGWindowNumber]];
    }
  }
  return numbers;
}
// Whether window `upper` lies over window `lower` on screen.
static bool Above(NSInteger upper, NSInteger lower) {
  NSArray<NSNumber*>* order = OnScreen();
  const NSUInteger a = [order indexOfObject:@(upper)];
  const NSUInteger b = [order indexOfObject:@(lower)];
  return a != NSNotFound && b != NSNotFound && a < b;
}

static bool Over(NSWindow* upper, NSWindow* lower) {
  return [NSApp.orderedWindows indexOfObject:upper] <
         [NSApp.orderedWindows indexOfObject:lower];
}

static void Check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL: %s\n", what);
    exit(1);
  }
}

static void Spin(double seconds) {
  [NSRunLoop.currentRunLoop
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

// A window as LittleZanNativeWidget makes it, the frame and the page drawn
// as layers.
static NSWindow* MakeWindow(NSRect frame, bool little) {
  NSWindowStyleMask mask =
      NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
      NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
  if (little) {
    mask |= NSWindowStyleMaskFullSizeContentView;
  }
  NSWindow* window = [[NSWindow alloc] initWithContentRect:frame
                                                 styleMask:mask
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
  window.releasedWhenClosed = NO;
  if (!little) {
    window.title = @"Browser window";
    return window;
  }
  window.titlebarAppearsTransparent = YES;
  window.titleVisibility = NSWindowTitleHidden;
  NSView* content = window.contentView;
  content.wantsLayer = YES;
  content.layer.backgroundColor =
      [NSColor colorWithSRGBRed:0.84 green:0.80 blue:0.93 alpha:1].CGColor;
  const auto card = zan::LittleZanCardBounds(
      static_cast<int>(NSWidth(frame)), static_cast<int>(NSHeight(frame)), 8,
      10.0f);
  CALayer* page = [CALayer layer];
  page.frame = CGRectMake(card.x, 8, card.w, card.h);
  page.cornerRadius = card.radius;
  page.backgroundColor = NSColor.whiteColor.CGColor;
  page.shadowOpacity = 0.24;
  page.shadowRadius = 4;
  page.shadowOffset = CGSizeMake(0, -3);
  [content.layer addSublayer:page];
  return window;
}

// How the window server draws the window: `scale` times its size, its middle
// at (mid_x, mid_y) in AppKit's screen coordinates.
extern "C" CGError CGSGetWindowTransform(int connection,
                                         uint32_t window,
                                         CGAffineTransform* transform);
struct Drawn {
  double scale = 0, mid_x = 0, mid_y = 0;
};
static Drawn DrawnOf(NSWindow* window) {
  CGAffineTransform to_window;
  Check(CGSGetWindowTransform(CGSMainConnectionID(),
                              static_cast<uint32_t>(window.windowNumber),
                              &to_window) == kCGErrorSuccess,
        "the window server tells how it draws the window");
  const double scale = 1 / to_window.a;
  return {scale, -to_window.tx * scale + scale * NSWidth(window.frame) / 2,
          NSMaxY(NSScreen.screens.firstObject.frame) + to_window.ty * scale -
              scale * NSHeight(window.frame) / 2};
}

static void Shot(NSString* dir, NSRect area, int index) {
  NSScreen* screen = NSScreen.screens.firstObject;
  NSString* rect = [NSString
      stringWithFormat:@"%d,%d,%d,%d", static_cast<int>(NSMinX(area)),
                       static_cast<int>(NSHeight(screen.frame) - NSMaxY(area)),
                       static_cast<int>(NSWidth(area)),
                       static_cast<int>(NSHeight(area))];
  NSTask* task = [NSTask
      launchedTaskWithLaunchPath:@"/usr/sbin/screencapture"
                       arguments:@[
                         @"-x", @"-R", rect,
                         [dir stringByAppendingFormat:@"/zoom-%02d.png", index]
                       ]];
  [task waitUntilExit];
}

int main(int argc, char** argv) {
  @autoreleasepool {
    NSString* shots = nil;
    if (argc == 3 && !strcmp(argv[1], "--shots")) {
      shots = @(argv[2]);
    }
    if (argc == 2 && !strcmp(argv[1], "--other")) {
      // Another app: one window, shown over what is there; its number on
      // stdout. Lives until its stdin closes.
      [NSApplication sharedApplication];
      [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
      const NSRect area = NSScreen.screens.firstObject.visibleFrame;
      NSWindow* window = MakeWindow(
          NSMakeRect(NSMidX(area) - 300, NSMidY(area) - 200, 600, 400), false);
      window.title = @"Another app";
      [window orderFrontRegardless];
      printf("%ld\n", static_cast<long>(window.windowNumber));
      fflush(stdout);
      [NSFileHandle.fileHandleWithStandardInput
          waitForDataInBackgroundAndNotify];
      [NSNotificationCenter.defaultCenter
          addObserverForName:NSFileHandleDataAvailableNotification
                      object:nil
                       queue:nil
                  usingBlock:^(NSNotification*) {
                    exit(0);
                  }];
      [NSApp run];
      return 0;
    }
    [FrontApp sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp finishLaunching];
    [NSApp activateIgnoringOtherApps:YES];
    Spin(0.3);

    const NSRect screen = NSScreen.screens.firstObject.visibleFrame;
    const NSRect asked = NSMakeRect(NSMidX(screen) - 380, NSMidY(screen) - 260,
                                    760, 520);

    // 1. The zoom, on the file's own motion with the link's place given.
    NSWindow* little = MakeWindow(asked, true);
    const NSRect frame = little.frame;
    // The link: low and left of the window, where the pointer is not.
    const NSPoint link = NSMakePoint(NSMinX(frame) - 120, NSMinY(frame) - 60);
    NSColor* ground = little.backgroundColor;
    const BOOL opaque = little.opaque, shadow = little.hasShadow;
    const double slow = shots ? 10 : 1;
    [little makeKeyAndOrderFront:nil];
    Spin(0.1);  // (the window server places it)
    const Drawn made = DrawnOf(little);
    Check(std::abs(made.scale - 1) < 1e-6 &&
              std::abs(made.mid_x - NSMidX(frame)) < 0.01 &&
              std::abs(made.mid_y - NSMidY(frame)) < 0.01,
          "a window at rest is read as drawn on its frame");
    ZanLittleMotion* motion = MotionOf(little);
    motion.link = link;
    motion.slow = slow;
    g_fake_now = 1000.0;
    g_fake_clock = true;
    [motion zoom:little];
    // Cancel the real-time `end` fallback during fake-clock stepping so slow
    // `--shots` captures or host pauses cannot jump the animation to rest.
    [NSObject cancelPreviousPerformRequestsWithTarget:motion
                                             selector:@selector(end)
                                               object:nil];
    if (NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
      g_fake_clock = false;
      // The person's setting (and a CI desktop's): the window opens in place.
      Check(!motion.zooming && std::abs(DrawnOf(little).scale - 1) < 1e-6 &&
                little.alphaValue == 1,
            "Reduce Motion: no zoom, the window untouched");
      printf("SKIP zoom: Reduce Motion is on\n");
    } else {
      Check(motion.zooming, "the zoom runs");
      const double zoom_points_ms[] = {0, 20, 40, 80, 120, 180, 240, 260};
      const int n_points =
          shots ? 11 : static_cast<int>(sizeof(zoom_points_ms) / sizeof(double));
      double last_scale = 0;
      for (int i = 0; i < n_points; ++i) {
        const double t_ms =
            shots ? (zan::kLittleZanZoomMs * i / 10.0) : zoom_points_ms[i];
        g_fake_now = 1000.0 + (t_ms * slow) / 1000.0;
        if (i > 0) {
          [motion step];
        }
        if (shots) {
          Shot(shots, NSInsetRect(NSUnionRect(frame, NSMakeRect(link.x, link.y, 1, 1)), -60, -60), i);
        }
        const Drawn drawn = DrawnOf(little);
        const double alpha = little.alphaValue;
        const double p = ExpectedZoomProgress(t_ms);
        const double want_scale =
            t_ms >= 240.0 ? 1.0 : std::lerp(0.22, 1.0, p);
        const double want_cx =
            t_ms >= 240.0 ? NSMidX(frame) : std::lerp(link.x, NSMidX(frame), p);
        const double want_cy =
            t_ms >= 240.0 ? NSMidY(frame) : std::lerp(link.y, NSMidY(frame), p);
        const double want_alpha =
            t_ms >= 240.0 ? 1.0 : ExpectedZoomOpacity(t_ms);
        printf("zoom %3.0f ms: scale %.3f (ref %.3f) middle %.0f,%.0f (ref "
               "%.0f,%.0f) opacity %.2f\n",
               t_ms, drawn.scale, want_scale, drawn.mid_x, drawn.mid_y, want_cx,
               want_cy, alpha);
        Check(std::abs(drawn.scale - want_scale) < 0.005 &&
                  std::abs(drawn.mid_x - want_cx) < 1.5 &&
                  std::abs(drawn.mid_y - want_cy) < 1.5 &&
                  std::abs(alpha - want_alpha) < 0.02,
              "follows the critically damped zoom curve");
        if (i == 0) {
          Check(std::abs(drawn.scale - 0.22) < 0.005, "starts small");
          Check(std::abs(drawn.mid_x - link.x) < 1.5 &&
                    std::abs(drawn.mid_y - link.y) < 1.5,
                "starts at the link");
        } else if (t_ms < 240.0) {
          Check(motion.zooming, "still zooming before 240 ms");
          Check(drawn.scale > last_scale + 0.001, "strictly grows");
        }
        if (std::abs(t_ms - 40.0) < 1e-6) {
          // Critically damped curve at 40 ms (~0.521) is well ahead of linear
          // (0.22 + 0.78 * 40 / 240 = 0.350).
          const double linear_scale = 0.22 + (1.0 - 0.22) * (40.0 / 240.0);
          Check(drawn.scale > linear_scale + 0.12,
                "zoom curve is critically damped, not linear");
        }
        Check(drawn.scale + 1e-4 >= last_scale && drawn.scale <= 1.001,
              "only grows");
        Check(alpha > 0, "never unseen");
        // The window itself is what moves: its corners and its shadow are its
        // own all the way, and nothing is left to put back.
        Check(little.opaque == opaque && little.hasShadow == shadow &&
                  [little.backgroundColor isEqual:ground] &&
                  NSEqualRects(little.frame, frame),
              "the window stays as it was made while it moves");
        last_scale = drawn.scale;
      }
      if (shots) {
        // Advance past 240 ms so floating-point rounding at slow=10
        // (1002.4 - 1000.0 -> 239.99999999999773 ms) still settles cleanly.
        g_fake_now = 1000.0 + (260.0 * slow) / 1000.0;
        [motion step];
      }
      g_fake_clock = false;
      const Drawn rest = DrawnOf(little);
      Check(!motion.zooming && std::abs(rest.scale - 1) < 1e-6 &&
                std::abs(rest.mid_x - NSMidX(frame)) < 0.01 &&
                std::abs(rest.mid_y - NSMidY(frame)) < 0.01 &&
                little.alphaValue == 1,
            "comes to rest on its frame, fully seen");
    }
    [little close];

    // 1b. As Chromium shows it: the window is held at alphaValue 0 until its
    // first frame, and the zoom waits for that. Then it shrinks back into the
    // link when it closes. Driven on the deterministic clock first, followed by
    // a real-clock async CADisplayLink start/finish smoke check.
    if (!NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
      NSWindow* held = MakeWindow(asked, true);
      const NSRect held_frame = held.frame;
      ZanLittleMotion* held_motion = MotionOf(held);
      held.alphaValue = 0;
      [held makeKeyAndOrderFront:nil];
      zan::PresentLittleZanWindow(held, /*from_outside=*/false);
      Spin(0.05);
      Check(!held_motion.zooming && held.alphaValue == 0,
            "no zoom while the window is not seen");
      const NSPoint held_link = held_motion.link;
      // NativeWidgetNSWindowBridge, as the first frame arrives.
      g_fake_now = 2000.0;
      g_fake_clock = true;
      held.alphaValue = 1;
      [NSNotificationCenter.defaultCenter
          postNotificationName:NSWindowDidChangeOcclusionStateNotification
                        object:held];
      [NSObject cancelPreviousPerformRequestsWithTarget:held_motion
                                               selector:@selector(end)
                                                 object:nil];
      const Drawn held_start = DrawnOf(held);
      Check(held_motion.zooming &&
                std::abs(held_start.scale - 0.22) < 0.005 &&
                std::abs(held_start.mid_x - held_link.x) < 1.5 &&
                std::abs(held_start.mid_y - held_link.y) < 1.5,
            "the zoom starts small at the link as the window is seen");
      for (double t_ms : {40.0, 120.0, 240.0, 260.0}) {
        g_fake_now = 2000.0 + t_ms / 1000.0;
        [held_motion step];
        const Drawn d = DrawnOf(held);
        const double p = ExpectedZoomProgress(t_ms);
        const double want_s = t_ms >= 240.0 ? 1.0 : std::lerp(0.22, 1.0, p);
        const double want_x =
            t_ms >= 240.0 ? NSMidX(held_frame)
                          : std::lerp(held_link.x, NSMidX(held_frame), p);
        const double want_y =
            t_ms >= 240.0 ? NSMidY(held_frame)
                          : std::lerp(held_link.y, NSMidY(held_frame), p);
        Check(std::abs(d.scale - want_s) < 0.005 &&
                  std::abs(d.mid_x - want_x) < 1.5 &&
                  std::abs(d.mid_y - want_y) < 1.5,
              "held zoom follows curve from link to frame");
      }
      const Drawn held_end = DrawnOf(held);
      Check(!held_motion.zooming && std::abs(held_end.scale - 1) < 1e-6 &&
                std::abs(held_end.mid_x - NSMidX(held_frame)) < 0.01 &&
                std::abs(held_end.mid_y - NSMidY(held_frame)) < 0.01 &&
                held.alphaValue == 1 && held.hasShadow,
            "the zoom ends with the window centered on its frame");

      // Deterministic shrink curve back into `held_link`.
      g_fake_now = 3000.0;
      __block bool done = false;
      Check(zan::DismissLittleZanWindow(held, ^{
              done = true;
            }),
            "closing shrinks");
      [NSObject cancelPreviousPerformRequestsWithTarget:held_motion
                                               selector:@selector(end)
                                                 object:nil];
      Check(!zan::DismissLittleZanWindow(held, ^{
            }),
            "once");
      Check(held.ignoresMouseEvents && held.hasShadow,
            "a shrinking window takes no clicks and keeps its shadow");
      double last_scale = 2.0;
      for (double t_ms : {0.0, 30.0, 60.0, 90.0, 120.0, 150.0, 180.0, 200.0}) {
        g_fake_now = 3000.0 + t_ms / 1000.0;
        if (t_ms > 0.0) {
          [held_motion step];
        }
        const Drawn drawn = DrawnOf(held);
        const double alpha = held.alphaValue;
        const double p = ExpectedShrinkProgress(t_ms);
        const double want_scale = std::lerp(1.0, 0.22, p);
        const double want_cx = std::lerp(NSMidX(held_frame), held_link.x, p);
        const double want_cy = std::lerp(NSMidY(held_frame), held_link.y, p);
        const double want_alpha = 1.0 - p;
        printf("shrink %3.0f ms: scale %.3f (ref %.3f) middle %.0f,%.0f (ref "
               "%.0f,%.0f) opacity %.2f\n",
               t_ms, drawn.scale, want_scale, drawn.mid_x, drawn.mid_y, want_cx,
               want_cy, alpha);
        Check(std::abs(drawn.scale - want_scale) < 0.005 &&
                  std::abs(drawn.mid_x - want_cx) < 1.5 &&
                  std::abs(drawn.mid_y - want_cy) < 1.5 &&
                  std::abs(alpha - want_alpha) < 0.02,
              "shrink follows the ease-out curve");
        if (t_ms == 0.0) {
          Check(std::abs(drawn.scale - 1.0) < 0.005 && !done,
                "starts at full size");
        } else if (t_ms <= 180.0) {
          Check(drawn.scale < last_scale - 0.001, "strictly shrinks");
          if (t_ms < 180.0) {
            Check(!done, "does not finish shrink early");
          }
        }
        last_scale = drawn.scale;
      }
      g_fake_clock = false;
      const Drawn gone = DrawnOf(held);
      Check(std::abs(gone.scale - 0.22) < 0.005 &&
                std::abs(gone.mid_x - held_link.x) < 1.5 &&
                std::abs(gone.mid_y - held_link.y) < 1.5 &&
                held.alphaValue < 0.01 &&
                NSEqualRects(held.frame, held_frame),
            "ends small and gone at the link, and stays so");
      Check(done, "then it is told to close");
      [held close];

      // Real CADisplayLink callback verification (proves the display link
      // actually advances intermediate frames rather than relying only on the
      // delayed `end` fallback, and stops/releases once complete).
      {
        bool display_link_ticks = false;
        if (@available(macOS 14.0, *)) {
          NSWindow* probe_win = MakeWindow(asked, true);
          [probe_win makeKeyAndOrderFront:nil];
          DisplayLinkProbe* probe = [[DisplayLinkProbe alloc] init];
          CADisplayLink* probe_link =
              [probe_win displayLinkWithTarget:probe selector:@selector(onTick)];
          [probe_link addToRunLoop:NSRunLoop.mainRunLoop
                           forMode:NSRunLoopCommonModes];
          const CFTimeInterval probe_guard = CACurrentMediaTime() + 2.0;
          while (probe.ticks == 0 && CACurrentMediaTime() < probe_guard) {
            Spin(0.02);
          }
          [probe_link invalidate];
          display_link_ticks = probe.ticks > 0;
          [probe_win close];
        }
        if (!display_link_ticks) {
          printf("SKIP displaylink: CADisplayLink did not tick on this display\n");
        } else {
          __weak ZanLittleMotion* weak_dl_motion = nil;
          @autoreleasepool {
            NSWindow* dl_win = MakeWindow(asked, true);
            const NSRect dl_frame = dl_win.frame;
            [dl_win makeKeyAndOrderFront:nil];
            ZanLittleMotion* dl_motion = MotionOf(dl_win);
            weak_dl_motion = dl_motion;
            dl_motion.link = link;
            // Cancel the real-time `end` fallback so only a real CADisplayLink
            // callback can advance the window to t = 80 ms, even across long
            // host pauses.
            dl_motion.slow = 10;
            g_fake_now = 4000.0;
            g_fake_clock = true;
            [dl_motion zoom:dl_win];
            [NSObject cancelPreviousPerformRequestsWithTarget:dl_motion
                                                     selector:@selector(end)
                                                       object:nil];
            Check(dl_motion.zooming &&
                      std::abs(DrawnOf(dl_win).scale - 0.22) < 0.005,
                  "displaylink check starts at initial scale");
            const double target_p = ExpectedZoomProgress(80.0);
            const double target_scale = std::lerp(0.22, 1.0, target_p);
            const double target_cx = std::lerp(link.x, NSMidX(dl_frame), target_p);
            const double target_cy = std::lerp(link.y, NSMidY(dl_frame), target_p);
            g_fake_now = 4000.0 + (80.0 * 10.0) / 1000.0;
            // Do not call [dl_motion step]; pump NSRunLoop so the real
            // CADisplayLink callback advances the window to t = 80 ms.
            const CFTimeInterval mid_guard = CACurrentMediaTime() + 2.0;
            while (std::abs(DrawnOf(dl_win).scale - target_scale) >= 0.005 &&
                   CACurrentMediaTime() < mid_guard) {
              Spin(0.02);
            }
            const Drawn dl_mid = DrawnOf(dl_win);
            Check(dl_motion.zooming &&
                      std::abs(dl_mid.scale - target_scale) < 0.005 &&
                      std::abs(dl_mid.mid_x - target_cx) < 1.5 &&
                      std::abs(dl_mid.mid_y - target_cy) < 1.5,
                  "real CADisplayLink advances window to intermediate frame");
            // Advance fake clock past 240 ms and let CADisplayLink settle it.
            g_fake_now = 4000.0 + (260.0 * 10.0) / 1000.0;
            const CFTimeInterval end_guard = CACurrentMediaTime() + 5.0;
            while (dl_motion.zooming && CACurrentMediaTime() < end_guard) {
              Spin(0.02);
            }
            g_fake_clock = false;
            Check(!dl_motion.zooming &&
                      std::abs(DrawnOf(dl_win).scale - 1.0) < 1e-6,
                  "real CADisplayLink settles zoom at rest");
            [dl_win orderOut:nil];
            [dl_win close];
          }
          Spin(0.05);
          Check(weak_dl_motion == nil,
                "CADisplayLink is invalidated and motion releases after completion");
        }
      }

      // Real-clock async CADisplayLink / runloop start-to-finish smoke check
      // (zero wall-clock curve or initial-frame thresholds; generous 10 s
      // safety guard only prevents infinite hang if completion is dropped).
      NSWindow* async_win = MakeWindow(asked, true);
      const NSRect async_frame = async_win.frame;
      [async_win makeKeyAndOrderFront:nil];
      ZanLittleMotion* async_motion = MotionOf(async_win);
      async_motion.link = link;
      [async_motion zoom:async_win];
      const CFTimeInterval async_zoom_guard = CACurrentMediaTime() + 10.0;
      while (async_motion.zooming && CACurrentMediaTime() < async_zoom_guard) {
        Spin(0.02);
      }
      Check(!async_motion.zooming,
            "async zoom finished within safety guard (frame source or fallback active)");
      const Drawn async_rest = DrawnOf(async_win);
      Check(std::abs(async_rest.scale - 1) < 1e-6 &&
                std::abs(async_rest.mid_x - NSMidX(async_frame)) < 0.01 &&
                std::abs(async_rest.mid_y - NSMidY(async_frame)) < 0.01 &&
                async_win.alphaValue == 1,
            "async zoom completes and rests on its frame");
      __block bool async_done = false;
      Check(zan::DismissLittleZanWindow(async_win, ^{
              async_done = true;
            }),
            "async dismiss starts shrink");
      const CFTimeInterval async_shrink_guard = CACurrentMediaTime() + 10.0;
      while (!async_done && CACurrentMediaTime() < async_shrink_guard) {
        Spin(0.02);
      }
      Check(async_done,
            "async shrink invoked done callback within safety guard");
      const Drawn async_gone = DrawnOf(async_win);
      Check(std::abs(async_gone.scale - 0.22) < 0.02 &&
                std::abs(async_gone.mid_x - link.x) < 4 &&
                std::abs(async_gone.mid_y - link.y) < 4 &&
                async_win.alphaValue < 0.01,
            "async shrink completes at the link");
      [async_win close];
    }

    // 2. The front.
    // The link started the app: no window of its own is shown yet.
    little = MakeWindow(asked, true);
    [little makeKeyAndOrderFront:nil];
    zan::PresentLittleZanWindow(little, /*from_outside=*/true);
    Spin(0.4);
    if (!little.keyWindow) {
      // A desktop that gives a test process no key window has no front to hold.
      printf("SKIP front: the window could not be made key\n");
      printf("Little Zan presentation passed (zoom only)\n");
      return 0;
    }
    NSWindow* browser = MakeWindow(NSInsetRect(asked, -160, -120), false);
    [browser makeKeyAndOrderFront:nil];  // (as startup shows it: by itself)
    Spin(0.3);
    Check(little.keyWindow && Over(little, browser),
          "took the front back from the browser window, and lies over it");

    // Releasing the front hold on the same window that just proved it reclaims
    // focus cancels both an already-queued async reclaim and later activation
    // notices (e.g. when Little Zan opens an OAuth popup window).
    NSWindow* popup = MakeWindow(NSInsetRect(asked, 80, 60), false);
    popup.title = @"OAuth popup";
    [popup makeKeyAndOrderFront:nil];
    // `makeKeyAndOrderFront:` synchronously notifies ZanLittleFront::lost:,
    // queueing a main-queue reclaim; releasing before the queue drains must
    // cancel that reclaim so `popup` keeps focus.
    zan::ReleaseLittleZanFrontWindow(little);
    __block bool drained = false;
    dispatch_async(dispatch_get_main_queue(), ^{
      drained = true;
    });
    for (int i = 0; i < 50 && !drained; ++i) {
      Spin(0.01);
    }
    Check(drained, "main queue drained");
    Check(popup.keyWindow && Over(popup, little),
          "releasing the front hold cancels queued reclaim and lets popup stay in front");
    // A subsequent activation of another window stays uncontested too.
    [browser makeKeyAndOrderFront:nil];
    drained = false;
    dispatch_async(dispatch_get_main_queue(), ^{
      drained = true;
    });
    for (int i = 0; i < 50 && !drained; ++i) {
      Spin(0.01);
    }
    Check(drained && browser.keyWindow && Over(browser, little),
          "subsequent activation after release stays uncontested");
    [popup close];
    [little close];
    Spin(0.1);

    // The app was running (its browser window is shown): no hold.
    NSWindow* later = MakeWindow(asked, true);
    [later makeKeyAndOrderFront:nil];
    zan::PresentLittleZanWindow(later, /*from_outside=*/true);
    Spin(0.4);
    [browser makeKeyAndOrderFront:nil];
    Spin(0.3);
    Check(browser.keyWindow && Over(browser, later),
          "a running Zan's windows are left to the person");
    [later close];

    // Opened from the page's own menu: no hold either.
    [browser orderOut:nil];
    NSWindow* menu = MakeWindow(asked, true);
    [menu makeKeyAndOrderFront:nil];
    zan::PresentLittleZanWindow(menu, /*from_outside=*/false);
    Spin(0.4);
    [browser makeKeyAndOrderFront:nil];
    Spin(0.3);
    Check(browser.keyWindow && Over(browser, menu),
          "a link opened from the menu holds nothing");
    [menu close];

    // 3. Alone over another app. The person is in another app, its window
    // over the running app's browser window.
    [browser makeKeyAndOrderFront:nil];
    NSTask* app = [[NSTask alloc] init];
    app.executableURL = [NSURL fileURLWithPath:@(argv[0])];
    app.arguments = @[ @"--other" ];
    NSPipe* out = [NSPipe pipe];
    NSPipe* in = [NSPipe pipe];
    app.standardOutput = out;
    app.standardInput = in;
    Check([app launchAndReturnError:nil], "the other app starts");
    NSData* line = out.fileHandleForReading.availableData;
    const NSInteger other =
        [[NSString alloc] initWithData:line encoding:NSUTF8StringEncoding]
            .integerValue;
    for (int i = 0; i < 20 && !Above(other, browser.windowNumber); ++i) {
      Spin(0.1);
    }
    if (!Above(other, browser.windowNumber)) {
      printf("SKIP alone: another app's window could not be shown over this "
             "one's\n");
    } else {
      // Its link makes this app the active one: the system brings the browser
      // window to the front, then Little Zan opens.
      const auto link = [&](bool active_first) {
        NSWindow* opened = MakeWindow(asked, true);
        const auto activate = [&] {
          [browser orderFrontRegardless];
          for (int i = 0; i < 20 && !Above(browser.windowNumber, other); ++i) {
            Spin(0.05);
          }
          Check(Above(browser.windowNumber, other),
                "the system brought the browser window over the other app");
          g_app_active = true;
          [NSNotificationCenter.defaultCenter
              postNotificationName:NSApplicationDidBecomeActiveNotification
                            object:NSApp];
        };
        g_app_active = false;
        if (active_first) {
          activate();
        }
        // The active app's new window comes to the front. This process is
        // not the active one for the system, which would leave a window it
        // only orders front behind the other app's key window.
        [opened orderFrontRegardless];
        zan::PresentLittleZanWindow(opened, /*from_outside=*/true);
        if (!active_first) {
          activate();
        }
        for (int i = 0; i < 40 && !(Above(opened.windowNumber, other) &&
                                    Above(other, browser.windowNumber));
             ++i) {
          Spin(0.05);
        }
        NSArray<NSNumber*>* order = OnScreen();
        printf("alone (%s): Little Zan %lu, other app %lu, browser %lu of %lu\n",
               active_first ? "active, then the link" : "the link, then active",
               (unsigned long)[order indexOfObject:@(opened.windowNumber)],
               (unsigned long)[order indexOfObject:@(other)],
               (unsigned long)[order indexOfObject:@(browser.windowNumber)],
               (unsigned long)order.count);
        return opened;
      };
      for (bool active_first : {true, false}) {
        NSWindow* opened = link(active_first);
        Check(Above(opened.windowNumber, other) &&
                  Above(other, browser.windowNumber),
              active_first
                  ? "Little Zan alone over the other app (active, then the link)"
                  : "Little Zan alone over the other app (the link, then active)");
        Check(browser.visible && !browser.miniaturized,
              "the browser window is behind, not hidden");
        // Verify return-to-origin is recorded for the other app's PID and
        // closing Little Zan leaves `browser` behind `other` instead of
        // letting AppKit raise `browser` over `other`.
        ZanLittleReturn* ret =
            objc_getAssociatedObject(opened, &kLittleReturnKey);
        Check(ret != nil && ret.originPid == app.processIdentifier &&
                  !ret.released,
              "origin app PID is recorded for return on close");
        __block bool dismissed = false;
        Check(zan::DismissLittleZanWindow(opened, ^{
                [opened close];
                dismissed = true;
              }),
              "dismissing Little Zan opened from another app runs handoff");
        const CFTimeInterval close_guard = CACurrentMediaTime() + 5.0;
        while (!dismissed && CACurrentMediaTime() < close_guard) {
          Spin(0.02);
        }
        Check(dismissed, "dismiss completed and closed Little Zan");
        Spin(0.15);
        Check(Above(other, browser.windowNumber),
              "closing Little Zan leaves the browser window behind the other app");
      }
      // PrepareLittleZanExternalOpenWindow pushes the browser window behind
      // the other app synchronously before Little Zan is even created.
      {
        [browser orderFrontRegardless];
        for (int i = 0; i < 20 && !Above(browser.windowNumber, other); ++i) {
          Spin(0.05);
        }
        Check(Above(browser.windowNumber, other),
              "browser starts above other app before external open prepare");
        g_app_active = true;
        [NSNotificationCenter.defaultCenter
            postNotificationName:NSApplicationDidBecomeActiveNotification
                          object:NSApp];
        g_pending_origin_pid = 0;
        zan::PrepareLittleZanExternalOpenWindow();
        Check(g_pending_origin_pid == app.processIdentifier,
              "PrepareLittleZanExternalOpenWindow records origin app synchronously");
        for (int i = 0; i < 20 && !Above(other, browser.windowNumber); ++i) {
          Spin(0.05);
        }
        Check(Above(other, browser.windowNumber),
              "PrepareLittleZanExternalOpenWindow pushes browser behind other app without waiting for Little Zan");
      }
      // Releasing the front hold (e.g. Promote / OAuth popup) disarms
      // return-to-origin and prevents any queued async pass from recreating it.
      {
        NSWindow* promoted = link(/*active_first=*/true);
        ZanLittleReturn* ret =
            objc_getAssociatedObject(promoted, &kLittleReturnKey);
        Check(ret != nil && ret.originPid == app.processIdentifier,
              "promoted candidate recorded origin before release");
        zan::ReleaseLittleZanFrontWindow(promoted);
        Spin(0.05);
        ZanLittleReturn* after =
            objc_getAssociatedObject(promoted, &kLittleReturnKey);
        Check(after != nil && after.released && after.originPid == 0 &&
                  ResolveOriginAppToReturn(promoted) == nil,
              "ReleaseLittleZanFrontWindow keeps return-to-origin disarmed across async pass");
        [promoted close];
        Spin(0.1);
      }
      // Two Little Zan windows opened in the same external batch before
      // activation both stay above the origin app and both record
      // return-to-origin; dismissing them in reverse order (L2 then L1)
      // returns focus to the origin app only when the last window closes.
      {
        g_app_active = false;
        g_pending_origin_pid = 0;
        g_pending_origin_from_workspace = false;
        NSWindow* first = MakeWindow(asked, true);
        zan::RegisterLittleZanWindow(first);
        [first orderFrontRegardless];
        zan::PresentLittleZanWindow(first, /*from_outside=*/true);

        NSWindow* second = MakeWindow(asked, true);
        zan::RegisterLittleZanWindow(second);
        [second orderFrontRegardless];
        zan::PresentLittleZanWindow(second, /*from_outside=*/true);

        [browser orderFrontRegardless];
        for (int i = 0; i < 20 && !Above(browser.windowNumber, other); ++i) {
          Spin(0.05);
        }
        Check(Above(browser.windowNumber, other),
              "browser came above other app on activation before batch handoff");
        g_app_active = true;
        [NSNotificationCenter.defaultCenter
            postNotificationName:NSApplicationDidBecomeActiveNotification
                          object:NSApp];
        for (int i = 0;
             i < 40 && !(Above(first.windowNumber, other) &&
                         Above(second.windowNumber, other) &&
                         Above(other, browser.windowNumber));
             ++i) {
          Spin(0.05);
        }
        Check(Above(first.windowNumber, other) &&
                  Above(second.windowNumber, other) &&
                  Above(other, browser.windowNumber),
              "batch-opened Little Zan windows stay above the origin app while browser stays behind");
        // Drain main queue so both ZanLittleReturn observers are armed, then
        // verify making `second` (already registered via RegisterLittleZanWindow)
        // main does NOT disarm `first`'s return-to-origin.
        Spin(0.05);
        ZanLittleReturn* ret1 =
            objc_getAssociatedObject(first, &kLittleReturnKey);
        ZanLittleReturn* ret2 =
            objc_getAssociatedObject(second, &kLittleReturnKey);
        Check(ret1 != nil && ret1.armed &&
                  ret1.originPid == app.processIdentifier && !ret1.released &&
                  ret2 != nil && ret2.armed &&
                  ret2.originPid == app.processIdentifier && !ret2.released,
              "both batch-opened windows record and arm return-to-origin after a single activation");
        [NSNotificationCenter.defaultCenter
            postNotificationName:NSWindowDidBecomeMainNotification
                          object:second];
        Check(!ret1.released,
              "making another registered Little Zan window main does not disarm return-to-origin");
        // Dismiss second (L2) first: L1 is still open, so L2 must not return
        // focus yet (ResolveOriginAppToReturn returns nil while L1 is above).
        Check(ResolveOriginAppToReturn(second) == nil,
              "closing second window while first is open defers return-to-origin");
        __block bool second_closed = false;
        if (!zan::DismissLittleZanWindow(second, ^{
              [second close];
              second_closed = true;
            })) {
          [second close];
          second_closed = true;
        }
        const CFTimeInterval guard2 = CACurrentMediaTime() + 5.0;
        while (!second_closed && CACurrentMediaTime() < guard2) {
          Spin(0.02);
        }
        Check(second_closed && first.visible &&
                  Above(first.windowNumber, other) &&
                  Above(other, browser.windowNumber),
              "closing second leaves first above origin and browser behind");
        // Now dismiss first (L1): last Little Zan closes and returns to origin.
        Check(ResolveOriginAppToReturn(first) != nil,
              "closing last Little Zan window resolves origin app for return");
        __block bool first_closed = false;
        Check(zan::DismissLittleZanWindow(first, ^{
                [first close];
                first_closed = true;
              }),
              "dismissing last Little Zan window runs return handoff");
        const CFTimeInterval guard1 = CACurrentMediaTime() + 5.0;
        while (!first_closed && CACurrentMediaTime() < guard1) {
          Spin(0.02);
        }
        Check(first_closed, "last Little Zan window closed");
        Spin(0.15);
        Check(Above(other, browser.windowNumber),
              "closing last batch-opened Little Zan leaves browser behind origin app");
      }
      // Closing mid-shrink (e.g. Cmd+Q) must not leak the window or motion
      // via an ARC retain cycle through `_done`.
      if (!NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
        __weak NSWindow* weak_aborted = nil;
        __weak ZanLittleMotion* weak_motion = nil;
        @autoreleasepool {
          NSWindow* aborted = MakeWindow(asked, true);
          weak_aborted = aborted;
          weak_motion = MotionOf(aborted);
          [aborted makeKeyAndOrderFront:nil];
          Check(zan::DismissLittleZanWindow(aborted, ^{
                }),
                "mid-shrink abort test starts shrink");
          [aborted close];
        }
        Spin(0.05);
        Check(weak_aborted == nil && weak_motion == nil,
              "closing mid-shrink clears _done and releases window and motion");
      }
      // Explicitly focusing the browser window while Little Zan is open
      // disarms return-to-origin so closing Little Zan stays in Zan.
      {
        NSWindow* focused_away = link(/*active_first=*/true);
        // Drain main queue so PutOthersBackSoon arms ZanLittleReturn.
        Spin(0.05);
        ZanLittleReturn* ret =
            objc_getAssociatedObject(focused_away, &kLittleReturnKey);
        Check(ret != nil && ret.armed && !ret.released,
              "return-to-origin is armed after initial open settles");
        [NSNotificationCenter.defaultCenter
            postNotificationName:NSWindowDidBecomeMainNotification
                          object:browser];
        Check(ret.released,
              "focusing another Zan window disarms return-to-origin");
        [focused_away close];
        Spin(0.1);
      }
      // The app was the active one already (a launcher's panel over it): its
      // windows stay where they are.
      g_active_since -= 60;
      [browser orderFrontRegardless];
      NSWindow* panel_link = MakeWindow(asked, true);
      [panel_link makeKeyAndOrderFront:nil];
      zan::PresentLittleZanWindow(panel_link, /*from_outside=*/true);
      Spin(0.5);
      Check(Above(browser.windowNumber, other),
            "an app that was in front keeps its windows in front");
      [panel_link close];
    }
    [in.fileHandleForWriting closeFile];
    [app waitUntilExit];
    printf("Little Zan presentation passed\n");
  }
  return 0;
}
