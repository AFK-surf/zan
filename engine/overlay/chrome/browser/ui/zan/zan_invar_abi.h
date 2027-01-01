#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_ABI_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_ABI_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Versioned C ABI boundary between Chromium's Zan C++ host and the native GPU
// Pion + Invar Remote GPU UI library (`libzan_remote.dylib` / `zan_remote.dll`,
// paired with `libzan_invar_gpu.dylib` / `zan_invar_gpu.dll` in the GPU
// process).
//
// Hard invariants:
// 1. Threading: EVERY exported function and EVERY host vtable callback runs
//    strictly on the Chromium browser UI/main thread.
// 2. Ownership: All `const char*` and `const ZanInvarRect*` pointers passed in
//    either direction are borrowed for the synchronous duration of the call
//    only; the callee MUST copy any bytes it retains.
// 3. Lifetime: The host NEVER unloads (`dlclose` / `FreeLibrary`) the guest
//    library for the lifetime of the browser process.
// 4. Detach ordering: Before calling `zan_invar_detach(surface_id)`, the host
//    MUST detach the native view from its parent (`NativeViewHost::Detach()`).

#define ZAN_INVAR_ABI_VERSION 1u

// Optional capability flags returned by `zan_invar_capabilities()` (when exported).
// Older ABI v1 libraries that do not export `zan_invar_capabilities` report 0.
#define ZAN_INVAR_CAP_OVERLAY_DELTA (1u << 0)
#define ZAN_INVAR_CAP_HOST_PUMP (1u << 1)
#define ZAN_INVAR_CAP_SITE_ICON (1u << 2)
#define ZAN_INVAR_CAP_TEXTURE_SURFACE (1u << 3)
// The library builds `kind = "peek_rail"` surfaces (Peek's side buttons). An older one
// builds its sidebar for an unknown kind, so the host asks before attaching one.
#define ZAN_INVAR_CAP_PEEK_RAIL (1u << 4)
// Exports zan_invar_{set_presented_callback,request_presented,cancel_presented}.
#define ZAN_INVAR_CAP_PRESENTED (1u << 5)
// Exports zan_invar_present_now(surface_id) for synchronous warm-reopen present.
#define ZAN_INVAR_CAP_PRESENT_NOW (1u << 6)
// The UI decodes `{"omniboxOnly":true,"omnibox":{...}}` lightweight delta
// payloads so omnibox keystrokes do not rebuild/serialize the full snapshot.
#define ZAN_INVAR_CAP_OMNIBOX_DELTA (1u << 7)
// The library builds `kind = "drag_card"` surfaces (a dragged tab's card over the page);
// asked before attaching one, as for the Peek rail.
#define ZAN_INVAR_CAP_DRAG_CARD (1u << 8)
// The library builds persistent empty-state `kind = "ntp"` surfaces (supports
// `activeIsPlaceholder`, `ntpFocusSeq`, and empty-background `moves_window`).
#define ZAN_INVAR_CAP_EMPTY_NTP (1u << 9)
#define ZAN_INVAR_CAP_FRAME_DEMAND (1u << 10)
// The peek_rail surface supports the horizontal header layout.
#define ZAN_INVAR_CAP_PEEK_HEADER (1u << 11)
#define ZAN_INVAR_CAP_TEXTURE_TEXT_INPUT (1u << 12)

