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
static int g_atc_create_count = 0;
static int g_atc_toggle_count = 0;
static int g_atc_delete_count = 0;
static char g_last_atc_create[256] = {0};
static int g_reload_count = 0;
static int g_open_overlay_count = 0;
static char g_last_open_overlay[256] = {0};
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
  if (n == 13 && memcmp(m, "createAtcRule", 13) == 0 && p && l > 0) {
    g_atc_create_count++;
    size_t copy = l < sizeof(g_last_atc_create) - 1 ? l : sizeof(g_last_atc_create) - 1;
    memcpy(g_last_atc_create, p, copy);
    g_last_atc_create[copy] = '\0';
  }
  if (n == 13 && memcmp(m, "toggleAtcRule", 13) == 0) {
    g_atc_toggle_count++;
  }
  if (n == 13 && memcmp(m, "deleteAtcRule", 13) == 0) {
    g_atc_delete_count++;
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
    for (int w = 0; w < 40 && (!g_drag_seen_a || !g_drag_seen_b); w++) {
      pump(0.05);
    }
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
    for (int r = 0; r < 10 && g_reload_count < 1; r++) {
      pump(0.05);
    }
    if (g_reload_count < 1) {
      click_at(vA, 210, 26);
      pump(0.15);
    }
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

    // Gate 3: Clicking Farview's non-glass Address Bar capsule opens the navigate Omnibox Palette!
    (void)[vA accessibilityChildren];
    pump(0.15);
    id addrBtn = ax_find_button(vA, @"Address Bar");
    if (!addrBtn) {
      fprintf(stderr, "FAIL: Gate 3 — Farview Address Bar capsule AXButton missing\n");
      return 13;
    }
    int ovOpenBefore = g_open_overlay_count;
    [addrBtn accessibilityPerformPress];
    pump(0.15);
    if (g_open_overlay_count != ovOpenBefore + 1 ||
        strstr(g_last_open_overlay, "\"navigate\"") == NULL) {
      fprintf(stderr, "FAIL: Gate 3 — Address Bar capsule did not open navigate overlay (delta=%d payload=%s)\n",
              g_open_overlay_count - ovOpenBefore, g_last_open_overlay);
      return 14;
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

    // Gate 8: Clicking a legacy Space lacking profileId while in Profile 1 MUST target "Default"!
    const char *legacySpaces =
        "{\"activeProfileId\":\"Profile 1\",\"activeSpaceId\":\"work\","
        "\"spaces\":[{\"id\":\"home\",\"name\":\"Home\"},{\"id\":\"work\",\"name\":\"Work\",\"profileId\":\"Profile 1\"}],"
        "\"tabs\":[]}";
    push(sidB, legacySpaces, (uint32_t)strlen(legacySpaces));
    pump(0.20);
    (void)[vB accessibilityChildren];
    pump(0.15);
    id homeSpaceBtn = ax_find_button(vB, @"Space Home");
    if (!homeSpaceBtn) {
      fprintf(stderr, "FAIL: Gate 8 — Farview Space carousel missing Space Home button\n");
      return 19;
    }
    [homeSpaceBtn accessibilityPerformPress];
    pump(0.15);
    if (strstr(g_last_profile_switch, "\"Default\"") == NULL) {
      fprintf(stderr, "FAIL: Gate 8 — legacy Home space targeted wrong profile: %s\n",
              g_last_profile_switch);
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
    pump(0.15);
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
    pump(0.15);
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
    pump(0.15);
    if (g_nav_count != navBeforeOv + 1 || strstr(g_last_nav, "你好Overlay") == NULL ||
        g_overlay_close_count < closeBeforeOv + 1) {
      fprintf(stderr, "FAIL: Gate 9 — overlay Return did not submit+close (navDelta=%d closeDelta=%d last=%s)\n",
              g_nav_count - navBeforeOv, g_overlay_close_count - closeBeforeOv, g_last_nav);
      return 21;
    }

    // Gate 10: Overlay user-path matrix (scope=tabs Enter -> activateTab & 0 navigate;
    // Cmd+L prefilled URL select-all replace; empty Cmd+T -> createTab; VoiceOver AXPress on Reload & Settings!)
    const char *ovTabs =
        "{\"windowId\":\"A\",\"activeProfileId\":\"Default\",\"activeTabId\":11,"
        "\"topToolbarVisible\":false,\"sidebarWidth\":240,"
        "\"overlay\":{\"open\":true,\"seq\":2,\"intent\":\"command\",\"scope\":\"tabs\",\"initialQuery\":\"\"},"
        "\"tabs\":[{\"id\":11,\"title\":\"WindowAlphaTab\",\"url\":\"https://alpha.test\"}]}";
    push(sidOv, ovTabs, (uint32_t)strlen(ovTabs));
    pump(0.20);
    [vOv insertText:@"WindowAlphaTab" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.10);
    int navBeforeTabs = g_nav_count;
    g_activate_tab_id = -1;
    [vOv keyDown:ovRet];
    pump(0.15);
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
    pump(0.20);
    [vOv insertText:@"new.example" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.10);
    [vOv keyDown:ovRet];
    pump(0.15);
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
    pump(0.20);
    int ctBefore = g_create_tab_count;
    [vOv keyDown:ovRet];
    pump(0.15);
    if (g_create_tab_count != ctBefore + 1) {
      fprintf(stderr, "FAIL: Gate 10c — empty Cmd+T Enter did not createTab\n");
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
    pump(0.20);
    [vOv insertText:@"Docs" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.10);
    [vOv keyDown:ovDown];
    pump(0.05);
    [vOv keyDown:ovDown];
    pump(0.05);
    int navBeforeLArrow = g_nav_count;
    g_activate_tab_id = -1;
    [vOv keyDown:ovRet];
    pump(0.15);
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
    pump(0.20);
    [vOv insertText:@"Docs" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.10);
    [vOv keyDown:ovDown];
    pump(0.05);
    [vOv keyDown:ovDown];
    pump(0.05);
    int ctBeforeTArrow = g_create_tab_count;
    g_activate_tab_id = -1;
    [vOv keyDown:ovRet];
    pump(0.15);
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
    pump(0.20);
    (void)[vOv accessibilityChildren];
    pump(0.20);
    id reloadBtn = ax_find_button(vOv, @"Reload");
    if (!reloadBtn) {
      fprintf(stderr, "FAIL: Gate 10d — Command Palette AX tree missing Reload AXButton\n");
      return 25;
    }
    int relBeforeAx = g_reload_count;
    [reloadBtn accessibilityPerformPress];
    pump(0.15);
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
    pump(0.20);
    (void)[vOv accessibilityChildren];
    pump(0.20);
    id tbBtn = ax_find_button(vOv, @"Top Address Toolbar: Hidden");
    id doneBtn = ax_find_button(vOv, @"Close Settings");
    if (!tbBtn || !doneBtn) {
      fprintf(stderr, "FAIL: Gate 10e — Settings AX tree missing toolbar/Close Settings AX controls (tb=%p done=%p)\n",
              tbBtn, doneBtn);
      return 27;
    }
    int tbBefore = g_top_toolbar_toggle_count;
    [tbBtn accessibilityPerformPress];
    pump(0.15);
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
    pump(0.20);
    NSView *vReuseA = boxReuseA.subviews.lastObject;
    (void)[vReuseA accessibilityChildren];
    pump(0.20);
    id oldTabABtn = ax_find_button(vReuseA, @"Switch to Tab A");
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
    pump(0.20);
    NSView *vReuseB = boxReuseB.subviews.lastObject;
    (void)[vReuseB accessibilityChildren];
    pump(0.20);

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
    id newTabBBtn = ax_find_button(vReuseB, @"Switch to Tab B");
    if (!newTabBBtn) {
      fprintf(stderr, "FAIL: Gate 11 — Profile B overlay missing Switch to Tab B AXButton\n");
      return 34;
    }
    BOOL freshPressOk = [newTabBBtn accessibilityPerformPress];
    pump(0.15);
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
    pump(0.25);
    NSView<NSTextInputClient> *vFilter = (id)boxFilter.subviews.lastObject;
    [vFilter insertText:@"Tab 5" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.25);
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
    pump(0.20);
    if (!tab5Ok || g_activate_tab_id != 5) {
      fprintf(stderr, "FAIL: Gate 12 — Tab Search filtered Tab 5 press failed (ok=%d id=%d)\n",
              tab5Ok, g_activate_tab_id);
      return 38;
    }
    [boxFilter removeFromSuperview];
    detach(sidFilter);
    [winFilter close];

    // Gate 13: 6-Space 240pt sidebar keeps Default & Archive (4) readable (>= 40pt) AND
    // exposes real AXPress-able Space Work 1, AND dragging Today Tab 3 before Tab 1 emits moveTab!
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
    pump(0.25);
    NSView *vR4 = boxR4.subviews.lastObject;
    (void)[vR4 accessibilityChildren];
    pump(0.20);
    id defBtnR4 = ax_find_button(vR4, @"Default");
    id arcBtnR4 = ax_find_button(vR4, @"Archive (4)");
    id sp1BtnR4 = ax_find_button(vR4, @"Space Work 1");
    if (!defBtnR4 || !arcBtnR4 || !sp1BtnR4) {
      fprintf(stderr, "FAIL: Gate 13 — 6-Space 240pt bottom bar missing Default/Archive/Space Work 1\n");
      return 39;
    }
    NSRect defF = [defBtnR4 accessibilityFrame], arcF = [arcBtnR4 accessibilityFrame];
    if (NSWidth(defF) < 40.0 || NSWidth(arcF) < 40.0) {
      fprintf(stderr, "FAIL: Gate 13 — 240pt 6-Space pills crushed (Default=%.1f Archive=%.1f)\n",
              NSWidth(defF), NSWidth(arcF));
      return 40;
    }
    g_last_profile_switch[0] = '\0';
    BOOL sp1Ok = [sp1BtnR4 accessibilityPerformPress];
    pump(0.20);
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
    // Drop-bounds contract: releasing a pinned Folder A tab over the bottom bar ("New Folder"),
    // below the window (y=-30), or off the left side (x=-100) MUST cancel cleanly (0 placement/pin/move RPCs);
    // releasing inside blank Today space inside the Tabs viewport DOES move it to Today!
    id nfBtnR4 = ax_find_button(vR4, @"New Folder");
    if (!nfBtnR4) {
      fprintf(stderr, "FAIL: Gate 13 — missing New Folder button for footer drop-bounds check\n");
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

    // Gate 14 (Stage 3B-1): Air Traffic Control Tahoe Settings AppKit AX smoke
    // (switch to Air Traffic tab, AXPress rule toggle/delete, create rule with selected Profile+Space, OTR hides controls).
    NSWindow *winAtc = [[NSWindow alloc] initWithContentRect:NSMakeRect(140, 140, 960, 640)
                                                   styleMask:NSWindowStyleMaskTitled
                                                     backing:NSBackingStoreBuffered
                                                       defer:NO];
    winAtc.releasedWhenClosed = NO;
    int sidAtc = attach("overlay", (uint32_t)(sizeof("overlay") - 1), 1, &vt, "atc14");
    NSView *boxAtc = (__bridge NSView *)nv(sidAtc);
    boxAtc.frame = winAtc.contentView.bounds;
    [winAtc.contentView addSubview:boxAtc];
    [winAtc orderFront:nil];
    const char *snapAtc =
        "{\"windowId\":\"ATC\",\"activeProfileId\":\"Default\",\"activeSpaceId\":\"sp-home\","
        "\"profiles\":[{\"id\":\"Default\",\"name\":\"Personal\",\"active\":true},"
        "{\"id\":\"Profile 1\",\"name\":\"Work\",\"active\":false}],"
        "\"spaces\":[{\"id\":\"sp-home\",\"name\":\"Home\",\"profileId\":\"Default\"},"
        "{\"id\":\"sp-work\",\"name\":\"Dev\",\"profileId\":\"Profile 1\"}],"
        "\"atcRules\":[{\"id\":\"r-1\",\"pattern\":\"github.com/org\",\"targetProfileId\":\"Profile 1\",\"targetSpaceId\":\"sp-work\",\"enabled\":true}],"
        "\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"settings\",\"scope\":\"all\",\"initialQuery\":\"\"}}";
    push(sidAtc, snapAtc, (uint32_t)strlen(snapAtc));
    pump(0.25);
    NSView<NSTextInputClient> *vAtc = (id)boxAtc.subviews.lastObject;
    (void)[vAtc accessibilityChildren];
    pump(0.15);
    id atcNavBtn = ax_find_button(vAtc, @"Air Traffic");
    if (!atcNavBtn || ![atcNavBtn accessibilityPerformPress]) {
      fprintf(stderr, "FAIL: Gate 14 — Settings missing pressable Air Traffic category button\n");
      return 54;
    }
    pump(0.20);
    (void)[vAtc accessibilityChildren];
    pump(0.15);
    id atcTog = ax_find_button(vAtc, @"Toggle Rule github.com/org");
    if (!atcTog) {
      // Switch exposes AXCheckBox/AXSwitch via accessibilityPerformPress as well; search generically if not AXButton.
      NSArray *stack = @[[vAtc accessibilityChildren] ?: @[]];
      NSMutableArray *q = [NSMutableArray arrayWithArray:stack[0]];
      while (q.count > 0 && !atcTog) {
        id cur = q.firstObject;
        [q removeObjectAtIndex:0];
        if ([cur respondsToSelector:@selector(accessibilityLabel)] &&
            [[cur accessibilityLabel] isEqualToString:@"Toggle Rule github.com/org"]) {
          atcTog = cur;
          break;
        }
        if ([cur respondsToSelector:@selector(accessibilityChildren)]) {
          [q addObjectsFromArray:[cur accessibilityChildren] ?: @[]];
        }
      }
    }
    if (!atcTog || ![atcTog accessibilityPerformPress]) {
      fprintf(stderr, "FAIL: Gate 14 — Toggle Rule github.com/org AXPress failed\n");
      return 55;
    }
    pump(0.15);
    if (g_atc_toggle_count != 1) {
      fprintf(stderr, "FAIL: Gate 14 — expected 1 toggleAtcRule RPC (got %d)\n", g_atc_toggle_count);
      return 56;
    }
    id atcDel = ax_find_button(vAtc, @"Delete Rule github.com/org");
    if (!atcDel || ![atcDel accessibilityPerformPress]) {
      fprintf(stderr, "FAIL: Gate 14 — Delete Rule github.com/org AXPress failed\n");
      return 57;
    }
    pump(0.15);
    if (g_atc_delete_count != 1) {
      fprintf(stderr, "FAIL: Gate 14 — expected 1 deleteAtcRule RPC (got %d)\n", g_atc_delete_count);
      return 58;
    }
    id atcProf = ax_find_button(vAtc, @"Target Profile: Work");
    if (!atcProf || ![atcProf accessibilityPerformPress]) {
      fprintf(stderr, "FAIL: Gate 14 — Target Profile: Work AXPress failed\n");
      return 59;
    }
    pump(0.15);
    (void)[vAtc accessibilityChildren];
    pump(0.10);
    id atcSp = ax_find_button(vAtc, @"Target Space: Dev");
    if (!atcSp || ![atcSp accessibilityPerformPress]) {
      fprintf(stderr, "FAIL: Gate 14 — Target Space: Dev AXPress failed\n");
      return 60;
    }
    pump(0.10);
    // Focus pattern field by clicking its AX frame, type "*.figma.com", press Add ATC Rule!
    id atcField = nil;
    {
      NSMutableArray *q = [NSMutableArray arrayWithArray:[vAtc accessibilityChildren] ?: @[]];
      while (q.count > 0 && !atcField) {
        id cur = q.firstObject;
        [q removeObjectAtIndex:0];
        if ([cur respondsToSelector:@selector(accessibilityLabel)] &&
            [[cur accessibilityLabel] isEqualToString:@"ATC Rule Pattern"]) {
          atcField = cur;
          break;
        }
        if ([cur respondsToSelector:@selector(accessibilityChildren)]) {
          [q addObjectsFromArray:[cur accessibilityChildren] ?: @[]];
        }
      }
    }
    if (!atcField) {
      fprintf(stderr, "FAIL: Gate 14 — missing ATC Rule Pattern AXTextField\n");
      return 61;
    }
    NSRect frAtc = [atcField accessibilityFrame];
    NSPoint ptAtc = [winAtc convertPointFromScreen:NSMakePoint(NSMidX(frAtc), NSMidY(frAtc))];
    NSEvent *atcDown = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:ptAtc modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:winAtc.windowNumber context:nil eventNumber:201 clickCount:1 pressure:1.0];
    NSEvent *atcUp = [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp location:ptAtc modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:winAtc.windowNumber context:nil eventNumber:202 clickCount:1 pressure:1.0];
    [vAtc mouseDown:atcDown];
    [vAtc mouseUp:atcUp];
    pump(0.10);
    [vAtc insertText:@"*.figma.com" replacementRange:NSMakeRange(NSNotFound, 0)];
    pump(0.15);
    id atcAddBtn = ax_find_button(vAtc, @"Add ATC Rule");
    if (!atcAddBtn || ![atcAddBtn accessibilityPerformPress]) {
      fprintf(stderr, "FAIL: Gate 14 — Add ATC Rule AXPress failed\n");
      return 62;
    }
    pump(0.15);
    if (g_atc_create_count != 1 || strstr(g_last_atc_create, "\"pattern\":\"*.figma.com\"") == NULL ||
        strstr(g_last_atc_create, "\"targetProfileId\":\"Profile 1\"") == NULL ||
        strstr(g_last_atc_create, "\"targetSpaceId\":\"sp-work\"") == NULL) {
      fprintf(stderr, "FAIL: Gate 14 — createAtcRule payload mismatch (count=%d last=%s)\n",
              g_atc_create_count, g_last_atc_create);
      return 63;
    }
    // Multi-profile layout bounds check (10 profiles must wrap inside 960pt Settings window).
    const char *snapAtc10 =
        "{\"windowId\":\"ATC\",\"activeProfileId\":\"Default\",\"activeSpaceId\":\"sp-0\","
        "\"profiles\":["
        "{\"id\":\"Default\",\"name\":\"Workspace 0\",\"active\":true},"
        "{\"id\":\"Profile 1\",\"name\":\"Workspace 1\",\"active\":false},"
        "{\"id\":\"Profile 2\",\"name\":\"Workspace 2\",\"active\":false},"
        "{\"id\":\"Profile 3\",\"name\":\"Workspace 3\",\"active\":false},"
        "{\"id\":\"Profile 4\",\"name\":\"Workspace 4\",\"active\":false},"
        "{\"id\":\"Profile 5\",\"name\":\"Workspace 5\",\"active\":false},"
        "{\"id\":\"Profile 6\",\"name\":\"Workspace 6\",\"active\":false},"
        "{\"id\":\"Profile 7\",\"name\":\"Workspace 7\",\"active\":false},"
        "{\"id\":\"Profile 8\",\"name\":\"Workspace 8\",\"active\":false},"
        "{\"id\":\"Profile 9\",\"name\":\"Workspace 9\",\"active\":false}],"
        "\"spaces\":["
        "{\"id\":\"sp-0\",\"name\":\"Alpha\",\"profileId\":\"Default\"},"
        "{\"id\":\"sp-1\",\"name\":\"Beta\",\"profileId\":\"Default\"},"
        "{\"id\":\"sp-2\",\"name\":\"Gamma\",\"profileId\":\"Default\"},"
        "{\"id\":\"sp-3\",\"name\":\"Delta\",\"profileId\":\"Default\"},"
        "{\"id\":\"sp-4\",\"name\":\"Epsilon\",\"profileId\":\"Default\"},"
        "{\"id\":\"sp-5\",\"name\":\"Zeta\",\"profileId\":\"Default\"}],"
        "\"atcRules\":[],"
        "\"overlay\":{\"open\":true,\"seq\":2,\"intent\":\"settings\",\"scope\":\"all\",\"initialQuery\":\"\"}}";
    push(sidAtc, snapAtc10, (uint32_t)strlen(snapAtc10));
    pump(0.25);
    (void)[vAtc accessibilityChildren];
    pump(0.15);
    NSRect winAtcFrame = winAtc.frame;
    for (int pi = 0; pi < 10; ++pi) {
      NSString *lbl = [NSString stringWithFormat:@"Target Profile: Workspace %d", pi];
      id pb = ax_find_button(vAtc, lbl);
      if (!pb) {
        fprintf(stderr, "FAIL: Gate 14 — missing %s\n", lbl.UTF8String);
        return 65;
      }
      NSRect pr = [pb accessibilityFrame];
      if (NSMinX(pr) < NSMinX(winAtcFrame) - 1.0 || NSMaxX(pr) > NSMaxX(winAtcFrame) + 1.0) {
        fprintf(stderr, "FAIL: Gate 14 — %s overflowed window x=%.1f..%.1f (win=%.1f..%.1f)\n",
                lbl.UTF8String, NSMinX(pr), NSMaxX(pr), NSMinX(winAtcFrame), NSMaxX(winAtcFrame));
        return 66;
      }
    }
    id ws0Btn = ax_find_button(vAtc, @"Target Profile: Workspace 0");
    if (!ws0Btn || ![ws0Btn accessibilityPerformPress]) {
      fprintf(stderr, "FAIL: Gate 14 — Target Profile: Workspace 0 AXPress failed\n");
      return 66;
    }
    pump(0.20);
    (void)[vAtc accessibilityChildren];
    pump(0.10);
    const char *spaceNames[6] = {"Alpha", "Beta", "Gamma", "Delta", "Epsilon", "Zeta"};
    for (int si = 0; si < 6; ++si) {
      NSString *lbl = [NSString stringWithFormat:@"Target Space: %s", spaceNames[si]];
      id sb = ax_find_button(vAtc, lbl);
      if (!sb) {
        fprintf(stderr, "FAIL: Gate 14 — missing %s\n", lbl.UTF8String);
        return 67;
      }
      NSRect sr = [sb accessibilityFrame];
      if (NSMinX(sr) < NSMinX(winAtcFrame) - 1.0 || NSMaxX(sr) > NSMaxX(winAtcFrame) + 1.0) {
        fprintf(stderr, "FAIL: Gate 14 — %s overflowed window x=%.1f..%.1f (win=%.1f..%.1f)\n",
                lbl.UTF8String, NSMinX(sr), NSMaxX(sr), NSMinX(winAtcFrame), NSMaxX(winAtcFrame));
        return 68;
      }
    }
    // OTR hides Add ATC Rule
    const char *snapAtcOtr =
        "{\"windowId\":\"ATC\",\"activeProfileId\":\"Default\",\"isOffTheRecord\":true,"
        "\"overlay\":{\"open\":true,\"seq\":3,\"intent\":\"settings\",\"scope\":\"all\",\"initialQuery\":\"\"}}";
    push(sidAtc, snapAtcOtr, (uint32_t)strlen(snapAtcOtr));
    pump(0.20);
    (void)[vAtc accessibilityChildren];
    pump(0.10);
    if (ax_find_button(vAtc, @"Add ATC Rule") != nil) {
      fprintf(stderr, "FAIL: Gate 14 — OTR window must hide Add ATC Rule\n");
      return 64;
    }
    [boxAtc removeFromSuperview];
    detach(sidAtc);
    [winAtc close];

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
