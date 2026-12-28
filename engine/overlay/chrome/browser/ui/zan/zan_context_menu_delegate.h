#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_DELEGATE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_DELEGATE_H_

#include <memory>
#include <optional>

#include "components/renderer_context_menu/render_view_context_menu_base.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"

class ToolkitDelegateViews;

namespace content {
class WebContents;
}

namespace ui {
class SimpleMenuModel;
}

namespace views {
class Widget;
}

namespace zan {

// Seam for chrome/browser/ui/views/renderer_context_menu/
// render_view_context_menu_views.cc (Windows, Zan shell only), declared there
// again so the upstream target needs no new BUILD.gn dep. The web page's
// context menu is drawn by Pion + Invar (`kind = "context_menu"`); the native
// Views menu stays the fallback.

// A ToolkitDelegateViews (the native menu stays built, and the static_casts
// in RenderViewContextMenuViews stay valid) that hands RebuildMenu /
// UpdateMenuItem / Cancel to the Invar menu once that runs.
std::unique_ptr<ToolkitDelegateViews> CreateInvarContextMenuToolkitDelegate();

// Shows the menu through Invar; false leaves it to the native menu.
bool MaybeRunInvarContextMenu(RenderViewContextMenuBase::ToolkitDelegate* delegate,
                              views::Widget* parent,
                              const gfx::Point& screen_point,
                              ui::SimpleMenuModel* model,
                              content::WebContents* source);

// The open Invar menu's first-level window, for OnContextMenuShown observers;
// nullopt when the native menu runs.
std::optional<gfx::Rect> GetInvarContextMenuBounds(
    RenderViewContextMenuBase::ToolkitDelegate* delegate);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_DELEGATE_H_
