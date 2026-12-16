#import <AppKit/AppKit.h>
#include "zan_remote_api.h"
#include "iv_remote.h"

#define ZAN_REMOTE
#include "../packages/zan_shell/src/zan_invar_bridge.c"

@interface ZanRemoteBox : NSView
@property int surface;
@property NSSize layout;
@property double scale;
@property ZanRemoteRegion region;
@end
@implementation ZanRemoteBox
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

static ZanRemoteBox *boxes[ZAN_MAX_SURFACES];
static ZanRemoteBox *parent;
static ZanRemotePacket submit;
static uint32_t allowed;

// Keep the shader's 16-pixel screen phase through movement and scaling.
// The shadow reaches three sigma plus its fall and the opening lift.
void zan_remote_card(int wid, double x, double y, double w, double h, int alpha, int halo) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES) return;
  ZanRemoteBox *box = boxes[wid];
  box.region = (ZanRemoteRegion){0};
  if (!(w > 0 && h > 0) || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return;
  if (box.scale != 1 && box.scale != 2) return;
  double step = 16 / box.scale;
  double margin = halo ? 48 : 38;
  double left = fmax(0, floor((x - margin) / step) * step);
  double top = fmax(0, floor((y - margin + 6) / step) * step);
  double right = fmin(box.layout.width, ceil((x + w + margin) / step) * step);
  double bottom = fmin(box.layout.height, ceil((y + h + margin + (halo ? 14 : 6)) / step) * step);
  if (right > left && bottom > top)
    box.region = (ZanRemoteRegion){left, top, right - left, bottom - top, alpha};
}

void *zan_remote_parent(void) { return (__bridge void *)parent; }

static int packet(void *ctx, const iv_gpu_lease *l, const uint8_t *data, size_t size) {
  ZanRemoteLease key = {l->epoch, l->generation, l->serial, l->surface, l->slot};
  if (size < 24 || size > IV_MAX_BYTES) return 0;
  uint32_t flags;
  memcpy(&flags, data + 20, sizeof(flags));
  NSData *bytes = [NSData dataWithBytesNoCopy:(void *)data length:size freeWhenDone:NO];
  return submit(ctx, key, (__bridge void *)bytes, CFSwapInt32LittleToHost(flags));
}

static int start(void *ctx, void (*wake)(void *), ZanRemotePacket send, uint64_t epoch, uint32_t kinds) {
  iv_remote_sink sink = {sizeof(sink), IV_WIRE_V1, ctx, wake, packet, NULL};
  if (!kinds || !send || iv_remote_configure(&sink, epoch) != IV_OK) return 0;
  submit = send;
  allowed = kinds;
  return zan_invar_init(ZAN_INVAR_ABI_VERSION) > 0 ? ZAN_REMOTE_WITH_RECEIPTS : 0;
}

static int permits(const char *kind, uint32_t len) {
  if (!kind || !len) return 0;
  for (size_t i = 0; i < sizeof(kZanRemoteKinds) / sizeof(*kZanRemoteKinds); ++i) {
    const char *name = kZanRemoteKinds[i].name;
    if ((allowed & kZanRemoteKinds[i].bit) && strlen(name) == len && !memcmp(kind, name, len))
      return 1;
  }
  return 0;
}

static int attach_ex(const char *kind, uint32_t len, int clear, int flags,
                     const ZanInvarHostVtable *table, void *ctx) {
  if (parent || !permits(kind, len) ||
      (flags & ~(ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH))) return -1;
  parent = [[ZanRemoteBox alloc] initWithFrame:NSMakeRect(0, 0, 1, 1)];
  int sid = zan_invar_attach_ex(kind, len, clear, flags, table, ctx);
  if (sid > 0) {
    if (table && table->on_unhandled_key)
      iv_remote_set_unhandled_key(sid, zan_bridge_on_invar_unhandled_key);
    boxes[sid] = parent;
    parent.surface = sid;
  }
  parent = nil;
  return sid;
}

static int attach(const char *kind, uint32_t len, int clear,
                  const ZanInvarHostVtable *table, void *ctx) {
  return attach_ex(kind, len, clear, 0, table, ctx);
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

static ZanRemoteRegion region(int sid) {
  ZanRemoteBox *box = (__bridge ZanRemoteBox *)view(sid);
  return box ? box.region : (ZanRemoteRegion){0};
}

static int resize_region(int sid, double w, double h, double scale, ZanRemoteRegion r) {
  ZanRemoteBox *box = (__bridge ZanRemoteBox *)view(sid);
  if (!box) return 0;
  iv_bounds target = {.x = r.x, .y = r.y, .width = r.width, .height = r.height, .scale = scale};
  if (iv_remote_resize_with_target(sid, w, h, scale, r.width ? &target : NULL) != IV_OK) return 0;
  box.layout = NSMakeSize(w, h);
  box.scale = scale;
  return 1;
}

static int resize(int sid, double w, double h, double scale) {
  return resize_region(sid, w, h, scale, (ZanRemoteRegion){0});
}
static int tick(double now) { return iv_remote_tick(now) == IV_OK; }
static int restart(uint64_t epoch) { return iv_remote_restart(epoch) == IV_OK; }
static void retire(ZanRemoteLease k, int canceled) {
  iv_gpu_lease l = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  iv_remote_retire(&l, canceled ? IV_CANCELED : IV_RELEASED);
}

static uint64_t presented(ZanRemoteLease k) {
  iv_gpu_lease l = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  iv_remote_presented(&l);
  return iv_remote_take(k.surface);
}

__attribute__((visibility("default"))) const ZanRemoteApi *zan_remote_v1(void) {
  static const ZanRemoteApi api = {
    start, attach, attach_ex, view, zan_invar_push_snapshot, zan_invar_invoke_reply,
    zan_invar_set_insets, zan_invar_put_site_icon, detach, resize, tick, restart,
    iv_remote_invalidate, retire, region, resize_region,
    iv_remote_request, iv_remote_cancel, presented
  };
  return &api;
}

void *mb_embed_view(int32_t sid) { return iv_remote_view(sid); }
