#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_MAC_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_MAC_H_

#include "base/callback_list.h"
#include "base/functional/callback_forward.h"

struct ZanWebViewApi;

namespace views {
class NativeViewHost;
}

namespace zan {
class ZanInvarLoader;
bool IsMacRemoteLoadAttempted();
const ZanWebViewApi* GetMacRemoteWebViewApi();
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

// Clears the displayed texture and stops rendering while hidden, keeping the
// RemoteHost binding, target rect, and buffer pool warm until
// SyncRemoteLayer(..., nullptr, 0) unbinds and releases them.
void ParkRemoteLayer(ZanInvarLoader* owner, int id);

// Re-read RemoteLayerPresented on notification. Resizing and GPU loss
// withdraw a previous success and arm a new ticket for the replay. A null
// `changed` stops the watch; after a success the texture stays.
void WatchRemotePresentation(ZanInvarLoader* owner,
                             int id,
                             base::RepeatingClosure changed);
bool RemoteLayerPresented(ZanInvarLoader* owner, int id);
// The width of the frame on its layer now, 0 with none.
int RemoteLayerWidth(ZanInvarLoader* owner, int id);
base::CallbackListSubscription RegisterMacRemoteFallbackCallback(
    base::RepeatingClosure callback);
}  // namespace zan

#endif
