#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "iv_remote.h"
#include "zan_remote_win_api.h"

#define ZAN_REMOTE
extern "C" {
#include "../packages/zan_shell/src/zan_invar_bridge.c"
}

namespace {

struct ZanRemoteSurface {
  int active;
  uint64_t instance_id;
  double layout_w, layout_h, scale;
  int overlay;
  ZanRemoteRegion region, high_water_region;
};

struct DeferredInvoke {
  int32_t sid;
  uint64_t instance_id;
  ZanHostSlot closed;
  uint64_t req_id;
  std::string method, params;
};

ZanRemoteSurface g_surfaces[ZAN_MAX_SURFACES];
uint64_t g_next_instance_id = 0;
ZanRemoteWinPacket g_submit = nullptr;
uint32_t g_allowed = 0;
bool g_in_tick = false;
std::vector<DeferredInvoke> g_pending;

int card_axis(double lo, double hi, double limit, double scale, int* origin, int* size) {
  if (!(lo < limit && hi > 0 && limit <= 0x1p24) || !isfinite(hi)) return 0;
  lo = fmax(0.0, lo);
  hi = fmin(limit, hi);
  for (int step = 1; step <= 64; step *= 2) {
    if (fmod(step * scale, 16.0) != 0.0) continue;
    *origin = static_cast<int>(floor(lo / step) * step);
    *size = static_cast<int>(fmin(limit, ceil(hi / step) * step)) - *origin;
    return *size > 0;
  }
  const double edge = ceil(hi);
  for (double px = floor(lo * scale / 16.0) * 16.0; px >= 0.0; px -= 16.0) {
    const double start = ceil(px / scale);
    if (start > lo || floor(start * scale) != px) continue;
    for (double end = edge; end <= limit && end <= edge + 1.0; ++end) {
      if (ZanRemotePixelExtent(start, end - start, scale) !=
          ceilf(static_cast<float>(end - start) * static_cast<float>(scale))) continue;
      *origin = static_cast<int>(start);
      *size = static_cast<int>(end - start);
      return *size > 0;
    }
  }
  return 0;
}

int win_packet(void* ctx, const iv_gpu_lease* l, const uint8_t* data, size_t size) {
  if (!g_submit || !l || !data || size < 24 || size > IV_MAX_BYTES) return 0;
  ZanRemoteLease key = {l->epoch, l->generation, l->serial, l->surface, l->slot};
  uint32_t flags = 0;
  memcpy(&flags, data + 20, sizeof(flags));
  return g_submit(ctx, key, data, size, flags);
}

int win_start(void* ctx, void (*wake)(void*), ZanRemoteWinPacket send, uint64_t epoch, uint32_t kinds) {
  const bool reports = (kinds & ZAN_REMOTE_DEVICE_REPORTS) != 0;
  kinds &= ~ZAN_REMOTE_DEVICE_REPORTS;
  if (!kinds || !send) return 0;
  iv_remote_sink sink = {
      sizeof(sink),
      reports ? static_cast<uint32_t>(IV_WIRE_V2) : static_cast<uint32_t>(IV_WIRE_V1),
      ctx,
      wake,
      win_packet,
      nullptr,
      reports ? static_cast<uint32_t>(IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D) : 0u,
      0,
      0,
  };
  if (iv_remote_configure(&sink, epoch) != IV_OK) return 0;
  g_submit = send;
  g_allowed = kinds;
  if (zan_invar_init(ZAN_INVAR_ABI_VERSION) <= 0) return 0;
  return reports ? ZAN_REMOTE_WITH_REPORTS : ZAN_REMOTE_WITH_SPLIT_HEADER;
}

void win_report(const uint8_t* bytes, size_t length) {
  if (bytes && length && length <= IV_REPORT_MAX) {
    iv_remote_ops_report(bytes, length);
  }
}

int permits(const char* kind, uint32_t len) {
  if (!kind || !len) return 0;
  for (size_t i = 0; i < sizeof(kZanRemoteKinds) / sizeof(*kZanRemoteKinds); ++i) {
    const char* name = kZanRemoteKinds[i].name;
    if ((g_allowed & kZanRemoteKinds[i].bit) && strlen(name) == len && memcmp(kind, name, len) == 0)
      return 1;
  }
  return 0;
}

int win_attach_ex(const char* kind, uint32_t len, int clear, int flags,
                  const ZanInvarHostVtable* table, void* ctx) {
  if (!permits(kind, len) ||
      (flags & ~(ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH))) {
    return -1;
  }
  const int sid = zan_invar_attach_ex(kind, len, clear, flags, table, ctx);
  if (sid > 0 && sid < ZAN_MAX_SURFACES) {
    if (table && table->on_unhandled_key &&
        (table->host_flags & ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES) != 0u) {
      iv_remote_set_unhandled_key_handler(sid, zan_bridge_on_invar_unhandled_key, nullptr);
    }
    memset(&g_surfaces[sid], 0, sizeof(g_surfaces[sid]));
    g_surfaces[sid].active = 1;
    g_surfaces[sid].instance_id = ++g_next_instance_id;
    g_surfaces[sid].overlay = (len == 7 && memcmp(kind, "overlay", 7) == 0);
  }
  return sid;
}

int win_attach(const char* kind, uint32_t len, int clear, const ZanInvarHostVtable* table, void* ctx) {
  return win_attach_ex(kind, len, clear, 0, table, ctx);
}

void* win_view(int sid) {
  return (sid > 0 && sid < ZAN_MAX_SURFACES && g_surfaces[sid].active) ? iv_remote_view(sid) : nullptr;
}

void win_detach(int sid) {
  if (sid <= 0 || sid >= ZAN_MAX_SURFACES || !g_surfaces[sid].active) return;
  memset(&g_surfaces[sid], 0, sizeof(g_surfaces[sid]));
  zan_invar_detach(sid);
}

ZanRemoteRegion win_region(int sid) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_surfaces[sid].active) return g_surfaces[sid].region;
  ZanRemoteRegion empty = {};
  return empty;
}

