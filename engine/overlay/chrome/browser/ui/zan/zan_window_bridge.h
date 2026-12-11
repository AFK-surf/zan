#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_

#include "base/values.h"

class BrowserWindowInterface;

namespace content {
class WebContents;
}

namespace zan {

bool SetTopToolbarVisible(BrowserWindowInterface* browser, bool visible);
base::DictValue GetSiteSecurityInfo(content::WebContents* wc);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_
