#import <AppKit/AppKit.h>
#include "iv_webview.h"
#include "zan_remote_api.h"
#include "iv_remote.h"

#define ZAN_REMOTE
#include "../packages/zan_shell/src/zan_invar_bridge.c"

@interface ZanMenuBackdropFrostView : NSVisualEffectView
@end
@implementation ZanMenuBackdropFrostView
- (NSView *)hitTest:(NSPoint)p {
  (void)p;
  return nil;
}
@end

// The material of a card open beside the window's own, or beside another such card.
@interface ZanSideBackdrop : NSObject
@property(nonatomic, strong) NSView *view;
@property NSRect place;
// What it is to become, till the frame drawn with it (its serial, 0 while none is) is handed over.
@property(nonatomic, copy) void (^change)(void);
@property uint64_t serial;
@end
@implementation ZanSideBackdrop
@end

@interface ZanRemoteBox : NSView
@property int surface;
@property NSSize layout;
@property double scale;
@property BOOL overlay;
@property BOOL clearBg;
@property int backdropAppearance;
@property double backdropOpacity;
@property(nonatomic, strong) NSView *backdropView;
// (by how many cards from the window's own)
@property(nonatomic, strong) NSMutableDictionary<NSNumber *, ZanSideBackdrop *> *sides;
@property NSRect backdropPlace;
@property ZanRemoteRegion region;
@property ZanRemoteRegion highWaterRegion;
- (void)removeBackdropView;
- (void)removeMainBackdropView;
- (void)placeBackdrop:(NSView *)v at:(NSRect)place;
@end
@implementation ZanRemoteBox
- (void)removeMainBackdropView {
  [_backdropView removeFromSuperview];
  _backdropView = nil;
}
- (void)removeBackdropView {
  [self removeMainBackdropView];
  for (ZanSideBackdrop *side in _sides.allValues) {
    [side.view removeFromSuperview];
    side.change = nil;
  }
  [_sides removeAllObjects];
}
// The places are told from the box's top left corner, once: they are worked out again as the box moves or grows
// (a menu whose window grows for the card beside it), or the material would keep to the bottom.
- (void)placeBackdrop:(NSView *)v at:(NSRect)place {
  NSView *content = self.window.contentView;
  if (!v || !content) return;
  if (!self.isFlipped) place.origin.y = self.bounds.size.height - NSMaxY(place);
  const NSRect frame = [self convertRect:place toView:content];
  if (!NSEqualRects(v.frame, frame)) v.frame = frame;
}
- (void)placeBackdrops {
  [self placeBackdrop:_backdropView at:_backdropPlace];
  for (ZanSideBackdrop *side in _sides.allValues) [self placeBackdrop:side.view at:side.place];
}
- (void)setFrameSize:(NSSize)size {
  [super setFrameSize:size];
  [self placeBackdrops];
}
- (void)setFrameOrigin:(NSPoint)origin {
  [super setFrameOrigin:origin];
  [self placeBackdrops];
}
- (NSView *)hitTest:(NSPoint)p {
  NSView *hit = [super hitTest:p];
  return hit == self ? nil : hit;
}
- (void)viewDidChangeBackingProperties {
  [super viewDidChangeBackingProperties];
  if (_surface) iv_remote_invalidate(_surface);
}
- (void)viewDidHide {
  [super viewDidHide];
  [self removeBackdropView];
}
- (void)viewWillMoveToWindow:(NSWindow *)newWindow {
  if (newWindow != self.window) [self removeBackdropView];
  [super viewWillMoveToWindow:newWindow];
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

// Keep the shader's 16-pixel phase at the near edge and choose crops that
// also fit older hosts allocating ceilf(size * scale).
static int card_axis(double lo, double hi, double limit, double scale, int *origin, int *size) {
  if (!(lo < limit && hi > 0 && limit <= 0x1p24) || !isfinite(hi)) return 0;
  lo = fmax(0, lo);
  hi = fmin(limit, hi);
  // Common scales have a short exact period in points (16 at 3x, 32 at 1.5x).
  for (int step = 1; step <= 64; step *= 2) {
    if (fmod(step * scale, 16) != 0) continue;
    *origin = floor(lo / step) * step;
    *size = fmin(limit, ceil(hi / step) * step) - *origin;
    return *size > 0;
  }
  // Other fractional scales may have no short integral period. Walk back
  // by whole shader tiles, bounded by Invar's maximum texture dimension.
  const double edge = ceil(hi);
  for (double px = floor(lo * scale / 16) * 16; px >= 0; px -= 16) {
    double start = ceil(px / scale);
    if (start > lo || floor(start * scale) != px) continue;
    // A float product may round down to an integer where Invar's double
    // product rounds up. One more point can recover that pixel.
    for (double end = edge; end <= limit && end <= edge + 1; ++end) {
      if (ZanRemotePixelExtent(start, end - start, scale) !=
          ceilf((float)(end - start) * (float)scale)) continue;
      *origin = start;
      *size = end - start;
      return *size > 0;
    }
  }
  return 0;
}

// The shadow reaches three sigma plus its fall and any opening lift on each side.
void zan_remote_card(int wid, double x, double y, double w, double h, int alpha,
                     double left, double top, double right, double bottom) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES) return;
  ZanRemoteBox *box = boxes[wid];
  if (!box) return;
  box.region = (ZanRemoteRegion){0};
  if (!(w > 0 && h > 0) || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) ||
      !isfinite(left) || !isfinite(top) || !isfinite(right) || !isfinite(bottom) ||
      left < 0 || top < 0 || right < 0 || bottom < 0) {
    box.highWaterRegion = (ZanRemoteRegion){0};
    return;
  }
  double scale = box.scale;
  if (!(scale > 0) || !isfinite(scale)) {
    box.highWaterRegion = (ZanRemoteRegion){0};
    return;
  }
  ZanRemoteRegion r = {.shade = alpha};
  if (!card_axis(x - left, x + w + right, box.layout.width, scale, &r.x, &r.width) ||
      !card_axis(y - top, y + h + bottom, box.layout.height, scale, &r.y, &r.height)) {
    box.highWaterRegion = (ZanRemoteRegion){0};
    return;
  }
  if (alpha != 0) {
    box.highWaterRegion = (ZanRemoteRegion){0};
  } else {
    ZanRemoteRegion prev = box.highWaterRegion;
    if (prev.width > 0 && prev.height > 0 && prev.shade == 0 &&
        r.x == prev.x && r.y == prev.y && r.width == prev.width &&
        r.height < prev.height &&
        (double)r.y + (double)prev.height <= box.layout.height) {
      r.height = prev.height;
    } else {
      box.highWaterRegion = r;
    }
  }
  box.region = r;
}

