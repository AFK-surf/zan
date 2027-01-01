// Versioned C ABI bridge between Chromium's ZanInvarLoader/ZanInvarSidebar
// and the pure Pion + Invar native GPU browser shell (`zan_shell`).
// All calls run strictly on the Chromium browser UI/main thread.

#include "zan_invar_abi.h"

#ifndef ZAN_INVAR_CAP_LITTLE_ZAN_BAR
#define ZAN_INVAR_CAP_LITTLE_ZAN_BAR (1u << 13)
#endif

#ifndef ZAN_INVAR_CAP_TOP_TOOLBAR
#define ZAN_INVAR_CAP_TOP_TOOLBAR (1u << 14)
#endif

#ifndef ZAN_INVAR_CAP_PEEK_ARC_RAIL
#define ZAN_INVAR_CAP_PEEK_ARC_RAIL (1u << 15)
#endif

#ifndef ZAN_INVAR_CAP_SPLIT_HEADER
#define ZAN_INVAR_CAP_SPLIT_HEADER (1u << 17)
#endif

#ifndef ZAN_INVAR_CAP_SPACE_TIP
#define ZAN_INVAR_CAP_SPACE_TIP (1u << 18)
#endif

#ifndef ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL
#define ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL (1u << 19)
#endif

#ifndef ZAN_INVAR_CAP_FOLDER_DELETE_ASK
#define ZAN_INVAR_CAP_FOLDER_DELETE_ASK (1u << 20)
#endif

#ifndef ZAN_INVAR_CAP_DOWNLOAD_FLIGHT
#define ZAN_INVAR_CAP_DOWNLOAD_FLIGHT (1u << 21)
#endif
#ifndef ZAN_INVAR_CAP_DRM_CONTAINER
#define ZAN_INVAR_CAP_DRM_CONTAINER (1u << 22)
#endif

#ifndef ZAN_INVAR_CAP_DOWNLOAD_HOLD
#define ZAN_INVAR_CAP_DOWNLOAD_HOLD (1u << 23)
#endif

#ifndef ZAN_INVAR_CAP_PREPARE_SHOW
#define ZAN_INVAR_CAP_PREPARE_SHOW (1u << 24)
#endif

#ifndef ZAN_INVAR_CAP_RAIL_IN_PLACE
#define ZAN_INVAR_CAP_RAIL_IN_PLACE (1u << 25)
#endif

// UI release gate for PDR-011 in-place collapsed icon rail (`ZAN_INVAR_CAP_RAIL_IN_PLACE`, bit 25).
// Approved by the project owner on 2026-12-29T11:19Z after reviewing macOS and Windows Real Chromium 159
// captures; PDR-011 is now Accepted and enabled for v0.6.7. Intentionally not wrapped in `#ifndef`.
enum { ZAN_RAIL_IN_PLACE_RELEASED = 1 };

#ifndef ZAN_INVAR_CAP_SYNC
#define ZAN_INVAR_CAP_SYNC (1u << 26)
#endif

#ifndef ZAN_INVAR_CAP_PEEK_BAR
#define ZAN_INVAR_CAP_PEEK_BAR (1u << 27)
#endif

#ifndef ZAN_INVAR_CAP_PERMISSION_PROMPT
#define ZAN_INVAR_CAP_PERMISSION_PROMPT (1u << 28)
#endif

#ifndef ZAN_INVAR_CAP_LIVE_PAGES
#define ZAN_INVAR_CAP_LIVE_PAGES (1u << 29)
#endif

#ifndef ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN
#define ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN (1u << 30)
#endif

#ifndef ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN
#define ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN (1u << 31)
#endif

#ifdef ZAN_TEST_ACTION_TRACE
#include <stdio.h>
#endif
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <intrin.h>
#ifndef ZAN_REMOTE
#include <d3d11.h>
#include <dxgi.h>
#include <imm.h>
#define ZAN_INVAR_EXPORT __declspec(dllexport)
#ifdef ZAN_SHELL_EXPORT_DIAG
#pragma comment(linker, "/export:zan_diag_setup_v1")
#pragma comment(linker, "/export:zan_diag_event_v1")
#pragma comment(linker, "/export:zan_diag_child_v1")
#pragma comment(linker, "/export:zan_diag_heartbeat_v2")
#pragma comment(linker, "/export:zan_diag_mark_v1")
#pragma comment(linker, "/export:zan_diag_action_v1")
#endif
extern void* mb_embed_view(int32_t wid);
extern int mb_embed_needs_frame(void);
typedef void (*zan_mb_prepared_fn)(int32_t wid, uint64_t ticket, int32_t how);
extern void mb_embed_set_prepared_callback(zan_mb_prepared_fn fn);
extern uint64_t mb_embed_prepare_show(int32_t wid);
extern void mb_embed_cancel_prepare(int32_t wid, uint64_t ticket);
extern void* mb_render_device_acquire(uint64_t* gen_out);
extern int mb_render_is_software_fallback(void);
typedef void (*zan_mb_tex_ready_fn)(int32_t, int32_t, void*, uint64_t, int32_t,
                                    int32_t, uint64_t);
extern void mb_embed_resize_texture(int32_t wid, int32_t pw, int32_t ph,
                                    double scale);
extern void mb_embed_set_texture_visible(int32_t wid, int32_t visible);
extern void mb_embed_set_texture_ready_callback(zan_mb_tex_ready_fn fn);
extern int32_t mb_embed_release_texture_slot(int32_t wid, int32_t slot_idx,
                                             uint64_t gen,
                                             uint64_t frame_serial);
extern void mb_embed_inject_key(int32_t sid,
                                int32_t code,
                                int32_t mods,
                                int32_t is_up);
extern int32_t mb_embed_inject_vk(int32_t wid,
                                  uint32_t vk,
                                  uint32_t lparam,
                                  int32_t is_up);
extern void mb_embed_inject_text(int32_t sid,
                                 int32_t kind,
                                 const uint16_t* utf16,
                                 int32_t len,
                                 int32_t sel_start,
                                 int32_t sel_len);
extern void mb_embed_inject_focus(int32_t sid, int32_t focused);
extern int32_t mb_embed_get_ime_state(int32_t sid,
                                      int32_t* active,
                                      double* x,
                                      double* y,
                                      double* w,
                                      double* h);
extern int32_t mb_embed_get_ime_action(int32_t wid);
extern void mb_embed_inject_pointer(int32_t wid, int32_t kind, double x,
                                    double y, int32_t button);
extern void mb_embed_inject_wheel(int32_t wid, double x, double y, double dx,
                                  double dy, int32_t mods);
extern int32_t mb_embed_get_cursor(int32_t wid);
extern void mb_render_set_preferred_adapter_luid(uint32_t low_part,
                                                 int32_t high_part);
extern int mb_render_warm_embed_sync(void);
extern int mb_render_warm_embed_status(void);
extern int mb_render_warm_embed_wait(void);
extern void mb_render_warm_embed_discard(void);
#else
#define ZAN_INVAR_EXPORT
#endif
BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(hinst);
  }
  return TRUE;
}
#elif defined(__APPLE__)
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#define ZAN_INVAR_EXPORT __attribute__((visibility("default")))
extern void* mb_embed_view(int32_t wid);
#else
#define ZAN_INVAR_EXPORT __attribute__((visibility("default")))
#endif