#define ZAN_INVAR_CAP_LITTLE_ZAN_BAR (1u << 13)
#define ZAN_INVAR_CAP_TOP_TOOLBAR (1u << 14)
// The peek_rail surface supports the 34pt Arc floating right action rail.
#define ZAN_INVAR_CAP_PEEK_ARC_RAIL (1u << 15)
// The UI can read Boost CSS by RPC when the snapshot includes only its summary.
#define ZAN_INVAR_CAP_LAZY_BOOST_CSS (1u << 16)
// The library builds `kind = "split_header"` surfaces (Arc-style 32pt per-pane split headers).
#define ZAN_INVAR_CAP_SPLIT_HEADER (1u << 17)
// The library builds `kind = "space_tip"` surfaces (lightweight click-through glass Space tooltips).
#define ZAN_INVAR_CAP_SPACE_TIP (1u << 18)
// The UI renders a 52 DIP collapsed icon rail when enabled by the host
// (PDR-008, subordinate to an effective native Top Address Toolbar).
#define ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL (1u << 19)
// The UI's delete dialog asks about a folder the host names: an overlay opened
// by the host with intent `confirmDeleteFolder` and the folder as its initial
// query (the redo of a folder's deletion). A library without it shows nothing
// to confirm there, so the host does not ask it. A library with it also says
// `onlyIfEmpty` on a `deleteFolder` it did not ask about (its menu's Unpack);
// for one without it the host goes by what its window last read of the folder.
#define ZAN_INVAR_CAP_FOLDER_DELETE_ASK (1u << 20)
// The library builds `kind = "download_flight"` surfaces (the badge a started
// download throws from its click into the Library button).
#define ZAN_INVAR_CAP_DOWNLOAD_FLIGHT (1u << 21)
// Native `drm_container` surface supports Wave 3 capabilities (focus,
// mute, audible, renderer exit, shortcuts, 4-step cookie ops, and
// `dropPartition` over the surface command channel).
#define ZAN_INVAR_CAP_DRM_CONTAINER (1u << 22)
// The library's Downloads settle a held download (`hold` and `note` on a
// snapshot's item, `keepDownload` / `discardDownload`). For one without it
// Chromium's own bubble stays, which asks.
#define ZAN_INVAR_CAP_DOWNLOAD_HOLD (1u << 23)
// Windows embedded surface supports Invar #2708 `mb_embed_prepare_show`
// (pre-reveal paint ticket so DRM WebView2 surfaces do not flash white).
#define ZAN_INVAR_CAP_PREPARE_SHOW (1u << 24)
// The UI supports PDR-011 rail-in-place (full-width top toolbar with toggle
// and Windows `...` button, in-place hover card, `hidden` presentation,
// `sidebarMotionSettled`, and right-side placement).
#define ZAN_INVAR_CAP_RAIL_IN_PLACE (1u << 25)
// The UI advertises support for `Settings -> Sync` and `Library -> Other
// Devices` (PDR-012 optional Google Drive sync).
#define ZAN_INVAR_CAP_SYNC (1u << 26)
// `kind = "split_header"` also draws the Peek card's header (`peek`), and turns
// one into the other in place.
#define ZAN_INVAR_CAP_PEEK_BAR (1u << 27)
// The library builds `kind = "permission_prompt"` surfaces (native Pion+Invar
// permission prompt cards). Older hosts ignore this bit silently.
#define ZAN_INVAR_CAP_PERMISSION_PROMPT (1u << 28)
// The library builds `kind = "live_pages_rail"` surfaces (PDR-018 Live Pages
// opposite-side companion rail). Reserved in PR 1a; runtime advertisement is
// enabled in PR 1c once pool + overlay + rail + frameless windowing are ready.
#define ZAN_INVAR_CAP_LIVE_PAGES (1u << 29)
// The UI supports macOS left-docked spanning top toolbar (PDR-020): the top
// toolbar spans the full window width, keeps `[|]` anchored right of the
// traffic lights, and glides Back/Forward/Reload/URL with `sidebarEdgeX`.
// Bidirectional mixed-version gate: hosts span only when this bit is set.
#define ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN (1u << 30)
// The UI supports Windows left-docked spanning top toolbar (PDR-020): the top
// toolbar spans the full window width, anchors `[Zan Menu]` + `[|]` at 32 DIP
// each (`leading_fixed_w = 64 DIP`), and glides Back/Forward/Reload/URL with
// `sidebarEdgeX`. Separate from bit 30 so hosts never pair with older Windows
// UI DLLs that advertised bit 30 while only consuming `sidebarEdgeX` on macOS.
#define ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN (1u << 31)

typedef struct ZanInvarRect {
  float x;
  float y;
  float w;
  float h;
} ZanInvarRect;

typedef void (*zan_invar_texture_ready_fn)(void* host_ctx, int32_t surface_id,
                                           int32_t slot_idx, void* nt_handle,
                                           uint64_t gen, int32_t pw, int32_t ph,
                                           uint64_t frame_serial);

// Host capability flags passed in `ZanInvarHostVtable::host_flags` (formerly
// `reserved`; 0 on all older hosts).
// When set, `on_unhandled_key` returns nonzero if the host consumed the
// shortcut (stopping platform menu / DefWindowProc fallback) or 0 to pass
// through. Older hosts leave `host_flags == 0` with a `void` callback; the UI
// MUST ignore the return register and use the legacy pass-through path.
#define ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES (1u << 0)

typedef struct ZanInvarHostVtable {
  uint32_t struct_size;
  uint32_t host_flags;
  void (*invoke_json)(void* host_ctx,
                      uint64_t req_id,
                      const char* method,
                      uint32_t method_len,
                      const char* params_json,
                      uint32_t params_len);
  void (*set_drag_rects)(void* host_ctx,
                         const ZanInvarRect* rects,
                         uint32_t count);
  // Returns nonzero if the host consumed the shortcut when
  // `host_flags & ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES` is set, or 0 to
  // let dispatch continue.
  int32_t (*on_unhandled_key)(void* host_ctx, uint32_t key_code, uint32_t mods);
} ZanInvarHostVtable;

