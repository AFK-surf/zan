#include "chrome/browser/ui/zan/zan_context_menu_delegate.h"

#include <set>

#include "base/no_destructor.h"
#include "components/renderer_context_menu/views/toolkit_delegate_views.h"
#include "ui/views/controls/menu/menu_controller.h"
#include "ui/views/controls/menu/menu_item_view.h"
#include "ui/views/controls/menu/menu_model_adapter.h"

namespace zan {

namespace {

std::set<RenderViewContextMenuBase::ToolkitDelegate*>& LiveDelegates() {
  static base::NoDestructor<std::set<RenderViewContextMenuBase::ToolkitDelegate*>>
      live;
  return *live;
}

// ToolkitDelegateViews keeps Cancel/RebuildMenu private, so their native
// halves go through the public MenuItemView API exactly as it does them.
class ZanToolkitDelegate : public ToolkitDelegateViews {
 public:
  ZanToolkitDelegate() { LiveDelegates().insert(this); }
  ZanToolkitDelegate(const ZanToolkitDelegate&) = delete;
  ZanToolkitDelegate& operator=(const ZanToolkitDelegate&) = delete;
  ~ZanToolkitDelegate() override { LiveDelegates().erase(this); }

  static ZanToolkitDelegate* From(
      RenderViewContextMenuBase::ToolkitDelegate* delegate) {
    return delegate && LiveDelegates().contains(delegate)
               ? static_cast<ZanToolkitDelegate*>(delegate)
               : nullptr;
  }

 private:
  // RenderViewContextMenuBase::ToolkitDelegate:
  void Cancel() override {
    if (views::MenuItemView* menu = menu_view()) {
      if (views::MenuController* controller = menu->GetMenuController()) {
        controller->Cancel(views::MenuController::ExitType::kAll);
      }
    }
  }
  void RebuildMenu() override {
    if (views::MenuItemView* menu = menu_view()) {
      // The root item's delegate is the MenuModelAdapter that created it.
      static_cast<views::MenuModelAdapter*>(menu->GetDelegate())
          ->BuildMenu(menu);
    }
  }
};

}  // namespace

std::unique_ptr<ToolkitDelegateViews> CreateInvarContextMenuToolkitDelegate() {
  return std::make_unique<ZanToolkitDelegate>();
}

bool MaybeRunInvarContextMenu(
    RenderViewContextMenuBase::ToolkitDelegate* /*delegate*/,
    views::Widget* /*parent*/,
    const gfx::Point& /*screen_point*/,
    ui::SimpleMenuModel* /*model*/,
    content::WebContents* /*source*/) {
  // The Invar menu windows (zan_context_menu_widget) land in the next change;
  // until then every menu is the native one.
  return false;
}

std::optional<gfx::Rect> GetInvarContextMenuBounds(
    RenderViewContextMenuBase::ToolkitDelegate* /*delegate*/) {
  return std::nullopt;
}

}  // namespace zan
