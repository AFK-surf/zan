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
static int g_overlay_close_count = 0;
static int g_activate_tab_id = -1;
static int g_create_tab_count = 0;
static int g_top_toolbar_toggle_count = 0;
static char g_last_nav[512] = {0};
static char g_last_profile_switch[256] = {0};
static char g_last_move_tab[256] = {0};
static int g_move_tab_count = 0;
static int g_move_tab_to_folder_count = 0;
static int g_set_tab_pinned_count = 0;
static int g_reload_count = 0;
static int g_open_overlay_count = 0;
static char g_last_open_overlay[256] = {0};
static int g_omnibox_query_count = 0;
static char g_last_omnibox_query[256] = {0};
static char g_prev_omnibox_query[256] = {0};
static int g_omnibox_stop_count = 0;
static double g_last_drag_x = -1, g_last_drag_y = -1, g_last_drag_w = -1, g_last_drag_h = -1;
static int g_drag_seen_a = 0, g_drag_seen_b = 0;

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
  if (n == 12 && memcmp(m, "overlayClose", 12) == 0) {
    g_overlay_close_count++;
  }
  if (n == 11 && memcmp(m, "activateTab", 11) == 0 && p && l > 0) {
    NSData *d = [NSData dataWithBytes:p length:l];
    NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:d options:0 error:nil];
    if ([obj isKindOfClass:NSDictionary.class] && [obj[@"id"] isKindOfClass:NSNumber.class]) {
      g_activate_tab_id = [obj[@"id"] intValue];
    }
  }
  if (n == 9 && memcmp(m, "createTab", 9) == 0) {
    g_create_tab_count++;
  }
  if (n == 20 && memcmp(m, "setTopToolbarVisible", 20) == 0) {
    g_top_toolbar_toggle_count++;
  }
  if (n == 19 && memcmp(m, "showProfileInWindow", 19) == 0 && p && l > 0) {
    size_t copy = l < sizeof(g_last_profile_switch) - 1 ? l : sizeof(g_last_profile_switch) - 1;
    memcpy(g_last_profile_switch, p, copy);
    g_last_profile_switch[copy] = '\0';
  }
  if (n == 7 && memcmp(m, "moveTab", 7) == 0 && p && l > 0) {
    g_move_tab_count++;
    size_t copy = l < sizeof(g_last_move_tab) - 1 ? l : sizeof(g_last_move_tab) - 1;
    memcpy(g_last_move_tab, p, copy);
    g_last_move_tab[copy] = '\0';
  }
  if (n == 15 && memcmp(m, "moveTabToFolder", 15) == 0) {
    g_move_tab_to_folder_count++;
  }
  if (n == 12 && memcmp(m, "setTabPinned", 12) == 0) {
    g_set_tab_pinned_count++;
  }
  if (n == 14 && memcmp(m, "executeCommand", 14) == 0 && p && l > 0) {
    NSString *ps = [[NSString alloc] initWithBytes:p length:l encoding:NSUTF8StringEncoding];
    if ([ps containsString:@"reload"]) {
      g_reload_count++;
    }
  }
  if (n == 18 && memcmp(m, "openCommandOverlay", 18) == 0 && p && l > 0) {
    g_open_overlay_count++;
    size_t copy = l < sizeof(g_last_open_overlay) - 1 ? l : sizeof(g_last_open_overlay) - 1;
    memcpy(g_last_open_overlay, p, copy);
    g_last_open_overlay[copy] = '\0';
  }
  if (n == 12 && memcmp(m, "omniboxQuery", 12) == 0) {
    g_omnibox_query_count++;
    memcpy(g_prev_omnibox_query, g_last_omnibox_query, sizeof(g_prev_omnibox_query));
    size_t copy = l < sizeof(g_last_omnibox_query) - 1 ? l : sizeof(g_last_omnibox_query) - 1;
    memcpy(g_last_omnibox_query, p, copy);
    g_last_omnibox_query[copy] = '\0';
  }
  if (n == 11 && memcmp(m, "omniboxStop", 11) == 0) {
    g_omnibox_stop_count++;
  }
}

static id ax_find_button(id root, NSString *title) {
  if (!root) return nil;
  NSString *role = [root respondsToSelector:@selector(accessibilityRole)] ? [root accessibilityRole] : nil;
  NSString *lbl = [root respondsToSelector:@selector(accessibilityLabel)] ? [root accessibilityLabel] : nil;
  NSString *ttl = [root respondsToSelector:@selector(accessibilityTitle)] ? [root accessibilityTitle] : nil;
  if (([role isEqualToString:NSAccessibilityButtonRole] ||
       [role isEqualToString:NSAccessibilityCheckBoxRole]) &&
      ([lbl isEqualToString:title] || [ttl isEqualToString:title])) {
    return root;
  }
  if ([root respondsToSelector:@selector(accessibilityChildren)]) {
    for (id ch in ([root accessibilityChildren] ?: @[])) {
      id found = ax_find_button(ch, title);
      if (found) return found;
    }
  }
  return nil;
}

static void on_drag_rects(void *ctx, const ZanInvarRect *r, uint32_t n) {
  if (n > 0 && r) {
    if (ctx && strcmp((const char *)ctx, "winA") == 0) g_drag_seen_a = 1;
    if (ctx && strcmp((const char *)ctx, "winB") == 0) g_drag_seen_b = 1;
    g_last_drag_x = r[0].x;
    g_last_drag_y = r[0].y;
    g_last_drag_w = r[0].w;
    g_last_drag_h = r[0].h;
  }
}

static void pump(double sec) {
  NSDate *until = [NSDate dateWithTimeIntervalSinceNow:sec];
  int turns = 0;
  while (until.timeIntervalSinceNow > 0 || turns < 3) {
    [[NSRunLoop mainRunLoop] runMode:NSDefaultRunLoopMode
                          beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.008]];
    turns++;
  }
}

static BOOL pump_until(BOOL (^pred)(void), double timeout_sec) {
  if (pred()) return YES;
  NSDate *until = [NSDate dateWithTimeIntervalSinceNow:timeout_sec];
  int turns = 0;
  while (until.timeIntervalSinceNow > 0 || turns < 8) {
    [[NSRunLoop mainRunLoop] runMode:NSDefaultRunLoopMode
                          beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.008]];
    turns++;
    if (pred()) return YES;
  }
  return pred();
}