// Extended host vtable for headless DXGI shared-texture surfaces.
typedef struct ZanInvarTextureVtable {
  uint32_t struct_size;
  uint32_t reserved;
  ZanInvarHostVtable base;
  zan_invar_texture_ready_fn on_texture_ready;
} ZanInvarTextureVtable;

// Embed flags for `zan_invar_attach_ex` (mirroring Invar's `embed_flags.h`
// `MB_EMBED_NON_ACTIVATING` / `MB_EMBED_CLICK_THROUGH`).
#define ZAN_INVAR_EMBED_NON_ACTIVATING 1
#define ZAN_INVAR_EMBED_CLICK_THROUGH 2

typedef int32_t (*zan_invar_init_fn)(uint32_t abi_version);
typedef int32_t (*zan_invar_attach_fn)(const char* surface_kind,
                                       uint32_t kind_len,
                                       int32_t clear_bg,
                                       const ZanInvarHostVtable* vtable,
                                       void* host_ctx);
typedef int32_t (*zan_invar_attach_ex_fn)(const char* surface_kind,
                                          uint32_t kind_len,
                                          int32_t clear_bg,
                                          int32_t flags,
                                          const ZanInvarHostVtable* vtable,
                                          void* host_ctx);
typedef int32_t (*zan_invar_attach_texture_fn)(
    const char* surface_kind, uint32_t kind_len, int32_t pw, int32_t ph,
    double scale, int32_t clear_bg, uint32_t expected_luid_low,
    int32_t expected_luid_high, const ZanInvarTextureVtable* vtable,
    void* host_ctx);
typedef void (*zan_invar_resize_texture_fn)(int32_t surface_id, int32_t pw,
                                            int32_t ph, double scale);
typedef void (*zan_invar_set_texture_visible_fn)(int32_t surface_id,
                                                 int32_t visible);
typedef int32_t (*zan_invar_release_texture_slot_fn)(int32_t surface_id,
                                                     int32_t slot_idx,
                                                     uint64_t gen,
                                                     uint64_t frame_serial);
typedef void (*zan_invar_inject_key_fn)(int32_t sid,
                                        int32_t code,
                                        int32_t mods,
                                        int32_t is_up);
typedef int32_t (*zan_invar_inject_vk_fn)(int32_t sid,
                                          uint32_t vk,
                                          uint32_t lparam,
                                          int32_t is_up);
typedef void (*zan_invar_inject_text_fn)(int32_t sid,
                                         int32_t kind,
                                         const uint16_t* utf16,
                                         int32_t len,
                                         int32_t sel_start,
                                         int32_t sel_len);
typedef void (*zan_invar_inject_focus_fn)(int32_t sid, int32_t focused);
typedef int32_t (*zan_invar_get_ime_state_fn)(int32_t sid,
                                              int32_t* active,
                                              double* x,
                                              double* y,
                                              double* w,
                                              double* h);
typedef int32_t (*zan_invar_get_ime_action_fn)(int32_t sid);
typedef void (*zan_invar_inject_pointer_fn)(int32_t surface_id,
                                            int32_t kind,
                                            double x,
                                            double y,
                                            int32_t button);
typedef void (*zan_invar_inject_wheel_fn)(int32_t surface_id,
                                          double x,
                                          double y,
                                          double dx,
                                          double dy,
                                          int32_t mods);
typedef int32_t (*zan_invar_get_cursor_fn)(int32_t surface_id);
typedef void (*zan_invar_set_preferred_adapter_luid_fn)(uint32_t low_part,
                                                        int32_t high_part);
typedef int32_t (*zan_invar_warm_embed_sync_fn)(void);
typedef int32_t (*zan_invar_warm_embed_status_fn)(void);
typedef int32_t (*zan_invar_warm_embed_wait_fn)(void);
typedef void (*zan_invar_warm_embed_discard_fn)(void);
typedef void* (*zan_invar_native_view_fn)(int32_t surface_id);
typedef void (*zan_invar_push_snapshot_fn)(int32_t surface_id,
                                           const char* json,
                                           uint32_t json_len);
typedef void (*zan_invar_invoke_reply_fn)(int32_t surface_id,
                                          uint64_t req_id,
                                          int32_t ok,
                                          const char* json,
                                          uint32_t json_len);
typedef void (*zan_invar_set_insets_fn)(int32_t surface_id,
                                        int32_t top_inset,
                                        int32_t leading_inset);
