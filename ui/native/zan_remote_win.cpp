#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "iv_remote.h"
#include "iv_webview.h"
#include "zan_remote_win_api.h"
#include "zan_remote_win_attach_policy.h"
#include "zan_win_gpu_budget.h"

static_assert(kZanWinGpuLiveBytes >= static_cast<uint64_t>(IV_GPU_LIVE_BYTES) &&
                  kZanWinGpuLiveBytes <= static_cast<uint64_t>(IV_GPU_LIVE_BYTES_MAX),
              "Windows remote sink live_bytes budget must stay within [IV_GPU_LIVE_BYTES, IV_GPU_LIVE_BYTES_MAX]");
static_assert(sizeof(iv_remote_sink) >=
                  offsetof(iv_remote_sink, live_bytes) + sizeof(iv_remote_sink::live_bytes),
              "iv_remote_sink.struct_size must cover live_bytes");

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
  int clear_bg;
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
void* g_backdrop_ctx = nullptr;
int (*g_set_backdrop_rect)(void*, int, int, double, double, double, double, double) = nullptr;
int (*g_set_backdrop_opacity)(void*, int, double) = nullptr;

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
  iv_remote_sink sink = {};
  sink.struct_size = sizeof(sink);
  sink.abi_version =
      reports ? static_cast<uint32_t>(IV_WIRE_V2) : static_cast<uint32_t>(IV_WIRE_V1);
  sink.context = ctx;
  sink.wake = wake;
  sink.packet = win_packet;
  sink.hit = nullptr;
  sink.capabilities =
      reports ? static_cast<uint32_t>(IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D)
              : 0u;
  sink.gpu3d_caps = 0;
  sink.live_bytes = kZanWinGpuLiveBytes;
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
  const int effective_clear =
      zan::ResolveWinRemoteEffectiveClearBg(std::string_view(kind, len), clear);
  const int sid = zan_invar_attach_ex(kind, len, effective_clear, flags, table, ctx);
  if (sid > 0 && sid < ZAN_MAX_SURFACES) {
    if (table && table->on_unhandled_key &&
        (table->host_flags & ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES) != 0u) {
      iv_remote_set_unhandled_key_handler(sid, zan_bridge_on_invar_unhandled_key, nullptr);
    }
    memset(&g_surfaces[sid], 0, sizeof(g_surfaces[sid]));
    g_surfaces[sid].active = 1;
    g_surfaces[sid].instance_id = ++g_next_instance_id;
    g_surfaces[sid].overlay = (len == 7 && memcmp(kind, "overlay", 7) == 0);
    g_surfaces[sid].clear_bg = zan::NormalizeWinRemoteClearBgFlag(effective_clear);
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
  if (!cb) {
    g_backdrop_ctx = nullptr;
    g_set_backdrop_rect = nullptr;
    g_set_backdrop_opacity = nullptr;
    return iv_remote_set_input_callbacks(nullptr) == IV_OK ? 1 : 0;
  }
  constexpr size_t kBaseInputCallbacksSize =
      offsetof(ZanRemoteWinInputCallbacks, request_drag) + sizeof(cb->request_drag);
  if (cb->struct_size < kBaseInputCallbacksSize ||
      cb->abi_version != ZAN_REMOTE_WIN_INPUT_ABI_V1) {
    return 0;
  }
  iv_remote_input_v1 raw = {
      sizeof(iv_remote_input_v1), IV_REMOTE_INPUT_ABI_V1, cb->context,
      cb->set_cursor, cb->set_ime, cb->set_clipboard, cb->set_hit_rects,
      cb->set_ax_tree, cb->request_drag,
  };
  if (iv_remote_set_input_callbacks(&raw) != IV_OK) {
    return 0;
  }
  g_backdrop_ctx = cb->context;
  g_set_backdrop_rect =
      cb->struct_size >= offsetof(ZanRemoteWinInputCallbacks, set_backdrop_rect) +
                             sizeof(cb->set_backdrop_rect)
          ? cb->set_backdrop_rect
          : nullptr;
  g_set_backdrop_opacity =
      cb->struct_size >= offsetof(ZanRemoteWinInputCallbacks, set_backdrop_opacity) +
                             sizeof(cb->set_backdrop_opacity)
          ? cb->set_backdrop_opacity
          : nullptr;
  return 1;
}

