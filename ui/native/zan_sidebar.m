#import <AppKit/AppKit.h>
#include "zan_sidebar_api.h"
#include "iv_remote.h"

#define ZAN_REMOTE
#include "../packages/zan_shell/src/zan_invar_bridge.c"

@interface ZanSidebarBox : NSView
@property int surface;
@end
@implementation ZanSidebarBox
- (NSView *)hitTest:(NSPoint)p {
  NSView *hit = [super hitTest:p];
  return hit == self ? nil : hit;
}
- (void)viewDidChangeBackingProperties {
  [super viewDidChangeBackingProperties];
  if (_surface) iv_remote_invalidate(_surface);
}
- (void)viewDidUnhide {
  [super viewDidUnhide];
  if (_surface) iv_remote_invalidate(_surface);
}
@end

static ZanSidebarBox *boxes[ZAN_MAX_SURFACES];
static ZanSidebarBox *parent;
static ZanSidebarPacket submit;

void *zan_sidebar_parent(void) { return (__bridge void *)parent; }

static int packet(void *ctx, const iv_gpu_lease *l, const uint8_t *data, size_t size) {
  ZanSidebarLease key = {l->epoch, l->generation, l->serial, l->surface, l->slot};
  if (size < 24 || size > IV_MAX_BYTES) return 0;
  uint32_t flags;
  memcpy(&flags, data + 20, sizeof(flags));
  NSData *bytes = [NSData dataWithBytesNoCopy:(void *)data length:size freeWhenDone:NO];
  return submit(ctx, key, (__bridge void *)bytes, CFSwapInt32LittleToHost(flags));
}

static int start(void *ctx, void (*wake)(void *), ZanSidebarPacket send, uint64_t epoch) {
  iv_remote_sink sink = {sizeof(sink), IV_WIRE_V1, ctx, wake, packet, NULL};
  if (!send || iv_remote_configure(&sink, epoch) != IV_OK) return 0;
  submit = send;
  return zan_invar_init(ZAN_INVAR_ABI_VERSION);
}

static int attach(const char *kind, uint32_t len, int clear,
                  const ZanInvarHostVtable *table, void *ctx) {
  if (!kind || len != 7 || memcmp(kind, "sidebar", 7) || parent) return -1;
  parent = [[ZanSidebarBox alloc] initWithFrame:NSMakeRect(0, 0, 1, 1)];
  int sid = zan_invar_attach(kind, len, clear, table, ctx);
  if (sid > 0) {
    boxes[sid] = parent;
    parent.surface = sid;
  }
  parent = nil;
  return sid;
}

static void *view(int sid) {
  return sid > 0 && sid < ZAN_MAX_SURFACES ? (__bridge void *)boxes[sid] : NULL;
}

static void detach(int sid) {
  if (!view(sid)) return;
  boxes[sid].surface = 0;
  zan_invar_detach(sid);
  boxes[sid] = nil;
}

static int resize(int sid, double w, double h, double scale) {
  return iv_remote_resize(sid, w, h, scale) == IV_OK;
}
static int tick(double now) { return iv_remote_tick(now) == IV_OK; }
static int restart(uint64_t epoch) { return iv_remote_restart(epoch) == IV_OK; }
static void retire(ZanSidebarLease k, int canceled) {
  iv_gpu_lease l = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  iv_remote_retire(&l, canceled ? IV_CANCELED : IV_RELEASED);
}

__attribute__((visibility("default"))) const ZanSidebarApi *zan_sidebar_v1(void) {
  static const ZanSidebarApi api = {
    start, attach, view, zan_invar_push_snapshot, zan_invar_invoke_reply,
    zan_invar_set_insets, zan_invar_put_site_icon, detach, resize, tick, restart,
    iv_remote_invalidate, retire
  };
  return &api;
}

void *mb_embed_view(int32_t sid) { return iv_remote_view(sid); }
