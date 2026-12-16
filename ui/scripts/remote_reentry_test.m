#import <AppKit/AppKit.h>
#include <assert.h>
#include <dlfcn.h>
#include "zan_remote_api.h"

static const ZanRemoteApi *api;
static ZanRemoteLease leases[32];
static int toggles, closes, toolbar, recycled;
static uint64_t last_request;
static BOOL replace;

static void wake(void *ctx) {}
static int enqueue(void *ctx, ZanRemoteLease key, void *data, uint32_t flags) {
  assert(key.surface < 32 && !leases[key.surface].serial);
  leases[key.surface] = key;
  return 1;
}

static void step(double ms) {
  assert(api->tick(ms));
  for (int i = 1; i < 32; ++i) {
    if (leases[i].serial) api->retire(leases[i], 0);
    leases[i] = (ZanRemoteLease){0};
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

static void invoke(void *ctx, uint64_t req, const char *method, uint32_t n,
                   const char *params, uint32_t len) {
  assert(ctx == &toggles && req > last_request);
  last_request = req;
  NSString *name = [[NSString alloc] initWithBytes:method length:n encoding:NSUTF8StringEncoding];
  if ([name isEqual:@"overlayClose"]) {
    assert(toggles == 1 && !replace);
    ++closes;
    return;
  }
  if (![name isEqual:@"setTopToolbarVisible"]) return;
  NSDictionary *args = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:params length:len]
                                                       options:0 error:NULL];
  assert([args[@"visible"] boolValue]);
  ++toggles;
  const ZanInvarHostVtable host = {.struct_size = sizeof(host), .invoke_json = invoke};
  toolbar = api->attach_ex("top_toolbar", 11, 1, 0, &host, &toggles);
  int resized = api->resize_region(1, 1440, 840, 2, (ZanRemoteRegion){312, 72, 816, 704});
  printf("Settings AXPress toolbar=%d resized=%d replace=%d\n", toolbar, resized, replace);
  assert(toolbar == 2 && resized && api->resize(toolbar, 1440, 40, 2));
  if (replace) {
    api->detach(1);
    recycled = api->attach("overlay", 7, 1, &host, &recycled);
    assert(recycled == 1);
  }
}

int main(int argc, char **argv) {
  @autoreleasepool {
    setbuf(stdout, NULL);
    assert(argc == 2);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(lib);
    const ZanRemoteApi *(*get)(void) = dlsym(lib, "zan_remote_v1");
    assert(get);
    api = get();
    assert(api->start(NULL, wake, enqueue, 1, ZAN_REMOTE_OVERLAY | ZAN_REMOTE_TOP_TOOLBAR));
    const ZanInvarHostVtable host = {.struct_size = sizeof(host), .invoke_json = invoke};
    double ms = NSProcessInfo.processInfo.systemUptime * 1000;
    for (int round = 0; round < 2; ++round) {
      replace = round;
      assert(api->attach("overlay", 7, 1, &host, &toggles) == 1);
      NSView *box = (__bridge NSView *)api->view(1);
      box.frame = NSMakeRect(0, 0, 1440, 840);
      assert(api->resize(1, 1440, 840, 2));
      NSView *view = box.subviews.lastObject;
      (void)view.accessibilityChildren;
      NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"windowId":@"A",
        @"activeProfileId":@"Default", @"topToolbarVisible":@NO,
        @"overlay":@{@"open":@YES, @"intent":@"settings", @"seq":@1}} options:0 error:nil];
      api->snapshot(1, data.bytes, (uint32_t)data.length);
      step(ms += 400);
      step(ms += 400);
      id toggle = find(view.accessibilityChildren, @"Top Address Toolbar: Hidden");
      id close = find(view.accessibilityChildren, @"Close Settings");
      assert(toggle && close);
      assert([toggle accessibilityPerformPress] && [close accessibilityPerformPress]);
      assert(toggles == round);
      step(ms += 400);
      assert(toggles == round + 1 && closes == 1 && recycled == round);
      api->detach(toolbar);
      api->detach(1);
    }
    puts("REMOTE_REENTRY_OK Settings AXPress, toolbar attach, resize, FIFO and recycled ID");
  }
}