#if defined(_WIN32) || defined(__APPLE__)
typedef int32_t (*zan_mb_unhandled_key_handler_fn)(int32_t wid,
                                                   int32_t keycode,
                                                   int32_t mods,
                                                   void* context);
extern void mb_embed_set_unhandled_key_handler(
    zan_mb_unhandled_key_handler_fn fn,
    void* context);
// Invar's embed flags, presented receipts, and synchronous warm-reopen
// primitives (`win.h`, `mac_embed.h`, `embed_flags.h`).
#define ZAN_HAS_PRESENTED 1
extern void mb_embed_set_flags(int32_t wid, int32_t flags);
extern void mb_embed_set_presented_callback(zan_invar_presented_fn fn);
extern uint64_t mb_embed_request_presented(int32_t wid);
extern void mb_embed_cancel_presented(int32_t wid, uint64_t ticket);
extern int32_t mb_embed_present_now(int32_t wid);
extern int32_t mb_embed_present_now_ex(int32_t wid, uint32_t flags);
extern int32_t mb_embed_clear_visual(int32_t wid);
extern int32_t mb_embed_set_root_cloaked(int32_t wid, int32_t cloaked);
extern int32_t mb_embed_set_bounds(int32_t wid,
                                   int32_t x,
                                   int32_t y,
                                   int32_t w,
                                   int32_t h);
#endif

#define ZAN_MAX_SURFACES 32

typedef struct ZanHostSlot {
#ifdef ZAN_TEST_ACTION_TRACE
  char kind[32];
#endif
  int active;
  ZanInvarHostVtable vtable;
  zan_invar_texture_ready_fn on_texture_ready;
  zan_invar_composed_fn on_composed;
  void* host_ctx;
} ZanHostSlot;

#ifdef ZAN_TEST_ACTION_TRACE
// Reply callbacks may synchronously issue other requests on the UI thread.
static unsigned int trace_reply_depth;
#endif
static ZanHostSlot g_hosts[ZAN_MAX_SURFACES];

// Implemented in Pion (`src/entry.pion`).
extern int32_t zan_pion_init(void);
extern int32_t zan_pion_attach(const char* kind_cstr, int32_t clear_bg,
                               int32_t lease);
extern int32_t zan_pion_attach_texture(const char* kind_cstr, int32_t pw,
                                       int32_t ph, double scale,
                                       int32_t clear_bg);
extern void* zan_pion_container(int32_t surface_id);
extern void zan_pion_push_snapshot(int32_t surface_id, const char* json_cstr);
extern void zan_pion_invoke_reply(int32_t surface_id,
                                  int64_t req_id,
                                  int32_t ok,
                                  const char* json_cstr);
extern void zan_pion_set_insets(int32_t surface_id,
                                int32_t top_inset,
                                int32_t leading_inset);
extern void zan_pion_set_sidebar_corners(int32_t surface_id,
                                         int32_t top_dip,
                                         int32_t bottom_dip);
extern void zan_pion_detach(int32_t surface_id);
extern void zan_pion_tick(void);
extern void zan_pion_set_host_pump(int32_t active);
extern void zan_pion_put_site_icon(const char* key_cstr,
                                   const char* hash_cstr,
                                   const uint8_t* png_bytes,
                                   int32_t png_len);

typedef void (*ZanPionPanicHook)(const char* msg,
                                 const char* file,
                                 int32_t line);
#ifdef __cplusplus
extern "C" void pion_set_panic_hook(ZanPionPanicHook hook);
#else
extern void pion_set_panic_hook(ZanPionPanicHook hook);
#endif

// Kept in module static memory (NUL-terminated, volatile so the store is never
// elided) alongside the crash-thread stack buffer for minidump inspection.
static volatile char g_zan_pion_panic[256];

static const char* zan_panic_basename(const char* file) {
  if (!file || file[0] == '\0') {
    return "<unknown>";
  }
  const char* base = file;
  for (const char* p = file; *p != '\0'; ++p) {
    if (*p == '/' || *p == '\\') {
      base = p + 1;
    }
  }
  return base[0] != '\0' ? base : "<unknown>";
}

static void zan_panic_append_str(char* dst,
                                 size_t cap,
                                 size_t* pos,
                                 const char* src) {
  if (!src || cap == 0u) {
    return;
  }
  while (*src != '\0' && *pos + 1u < cap) {
    dst[(*pos)++] = *src++;
  }
}

static void zan_panic_append_i32(char* dst,
                                 size_t cap,
                                 size_t* pos,
                                 int32_t value) {
  if (cap == 0u) {
    return;
  }
  uint32_t mag;
  if (value < 0) {
    if (*pos + 1u < cap) {
      dst[(*pos)++] = '-';
    }
    mag = (uint32_t)(-(value + 1)) + 1u;
  } else {
    mag = (uint32_t)value;
  }
  char digits[12];
  size_t n = 0;
  do {
    digits[n++] = (char)('0' + (mag % 10u));
    mag /= 10u;
  } while (mag > 0u);
  while (n > 0u && *pos + 1u < cap) {
    dst[(*pos)++] = digits[--n];
  }
}

static size_t zan_bridge_format_pion_panic(char* dst,
                                           size_t cap,
                                           const char* msg,
                                           const char* file,
                                           int32_t line) {
  if (!dst || cap == 0u) {
    return 0u;
  }
  size_t pos = 0;
  zan_panic_append_str(dst, cap, &pos, zan_panic_basename(file));
  zan_panic_append_str(dst, cap, &pos, ":");
  zan_panic_append_i32(dst, cap, &pos, line);
  zan_panic_append_str(dst, cap, &pos, ": ");
  zan_panic_append_str(dst, cap, &pos, msg ? msg : "<null>");
  dst[pos] = '\0';
  return pos;
}

static void zan_bridge_on_pion_panic(const char* msg,
                                     const char* file,
                                     int32_t line) {
  char stack_panic[256];
  const size_t len = zan_bridge_format_pion_panic(
      stack_panic, sizeof(stack_panic), msg, file, line);
  for (size_t i = 0; i <= len; ++i) {
    g_zan_pion_panic[i] = stack_panic[i];
  }
#if defined(_WIN32)
  OutputDebugStringA(stack_panic);
  // Match Chromium `base/immediate_crash.h`: raise EXCEPTION_BREAKPOINT
  // (0x80000003) so Crashpad's SetUnhandledExceptionFilter captures a minidump
  // instead of MSVC UCRT abort()'s int 0x29 (__fastfail), which bypasses
  // Crashpad and triggers a multi-minute WER freeze.
  __debugbreak();
#if defined(__clang__) || defined(__GNUC__)
  __builtin_trap();
#else
  for (;;) {
    __debugbreak();
  }
#endif
#endif
}

