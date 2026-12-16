#import <AppKit/AppKit.h>
#include <assert.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include "zan_sidebar_api.h"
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

static const ZanSidebarApi *api;
static NSTask *task;
static NSPipe *requests, *answers;
static NSData *packet;
static ZanSidebarLease lease;
static iv_base base;
static iv_frame frame;
static float instances[IV_MAX_INSTANCES * IV_INSTANCE_FLOATS];
static unsigned wakes, images, glyphs;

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
static int enqueue(void *ctx, ZanSidebarLease key, void *bytes, uint32_t flags) {
  assert(!packet);
  lease = key;
  NSData *src = (__bridge NSData *)bytes;
  packet = [NSData dataWithBytes:src.bytes length:src.length];
  if (key.epoch != base.epoch) assert(flags == 3);
  return 1;
}

static NSData *draw(const char *why) {
  api->invalidate(1);
  assert(wakes);
  assert(api->tick(NSProcessInfo.processInfo.systemUptime * 1000));
  assert(packet);
  if (base.epoch != lease.epoch)
    base = (iv_base){lease.epoch, lease.generation, 0, lease.surface};
  frame.struct_size = sizeof(frame);
  assert(iv_wire_decode(packet.bytes, packet.length, &base, &frame, instances,
                        sizeof(instances) / sizeof(float)) == IV_OK);
  assert(frame.width == 240 && frame.height == 640 && frame.instance_count);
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
  [out writeData:[NSData dataWithBytes:&size length:sizeof(size)]];
  [out writeData:packet];
  NSData *digest = [answers.fileHandleForReading readDataOfLength:32];
  assert(digest.length == 32);
  printf("%s epoch=%llu generation=%llu flags=%u instances=%u glyphs=%u images=%u sha256=",
         why, lease.epoch, lease.generation, frame.flags, frame.instance_count, glyphs, images);
  for (int i=0; i<32; ++i) printf("%02x", ((const uint8_t *)digest.bytes)[i]);
  puts("");
  api->retire(lease, 0);
  packet = nil;
  return digest;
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

int main(int argc, char **argv) {
  @autoreleasepool {
    setbuf(stdout, NULL);
    assert(argc == 4);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(lib);
    const ZanSidebarApi *(*get)(void) = dlsym(lib, "zan_sidebar_v1");
    assert(get);
    api = get();
    assert(api->start(NULL, wake, enqueue, 1));
    ZanInvarHostVtable host = {.struct_size = sizeof(host)};
    assert(api->attach("sidebar", 7, 0, &host, NULL) == 1);
    NSView *box = (__bridge NSView *)api->view(1);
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
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.4]];
    NSData *scroll = draw("scroll");
    assert(![scroll isEqual:icon]);
    graphics();
    assert(task.isRunning && kill(task.processIdentifier, SIGKILL)==0);
    [task waitUntilExit];
    assert(task.terminationStatus == SIGKILL);
    assert(api->restart(2));
    api->retire(lease, 1);
    launch(argv[2], argv[3]);
    NSData *replay = draw("replay");
    assert([scroll isEqual:replay] && glyphs && images);
    [requests.fileHandleForWriting closeFile];
    [task waitUntilExit];
    assert(task.terminationStatus == 0);
    api->detach(1);
    graphics();
  }
}
