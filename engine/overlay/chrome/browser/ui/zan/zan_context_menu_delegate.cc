#include "chrome/browser/ui/zan/zan_context_menu_delegate.h"

#include <set>

#include "base/no_destructor.h"
#include "chrome/browser/ui/zan/zan_context_menu_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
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

  bool RunInvar(views::Widget* parent,
                const gfx::Point& screen_point,
                ui::SimpleMenuModel* model,
                content::WebContents* source) {
    if (invar_) {
      return false;
    }
    auto menu = std::make_unique<ZanContextMenuWidget>(model);
    if (!menu->Show(parent, screen_point, source)) {
      return false;
    }
    invar_ = std::move(menu);
    return true;
  }

  ZanContextMenuWidget* invar() { return invar_.get(); }

 private:
  // RenderViewContextMenuBase::ToolkitDelegate:
  void Cancel() override {
    if (invar_) {
      invar_->Cancel();
      return;
    }
    if (views::MenuItemView* menu = menu_view()) {
      if (views::MenuController* controller = menu->GetMenuController()) {
        controller->Cancel(views::MenuController::ExitType::kAll);
      }
    }
  }
  void RebuildMenu() override {
    if (invar_) {
      invar_->Rebuild();
      return;
    }
    if (views::MenuItemView* menu = menu_view()) {
      // The root item's delegate is the MenuModelAdapter that created it.
      static_cast<views::MenuModelAdapter*>(menu->GetDelegate())
          ->BuildMenu(menu);
    }
  }
  void UpdateMenuItem(int /*command_id*/,
                      bool /*enabled*/,
                      bool /*hidden*/,
                      const std::u16string& /*title*/) override {
    if (invar_) {
      invar_->Rebuild();
    }
  }

  std::unique_ptr<ZanContextMenuWidget> invar_;
};

}  // namespace

std::unique_ptr<ToolkitDelegateViews> CreateInvarContextMenuToolkitDelegate() {
  return std::make_unique<ZanToolkitDelegate>();
}

bool MaybeRunInvarContextMenu(
    RenderViewContextMenuBase::ToolkitDelegate* delegate,
    views::Widget* parent,
    const gfx::Point& screen_point,
    ui::SimpleMenuModel* model,
    content::WebContents* source) {
  ZanToolkitDelegate* zan = ZanToolkitDelegate::From(delegate);
  if (!zan || !parent || !model || !IsShellEnabled() || !IsInvarUiEnabled()) {
    return false;
  }
  return zan->RunInvar(parent, screen_point, model, source);
}

std::optional<gfx::Rect> GetInvarContextMenuBounds(
    RenderViewContextMenuBase::ToolkitDelegate* delegate) {
  ZanToolkitDelegate* zan = ZanToolkitDelegate::From(delegate);
  if (!zan || !zan->invar()) {
    return std::nullopt;
  }
  return zan->invar()->GetRootBoundsInScreen();
}

}  // namespace zan
