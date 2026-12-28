#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_WIN_H_

#include <cstdint>

#include "base/callback_list.h"
#include "base/functional/callback_forward.h"

struct HWND__;
struct ZanWebViewApi;

namespace views {
class NativeViewHost;
class View;
}

namespace zan {
class ZanInvarLoader;

// Tagged opaque native-view handle returned by `ZanInvarLoader::Remote()` on
// Windows. High 32 bits carry the ASCII tag `'ZANR'`, which cannot collide
// with Win32 HWND values (32-bit user handle table indices).
inline constexpr uintptr_t kWinRemoteHandleMask = uintptr_t{0x5A414E52u} << 32;

// Zero-overhead strongly-typed wrapper around Windows surface native handles
// (`void*`) that can hold either a real local Win32 `HWND`, a tagged remote
// `'ZANR'` surface handle, or `nullptr`. Centralizes tag decoding so a remote
// tagged handle can never leak into a Win32 `HWND` API.
class WinNativeSurfaceHandle {
 public:
  constexpr WinNativeSurfaceHandle() = default;

  static WinNativeSurfaceHandle FromRaw(void* raw) {
    return WinNativeSurfaceHandle(raw);
  }

  static WinNativeSurfaceHandle FromRemoteSurfaceId(int32_t sid) {
    return WinNativeSurfaceHandle(
        sid > 0 ? reinterpret_cast<void*>(
                      kWinRemoteHandleMask |
                      static_cast<uintptr_t>(static_cast<uint32_t>(sid)))
                : nullptr);
  }

  bool is_null() const { return bits_ == 0; }

  bool is_remote() const {
    return IsRemoteBits(bits_);
  }

  int32_t remote_surface_id() const {
    return RemoteSurfaceIdFromBits(bits_);
  }

  void* raw_handle() const { return reinterpret_cast<void*>(bits_); }

  void* local_raw_handle() const {
    return (is_null() || is_remote()) ? nullptr : raw_handle();
  }

  // On Windows, `HWND` is `::HWND__*`; in offline mock harnesses where `HWND`
  // is `void*`, `::HWND__*` converts implicitly without pulling `<windows.h>`.
  ::HWND__* local_hwnd() const {
    return static_cast<::HWND__*>(local_raw_handle());
  }

  static bool IsRemoteRaw(const void* raw) {
    return IsRemoteBits(reinterpret_cast<uintptr_t>(raw));
  }

  static int32_t RemoteSurfaceIdFromRaw(const void* raw) {
    return RemoteSurfaceIdFromBits(reinterpret_cast<uintptr_t>(raw));
  }

 private:
  explicit WinNativeSurfaceHandle(void* raw)
      : bits_(reinterpret_cast<uintptr_t>(raw)) {}

  static constexpr bool IsRemoteBits(uintptr_t bits) {
    return (bits & (uintptr_t{0xFFFFFFFFu} << 32)) == kWinRemoteHandleMask &&
           (bits & 0xFFFFFFFFu) != 0u;
  }

  static constexpr int32_t RemoteSurfaceIdFromBits(uintptr_t bits) {
    if (!IsRemoteBits(bits))
      return 0;
    return static_cast<int32_t>(bits & 0xFFFFFFFFu);
  }

  uintptr_t bits_ = 0;
};

inline void* MakeWinRemoteNativeHandle(int32_t sid) {
  return WinNativeSurfaceHandle::FromRemoteSurfaceId(sid).raw_handle();
}

inline bool IsWinRemoteNativeHandle(const void* handle) {
  return WinNativeSurfaceHandle::IsRemoteRaw(handle);
}

inline int32_t WinRemoteSurfaceIdFromHandle(const void* handle) {
  return WinNativeSurfaceHandle::RemoteSurfaceIdFromRaw(handle);
}

void PrepareRemoteLayer(ZanInvarLoader* owner,
                        int id,
                        views::NativeViewHost* host,
                        int radius);
void SyncRemoteLayer(ZanInvarLoader* owner,
                     int id,
                     views::NativeViewHost* host,
                     int radius);

void SyncRemoteSidebarLayer(ZanInvarLoader* owner,
                            int id,
                            views::NativeViewHost* host,
                            int radius,
                            bool align_right);
void ParkRemoteLayer(ZanInvarLoader* owner, int id);
void WatchRemotePresentation(ZanInvarLoader* owner,
                             int id,
                             base::RepeatingClosure changed);
bool RemoteLayerPresented(ZanInvarLoader* owner, int id);
// The width of the frame on its layer now, 0 with none.
int RemoteLayerWidth(ZanInvarLoader* owner, int id);

bool AttachWinRemoteSurfaceView(views::NativeViewHost* host,
                                int32_t sid,
                                bool forward_browser_shortcuts);
void SyncWinRemoteSurfaceBounds(views::NativeViewHost* host, int32_t sid);
void DetachWinRemoteSurfaceView(views::NativeViewHost* host, int32_t sid);
void FocusWinRemoteSurface(views::NativeViewHost* host, int32_t sid);
void FocusWinRemoteSurfaceForTemporaryIme(int32_t sid);
bool WinRemoteSurfaceHasFocus(int32_t sid);
bool WinRemoteSurfaceMounted(views::NativeViewHost* host, int32_t sid);
void SetWinRemoteBlurCallback(int32_t sid, base::RepeatingClosure blur);
void SetWinRemotePointerGestureCallback(
    int32_t sid,
    base::RepeatingCallback<void(bool left_down)> callback);
void SetWinRemoteFallbackFocusCallback(int32_t sid,
                                       base::RepeatingClosure fallback);
void SetWinRemoteTopResizePassthroughDip(int32_t sid, int dip);
void SetWinRemotePopupShortcutTarget(int32_t sid,
                                     base::RepeatingCallback<void*()> target);
bool WinRemotePointerStartedInSidebar(int32_t sid, bool keyboard);
void WinRemoteNotePopupPointerRequest(int32_t sid);
void WinRemoteFinishPopupPointer(int32_t sid);
void WinRemoteResetPopupPointer(int32_t sid);
bool IsWinRemoteSurfaceVisible(views::NativeViewHost* host, int32_t sid);
bool IsWinRemoteInputView(const views::View* view);
bool WinRemoteInputViewHasActiveTextInput(const views::View* view);

// Subscribes to runtime circuit-breaker notifications when the remote host
// disables itself (`FinishTrip`) and surfaces fail open to native Chromium
// chrome. Safe to unregister or destroy other subscribers from inside the
// callback.
base::CallbackListSubscription RegisterWinRemoteFallbackCallback(
    base::RepeatingClosure callback);

bool IsWinRemoteLoadAttempted();
const ZanWebViewApi* GetWinRemoteWebViewApi();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_WIN_H_
