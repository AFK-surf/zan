#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_MAC_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_MAC_H_

#include "base/functional/callback_forward.h"

namespace views {
class NativeViewHost;
}

namespace zan {
class ZanInvarLoader;
void SyncRemoteLayer(ZanInvarLoader* owner,
                     int id,
                     views::NativeViewHost* host,
                     int radius);

// Re-read RemoteLayerPresented on notification. Resizing and GPU loss
// withdraw a previous success and arm a new ticket for the replay.
void WatchRemotePresentation(ZanInvarLoader* owner,
                             int id,
                             base::RepeatingClosure changed);
bool RemoteLayerPresented(ZanInvarLoader* owner, int id);
}  // namespace zan

#endif
