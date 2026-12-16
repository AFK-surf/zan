#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_MAC_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_GPU_MAC_H_

namespace views {
class NativeViewHost;
}

namespace zan {
class ZanInvarLoader;
void SyncRemoteLayer(ZanInvarLoader* owner,
                     int id,
                     views::NativeViewHost* host,
                     int radius);
}

#endif
