#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_GPU_MAC_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_GPU_MAC_H_

namespace views {
class NativeViewHost;
}

namespace zan {
void SyncSidebarLayer(int id, views::NativeViewHost* host, int radius);
}

#endif