std::string wide_to_utf8(const wchar_t* wide, size_t len) {
  if (!wide || len == 0) return {};
  const int needed =
      ::WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return {};
  std::string out(static_cast<size_t>(needed), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide, static_cast<int>(len), &out[0], needed, nullptr, nullptr);
  return out;
}

std::string env_var_utf8(const wchar_t* name) {
  const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
  if (needed <= 1) return {};
  std::wstring buf(static_cast<size_t>(needed), L'\0');
  const DWORD got = ::GetEnvironmentVariableW(name, &buf[0], needed);
  if (got == 0 || got >= needed) return {};
  return wide_to_utf8(buf.data(), static_cast<size_t>(got));
}

std::string resolve_webview_data_folder_utf8() {
  std::string explicit_dir = env_var_utf8(L"ZAN_DRM_WEBVIEW_DATA_DIR");
  if (!explicit_dir.empty()) return explicit_dir;
  std::string base = env_var_utf8(L"LOCALAPPDATA");
  if (base.empty()) {
    wchar_t tmp[MAX_PATH + 1] = {};
    const DWORD len = ::GetTempPathW(MAX_PATH, tmp);
    if (len > 0 && len <= MAX_PATH) base = wide_to_utf8(tmp, static_cast<size_t>(len));
  }
  while (!base.empty() && (base.back() == '\\' || base.back() == '/')) base.pop_back();
  if (base.empty()) return {};
  return base + "\\Zan\\WebView2Drm";
}

void webview_log_cb(void*, iv_web_text line) {
  if (line.utf8 && line.length > 0) {
    fprintf(stderr, "[zan-drm-webview] %.*s\n", static_cast<int>(line.length), line.utf8);
    fflush(stderr);
  }
}

struct WebViewLogWrap {
  iv_web_callbacks orig = {};
  bool logged_loaded = false;
};

std::unordered_map<iv_web_view, std::unique_ptr<WebViewLogWrap>> g_webview_wraps;

void webview_cb_state(void* context, iv_web_view view, const iv_web_state* state) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return;
  const iv_web_callbacks orig = wrap->orig;
  if (state) {
    if (state->error != 0) {
      fprintf(stderr, "[zan-drm-webview] state view=%llu error=%d err_text=%.*s\n",
              static_cast<unsigned long long>(view), state->error,
              state->error_text.utf8 ? static_cast<int>(state->error_text.length) : 0,
              state->error_text.utf8 ? state->error_text.utf8 : "");
      fflush(stderr);
    } else if (!state->loading && state->progress >= 1.0 && !wrap->logged_loaded) {
      wrap->logged_loaded = true;
      fprintf(stderr, "[zan-drm-webview] loaded view=%llu error=%d\n",
              static_cast<unsigned long long>(view), state->error);
      fflush(stderr);
    }
  }
  if (orig.state) orig.state(orig.context, view, state);
}

void webview_cb_opened(void* context, iv_web_view view, int32_t error, iv_web_text why) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return;
  const iv_web_callbacks orig = wrap->orig;
  fprintf(stderr, "[zan-drm-webview] opened view=%llu error=%d why=%.*s\n",
          static_cast<unsigned long long>(view), error,
          why.utf8 ? static_cast<int>(why.length) : 0, why.utf8 ? why.utf8 : "");
  fflush(stderr);
  if (orig.opened) orig.opened(orig.context, view, error, why);
}

int32_t webview_cb_key(void* context, iv_web_view view, const iv_web_key* key) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return 0;
  const iv_web_callbacks orig = wrap->orig;
  return orig.key ? orig.key(orig.context, view, key) : 0;
}

int32_t webview_cb_navigate(void* context, iv_web_view view, const iv_web_navigation* nav) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return 0;
  const iv_web_callbacks orig = wrap->orig;
  return orig.navigate ? orig.navigate(orig.context, view, nav) : 0;
}

void webview_cb_new_window(void* context, iv_web_view view, const iv_web_navigation* nav) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return;
  const iv_web_callbacks orig = wrap->orig;
  if (orig.new_window) orig.new_window(orig.context, view, nav);
}