void *zan_remote_parent(void) { return (__bridge void *)parent; }

static void zan_apply_backdrop_appearance(NSView *v, int mode) {
  if (!v) return;
  if (mode == 0) {
    if (![v.appearance.name isEqualToString:NSAppearanceNameAqua])
      v.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
  } else if (mode == 1) {
    if (![v.appearance.name isEqualToString:NSAppearanceNameDarkAqua])
      v.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  } else if (v.appearance != nil) {
    v.appearance = nil;
  }
}

int zan_remote_set_backdrop_appearance(int wid, int mode) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || mode < -1 || mode > 1) return 0;
  ZanRemoteBox *box = boxes[wid];
  if (!box) return 0;
  box.backdropAppearance = mode;
  zan_apply_backdrop_appearance(box.backdropView, mode);
  for (ZanSideBackdrop *side in box.sides.allValues) zan_apply_backdrop_appearance(side.view, mode);
  return 1;
}

// How much of the glass shows (0..1), that laid later too: 1 till told.
int zan_remote_set_backdrop_opacity(int wid, double opacity) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || !isfinite(opacity)) return 0;
  ZanRemoteBox *box = boxes[wid];
  if (!box) return 0;
  box.backdropOpacity = fmin(1.0, fmax(0.0, opacity));
  box.backdropView.alphaValue = box.backdropOpacity;
  for (ZanSideBackdrop *side in box.sides.allValues) side.view.alphaValue = box.backdropOpacity;
  return 1;
}

