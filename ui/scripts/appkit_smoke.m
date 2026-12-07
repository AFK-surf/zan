// Self-verifying AppKit regression smoke test for `libzan_invar_shell.dylib`.
// Covers every Stage 1 ABI, input, drag-region, draft-preservation, and per-window
// macOS Accessibility (AX) gate without needing a full Chromium build:
//   1. Non-overlapping dynamic drag rect: excludes Back/Forward/Reload (210, 26)
//      and updates dynamically when sidebar resizes 240 -> 320.
//   2. Unfocused Return produces ZERO navigate callbacks.
//   3. Clicking Address Bar + Chinese IME commit ("你好Zan") + Return produces
//      EXACTLY ONE `navigate {"url":"你好Zan"}` callback.
//   4. Pushing a fresh snapshot while focused typing "你好Zandraft" preserves
//      the focused draft (never clears to "").
//   5. Two embedded sidebar windows (widA, widB) expose non-zero macOS AX
//      children with distinct per-window tab titles.
//   6. Clean detach of both surfaces with zero crashes.

#include "zan_invar_abi.h"
#import <Cocoa/Cocoa.h>
#import <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_nav_count = 0;
static char g_last_nav[512] = {0};
static char g_last_profile_switch[256] = {0};
static int g_reload_count = 0;
static double g_last_drag_x = -1, g_last_drag_y = -1, g_last_drag_w = -1, g_last_drag_h = -1;

static void on_invoke(void *ctx, uint64_t req, const char *m, uint32_t n,
                      const char *p, uint32_t l) {
  (void)ctx;
  (void)req;
  if (n == 8 && memcmp(m, "navigate", 8) == 0) {
    g_nav_count++;
    size_t copy = l < sizeof(g_last_nav) - 1 ? l : sizeof(g_last_nav) - 1;
    memcpy(g_last_nav, p, copy);
    g_last_nav[copy] = '\0';
  }
  if (n == 19 && memcmp(m, "showProfileInWindow", 19) == 0 && p && l > 0) {
    size_t copy = l < sizeof(g_last_profile_switch) - 1 ? l : sizeof(g_last_profile_switch) - 1;
    memcpy(g_last_profile_switch, p, copy);
    g_last_profile_switch[copy] = '\0';
  }
  if (n == 14 && memcmp(m, "executeCommand", 14) == 0 && p && l > 0) {
    NSString *ps = [[NSString alloc] initWithBytes:p length:l encoding:NSUTF8StringEncoding];
    if ([ps containsString:@"reload"]) {
      g_reload_count++;
    }
  }
}

static void on_drag_rects(void *ctx, const ZanInvarRect *r, uint32_t n) {
  (void)ctx;
  if (n > 0 && r) {
    g_last_drag_x = r[0].x;
    g_last_drag_y = r[0].y;
    g_last_drag_w = r[0].w;
    g_last_drag_h = r[0].h;
  }
}

static void pump(double sec) {
  NSDate *until = [NSDate dateWithTimeIntervalSinceNow:sec];
  while (until.timeIntervalSinceNow > 0) {
    [[NSRunLoop mainRunLoop] runMode:NSDefaultRunLoopMode
                          beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.008]];
  }
}

static void click_at(NSView *v, CGFloat x, CGFloat y) {
  NSPoint pt = [v convertPoint:NSMakePoint(x, v.isFlipped ? y : v.bounds.size.height - y)
                        toView:nil];
  for (NSInteger i = 0; i < 2; i++) {
    NSEvent *e = [NSEvent mouseEventWithType:i ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDown
                                    location:pt
                               modifierFlags:0
                                   timestamp:NSProcessInfo.processInfo.systemUptime
                                windowNumber:v.window.windowNumber
                                     context:nil
                                 eventNumber:0
                                  clickCount:1
                                    pressure:1.0];
    if (i) {
      [v mouseUp:e];
    } else {
      [v mouseDown:e];
    }
  }
  pump(0.15);
}

static BOOL ax_tree_contains(id root, NSString *needle) {
  if (!root) return NO;
  if ([root respondsToSelector:@selector(accessibilityLabel)]) {
    NSString *lbl = [root accessibilityLabel];
    if ([lbl isKindOfClass:NSString.class] && [lbl containsString:needle]) return YES;
  }
  if ([root respondsToSelector:@selector(accessibilityValue)]) {
    id val = [root accessibilityValue];
    if ([val isKindOfClass:NSString.class] && [(NSString *)val containsString:needle]) return YES;
  }
  if ([root respondsToSelector:@selector(accessibilityChildren)]) {
    for (id child in [root accessibilityChildren]) {
      if (ax_tree_contains(child, needle)) return YES;
    }
  }
  return NO;
}