void webview_cb_leave_focus(void* context, iv_web_view view, int32_t direction) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return;
  const iv_web_callbacks orig = wrap->orig;
  if (orig.leave_focus) orig.leave_focus(orig.context, view, direction);
}

void webview_cb_ask(void* context, iv_web_view view, const iv_web_ask* ask) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return;
  const iv_web_callbacks orig = wrap->orig;
  if (orig.ask) orig.ask(orig.context, view, ask);
}

void webview_cb_ask_gone(void* context, iv_web_view view, uint64_t id) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return;
  const iv_web_callbacks orig = wrap->orig;
  if (orig.ask_gone) orig.ask_gone(orig.context, view, id);
}

int32_t webview_cb_popup(void* context, iv_web_view opener,
                         const struct iv_web_popup_request* request,
                         struct iv_web_popup* popup) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return 0;
  const iv_web_callbacks orig = wrap->orig;
  return orig.popup ? orig.popup(orig.context, opener, request, popup) : 0;
}

void webview_cb_close_asked(void* context, iv_web_view view) {
  auto* wrap = static_cast<WebViewLogWrap*>(context);
  if (!wrap) return;
  const iv_web_callbacks orig = wrap->orig;
  if (orig.close_asked) orig.close_asked(orig.context, view);
}

iv_web_result win_web_create(const iv_web_options* options, iv_web_view* out) {
  if (!options) return iv_web_create(options, out);
  iv_web_options copy = {};
  const size_t copy_n = options->struct_size < sizeof(copy) ? options->struct_size : sizeof(copy);
  memcpy(&copy, options, copy_n);
  copy.struct_size = sizeof(copy);

  auto wrap = std::make_unique<WebViewLogWrap>();
  iv_web_callbacks wrapped_cb = {};
  wrapped_cb.struct_size = sizeof(wrapped_cb);
  wrapped_cb.abi_version = IV_WEB_ABI_V1;
  wrapped_cb.context = wrap.get();
  wrapped_cb.state = webview_cb_state;
  wrapped_cb.opened = webview_cb_opened;
  if (options->callbacks) {
    const size_t cb_n = options->callbacks->struct_size < sizeof(wrap->orig)
                            ? options->callbacks->struct_size
                            : sizeof(wrap->orig);
    memcpy(&wrap->orig, options->callbacks, cb_n);
    if (wrap->orig.key) wrapped_cb.key = webview_cb_key;
    if (wrap->orig.navigate) wrapped_cb.navigate = webview_cb_navigate;
    if (wrap->orig.new_window) wrapped_cb.new_window = webview_cb_new_window;
    if (wrap->orig.leave_focus) wrapped_cb.leave_focus = webview_cb_leave_focus;
    if (wrap->orig.ask) wrapped_cb.ask = webview_cb_ask;
    if (wrap->orig.ask_gone) wrapped_cb.ask_gone = webview_cb_ask_gone;
    if (wrap->orig.popup) wrapped_cb.popup = webview_cb_popup;
    if (wrap->orig.close_asked) wrapped_cb.close_asked = webview_cb_close_asked;
  }
  copy.callbacks = &wrapped_cb;

  iv_web_view local_view = 0;
  iv_web_view* view_ptr = out ? out : &local_view;
  const iv_web_result res = iv_web_create(&copy, view_ptr);
  if (res == IV_WEB_OK && *view_ptr != 0) {
    g_webview_wraps[*view_ptr] = std::move(wrap);
  }
  return res;
}

iv_web_result win_web_destroy(iv_web_view view) {
  const iv_web_result res = iv_web_destroy(view);
  g_webview_wraps.erase(view);
  return res;
}