// (`n`: 0 the window's own, else which of `sides`, there already)
static void zan_lay_backdrop(ZanRemoteBox *box, int n, NSRect place, CGFloat r) {
  NSView *content = box.window.contentView;
  if (!content) return;
  Class systemGlass = NSClassFromString(@"NSGlassEffectView");
  ZanSideBackdrop *side = n ? box.sides[@(n)] : nil;
  NSView *v = n ? side.view : box.backdropView;
  if (!v) {
    if (systemGlass) {
      v = [[systemGlass alloc] initWithFrame:NSZeroRect];
      [v setValue:@0 forKey:@"style"];
    } else {
      ZanMenuBackdropFrostView *frost = [[ZanMenuBackdropFrostView alloc] initWithFrame:NSZeroRect];
      frost.blendingMode = NSVisualEffectBlendingModeBehindWindow;
      frost.material = NSVisualEffectMaterialMenu;
      frost.state = NSVisualEffectStateActive;
      v = frost;
    }
    v.autoresizingMask = NSViewNotSizable;
    v.alphaValue = box.backdropOpacity;
    if (n) side.view = v;
    else box.backdropView = v;
  }
  if (v.superview != content) {
    [v removeFromSuperview];
    NSView *under = n && box.backdropView.superview == content ? box.backdropView : nil;
    for (int i = 1; i < n; i++)
      if (box.sides[@(i)].view.superview == content) under = box.sides[@(i)].view;
    [content addSubview:v positioned:under ? NSWindowAbove : NSWindowBelow relativeTo:under];
  }
  zan_apply_backdrop_appearance(v, box.backdropAppearance);

  if (systemGlass) {
    [v setValue:@(r) forKey:@"cornerRadius"];
  } else {
    NSVisualEffectView *frost = (NSVisualEffectView *)v;
    const CGFloat across = 2.0 * r + 1.0;
    if (!frost.maskImage || fabs(frost.maskImage.size.width - across) > 0.25) {
      NSImage *mask = [NSImage imageWithSize:NSMakeSize(across, across)
                                     flipped:NO
                              drawingHandler:^BOOL(NSRect rect) {
                                [NSColor.blackColor set];
                                [[NSBezierPath bezierPathWithRoundedRect:rect xRadius:r yRadius:r] fill];
                                return YES;
                              }];
      mask.capInsets = NSEdgeInsetsMake(r, r, r, r);
      mask.resizingMode = NSImageResizingModeStretch;
      frost.maskImage = mask;
    }
  }
  if (n) side.place = place;
  else box.backdropPlace = place;
  [box placeBackdrop:v at:place];
}

// A window's own material is laid at once: its card unfolds over it. One beside it opens and closes whole, and what is
// drawn reaches the screen later than a view does, by as much as the GPU is behind: laid at once, its words would stand
// without their card. It waits for the frame drawn with the change, or any later one, to be handed to the compositor
// (retire). A frame that does not come (nothing left to draw), or is canceled with none after it, holds it for
// kSideBackdropWaitNs.
// (This host's own pairing of a view with a frame: Invar's remote host tells it of each frame, by serial, and has no view.)
static const int64_t kSideBackdropWaitNs = 250 * NSEC_PER_MSEC;

static void zan_side_apply(ZanSideBackdrop *side) {
  void (^change)(void) = side.change;
  side.change = nil;
  if (change) change();
}

// `canceled`: the frame it waits for is not to come.
static void zan_side_wait(ZanSideBackdrop *side, BOOL canceled) {
  void (^told)(void) = side.change;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kSideBackdropWaitNs), dispatch_get_main_queue(), ^{
    if (side.change == told && (canceled || !side.serial)) zan_side_apply(side);
  });
}

static void zan_side_change(ZanSideBackdrop *side, void (^change)(void)) {
  side.change = change;
  side.serial = 0;
  zan_side_wait(side, NO);
}

// The frame a change waits for is not drawn: a later one lays it, one already on its way too, or the wait runs out.
static void zan_side_canceled(ZanRemoteLease k) {
  ZanRemoteBox *box = k.surface < ZAN_MAX_SURFACES ? boxes[k.surface] : nil;
  for (ZanSideBackdrop *side in box.sides.allValues)
    if (side.change && side.serial && side.serial == k.serial) zan_side_wait(side, YES);
}

static void zan_side_drawn(ZanRemoteLease k) {
  ZanRemoteBox *box = k.surface < ZAN_MAX_SURFACES ? boxes[k.surface] : nil;
  for (ZanSideBackdrop *side in box.sides.allValues)
    if (side.change && side.serial && k.serial >= side.serial) zan_side_apply(side);
}