static char* copy_n_cstr(const char* ptr, uint32_t len) {
  char* buf = (char*)malloc((size_t)len + 1u);
  if (!buf) {
    return NULL;
  }
  if (ptr && len > 0u) {
    memcpy(buf, ptr, (size_t)len);
  }
  buf[len] = '\0';
  return buf;
}

#if defined(__APPLE__) || defined(_WIN32)
static int32_t zan_bridge_on_invar_unhandled_key(int32_t wid,
                                                 int32_t keycode,
                                                 int32_t mods,
                                                 void* context) {
  (void)context;
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || !g_hosts[wid].active ||
      !g_hosts[wid].vtable.on_unhandled_key) {
    return 0;
  }
  void* ctx = g_hosts[wid].host_ctx;
  if ((g_hosts[wid].vtable.host_flags &
       ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES) == 0u) {
#if defined(__APPLE__)
    // Legacy macOS host (host_flags == 0): invoke and discard return register
    // so uninitialized w0 from a `void` callback cannot swallow Cmd shortcuts.
    (void)g_hosts[wid].vtable.on_unhandled_key(ctx, (uint32_t)keycode,
                                               (uint32_t)mods);
#endif
    return 0;
  }
  int32_t (*cb)(void*, uint32_t, uint32_t) =
      g_hosts[wid].vtable.on_unhandled_key;
  return cb(ctx, (uint32_t)keycode, (uint32_t)mods) != 0 ? 1 : 0;
}
#endif

#if defined(__APPLE__) && defined(ZAN_REMOTE)
// Legacy void callback adapter for older hosts whose `vtable.host_flags` does
// not set `ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES`. Ignores the return
// register so garbage in w0 cannot swallow AppKit Cmd shortcuts.
static void zan_bridge_on_invar_unhandled_key_void(int32_t wid,
                                                   int32_t keycode,
                                                   int32_t mods) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || !g_hosts[wid].active ||
      !g_hosts[wid].vtable.on_unhandled_key) {
    return;
  }
  void* ctx = g_hosts[wid].host_ctx;
  (void)g_hosts[wid].vtable.on_unhandled_key(ctx, (uint32_t)keycode,
                                             (uint32_t)mods);
}
#endif

#if defined(_WIN32) && !defined(ZAN_REMOTE)
static int g_unhandled_key_handler_registered = 0;

static void maybe_register_unhandled_key_handler(
    const ZanInvarHostVtable* vt) {
  if (!g_unhandled_key_handler_registered && vt && vt->on_unhandled_key &&
      (vt->host_flags & ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES) != 0u) {
    g_unhandled_key_handler_registered = 1;
    mb_embed_set_unhandled_key_handler(zan_bridge_on_invar_unhandled_key, NULL);
  }
}
#endif

ZAN_INVAR_EXPORT int32_t zan_invar_init(uint32_t abi_version) {
  if (abi_version != ZAN_INVAR_ABI_VERSION) {
    return -1;
  }
  memset(g_hosts, 0, sizeof(g_hosts));
#if defined(_WIN32) && !defined(ZAN_REMOTE)
  g_unhandled_key_handler_registered = 0;
#endif
  pion_set_panic_hook(zan_bridge_on_pion_panic);
  int32_t ok = zan_pion_init();
#if defined(__APPLE__) && !defined(ZAN_REMOTE)
  if (ok > 0) {
    mb_embed_set_unhandled_key_handler(zan_bridge_on_invar_unhandled_key, NULL);
  }
#endif
  return ok;
}

#if defined(_WIN32) && !defined(ZAN_REMOTE)
static int g_tex_ready_registered = 0;

static void zan_bridge_on_invar_texture_ready(
    int32_t wid, int32_t slot_idx, void* nt_handle, uint64_t gen, int32_t pw,
    int32_t ph, uint64_t frame_serial) {
  if (wid <= 0 || wid >= ZAN_MAX_SURFACES || !g_hosts[wid].active ||
      !g_hosts[wid].on_texture_ready) {
    (void)mb_embed_release_texture_slot(wid, slot_idx, gen, frame_serial);
    return;
  }
  g_hosts[wid].on_texture_ready(g_hosts[wid].host_ctx, wid, slot_idx, nt_handle,
                                gen, pw, ph, frame_serial);
}

static int zan_bridge_verify_adapter_luid(uint32_t expected_luid_low,
                                          int32_t expected_luid_high) {
  if ((expected_luid_low == 0u && expected_luid_high == 0) ||
      mb_render_is_software_fallback()) {
    return 0;
  }
  ID3D11Device* d3d = (ID3D11Device*)mb_render_device_acquire(NULL);
  if (!d3d) return 0;
  static const GUID kIidDxgiDevice = {
      0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}};
  static const GUID kIidDxgiAdapter1 = {
      0x29038f61, 0x3839, 0x4626, {0x91, 0xfd, 0x08, 0x68, 0x79, 0x01, 0x1a, 0x05}};
  IDXGIDevice* xdev = NULL;
  IDXGIAdapter* adapter = NULL;
  IDXGIAdapter1* a1 = NULL;
  DXGI_ADAPTER_DESC1 desc;
  memset(&desc, 0, sizeof(desc));
  int ok = 0;
  if (SUCCEEDED(d3d->lpVtbl->QueryInterface(d3d, &kIidDxgiDevice, (void**)&xdev)) &&
      xdev && SUCCEEDED(xdev->lpVtbl->GetAdapter(xdev, &adapter)) && adapter &&
      SUCCEEDED(adapter->lpVtbl->QueryInterface(adapter, &kIidDxgiAdapter1,
                                                (void**)&a1)) &&
      a1 && SUCCEEDED(a1->lpVtbl->GetDesc1(a1, &desc)) &&
      (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
    ok = ((uint32_t)desc.AdapterLuid.LowPart == expected_luid_low &&
          (int32_t)desc.AdapterLuid.HighPart == expected_luid_high);
  }
  if (a1) a1->lpVtbl->Release(a1);
  if (adapter) adapter->lpVtbl->Release(adapter);
  if (xdev) xdev->lpVtbl->Release(xdev);
  d3d->lpVtbl->Release(d3d);
  return ok;
}
#endif

