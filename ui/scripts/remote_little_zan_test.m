#import <AppKit/AppKit.h>
#include <assert.h>
#include <dlfcn.h>
#include "zan_remote_api.h"

@interface BarWindow : NSWindow
@property(nonatomic, strong) NSEvent *drag;
@end
@implementation BarWindow
- (void)performWindowDragWithEvent:(NSEvent *)event { self.drag = event; }
@end

static const ZanRemoteApi *api;
static ZanRemoteLease lease;
static int packets, keys, localKeys, opens, dismisses, closes;
static uint64_t request;
static ZanInvarRect gap;
static int reloads;
static void dragRects(void *ctx, const ZanInvarRect *rects, uint32_t count) {
  gap = count ? rects[0] : (ZanInvarRect){0};
}
static void wake(void *ctx) {}
static int enqueue(void *ctx, ZanRemoteLease key, void *data, uint32_t flags) {
  assert(key.surface == 1 && ((__bridge NSData *)data).length > 0);
  lease = key;
  ++packets;
  return 1;
}

static int32_t key(void *ctx, uint32_t code, uint32_t mods) {
  assert((ctx == &keys || ctx == &localKeys) && code == 31 && mods == 8);
  ++*(int *)ctx;
  return 0;
}

static void invoke(void *ctx, uint64_t req, const char *method, uint32_t n,
                   const char *params, uint32_t len) {
  assert(ctx == &keys);
  NSString *name = [[NSString alloc] initWithBytes:method length:n encoding:NSUTF8StringEncoding];
  NSDictionary *json = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:params length:len]
                                                       options:0 error:NULL];
  request = req;
  if ([name isEqual:@"reload"]) {
    ++reloads;
  } else if ([name isEqual:@"setSpaceMenuOpen"]) {
    if ([json[@"open"] boolValue]) {
      assert([json[@"height"] intValue] > 0);
      ++opens;
    } else {
      assert([json[@"keepBarFocus"] boolValue]);
      ++dismisses;
    }
  } else if ([name isEqual:@"close"]) {
    ++closes;
  }
}

static void tick(void) {
  int before = packets;
  api->invalidate(1);
  assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
  if (before != packets) api->retire(lease, 0);
  if (request) {
    api->reply(1, request, 1, "true", 4);
    request = 0;
  }
}

static id find(NSArray *children, NSString *label) {
  for (id item in children) {
    if ([[item accessibilityLabel] isEqual:label]) return item;
    id child = find([item accessibilityChildren], label);
    if (child) return child;
  }
  return nil;
}

static NSEvent *press(NSView *v, NSPoint point) {
  NSEvent *down = nil;
  for (int i = 0; i < 2; ++i) {
    NSEvent *event = [NSEvent mouseEventWithType:i ? NSEventTypeLeftMouseUp : NSEventTypeLeftMouseDown
        location:[v convertPoint:point toView:nil] modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
        windowNumber:v.window.windowNumber context:nil eventNumber:i clickCount:1 pressure:!i];
    if (i) [v mouseUp:event];
    else { down = event; [v mouseDown:event]; }
  }
  return down;
}

static void shortcut(NSWindow *w, NSView *v) {
  assert([w makeFirstResponder:v]);
  NSEvent *cmd = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
      modifierFlags:NSEventModifierFlagCommand timestamp:0 windowNumber:w.windowNumber context:nil
      characters:@"o" charactersIgnoringModifiers:@"o" isARepeat:NO keyCode:31];
  assert(![v performKeyEquivalent:cmd]);
}