// Optional pair; a host uses the transparent sidebar only when both resolve.
// `zan_invar_attach_composited` attaches a transparent surface that falls back
// to an opaque swap chain of its own while DirectComposition is unavailable
// and returns to transparency once it can. Before the first frame of either
// kind is drawn, `on_composed` reports it (1 transparent, 0 opaque), so the
// host's window region always matches what is drawn.
// `zan_invar_set_sidebar_corners` rounds the content while it is transparent.
typedef void (*zan_invar_composed_fn)(void* host_ctx,
                                      int32_t surface_id,
                                      int32_t composed);
typedef int32_t (*zan_invar_attach_composited_fn)(
    const char* surface_kind,
    uint32_t kind_len,
    const ZanInvarHostVtable* vtable,
    void* host_ctx,
    zan_invar_composed_fn on_composed);
typedef void (*zan_invar_set_sidebar_corners_fn)(int32_t surface_id,
                                                 int32_t top_dip,
                                                 int32_t bottom_dip);
typedef void (*zan_invar_detach_fn)(int32_t surface_id);
typedef void (*zan_invar_tick_fn)(void);
// Flags for `zan_invar_present_now_ex(surface_id, flags)` (mirroring Invar's
// `embed_flags.h` `MB_EMBED_PRESENT_*`):
// - `NO_DWM_FLUSH`: skip the trailing `DwmFlush()` wait on Windows when the
//   visual was already cleared on hide (or newly created empty), committing
//   the fresh frame in one DComp batch (no-op on macOS).
// - `SYNC_PARENT`: before drawing, sync the embedded surface to its parent's
//   client/superview bounds even while the parent window is still hidden.
#define ZAN_INVAR_PRESENT_NO_DWM_FLUSH 1u
#define ZAN_INVAR_PRESENT_SYNC_PARENT 2u

typedef int32_t (*zan_invar_present_now_fn)(int32_t surface_id);
typedef int32_t (*zan_invar_present_now_ex_fn)(int32_t surface_id,
                                               uint32_t flags);
typedef int32_t (*zan_invar_clear_visual_fn)(int32_t surface_id);
typedef int32_t (*zan_invar_set_root_cloaked_fn)(int32_t surface_id,
                                                 int32_t cloaked);
// Positions and sizes an embedded surface without altering visibility or Z-order
// (Windows: parent client physical pixels; macOS: parent NSView points).
typedef int32_t (*zan_invar_set_bounds_fn)(int32_t surface_id,
                                           int32_t x,
                                           int32_t y,
                                           int32_t w,
                                           int32_t h);
typedef void (*zan_invar_set_host_pump_fn)(int32_t active);
typedef int32_t (*zan_invar_needs_frame_fn)(void);
typedef uint32_t (*zan_invar_capabilities_fn)(void);
// Invar's receipt of a surface's next frame presented (ZAN_INVAR_CAP_PRESENTED):
// a ticket asked (nonzero, unique in the process; 0: none, no such surface),
// told once on the UI thread through the one callback set, or withdrawn.
typedef void (*zan_invar_presented_fn)(int32_t surface_id, uint64_t ticket);
typedef void (*zan_invar_set_presented_callback_fn)(zan_invar_presented_fn fn);
typedef uint64_t (*zan_invar_request_presented_fn)(int32_t surface_id);
typedef void (*zan_invar_cancel_presented_fn)(int32_t surface_id,
                                              uint64_t ticket);
// Invar #2708 (`embed_prepare.h`): prepare a hidden Windows embedded surface
// (and its native web view) before reveal, preventing white/stale-size flash
// on first show and tab switch. Optional; missing symbols fail open.
#define ZAN_INVAR_PREPARED_READY 1
#define ZAN_INVAR_PREPARED_TIMED_OUT 2
#define ZAN_INVAR_PREPARED_CANCELLED 3
#define ZAN_INVAR_PREPARED_DETACHED 4
#define ZAN_INVAR_PREPARED_LAPSED 5
typedef void (*zan_invar_prepared_fn)(int32_t surface_id,
                                      uint64_t ticket,
                                      int32_t how);
typedef void (*zan_invar_set_prepared_callback_fn)(zan_invar_prepared_fn fn);
typedef uint64_t (*zan_invar_prepare_show_fn)(int32_t surface_id);
typedef void (*zan_invar_cancel_prepare_fn)(int32_t surface_id,
                                            uint64_t ticket);
typedef void (*zan_invar_put_site_icon_fn)(const char* key_utf8,
                                           uint32_t key_len,
                                           const char* hash_utf8,
                                           uint32_t hash_len,
                                           const uint8_t* png_bytes,
                                           uint32_t png_len);

#ifdef __cplusplus
}
#endif

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_ABI_H_