// UI-thread-only lazy initializer for Invar's standalone WebView2 ABI.
// Guards against reentrancy / concurrent calls and verifies UI thread affinity;
// leaves `inited` unset if `iv_web_init()` fails (the browser host latches the
// failure policy on its side).
const ZanWebViewApi* win_webview_api(void) {
  static std::atomic<bool> in_progress{false};
  static std::atomic<int> inited{0};
  static DWORD ui_thread_id = 0;

  const DWORD cur_tid = ::GetCurrentThreadId();
  if (inited.load(std::memory_order_acquire) != 0) {
    if (ui_thread_id != 0 && cur_tid != ui_thread_id) return nullptr;
  } else {
    if (in_progress.exchange(true, std::memory_order_acq_rel)) return nullptr;
    struct Guard {
      std::atomic<bool>& flag;
      ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{in_progress};
    if (inited.load(std::memory_order_acquire) == 0) {
      const std::string data_dir = resolve_webview_data_folder_utf8();
      if (data_dir.empty()) return nullptr;
      const std::string engine_dir = env_var_utf8(L"INVAR_WEBVIEW2_DIR");
      iv_web_config cfg = {};
      cfg.struct_size = sizeof(cfg);
      cfg.abi_version = IV_WEB_ABI_V1;
      cfg.data_folder = {data_dir.data(), data_dir.size()};
      if (!engine_dir.empty()) cfg.engine_folder = {engine_dir.data(), engine_dir.size()};
      cfg.log = webview_log_cb;
      const iv_web_result init_res = iv_web_init(&cfg);
      if (init_res != IV_WEB_OK) {
        fprintf(stderr, "[zan-drm-webview] init failed res=%d\n", static_cast<int>(init_res));
        fflush(stderr);
        return nullptr;
      }
      ui_thread_id = cur_tid;
      inited.store(1, std::memory_order_release);
    } else if (ui_thread_id != 0 && cur_tid != ui_thread_id) {
      return nullptr;
    }
  }
  static const ZanWebViewApi api = {
      sizeof(ZanWebViewApi),
      ZAN_WEBVIEW_API_V1,
      iv_web_capabilities,
      iv_web_ask_kinds,
      iv_web_store_open,
      iv_web_store_close,
      iv_web_cookies_for_url,
      iv_web_cookies_set,
      iv_web_cookies_delete,
      iv_web_store_clear,
      iv_web_cancel,
      win_web_create,
      win_web_destroy,
      iv_web_set_place,
      iv_web_set_visible,
      iv_web_set_parent,
      iv_web_set_order,
      iv_web_native_view,
      iv_web_parent_moved,
      iv_web_load,
      iv_web_go,
      iv_web_reload,
      iv_web_stop,
      iv_web_set_zoom,
      iv_web_set_muted,
      iv_web_set_background_playback,
      iv_web_focus,
      iv_web_exit_fullscreen,
      iv_web_answer,
  };
  return &api;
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

int zan_remote_set_backdrop_rect(int wid, int side, double x, double y, double w, double h, double radius) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || !g_surfaces[wid].active || side < 0 ||
      !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || !isfinite(radius)) {
    return 0;
  }
  if (!g_set_backdrop_rect) return 0;
  if (!(w > 0.0 && h > 0.0)) {
    return g_set_backdrop_rect(g_backdrop_ctx, wid, side, 0.0, 0.0, 0.0, 0.0, 0.0);
  }
  if (!zan::WinRemoteAllowsBackdropRect(g_surfaces[wid].clear_bg, w, h)) return 0;
  return g_set_backdrop_rect(g_backdrop_ctx, wid, side, x, y, w, h, radius);
}

// Windows 11 HostBackdropBrush is a neutral blurred backdrop tinted by Pion's own acrylic wash.
int zan_remote_set_backdrop_appearance(int, int) { return 0; }

int zan_remote_set_backdrop_opacity(int wid, double opacity) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || !g_surfaces[wid].active ||
      !isfinite(opacity) || !g_set_backdrop_opacity) {
    return 0;
  }
  return g_set_backdrop_opacity(g_backdrop_ctx, wid, opacity);
}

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
      zan_invar_capabilities, iv_remote_input_ax_action, win_webview_api,
      iv_remote_set_paused,
  };
  static_assert(offsetof(ZanRemoteWinApi, set_paused) +
                        sizeof(api.set_paused) ==
                    sizeof(ZanRemoteWinApi),
                "zan_remote_v1 must initialize every ZanRemoteWinApi slot");
  return &api;
}

}  // extern "C"
