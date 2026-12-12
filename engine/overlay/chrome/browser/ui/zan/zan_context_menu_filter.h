#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_H_

#include <initializer_list>

namespace ui {
class SimpleMenuModel;
}  // namespace ui

namespace zan {

// Hides Google-only entries (Lens, Gemini/Glic, Ask Google, memory banks,
// Send Tab to Self, Cast, ...; see zan_context_menu_filter_policy.h) from a
// fully built web page context menu model, before the platform menu (Views or
// Cocoa) shows it. No-op unless the Zan shell is enabled.
//
// Items are hidden with SimpleMenuModel::SetVisibleAt() so command ids keep
// their indices. Separators left leading, trailing or adjacent are removed
// rather than hidden: the Cocoa builder adds every separator regardless of
// visibility. `submenus` are the SimpleMenuModels the menu may attach as
// submenus (MenuModel has no RTTI-free downcast); they are filtered too, and
// their parent item is hidden when nothing visible is left in them.
void HideGoogleOnlyContextMenuItems(
    ui::SimpleMenuModel* menu,
    std::initializer_list<ui::SimpleMenuModel*> submenus);

// HideGoogleOnlyContextMenuItems() for RenderViewContextMenu's `menu_model_`,
// with its own submenus: RenderViewContextMenu keeps video_frame_submenu_model_
// and contextual_tasks_submenu_model_ private, so they are found as the
// SimpleMenuModels it attaches under IDC_CONTENT_CONTEXT_VIDEO_FRAME and
// IDC_CONTENT_CONTEXT_CONTEXTUAL_TASKS_SUBMENU. Called from
// RenderViewContextMenuViews::Show() and RenderViewContextMenuMacCocoa::Show()
// (engine/patches/0008-page-context-menu.patch declares it in both files so
// their upstream BUILD.gn targets stay untouched; keep them in sync).
void HideGoogleOnlyPageContextMenuItems(ui::SimpleMenuModel* menu_model);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_H_