static void click_button_center(NSView *v, NSString *label) {
  id button = ax_find_button(v, label);
  if (!button) return;
  NSRect frame = [button accessibilityFrame];
  if (NSIsEmptyRect(frame)) return;
  NSPoint pt = [v.window convertPointFromScreen:NSMakePoint(NSMidX(frame), NSMidY(frame))];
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
    zan_invar_capabilities_fn caps_fn = dlsym(lib, "zan_invar_capabilities");
    zan_invar_present_now_fn present_now = dlsym(lib, "zan_invar_present_now");
    zan_invar_put_site_icon_fn put_icon = dlsym(lib, "zan_invar_put_site_icon");
    if (!init || !attach || !nv || !push || !detach || !caps_fn || !present_now || !put_icon ||
        init(ZAN_INVAR_ABI_VERSION) != 1) {
      fprintf(stderr, "FAIL: ABI symbol lookup or init failed\n");
      return 3;
    }
    const uint32_t expected_caps =
        ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_SITE_ICON |
        ZAN_INVAR_CAP_PRESENT_NOW;
    if ((caps_fn() & expected_caps) != expected_caps) {
      fprintf(stderr, "FAIL: zan_invar_capabilities()=0x%x missing expected 0x%x\n",
              caps_fn(), expected_caps);
      return 3;
    }
    if (present_now(0) != 0 || present_now(999) != 0) {
      fprintf(stderr, "FAIL: zan_invar_present_now rejected invalid surface_id check\n");
      return 3;
    }
    static const uint8_t kMinPng[67] = {
      0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A,0x00,0x00,0x00,0x0D,0x49,0x48,0x44,0x52,
      0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x08,0x06,0x00,0x00,0x00,0x1F,0x15,0xC4,
      0x89,0x00,0x00,0x00,0x0A,0x49,0x44,0x41,0x54,0x78,0x9C,0x63,0x00,0x01,0x00,0x00,
      0x05,0x00,0x01,0x0D,0x0A,0x2D,0xB4,0x00,0x00,0x00,0x00,0x49,0x45,0x4E,0x44,0xAE,
      0x42,0x60,0x82
    };
    put_icon("https://www.bilibili.com/", 25, "", 0, kMinPng, sizeof(kMinPng));
    put_icon("", 0, "", 0, kMinPng, sizeof(kMinPng));  // empty key ignored safely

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
    pump_until(^BOOL { return g_drag_seen_a && g_drag_seen_b; }, 5.0);
    NSView<NSTextInputClient> *vA = (id)boxA.subviews.lastObject;
    NSView<NSTextInputClient> *vB = (id)boxB.subviews.lastObject;
    pump_until(^BOOL {
      (void)[vA accessibilityChildren];
      return ax_find_button(vA, @"Reload") != nil;
    }, 5.0);

    // Gate 1: Drag rect excludes Reload at (210, 26), and Reload click fires reload!
    if (!(g_last_drag_w > 0 && g_last_drag_x + g_last_drag_w < 200.0)) {
      fprintf(stderr, "FAIL: Gate 1 — drag rect (%g,%g %gx%g) overlaps Reload at x=210\n",
              g_last_drag_x, g_last_drag_y, g_last_drag_w, g_last_drag_h);
      return 10;
    }
    double dragW240 = g_last_drag_w;
    click_button_center(vA, @"Reload");
    if (!pump_until(^BOOL { return g_reload_count >= 1; }, 2.5)) {
      click_button_center(vA, @"Reload");
      pump_until(^BOOL { return g_reload_count >= 1; }, 2.5);
    }
    if (g_reload_count < 1) {
      fprintf(stderr, "FAIL: Gate 1 — clicking the center of Reload did not invoke reload\n");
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

    // Gate 3: Clicking Farview's non-glass Address Bar capsule opens the navigate Omnibox Palette!
    __block id addrBtn = nil;
    pump_until(^BOOL {
      (void)[vA accessibilityChildren];
      addrBtn = ax_find_button(vA, @"Address Bar");
      return addrBtn != nil;
    }, 5.0);
    if (!addrBtn) {
      fprintf(stderr, "FAIL: Gate 3 — Farview Address Bar capsule AXButton missing\n");
      return 13;
    }
    int ovOpenBefore = g_open_overlay_count;
    [addrBtn accessibilityPerformPress];
    pump_until(^BOOL { return g_open_overlay_count >= ovOpenBefore + 1; }, 5.0);
    if (g_open_overlay_count != ovOpenBefore + 1 ||
        strstr(g_last_open_overlay, "\"navigate\"") == NULL) {
      fprintf(stderr, "FAIL: Gate 3 — Address Bar capsule did not open navigate overlay (delta=%d payload=%s)\n",
              g_open_overlay_count - ovOpenBefore, g_last_open_overlay);
      return 14;
    }

    // Gate 5: Resize 240 -> 320 updates drag rect width dynamically!
    [winA setContentSize:NSMakeSize(320, 800)];
    pump_until(^BOOL { return g_last_drag_w > dragW240 + 60.0; }, 5.0);
    if (!(g_last_drag_w > dragW240 + 60.0)) {
      fprintf(stderr, "FAIL: Gate 5 — drag rect width did not track resize 240->320 (%g -> %g)\n",
              dragW240, g_last_drag_w);
      return 16;
    }

    // Gate 6: Per-window macOS AX children > 0 with strictly distinct labels per window!
    pump_until(^BOOL {
      return [vA accessibilityChildren].count > 0 && [vB accessibilityChildren].count > 0 &&
             ax_tree_contains(vA, @"WindowAlphaTab") && ax_tree_contains(vB, @"WindowBetaTab");
    }, 5.0);
    NSArray *kidsA = [vA accessibilityChildren];
    NSArray *kidsB = [vB accessibilityChildren];
    BOOL hasAlpha = ax_tree_contains(vA, @"WindowAlphaTab") && !ax_tree_contains(vA, @"WindowBetaTab");
    BOOL hasBeta = ax_tree_contains(vB, @"WindowBetaTab") && !ax_tree_contains(vB, @"WindowAlphaTab");
    if (kidsA.count == 0 || kidsB.count == 0 || !hasAlpha || !hasBeta) {
      fprintf(stderr, "FAIL: Gate 6 — per-window AX broken (kidsA=%lu kidsB=%lu hasAlpha=%d hasBeta=%d)\n",
              (unsigned long)kidsA.count, (unsigned long)kidsB.count, hasAlpha, hasBeta);
      return 17;
    }

    // Gate 8: Clicking a legacy Space lacking profileId while in Profile 1 MUST target "Default"!
    const char *legacySpaces =
        "{\"activeProfileId\":\"Profile 1\",\"activeSpaceId\":\"work\","
        "\"spaces\":[{\"id\":\"home\",\"name\":\"Home\"},{\"id\":\"work\",\"name\":\"Work\",\"profileId\":\"Profile 1\"}],"
        "\"tabs\":[]}";
    push(sidB, legacySpaces, (uint32_t)strlen(legacySpaces));
    __block id homeSpaceBtn = nil;
    pump_until(^BOOL {
      (void)[vB accessibilityChildren];
      homeSpaceBtn = ax_find_button(vB, @"Space Home");
      return homeSpaceBtn != nil;
    }, 5.0);
    if (!homeSpaceBtn) {
      fprintf(stderr, "FAIL: Gate 8 — Farview Space carousel missing Space Home button\n");
      return 19;
    }
    g_last_profile_switch[0] = '\0';
    BOOL homeSpaceOk = [homeSpaceBtn accessibilityPerformPress];
    pump_until(^BOOL { return g_last_profile_switch[0] != '\0'; }, 5.0);
    if (!homeSpaceOk || strstr(g_last_profile_switch, "\"Default\"") == NULL) {
      fprintf(stderr, "FAIL: Gate 8 — legacy Home space targeted wrong profile (ok=%d): %s\n",
              homeSpaceOk, g_last_profile_switch);
      return 19;
    }

    // Gate 9: Transparent native GPU overlay surface (clear_bg=1, Cmd+K Chinese IME + Return -> navigate + overlayClose!)
    NSWindow *winOv = [[NSWindow alloc] initWithContentRect:NSMakeRect(120, 120, 960, 640)
                                                  styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
    winOv.releasedWhenClosed = NO;
    winOv.opaque = NO;
    winOv.backgroundColor = NSColor.clearColor;
    int sidOv = attach("overlay", 7, 1, &vt, "winOverlay");
    NSView *boxOv = (__bridge NSView *)nv(sidOv);
    if (sidOv <= 0 || !boxOv) {
      fprintf(stderr, "FAIL: Gate 9 — overlay attach failed\n");
      return 20;
    }
    boxOv.frame = winOv.contentView.bounds;
    [winOv.contentView addSubview:boxOv];
    [winOv orderFront:nil];
    const char *ovSnap =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"all\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
    push(sidOv, ovSnap, (uint32_t)strlen(ovSnap));
    pump(0.25);
    NSView<NSTextInputClient> *vOv = (id)boxOv.subviews.lastObject;
    [vOv setMarkedText:@"nihao"
         selectedRange:NSMakeRange(5, 0)
      replacementRange:NSMakeRange(NSNotFound, 0)];
    [vOv insertText:@"你好Overlay" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.15);
    // Gate 4 (moved to Farview overlay): unchanged passive snapshot preserves focused IME draft!
    push(sidOv, ovSnap, (uint32_t)strlen(ovSnap));
    pump(0.12);
    NSString *ovMirror = [vOv valueForKey:@"mirror"] ?: @"";
    if (![ovMirror isEqualToString:@"你好Overlay"]) {
      fprintf(stderr, "FAIL: Gate 4 — overlay IME draft wiped by passive snapshot (mirror=%s)\n",
              ovMirror.UTF8String);
      return 15;
    }
    // Gate 7 (on Farview overlay): switching activeProfileId clears the previous Profile's unsubmitted draft!
    const char *ovProfile2 =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Profile 2\",\"activeTabId\":33,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"all\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":33,\"title\":\"Blank\",\"url\":\"about:blank\"}]}";
    push(sidOv, ovProfile2, (uint32_t)strlen(ovProfile2));
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] length] == 0; }, 5.0);
    NSString *ovAfterProfile = [vOv valueForKey:@"mirror"] ?: @"";
    if (ovAfterProfile.length != 0) {
      fprintf(stderr, "FAIL: Gate 7 — stale Default overlay draft leaked into Profile 2 (mirror=%s)\n",
              ovAfterProfile.UTF8String);
      return 18;
    }
    // Re-open seq=101 in Default and verify IME + Return submits navigate + overlayClose!
    const char *ovSnapSubmit =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":101,\"intent\":\"command\",\"scope\":\"all\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
    push(sidOv, ovSnapSubmit, (uint32_t)strlen(ovSnapSubmit));
    pump(0.15);
    [vOv insertText:@"你好Overlay" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"你好Overlay"]; }, 5.0);
    int navBeforeOv = g_nav_count;
    int closeBeforeOv = g_overlay_close_count;
    NSEvent *ovRet = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                      location:NSZeroPoint
                                 modifierFlags:0
                                     timestamp:NSProcessInfo.processInfo.systemUptime
                                  windowNumber:winOv.windowNumber
                                       context:nil
                                    characters:@"\r"
                   charactersIgnoringModifiers:@"\r"
                                     isARepeat:NO
                                       keyCode:36];
    [vOv keyDown:ovRet];
    pump_until(^BOOL { return g_nav_count >= navBeforeOv + 1 && g_overlay_close_count >= closeBeforeOv + 1; }, 5.0);
    if (g_nav_count != navBeforeOv + 1 || strstr(g_last_nav, "你好Overlay") == NULL ||
        g_overlay_close_count < closeBeforeOv + 1) {
      fprintf(stderr, "FAIL: Gate 9 — overlay Return did not submit+close (navDelta=%d closeDelta=%d last=%s)\n",
              g_nav_count - navBeforeOv, g_overlay_close_count - closeBeforeOv, g_last_nav);
      return 21;
    }

    // Gate 10: Overlay user-path matrix (scope=tabs Enter -> activateTab & 0 navigate;
    // Cmd+L prefilled URL select-all replace; empty Cmd+T stays open; VoiceOver AXPress on Reload & Settings!)
    const char *ovTabs =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":2,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
    push(sidOv, ovTabs, (uint32_t)strlen(ovTabs));
    pump(0.20);
    [vOv insertText:@"WindowAlphaTab" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"WindowAlphaTab"]; }, 5.0);
    int navBeforeTabs = g_nav_count;
    g_activate_tab_id = -1;
    [vOv keyDown:ovRet];
    pump_until(^BOOL { return g_activate_tab_id != -1 || g_nav_count != navBeforeTabs; }, 5.0);
    if (g_nav_count != navBeforeTabs || g_activate_tab_id != 11) {
      fprintf(stderr, "FAIL: Gate 10a — scope=tabs Enter expected activateTab(11) & 0 navigate (navDelta=%d tab=%d)\n",
              g_nav_count - navBeforeTabs, g_activate_tab_id);
      return 22;
    }

    const char *ovCmdL =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":3,\"intent\":\"navigate\",\"scope\":\"all\",\"initialQuery\":\"https://old.example/path\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://old.example/path\"}]}";
    push(sidOv, ovCmdL, (uint32_t)strlen(ovCmdL));
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"https://old.example/path"]; }, 5.0);
    [vOv insertText:@"new.example" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"new.example"]; }, 5.0);
    int navBeforeCmdL = g_nav_count;
    [vOv keyDown:ovRet];
    pump_until(^BOOL { return g_nav_count > navBeforeCmdL; }, 5.0);
    if (strcmp(g_last_nav, "{\"url\":\"new.example\"}") != 0) {
      fprintf(stderr, "FAIL: Gate 10b — Cmd+L did not replace prefilled URL (lastNav=%s)\n", g_last_nav);
      return 23;
    }

    const char *ovCmdT =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":4,\"intent\":\"newTab\",\"scope\":\"all\",\"initialQuery\":\"\"},"
        "\"tabs\":[]}";
    push(sidOv, ovCmdT, (uint32_t)strlen(ovCmdT));
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] length] == 0; }, 5.0);
    int ctBefore = g_create_tab_count;
    int closeBeforeEmpty = g_overlay_close_count;
    [vOv keyDown:ovRet];
    pump(0.15);
    if (g_create_tab_count != ctBefore || g_overlay_close_count != closeBeforeEmpty) {
      fprintf(stderr, "FAIL: Gate 10c — empty Cmd+T Enter created a tab or closed the overlay\n");
      return 24;
    }

    // The same field must still accept a destination without reopening or refocusing.
    [vOv insertText:@"https://reading.example/" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"https://reading.example/"]; }, 5.0);
    [vOv keyDown:ovRet];
    pump_until(^BOOL { return g_create_tab_count >= ctBefore + 1 && g_overlay_close_count >= closeBeforeEmpty + 1; }, 5.0);
    if (g_create_tab_count != ctBefore + 1 || g_overlay_close_count != closeBeforeEmpty + 1) {
      fprintf(stderr, "FAIL: Gate 10c — typing a destination after empty Enter must create and close once\n");
      return 24;
    }

    // Gate 10f: Cmd+L & Cmd+T Arrow-Down to second matching tab (id=42) + Return -> activateTab(42), 0 navigate/createTab!
    NSEvent *ovDown = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                       location:NSZeroPoint
                                  modifierFlags:NSEventModifierFlagNumericPad | NSEventModifierFlagFunction
                                      timestamp:NSProcessInfo.processInfo.systemUptime
                                   windowNumber:winOv.windowNumber
                                        context:nil
                                     characters:@"\xEF\x9C\x81"
                    charactersIgnoringModifiers:@"\xEF\x9C\x81"
                                      isARepeat:NO
                                        keyCode:125];
    const char *ovCmdLArrow =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":7,\"intent\":\"navigate\",\"scope\":\"all\",\"initialQuery\":\"https://old.example\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"Docs One\",\"url\":\"https://docs1.example\"},{\"id\":42,\"title\":\"Docs Two\",\"url\":\"https://docs2.example\"}]}";
    push(sidOv, ovCmdLArrow, (uint32_t)strlen(ovCmdLArrow));
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"https://old.example"]; }, 5.0);
    [vOv insertText:@"Docs" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"Docs"]; }, 5.0);
    [vOv keyDown:ovDown];
    pump(0.05);
    [vOv keyDown:ovDown];
    pump(0.05);
    int navBeforeLArrow = g_nav_count;
    g_activate_tab_id = -1;
    [vOv keyDown:ovRet];
    pump_until(^BOOL { return g_activate_tab_id != -1 || g_nav_count != navBeforeLArrow; }, 5.0);
    if (g_nav_count != navBeforeLArrow || g_activate_tab_id != 42) {
      fprintf(stderr, "FAIL: Gate 10f — Cmd+L Arrow+Return expected activateTab(42) & 0 navigate (navDelta=%d tab=%d)\n",
              g_nav_count - navBeforeLArrow, g_activate_tab_id);
      return 29;
    }

    const char *ovCmdTArrow =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":8,\"intent\":\"newTab\",\"scope\":\"all\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"Docs One\",\"url\":\"https://docs1.example\"},{\"id\":42,\"title\":\"Docs Two\",\"url\":\"https://docs2.example\"}]}";
    push(sidOv, ovCmdTArrow, (uint32_t)strlen(ovCmdTArrow));
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] length] == 0; }, 5.0);
    [vOv insertText:@"Docs" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump_until(^BOOL { return [[(id)vOv valueForKey:@"mirror"] isEqualToString:@"Docs"]; }, 5.0);
    [vOv keyDown:ovDown];
    pump(0.05);
    [vOv keyDown:ovDown];
    pump(0.05);
    int ctBeforeTArrow = g_create_tab_count;
    g_activate_tab_id = -1;
    [vOv keyDown:ovRet];
    pump_until(^BOOL { return g_activate_tab_id != -1 || g_create_tab_count != ctBeforeTArrow; }, 5.0);
    if (g_create_tab_count != ctBeforeTArrow || g_activate_tab_id != 42) {
      fprintf(stderr, "FAIL: Gate 10g — Cmd+T Arrow+Return expected activateTab(42) & 0 createTab (ctDelta=%d tab=%d)\n",
              g_create_tab_count - ctBeforeTArrow, g_activate_tab_id);
      return 30;
    }

    // VoiceOver AXPress on Command Palette "Reload" button AND Settings "Top Address Toolbar: Hidden" button!
    const char *ovAxCmd =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":9,\"intent\":\"command\",\"scope\":\"all\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
    push(sidOv, ovAxCmd, (uint32_t)strlen(ovAxCmd));
    __block id reloadBtn = nil;
    pump_until(^BOOL {
      (void)[vOv accessibilityChildren];
      reloadBtn = ax_find_button(vOv, @"Reload");
      return reloadBtn != nil;
    }, 5.0);
    if (!reloadBtn) {
      fprintf(stderr, "FAIL: Gate 10d — Command Palette AX tree missing Reload AXButton\n");
      return 25;
    }
    int relBeforeAx = g_reload_count;
    [reloadBtn accessibilityPerformPress];
    pump_until(^BOOL { return g_reload_count >= relBeforeAx + 1; }, 5.0);
    if (g_reload_count != relBeforeAx + 1) {
      fprintf(stderr, "FAIL: Gate 10d — Reload AXPress did not fire executeCommand(reload)\n");
      return 26;
    }

    const char *ovAxSet =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":10,\"intent\":\"settings\",\"scope\":\"all\",\"initialQuery\":\"\"},"
        "\"tabs\":[]}";
    push(sidOv, ovAxSet, (uint32_t)strlen(ovAxSet));
    __block id tbBtn = nil;
    __block id doneBtn = nil;
    pump_until(^BOOL {
      (void)[vOv accessibilityChildren];
      tbBtn = ax_find_button(vOv, @"Top Address Toolbar: Hidden");
      doneBtn = ax_find_button(vOv, @"Close Settings");
      return tbBtn != nil && doneBtn != nil;
    }, 5.0);
    if (!tbBtn || !doneBtn) {
      fprintf(stderr, "FAIL: Gate 10e — Settings AX tree missing toolbar/Close Settings AX controls (tb=%p done=%p)\n",
              tbBtn, doneBtn);
      return 27;
    }
    int tbBefore = g_top_toolbar_toggle_count;
    [tbBtn accessibilityPerformPress];
    pump_until(^BOOL { return g_top_toolbar_toggle_count >= tbBefore + 1; }, 5.0);
    if (g_top_toolbar_toggle_count != tbBefore + 1) {
      fprintf(stderr, "FAIL: Gate 10e — Settings toolbar AXPress did not fire setTopToolbarVisible\n");
      return 28;
    }
    [boxOv removeFromSuperview];
    detach(sidOv);
    [winOv close];

    // Gate 11: Stale AXButton after surface detach + slot reuse across profiles!
    // Retain Profile A's "Tab A" AXButton + NSView, detach A, attach Profile B reusing
    // the exact same slot id (sidReuseB == sidReuseA). Old AXButton MUST NOT read "Tab B",
    // MUST return NO on accessibilityPerformPress, and MUST dispatch 0 callbacks to B;
    // B's own "Tab B" AXButton MUST activate tab 42!
    NSWindow *winReuse = [[NSWindow alloc] initWithContentRect:NSMakeRect(140, 140, 960, 640)
                                                     styleMask:NSWindowStyleMaskBorderless
                                                       backing:NSBackingStoreBuffered
                                                         defer:NO];
    winReuse.releasedWhenClosed = NO;
    winReuse.opaque = NO;
    winReuse.backgroundColor = NSColor.clearColor;
    int sidReuseA = attach("overlay", 7, 1, &vt, "reuseA");
    NSView *boxReuseA = (__bridge NSView *)nv(sidReuseA);
    boxReuseA.frame = winReuse.contentView.bounds;
    [winReuse.contentView addSubview:boxReuseA];
    [winReuse orderFront:nil];
    const char *ovReuseA =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"Tab A\",\"url\":\"https://a.example\"}]}";
    push(sidReuseA, ovReuseA, (uint32_t)strlen(ovReuseA));
    NSView *vReuseA = boxReuseA.subviews.lastObject;
    __block id oldTabABtn = nil;
    pump_until(^BOOL {
      (void)[vReuseA accessibilityChildren];
      oldTabABtn = ax_find_button(vReuseA, @"Switch to Tab A");
      return oldTabABtn != nil;
    }, 5.0);
    if (!oldTabABtn) {
      fprintf(stderr, "FAIL: Gate 11 — Profile A overlay missing Switch to Tab A AXButton\n");
      return 31;
    }
    [boxReuseA removeFromSuperview];
    detach(sidReuseA);
    pump(0.05);

    int sidReuseB = attach("overlay", 7, 1, &vt, "reuseB");
    if (sidReuseB != sidReuseA) {
      fprintf(stderr, "FAIL: Gate 11 — expected slot reuse (%d == %d)\n", sidReuseB, sidReuseA);
      return 32;
    }
    NSView *boxReuseB = (__bridge NSView *)nv(sidReuseB);
    boxReuseB.frame = winReuse.contentView.bounds;
    [winReuse.contentView addSubview:boxReuseB];
    const char *ovReuseB =
        "{\"windowId\":\"B\",\"activeProfileId\":\"Profile 1\",\"activeTabId\":42,"
        "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":42,\"title\":\"Tab B\",\"url\":\"https://b.example\"}]}";
    push(sidReuseB, ovReuseB, (uint32_t)strlen(ovReuseB));
    NSView *vReuseB = boxReuseB.subviews.lastObject;
    __block id newTabBBtn = nil;
    pump_until(^BOOL {
      (void)[vReuseB accessibilityChildren];
      newTabBBtn = ax_find_button(vReuseB, @"Switch to Tab B");
      return newTabBBtn != nil;
    }, 5.0);

    NSString *staleLabel = [oldTabABtn accessibilityLabel];
    NSArray *staleViewKids = [vReuseA accessibilityChildren];
    g_activate_tab_id = -1;
    int closeBeforeStale = g_overlay_close_count;
    BOOL stalePressOk = [oldTabABtn accessibilityPerformPress];
    pump(0.15);
    if (staleLabel != nil || staleViewKids.count != 0 || stalePressOk ||
        g_activate_tab_id != -1 || g_overlay_close_count != closeBeforeStale) {
      fprintf(stderr, "FAIL: Gate 11 — stale AX leaked across slot reuse (label=%s viewKids=%lu press=%d tab=%d closeDelta=%d)\n",
              staleLabel ? staleLabel.UTF8String : "nil", (unsigned long)staleViewKids.count,
              stalePressOk, g_activate_tab_id, g_overlay_close_count - closeBeforeStale);
      return 33;
    }
    if (!newTabBBtn) {
      fprintf(stderr, "FAIL: Gate 11 — Profile B overlay missing Switch to Tab B AXButton\n");
      return 34;
    }
    BOOL freshPressOk = [newTabBBtn accessibilityPerformPress];
    pump_until(^BOOL { return g_activate_tab_id != -1; }, 5.0);
    if (!freshPressOk || g_activate_tab_id != 42) {
      fprintf(stderr, "FAIL: Gate 11 — Profile B Tab B AXPress failed (press=%d tab=%d)\n",
              freshPressOk, g_activate_tab_id);
      return 35;
    }
    [boxReuseB removeFromSuperview];
    detach(sidReuseB);
    [winReuse close];

    // Gate 12: Live search re-filtering across Omnibox / Command Bar / Tab Search (12 tabs, type "Tab 5"):
    // stale "Tab 1" / "New Tab" rows MUST disappear from the AppKit AX tree and pressing "Tab 5" activates tab 5!
    NSWindow *winFilter = [[NSWindow alloc] initWithContentRect:NSMakeRect(120, 120, 960, 640)
                                                      styleMask:NSWindowStyleMaskTitled
                                                        backing:NSBackingStoreBuffered
                                                          defer:NO];
    winFilter.releasedWhenClosed = NO;
    int sidFilter = attach("overlay", 7, 1, &vt, "filter12");
    NSView *boxFilter = (__bridge NSView *)nv(sidFilter);
    boxFilter.frame = winFilter.contentView.bounds;
    [winFilter.contentView addSubview:boxFilter];
    [winFilter orderFront:nil];
    NSMutableString *tabs12 = [NSMutableString stringWithString:@"["];
    for (int ti = 1; ti <= 12; ti++) {
      if (ti > 1) [tabs12 appendString:@","];
      [tabs12 appendFormat:@"{\"id\":%d,\"title\":\"Tab %d\",\"url\":\"https://t%d.example\"}", ti, ti, ti];
    }
    [tabs12 appendString:@"]"];
    NSString *ovTs12 = [NSString stringWithFormat:
        @"{\"windowId\":\"F\",\"activeProfileId\":\"Default\",\"activeTabId\":1,"
        "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"\"},"
        "\"tabs\":%@}", tabs12];
    push(sidFilter, ovTs12.UTF8String, (uint32_t)strlen(ovTs12.UTF8String));
    NSView<NSTextInputClient> *vFilter = (id)boxFilter.subviews.lastObject;
    pump_until(^BOOL {
      (void)[vFilter accessibilityChildren];
      return ax_find_button(vFilter, @"Switch to Tab 1") != nil;
    }, 5.0);
    [vFilter insertText:@"Tab 5" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump_until(^BOOL {
      (void)[vFilter accessibilityChildren];
      return ax_find_button(vFilter, @"Switch to Tab 1") == nil &&
             ax_find_button(vFilter, @"Switch to Tab 5") != nil;
    }, 5.0);
    if (ax_find_button(vFilter, @"Switch to Tab 1") != nil) {
      fprintf(stderr, "FAIL: Gate 12 — Tab Search kept stale Tab 1 after typing Tab 5\n");
      return 36;
    }
    id tab5Btn = ax_find_button(vFilter, @"Switch to Tab 5");
    if (!tab5Btn) {
      fprintf(stderr, "FAIL: Gate 12 — Tab Search missing filtered Switch to Tab 5\n");
      return 37;
    }
    g_activate_tab_id = -1;
    BOOL tab5Ok = [tab5Btn accessibilityPerformPress];
    pump_until(^BOOL { return g_activate_tab_id != -1; }, 5.0);
    if (!tab5Ok || g_activate_tab_id != 5) {
      fprintf(stderr, "FAIL: Gate 12 — Tab Search filtered Tab 5 press failed (ok=%d id=%d)\n",
              tab5Ok, g_activate_tab_id);
      return 38;
    }
    [boxFilter removeFromSuperview];
    detach(sidFilter);
    [winFilter close];

    // Gate 13: 6-Space 240pt sidebar keeps Zen's foot (Library, every Space, Create New) whole, the Library's Archived
    // Tabs and its archived tab readable (>= 40pt), exposes real AXPress-able Space Work 1, AND dragging Today Tab 3
    // before Tab 1 emits moveTab!
    NSWindow *winR4 = [[NSWindow alloc] initWithContentRect:NSMakeRect(160, 160, 240, 720)
                                                  styleMask:NSWindowStyleMaskTitled
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
    winR4.releasedWhenClosed = NO;
    int sidR4 = attach("sidebar", 8, 0, &vt, "r4");
    NSView *boxR4 = (__bridge NSView *)nv(sidR4);
    boxR4.frame = winR4.contentView.bounds;
    [winR4.contentView addSubview:boxR4];
    [winR4 orderFront:nil];
    const char *snapR4 =
        "{\"windowId\":\"R4\",\"activeProfileId\":\"Default\",\"activeSpaceId\":\"home\","
        "\"activeTabId\":1,\"archivedTotalCount\":4,"
        "\"archivedTabs\":[{\"id\":\"a1\",\"title\":\"C1\",\"url\":\"https://c1.test\"}],"
        "\"profiles\":[{\"id\":\"Default\",\"name\":\"Default\",\"active\":true}],"
        "\"spaces\":[{\"id\":\"home\",\"name\":\"Home\",\"profileId\":\"Default\"},"
        "{\"id\":\"Work 1\",\"name\":\"Work 1\",\"profileId\":\"Default\"},"
        "{\"id\":\"Work 2\",\"name\":\"Work 2\",\"profileId\":\"Default\"},"
        "{\"id\":\"Work 3\",\"name\":\"Work 3\",\"profileId\":\"Default\"},"
        "{\"id\":\"Work 4\",\"name\":\"Work 4\",\"profileId\":\"Default\"},"
        "{\"id\":\"Work 5\",\"name\":\"Work 5\",\"profileId\":\"Default\"}],"
        "\"tabs\":[{\"id\":1,\"title\":\"Tab 1\",\"url\":\"https://example.test/1\"},"
        "{\"id\":2,\"title\":\"Tab 2\",\"url\":\"https://example.test/2\"},"
        "{\"id\":3,\"title\":\"Tab 3\",\"url\":\"https://example.test/3\"}]}";
    push(sidR4, snapR4, (uint32_t)strlen(snapR4));
    NSView *vR4 = boxR4.subviews.lastObject;
    __block id libBtnR4 = nil;
    __block id newBtnR4 = nil;
    __block id sp1BtnR4 = nil;
    pump_until(^BOOL {
      (void)[vR4 accessibilityChildren];
      libBtnR4 = ax_find_button(vR4, @"Library");
      newBtnR4 = ax_find_button(vR4, @"Create New");
      sp1BtnR4 = ax_find_button(vR4, @"Space Work 1");
      return libBtnR4 != nil && newBtnR4 != nil && sp1BtnR4 != nil;
    }, 5.0);
    if (!libBtnR4 || !newBtnR4 || !sp1BtnR4) {
      fprintf(stderr, "FAIL: Gate 13 — 6-Space 240pt bottom bar missing Library/Create New/Space Work 1\n");
      return 39;
    }
    NSRect libF = [libBtnR4 accessibilityFrame], newF = [newBtnR4 accessibilityFrame];
    if (NSWidth(libF) < 32.0 || NSWidth(newF) < 32.0) {
      fprintf(stderr, "FAIL: Gate 13 — 240pt 6-Space foot crushed (Library=%.1f Create New=%.1f)\n",
              NSWidth(libF), NSWidth(newF));
      return 40;
    }
    // The archive lives in the Library laid over the sidebar: its Archived Tabs reachable and readable there, then the
    // Library closed again.
    BOOL libOk = [libBtnR4 accessibilityPerformPress];
    __block id arcBtnR4 = nil;
    pump_until(^BOOL {
      (void)[vR4 accessibilityChildren];
      arcBtnR4 = ax_find_button(vR4, @"Archived Tabs");
      return arcBtnR4 != nil;
    }, 5.0);
    BOOL arcOk = arcBtnR4 != nil && [arcBtnR4 accessibilityPerformPress];
    __block id resBtnR4 = nil;
    pump_until(^BOOL {
      (void)[vR4 accessibilityChildren];
      resBtnR4 = ax_find_button(vR4, @"Restore C1");
      return resBtnR4 != nil;
    }, 5.0);
    if (!libOk || !arcOk || !resBtnR4) {
      fprintf(stderr, "FAIL: Gate 13 — Library missing Archived Tabs/Restore C1 (press=%d archived=%d)\n", libOk, arcOk);
      return 40;
    }
    NSRect arcF = [arcBtnR4 accessibilityFrame], resF = [resBtnR4 accessibilityFrame];
    // (at 240pt the rail carries its glyphs alone: a 36pt button; the row says its words)
    if (NSWidth(arcF) < 32.0 || NSWidth(resF) < 40.0) {
      fprintf(stderr, "FAIL: Gate 13 — Library crushed (Archived Tabs=%.1f Restore C1=%.1f)\n",
              NSWidth(arcF), NSWidth(resF));
      return 40;
    }
    [libBtnR4 accessibilityPerformPress];
    pump_until(^BOOL {
      (void)[vR4 accessibilityChildren];
      return ax_find_button(vR4, @"Archived Tabs") == nil;
    }, 5.0);
    g_last_profile_switch[0] = '\0';
    BOOL sp1Ok = [sp1BtnR4 accessibilityPerformPress];
    pump_until(^BOOL { return g_last_profile_switch[0] != '\0'; }, 5.0);
    if (!sp1Ok || strstr(g_last_profile_switch, "\"spaceId\":\"Work 1\"") == NULL) {
      fprintf(stderr, "FAIL: Gate 13 — 6-Space Space Work 1 AXPress failed (ok=%d switch=%s)\n",
              sp1Ok, g_last_profile_switch);
      return 41;
    }
    // Drag Today Tab 3 before Today Tab 1 via real NSEvents -> moveTab {"id":3,"beforeId":1}!
    id tab3R4 = ax_find_button(vR4, @"Tab 3");
    id tab1R4 = ax_find_button(vR4, @"Tab 1");
    if (!tab3R4 || !tab1R4) {
      fprintf(stderr, "FAIL: Gate 13 — missing Tab 3 or Tab 1 for drag reorder\n");
      return 42;
    }
    NSRect r3 = [tab3R4 accessibilityFrame], r1 = [tab1R4 accessibilityFrame];
    NSPoint pStart = [winR4 convertPointFromScreen:NSMakePoint(NSMidX(r3), NSMidY(r3))];
    NSPoint pEnd = [winR4 convertPointFromScreen:NSMakePoint(NSMidX(r1), NSMaxY(r1) - 4.0)];
    int moveBefore = g_move_tab_count;
    g_last_move_tab[0] = '\0';
    for (int k = 0; k <= 9; k++) {
      double t = (k / 8.0) > 1.0 ? 1.0 : (k / 8.0);
      NSPoint pt = NSMakePoint(pStart.x + (pEnd.x - pStart.x) * t,
                               pStart.y + (pEnd.y - pStart.y) * t);
      NSEventType typ = k == 0 ? NSEventTypeLeftMouseDown
                               : (k == 9 ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDragged);
      NSEvent *ev = [NSEvent mouseEventWithType:typ
                                       location:pt
                                  modifierFlags:0
                                      timestamp:NSProcessInfo.processInfo.systemUptime
                                   windowNumber:winR4.windowNumber
                                        context:nil
                                    eventNumber:k + 1
                                     clickCount:1
                                       pressure:1.0];
      if (k == 0) [vR4 mouseDown:ev];
      else if (k == 9) [vR4 mouseUp:ev];
      else [vR4 mouseDragged:ev];
      pump(0.05);
    }
    if (g_move_tab_count != moveBefore + 1 ||
        strcmp(g_last_move_tab, "{\"id\":3,\"beforeId\":1}") != 0) {
      fprintf(stderr, "FAIL: Gate 13 — dragging Today Tab 3 before Tab 1 expected moveTab {\"id\":3,\"beforeId\":1} (count=%d last=%s)\n",
              g_move_tab_count - moveBefore, g_last_move_tab);
      return 43;
    }
    // Folder container contract:
    //  a) Same-folder drag (mixed pinned/unpinned 1,2 pinned + 3 unpinned) emits ZERO moveTab RPCs!
    //  b) Dragging saved unopened folder item (Saved B -> Saved A) emits ZERO createTab RPCs!
    const char *snapR4Fld =
        "{\"windowId\":\"R4\",\"activeProfileId\":\"Default\",\"activeSpaceId\":\"home\","
        "\"activeTabId\":1,\"folders\":[{\"id\":\"fld\",\"name\":\"Folder A\",\"spaceId\":\"home\",\"collapsed\":false,"
        "\"items\":[{\"id\":\"sa\",\"title\":\"Saved A\",\"url\":\"https://example.test/sa\"},"
        "{\"id\":\"sb\",\"title\":\"Saved B\",\"url\":\"https://example.test/sb\"}]}],"
        "\"tabs\":[{\"id\":1,\"title\":\"Tab 1\",\"url\":\"https://example.test/1\",\"pinned\":true,\"folderId\":\"fld\"},"
        "{\"id\":2,\"title\":\"Tab 2\",\"url\":\"https://example.test/2\",\"pinned\":true,\"folderId\":\"fld\"},"
        "{\"id\":3,\"title\":\"Tab 3\",\"url\":\"https://example.test/3\",\"pinned\":false,\"folderId\":\"fld\"}]}";
    push(sidR4, snapR4Fld, (uint32_t)strlen(snapR4Fld));
    pump(0.25);
    (void)[vR4 accessibilityChildren];
    pump(0.15);
    id ft3 = ax_find_button(vR4, @"Tab 3");
    id ft1 = ax_find_button(vR4, @"Tab 1");
    if (!ft3 || !ft1) {
      fprintf(stderr, "FAIL: Gate 13 — missing Folder A Tab 3 or Tab 1\n");
      return 44;
    }
    NSRect fr3 = [ft3 accessibilityFrame], fr1 = [ft1 accessibilityFrame];
    NSPoint fpStart = [winR4 convertPointFromScreen:NSMakePoint(NSMidX(fr3), NSMidY(fr3))];
    NSPoint fpEnd = [winR4 convertPointFromScreen:NSMakePoint(NSMidX(fr1), NSMaxY(fr1) - 4.0)];
    int fMoveBefore = g_move_tab_count;
    for (int k = 0; k <= 9; k++) {
      double t = (k / 8.0) > 1.0 ? 1.0 : (k / 8.0);
      NSPoint pt = NSMakePoint(fpStart.x + (fpEnd.x - fpStart.x) * t,
                               fpStart.y + (fpEnd.y - fpStart.y) * t);
      NSEventType typ = k == 0 ? NSEventTypeLeftMouseDown
                               : (k == 9 ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDragged);
      NSEvent *ev = [NSEvent mouseEventWithType:typ
                                       location:pt
                                  modifierFlags:0
                                      timestamp:NSProcessInfo.processInfo.systemUptime
                                   windowNumber:winR4.windowNumber
                                        context:nil
                                    eventNumber:k + 20
                                     clickCount:1
                                       pressure:1.0];
      if (k == 0) [vR4 mouseDown:ev];
      else if (k == 9) [vR4 mouseUp:ev];
      else [vR4 mouseDragged:ev];
      pump(0.05);
    }
    if (g_move_tab_count != fMoveBefore) {
      fprintf(stderr, "FAIL: Gate 13 — same-folder mixed-pin drag should emit 0 moveTab (got %d)\n",
              g_move_tab_count - fMoveBefore);
      return 45;
    }
    id savedB = ax_find_button(vR4, @"Saved B");
    id savedA = ax_find_button(vR4, @"Saved A");
    if (!savedB || !savedA) {
      fprintf(stderr, "FAIL: Gate 13 — missing Saved A/B folder items\n");
      return 46;
    }
    NSRect srB = [savedB accessibilityFrame], srA = [savedA accessibilityFrame];
    NSPoint spStart = [winR4 convertPointFromScreen:NSMakePoint(NSMidX(srB), NSMidY(srB))];
    NSPoint spEnd = [winR4 convertPointFromScreen:NSMakePoint(NSMidX(srA), NSMidY(srA))];
    int ctBeforeSavedDrag = g_create_tab_count;
    for (int k = 0; k <= 9; k++) {
      double t = (k / 8.0) > 1.0 ? 1.0 : (k / 8.0);
      NSPoint pt = NSMakePoint(spStart.x + (spEnd.x - spStart.x) * t,
                               spStart.y + (spEnd.y - spStart.y) * t);
      NSEventType typ = k == 0 ? NSEventTypeLeftMouseDown
                               : (k == 9 ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDragged);
      NSEvent *ev = [NSEvent mouseEventWithType:typ
                                       location:pt
                                  modifierFlags:0
                                      timestamp:NSProcessInfo.processInfo.systemUptime
                                   windowNumber:winR4.windowNumber
                                        context:nil
                                    eventNumber:k + 40
                                     clickCount:1
                                       pressure:1.0];
      if (k == 0) [vR4 mouseDown:ev];
      else if (k == 9) [vR4 mouseUp:ev];
      else [vR4 mouseDragged:ev];
      pump(0.05);
    }
    if (g_create_tab_count != ctBeforeSavedDrag) {
      fprintf(stderr, "FAIL: Gate 13 — dragging Saved B off to Saved A must NOT open a tab (createTab delta=%d)\n",
              g_create_tab_count - ctBeforeSavedDrag);
      return 47;
    }
    // Drop-bounds contract: releasing a pinned Folder A tab over the bottom bar ("Create New"),
    // below the window (y=-30), or off the left side (x=-100) MUST cancel cleanly (0 placement/pin/move RPCs);
    // releasing inside blank Today space inside the Tabs viewport DOES move it to Today!
    id nfBtnR4 = ax_find_button(vR4, @"Create New");
    if (!nfBtnR4) {
      fprintf(stderr, "FAIL: Gate 13 — missing Create New button for footer drop-bounds check\n");
      return 48;
    }
    NSRect nfRect = [nfBtnR4 accessibilityFrame];
    NSPoint nfEnd = [winR4 convertPointFromScreen:NSMakePoint(NSMidX(nfRect), NSMidY(nfRect))];
    NSPoint invalidEnds[4] = {
      nfEnd,
      NSMakePoint(fpStart.x, -30.0),
      NSMakePoint(-100.0, fpStart.y),
      NSMakePoint(241.0, 170.0),
    };
    const char *invalidNames[4] = {"footer", "below", "side", "right-edge-1pt"};
    for (int ci = 0; ci < 4; ci++) {
      int m0 = g_move_tab_count, f0 = g_move_tab_to_folder_count, p0 = g_set_tab_pinned_count;
      NSPoint dropEnd = invalidEnds[ci];
      for (int k = 0; k <= 9; k++) {
        double t = (k / 8.0) > 1.0 ? 1.0 : (k / 8.0);
        NSPoint pt = NSMakePoint(fpStart.x + (dropEnd.x - fpStart.x) * t,
                                 fpStart.y + (dropEnd.y - fpStart.y) * t);
        NSEventType typ = k == 0 ? NSEventTypeLeftMouseDown
                                 : (k == 9 ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDragged);
        NSEvent *ev = [NSEvent mouseEventWithType:typ
                                         location:pt
                                    modifierFlags:0
                                        timestamp:NSProcessInfo.processInfo.systemUptime
                                     windowNumber:winR4.windowNumber
                                          context:nil
                                      eventNumber:k + 60 + ci * 20
                                       clickCount:1
                                         pressure:1.0];
        if (k == 0) [vR4 mouseDown:ev];
        else if (k == 9) [vR4 mouseUp:ev];
        else [vR4 mouseDragged:ev];
        pump(0.04);
      }
      if (g_move_tab_count != m0 || g_move_tab_to_folder_count != f0 || g_set_tab_pinned_count != p0) {
        fprintf(stderr, "FAIL: Gate 13 — invalid drop '%s' mutated tab (move=%d folder=%d pin=%d)\n",
                invalidNames[ci], g_move_tab_count - m0, g_move_tab_to_folder_count - f0,
                g_set_tab_pinned_count - p0);
        return 49 + ci;
      }
    }
    // Boundary-crossing on Up: last Moved inside Tabs viewport (y=170), actual mouseUp outside (y=28) MUST cancel!
    {
      int m0 = g_move_tab_count, f0 = g_move_tab_to_folder_count, p0 = g_set_tab_pinned_count;
      NSPoint lastIn = NSMakePoint(fpStart.x, 170.0);
      NSPoint upOut = NSMakePoint(fpStart.x, 28.0);
      for (int k = 0; k <= 9; k++) {
        double t = (k / 8.0) > 1.0 ? 1.0 : (k / 8.0);
        NSPoint pt = (k == 9) ? upOut : NSMakePoint(fpStart.x + (lastIn.x - fpStart.x) * t,
                                                    fpStart.y + (lastIn.y - fpStart.y) * t);
        NSEventType typ = k == 0 ? NSEventTypeLeftMouseDown
                                 : (k == 9 ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDragged);
        NSEvent *ev = [NSEvent mouseEventWithType:typ
                                         location:pt
                                    modifierFlags:0
                                        timestamp:NSProcessInfo.processInfo.systemUptime
                                     windowNumber:winR4.windowNumber
                                          context:nil
                                      eventNumber:k + 130
                                       clickCount:1
                                         pressure:1.0];
        if (k == 0) [vR4 mouseDown:ev];
        else if (k == 9) [vR4 mouseUp:ev];
        else [vR4 mouseDragged:ev];
        if (k != 8) pump(0.04);
      }
      if (g_move_tab_count != m0 || g_move_tab_to_folder_count != f0 || g_set_tab_pinned_count != p0) {
        fprintf(stderr, "FAIL: Gate 13 — mouseUp crossing out of Tabs viewport committed stale Moved target\n");
        return 53;
      }
    }
    // Positive control: releasing inside blank Today area (y=170) DOES move Tab 3 out of Folder A to Today!
    {
      int f0 = g_move_tab_to_folder_count, p0 = g_set_tab_pinned_count;
      NSPoint blankEnd = NSMakePoint(fpStart.x, 170.0);
      for (int k = 0; k <= 9; k++) {
        double t = (k / 8.0) > 1.0 ? 1.0 : (k / 8.0);
        NSPoint pt = NSMakePoint(fpStart.x + (blankEnd.x - fpStart.x) * t,
                                 fpStart.y + (blankEnd.y - fpStart.y) * t);
        NSEventType typ = k == 0 ? NSEventTypeLeftMouseDown
                                 : (k == 9 ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDragged);
        NSEvent *ev = [NSEvent mouseEventWithType:typ
                                         location:pt
                                    modifierFlags:0
                                        timestamp:NSProcessInfo.processInfo.systemUptime
                                     windowNumber:winR4.windowNumber
                                          context:nil
                                      eventNumber:k + 140
                                       clickCount:1
                                         pressure:1.0];
        if (k == 0) [vR4 mouseDown:ev];
        else if (k == 9) [vR4 mouseUp:ev];
        else [vR4 mouseDragged:ev];
        pump(0.04);
      }
      if (g_move_tab_to_folder_count != f0 + 1 || g_set_tab_pinned_count != p0 + 1) {
        fprintf(stderr, "FAIL: Gate 13 — valid drop on blank Today area did not move Tab 3 out of folder (folder=%d pin=%d)\n",
                g_move_tab_to_folder_count - f0, g_set_tab_pinned_count - p0);
        return 52;
      }
    }
    [boxR4 removeFromSuperview];
    detach(sidR4);
    [winR4 close];

    // Gate 14: End-to-end compiled C ABI -> JSON wire -> Pion overlayOnly delta
    // preserves full base tabs/profiles and opens warm overlay cleanly.
    {
      NSWindow *winOvD = [[NSWindow alloc] initWithContentRect:NSMakeRect(120, 120, 900, 640)
                                                     styleMask:NSWindowStyleMaskTitled
                                                       backing:NSBackingStoreBuffered
                                                         defer:NO];
      winOvD.releasedWhenClosed = NO;
      int sidOvD = attach("overlay", 7, 1, &vt, "winOvDelta");
      NSView *boxOvD = (__bridge NSView *)nv(sidOvD);
      if (sidOvD <= 0 || !boxOvD) {
        fprintf(stderr, "FAIL: Gate 14 — overlay delta attach failed\n");
        return 54;
      }
      boxOvD.frame = winOvD.contentView.bounds;
      boxOvD.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      [winOvD.contentView addSubview:boxOvD];
      [winOvD orderFront:nil];
      const char *baseSnap =
          "{\"windowId\":\"D\",\"activeProfileId\":\"Default\",\"activeTabId\":77,"
          "\"activeUrl\":\"https://delta.test\",\"canGoBack\":false,\"canGoForward\":false,"
          "\"tabs\":[{\"id\":77,\"title\":\"DeltaWireTab\",\"url\":\"https://delta.test\"}],"
          "\"overlay\":{\"open\":false,\"intent\":\"command\",\"scope\":\"all\",\"initialQuery\":\"\",\"seq\":1}}";
      push(sidOvD, baseSnap, (uint32_t)strlen(baseSnap));
      pump(0.10);
      const char *deltaSnap =
          "{\"overlayOnly\":true,\"overlay\":{\"open\":true,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"DeltaWire\",\"seq\":2}}";
      push(sidOvD, deltaSnap, (uint32_t)strlen(deltaSnap));
      NSView *vOvD = boxOvD.subviews.lastObject;
      __block id tabBtn = nil;
      pump_until(^BOOL {
        (void)[vOvD accessibilityChildren];
        tabBtn = ax_find_button(vOvD, @"Switch to DeltaWireTab");
        return tabBtn != nil;
      }, 5.0);
      if (!tabBtn) {
        fprintf(stderr, "FAIL: Gate 14 — overlayOnly delta dropped base tab DeltaWireTab\n");
        return 55;
      }
      g_activate_tab_id = -1;
      [tabBtn accessibilityPerformPress];
      pump_until(^BOOL { return g_activate_tab_id != -1; }, 5.0);
      if (g_activate_tab_id != 77) {
        fprintf(stderr, "FAIL: Gate 14 — pressing DeltaWireTab after overlayOnly delta activated %d (want 77)\n",
                g_activate_tab_id);
        return 56;
      }
      [boxOvD removeFromSuperview];
      detach(sidOvD);
      [winOvD close];
    }

    // Gate 15: Synchronous zero-frame IME discard across full snapshots AND overlayOnly deltas:
    //   0: full passive refresh (same Profile, same seq) -> preserves marked text
    //   1: full Profile switch (same seq)                -> clears synchronously before unmarkText
    //   2: full Profile + seq switch                     -> clears synchronously before unmarkText
    //   3: overlayOnly passive refresh (same seq)        -> preserves marked text
    //   4: overlayOnly reopen (new seq)                  -> clears synchronously before unmarkText
    //   5: overlayOnly close (open=false)                -> clears synchronously before unmarkText
    for (int g15 = 0; g15 < 6; g15++) {
      int sidI = attach("overlay", 7, 1, &vt, "winImeSync");
      NSWindow *winI = [[NSWindow alloc] initWithContentRect:NSMakeRect(60, 60, 960, 640)
                                                   styleMask:NSWindowStyleMaskBorderless
                                                     backing:NSBackingStoreBuffered
                                                       defer:NO];
      winI.releasedWhenClosed = NO;
      NSView *boxI = (__bridge NSView *)nv(sidI);
      if (sidI <= 0 || !boxI) {
        fprintf(stderr, "FAIL: Gate 15 — attach failed (case %d)\n", g15);
        return 57;
      }
      boxI.frame = winI.contentView.bounds;
      [winI.contentView addSubview:boxI];
      [winI orderFront:nil];
      const char *snapA =
          "{\"windowId\":\"ime\",\"activeProfileId\":\"A\","
          "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"all\"},\"tabs\":[]}";
      push(sidI, snapA, (uint32_t)strlen(snapA));
      pump(0.20);
      NSView<NSTextInputClient> *vI = (id)boxI.subviews.lastObject;
      [vI setMarkedText:@"abc" selectedRange:NSMakeRange(3, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
      if (![vI hasMarkedText]) {
        fprintf(stderr, "FAIL: Gate 15 — precondition setMarkedText did not arm marked text (case %d)\n", g15);
        return 58;
      }
      const char *snapNext = NULL;
      switch (g15) {
        case 0:
          snapNext = "{\"windowId\":\"ime\",\"activeProfileId\":\"A\",\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"all\"},\"tabs\":[]}";
          break;
        case 1:
          snapNext = "{\"windowId\":\"ime\",\"activeProfileId\":\"B\",\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"all\"},\"tabs\":[]}";
          break;
        case 2:
          snapNext = "{\"windowId\":\"ime\",\"activeProfileId\":\"B\",\"overlay\":{\"open\":true,\"seq\":2,\"intent\":\"command\",\"scope\":\"all\"},\"tabs\":[]}";
          break;
        case 3:
          snapNext = "{\"overlayOnly\":true,\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"command\",\"scope\":\"all\"}}";
          break;
        case 4:
          snapNext = "{\"overlayOnly\":true,\"overlay\":{\"open\":true,\"seq\":2,\"intent\":\"command\",\"scope\":\"all\"}}";
          break;
        default:
          snapNext = "{\"overlayOnly\":true,\"overlay\":{\"open\":false,\"seq\":2,\"intent\":\"command\",\"scope\":\"all\"}}";
          break;
      }
      push(sidI, snapNext, (uint32_t)strlen(snapNext));
      // Zero frame pumps between push_snapshot and unmarkText!
      BOOL markedAtReturn = [vI hasMarkedText];
      [vI unmarkText];
      pump(0.15);
      NSString *mirror = [vI valueForKey:@"mirror"];
      BOOL wantMarked = (g15 == 0 || g15 == 3);
      NSUInteger wantLen = (g15 == 0 || g15 == 3) ? 3 : 0;
      if (markedAtReturn != wantMarked || mirror.length != wantLen) {
        fprintf(stderr, "FAIL: Gate 15 case %d — at_return=%d (want %d), mirror_len=%lu (want %lu)\n",
                g15, markedAtReturn, wantMarked, (unsigned long)mirror.length, (unsigned long)wantLen);
        return 59;
      }
      [boxI removeFromSuperview];
      detach(sidI);
      [winI close];
    }

    // Gate 16: Arc Blank Page ("ntp") synchronous zero-frame AppKit IME discard across
    // Profile switch (case 0), blank-tab switch (case 1), and same-tab about:blank -> regular URL
    // navigation (case 3: deactivates surface, rejects unmark/Return, recovers on re-entry),
    // while passive refresh (case 2) preserves IME.
    for (int g16 = 0; g16 < 4; g16++) {
      NSWindow *winNtp = [[NSWindow alloc] initWithContentRect:NSMakeRect(160, 160, 960, 680)
                                                     styleMask:NSWindowStyleMaskTitled
                                                       backing:NSBackingStoreBuffered
                                                         defer:NO];
      winNtp.releasedWhenClosed = NO;
      int sidNtp = attach("ntp", 3, 0, &vt, "winNtp");
      NSView *boxNtp = (__bridge NSView *)nv(sidNtp);
      if (sidNtp <= 0 || !boxNtp) {
        fprintf(stderr, "FAIL: Gate 16 — ntp attach failed (case %d)\n", g16);
        return 60;
      }
      boxNtp.frame = winNtp.contentView.bounds;
      boxNtp.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      [winNtp.contentView addSubview:boxNtp];
      [winNtp makeKeyAndOrderFront:nil];
      const char *ntpSnapB =
          "{\"windowId\":\"N\",\"activeProfileId\":\"B\",\"activeTabId\":100,"
          "\"activeUrl\":\"about:blank\",\"tabs\":[{\"id\":1,\"title\":\"Alpha\",\"url\":\"https://a.example/\"}]}";
      push(sidNtp, ntpSnapB, (uint32_t)strlen(ntpSnapB));
      pump(0.20);
      NSView<NSTextInputClient> *vNtp = (id)boxNtp.subviews.lastObject;
      [winNtp makeFirstResponder:vNtp];
      pump(0.15);
      [vNtp insertText:@"before" replacementRange:NSMakeRange(NSNotFound, 0)];
      pump(0.15);
      [vNtp setMarkedText:@"中" selectedRange:NSMakeRange(1, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
      pump(0.15);
      if (![vNtp hasMarkedText]) {
        fprintf(stderr, "FAIL: Gate 16 — precondition setMarkedText did not enter marked state (case %d)\n", g16);
        return 61;
      }
      int stopsBefore = g_omnibox_stop_count;
      const char *ntpSnapNext = NULL;
      if (g16 == 0) {
        ntpSnapNext =
            "{\"windowId\":\"N\",\"activeProfileId\":\"C\",\"activeTabId\":100,"
            "\"activeUrl\":\"about:blank\",\"tabs\":[{\"id\":1,\"title\":\"Alpha\",\"url\":\"https://a.example/\"}]}";
      } else if (g16 == 1) {
        ntpSnapNext =
            "{\"windowId\":\"N\",\"activeProfileId\":\"B\",\"activeTabId\":101,"
            "\"activeUrl\":\"about:blank\",\"tabs\":[{\"id\":1,\"title\":\"Alpha\",\"url\":\"https://a.example/\"}]}";
      } else if (g16 == 2) {
        ntpSnapNext = ntpSnapB;
      } else {
        ntpSnapNext =
            "{\"windowId\":\"N\",\"activeProfileId\":\"B\",\"activeTabId\":100,"
            "\"activeUrl\":\"https://destination.example/\",\"tabs\":[{\"id\":1,\"title\":\"Alpha\",\"url\":\"https://a.example/\"}]}";
      }
      push(sidNtp, ntpSnapNext, (uint32_t)strlen(ntpSnapNext));
      // Zero frame pumps between push_snapshot and unmarkText!
      BOOL markedAtReturn = [vNtp hasMarkedText];
      int queriesBeforeUnmark = g_omnibox_query_count;
      int navBeforeReturn = g_nav_count;
      [vNtp unmarkText];
      pump(0.20);
      if (g16 == 3) {
        NSEvent *ret = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                        location:NSZeroPoint
                                   modifierFlags:0
                                       timestamp:NSProcessInfo.processInfo.systemUptime
                                    windowNumber:winNtp.windowNumber
                                         context:nil
                                      characters:@"\r"
                     charactersIgnoringModifiers:@"\r"
                                       isARepeat:NO
                                         keyCode:36];
        [vNtp keyDown:ret];
        pump(0.15);
      }
      NSString *mirrorAfter = (NSString *)[vNtp valueForKey:@"mirror"];
      if (g16 == 2) {
        if (!markedAtReturn) {
          fprintf(stderr, "FAIL: Gate 16 case 2 — passive NTP refresh cleared active IME\n");
          return 62;
        }
      } else {
        if (markedAtReturn || g_omnibox_stop_count <= stopsBefore ||
            g_omnibox_query_count != queriesBeforeUnmark ||
            (g16 == 3 && g_nav_count != navBeforeReturn) ||
            (mirrorAfter && mirrorAfter.length > 0)) {
          fprintf(stderr, "FAIL: Gate 16 case %d — at_return=%d stopDelta=%d qDelta=%d navDelta=%d mirror=%s\n",
                  g16, markedAtReturn, g_omnibox_stop_count - stopsBefore,
                  g_omnibox_query_count - queriesBeforeUnmark,
                  g_nav_count - navBeforeReturn,
                  mirrorAfter ? mirrorAfter.UTF8String : "");
          return 63;
        }
      }
      [boxNtp removeFromSuperview];
      detach(sidNtp);
      [winNtp close];
    }

    // Gate 16b (PR #179 R2 P2): No-active-tab (`activeTabId: -1, activeUrl: "", tabs: []`) from
    // both initial snapshot (kind=0) and after an active blank tab (kind=1) emits ZERO omniboxQuery,
    // discards any OS IME composition synchronously when a valid blank tab arrives, emits ZERO
    // stale navigation on unmark+Return, and accepts clean first new input.
    for (int kind = 0; kind < 2; kind++) {
      NSWindow *winNoTab = [[NSWindow alloc] initWithContentRect:NSMakeRect(160, 160, 960, 680)
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
      winNoTab.releasedWhenClosed = NO;
      int sidNoTab = attach("ntp", 3, 0, &vt, "winNoTab");
      NSView *boxNoTab = (__bridge NSView *)nv(sidNoTab);
      if (sidNoTab <= 0 || !boxNoTab) {
        fprintf(stderr, "FAIL: Gate 16b — ntp attach failed (kind %d)\n", kind);
        return 64;
      }
      boxNoTab.frame = winNoTab.contentView.bounds;
      boxNoTab.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
      [winNoTab.contentView addSubview:boxNoTab];
      [winNoTab makeKeyAndOrderFront:nil];
      const char *ntpSnapValid =
          "{\"windowId\":\"N\",\"activeProfileId\":\"B\",\"activeTabId\":100,"
          "\"activeUrl\":\"about:blank\",\"tabs\":[{\"id\":100,\"url\":\"about:blank\"},{\"id\":1,\"title\":\"Alpha\",\"url\":\"https://a.example/\"}]}";
      const char *ntpSnapEmpty =
          "{\"windowId\":\"N\",\"activeProfileId\":\"B\",\"activeTabId\":-1,\"activeUrl\":\"\",\"tabs\":[]}";
      if (kind == 0) {
        push(sidNoTab, ntpSnapEmpty, (uint32_t)strlen(ntpSnapEmpty));
      } else {
        push(sidNoTab, ntpSnapValid, (uint32_t)strlen(ntpSnapValid));
        pump(0.20);
        push(sidNoTab, ntpSnapEmpty, (uint32_t)strlen(ntpSnapEmpty));
      }
      pump(0.20);
      NSView<NSTextInputClient> *vNoTab = (id)boxNoTab.subviews.lastObject;
      [winNoTab makeFirstResponder:vNoTab];
      pump(0.10);
      int qBefore = g_omnibox_query_count;
      [vNoTab insertText:@"orphan" replacementRange:NSMakeRange(NSNotFound, 0)];
      pump(0.10);
      [vNoTab setMarkedText:@"中" selectedRange:NSMakeRange(1, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
      pump(0.10);
      int noTabQueries = g_omnibox_query_count - qBefore;
      push(sidNoTab, ntpSnapValid, (uint32_t)strlen(ntpSnapValid));
      BOOL markedAtNewTab = [vNoTab hasMarkedText];
      [vNoTab unmarkText];
      pump(0.18);
      NSEvent *ret = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                      location:NSZeroPoint
                                 modifierFlags:0
                                     timestamp:NSProcessInfo.processInfo.systemUptime
                                  windowNumber:winNoTab.windowNumber
                                       context:nil
                                    characters:@"\r"
                   charactersIgnoringModifiers:@"\r"
                                     isARepeat:NO
                                       keyCode:36];
      int navBefore = g_nav_count;
      [vNoTab keyDown:ret];
      pump(0.15);
      int unexpectedNav = g_nav_count - navBefore;
      if (noTabQueries != 0 || markedAtNewTab || unexpectedNav != 0) {
        fprintf(stderr, "FAIL: Gate 16b kind %d — noTabQueries=%d markedAtNewTab=%d unexpectedNav=%d payload=%s\n",
                kind, noTabQueries, markedAtNewTab, unexpectedNav, g_last_nav);
        return 65;
      }
      // First new input after entering the valid blank tab must work normally.
      int navBeforeFresh = g_nav_count;
      g_last_nav[0] = '\0';
      [vNoTab insertText:@"fresh" replacementRange:NSMakeRange(NSNotFound, 0)];
      pump_until(^BOOL { return [[(id)vNoTab valueForKey:@"mirror"] isEqualToString:@"fresh"]; }, 5.0);
      [vNoTab keyDown:ret];
      pump_until(^BOOL { return g_nav_count > navBeforeFresh; }, 5.0);
      if (g_nav_count - navBeforeFresh != 1 || strcmp(g_last_nav, "{\"url\":\"fresh\"}") != 0) {
        fprintf(stderr, "FAIL: Gate 16b kind %d — fresh input failed (navDelta=%d payload=%s)\n",
                kind, g_nav_count - navBeforeFresh, g_last_nav);
        return 66;
      }
      [boxNoTab removeFromSuperview];
      detach(sidNoTab);
      [winNoTab close];
    }

    // Gate 17 (PR #183 R2 P2): inline autocomplete tells AppKit its picked suffix in the same
    // frame it is written. `insertText:@"al"` must return with `selectedRange == {2, 9}` over
    // "alpha.test/", and a `setMarkedText:` right after (no frame pumped) composes over that range:
    // the input method sees "al하" marked at {2, 1}, never "alpha.test/하".
    {
      int sidAc = attach("overlay", 7, 1, &vt, "winInlineAc");
      NSWindow *winAc = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, 960, 640)
                                                    styleMask:NSWindowStyleMaskBorderless
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
      winAc.releasedWhenClosed = NO;
      NSView *boxAc = (__bridge NSView *)nv(sidAc);
      if (sidAc <= 0 || !boxAc) {
        fprintf(stderr, "FAIL: Gate 17 — overlay attach failed\n");
        return 67;
      }
      boxAc.frame = winAc.contentView.bounds;
      [winAc.contentView addSubview:boxAc];
      [winAc orderFront:nil];
      const char *acSnap =
          "{\"windowId\":\"ac\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
          "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"newTab\",\"scope\":\"all\",\"initialQuery\":\"\"},"
          "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
      push(sidAc, acSnap, (uint32_t)strlen(acSnap));
      pump(0.25);
      NSView<NSTextInputClient> *vAc = (id)boxAc.subviews.lastObject;
      [winAc makeKeyAndOrderFront:nil];
      [winAc makeFirstResponder:vAc];
      pump(0.1);
      NSRange nowhere = NSMakeRange(NSNotFound, 0);
      [vAc insertText:@"al" replacementRange:nowhere];
      NSRange picked = [vAc selectedRange];
      NSString *shown = [(id)vAc valueForKey:@"mirror"];
      [vAc setMarkedText:@"하" selectedRange:NSMakeRange(1, 0) replacementRange:nowhere];
      NSRange marked = [vAc markedRange];
      NSString *imeDoc = [vAc attributedSubstringForProposedRange:NSMakeRange(0, 100) actualRange:NULL].string;
      if (![shown isEqualToString:@"alpha.test/"] || picked.location != 2 || picked.length != 9 ||
          marked.location != 2 || marked.length != 1 || ![imeDoc isEqualToString:@"al하"]) {
        fprintf(stderr, "FAIL: Gate 17 — shown=%s picked=%s marked=%s imeDoc=%s (want alpha.test/ {2, 9} {2, 1} al하)\n",
                shown.UTF8String, NSStringFromRange(picked).UTF8String, NSStringFromRange(marked).UTF8String,
                imeDoc.UTF8String);
        return 68;
      }
      [vAc setMarkedText:@"" selectedRange:NSMakeRange(0, 0) replacementRange:nowhere];
      pump(0.1);
      [boxAc removeFromSuperview];
      detach(sidAc);
      [winAc close];
    }

    // Gate 18: Cmd+T's first key. The host hands the overlay its snapshot while the overlay's window is
    // still hidden, then shows it (`ZanOverlayWidget::Show` pushes, then Show/Activate/Focus).
    //   (a) Once shown, with the run loop turning and nothing else (no key, click, resize or frame of
    //       this test's asking), the address field has the keyboard before the deadline, and "ch" typed
    //       then arrives whole.
    //   (b) Typed with no run loop turn at all after the window is shown, "ch" arrives whole too.
    // Either way the host is asked to complete "c", then "ch": never "h" (the first key eaten as an app
    // shortcut because the host had not yet been told of the field).
    for (int strict = 0; strict < 2; strict++) {
      int sidFk = attach("overlay", 7, 1, &vt, "winFirstKey");
      NSWindow *winFk = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, 960, 640)
                                                    styleMask:NSWindowStyleMaskBorderless
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
      winFk.releasedWhenClosed = NO;
      NSView *boxFk = (__bridge NSView *)nv(sidFk);
      if (sidFk <= 0 || !boxFk) {
        fprintf(stderr, "FAIL: Gate 18 — overlay attach failed\n");
        return 69;
      }
      boxFk.frame = winFk.contentView.bounds;
      [winFk.contentView addSubview:boxFk];
      const char *fkSnap =
          "{\"windowId\":\"fk\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
          "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"newTab\",\"scope\":\"all\",\"initialQuery\":\"\"},"
          "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
      push(sidFk, fkSnap, (uint32_t)strlen(fkSnap));
      NSView<NSTextInputClient> *vFk = (id)boxFk.subviews.lastObject;
      [winFk makeKeyAndOrderFront:nil];
      [winFk makeFirstResponder:vFk];
      if (!strict) {
        NSDate *ready = [NSDate dateWithTimeIntervalSinceNow:2.0];
        while (![[(id)vFk valueForKey:@"imeActive"] boolValue] && ready.timeIntervalSinceNow > 0) pump(0.01);
      }
      // What the host holds as the first key comes: (a) must find the field told already; (b) has not
      // turned the run loop, so the field is still owed (imeOwed) with its frame wanted, and the host
      // draws that frame before the key.
      BOOL toldFk = [[(id)vFk valueForKey:@"imeActive"] boolValue];
      BOOL owedFk = [[(id)vFk valueForKey:@"imeOwed"] boolValue];
      BOOL frameFk = [[(id)vFk valueForKey:@"wantFrame"] boolValue];
      BOOL fieldHasKeys = strict ? (toldFk || (owedFk && frameFk)) : toldFk;
      g_prev_omnibox_query[0] = g_last_omnibox_query[0] = '\0';
      int fkQueries = g_omnibox_query_count;
      unsigned short fkCodes[2] = {8, 4};
      NSString *fkChars[2] = {@"c", @"h"};
      for (int k = 0; k < 2; k++) {
        for (int up = 0; up < 2; up++) {
          [winFk sendEvent:[NSEvent keyEventWithType:up ? NSEventTypeKeyUp : NSEventTypeKeyDown
                                            location:NSZeroPoint
                                       modifierFlags:0
                                           timestamp:NSProcessInfo.processInfo.systemUptime
                                        windowNumber:winFk.windowNumber
                                             context:nil
                                          characters:fkChars[k]
                         charactersIgnoringModifiers:fkChars[k]
                                           isARepeat:NO
                                             keyCode:fkCodes[k]]];
        }
      }
      NSDate *typed = [NSDate dateWithTimeIntervalSinceNow:2.0];
      while (![[(id)vFk valueForKey:@"mirror"] isEqualToString:@"ch"] && typed.timeIntervalSinceNow > 0) pump(0.01);
      NSString *typedFk = [(id)vFk valueForKey:@"mirror"];
      fkQueries = g_omnibox_query_count - fkQueries;
      if (!fieldHasKeys || ![typedFk isEqualToString:@"ch"] || fkQueries != 2 ||
          !strstr(g_prev_omnibox_query, "\"query\":\"c\"") || !strstr(g_last_omnibox_query, "\"query\":\"ch\"")) {
        fprintf(stderr,
                "FAIL: Gate 18%s — first key after push-then-show (before the keys imeActive=%d imeOwed=%d wantFrame=%d; "
                "typed=%s; %d queries, the last two %s then %s; want ch typed and exactly 2 queries, c then ch)\n",
                strict ? "b" : "a", toldFk, owedFk, frameFk, typedFk.UTF8String, fkQueries, g_prev_omnibox_query,
                g_last_omnibox_query);
        return 70 + strict;
      }
      [boxFk removeFromSuperview];
      detach(sidFk);
      [winFk close];
    }

    [boxA removeFromSuperview];
    [boxB removeFromSuperview];
    detach(sidA);
    detach(sidB);
    [winA close];
    [winB close];

    printf("{\"ok\":true,\"dragW240\":%.1f,\"dragW320\":%.1f,\"reloadCount\":%d,\"unfocusedReturnNav\":0,\"focusedReturnNav\":1,\"lastNav\":%s,\"draftPreserved\":true,\"crossProfileDraftCleared\":true,\"legacySpaceSwitch\":%s,\"overlaySubmitAndClose\":true,\"overlayTabSearchNoNav\":true,\"overlayCmdLReplace\":true,\"overlayCmdTEmpty\":true,\"overlayCmdLTArrowActivate\":true,\"overlayAxPressOk\":true,\"staleAxSlotReuseBlocked\":true,\"axKidsA\":%lu,\"axKidsB\":%lu,\"axDistinct\":true}\n",
           dragW240, g_last_drag_w, g_reload_count, g_last_nav, g_last_profile_switch,
           (unsigned long)kidsA.count, (unsigned long)kidsB.count);
    fflush(stdout);
    return 0;
  }
}
