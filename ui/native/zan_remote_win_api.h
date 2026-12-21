#ifndef UI_NATIVE_ZAN_REMOTE_WIN_API_H_
#define UI_NATIVE_ZAN_REMOTE_WIN_API_H_

#include <stddef.h>
#include <stdint.h>

#include "zan_remote_api.h"

#ifdef __cplusplus
extern "C" {
#endif

// Windows windowless remote UI producer (`zan_remote.dll`) C ABI contract.
//
// Unlike macOS (`zan_remote_api.h`, where `ZanRemotePacket` passes a borrowed
// `NSData*`), Windows has zero Objective-C dependency: `ZanRemoteWinPacket`
// receives raw borrowed `(bytes, length)` valid only until the callback returns.
// Return nonzero once copied/dispatched to the GPU process, or 0 to cancel.
//
// Threading (aligned with `iv_remote.h` & `zan_invar_abi.h`):
//   - All `ZanRemoteWinApi` calls run on the browser UI thread.
//   - `wake(ctx)` may be invoked from background threads; it must only post
//     asynchronously and never synchronously wait on the UI thread or call back
//     into `ZanRemoteWinApi`.
//   - `ZanRemoteWinPacket` runs synchronously inside `tick()` and must not
//     re-enter `ZanRemoteWinApi`.
//   - Keep `zan_remote.dll` resident until process exit (do not `FreeLibrary`).
//
// Phase B2 (`engine/overlay/` Chromium Browser-process wiring) loads
// `zan_remote.dll` via `LoadLibraryW` + `GetProcAddress("zan_remote_v1")` and
// drives logical surfaces with `resize` / `tick` / `input_*` / `retire` /
// `restart(epoch + 1)` on D3D11 device loss.
typedef int (*ZanRemoteWinPacket)(void* ctx,
                                  ZanRemoteLease lease,
                                  const uint8_t* bytes,
                                  size_t length,
                                  uint32_t flags);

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
} ZanRemoteWinApi;

typedef const ZanRemoteWinApi* (*zan_remote_win_v1_fn)(void);

#ifdef __cplusplus
}
#endif

#endif  // UI_NATIVE_ZAN_REMOTE_WIN_API_H_