ZAN_INVAR_EXPORT int32_t zan_invar_attach_ex(const char* surface_kind,
                                             uint32_t kind_len,
                                             int32_t clear_bg,
                                             int32_t flags,
                                             const ZanInvarHostVtable* vtable,
                                             void* host_ctx) {
  if (!vtable || vtable->struct_size < sizeof(ZanInvarHostVtable)) {
    return -1;
  }
  char* kind_cstr = copy_n_cstr(surface_kind ? surface_kind : "sidebar",
                                surface_kind ? kind_len : 7u);
  if (!kind_cstr) {
    return -1;
  }
  // A Peek rail's lease is its host's token, which the host passes as its
  // context: 1 to INT32_MAX, never an address, and it hears its surface
  // through invoke_json (a rail without either is refused). No other kind
  // has one: its context stays here.
  int32_t lease = 0;
  if (strcmp(kind_cstr, "peek_rail") == 0) {
    const uintptr_t token = (uintptr_t)host_ctx;
    if (token == 0 || token > (uintptr_t)INT32_MAX || !vtable->invoke_json) {
      free(kind_cstr);
      return -1;
    }
    lease = (int32_t)token;
  }
  // Backward-compatibility guard: a newer UI DLL may run on an older M160
  // engine that still calls `zan_invar_attach("context_menu")` instead of
  // `zan_invar_attach_ex(..., ZAN_INVAR_EMBED_NON_ACTIVATING)`.
  const int32_t effective_flags =
      flags | (strcmp(kind_cstr, "context_menu") == 0
                   ? ZAN_INVAR_EMBED_NON_ACTIVATING
                   : 0);
  int32_t sid = zan_pion_attach(kind_cstr, clear_bg, lease);
  if (sid <= 0 || sid >= ZAN_MAX_SURFACES) {
    if (sid >= ZAN_MAX_SURFACES) {
      zan_pion_detach(sid);
    }
    free(kind_cstr);
    return -1;
  }
  // The slot starts clean before any surface state goes into it, so nothing a
  // previous surface left (a callback, a platform handle) outlives its detach
  // or Invar close and nothing set for this one is cleared again.
  memset(&g_hosts[sid], 0, sizeof(g_hosts[sid]));
#ifdef ZAN_TEST_ACTION_TRACE
  snprintf(g_hosts[sid].kind, sizeof(g_hosts[sid].kind), "%.*s",
           surface_kind ? (int)kind_len : 7, surface_kind ? surface_kind : "sidebar");
#endif
#if defined(_WIN32) || defined(__APPLE__)
  if (effective_flags != 0) {
#ifdef ZAN_REMOTE
    iv_remote_flags(sid, effective_flags);
#else
    mb_embed_set_flags(sid, effective_flags);
#endif
  }
#else
  (void)effective_flags;
#endif
  free(kind_cstr);
  g_hosts[sid].active = 1;
  g_hosts[sid].vtable = *vtable;
  g_hosts[sid].host_ctx = host_ctx;
#if defined(_WIN32) && !defined(ZAN_REMOTE)
  maybe_register_unhandled_key_handler(vtable);
#endif
  return sid;
}

ZAN_INVAR_EXPORT int32_t zan_invar_attach(const char* surface_kind,
                                          uint32_t kind_len,
                                          int32_t clear_bg,
                                          const ZanInvarHostVtable* vtable,
                                          void* host_ctx) {
  return zan_invar_attach_ex(surface_kind, kind_len, clear_bg, 0, vtable,
                             host_ctx);
}

// Transparent, with an opaque chain of its own while DirectComposition is
// unavailable (Invar `embed_attach(clear_bg, opaque_fallback)`). The first
// frame's `on_before_frame` reports which, and so does each later change.
ZAN_INVAR_EXPORT int32_t zan_invar_attach_composited(
    const char* surface_kind,
    uint32_t kind_len,
    const ZanInvarHostVtable* vtable,
    void* host_ctx,
    zan_invar_composed_fn on_composed) {
  if (!on_composed) {
    return -1;
  }
  int32_t sid = zan_invar_attach(surface_kind, kind_len, 2, vtable, host_ctx);
  if (sid > 0) {
    g_hosts[sid].on_composed = on_composed;
  }
  return sid;
}

#if defined(_WIN32) && !defined(ZAN_REMOTE)
ZAN_INVAR_EXPORT int32_t zan_invar_attach_texture(
    const char* surface_kind, uint32_t kind_len, int32_t pw, int32_t ph,
    double scale, int32_t clear_bg, uint32_t expected_luid_low,
    int32_t expected_luid_high, const ZanInvarTextureVtable* vtable,
    void* host_ctx) {
  if (!surface_kind || !vtable ||
      vtable->struct_size < sizeof(ZanInvarTextureVtable) ||
      !vtable->on_texture_ready ||
      !zan_bridge_verify_adapter_luid(expected_luid_low, expected_luid_high)) {
    return -1;
  }
  char* kind_cstr = copy_n_cstr(surface_kind, kind_len);
  if (!kind_cstr) return -1;
  int32_t sid = zan_pion_attach_texture(kind_cstr, pw, ph, scale, clear_bg);
  free(kind_cstr);
  if (sid <= 0 || sid >= ZAN_MAX_SURFACES) return -1;
  memset(&g_hosts[sid], 0, sizeof(g_hosts[sid]));
#ifdef ZAN_TEST_ACTION_TRACE
  snprintf(g_hosts[sid].kind, sizeof(g_hosts[sid].kind), "%.*s",
           (int)kind_len, surface_kind);
#endif
  g_hosts[sid].active = 1;
  g_hosts[sid].vtable = vtable->base;
  g_hosts[sid].on_texture_ready = vtable->on_texture_ready;
  g_hosts[sid].host_ctx = host_ctx;
  maybe_register_unhandled_key_handler(&vtable->base);
  if (!g_tex_ready_registered) {
    g_tex_ready_registered = 1;
    mb_embed_set_texture_ready_callback(zan_bridge_on_invar_texture_ready);
  }
  return sid;
}

ZAN_INVAR_EXPORT void zan_invar_resize_texture(int32_t sid, int32_t pw,
                                               int32_t ph, double scale) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    mb_embed_resize_texture(sid, pw, ph, scale);
}

ZAN_INVAR_EXPORT void zan_invar_set_texture_visible(int32_t sid, int32_t vis) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    mb_embed_set_texture_visible(sid, vis);
}

ZAN_INVAR_EXPORT int32_t zan_invar_release_texture_slot(
    int32_t sid, int32_t slot, uint64_t gen, uint64_t serial) {
  return mb_embed_release_texture_slot(sid, slot, gen, serial);
}

ZAN_INVAR_EXPORT void zan_invar_inject_key(int32_t sid,
                                           int32_t code,
                                           int32_t mods,
                                           int32_t is_up) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    mb_embed_inject_key(sid, code, mods, is_up);
}

ZAN_INVAR_EXPORT int32_t zan_invar_inject_vk(int32_t sid,
                                             uint32_t vk,
                                             uint32_t lparam,
                                             int32_t is_up) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    return mb_embed_inject_vk(sid, vk, lparam, is_up);
  return 0;
}

ZAN_INVAR_EXPORT void zan_invar_inject_text(int32_t sid,
                                            int32_t kind,
                                            const uint16_t* utf16,
                                            int32_t len,
                                            int32_t sel_start,
                                            int32_t sel_len) {
  if (len < 0 || (len > 0 && !utf16))
    return;
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    mb_embed_inject_text(sid, kind, utf16, len, sel_start, sel_len);
}

ZAN_INVAR_EXPORT void zan_invar_inject_focus(int32_t sid, int32_t focused) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    mb_embed_inject_focus(sid, focused);
}

ZAN_INVAR_EXPORT int32_t zan_invar_get_ime_state(int32_t sid,
                                                 int32_t* active,
                                                 double* x,
                                                 double* y,
                                                 double* w,
                                                 double* h) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    return mb_embed_get_ime_state(sid, active, x, y, w, h);
  return 0;
}

