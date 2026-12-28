#import <AppKit/AppKit.h>
#include <assert.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include "zan_remote_api.h"
#include "zan_invar_clip_mac.h"
#include "iv_gpu.h"

@interface TestWheel : NSEvent
@end
@implementation TestWheel
- (NSEventType)type { return NSEventTypeScrollWheel; }
- (NSPoint)locationInWindow { return NSMakePoint(80, 320); }
- (NSTimeInterval)timestamp { return NSProcessInfo.processInfo.systemUptime; }
- (NSEventModifierFlags)modifierFlags { return 0; }
- (BOOL)hasPreciseScrollingDeltas { return YES; }
- (NSEventPhase)momentumPhase { return NSEventPhaseNone; }
- (NSEventPhase)phase { return NSEventPhaseBegan; }
- (CGFloat)scrollingDeltaX { return 0; }
- (CGFloat)scrollingDeltaY { return -180; }
@end

static const ZanRemoteApi *api;
static NSTask *task;
static NSPipe *requests, *answers;
static NSData *packet;
static ZanRemoteLease lease;
static iv_base base;
static iv_frame frame;
static float instances[IV_MAX_INSTANCES * IV_INSTANCE_FLOATS];
static unsigned wakes, images, glyphs;
static int many, overlay, closed, reject_packet;
static unsigned counts[3];
static ZanRemoteLease seen[3][16];

static void graphics(void) {
  task_vm_info_data_t info = {};
  mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
  assert(task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &n) == KERN_SUCCESS);
  assert(n >= TASK_VM_INFO_REV3_COUNT);
  printf("ledger_tag_graphics_footprint=%lld B\n", (long long)info.ledger_tag_graphics_footprint);
  assert(!info.ledger_tag_graphics_footprint);
}

static void launch(const char *exe, const char *lib) {
  task = [NSTask new];
  task.executableURL = [NSURL fileURLWithPath:@(exe)];
  task.arguments = @[@(lib)];
  task.standardInput = requests = [NSPipe pipe];
  task.standardOutput = answers = [NSPipe pipe];
  assert([task launchAndReturnError:nil]);
  printf("GPU pid=%d\n", task.processIdentifier);
}
static void wake(void *ctx) { ++wakes; }
static int enqueue(void *ctx, ZanRemoteLease key, void *bytes, uint32_t flags) {
  if (reject_packet) return 0;
  if (many) {
    assert(key.surface == 1 || key.surface == 2);
    unsigned id = key.surface;
    assert(counts[id] < 16);
    if (!counts[id]) assert(flags == 3 && key.serial == 1);
    seen[id][counts[id]++] = key;
    return 1;
  }
  assert(!packet);
  lease = key;
  NSData *src = (__bridge NSData *)bytes;
  packet = [NSData dataWithBytes:src.bytes length:src.length];
  if (key.epoch != base.epoch) assert(flags == 3);
  return 1;
}

static NSData *drawSizeAt(const char *why, unsigned width, unsigned height, double ms) {
  api->invalidate(1);
  assert(wakes);
  assert(api->tick(ms));
  assert(packet);
  if (base.epoch != lease.epoch || base.generation != lease.generation)
    base = (iv_base){lease.epoch, lease.generation, 0, lease.surface};
  frame.struct_size = sizeof(frame);
  assert(iv_wire_decode(packet.bytes, packet.length, &base, &frame, instances,
                        sizeof(instances) / sizeof(float)) == IV_OK);
  assert(frame.width == width && frame.height == height && frame.instance_count);
  if (!base.serial) assert(frame.flags == 3);
  base.serial = frame.serial;
  base.atlas_generation = frame.atlas_generation;
  images = glyphs = 0;
  for (unsigned i = 0; i < frame.update_count; ++i) {
    if (frame.updates[i].id >= IV_ATLAS_MASK) ++glyphs;
    else if (frame.updates[i].format != IV_DROP) ++images;
  }
  uint32_t size = (uint32_t)packet.length;
  NSFileHandle *out = requests.fileHandleForWriting;
  [out writeData:[NSData dataWithBytes:&lease length:sizeof(lease)]];
  uint32_t dimensions[] = {width, height};
  [out writeData:[NSData dataWithBytes:dimensions length:sizeof(dimensions)]];
  [out writeData:[NSData dataWithBytes:&size length:sizeof(size)]];
  [out writeData:packet];
  NSData *digest = [answers.fileHandleForReading readDataOfLength:32];
  if (digest.length != 32) {
    for (int i = 0; i < 20 && task.running; ++i)
      [NSThread sleepForTimeInterval:0.01];
    BOOL running = task.running;
    if (running) {
      fprintf(stderr,
              "remote_host_test: short digest why=%s epoch=%llu generation=%llu surface=%u "
              "serial=%llu slot=%u size=%ux%u digest.length=%zu gpu.pid=%d gpu.running=1\n",
              why, (unsigned long long)lease.epoch, (unsigned long long)lease.generation,
              lease.surface, (unsigned long long)lease.serial, lease.slot, width, height,
              (size_t)digest.length, task.processIdentifier);
    } else {
      fprintf(stderr,
              "remote_host_test: short digest why=%s epoch=%llu generation=%llu surface=%u "
              "serial=%llu slot=%u size=%ux%u digest.length=%zu gpu.pid=%d gpu.running=0 "
              "terminationReason=%ld terminationStatus=%d\n",
              why, (unsigned long long)lease.epoch, (unsigned long long)lease.generation,
              lease.surface, (unsigned long long)lease.serial, lease.slot, width, height,
              (size_t)digest.length, task.processIdentifier,
              (long)task.terminationReason, task.terminationStatus);
    }
    fflush(stderr);
    abort();
  }
  printf("%s epoch=%llu generation=%llu flags=%u instances=%u glyphs=%u images=%u sha256=",
         why, lease.epoch, lease.generation, frame.flags, frame.instance_count, glyphs, images);
  for (int i=0; i<32; ++i) printf("%02x", ((const uint8_t *)digest.bytes)[i]);
  puts("");
  api->retire(lease, 0);
  packet = nil;
  return digest;
}