// `n`: how many cards from the window's own the card is, each with a material of its own.
int zan_remote_set_backdrop_rect(int wid, int n, double x, double y, double w, double h, double radius) {
  if (n < 0 || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || !isfinite(radius)) return 0;
  ZanRemoteBox *box = wid > 0 && wid < ZAN_MAX_SURFACES ? boxes[wid] : nil;
  ZanSideBackdrop *side = n ? box.sides[@(n)] : nil;
  if (!(w > 0.0 && h > 0.0)) {
    if (!n) [box removeMainBackdropView];
    else if (side) {
      __weak ZanSideBackdrop *gone = side;  // (which holds the change)
      zan_side_change(side, ^{
        [gone.view removeFromSuperview];
        gone.view = nil;
      });
    }
    return 1;
  }
  NSWindow *win = box.window;
  if (!box.clearBg || !win.contentView || win.opaque) return 0;
  const NSRect place = NSMakeRect(x, y, w, h);
  const CGFloat r = (CGFloat)fmax(radius, 0.0);
  if (!n) {
    zan_lay_backdrop(box, 0, place, r);
    return 1;
  }
  if (!side) {
    if (!box.sides) box.sides = [NSMutableDictionary new];
    box.sides[@(n)] = side = [ZanSideBackdrop new];
  }
  // (nothing for a box taken down meanwhile, or one its sides were taken from)
  __weak ZanSideBackdrop *mine = side;
  zan_side_change(side, ^{ if (mine && boxes[wid].sides[@(n)] == mine) zan_lay_backdrop(boxes[wid], n, place, r); });
  return 1;
}

static int packet(void *ctx, const iv_gpu_lease *l, const uint8_t *data, size_t size) {
  ZanRemoteLease key = {l->epoch, l->generation, l->serial, l->surface, l->slot};
  if (size < 24 || size > IV_MAX_BYTES) return 0;
  uint32_t flags;
  memcpy(&flags, data + 20, sizeof(flags));
  ZanRemoteBox *box = key.surface < ZAN_MAX_SURFACES ? boxes[key.surface] : nil;
  for (ZanSideBackdrop *side in box.sides.allValues)
    if (side.change && !side.serial) side.serial = key.serial;
  NSData *bytes = [NSData dataWithBytesNoCopy:(void *)data length:size freeWhenDone:NO];
  return submit(ctx, key, (__bridge void *)bytes, CFSwapInt32LittleToHost(flags));
}

extern void zan_diag_remote(int sid, int kind, int detail, int64_t us);
_Static_assert(IV_DIAG_SLOT_STARVATION == 1 && IV_DIAG_ENCODE_FAILED == 2 &&
               IV_DIAG_IMAGE_FAILED == 3, "Update frame_log remote event kinds");
enum { ZAN_DIAG_RESIZE_FAILED = 4, ZAN_DIAG_RESTART_FAILED = 5 };

static void diagnostic(void *unused, int sid, int kind, int detail, double elapsed_ms) {
  // Invar already throttles sustained starvation per surface. Never reenter it.
  int64_t us = elapsed_ms > 0 ? (int64_t)fmin(elapsed_ms * 1000, 0x1p62) : 0;
  zan_diag_remote(sid, kind, detail, us);
}

static int start(void *ctx, void (*wake)(void *), ZanRemotePacket send, uint64_t epoch, uint32_t kinds) {
  // A host that returns device reports drives zan_gpu_v2, whose device grants
  // exactly these (zan_gpu.c). 3D capabilities arrive with the first report.
  const int reports = (kinds & ZAN_REMOTE_DEVICE_REPORTS) != 0;
  kinds &= ~ZAN_REMOTE_DEVICE_REPORTS;
  iv_remote_sink sink = {sizeof(sink), reports ? IV_WIRE_V2 : IV_WIRE_V1, ctx, wake, packet, NULL,
                         reports ? IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D : 0, 0};
  if (!kinds || !send || iv_remote_configure(&sink, epoch) != IV_OK) return 0;
  submit = send;
  allowed = kinds;
  if (zan_invar_init(ZAN_INVAR_ABI_VERSION) <= 0) return 0;
  // Process-wide like the recorder. No borrowed surface or host context.
  iv_remote_set_diagnostic(diagnostic, NULL);
  return reports ? ZAN_REMOTE_WITH_WEBVIEW : ZAN_REMOTE_WITH_SPLIT_HEADER;
}