ZAN_INVAR_EXPORT int32_t zan_invar_get_ime_action(int32_t sid) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    return mb_embed_get_ime_action(sid);
  return 0;
}

ZAN_INVAR_EXPORT void zan_invar_inject_pointer(int32_t sid, int32_t kind,
                                               double x, double y,
                                               int32_t button) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    mb_embed_inject_pointer(sid, kind, x, y, button);
}

ZAN_INVAR_EXPORT void zan_invar_inject_wheel(int32_t sid, double x, double y,
                                             double dx, double dy,
                                             int32_t mods) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    mb_embed_inject_wheel(sid, x, y, dx, dy, mods);
}

ZAN_INVAR_EXPORT int32_t zan_invar_get_cursor(int32_t sid) {
  if (sid > 0 && sid < ZAN_MAX_SURFACES && g_hosts[sid].active)
    return mb_embed_get_cursor(sid);
  return 0;
}

ZAN_INVAR_EXPORT void zan_invar_set_preferred_adapter_luid(uint32_t low_part,
                                                           int32_t high_part) {
  mb_render_set_preferred_adapter_luid(low_part, high_part);
}

ZAN_INVAR_EXPORT int32_t zan_invar_warm_embed_sync(void) {
  return (int32_t)mb_render_warm_embed_sync();
}

ZAN_INVAR_EXPORT int32_t zan_invar_warm_embed_status(void) {
  return (int32_t)mb_render_warm_embed_status();
}

ZAN_INVAR_EXPORT int32_t zan_invar_warm_embed_wait(void) {
  return (int32_t)mb_render_warm_embed_wait();
}

ZAN_INVAR_EXPORT void zan_invar_warm_embed_discard(void) {
  mb_render_warm_embed_discard();
}
#endif

ZAN_INVAR_EXPORT void* zan_invar_native_view(int32_t surface_id) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return NULL;
  }
  return zan_pion_container(surface_id);
}

ZAN_INVAR_EXPORT void zan_invar_push_snapshot(int32_t surface_id,
                             const char* json,
                             uint32_t json_len) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active || !json) {
    return;
  }
  char* copy = copy_n_cstr(json, json_len);
  if (!copy) {
    return;
  }
  zan_pion_push_snapshot(surface_id, copy);
  free(copy);
}

ZAN_INVAR_EXPORT void zan_invar_invoke_reply(int32_t surface_id,
                            uint64_t req_id,
                            int32_t ok,
                            const char* json,
                            uint32_t json_len) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return;
  }
  char* copy = copy_n_cstr(json ? json : "null", json ? json_len : 4u);
  if (!copy) {
    return;
  }
#ifdef ZAN_TEST_ACTION_TRACE
  ++trace_reply_depth;
#endif
  zan_pion_invoke_reply(surface_id, (int64_t)req_id, ok, copy);
#ifdef ZAN_TEST_ACTION_TRACE
  --trace_reply_depth;
#endif
  free(copy);
}

ZAN_INVAR_EXPORT void zan_invar_set_insets(int32_t surface_id,
                          int32_t top_inset,
                          int32_t leading_inset) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return;
  }
  zan_pion_set_insets(surface_id, top_inset, leading_inset);
}

ZAN_INVAR_EXPORT void zan_invar_set_sidebar_corners(int32_t surface_id,
                                                    int32_t top_dip,
                                                    int32_t bottom_dip) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return;
  }
  zan_pion_set_sidebar_corners(surface_id, top_dip > 0 ? top_dip : 0,
                               bottom_dip > 0 ? bottom_dip : 0);
}

ZAN_INVAR_EXPORT void zan_invar_detach(int32_t surface_id) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES) {
    return;
  }
  // Clear host vtable BEFORE calling into Pion teardown so no callback can
  // reach a destroyed C++ ZanInvarSidebar instance.
  memset(&g_hosts[surface_id], 0, sizeof(g_hosts[surface_id]));
  zan_pion_detach(surface_id);
}

#ifndef ZAN_REMOTE
// The receipt of a surface's next frame presented, Invar's own (a surface
// id is its window id): asked only of a surface attached here, told through
// the one callback set (the ticket is unique in the process).
ZAN_INVAR_EXPORT void zan_invar_set_presented_callback(
    zan_invar_presented_fn fn) {
#if defined(ZAN_HAS_PRESENTED)
  mb_embed_set_presented_callback(fn);
#else
  (void)fn;
#endif
}

ZAN_INVAR_EXPORT uint64_t zan_invar_request_presented(int32_t surface_id) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return 0;
  }
#if defined(ZAN_HAS_PRESENTED)
  return mb_embed_request_presented(surface_id);
#else
  return 0;
#endif
}

ZAN_INVAR_EXPORT void zan_invar_cancel_presented(int32_t surface_id,
                                                 uint64_t ticket) {
#if defined(ZAN_HAS_PRESENTED)
  if (surface_id > 0 && surface_id < ZAN_MAX_SURFACES) {
    mb_embed_cancel_presented(surface_id, ticket);
  }
#else
  (void)surface_id;
  (void)ticket;
#endif
}

ZAN_INVAR_EXPORT void zan_invar_set_prepared_callback(
    zan_invar_prepared_fn fn) {
#if defined(_WIN32)
  mb_embed_set_prepared_callback(fn);
#else
  (void)fn;
#endif
}

ZAN_INVAR_EXPORT uint64_t zan_invar_prepare_show(int32_t surface_id) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return 0;
  }
#if defined(_WIN32)
  return mb_embed_prepare_show(surface_id);
#else
  return 0;
#endif
}

ZAN_INVAR_EXPORT void zan_invar_cancel_prepare(int32_t surface_id,
                                               uint64_t ticket) {
#if defined(_WIN32)
  if (surface_id > 0 && surface_id < ZAN_MAX_SURFACES && ticket != 0) {
    mb_embed_cancel_prepare(surface_id, ticket);
  }
#else
  (void)surface_id;
  (void)ticket;
#endif
}

ZAN_INVAR_EXPORT void zan_invar_tick(void) {
  zan_pion_tick();
}

ZAN_INVAR_EXPORT int32_t zan_invar_present_now(int32_t surface_id) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return 0;
  }
#if defined(_WIN32) || defined(__APPLE__)
  return mb_embed_present_now(surface_id);
#else
  return 0;
#endif
}

ZAN_INVAR_EXPORT int32_t zan_invar_clear_visual(int32_t surface_id) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return 0;
  }
#if defined(_WIN32) || defined(__APPLE__)
  return mb_embed_clear_visual(surface_id);
#else
  return 0;
#endif
}

ZAN_INVAR_EXPORT int32_t zan_invar_present_now_ex(int32_t surface_id,
                                                  uint32_t flags) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return 0;
  }
#if defined(_WIN32) || defined(__APPLE__)
  return mb_embed_present_now_ex(surface_id, flags);
#else
  (void)flags;
  return 0;
#endif
}

ZAN_INVAR_EXPORT int32_t zan_invar_set_root_cloaked(int32_t surface_id,
                                                    int32_t cloaked) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return 0;
  }
#if defined(_WIN32) || defined(__APPLE__)
  return mb_embed_set_root_cloaked(surface_id, cloaked);