static NSData *drawSize(const char *why, unsigned width, unsigned height) {
  return drawSizeAt(why, width, height, NSProcessInfo.processInfo.systemUptime * 1000);
}

static NSData *draw_at(const char *why, double ms) {
  return drawSizeAt(why, overlay ? 960 : 240, overlay ? 720 : 640, ms);
}

static NSData *draw(const char *why) {
  return draw_at(why, NSProcessInfo.processInfo.systemUptime * 1000);
}

static void push(NSString *title) {
  NSMutableArray *tabs = [NSMutableArray array];
  for (int i=1; i<=60; i++)
    [tabs addObject:@{@"id": @(i), @"title": [NSString stringWithFormat:@"%@ %d", title, i],
                     @"url": @"https://alpha.test/"}];
  NSData *data = [NSJSONSerialization dataWithJSONObject:
      @{@"windowId":@"A", @"activeProfileId":@"Default", @"activeTabId":@1, @"tabs":tabs}
      options:0 error:nil];
  api->snapshot(1, data.bytes, (uint32_t)data.length);
}

static void multiple(const ZanInvarHostVtable *host) {
  many = 1;
  int flags = ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH;
  assert(api->attach("ntp", 3, 0, host, NULL) < 0);
  assert(api->attach("toast", 4, 1, host, NULL) < 0);
  assert(api->attach("toast", 6, 1, host, NULL) < 0);
  assert(api->attach(NULL, 7, 0, host, NULL) < 0);
  assert(api->attach_ex("toast", 5, 1, 8, host, NULL) < 0);
  assert(api->attach_ex("toast", 5, 1, flags, host, NULL) == 2);
  NSView *box = (__bridge NSView *)api->view(2);
  box.frame = NSMakeRect(0, 0, 300, 72);
  assert(api->resize(2, 300, 72, 2));
  assert(![box hitTest:NSMakePoint(4, 4)]);
  assert(!box.subviews.lastObject.acceptsFirstResponder);
  const char data[] = "{\"toastOnly\":true,\"toast\":{\"message\":\"Saved\",\"pad\":8}}";
  api->snapshot(2, data, sizeof(data) - 1);
  assert(api->restart(3));
  for (unsigned i = 0; i < 5; ++i) {
    api->invalidate(1);
    api->invalidate(2);
    assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
    assert(counts[1] == i + 1 && counts[2] == (i < 3 ? i + 1 : 3));
    api->retire(seen[1][i], 0);
  }
  ZanRemoteLease stale = seen[2][0];
  // All three images are still held by the consumer. Resize replaces the
  // entire generation. A late return cannot free its successor's slot.
  for (unsigned round = 0; round < 6; ++round) {
    assert(api->resize(2, 320 + round, 72, 1));
    counts[2] = 0;
    for (unsigned i = 0; i < 4; ++i) {
      api->invalidate(2);
      assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
      if (!i) {
        assert(seen[2][0].generation > stale.generation);
        assert(seen[2][0].serial == 1 && seen[2][0].slot == stale.slot);
        api->retire(stale, 0);
      }
      assert(counts[2] == (i < 3 ? i + 1 : 3));
    }
    stale = seen[2][0];
  }
  puts("REMOTE_RESIZE_OK six generations with three unreleased images each");
  api->detach(2);
  assert(api->attach("toast", 5, 1, host, NULL) == 2);
  assert(api->resize(2, 300, 72, 1));
  api->snapshot(2, data, sizeof(data) - 1);
  counts[2] = 0;
  for (unsigned i = 0; i < 4; ++i) {
    api->invalidate(2);
    assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
    if (!i) {
      assert(seen[2][0].generation > stale.generation);
      api->retire(stale, 1);
    }
  }
  assert(counts[2] == 3);
  api->detach(2);
  for (int id = 2; id <= 31; ++id)
    assert(api->attach("toast", 5, 1, host, NULL) == id);
  assert(api->attach("toast", 5, 1, host, NULL) < 0);
  api->detach(19);
  assert(api->attach("toast", 5, 1, host, NULL) == 19);
  for (int id = 31; id >= 2; --id) api->detach(id);
  puts("REMOTE_HOST_OK sidebar+toast, blocked peer, stale lease, capacity and reuse");
}

static void invoke(void *ctx, uint64_t req, const char *method, uint32_t len,
                   const char *params, uint32_t size) {
  if (len == 12 && !memcmp(method, "overlayClose", 12)) ++closed;
}

static void show(NSString *intent, unsigned seq, BOOL delta) {
  NSMutableDictionary *data = [@{@"overlay":@{@"open":@YES, @"seq":@(seq),
    @"intent":intent, @"scope":@"all", @"initialQuery":@""}} mutableCopy];
  if (delta) data[@"overlayOnly"] = @YES;
  else [data addEntriesFromDictionary:@{@"windowId":@"A", @"activeProfileId":@"Default",
       @"activeTabId":@11, @"tabs":@[@{@"id":@11, @"title":@"First", @"url":@"https://test.invalid"}]}];
  NSData *bytes = [NSJSONSerialization dataWithJSONObject:data options:0 error:nil];
  api->snapshot(1, bytes.bytes, (uint32_t)bytes.length);
}