static void report(const uint8_t *bytes, size_t length) {
  if (bytes && length && length <= IV_REPORT_MAX) iv_remote_ops_report(bytes, length);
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
    if (table && table->on_unhandled_key) {
      if (table->host_flags & ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES) {
        iv_remote_set_unhandled_key_handler(
            sid, zan_bridge_on_invar_unhandled_key, NULL);
      } else {
        iv_remote_set_unhandled_key(sid, zan_bridge_on_invar_unhandled_key_void);
      }
    }
    boxes[sid] = parent;
    parent.surface = sid;
    parent.overlay = len == 7 && !memcmp(kind, "overlay", 7);
    parent.clearBg = clear != 0;
    parent.backdropAppearance = -1;
    parent.backdropOpacity = 1.0;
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
  [boxes[sid] removeBackdropView];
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
  if (!box || !(scale > 0 && scale <= 16) || !isfinite(scale)) return 0;
  iv_bounds target = {.x = r.x, .y = r.y, .width = r.width, .height = r.height, .scale = scale};
  // Without a target Invar lays out at ceil(points * scale) / scale. Keep
  // overlay layout identical before and after binding the cropped texture.
  if (!r.width && box.overlay) {
    target.width = w;
    target.height = h;
  }
  // Both resize and restart can fail during rebind. Invar reports their
  // result to the caller only, without distinguishing which stage failed.
  iv_result rc = iv_remote_resize_with_target(sid, w, h, scale, target.width ? &target : NULL);
  if (rc != IV_OK) {
    zan_diag_remote(sid, ZAN_DIAG_RESIZE_FAILED, rc, 0);
    return 0;
  }
  if (box.layout.width != w || box.layout.height != h || box.scale != target.scale) {
    box.highWaterRegion = (ZanRemoteRegion){0};
  }
  box.layout = NSMakeSize(w, h);
  box.scale = target.scale;
  return 1;
}

static int resize(int sid, double w, double h, double scale) {
  return resize_region(sid, w, h, scale, (ZanRemoteRegion){0});
}
// Host invokes can synchronously attach, resize or destroy surfaces. Invar
// owns the frame until iv_remote_tick returns, even after packet submission.
static BOOL in_tick;
static NSMutableArray<void (^)(void)> *pending;

static int zan_remote_defer_invoke(int32_t sid, const ZanHostSlot *closed,
                                   uint64_t req_id, const char *method,
                                   int32_t method_len, const char *params,
                                   int32_t params_len) {
  if (!in_tick) return 0;
  ZanRemoteBox *box = boxes[sid];
  NSData *name = [NSData dataWithBytes:method length:method && method_len > 0 ? method_len : 0];
  NSData *json = [NSData dataWithBytes:params length:params && params_len > 0 ? params_len : 0];
  // Only peekRailGone carries a close callback. Its context is the original
  // integer lease, valid for lookup even if the host has already reused sid.
  ZanHostSlot kept = closed ? *closed : (ZanHostSlot){0};
  if (!pending) pending = [NSMutableArray new];
  [pending addObject:[^{
    const ZanHostSlot *slot = &kept;
    if (!kept.active) {
      if (!box || boxes[sid] != box || !g_hosts[sid].active) return;
      slot = &g_hosts[sid];
    }
    slot->vtable.invoke_json(slot->host_ctx, req_id, name.bytes ?: "", (uint32_t)name.length,
                             json.bytes ?: "{}", (uint32_t)json.length);
  } copy]];
  return 1;
}