int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc != 2) {
      fprintf(stderr, "Usage: %s <path/to/libzan_invar_shell.dylib>\n", argv[0]);
      return 2;
    }
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

    void *lib = dlopen(argv[1], RTLD_LOCAL | RTLD_NOW);
    if (!lib) {
      fprintf(stderr, "FAIL: dlopen(%s): %s\n", argv[1], dlerror());
      return 2;
    }

    zan_invar_init_fn init = dlsym(lib, "zan_invar_init");
    zan_invar_attach_fn attach = dlsym(lib, "zan_invar_attach");
    zan_invar_native_view_fn nv = dlsym(lib, "zan_invar_native_view");
    zan_invar_push_snapshot_fn push = dlsym(lib, "zan_invar_push_snapshot");
    zan_invar_detach_fn detach = dlsym(lib, "zan_invar_detach");
    if (!init || !attach || !nv || !push || !detach || init(ZAN_INVAR_ABI_VERSION) != 1) {
      fprintf(stderr, "FAIL: ABI symbol lookup or init failed\n");
      return 3;
    }

    ZanInvarHostVtable vt = {sizeof(vt), 0, on_invoke, on_drag_rects, NULL};
    NSWindow *winA = [[NSWindow alloc] initWithContentRect:NSMakeRect(60, 60, 240, 800)
                                                 styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
    winA.releasedWhenClosed = NO;
    int sidA = attach("sidebar", 7, 0, &vt, "winA");
    NSView *boxA = (__bridge NSView *)nv(sidA);
    if (sidA <= 0 || !boxA) {
      fprintf(stderr, "FAIL: attach A failed\n");
      return 4;
    }
    boxA.frame = winA.contentView.bounds;
    boxA.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [winA.contentView addSubview:boxA];
    [winA orderFront:nil];

    NSWindow *winB = [[NSWindow alloc] initWithContentRect:NSMakeRect(340, 60, 240, 800)
                                                 styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskResizable
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
    winB.releasedWhenClosed = NO;
    int sidB = attach("sidebar", 7, 0, &vt, "winB");
    NSView *boxB = (__bridge NSView *)nv(sidB);
    if (sidB <= 0 || !boxB || sidB == sidA) {
      fprintf(stderr, "FAIL: attach B failed\n");
      return 4;
    }
    boxB.frame = winB.contentView.bounds;
    boxB.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [winB.contentView addSubview:boxB];
    [winB orderFront:nil];

    const char *snapA =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"activeUrl\":\"\",\"canGoBack\":true,\"canGoForward\":false,"
        "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
    const char *snapB =
        "{\"windowId\":\"B\",\"activeProfileId\":\"Profile 1\",\"activeTabId\":22,"
        "\"activeUrl\":\"\",\"canGoBack\":false,\"canGoForward\":false,"
        "\"tabs\":[{\"id\":22,\"title\":\"WindowBetaTab\",\"url\":\"https://beta.test\"}]}";
    push(sidA, snapA, (uint32_t)strlen(snapA));
    push(sidB, snapB, (uint32_t)strlen(snapB));
    pump(0.25);

    NSView<NSTextInputClient> *vA = (id)boxA.subviews.lastObject;
    NSView<NSTextInputClient> *vB = (id)boxB.subviews.lastObject;

    // Gate 1: Drag rect excludes Reload at (210, 26), and Reload click fires reload!
    if (!(g_last_drag_w > 0 && g_last_drag_x + g_last_drag_w < 200.0)) {
      fprintf(stderr, "FAIL: Gate 1 — drag rect (%g,%g %gx%g) overlaps Reload at x=210\n",
              g_last_drag_x, g_last_drag_y, g_last_drag_w, g_last_drag_h);
      return 10;
    }
    double dragW240 = g_last_drag_w;
    click_at(vA, 210, 26);
    if (g_reload_count < 1) {
      fprintf(stderr, "FAIL: Gate 1 — clicking Reload at (210,26) did not invoke reload\n");
      return 11;
    }

    // Gate 2: Unfocused Return must produce ZERO navigate callbacks!
    NSEvent *ret = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                    location:NSZeroPoint
                               modifierFlags:0
                                   timestamp:NSProcessInfo.processInfo.systemUptime
                                windowNumber:winA.windowNumber
                                     context:nil
                                  characters:@"\r"
                 charactersIgnoringModifiers:@"\r"
                                   isARepeat:NO
                                     keyCode:36];
    int navBeforeUnfocused = g_nav_count;
    [vA keyDown:ret];
    pump(0.15);
    if (g_nav_count != navBeforeUnfocused) {
      fprintf(stderr, "FAIL: Gate 2 — unfocused Return fired navigate (%d -> %d, last=%s)\n",
              navBeforeUnfocused, g_nav_count, g_last_nav);
      return 12;
    }

    // Gate 3: Focus Address Bar, commit Chinese IME "你好Zan", press Return -> 1 navigate!
    click_at(vA, 90, 91);
    if (![[vA valueForKey:@"imeActive"] boolValue]) {
      fprintf(stderr, "FAIL: Gate 3 — clicking Address Bar at (90,91) did not activate IME\n");
      return 13;
    }
    [vA setMarkedText:@"nihao"
        selectedRange:NSMakeRange(5, 0)
     replacementRange:NSMakeRange(NSNotFound, 0)];
    [vA insertText:@"你好Zan" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.15);
    int navBeforeFocused = g_nav_count;
    [vA keyDown:ret];
    pump(0.15);
    if (g_nav_count != navBeforeFocused + 1 || strstr(g_last_nav, "你好Zan") == NULL) {
      fprintf(stderr, "FAIL: Gate 3 — focused Return expected 1 navigate with 你好Zan, got delta=%d last=%s\n",
              g_nav_count - navBeforeFocused, g_last_nav);
      return 14;
    }

    // Gate 4: Typing "draft" while focused survives a fresh snapshot push!
    [vA insertText:@"draft" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.12);
    NSString *preSnap = [vA valueForKey:@"mirror"];
    push(sidA, snapA, (uint32_t)strlen(snapA));
    pump(0.15);
    NSString *postSnap = [vA valueForKey:@"mirror"];
    if (![preSnap isEqualToString:@"你好Zandraft"] || ![postSnap isEqualToString:@"你好Zandraft"]) {
      fprintf(stderr, "FAIL: Gate 4 — draft wiped by snapshot (pre=%s post=%s)\n",
              preSnap.UTF8String, postSnap.UTF8String);
      return 15;
    }

    // Gate 5: Resize 240 -> 320 updates drag rect width dynamically!
    [winA setContentSize:NSMakeSize(320, 800)];
    pump(0.20);
    if (!(g_last_drag_w > dragW240 + 60.0)) {
      fprintf(stderr, "FAIL: Gate 5 — drag rect width did not track resize 240->320 (%g -> %g)\n",
              dragW240, g_last_drag_w);
      return 16;
    }

    // Gate 6: Per-window macOS AX children > 0 with strictly distinct labels per window!
    (void)[vA accessibilityChildren];
    (void)[vB accessibilityChildren];
    pump(0.20);
    NSArray *kidsA = [vA accessibilityChildren];
    NSArray *kidsB = [vB accessibilityChildren];
    BOOL hasAlpha = ax_tree_contains(vA, @"WindowAlphaTab") && !ax_tree_contains(vA, @"WindowBetaTab");
    BOOL hasBeta = ax_tree_contains(vB, @"WindowBetaTab") && !ax_tree_contains(vB, @"WindowAlphaTab");
    if (kidsA.count == 0 || kidsB.count == 0 || !hasAlpha || !hasBeta) {
      fprintf(stderr, "FAIL: Gate 6 — per-window AX broken (kidsA=%lu kidsB=%lu hasAlpha=%d hasBeta=%d)\n",
              (unsigned long)kidsA.count, (unsigned long)kidsB.count, hasAlpha, hasBeta);
      return 17;
    }

    // Gate 7: Switching to a different Profile's blank tab MUST clear Default's draft!
    click_at(vA, 210, 26);
    const char *blankProfile2 =
        "{\"activeProfileId\":\"Profile 2\",\"activeTabId\":33,\"activeUrl\":\"about:blank\","
        "\"tabs\":[{\"id\":33,\"title\":\"Blank\"}]}";
    push(sidA, blankProfile2, (uint32_t)strlen(blankProfile2));
    pump(0.20);
    click_at(vA, 80, 91);
    NSString *afterSwitchMirror = [vA valueForKey:@"mirror"] ?: @"";
    if ([afterSwitchMirror isEqualToString:@"你好Zandraft"] || afterSwitchMirror.length != 0) {
      fprintf(stderr, "FAIL: Gate 7 — stale Default draft leaked into Profile 2 blank tab (mirror=%s)\n",
              afterSwitchMirror.UTF8String);
      return 18;
    }

    // Gate 8: Clicking a legacy Space lacking profileId while in Profile 1 MUST target "Default"!
    const char *legacySpaces =
        "{\"activeProfileId\":\"Profile 1\",\"activeSpaceId\":\"work\","
        "\"spaces\":[{\"id\":\"home\",\"name\":\"Home\"},{\"id\":\"work\",\"name\":\"Work\",\"profileId\":\"Profile 1\"}],"
        "\"tabs\":[]}";
    push(sidB, legacySpaces, (uint32_t)strlen(legacySpaces));
    pump(0.20);
    click_at(vB, 30, 146);
    if (strstr(g_last_profile_switch, "\"Default\"") == NULL) {
      fprintf(stderr, "FAIL: Gate 8 — legacy Home space targeted wrong profile: %s\n",
              g_last_profile_switch);
      return 19;
    }

    [boxA removeFromSuperview];
    [boxB removeFromSuperview];
    detach(sidA);
    detach(sidB);
    [winA close];
    [winB close];

    printf("{\"ok\":true,\"dragW240\":%.1f,\"dragW320\":%.1f,\"reloadCount\":%d,\"unfocusedReturnNav\":0,\"focusedReturnNav\":1,\"lastNav\":%s,\"draftPreserved\":true,\"crossProfileDraftCleared\":true,\"legacySpaceSwitch\":%s,\"axKidsA\":%lu,\"axKidsB\":%lu,\"axDistinct\":true}\n",
           dragW240, g_last_drag_w, g_reload_count, g_last_nav, g_last_profile_switch,
           (unsigned long)kidsA.count, (unsigned long)kidsB.count);
    fflush(stdout);
    return 0;
  }
}