static ZanRemoteRegion layout_frame(double ms, ZanRemoteRegion target) {
  api->invalidate(1);
  assert(api->tick(ms) && packet);
  if (base.generation != lease.generation)
    base = (iv_base){lease.epoch, lease.generation, 0, lease.surface};
  frame.struct_size = sizeof(frame);
  assert(iv_wire_decode(packet.bytes, packet.length, &base, &frame, instances,
                        sizeof(instances) / sizeof(float)) == IV_OK);
  if (!base.serial) assert(frame.flags == 3);
  assert(fabs(frame.origin_x * frame.scale - floor(target.x * (double)frame.scale)) < 0.001);
  assert(fabs(frame.origin_y * frame.scale - floor(target.y * (double)frame.scale)) < 0.001);
  assert(frame.width == ZanRemotePixelExtent(target.x, target.width, frame.scale));
  assert(frame.height == ZanRemotePixelExtent(target.y, target.height, frame.scale));
  base.serial = frame.serial;
  base.atlas_generation = frame.atlas_generation;
  packet = nil;
  api->retire(lease, 0);
  return api->region(1);
}

static void test_scales(void) {
  ZanInvarHostVtable host = {.struct_size = sizeof(host), .invoke_json = invoke};
  assert(api->attach("overlay", 7, 1, &host, NULL) == 1);
  NSView *box = (__bridge NSView *)api->view(1);
  double ms = NSProcessInfo.processInfo.systemUptime * 1000;
  show(@"settings", 1, NO);
  for (NSNumber *invalid in @[@0, @(-1), @(NAN), @(INFINITY), @(-INFINITY), @17]) {
    assert(!api->resize(1, 1440, 840, invalid.doubleValue));
  }
  for (NSNumber *factor in @[@1, @2, @3, @1.25, @1.5, @1.3, @1.08]) {
    double scale = factor.floatValue;
    int width = scale == 1.08f ? 1438 : 1440;
    box.frame = NSMakeRect(0, 0, width, 840);
    ZanRemoteRegion full = {0, 0, width, 840, 0};
    assert(api->resize(1, width, 840, scale));
    ZanRemoteRegion crop = layout_frame(ms += 400, full);
    assert(frame.scale == scale);
    assert(crop.width > 0 && crop.height > 0 && crop.shade);
    assert(crop.x >= 0 && crop.y >= 0 && crop.x + crop.width <= width && crop.y + crop.height <= 840);
    assert(crop.width < width && crop.height < 840);
    assert(fmod(floor(crop.x * scale), 16) == 0 && fmod(floor(crop.y * scale), 16) == 0);
    assert(api->resize_region(1, width, 840, scale, crop));
    ZanRemoteRegion next = layout_frame(ms += 400, crop);
    assert(next.x == crop.x && next.y == crop.y && next.width == crop.width && next.height == crop.height);
    printf("REMOTE_SCALE_OK %gx %d,%d %dx%d => %ux%u px\n", scale, crop.x, crop.y,
           crop.width, crop.height, frame.width, frame.height);
  }
  api->detach(1);
}

static void assert_shadows_contained(const char *label, ZanRemoteRegion r,
                                     double *out_max_sigma, double out_card[4]) {
  unsigned shadows = 0;
  double max_sigma = 0.0;
  double card[4] = {0, 0, 0, 0};
  for (unsigned i = 0; i < frame.instance_count; ++i) {
    const float *inst = instances + (size_t)i * IV_INSTANCE_FLOATS;
    if ((int)lroundf(inst[5]) != 2) continue;
    ++shadows;
    double ix = inst[0], iy = inst[1], iw = inst[2], ih = inst[3];
    double sigma = fabs((double)inst[7]);
    double grow = sigma * 3.0 + 2.0;
    double sx0 = fmax(0.0, ix - grow);
    double sy0 = fmax(0.0, iy - grow);
    double sx1 = fmin(1440.0, ix + iw + grow);
    double sy1 = fmin(840.0, iy + ih + grow);
    assert((double)r.x <= sx0 && (double)r.y <= sy0 &&
           (double)(r.x + r.width) >= sx1 && (double)(r.y + r.height) >= sy1);
    if (sigma > max_sigma) {
      max_sigma = sigma;
      double dy = inst[12] > 0.0f ? (double)inst[13] : 0.0;
      card[0] = ix;
      card[1] = iy - dy;
      card[2] = iw;
      card[3] = ih;
    }
  }
  assert(shadows > 0);
  printf("REMOTE_REGION_SHADOW %s region=(%d,%d %dx%d) shadows=%u max_sigma=%.2f\n",
         label, r.x, r.y, r.width, r.height, shadows, max_sigma);
  if (out_max_sigma) *out_max_sigma = max_sigma;
  if (out_card) memcpy(out_card, card, sizeof(card));
}

