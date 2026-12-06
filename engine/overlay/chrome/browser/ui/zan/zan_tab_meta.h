#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_

#include "base/values.h"

class BrowserWindowInterface;

namespace content {
class WebContents;
}

namespace zan {

void PopulateTabMeta(content::WebContents* wc, base::DictValue& entry);
bool SetTabMuted(content::WebContents* wc, bool muted);
bool SetTabZoom(content::WebContents* wc, int percent);
bool DuplicateTabAtIndex(BrowserWindowInterface* browser, int index);
bool DiscardTabContents(content::WebContents* wc);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_
