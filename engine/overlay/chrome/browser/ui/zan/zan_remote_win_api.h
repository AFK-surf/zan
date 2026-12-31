#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_WIN_API_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_WIN_API_H_

#include <stddef.h>
#include <stdint.h>

#include "zan_remote_api.h"

#ifdef __cplusplus
extern "C" {
#endif

// Windows windowless remote UI producer (`zan_remote.dll`) C ABI contract.
//
// `ZanRemoteWinPacket` receives raw borrowed `(bytes, length)` valid only
// until the callback returns. Return nonzero once copied/dispatched to the
// GPU process, or 0 to cancel.
//
// Threading:
//   - All `ZanRemoteWinApi` calls run on the browser UI thread.
//   - `wake(ctx)` may fire from background threads; it must only post
//     asynchronously and never synchronously wait on the UI thread or re-enter.
//   - `ZanRemoteWinPacket` runs synchronously inside `tick()` and must not
//     re-enter `ZanRemoteWinApi`.
//   - Keep `zan_remote.dll` resident until process exit (do not `FreeLibrary`).
typedef int (*ZanRemoteWinPacket)(void* ctx,
                                  ZanRemoteLease lease,
                                  const uint8_t* bytes,
                                  size_t length,
                                  uint32_t flags);

enum {
  ZAN_REMOTE_WIN_INPUT_ABI_V1 = 1,
  ZAN_REMOTE_WIN_POINTER_DOWN = 0,
  ZAN_REMOTE_WIN_POINTER_MOVE = 1,
  ZAN_REMOTE_WIN_POINTER_UP = 2,
  ZAN_REMOTE_WIN_POINTER_LEAVE = 7,
  ZAN_REMOTE_WIN_POINTER_CANCEL = 16,
};

typedef struct {
  uint32_t struct_size;
  uint32_t abi_version;
  void* context;
  void (*set_cursor)(void* context, int id, int cursor);
  void (*set_ime)(void* context,
                  int id,
                  int active,
                  double x,
                  double y,
                  double w,
                  double h,
                  const char* utf8,
                  size_t utf8_len,
                  int sel_start,
                  int sel_count);
  int (*set_clipboard)(void* context, const char* utf8, size_t utf8_len);
  void (*set_hit_rects)(void* context, int id, const double* rects, int count);
  void (*set_ax_tree)(void* context, int id, const uint8_t* bytes, size_t length);
  void (*request_drag)(void* context, int id);
  // Appended for Windows behind-window popup backdrop (guarded via `struct_size`):
  int (*set_backdrop_rect)(void* context,
                           int id,
                           int side,
                           double x,
                           double y,
                           double w,
                           double h,
                           double radius);
  int (*set_backdrop_opacity)(void* context, int id, double opacity);
} ZanRemoteWinInputCallbacks;

typedef struct {
  uint32_t struct_size;
  int (*start)(void* ctx,
               void (*wake)(void*),
               ZanRemoteWinPacket send,
               uint64_t epoch,
               uint32_t kinds);
  zan_invar_attach_fn attach;
  zan_invar_attach_ex_fn attach_ex;
  zan_invar_native_view_fn view;
  zan_invar_push_snapshot_fn snapshot;
  zan_invar_invoke_reply_fn reply;
  zan_invar_set_insets_fn insets;
  zan_invar_put_site_icon_fn icon;
  zan_invar_detach_fn detach;
  int (*resize)(int sid, double w, double h, double scale);
  int (*tick)(double now_ms);
  int (*restart)(uint64_t epoch);
  void (*invalidate)(int sid);
  void (*retire)(ZanRemoteLease lease, int canceled);
  ZanRemoteRegion (*region)(int sid);
  int (*resize_region)(int sid,
                       double w,
                       double h,
                       double scale,
                       ZanRemoteRegion region);
  uint64_t (*request)(int sid);
  void (*cancel)(int sid, uint64_t ticket);
  uint64_t (*presented)(ZanRemoteLease lease);
  ZanDiagApi diagnostics;
  // Windowless input forwarding (Invar `host_remote` `iv_remote_input_*`).
  void (*input_pointer)(int sid,
                        int kind,
                        double x,
                        double y,
                        int button,
                        int mods,
                        double event_ms);
  void (*input_wheel)(int sid,
                      double x,
                      double y,
                      double dx,
                      double dy,
                      int phase,
                      int mods,
                      double event_ms);
  void (*input_focus)(int sid, int focused);
  int (*input_key)(int sid, int down, int keycode, int mods, double event_ms);
  void (*input_text_utf16)(int sid,
                           int kind,
                           const uint16_t* utf16,
                           size_t length,
                           int sel_start,
                           int sel_count);
  int (*hit_test)(int sid, double x, double y);
  // Appended in Phase B2b-2 (guarded via `struct_size` by callers):
  int (*set_input_callbacks)(const ZanRemoteWinInputCallbacks* callbacks);
  void (*input_capture_lost)(int sid);
  // Appended for Windows wire v2 device reports (guarded via `struct_size`):
  void (*report)(const uint8_t* bytes, size_t length);
  // Appended for direct UI capability query (guarded via `struct_size`):
  zan_invar_capabilities_fn capabilities;
  // Appended for Windows remote accessibility actions (guarded via `struct_size`):
  void (*input_ax_action)(int sid, const char* utf8, size_t length);
  // Appended for standalone WebView2 DRM container (guarded via `struct_size`):
  // lazily initialized `iv_webview.h` ABI v1 function table (NULL on init error).
  const ZanWebViewApi* (*webview_api)(void);
  // Appended for per-surface remote pause parity with macOS (guarded via `struct_size`):
  void (*set_paused)(int sid, int paused);
} ZanRemoteWinApi;

typedef const ZanRemoteWinApi* (*zan_remote_win_v1_fn)(void);

#ifdef __cplusplus
}
#endif

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_WIN_API_H_