static void test_regions(NSView *box, double ms) {
  box.frame = NSMakeRect(0, 0, 1440, 840);
  ZanRemoteRegion full = {0, 0, 1440, 840, 0};
  assert(api->resize(1, 1440, 840, 2));
  ZanRemoteRegion r = layout_frame(ms, full);
  unsigned seq = 2;
  for (NSString *intent in @[@"settings", @"navigate", @"newTab", @"command"]) {
    if (seq > 2) {
      show(intent, seq, YES);
      r = layout_frame(ms += 400, full);
    }
    assert(r.x > 0 && r.y > 0 && r.width > 0 && r.height > 0);
    assert(r.x + r.width < 1440 && r.y + r.height < 840);
    assert(!((r.x | r.y | r.width | r.height) & 7));
    assert((seq == 2) == (r.shade != 0));
    double max_sigma = 0.0, card[4] = {0};
    assert_shadows_contained(intent.UTF8String, r, &max_sigma, card);
    if ([intent isEqualToString:@"navigate"] || [intent isEqualToString:@"newTab"]) {
      assert(max_sigma >= 31.9);
      assert(card[0] - (double)r.x >= 98.0);
      assert((double)(r.x + r.width) - (card[0] + card[2]) >= 98.0);
      assert(card[1] - (double)r.y >= 86.0);
      assert((double)(r.y + r.height) - (card[1] + card[3]) >= 110.0);
    }
    assert(api->resize_region(1, 1440, 840, 2, r));
    assert(NSEqualSizes(box.subviews.lastObject.frame.size, box.frame.size));
    ZanRemoteRegion next = layout_frame(ms += 400, r);
    assert(lease.serial == 1 && next.x == r.x && next.y == r.y);
    assert(next.width == r.width && next.height == r.height && next.shade == r.shade);
    assert(api->resize(1, 1440, 840, 2));
    ++seq;
  }
  const char anchored[] = "{\"overlayOnly\":true,\"overlay\":{\"open\":true,\"seq\":6,"
                          "\"intent\":\"navigate\",\"scope\":\"all\","
                          "\"anchor\":{\"x\":12,\"y\":62,\"w\":212,\"h\":32}}}";
  api->snapshot(1, anchored, sizeof(anchored) - 1);
  r = layout_frame(ms += 400, full);
  assert(r.x == 0 && r.width > 0 && r.width < 540 && !r.shade);
  assert_shadows_contained("anchored", r, NULL, NULL);
  assert(api->resize_region(1, 1440, 840, 2, r));
  assert(!layout_frame(ms + 400, r).shade);
  puts("REMOTE_REGION_OK full input, aligned 2x settings + search + newTab, anchored address, single shade");
}

static void test_overlay(const char *exe, const char *lib) {
  many = 0;
  overlay = 1;
  ZanInvarHostVtable host = {.struct_size = sizeof(host), .invoke_json = invoke};
  assert(api->attach("overlay", 7, 1, &host, NULL) == 1);
  NSView *box = (__bridge NSView *)api->view(1);
  box.frame = NSMakeRect(0, 0, 960, 720);
  assert(api->resize(1,960,720,1));
  NSView<NSTextInputClient> *v = (id)box.subviews.lastObject;
  assert(v.acceptsFirstResponder && v.trackingAreas.count && !v.isOpaque);
  launch(exe,lib);
  show(@"navigate",1,NO);
  NSData *first = draw("navigate");
  assert(frame.clear[3] == 0);
  NSRange replace = NSMakeRange(NSNotFound,0);
  [v setMarkedText:@"zhong" selectedRange:NSMakeRange(5,0) replacementRange:replace];
  assert(v.hasMarkedText);
  [v insertText:@"中文" replacementRange:replace];
  assert(!v.hasMarkedText);
  assert(![first isEqual:draw("ime")]);
  [v keyDown:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
      modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:0
      context:nil characters:@"\033" charactersIgnoringModifiers:@"\033"
      isARepeat:NO keyCode:53]];
  assert(closed == 1);
  const char hide[] = "{\"overlayOnly\":true,\"overlay\":{\"open\":false,\"seq\":1}}";
  api->snapshot(1,hide,sizeof(hide)-1);
  show(@"settings",2,YES);
  (void)v.accessibilityChildren;
  double opened = NSProcessInfo.processInfo.systemUptime * 1000;
  draw_at("settings-open", opened);
  // Compare the same animation and caret phase across GPU process startup.
  draw_at("settings-motion", opened + 400);
  double sample = opened + 800;
  NSData *settings = draw_at("settings-settle", sample);
  BOOL stable = NO;
  for (int i = 0; i < 8 && !stable; ++i) {
    sample += 16;
    NSData *next = draw_at("settings", sample);
    stable = [settings isEqual:next];
    settings = next;
  }
  assert(stable);
  assert(v.accessibilityChildren.count && ![first isEqual:settings]);
  [requests.fileHandleForWriting closeFile];
  [task waitUntilExit];
  assert(task.terminationStatus == 0 && api->restart(4));
  launch(exe,lib);
  NSData *replayed = draw_at("settings-replay", sample);
  assert([settings isEqual:replayed]);
  assert(frame.flags == 3 && lease.serial == 1 && v.accessibilityChildren.count);
  // The Settings card (16,108,668,624) plus shadow reaches both side edges.
  // The full-frame fallback must submit to Metal with the host's allocation.
  box.frame = NSMakeRect(0, 0, 700, 840);
  const float scale = 1.08f;
  assert(api->resize(1, 700, 840, scale));
  sample += 400;
  drawSizeAt("settings-edge", ZanRemotePixelExtent(0, 700, scale),
             ZanRemotePixelExtent(0, 840, scale), sample);
  assert(!api->region(1).width && frame.scale == scale);
  assert(frame.width == 757 && frame.height == 908);
  [requests.fileHandleForWriting closeFile];
  [task waitUntilExit];
  assert(task.terminationStatus == 0);
  test_regions(box, sample);
  api->detach(1);
}

static id findField(NSArray *children) {
  for (id child in children) {
    if ([[child accessibilityRole] isEqual:NSAccessibilityTextFieldRole]) return child;
    id field = findField([child accessibilityChildren]);
    if (field) return field;
  }
  return nil;
}

static void blank(NSString *profile, int tab) {
  NSData *snapshot = [NSJSONSerialization dataWithJSONObject:@{
    @"windowId":@"N", @"activeTabId":@(tab), @"activeUrl":@"about:blank",
    @"activeProfileId":profile, @"arcImportCardDismissed":@YES,
    @"tabs":@[@{@"id":@1, @"title":@"Alpha", @"url":@"https://ntp.test/"}]
  } options:0 error:nil];
  api->snapshot(1, snapshot.bytes, (uint32_t)snapshot.length);
}