int win_resize_region(int sid, double w, double h, double scale, ZanRemoteRegion r) {
  if (sid <= 0 || sid >= ZAN_MAX_SURFACES || !g_surfaces[sid].active ||
      !(scale > 0.0 && scale <= 16.0) || !isfinite(scale)) return 0;
  ZanRemoteSurface& box = g_surfaces[sid];
  iv_bounds target = {};
  target.x = static_cast<float>(r.x);
  target.y = static_cast<float>(r.y);
  target.width = static_cast<float>(r.width);
  target.height = static_cast<float>(r.height);
  target.scale = static_cast<float>(scale);
  if (!r.width && box.overlay) {
    target.width = static_cast<float>(w);
    target.height = static_cast<float>(h);
  }
  if (iv_remote_resize_with_target(sid, w, h, scale, target.width ? &target : nullptr) != IV_OK)
    return 0;
  if (box.layout_w != w || box.layout_h != h || box.scale != target.scale)
    memset(&box.high_water_region, 0, sizeof(box.high_water_region));
  box.layout_w = w;
  box.layout_h = h;
  box.scale = target.scale;
  return 1;
}

int win_resize(int sid, double w, double h, double scale) {
  ZanRemoteRegion empty = {};
  return win_resize_region(sid, w, h, scale, empty);
}

int win_tick(double now_ms) {
  if (g_in_tick) return 0;
  g_in_tick = true;
  const iv_result result = iv_remote_tick(now_ms);
  g_in_tick = false;
  while (!g_pending.empty()) {
    DeferredInvoke inv = std::move(g_pending.front());
    g_pending.erase(g_pending.begin());
    const ZanHostSlot* slot = &inv.closed;
    if (!inv.closed.active) {
      if (inv.sid <= 0 || inv.sid >= ZAN_MAX_SURFACES || !inv.instance_id ||
          !g_surfaces[inv.sid].active ||
          g_surfaces[inv.sid].instance_id != inv.instance_id ||
          !g_hosts[inv.sid].active) {
        continue;
      }
      slot = &g_hosts[inv.sid];
    }
    if (slot->vtable.invoke_json) {
      slot->vtable.invoke_json(
          slot->host_ctx, inv.req_id, inv.method.empty() ? "" : inv.method.c_str(),
          static_cast<uint32_t>(inv.method.size()),
          inv.params.empty() ? "{}" : inv.params.c_str(),
          static_cast<uint32_t>(inv.params.size()));
    }
  }
  return result == IV_OK ? 1 : 0;
}

int win_restart(uint64_t epoch) { return iv_remote_restart(epoch) == IV_OK ? 1 : 0; }

void win_retire(ZanRemoteLease k, int canceled) {
  iv_gpu_lease l = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  iv_remote_retire(&l, canceled ? IV_CANCELED : IV_RELEASED);
}

uint64_t win_presented(ZanRemoteLease k) {
  iv_gpu_lease l = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  iv_remote_presented(&l);
  return iv_remote_take(k.surface);
}

int win_set_input_callbacks(const ZanRemoteWinInputCallbacks* cb) {
  if (!cb) return iv_remote_set_input_callbacks(nullptr) == IV_OK ? 1 : 0;
  if (cb->struct_size < sizeof(ZanRemoteWinInputCallbacks) ||
      cb->abi_version != ZAN_REMOTE_WIN_INPUT_ABI_V1) {
    return 0;
  }
  iv_remote_input_v1 raw = {
      sizeof(iv_remote_input_v1), IV_REMOTE_INPUT_ABI_V1, cb->context,
      cb->set_cursor, cb->set_ime, cb->set_clipboard, cb->set_hit_rects,
      cb->set_ax_tree, cb->request_drag,
  };
  return iv_remote_set_input_callbacks(&raw) == IV_OK ? 1 : 0;
}

}  // namespace

