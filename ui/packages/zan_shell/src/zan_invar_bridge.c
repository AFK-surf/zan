// Versioned C ABI bridge between Chromium's ZanInvarLoader/ZanInvarSidebar
// and the pure Pion + Invar native GPU browser shell (`zan_shell`).
// All calls run strictly on the Chromium browser UI/main thread.

#include "zan_invar_abi.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imm.h>
#define ZAN_INVAR_EXPORT __declspec(dllexport)
extern void* mb_embed_view(int32_t wid);
extern int32_t mb_render_composed(int32_t wid);
BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(hinst);
  }
  return TRUE;
}
#elif defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
#define ZAN_INVAR_EXPORT __attribute__((visibility("default")))
extern void* mb_embed_view(int32_t wid);
#else
#define ZAN_INVAR_EXPORT __attribute__((visibility("default")))
#endif

#define ZAN_MAX_SURFACES 32

typedef struct ZanHostSlot {
  int active;
  ZanInvarHostVtable vtable;
  void* host_ctx;
  zan_invar_composed_cb_fn composed_cb;
  void* composed_ctx;
  int last_composed;
  int before_composed;
  int frame_seq;
  int mode_mismatch_count;
} ZanHostSlot;

static ZanHostSlot g_hosts[ZAN_MAX_SURFACES];

// Implemented in Pion (`src/entry.pion`).
extern int32_t zan_pion_init(void);
extern int32_t zan_pion_attach(const char* kind_cstr, int32_t clear_bg);
extern void* zan_pion_container(int32_t surface_id);
extern void zan_pion_push_snapshot(int32_t surface_id, const char* json_cstr);
extern void zan_pion_invoke_reply(int32_t surface_id,
                                  int64_t req_id,
                                  int32_t ok,
                                  const char* json_cstr);
extern void zan_pion_set_insets(int32_t surface_id,
                                int32_t top_inset,
                                int32_t leading_inset);
extern void zan_pion_set_sidebar_corners(int32_t surface_id, int32_t top, int32_t bottom);
extern void zan_pion_detach(int32_t surface_id);
extern void zan_pion_tick(void);
extern void zan_pion_set_host_pump(int32_t active);
extern void zan_pion_put_site_icon(const char* key_cstr,
                                   const char* hash_cstr,
                                   const uint8_t* png_bytes,
                                   int32_t png_len);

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

ZAN_INVAR_EXPORT int32_t zan_invar_init(uint32_t abi_version) {
  if (abi_version != ZAN_INVAR_ABI_VERSION) {
    return -1;
  }
  memset(g_hosts, 0, sizeof(g_hosts));
  return zan_pion_init();
}

ZAN_INVAR_EXPORT int32_t zan_invar_attach(const char* surface_kind,
                         uint32_t kind_len,
                         int32_t clear_bg,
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
  int32_t sid = zan_pion_attach(kind_cstr, clear_bg);
  free(kind_cstr);
  if (sid <= 0 || sid >= ZAN_MAX_SURFACES) {
    return -1;
  }
  g_hosts[sid].active = 1;
  g_hosts[sid].vtable = *vtable;
  g_hosts[sid].host_ctx = host_ctx;
  g_hosts[sid].composed_cb = NULL;
  g_hosts[sid].composed_ctx = NULL;
  g_hosts[sid].last_composed = -1;
  g_hosts[sid].before_composed = -1;
  g_hosts[sid].frame_seq = 0;
  g_hosts[sid].mode_mismatch_count = 0;
  return sid;
}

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
  zan_pion_invoke_reply(surface_id, (int64_t)req_id, ok, copy);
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
                                                    int32_t top,
                                                    int32_t bottom) {
  if (surface_id > 0 && surface_id < ZAN_MAX_SURFACES && g_hosts[surface_id].active) {
    zan_pion_set_sidebar_corners(surface_id, top, bottom);
  }
}

ZAN_INVAR_EXPORT void zan_invar_set_composed_cb(int32_t surface_id,
                                                zan_invar_composed_cb_fn cb,
                                                void* host_ctx) {
  if (surface_id > 0 && surface_id < ZAN_MAX_SURFACES && g_hosts[surface_id].active) {
    g_hosts[surface_id].composed_cb = cb;
    g_hosts[surface_id].composed_ctx = host_ctx;
    g_hosts[surface_id].last_composed = -1;
  }
}

