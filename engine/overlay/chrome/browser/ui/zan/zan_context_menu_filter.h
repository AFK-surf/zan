#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_H_

namespace ui {
class SimpleMenuModel;
}  // namespace ui

namespace zan {

// Hides Google-only entries (Lens, Gemini/Glic, Ask Google, memory banks,
// Send Tab to Self, Cast, ...; see zan_context_menu_filter_policy.h) from
// RenderViewContextMenu's `menu_model_` and its own submenus (`video_frame`
// and `contextual_tasks`), before the platform menu (Views or Cocoa) shows it.
// No-op unless the Zan shell is enabled. Called from
// RenderViewContextMenuViews::Show() and RenderViewContextMenuMacCocoa::Show()
// (engine/patches/0008-page-context-menu.patch declares it in both files so
// their upstream BUILD.gn targets stay untouched; keep them in sync).
void HideGoogleOnlyPageContextMenuItems(ui::SimpleMenuModel* menu_model);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_H_