#else
  (void)cloaked;
  return 0;
#endif
}

ZAN_INVAR_EXPORT int32_t zan_invar_set_bounds(int32_t surface_id,
                                              int32_t x,
                                              int32_t y,
                                              int32_t w,
                                              int32_t h) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return 0;
  }
#if defined(_WIN32) || defined(__APPLE__)
  return mb_embed_set_bounds(surface_id, x, y, w, h);
#else
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  return 0;
#endif
}

ZAN_INVAR_EXPORT void zan_invar_set_host_pump(int32_t active) {
  zan_pion_set_host_pump(active);
}

#if defined(_WIN32)
ZAN_INVAR_EXPORT int32_t zan_invar_needs_frame(void) {
  return mb_embed_needs_frame();
}
#endif

#endif

static int zan_rail_in_place_dev_override_enabled(void) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* env = getenv("ZAN_RAIL_IN_PLACE_DEV");
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
  return env != NULL && strcmp(env, "1") == 0;
}

static int zan_rail_in_place_cap_enabled(void) {
  return ZAN_RAIL_IN_PLACE_RELEASED || zan_rail_in_place_dev_override_enabled();
}

ZAN_INVAR_EXPORT uint32_t zan_invar_capabilities(void) {
  uint32_t caps =
         ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_HOST_PUMP |
         ZAN_INVAR_CAP_SITE_ICON | ZAN_INVAR_CAP_PEEK_RAIL |
         ZAN_INVAR_CAP_PEEK_HEADER | ZAN_INVAR_CAP_PEEK_ARC_RAIL |
         ZAN_INVAR_CAP_OMNIBOX_DELTA |
         ZAN_INVAR_CAP_DRAG_CARD | ZAN_INVAR_CAP_EMPTY_NTP |
         ZAN_INVAR_CAP_LITTLE_ZAN_BAR | ZAN_INVAR_CAP_TOP_TOOLBAR |
         ZAN_INVAR_CAP_LAZY_BOOST_CSS | ZAN_INVAR_CAP_SPLIT_HEADER |
         ZAN_INVAR_CAP_SPACE_TIP | ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL |
         ZAN_INVAR_CAP_FOLDER_DELETE_ASK | ZAN_INVAR_CAP_DOWNLOAD_FLIGHT |
         ZAN_INVAR_CAP_DRM_CONTAINER | ZAN_INVAR_CAP_DOWNLOAD_HOLD |
         ZAN_INVAR_CAP_SYNC | ZAN_INVAR_CAP_PEEK_BAR |
         ZAN_INVAR_CAP_PERMISSION_PROMPT | ZAN_INVAR_CAP_LIVE_PAGES |
         ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN | ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN
#if defined(ZAN_HAS_PRESENTED)
         | ZAN_INVAR_CAP_PRESENTED | ZAN_INVAR_CAP_PRESENT_NOW
#endif
#if defined(_WIN32)
         | ZAN_INVAR_CAP_TEXTURE_SURFACE | ZAN_INVAR_CAP_FRAME_DEMAND |
         ZAN_INVAR_CAP_TEXTURE_TEXT_INPUT
#if !defined(ZAN_REMOTE)
         | ZAN_INVAR_CAP_PREPARE_SHOW
#endif
#endif
      ;
  if (zan_rail_in_place_cap_enabled()) {
    caps |= ZAN_INVAR_CAP_RAIL_IN_PLACE;
  }
  return caps;
}

ZAN_INVAR_EXPORT void zan_invar_put_site_icon(const char* key_utf8,
                                              uint32_t key_len,
                                              const char* hash_utf8,
                                              uint32_t hash_len,
                                              const uint8_t* png_bytes,
                                              uint32_t png_len) {
  // Reject empty keys or oversized payloads (> 256 KiB) so malformed host data
  // cannot stall icon decoding on the UI thread or bloat the 512-slot cache.
  if (!key_utf8 || key_len == 0u || png_len > (256u * 1024u)) {
    return;
  }
  if (png_len > 0u && !png_bytes) {
    return;
  }
  char* key_cstr = copy_n_cstr(key_utf8, key_len);
  char* hash_cstr = copy_n_cstr(hash_utf8 ? hash_utf8 : "",
                                hash_utf8 ? hash_len : 0u);
  if (key_cstr && hash_cstr) {
    zan_pion_put_site_icon(key_cstr, hash_cstr, png_bytes, (int32_t)png_len);
  }
  free(key_cstr);
  free(hash_cstr);
}

// ---- Pion -> Chromium Host callbacks ----

#ifdef ZAN_REMOTE
static int zan_remote_defer_invoke(int32_t sid, const ZanHostSlot* closed,
                                   uint64_t req_id, const char* method,
                                   int32_t method_len, const char* params,
                                   int32_t params_len);
#endif

void zan_bridge_invoke_json(int32_t surface_id,
                            int64_t req_id,
                            const char* method_utf8,
                            int32_t method_len,
                            const char* params_utf8,
                            int32_t params_len) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active || !g_hosts[surface_id].vtable.invoke_json) {
    return;
  }
#ifdef ZAN_TEST_ACTION_TRACE
  const char* destination = getenv("ZAN_TEST_ACTION_TRACE_FILE");
  if (destination && method_utf8 && method_len > 0) {
    FILE* trace = fopen(destination, "ab");
    if (trace) {
      fprintf(trace, "%s\t%s\t%.*s\n", g_hosts[surface_id].kind,
              trace_reply_depth ? "reply" : "direct", method_len, method_utf8);
      fclose(trace);
    }
  }
#endif
#ifdef ZAN_REMOTE
  if (zan_remote_defer_invoke(surface_id, NULL, (uint64_t)req_id, method_utf8,
                              method_len, params_utf8, params_len)) {
    return;
  }
#endif
  g_hosts[surface_id].vtable.invoke_json(
      g_hosts[surface_id].host_ctx, (uint64_t)req_id,
      method_utf8 ? method_utf8 : "",
      method_len > 0 ? (uint32_t)method_len : 0u,
      params_utf8 ? params_utf8 : "{}",
      params_len > 0 ? (uint32_t)params_len : 0u);
}

// Called from the surface's own `on_before_frame`, before that frame is drawn.
void zan_bridge_composed(int32_t surface_id, int32_t composed) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active || !g_hosts[surface_id].on_composed) {
    return;
  }
  g_hosts[surface_id].on_composed(g_hosts[surface_id].host_ctx, surface_id,
                                  composed ? 1 : 0);
}

// Invar closed `surface_id` (not the host's detach, which clears the entry
// itself first): its host entry let go of first, then that host told through
// the callback kept from it (`method` empty: nothing told). Nothing of the
// entry is touched after the call, so a host that attaches again in it,
// taking the same id, keeps what it set.
void zan_bridge_surface_closed(int32_t surface_id,
                               const char* method_utf8,
                               int32_t method_len,
                               const char* params_utf8,
                               int32_t params_len) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES) {
    return;
  }
  const ZanHostSlot kept = g_hosts[surface_id];
  memset(&g_hosts[surface_id], 0, sizeof(g_hosts[surface_id]));
  if (!kept.active || !kept.vtable.invoke_json || !method_utf8 ||
      method_len <= 0) {
    return;
  }
