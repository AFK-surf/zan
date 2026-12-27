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
#include "chrome/browser/ui/zan/zan_little_zan_present_mac.mm"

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
  (void)task;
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
    const CFTimeInterval began = CACurrentMediaTime();
    [motion zoom:little];
    if (NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
      // The person's setting (and a CI desktop's): the window opens in place.
      Check(!motion.zooming && std::abs(DrawnOf(little).scale - 1) < 1e-6 &&
                little.alphaValue == 1,
            "Reduce Motion: no zoom, the window untouched");
      printf("SKIP zoom: Reduce Motion is on\n");
    } else {
      Check(motion.zooming, "the zoom runs");
      double last_scale = 0;
      for (int i = 0; i <= 10; ++i) {
        if (i) {
          Spin(zan::kLittleZanZoomMs / 1000 / 10 * slow);
        }
        if (shots) {
          Shot(shots, NSInsetRect(NSUnionRect(frame, NSMakeRect(link.x, link.y, 1, 1)), -60, -60), i);
        }
        const Drawn drawn = DrawnOf(little);
        // (a busy machine samples late: the policy is asked at the time it is)
        const double ms = (CACurrentMediaTime() - began) * 1000 / slow;
        const auto want = zan::LittleZanZoomAt(ms, link.x, link.y, NSMidX(frame),
                                               NSMidY(frame));
        printf("zoom %3.0f ms: scale %.3f (policy %.3f) middle %.0f,%.0f (policy "
               "%.0f,%.0f) opacity %.2f\n",
               ms, drawn.scale, want.scale, drawn.mid_x, drawn.mid_y, want.cx,
               want.cy, little.alphaValue);
        // Within what a late frame or two of the curve's steepest part move it.
        Check(std::abs(drawn.scale - want.scale) < 0.25 &&
                  std::abs(drawn.mid_x - want.cx) < 0.25 * std::abs(NSMidX(frame) - link.x) + 2 &&
                  std::abs(drawn.mid_y - want.cy) < 0.25 * std::abs(NSMidY(frame) - link.y) + 2,
              "follows the policy's curve");
        if (i == 0) {
          Check(std::abs(drawn.scale - zan::kLittleZanZoomStartScale) < 0.08,
                "starts small");
          Check(std::abs(drawn.mid_x - link.x) < 60 && std::abs(drawn.mid_y - link.y) < 60,
                "starts at the link");
        }
        Check(drawn.scale + 0.02 >= last_scale && drawn.scale <= 1.001, "only grows");
        Check(little.alphaValue > 0, "never unseen");
        // The window itself is what moves: its corners and its shadow are its
        // own all the way, and nothing is left to put back.
        Check(little.opaque == opaque && little.hasShadow == shadow &&
                  [little.backgroundColor isEqual:ground] &&
                  NSEqualRects(little.frame, frame),
              "the window stays as it was made while it moves");
        last_scale = drawn.scale;
      }
      Spin(0.2 * slow);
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
    // link when it closes.
    if (!NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
      NSWindow* held = MakeWindow(asked, true);
      ZanLittleMotion* held_motion = MotionOf(held);
      held.alphaValue = 0;
      [held makeKeyAndOrderFront:nil];
      zan::PresentLittleZanWindow(held, /*from_outside=*/false);
      Spin(0.3);
      Check(!held_motion.zooming && held.alphaValue == 0,
            "no zoom while the window is not seen");
      // NativeWidgetNSWindowBridge, as the first frame arrives.
      held.alphaValue = 1;
      [NSNotificationCenter.defaultCenter
          postNotificationName:NSWindowDidChangeOcclusionStateNotification
                        object:held];
      Check(held_motion.zooming && DrawnOf(held).scale < 0.5,
            "the zoom starts as the window is seen");
      Spin(zan::kLittleZanZoomMs / 1000 + 0.2);
      Check(!held_motion.zooming && std::abs(DrawnOf(held).scale - 1) < 1e-6 &&
                held.alphaValue == 1 && held.hasShadow,
            "the zoom ends with the window as it was made");

      const NSRect held_frame = held.frame;
      // (slowed ten times so a busy machine still samples the curve)
      held_motion.slow = 10;
      __block bool done = false;
      Check(zan::DismissLittleZanWindow(held, ^{
              done = true;
            }),
            "closing shrinks");
      Check(!zan::DismissLittleZanWindow(held, ^{
            }),
            "once");
      Check(held.ignoresMouseEvents && held.hasShadow,
            "a shrinking window takes no clicks and keeps its shadow");
      double last_scale = 2;
      for (int i = 1; i <= 6; ++i) {
        Spin(zan::kLittleZanShrinkMs / 1000 / 5 * 10);
        const Drawn drawn = DrawnOf(held);
        printf("shrink %d: scale %.3f middle %.0f,%.0f opacity %.2f\n", i,
               drawn.scale, drawn.mid_x, drawn.mid_y, held.alphaValue);
        Check(drawn.scale <= last_scale + 0.02, "only shrinks");
        if (i == 1) {
          Check(drawn.scale > zan::kLittleZanZoomStartScale + 0.1,
                "starts at full size");
        }
        last_scale = drawn.scale;
      }
      const Drawn gone = DrawnOf(held);
      const NSPoint mouse = held_motion.link;
      Check(std::abs(gone.scale - zan::kLittleZanZoomStartScale) < 0.02 &&
                std::abs(gone.mid_x - mouse.x) < 4 &&
                std::abs(gone.mid_y - mouse.y) < 4 && held.alphaValue < 0.01 &&
                NSEqualRects(held.frame, held_frame),
            "ends small and gone at the link, and stays so");
      Check(done, "then it is told to close");
      [held close];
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
        [opened close];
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