ZAN_INVAR_EXPORT int32_t zan_invar_exp_mode_mismatch_count(int32_t surface_id) {
  if (surface_id > 0 && surface_id < ZAN_MAX_SURFACES && g_hosts[surface_id].active) {
    return g_hosts[surface_id].mode_mismatch_count;
  }
  return -1;
}

ZAN_INVAR_EXPORT void zan_invar_exp_set_no_dcomp(int32_t enabled) {
#if defined(_WIN32)
  _wputenv_s(L"MBUI_NO_DCOMP", enabled ? L"1" : L"");
  SetEnvironmentVariableW(L"MBUI_NO_DCOMP", enabled ? L"1" : NULL);
#else
  (void)enabled;
#endif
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

ZAN_INVAR_EXPORT void zan_invar_tick(void) {
  zan_pion_tick();
}

ZAN_INVAR_EXPORT void zan_invar_set_host_pump(int32_t active) {
  zan_pion_set_host_pump(active);
}

ZAN_INVAR_EXPORT uint32_t zan_invar_capabilities(void) {
  return ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_HOST_PUMP |
         ZAN_INVAR_CAP_SITE_ICON;
}

ZAN_INVAR_EXPORT void zan_invar_put_site_icon(const char* key_utf8,
                                              uint32_t key_len,
                                              const char* hash_utf8,
                                              uint32_t hash_len,
                                              const uint8_t* png_bytes,
                                              uint32_t png_len) {
  // Reject empty keys or oversized payloads (> 2 MiB) so malformed host data
  // cannot stall icon decoding on the UI thread.
  if (!key_utf8 || key_len == 0u || png_len > (2u * 1024u * 1024u)) {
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
  g_hosts[surface_id].vtable.invoke_json(
      g_hosts[surface_id].host_ctx, (uint64_t)req_id,
      method_utf8 ? method_utf8 : "",
      method_len > 0 ? (uint32_t)method_len : 0u,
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

void zan_bridge_sync_composed(int32_t surface_id, int32_t composed) {
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return;
  }
  g_hosts[surface_id].frame_seq += 1;
  g_hosts[surface_id].before_composed = composed;
  int seq = g_hosts[surface_id].frame_seq;
  int changed = (g_hosts[surface_id].last_composed != composed);
  if (seq <= 8 || changed) {
#if defined(_WIN32)
    fprintf(stderr,
            "[exp-composed] BEFORE_FRAME wid=%d seq=%d hostapi_render_composed=%d mb_render_composed=%d changed=%d\n",
            surface_id, seq, composed, mb_render_composed(surface_id), changed);
#else
    fprintf(stderr,
            "[exp-composed] BEFORE_FRAME wid=%d seq=%d hostapi_render_composed=%d changed=%d\n",
            surface_id, seq, composed, changed);
#endif
    fflush(stderr);
  }
  if (changed) {
    g_hosts[surface_id].last_composed = composed;
    if (g_hosts[surface_id].composed_cb) {
      g_hosts[surface_id].composed_cb(g_hosts[surface_id].composed_ctx, composed);
    }
  }
}

void zan_bridge_log_after_frame(int32_t surface_id, int32_t composed, int32_t presented) {
  (void)presented;
  if (surface_id <= 0 || surface_id >= ZAN_MAX_SURFACES ||
      !g_hosts[surface_id].active) {
    return;
  }
  int seq = g_hosts[surface_id].frame_seq;
  int before = g_hosts[surface_id].before_composed;
  if (seq <= 10 || before != composed) {
#if defined(_WIN32)
    fprintf(stderr,
            "[exp-composed] AFTER_FRAME wid=%d seq=%d before=%d after=%d mb_render_composed=%d mode_changed_in_frame=%d\n",
            surface_id, seq, before, composed, mb_render_composed(surface_id), before != composed);
#else
    fprintf(stderr,
            "[exp-composed] AFTER_FRAME wid=%d seq=%d before=%d after=%d mode_changed_in_frame=%d\n",
            surface_id, seq, before, composed, before != composed);
#endif
    fflush(stderr);
  }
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
  id v = (id)mb_embed_view(surface_id);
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
#elif defined(_WIN32)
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
