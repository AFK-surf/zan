#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FULLSCREEN_SIDEBAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FULLSCREEN_SIDEBAR_H_

class BrowserWindowInterface;
class VerticalTabStripRegionView;

namespace zan {

enum class SidebarWindowMode { kWindowed, kBrowserFullscreen, kHiddenFullscreen };

bool CanFloatSidebarInFullscreen(BrowserWindowInterface* browser);
void SyncFullscreenSidebar(VerticalTabStripRegionView* region, SidebarWindowMode mode);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FULLSCREEN_SIDEBAR_H_
