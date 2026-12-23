#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_WIN_H_

#include <cstdint>

#include "base/callback_list.h"
#include "base/functional/callback_forward.h"

namespace views {
class NativeViewHost;
}

namespace zan {
class ZanInvarLoader;

// Tagged opaque native-view handle returned by `ZanInvarLoader::Remote()` on
// Windows. High 32 bits carry the ASCII tag `'ZANR'`, which cannot collide
// with Win32 HWND values (32-bit user handle table indices).
inline constexpr uintptr_t kWinRemoteHandleMask = uintptr_t{0x5A414E52u} << 32;

inline void* MakeWinRemoteNativeHandle(int32_t sid) {
  return sid > 0 ? reinterpret_cast<void*>(kWinRemoteHandleMask |
                                           static_cast<uintptr_t>(
                                               static_cast<uint32_t>(sid)))
                 : nullptr;
}

inline bool IsWinRemoteNativeHandle(const void* handle) {
  const uintptr_t bits = reinterpret_cast<uintptr_t>(handle);
  return (bits & (uintptr_t{0xFFFFFFFFu} << 32)) == kWinRemoteHandleMask &&
         (bits & 0xFFFFFFFFu) != 0u;
}

inline int32_t WinRemoteSurfaceIdFromHandle(const void* handle) {
  if (!IsWinRemoteNativeHandle(handle))
    return 0;
  return static_cast<int32_t>(reinterpret_cast<uintptr_t>(handle) &
                              0xFFFFFFFFu);
}

void PrepareRemoteLayer(ZanInvarLoader* owner,
                        int id,
                        views::NativeViewHost* host,
                        int radius);
void SyncRemoteLayer(ZanInvarLoader* owner,
                     int id,
                     views::NativeViewHost* host,
                     int radius);
void ParkRemoteLayer(ZanInvarLoader* owner, int id);
void WatchRemotePresentation(ZanInvarLoader* owner,
                             int id,
                             base::RepeatingClosure changed);
bool RemoteLayerPresented(ZanInvarLoader* owner, int id);

bool AttachWinRemoteSurfaceView(views::NativeViewHost* host,
                                int32_t sid,
                                bool forward_browser_shortcuts);
void SyncWinRemoteSurfaceBounds(views::NativeViewHost* host, int32_t sid);
void DetachWinRemoteSurfaceView(views::NativeViewHost* host, int32_t sid);
void FocusWinRemoteSurface(views::NativeViewHost* host, int32_t sid);
bool WinRemoteSurfaceHasFocus(int32_t sid);
bool WinRemoteSurfaceMounted(views::NativeViewHost* host, int32_t sid);
void SetWinRemoteBlurCallback(int32_t sid, base::RepeatingClosure blur);
void SetWinRemoteTopResizePassthroughDip(int32_t sid, int dip);
void SetWinRemotePopupShortcutTarget(int32_t sid,
                                     base::RepeatingCallback<void*()> target);
bool WinRemotePointerStartedInSidebar(int32_t sid, bool keyboard);
void WinRemoteNotePopupPointerRequest(int32_t sid);
void WinRemoteFinishPopupPointer(int32_t sid);
void WinRemoteResetPopupPointer(int32_t sid);
bool IsWinRemoteSurfaceVisible(views::NativeViewHost* host, int32_t sid);

// Subscribes to runtime circuit-breaker fallback notifications when the remote
// host transitions to the legacy local DLL (`FinishTrip`). Safe to unregister
// or destroy other subscribers from inside the callback.
base::CallbackListSubscription RegisterWinRemoteFallbackCallback(
    base::RepeatingClosure callback);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_WIN_H_