static int tick(double now) {
  if (in_tick) return 0;
  in_tick = YES;
  iv_result result = iv_remote_tick(now);
  in_tick = NO;
  while (pending.count) {
    void (^invoke)(void) = pending.firstObject;
    [pending removeObjectAtIndex:0];
    invoke();
  }
  return result == IV_OK;
}
static int restart(uint64_t epoch) {
  for (int i = 1; i < ZAN_MAX_SURFACES; ++i) {
    if (boxes[i]) [boxes[i] removeBackdropView];
  }
  iv_result rc = iv_remote_restart(epoch);
  if (rc != IV_OK) zan_diag_remote(0, ZAN_DIAG_RESTART_FAILED, rc, 0);
  return rc == IV_OK;
}
static void retire(ZanRemoteLease k, int canceled) {
  iv_gpu_lease l = {k.epoch, k.generation, k.serial, k.surface, k.slot};
#ifdef ZAN_TEST_ACTION_TRACE
  // Measure lease returns during a visible drag. A skipped packet may
  // also retire, so this measures pipeline progress, not display timing.
  // The Python drag probe reads the same CLOCK_UPTIME_RAW clock.
  static int sequence;
  if (!canceled && k.surface < ZAN_MAX_SURFACES && !strcmp(g_hosts[k.surface].kind, "sidebar"))
    zan_diag_remote(k.surface, 0, ++sequence, clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000);
#endif
  iv_remote_retire(&l, canceled ? IV_CANCELED : IV_RELEASED);
  if (canceled) zan_side_canceled(k);
  else zan_side_drawn(k);
}

static uint64_t presented(ZanRemoteLease k) {
  iv_gpu_lease l = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  iv_remote_presented(&l);
  return iv_remote_take(k.surface);
}

extern void zan_diag_setup_v1(const char *, uint32_t);
extern void zan_diag_event_v1(const ZanDiagEvent *);
extern void zan_diag_mark_v1(uint32_t);
extern uint32_t zan_diag_action_v1(void);
extern void zan_diag_heartbeat_v2(const ZanDiagEvent *, int64_t, int64_t);
extern void zan_diag_child_v1(const ZanDiagEvent *);

static const ZanWebViewApi *webview_api(void) {
  static int inited = 0;
  if (!inited) {
    iv_web_config cfg = {.struct_size = sizeof(cfg), .abi_version = IV_WEB_ABI_V1};
    if (iv_web_init(&cfg) != IV_WEB_OK) return NULL;
    inited = 1;
  }
  static const ZanWebViewApi api = {
    .struct_size = sizeof(ZanWebViewApi),
    .abi_version = ZAN_WEBVIEW_API_V1,
    .capabilities = iv_web_capabilities,
    .ask_kinds = iv_web_ask_kinds,
    .store_open = iv_web_store_open,
    .store_close = iv_web_store_close,
    .cookies_for_url = iv_web_cookies_for_url,
    .cookies_set = iv_web_cookies_set,
    .cookies_delete = iv_web_cookies_delete,
    .store_clear = iv_web_store_clear,
    .cancel = iv_web_cancel,
    .create = iv_web_create,
    .destroy = iv_web_destroy,
    .set_place = iv_web_set_place,
    .set_visible = iv_web_set_visible,
    .set_parent = iv_web_set_parent,
    .set_order = iv_web_set_order,
    .native_view = iv_web_native_view,
    .parent_moved = iv_web_parent_moved,
    .load = iv_web_load,
    .go = iv_web_go,
    .reload = iv_web_reload,
    .stop = iv_web_stop,
    .set_zoom = iv_web_set_zoom,
    .set_muted = iv_web_set_muted,
    .set_background_playback = iv_web_set_background_playback,
    .focus = iv_web_focus,
    .exit_fullscreen = iv_web_exit_fullscreen,
    .answer = iv_web_answer,
  };
  return &api;
}

__attribute__((visibility("default"))) const ZanRemoteApi *zan_remote_v1(void) {
  static const ZanRemoteApi api = {
    start, attach, attach_ex, view, zan_invar_push_snapshot, zan_invar_invoke_reply,
    zan_invar_set_insets, zan_invar_put_site_icon, detach, resize, tick, restart,
    iv_remote_invalidate, retire, region, resize_region,
    iv_remote_request, iv_remote_cancel, presented,
    {zan_diag_setup_v1, zan_diag_event_v1, zan_diag_mark_v1, zan_diag_action_v1,
     zan_diag_heartbeat_v2, zan_diag_child_v1},
    report,
    iv_remote_set_paused,
    zan_invar_capabilities,
    webview_api
  };
  return &api;
}

void *mb_embed_view(int32_t sid) { return iv_remote_view(sid); }