static void ntp(const ZanInvarHostVtable *host, NSData *png) {
  (void)png;
  many = 0;
  assert(api->start(NULL, wake, enqueue, 5, ZAN_REMOTE_NTP));
  assert(api->attach("ntp", 3, 0, host, NULL) == 1);
  NSView *box = (__bridge NSView *)api->view(1);
  box.frame = NSMakeRect(0, 0, 900, 600);
  assert(api->resize(1, 900, 600, 1));
  NSView<NSTextInputClient> *v = (id)box.subviews.lastObject;
  assert(v.acceptsFirstResponder && [v becomeFirstResponder]);
  (void)v.accessibilityChildren;
  blank(@"A", 100);
  drawSize("ntp", 900, 600);
  // (the empty tab is its canvas alone, as Arc's: no field of its own, Cmd+T opens the overlay's palette over it)
  assert(!findField(v.accessibilityChildren) && frame.clear[3] == 1);
  blank(@"B", 100);
  drawSize("ntp-profile", 900, 600);
  blank(@"B", 101);
  ZanRemoteLease before = lease;
  assert(api->resize(1, 900, 600, 2));
  drawSize("ntp-retina", 1800, 1200);
  assert(frame.scale == 2 && lease.generation > before.generation);
  api->detach(1);
  assert(!api->view(1) && !v.accessibilityChildren.count);
  api->invalidate(1);
  assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000) && !packet);
  assert(api->attach("ntp", 3, 0, host, NULL) == 1);
  assert(api->resize(1, 720, 540, 1));
  blank(@"A", 100);
  api->retire(before, 1);
  drawSize("ntp-restore", 720, 540);
  assert(lease.generation > before.generation);
  api->detach(1);
  puts("REMOTE_NTP_OK canvas only (no field), profile, tab, DPI, detach and restore");
}

static void rail_invoke(void *ctx, uint64_t req, const char *m, uint32_t n,
                        const char *p, uint32_t len) {}

static ZanRemoteLease rail_frame(void) {
  api->invalidate(1);
  assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
  assert(packet && lease.surface == 1);
  if (base.generation != lease.generation)
    base = (iv_base){lease.epoch, lease.generation, 0, lease.surface};
  frame.struct_size = sizeof(frame);
  assert(iv_wire_decode(packet.bytes, packet.length, &base, &frame, instances,
                        sizeof(instances) / sizeof(float)) == IV_OK);
  assert(frame.width == 720 && frame.height == 41 && frame.instance_count);
  base.serial = frame.serial;
  base.atlas_generation = frame.atlas_generation;
  packet = nil;
  return lease;
}

static void rail_receipts(void) {
  many = 0;
  ZanInvarHostVtable host = {.struct_size = sizeof(host), .invoke_json = rail_invoke};
  int flags = ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH;
  assert(api->attach_ex("peek_rail", 9, 1, flags, &host, (void *)8) == 1);
  NSView *box = (__bridge NSView *)api->view(1);
  box.frame = NSMakeRect(0, 0, 720, 41);
  assert(api->resize(1, 720, 41, 1));
  const char state[] = "{\"peekRailOnly\":true,\"peekRail\":{\"mode\":\"header\",\"lease\":8,\"width\":720,\"barHeight\":41,\"host\":\"example.test\",\"close\":1}}";
  api->snapshot(1, state, sizeof(state) - 1);
  assert(![box hitTest:NSMakePoint(4, 4)]);
  ZanRemoteLease early = rail_frame();
  uint64_t first = api->request(1);
  assert(first && !api->presented(early));
  api->retire(early, 0);
  ZanRemoteLease a = rail_frame();
  assert(frame.ticket == first);
  api->cancel(1, first);
  assert(!api->presented(a));
  api->retire(a, 0);
  uint64_t second = api->request(1);
  ZanRemoteLease b = rail_frame();
  uint64_t third = api->request(1);
  assert(third && third != second && !api->presented(b));
  api->retire(b, 0);
  ZanRemoteLease c = rail_frame();
  assert(frame.ticket == third);
  assert(api->restart(c.epoch + 1));
  ZanRemoteLease d = rail_frame();
  assert(d.epoch == c.epoch + 1 && frame.ticket == third && frame.flags == 3);
  assert(!api->presented(c));
  api->retire(c, 1);
  assert(api->presented(d) == third && !api->presented(d));
  api->retire(d, 0);
  uint64_t fourth = api->request(1);
  ZanRemoteLease e = rail_frame();
  assert(fourth && frame.ticket == fourth);
  api->retire(e, 1);  // A canceled submission leaves the request for the next frame.
  assert(!api->presented(e));
  ZanRemoteLease f = rail_frame();
  assert(frame.ticket == fourth && api->presented(f) == fourth);
  api->retire(f, 0);
  uint64_t fifth = api->request(1);
  ZanRemoteLease g = rail_frame();
  assert(fifth && frame.ticket == fifth);
  api->retire(g, 0);  // Scanout feedback can arrive after the encoding slot is released.
  assert(api->presented(g) == fifth && !api->presented(g));
  uint64_t sixth = api->request(1);
  ZanRemoteLease h = rail_frame();
  assert(sixth && frame.ticket == sixth);
  api->retire(h, 0);
  api->detach(1);
  assert(!api->presented(h));
  puts("REMOTE_RAIL_OK click-through, cancel, replacement, replay, late and duplicate feedback");
}