#ifdef ZAN_REMOTE
  if (zan_remote_defer_invoke(surface_id, &kept, 0u, method_utf8, method_len,
                              params_utf8, params_len)) {
    return;
  }
#endif
  kept.vtable.invoke_json(kept.host_ctx, 0u, method_utf8, (uint32_t)method_len,
                          params_utf8 ? params_utf8 : "{}",
                          params_len > 0 ? (uint32_t)params_len : 0u);
}

void zan_bridge_set_drag_rect(int32_t surface_id,
                              double x,
                              double y,
                              double w,
                              double h) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active ||
      !g_hosts[surface_id].vtable.set_drag_rects) {
    return;
  }
  ZanInvarRect r;
  r.x = (float)x;
  r.y = (float)y;
  r.w = (float)w;
  r.h = (float)h;
  g_hosts[surface_id].vtable.set_drag_rects(g_hosts[surface_id].host_ctx, &r,
                                            (w > 0.0 && h > 0.0) ? 1u : 0u);
}

void zan_bridge_set_drag_rects2(int32_t surface_id,
                                double x0,
                                double y0,
                                double w0,
                                double h0,
                                double x1,
                                double y1,
                                double w1,
                                double h1) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active ||
      !g_hosts[surface_id].vtable.set_drag_rects) {
    return;
  }
  ZanInvarRect rects[2] = {0};
  uint32_t count = 0;
  if (w0 > 0.0 && h0 > 0.0 && isfinite(x0) && isfinite(y0) && isfinite(w0) &&
      isfinite(h0)) {
    rects[count++] = (ZanInvarRect){(float)x0, (float)y0, (float)w0, (float)h0};
  }
  if (w1 > 0.0 && h1 > 0.0 && isfinite(x1) && isfinite(y1) && isfinite(w1) &&
      isfinite(h1)) {
    rects[count++] = (ZanInvarRect){(float)x1, (float)y1, (float)w1, (float)h1};
  }
  g_hosts[surface_id].vtable.set_drag_rects(g_hosts[surface_id].host_ctx, rects,
                                            count);
}

void zan_bridge_set_drag_rects3(int32_t surface_id,
                                double x0,
                                double y0,
                                double w0,
                                double h0,
                                double x1,
                                double y1,
                                double w1,
                                double h1,
                                double x2,
                                double y2,
                                double w2,
                                double h2) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active ||
      !g_hosts[surface_id].vtable.set_drag_rects) {
    return;
  }
  ZanInvarRect rects[3] = {0};
  uint32_t count = 0;
  if (w0 > 0.0 && h0 > 0.0 && isfinite(x0) && isfinite(y0) && isfinite(w0) &&
      isfinite(h0)) {
    rects[count++] = (ZanInvarRect){(float)x0, (float)y0, (float)w0, (float)h0};
  }
  if (w1 > 0.0 && h1 > 0.0 && isfinite(x1) && isfinite(y1) && isfinite(w1) &&
      isfinite(h1)) {
    rects[count++] = (ZanInvarRect){(float)x1, (float)y1, (float)w1, (float)h1};
  }
  if (w2 > 0.0 && h2 > 0.0 && isfinite(x2) && isfinite(y2) && isfinite(w2) &&
      isfinite(h2)) {
    rects[count++] = (ZanInvarRect){(float)x2, (float)y2, (float)w2, (float)h2};
  }
  g_hosts[surface_id].vtable.set_drag_rects(g_hosts[surface_id].host_ctx, rects,
                                            count);
}

// Clip each hole to each remaining strip. Only the middle band needs
// left/right pieces, so the output stays disjoint (at most 4 * 4 strips).
static void subtract_drag_hole(ZanInvarRect* rects, uint32_t* count,
                               uint32_t cap, double x, double y,
                               double w, double h) {
  ZanInvarRect input[4];
  if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) ||
      !isfinite(x + w) || !isfinite(y + h) || *count > 4 || *count > cap / 4) {
    *count = 0;
    return;
  }
  const uint32_t n = *count;
  memcpy(input, rects, n * sizeof(*rects));
  *count = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const ZanInvarRect r = input[i];
    const double end_x = (double)r.x + r.w;
    const double end_y = (double)r.y + r.h;
    const double left = x < r.x ? r.x : x;
    const double top = y < r.y ? r.y : y;
    const double right = x + w > end_x ? end_x : x + w;
    const double bottom = y + h > end_y ? end_y : y + h;
    if (right <= left || bottom <= top) {
      rects[(*count)++] = r;
      continue;
    }
    if (top > r.y)
      rects[(*count)++] = (ZanInvarRect){r.x, r.y, r.w, (float)(top - r.y)};
    if (bottom < end_y)
      rects[(*count)++] = (ZanInvarRect){r.x, (float)bottom, r.w,
                                         (float)(end_y - bottom)};
    if (left > r.x)
      rects[(*count)++] = (ZanInvarRect){r.x, (float)top,
                                         (float)(left - r.x), (float)(bottom - top)};
    if (right < end_x)
      rects[(*count)++] = (ZanInvarRect){(float)right, (float)top,
                                         (float)(end_x - right), (float)(bottom - top)};
  }
}

// Invalid geometry clears the previous regions so controls never become captions.
void zan_bridge_set_drag_around_rects(int32_t surface_id,
                                      double view_w, double view_h,
                                      double x1, double y1, double w1, double h1,
                                      double x2, double y2, double w2, double h2) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active ||
      !g_hosts[surface_id].vtable.set_drag_rects) {
    return;
  }
  ZanInvarRect rects[16] = {0};
  uint32_t count = 0;
  if (isfinite(view_w) && isfinite(view_h) && view_w > 0 && view_h > 0 &&
      view_w <= INT32_MAX && view_h <= INT32_MAX) {
    rects[count++] = (ZanInvarRect){0, 0, (float)view_w, (float)view_h};
    subtract_drag_hole(rects, &count, 16, x1, y1, w1, h1);
    subtract_drag_hole(rects, &count, 16, x2, y2, w2, h2);
  }
  g_hosts[surface_id].vtable.set_drag_rects(g_hosts[surface_id].host_ctx,
                                             rects, count);
}

void zan_bridge_set_drag_around_rect(int32_t surface_id,
                                     double view_w, double view_h,
                                     double x, double y, double w, double h) {
  zan_bridge_set_drag_around_rects(surface_id, view_w, view_h, x, y, w, h,
                                   0, 0, 0, 0);
}

#if !(defined(_WIN32) && defined(MUI_LANGUAGE_NAME))
static const char* zan_getenv_quiet(const char* name) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* val = getenv(name);
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
  return val;
}
#endif

static void zan_copy_locale_ascii(char* dst, size_t cap, const char* src) {
  if (!dst || cap == 0u) {
    return;
  }
  size_t pos = 0;
  if (src) {
    while (src[pos] != '\0' && pos + 1u < cap) {
      dst[pos] = src[pos];
      ++pos;
    }
  }
  dst[pos] = '\0';
}

