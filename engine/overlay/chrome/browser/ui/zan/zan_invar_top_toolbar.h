#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TOP_TOOLBAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TOP_TOOLBAR_H_

#include "base/memory/weak_ptr.h"
#include "base/values.h"

class BrowserWindowInterface;
namespace views {
class View;
}

namespace zan {
class ZanInvarSidebar;
void UpdateTopToolbar(BrowserWindowInterface* browser,
                      base::WeakPtr<ZanInvarSidebar> sidebar,
                      const base::DictValue& snapshot);
void RefreshTopToolbar(BrowserWindowInterface* browser);
views::View* TopToolbarPopupAnchor(BrowserWindowInterface* browser);
}  // namespace zan

#endif