static void cards(const ZanInvarHostVtable *host) {
  assert(api->start(NULL, wake, enqueue, 6, ZAN_REMOTE_TOAST | ZAN_REMOTE_DRAG_CARD));
  for (int i = 0; i < 3; ++i) {
    BOOL drag = i == 2, action = i == 1;
    const char *kind = drag ? "drag_card" : "toast";
    int flags = ZAN_INVAR_EMBED_NON_ACTIVATING |
                (action ? 0 : ZAN_INVAR_EMBED_CLICK_THROUGH);
    assert(api->attach_ex(kind, (uint32_t)strlen(kind), 1, flags, host, NULL) == 1);
    NSView *box = (__bridge NSView *)api->view(1);
    unsigned w = drag ? 246 : 300, h = drag ? 211 : 100;
    box.frame = NSMakeRect(0, 0, w, h);
    assert(api->resize(1, w, h, 1));
    NSView *v = box.subviews.lastObject;
    assert(v && !v.acceptsFirstResponder && ![v becomeFirstResponder]);
    assert([box hitTest:NSMakePoint(w / 2, h / 2)] == (action ? v : nil));
    NSMutableDictionary *toast = [@{@"message":@"Saved", @"pad":@28} mutableCopy];
    if (action) toast[@"actionKind"] = @"switch_tab";
    NSDictionary *root = drag ? @{@"dragCardOnly":@YES, @"dragCard":@{
        @"title":@"Alpha", @"url":@"https://alpha.test/", @"sideways":@NO}}
        : @{@"toastOnly":@YES, @"toast":toast};
    NSData *snapshot = [NSJSONSerialization dataWithJSONObject:root options:0 error:nil];
    api->snapshot(1, snapshot.bytes, (uint32_t)snapshot.length);
    drawSize(kind, w, h);
    assert(frame.clear[3] == 0);
    ZanRemoteLease start = lease;
    [box setFrameOrigin:NSMakePoint(120, 40)];
    drawSize("move", w, h);
    assert(lease.generation == start.generation && lease.serial > start.serial);
    assert(api->resize(1, w, h, 2));
    drawSize("move-retina", w * 2, h * 2);
    assert(frame.scale == 2 && lease.generation > start.generation);
    assert(!v.acceptsFirstResponder);
    api->detach(1);
    assert(!api->view(1));
    api->invalidate(1);
    assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000) && !packet);
  }
  puts("REMOTE_CARDS_OK click-through, action hit, no activation, movement, DPI and detach");
}

static void test_remote_diagnostics(NSString *arg) {
  // Reject one real packet, then keep all three slots. Advance the tick
  // clock past starvation without sleeping or waiting on a GPU.
  assert(api->resize(1, 240, 640, 1));
  push(@"Test");
  reject_packet = 1;
  assert(!api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
  reject_packet = 0;
  assert(!api->restart(1));
  assert(api->restart(2));
  many = 1;
  for (int i = 0; i < 3; ++i) {
    api->invalidate(1);
    assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
  }
  assert(counts[1] == 3);
  api->invalidate(1);
  double now = NSProcessInfo.processInfo.systemUptime * 1000;
  assert(api->tick(now + 150));
  assert(api->tick(now + 200));
  assert(counts[1] == 3);
  many = 0;
  NSString *root = [arg substringFromIndex:@"--user-data-dir=".length];
  NSString *dir = [root stringByAppendingString:@"/Diagnostics/v1"];
  NSMutableArray *kinds = [NSMutableArray array];
  for (int i = 0; i < 200; ++i) {
    [kinds removeAllObjects];
    for (NSString *name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil]) {
      if (![name hasPrefix:@"remote-"]) continue;
      NSString *log = [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:name]
                                               encoding:NSUTF8StringEncoding error:nil];
      for (NSString *row in [log componentsSeparatedByString:@"\n"]) {
        if (!row.length) continue;
        NSArray *e = [NSJSONSerialization JSONObjectWithData:[row dataUsingEncoding:NSUTF8StringEncoding]
                                                     options:0 error:nil];
        if (e.count != 5) continue;
        [kinds addObject:e[2]];
        if ([e[2] intValue] == 1)
          assert([e[1] intValue] == 1 && [e[3] intValue] == 3 && [e[4] longLongValue] >= 150000);
      }
    }
    if ([kinds containsObject:@1]) break;
    [NSThread sleepForTimeInterval:0.01];
  }
  assert([kinds containsObject:@1] && [kinds containsObject:@2] && [kinds containsObject:@5]);
  puts("REMOTE_R3_OK packet rejection, restart failure and slot starvation");
}

static void test_diagnostics(NSString *arg) {
  const ZanDiagApi *d = &api->diagnostics;
  assert(d->setup && d->event && d->mark && d->action && d->heartbeat && d->child);
  d->setup(NULL, 7);
  d->mark(4);
  assert(d->action() == 4);
  int64_t now = NSDate.date.timeIntervalSince1970 * 1000;
  ZanDiagEvent e = {.utc_ms = now, .sequence = 1, .duration_us = 500000,
                    .kind = 1, .phase = 2, .action = d->action()};
  d->heartbeat(&e, 1000, now - 501);
  e.kind = 2;
  d->child(&e);
  e.kind = 3;
  d->child(&e);
  NSString *root = [arg substringFromIndex:@"--user-data-dir=".length];
  NSString *file = [root stringByAppendingFormat:@"/Diagnostics/v1/engine-%lld.jsonl", now / 86400000 % 7];
  NSString *log = nil;
  for (int i = 0; i < 200; ++i) {
    log = [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:nil];
    if ([log containsString:@",500000,3,2,4,0]"]) break;
    [NSThread sleepForTimeInterval:0.01];
  }
  assert([log containsString:@",500000,1,2,4,0,1000,"]);
  assert([log containsString:@",500000,2,2,4,0]"]);
  assert([log containsString:@",500000,3,2,4,0]"]);
  graphics();
  puts("REMOTE_DIAGNOSTICS_OK action, UI heartbeat, GPU and renderer events");
}