extern "C" {

static int zan_remote_defer_invoke(int32_t sid, const ZanHostSlot* closed, uint64_t req_id,
                                   const char* method, int32_t method_len,
                                   const char* params, int32_t params_len) {
  if (!g_in_tick) return 0;
  DeferredInvoke inv = {};
  inv.sid = sid;
  inv.instance_id = (sid > 0 && sid < ZAN_MAX_SURFACES && g_surfaces[sid].active)
                        ? g_surfaces[sid].instance_id
                        : 0;
  if (closed) inv.closed = *closed;
  inv.req_id = req_id;
  if (method && method_len > 0) inv.method.assign(method, static_cast<size_t>(method_len));
  if (params && params_len > 0) inv.params.assign(params, static_cast<size_t>(params_len));
  g_pending.push_back(std::move(inv));
  return 1;
}

void* zan_remote_parent(void) { return nullptr; }
int zan_remote_platform(void) { return 3; }

void zan_remote_card(int wid, double x, double y, double w, double h, int alpha,
                     double left, double top, double right, double bottom) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || !g_surfaces[wid].active) return;
  ZanRemoteSurface& box = g_surfaces[wid];
  memset(&box.region, 0, sizeof(box.region));
  if (!(w > 0.0 && h > 0.0) || !isfinite(x) || !isfinite(y) || !isfinite(w) ||
      !isfinite(h) || !isfinite(left) || !isfinite(top) || !isfinite(right) ||
      !isfinite(bottom) || left < 0.0 || top < 0.0 || right < 0.0 ||
      bottom < 0.0 || !(box.scale > 0.0) || !isfinite(box.scale)) {
    memset(&box.high_water_region, 0, sizeof(box.high_water_region));
    return;
  }
  ZanRemoteRegion r = {};
  r.shade = static_cast<uint8_t>(alpha);
  if (!card_axis(x - left, x + w + right, box.layout_w, box.scale, &r.x, &r.width) ||
      !card_axis(y - top, y + h + bottom, box.layout_h, box.scale, &r.y, &r.height)) {
    memset(&box.high_water_region, 0, sizeof(box.high_water_region));
    return;
  }
  if (alpha != 0) {
    memset(&box.high_water_region, 0, sizeof(box.high_water_region));
  } else {
    const ZanRemoteRegion prev = box.high_water_region;
    if (prev.width > 0 && prev.height > 0 && prev.shade == 0 &&
        r.x == prev.x && r.y == prev.y && r.width == prev.width && r.height < prev.height &&
        static_cast<double>(r.y) + static_cast<double>(prev.height) <= box.layout_h) {
      r.height = prev.height;
    } else {
      box.high_water_region = r;
    }
  }
  box.region = r;
}

// The behind-window menu backdrop is macOS's (zan_remote.m). Here the host lays none, so the menu card stays solid,
// as it did before remote_host.pion asked.
int zan_remote_set_backdrop_rect(int, int, double, double, double, double, double) { return 0; }
int zan_remote_set_backdrop_appearance(int, int) { return 0; }
int zan_remote_set_backdrop_opacity(int, double) { return 0; }

void* mb_embed_view(int32_t sid) { return iv_remote_view(sid); }

extern void zan_diag_setup_v1(const char*, uint32_t);
extern void zan_diag_event_v1(const ZanDiagEvent*);
extern void zan_diag_mark_v1(uint32_t);
extern uint32_t zan_diag_action_v1(void);
extern void zan_diag_heartbeat_v2(const ZanDiagEvent*, int64_t, int64_t);
extern void zan_diag_child_v1(const ZanDiagEvent*);

__declspec(dllexport) const ZanRemoteWinApi* zan_remote_v1(void) {
  static const ZanRemoteWinApi api = {
      sizeof(ZanRemoteWinApi), win_start, win_attach, win_attach_ex, win_view,
      zan_invar_push_snapshot, zan_invar_invoke_reply, zan_invar_set_insets,
      zan_invar_put_site_icon, win_detach, win_resize, win_tick, win_restart,
      iv_remote_invalidate, win_retire, win_region, win_resize_region,
      iv_remote_request, iv_remote_cancel, win_presented,
      {zan_diag_setup_v1, zan_diag_event_v1, zan_diag_mark_v1,
       zan_diag_action_v1, zan_diag_heartbeat_v2, zan_diag_child_v1},
      iv_remote_input_pointer, iv_remote_input_wheel, iv_remote_input_focus,
      iv_remote_input_key, iv_remote_input_text_utf16, iv_remote_hit_test,
      win_set_input_callbacks, iv_remote_input_capture_lost, win_report,
      zan_invar_capabilities, iv_remote_input_ax_action,
  };
  return &api;
}

}  // extern "C"
