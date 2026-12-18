// Runs zan_little_zan_present_mac.mm, the file the browser builds, on a real
// AppKit window shaped as Little Zan's (a full-size content view under a clear
// title bar): the window grows out of the link's place and comes to rest as
// it was made, and one opened by the link that started the app takes the
// front back from a window that opens by itself after it.
//
//   little_zan_present_test [--shots <dir>]
//
// --shots slows the zoom ten times (the layer's own clock, nothing in the
// tested file) and saves what is on screen at each tenth of it.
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
@implementation FrontApp
- (BOOL)isActive {
  return YES;
}
@end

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
    [FrontApp sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp finishLaunching];
    [NSApp activateIgnoringOtherApps:YES];
    Spin(0.3);

    const NSRect screen = NSScreen.screens.firstObject.visibleFrame;
    const NSRect asked = NSMakeRect(NSMidX(screen) - 380, NSMidY(screen) - 260,
                                    760, 520);

    // 1. The zoom, on the file's own function with the link's place given.
    NSWindow* little = MakeWindow(asked, true);
    const NSRect frame = little.frame;
    // The link: low and left of the window, where the pointer is not.
    const NSPoint link = NSMakePoint(NSMinX(frame) - 120, NSMinY(frame) - 60);
    NSColor* ground = little.backgroundColor;
    const BOOL opaque = little.opaque, shadow = little.hasShadow;
    CALayer* layer = WindowLayer(little);
    Check(layer != nil, "the frame view has a layer");
    const double slow = shots ? 10 : 1;
    layer.speed = 1 / slow;
    [little makeKeyAndOrderFront:nil];
    ZoomFromLink(little, 0xFFD6CCEEu, link);
    if (NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
      // The person's setting (and a CI desktop's): the window opens in place.
      Check([layer animationForKey:@"zanLittleZoom"] == nil &&
                little.opaque == opaque && little.hasShadow == shadow &&
                [little.backgroundColor isEqual:ground],
            "Reduce Motion: no zoom, the window untouched");
      printf("SKIP zoom: Reduce Motion is on\n");
    } else {
      Check([layer animationForKey:@"zanLittleZoom"] != nil, "zoom is added");
      Check(!little.opaque && !little.hasShadow, "clear and shadowless meanwhile");
      Check(NSEqualRects(little.frame, frame), "the window's own frame never moves");
      [CATransaction flush];
      // (the zoom starts as it is committed)
      const CFTimeInterval began = CACurrentMediaTime();
      CALayer* top = layer;
      while (top.superlayer) {
        top = top.superlayer;
      }
      double last_scale = 0;
      for (int i = 0; i <= 10; ++i) {
        if (i) {
          Spin(zan::kLittleZanZoomMs / 1000 / 10 * slow);
        }
        if (shots) {
          Shot(shots, NSInsetRect(NSUnionRect(frame, NSMakeRect(link.x, link.y, 1, 1)), -40, -40), i);
        }
        CALayer* shown = layer.presentationLayer;
        const CGRect box = [shown convertRect:shown.bounds
                                      toLayer:top.presentationLayer];
        const double scale = CGRectGetWidth(box) / NSWidth(frame);
        const double mid_x = NSMinX(frame) + CGRectGetMidX(box);
        const double mid_y = NSMinY(frame) + CGRectGetMidY(box);
        // (a busy machine samples late: the policy is asked at the time it is)
        const double ms = (CACurrentMediaTime() - began) * 1000 / slow;
        const auto want = zan::LittleZanZoomAt(ms, link.x, link.y, NSMidX(frame),
                                               NSMidY(frame));
        printf("zoom %3.0f ms: scale %.3f (policy %.3f) middle %.0f,%.0f (policy "
               "%.0f,%.0f) opacity %.2f\n",
               ms, scale, want.scale, mid_x, mid_y, want.cx, want.cy,
               shown.opacity);
        // Within what a late frame or two of the curve's steepest part move it.
        Check(std::abs(scale - want.scale) < 0.25 &&
                  std::abs(mid_x - want.cx) < 0.25 * std::abs(NSMidX(frame) - link.x) + 2 &&
                  std::abs(mid_y - want.cy) < 0.25 * std::abs(NSMidY(frame) - link.y) + 2,
              "follows the policy's curve");
        if (i == 0) {
          Check(std::abs(scale - zan::kLittleZanZoomStartScale) < 0.08,
                "starts small");
          Check(std::abs(mid_x - link.x) < 60 && std::abs(mid_y - link.y) < 60,
                "starts at the link");
        }
        Check(scale + 0.02 >= last_scale && scale <= 1.001, "only grows");
        last_scale = scale;
      }
      Spin(0.2 * slow);
      Check([layer animationForKey:@"zanLittleZoom"] == nil, "zoom is gone");
      Check(CATransform3DIsIdentity(layer.presentationLayer.transform) ||
                CATransform3DEqualToTransform(layer.presentationLayer.transform,
                                              layer.transform),
            "at rest the layer is AppKit's own again");
      Check(little.opaque == opaque && little.hasShadow == shadow &&
                [little.backgroundColor isEqual:ground],
            "the window is as it was made");
    }
    layer.speed = 1;
    [little close];

    // 1b. As Chromium shows it: the window is held at alphaValue 0 until its
    // first frame, and the zoom waits for that. Then it shrinks back into the
    // link when it closes.
    if (!NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion) {
      NSWindow* held = MakeWindow(asked, true);
      CALayer* held_layer = WindowLayer(held);
      held.alphaValue = 0;
      [held makeKeyAndOrderFront:nil];
      zan::PresentLittleZanWindow(held, 0xFFD6CCEEu, /*from_outside=*/false);
      Spin(0.3);
      Check([held_layer animationForKey:@"zanLittleZoom"] == nil,
            "no zoom while the window is not seen");
      // NativeWidgetNSWindowBridge, as the first frame arrives.
      held.alphaValue = 1;
      [NSNotificationCenter.defaultCenter
          postNotificationName:NSWindowDidChangeOcclusionStateNotification
                        object:held];
      Check([held_layer animationForKey:@"zanLittleZoom"] != nil,
            "the zoom starts as the window is seen");
      Spin(zan::kLittleZanZoomMs / 1000 + 0.2);
      Check([held_layer animationForKey:@"zanLittleZoom"] == nil && held.hasShadow,
            "the zoom ends with the window as it was made");

      const NSRect held_frame = held.frame;
      // (slowed ten times so a busy machine still samples the curve)
      held_layer.speed = 0.1;
      __block bool done = false;
      Check(zan::DismissLittleZanWindow(held, ^{
              done = true;
            }),
            "closing shrinks");
      Check(!zan::DismissLittleZanWindow(held, ^{
            }),
            "once");
      Check(held.ignoresMouseEvents && !held.hasShadow,
            "a shrinking window is clear and takes no clicks");
      [CATransaction flush];
      CALayer* top = held_layer;
      while (top.superlayer) {
        top = top.superlayer;
      }
      double last_scale = 2;
      for (int i = 1; i <= 6; ++i) {
        Spin(zan::kLittleZanShrinkMs / 1000 / 5 * 10);
        CALayer* shown = held_layer.presentationLayer;
        const CGRect box = [shown convertRect:shown.bounds
                                      toLayer:top.presentationLayer];
        const double scale = CGRectGetWidth(box) / NSWidth(held_frame);
        printf("shrink %d: scale %.3f middle %.0f,%.0f opacity %.2f\n", i, scale,
               NSMinX(held_frame) + CGRectGetMidX(box),
               NSMinY(held_frame) + CGRectGetMidY(box), shown.opacity);
        Check(scale <= last_scale + 0.02, "only shrinks");
        if (i == 1) {
          Check(scale > zan::kLittleZanZoomStartScale + 0.1, "starts at full size");
        }
        last_scale = scale;
      }
      CALayer* shown = held_layer.presentationLayer;
      const CGRect box = [shown convertRect:shown.bounds
                                    toLayer:top.presentationLayer];
      const NSPoint mouse = NSEvent.mouseLocation;
      Check(std::abs(CGRectGetWidth(box) / NSWidth(held_frame) -
                     zan::kLittleZanZoomStartScale) < 0.02 &&
                std::abs(NSMinX(held_frame) + CGRectGetMidX(box) - mouse.x) < 4 &&
                std::abs(NSMinY(held_frame) + CGRectGetMidY(box) - mouse.y) < 4 &&
                shown.opacity < 0.01,
            "ends small and gone at the link, and stays so");
      Spin(0.2);
      Check(done, "then it is told to close");
      [held close];
    }

    // 2. The front.
    // The link started the app: no window of its own is shown yet.
    little = MakeWindow(asked, true);
    [little makeKeyAndOrderFront:nil];
    zan::PresentLittleZanWindow(little, 0xFFD6CCEEu, /*from_outside=*/true);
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
    [little close];
    Spin(0.1);

    // The app was running (its browser window is shown): no hold.
    NSWindow* later = MakeWindow(asked, true);
    [later makeKeyAndOrderFront:nil];
    zan::PresentLittleZanWindow(later, 0xFFD6CCEEu, /*from_outside=*/true);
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
    zan::PresentLittleZanWindow(menu, 0xFFD6CCEEu, /*from_outside=*/false);
    Spin(0.4);
    [browser makeKeyAndOrderFront:nil];
    Spin(0.3);
    Check(browser.keyWindow && Over(browser, menu),
          "a link opened from the menu holds nothing");
    printf("Little Zan presentation passed\n");
  }
  return 0;
}