static int unhandled_consume;
static unsigned unhandled_calls;
static uint32_t unhandled_key, unhandled_mods;

static int32_t on_unhandled_key_test(void *ctx, uint32_t key, uint32_t mods) {
  (void)ctx;
  ++unhandled_calls;
  unhandled_key = key;
  unhandled_mods = mods;
  return unhandled_consume && key == 6u && mods == 8u ? 1 : 0;
}

static void test_unhandled_key_consumption(void) {
  [NSApplication sharedApplication];
  NSWindow *window = [[NSWindow alloc]
      initWithContentRect:NSMakeRect(0, 0, 240, 640)
                styleMask:NSWindowStyleMaskBorderless
                  backing:NSBackingStoreBuffered
                    defer:YES];
  ZanInvarHostVtable host = {
      .struct_size = sizeof(host),
      .host_flags = ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES,
      .on_unhandled_key = on_unhandled_key_test};
  int sid = api->attach("sidebar", 7, 0, &host, NULL);
  assert(sid > 0);
  NSView *box = (__bridge NSView *)api->view(sid);
  box.frame = NSMakeRect(0, 0, 240, 640);
  window.contentView = box;
  NSView *v = box.subviews.lastObject;
  assert(v && [window makeFirstResponder:v]);
  NSEvent *cmdZ = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                   location:NSZeroPoint
                              modifierFlags:NSEventModifierFlagCommand
                                  timestamp:0
                               windowNumber:window.windowNumber
                                    context:nil
                                 characters:@"z"
                charactersIgnoringModifiers:@"z"
                                  isARepeat:NO
                                    keyCode:6];
  NSEvent *cmdW = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                   location:NSZeroPoint
                              modifierFlags:NSEventModifierFlagCommand
                                  timestamp:0
                               windowNumber:window.windowNumber
                                    context:nil
                                 characters:@"w"
                charactersIgnoringModifiers:@"w"
                                  isARepeat:NO
                                    keyCode:13];
  NSEvent *cmdComma = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                       location:NSZeroPoint
                                  modifierFlags:NSEventModifierFlagCommand
                                      timestamp:0
                                   windowNumber:window.windowNumber
                                        context:nil
                                     characters:@","
                    charactersIgnoringModifiers:@","
                                      isARepeat:NO
                                        keyCode:43];
  unhandled_calls = 0;
  unhandled_consume = 1;
  assert([v performKeyEquivalent:cmdZ] == YES);
  assert(unhandled_calls == 1 && unhandled_key == 6u && unhandled_mods == 8u);
  assert([v performKeyEquivalent:cmdW] == NO);
  assert(unhandled_calls == 2 && unhandled_key == 13u && unhandled_mods == 8u);
  unhandled_consume = 0;
  assert([v performKeyEquivalent:cmdZ] == NO);
  assert(unhandled_calls == 3 && unhandled_key == 6u && unhandled_mods == 8u);
  api->detach(sid);

  // Legacy host (host_flags == 0): simulates prebuilt older Chromium whose
  // `on_unhandled_key` has a `void` signature leaving non-zero garbage in w0.
  // The UI must use the legacy void path and NEVER swallow Cmd+, or Cmd+Z.
  ZanInvarHostVtable legacy_host = {.struct_size = sizeof(legacy_host),
                                    .host_flags = 0u,
                                    .on_unhandled_key = on_unhandled_key_test};
  int legacy_sid = api->attach("sidebar", 7, 0, &legacy_host, NULL);
  assert(legacy_sid > 0);
  NSView *legacy_box = (__bridge NSView *)api->view(legacy_sid);
  legacy_box.frame = NSMakeRect(0, 0, 240, 640);
  window.contentView = legacy_box;
  NSView *lv = legacy_box.subviews.lastObject;
  assert(lv && [window makeFirstResponder:lv]);
  unhandled_calls = 0;
  unhandled_consume = 1;
  assert([lv performKeyEquivalent:cmdZ] == NO);
  assert(unhandled_calls == 1 && unhandled_key == 6u && unhandled_mods == 8u);
  assert([lv performKeyEquivalent:cmdComma] == NO);
  assert(unhandled_calls == 2 && unhandled_key == 43u && unhandled_mods == 8u);
  api->detach(legacy_sid);
  puts("REMOTE_UNHANDLED_KEY_OK consumed->YES, pass-through->NO, legacy->NO");
}

