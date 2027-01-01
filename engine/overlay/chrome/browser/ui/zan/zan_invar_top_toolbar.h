#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TOP_TOOLBAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TOP_TOOLBAR_H_

#include <optional>

#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "ui/gfx/geometry/rect.h"

class BrowserWindowInterface;
namespace views {
class View;
}

namespace zan {
class ZanInvarSidebar;
struct TopToolbarBubbleAnchorInfo {
  gfx::Rect toolbar_bounds_in_screen;
  int leading_caption_inset = 0;
  int trailing_caption_inset = 0;
  int leading_seam_inset = 0;
  bool sidebar_visible = false;
  bool spans_window = false;
  bool is_mac = false;
};
void UpdateTopToolbar(BrowserWindowInterface* browser,
                      base::WeakPtr<ZanInvarSidebar> sidebar,
                      const base::DictValue& snapshot);
void RefreshTopToolbar(BrowserWindowInterface* browser);
views::View* TopToolbarPopupAnchor(BrowserWindowInterface* browser);
std::optional<TopToolbarBubbleAnchorInfo> TopToolbarBubbleAnchor(
    BrowserWindowInterface* browser);
}  // namespace zan

#endif