int main(int argc, char **argv) {
  @autoreleasepool {
    assert(argc == 3);
    [NSApplication sharedApplication];
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    const ZanRemoteApi *(*get)(void) = dlsym(lib, "zan_remote_v1");
    assert(lib && get);
    api = get();
    const char kind[] = "little_zan_bar";
    ZanInvarHostVtable host = {sizeof(host), 0, invoke, NULL, key};
    const char top[] = "top_toolbar";
    if (!strcmp(argv[2], "toolbar")) {
      assert(api->start(NULL, wake, enqueue, 1, ZAN_REMOTE_TOP_TOOLBAR));
      assert(api->attach(kind, sizeof(kind) - 1, 1, &host, &keys) < 0);
      host.set_drag_rects = dragRects;
      BarWindow *w = [[BarWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1440, 40)
          styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
      for (int i = 1; i <= 2; ++i) {
        assert(api->attach_ex(top, sizeof(top) - 1, 1, 0, &host, &keys) == 1);
        NSView *box = (__bridge NSView *)api->view(1);
        [w.contentView addSubview:box];
        box.frame = w.contentView.bounds;
        NSView *v = box.subviews.lastObject;
        assert(api->resize(1, 1440, 40, 2));
        (void)v.accessibilityChildren;
        NSData *data = [NSJSONSerialization dataWithJSONObject:
            @{@"url":@"https://example.org", @"host":@"example.org", @"isMac":@YES,
              @"activeTabId":@1, @"leadingCaptionInset":@80}
            options:0 error:NULL];
        api->snapshot(1, data.bytes, (uint32_t)data.length);
        int before = packets;
        gap = (ZanInvarRect){0};
        tick();
        tick();
        assert(packets > before && gap.w > 0);
        NSEvent *down = press(v, NSMakePoint(gap.x + gap.w / 2, 20));
        assert(w.drag == down);
        w.drag = nil;
        id button = find(v.accessibilityChildren, @"Reload");
        assert(button);
        NSRect r = [v convertRect:[w convertRectFromScreen:[button accessibilityFrame]] fromView:nil];
        press(v, NSMakePoint(NSMidX(r), NSMidY(r)));
        tick();
        assert(!w.drag && reloads == i);
        [box removeFromSuperview];
        api->detach(1);
        assert(!api->view(1));
      }
      puts("REMOTE_HOST_OK top toolbar drag, reload and remount");
      return 0;
    }
    if (!strcmp(argv[2], "sidebar")) {
      assert(api->start(NULL, wake, enqueue, 1, ZAN_REMOTE_SIDEBAR));
      assert(api->attach(kind, sizeof(kind) - 1, 1, &host, &keys) < 0);
      assert(api->attach(top, sizeof(top) - 1, 1, &host, &keys) < 0);
      assert(api->attach("sidebar", 7, 0, &host, &keys) == 1);
      void *local = dlopen("ui/out/libzan_invar_shell.dylib", RTLD_NOW | RTLD_LOCAL);
      zan_invar_init_fn init = dlsym(local, "zan_invar_init");
      zan_invar_attach_fn attach = dlsym(local, "zan_invar_attach");
      zan_invar_native_view_fn view = dlsym(local, "zan_invar_native_view");
      zan_invar_detach_fn detach = dlsym(local, "zan_invar_detach");
      assert(local && init && attach && view && detach && init(ZAN_INVAR_ABI_VERSION) == 1);
      ZanInvarHostVtable localHost = {sizeof(localHost), 0, NULL, NULL, key};
      assert(attach(kind, sizeof(kind) - 1, 1, &localHost, &localKeys) == 1);
      NSView *box = (__bridge NSView *)api->view(1);
      NSView *bar = (__bridge NSView *)view(1);
      NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 860, 640)
          styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
      [w.contentView addSubview:box];
      [w.contentView addSubview:bar];
      shortcut(w, bar.subviews.lastObject);
      assert(localKeys == 1 && !keys);
      shortcut(w, box.subviews.lastObject);
      assert(localKeys == 1 && keys == 1);
      [bar removeFromSuperview];
      detach(1);
      shortcut(w, box.subviews.lastObject);
      assert(localKeys == 1 && keys == 2);
      assert(box && api->view(1) == (__bridge void *)box && api->resize(1, 240, 640, 1));
      api->detach(1);
      puts("REMOTE_HOST_OK local bar and remote sidebar sharing ID 1");
      return 0;
    }
    assert(api->start(NULL, wake, enqueue, 1, ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_LITTLE_ZAN));
    assert(api->attach_ex(kind, sizeof(kind) - 1, 1, 0, &host, &keys) == 1);
    NSView *box = (__bridge NSView *)api->view(1);
    BarWindow *w = [[BarWindow alloc] initWithContentRect:NSMakeRect(0, 0, 860, 320)
        styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
    [w.contentView addSubview:box];
    box.frame = NSMakeRect(0, 279, 860, 41);
    assert(api->resize(1, 860, 41, 2));
    NSView *v = box.subviews.lastObject;
    assert(v && v.acceptsFirstResponder && [w makeFirstResponder:v]);
    (void)v.accessibilityChildren;
    NSData *data = [NSJSONSerialization dataWithJSONObject:
        @{@"url":@"https://example.org", @"profileName":@"Default", @"isMac":@YES,
          @"leadingCaptionInset":@80, @"targetSpaceId":@"a",
          @"spaces":@[@{@"id":@"a", @"name":@"Home"}, @{@"id":@"b", @"name":@"Work"}]}
        options:0 error:NULL];
    api->snapshot(1, data.bytes, (uint32_t)data.length);
    tick();
    assert(packets && find(v.accessibilityChildren, @"Open in Home"));
    shortcut(w, v);
    assert(keys == 1);
    NSEvent *down = press(v, NSMakePoint(300, 20));
    assert(w.drag == down);
    w.drag = nil;
    id choose = find(v.accessibilityChildren, @"Choose Space");
    assert(choose);
    NSRect button = [v convertRect:[w convertRectFromScreen:[choose accessibilityFrame]] fromView:nil];
    press(v, NSMakePoint(NSMidX(button), NSMidY(button)));
    tick();
    assert(!w.drag && opens == 1);
    box.frame = w.contentView.bounds;
    assert(api->resize(1, 860, 320, 2));
    tick();
    assert(find(v.accessibilityChildren, @"Open in Work"));
    NSEvent *esc = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0
        timestamp:0 windowNumber:w.windowNumber context:nil characters:@"\033"
        charactersIgnoringModifiers:@"\033" isARepeat:NO keyCode:53];
    [v keyDown:esc];
    for (int i = 0; !dismisses && i < 60; ++i) {
      [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
      tick();
    }
    assert(dismisses == 1 && !closes && !w.drag);
    assert(api->resize(1, 860, 41, 2));
    tick();
    [v keyDown:esc];
    tick();
    assert(closes == 1 && keys == 1);
    api->detach(1);
    assert(!api->view(1));
    puts("REMOTE_HOST_OK Little Zan drag, dropdown resize, focus, Cmd+O and Escape");
  }
}