// Detects the OS preferred UI language (or `ZAN_UI_LOCALE` override) without
// touching Chromium C++ (`engine/`). Called once on the UI thread during
// `zan_pion_init`.
const char* zan_bridge_system_locale(void) {
#if defined(_MSC_VER)
  static __declspec(thread) char g_locale[64];
#else
  static _Thread_local char g_locale[64];
#endif
  g_locale[0] = '\0';

#if defined(_WIN32) && defined(MUI_LANGUAGE_NAME)
  char env_buf[128];
  DWORD env_n = GetEnvironmentVariableA("ZAN_UI_LOCALE", env_buf,
                                        (DWORD)sizeof(env_buf));
  if (env_n > 0 && env_n < (DWORD)sizeof(env_buf) && env_buf[0] != '\0') {
    zan_copy_locale_ascii(g_locale, sizeof(g_locale), env_buf);
    return g_locale;
  }
#else
  const char* override_tag = zan_getenv_quiet("ZAN_UI_LOCALE");
  if (override_tag && override_tag[0] != '\0') {
    zan_copy_locale_ascii(g_locale, sizeof(g_locale), override_tag);
    return g_locale;
  }
#endif

#if defined(__APPLE__)
  typedef const void* (*cf_copy_langs_fn)(void);
  typedef long (*cf_array_count_fn)(const void*);
  typedef const void* (*cf_array_value_fn)(const void*, long);
  typedef unsigned char (*cf_string_cstr_fn)(const void*, char*, long, uint32_t);
  typedef void (*cf_release_fn)(const void*);

  void* self_handle = dlopen(NULL, RTLD_LAZY);
  if (self_handle) {
    cf_copy_langs_fn copy_langs = NULL;
    cf_array_count_fn arr_count = NULL;
    cf_array_value_fn arr_value = NULL;
    cf_string_cstr_fn str_cstr = NULL;
    cf_release_fn cf_release = NULL;
    void* sym = NULL;

    sym = dlsym(self_handle, "CFLocaleCopyPreferredLanguages");
    memcpy(&copy_langs, &sym, sizeof(copy_langs));
    sym = dlsym(self_handle, "CFArrayGetCount");
    memcpy(&arr_count, &sym, sizeof(arr_count));
    sym = dlsym(self_handle, "CFArrayGetValueAtIndex");
    memcpy(&arr_value, &sym, sizeof(arr_value));
    sym = dlsym(self_handle, "CFStringGetCString");
    memcpy(&str_cstr, &sym, sizeof(str_cstr));
    sym = dlsym(self_handle, "CFRelease");
    memcpy(&cf_release, &sym, sizeof(cf_release));

    if (copy_langs && arr_count && arr_value && str_cstr && cf_release) {
      const void* langs = copy_langs();
      if (langs) {
        if (arr_count(langs) > 0) {
          const void* first = arr_value(langs, 0);
          // kCFStringEncodingUTF8 == 0x08000100u
          if (first &&
              !str_cstr(first, g_locale, (long)sizeof(g_locale), 0x08000100u)) {
            g_locale[0] = '\0';
          }
        }
        cf_release(langs);
      }
    }
    dlclose(self_handle);
  }
#elif defined(_WIN32) && defined(MUI_LANGUAGE_NAME)
  ULONG num_langs = 0;
  WCHAR wide_buf[256];
  ULONG wide_len = (ULONG)(sizeof(wide_buf) / sizeof(wide_buf[0]));
  if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &num_langs, wide_buf,
                                  &wide_len) &&
      num_langs > 0 && wide_buf[0] != L'\0') {
    size_t pos = 0;
    while (wide_buf[pos] != L'\0' && pos + 1u < sizeof(g_locale)) {
      WCHAR wc = wide_buf[pos];
      g_locale[pos] = (wc >= 0x20 && wc < 0x7F) ? (char)wc : '-';
      ++pos;
    }
    g_locale[pos] = '\0';
  } else {
    LANGID langid = GetUserDefaultUILanguage();
    if (PRIMARYLANGID(langid) == LANG_CHINESE) {
      zan_copy_locale_ascii(g_locale, sizeof(g_locale), "zh-Hans");
    }
  }
#else
  const char* env_tag = zan_getenv_quiet("LC_ALL");
  if (!env_tag || env_tag[0] == '\0') {
    env_tag = zan_getenv_quiet("LC_MESSAGES");
  }
  if (!env_tag || env_tag[0] == '\0') {
    env_tag = zan_getenv_quiet("LANG");
  }
  if (env_tag && env_tag[0] != '\0') {
    zan_copy_locale_ascii(g_locale, sizeof(g_locale), env_tag);
  }
#endif
  return g_locale;
}

// Synchronously discards active OS IME marked/composition text on an embedded
// surface right inside `push_snapshot` (before the next display frame) so a
// Profile or blank-tab context switch can never leak preedit text if the OS
// sends `unmarkText` before the next frame draws.
void zan_bridge_discard_ime(int32_t surface_id) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return;
  }
#if defined(__APPLE__)
#ifdef ZAN_REMOTE
  id v = (__bridge id)iv_remote_view(surface_id);
#else
  id v = (id)mb_embed_view(surface_id);
#endif
  if (!v) {
    return;
  }
  SEL responds_sel = sel_registerName("respondsToSelector:");
  SEL clear_sel = sel_registerName("clearMarkedState");
  if (((BOOL(*)(id, SEL, SEL))objc_msgSend)(v, responds_sel, clear_sel)) {
    ((void(*)(id, SEL))objc_msgSend)(v, clear_sel);
  }
  SEL mirror_sel = sel_registerName("setMirror:");
  if (((BOOL(*)(id, SEL, SEL))objc_msgSend)(v, responds_sel, mirror_sel)) {
    ((void(*)(id, SEL, id))objc_msgSend)(v, mirror_sel, nil);
  }
  SEL ctx_sel = sel_registerName("inputContext");
  if (((BOOL(*)(id, SEL, SEL))objc_msgSend)(v, responds_sel, ctx_sel)) {
    id ctx = ((id(*)(id, SEL))objc_msgSend)(v, ctx_sel);
    SEL disc_sel = sel_registerName("discardMarkedText");
    if (ctx && ((BOOL(*)(id, SEL, SEL))objc_msgSend)(ctx, responds_sel, disc_sel)) {
      ((void(*)(id, SEL))objc_msgSend)(ctx, disc_sel);
    }
  }
#elif defined(_WIN32) && !defined(ZAN_REMOTE)
  HWND hwnd = (HWND)mb_embed_view(surface_id);
  // Match Invar's Windows focus-ownership guard (`win_ime.h`): all HWNDs on the
  // UI thread share the thread-default HIMC, so never cancel composition for an
  // unfocused background surface.
  if (!hwnd || GetFocus() != hwnd) {
    return;
  }
  HIMC imc = ImmGetContext(hwnd);
  if (imc) {
    ImmNotifyIME(imc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
    ImmReleaseContext(hwnd, imc);
  }
#else
  (void)surface_id;
#endif
}