static void test_set_paused(void) {
  many = 1;
  counts[1] = 0;
  counts[2] = 0;
  int paused_level = api->start(NULL, wake, enqueue, 10,
                                ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY |
                                    ZAN_REMOTE_DEVICE_REPORTS);
  assert(paused_level >= ZAN_REMOTE_WITH_SPACE_TIP &&
         paused_level == ZAN_REMOTE_WITH_WEBVIEW);
  assert(api->capabilities != NULL &&
         (api->capabilities() & ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL) != 0);
  assert(api->webview_api != NULL);
  const ZanWebViewApi *wv = api->webview_api();
  assert(wv != NULL && wv == api->webview_api());
  assert(wv->struct_size == sizeof(ZanWebViewApi) &&
         wv->abi_version == ZAN_WEBVIEW_API_V1);
  assert(wv->capabilities != NULL && (wv->capabilities() & IV_WEB_CAN_SHOW) != 0);
  assert(wv->store_open != NULL && wv->store_close != NULL &&
         wv->cookies_for_url != NULL && wv->cookies_set != NULL &&
         wv->cookies_delete != NULL && wv->create != NULL &&
         wv->destroy != NULL);
  assert(api->set_paused != NULL);
  ZanInvarHostVtable host = {.struct_size = sizeof(host)};
  assert(api->attach("sidebar", 7, 0, &host, NULL) == 1);
  assert(api->attach("overlay", 7, 1, &host, NULL) == 2);
  assert(api->resize(1, 240, 640, 1));
  assert(api->resize(2, 960, 720, 1));
  api->set_paused(2, 1);
  api->invalidate(1);
  api->invalidate(2);
  assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
  assert(counts[1] == 1 && counts[2] == 0);
  api->retire(seen[1][0], 0);
  unsigned wakes_before = wakes;
  api->set_paused(2, 0);
  assert(wakes > wakes_before);
  assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
  assert(counts[2] == 1);
  api->retire(seen[2][0], 0);
  api->detach(2);
  api->detach(1);
  many = 0;
  counts[1] = 0;
  counts[2] = 0;
  printf("REMOTE_PAUSED_OK level=%d, paused surface skipped, unpause wakes and ticks\n",
         paused_level);
}

int main(int argc, char **argv) {
  @autoreleasepool {
    setbuf(stdout, NULL);
    assert(argc == 3 || argc == 4);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(lib);
    const ZanRemoteApi *(*get)(void) = dlsym(lib, "zan_remote_v1");
    assert(get);
    api = get();
    assert(api->start(NULL, wake, enqueue, 1, ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_TOAST |
                      ZAN_REMOTE_OVERLAY | ZAN_REMOTE_PEEK_RAIL) == ZAN_REMOTE_WITH_SPLIT_HEADER);
    ZanInvarHostVtable host = {.struct_size = sizeof(host)};
    assert(api->attach("sidebar", 7, 0, &host, NULL) == 1);
    NSView *box = (__bridge NSView *)api->view(1);
    if (argc == 3) {
      test_remote_diagnostics(@(argv[2]));
      ZanApplyNativeClip(box, 12);
      assert(!box.wantsLayer && !box.layer);
      api->detach(1);
      test_scales();
      test_unhandled_key_consumption();
      test_set_paused();
      test_diagnostics(@(argv[2]));
      NSView *local = [NSView new];
      ZanApplyNativeClip(local, 12);
      assert(local.layer.cornerRadius == 12 && local.layer.masksToBounds);
      ZanApplyNativeClip(local, 0);
      assert(!local.layer.cornerRadius && !local.layer.masksToBounds);
      puts("REMOTE_CLIP_OK input box stays layerless, local clip applies and resets");
      return 0;
    }
    box.frame = NSMakeRect(0,0,240,640);
    assert(api->resize(1, 240, 640, 1));
    NSView<NSTextInputClient> *v = (id)box.subviews.lastObject;
    assert(v && !v.wantsLayer && !v.window && [v hitTest:NSMakePoint(40,140)] == v);
    assert(v.acceptsFirstResponder && v.trackingAreas.count);
    (void)v.accessibilityChildren;
    launch(argv[2], argv[3]);
    push(@"Test");
    NSData *first = draw("full");
    assert(glyphs && v.accessibilityChildren.count);
    graphics();
    push(@"窗口切换");
    NSData *text = draw("text");
    assert(![text isEqual:first] && glyphs && !(frame.flags & IV_FULL_RESOURCES));
    NSData *png = [[NSData alloc] initWithBase64EncodedString:
        @"iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAEUlEQVR4nGP4z8DwH4QZYAwAR8oH+WdZbrcAAAAASUVORK5CYII=" options:0];
    api->icon("alpha.test",10,"red",3,png.bytes,(uint32_t)png.length);
    NSData *icon = nil;
    for (int i=0; i<12; ++i) {
      [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
      icon = draw("icon");
      if (images) break;
    }
    assert(images && ![icon isEqual:text]);
    [v scrollWheel:[TestWheel new]];
    // Let Invar's overlay scrollbar hold+fade (900ms + 200ms, driven by host
    // wall clock in view_logic_at) reach rest before snapshotting across the
    // GPU process SIGKILL/restart.
    double settled_deadline = NSProcessInfo.processInfo.systemUptime + 1.25;
    while (NSProcessInfo.processInfo.systemUptime < settled_deadline) {
      double remain = settled_deadline - NSProcessInfo.processInfo.systemUptime;
      [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:remain]];
    }
    double scroll_sample = NSProcessInfo.processInfo.systemUptime * 1000;
    (void)draw_at("scroll-settle", scroll_sample);
    NSData *scroll = draw_at("scroll", scroll_sample);
    assert(![scroll isEqual:icon]);
    graphics();
    assert(task.isRunning && kill(task.processIdentifier, SIGKILL)==0);
    [task waitUntilExit];
    assert(task.terminationStatus == SIGKILL);
    assert(api->restart(2));
    api->retire(lease, 1);
    launch(argv[2], argv[3]);
    NSData *replay = draw_at("replay", scroll_sample);
    assert([scroll isEqual:replay] && glyphs && images);
    [requests.fileHandleForWriting closeFile];
    [task waitUntilExit];
    assert(task.terminationStatus == 0);
    multiple(&host);
    api->detach(1);
    test_overlay(argv[2],argv[3]);
    rail_receipts();
    launch(argv[2], argv[3]);
    ntp(&host, png);
    cards(&host);
    [requests.fileHandleForWriting closeFile];
    [task waitUntilExit];
    assert(task.terminationStatus == 0);
    graphics();
  }
}
