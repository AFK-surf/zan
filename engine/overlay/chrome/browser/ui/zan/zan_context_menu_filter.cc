#include "chrome/browser/ui/zan/zan_context_menu_filter.h"

#include <vector>

#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ui/zan/zan_context_menu_filter_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/base/models/menu_model.h"
#include "ui/menus/simple_menu_model.h"

namespace zan {

static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_ASK_GOOGLE_ABOUT_THIS_PAGE));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_LENS_REGION_SEARCH));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEARCHLENSFORIMAGE));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEARCHLENSFORVIDEOFRAME));
static_assert(IsGoogleOnlyContextMenuCommand(IDC_CONTENT_CONTEXT_GLIC));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_GLIC_SMART_SUGGESTION));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_GLICSHAREIMAGE));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_CONTEXTUAL_TASKS_SUBMENU));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SAVE_TO_MEMORY_BANKS));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_BROWSE_MEMORY_BANKS));
static_assert(IsGoogleOnlyContextMenuCommand(IDC_CONTENT_CONTEXT_INDIGO));
static_assert(IsGoogleOnlyContextMenuCommand(IDC_SEND_TAB_TO_SELF));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEND_TAB_TO_SELF_DEVICE1));
// send_tab_to_self::kMaxDevices == 5 (send_tab_to_self_sub_menu_model.h).
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEND_TAB_TO_SELF_DEVICE1 + 4));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEND_TAB_TO_SELF_MANAGE_DEVICES));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEND_TAB_TO_SELF_SIGN_IN));
static_assert(IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SHARING_CLICK_TO_CALL_MULTIPLE_DEVICES));
static_assert(IsGoogleOnlyContextMenuCommand(IDC_ROUTE_MEDIA));
// Kept on purpose.
static_assert(!IsGoogleOnlyContextMenuCommand(IDC_CONTENT_CONTEXT_TRANSLATE));
static_assert(!IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_GENERATE_QR_CODE));
static_assert(!IsGoogleOnlyContextMenuCommand(IDC_LIVE_CAPTION));
static_assert(!IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEARCHWEBFOR));
static_assert(!IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEARCHWEBFORIMAGE));
static_assert(!IsGoogleOnlyContextMenuCommand(
    IDC_CONTENT_CONTEXT_SEARCHWEBFORVIDEOFRAME));

namespace {

bool HasVisibleItems(const ui::SimpleMenuModel& model) {
  for (size_t i = 0; i < model.GetItemCount(); ++i) {
    if (model.GetTypeAt(i) != ui::MenuModel::TYPE_SEPARATOR &&
        model.IsVisibleAt(i)) {
      return true;
    }
  }
  return false;
}

void FilterModel(ui::SimpleMenuModel& model,
                 std::initializer_list<ui::SimpleMenuModel*> submenus) {
  for (size_t i = 0; i < model.GetItemCount(); ++i) {
    if (model.GetTypeAt(i) == ui::MenuModel::TYPE_SEPARATOR) {
      continue;
    }
    bool hide = IsGoogleOnlyContextMenuCommand(model.GetCommandIdAt(i));
    if (!hide && model.GetTypeAt(i) == ui::MenuModel::TYPE_SUBMENU) {
      const ui::MenuModel* child = model.GetSubmenuModelAt(i);
      for (ui::SimpleMenuModel* submenu : submenus) {
        if (submenu && child == submenu && submenu != &model) {
          FilterModel(*submenu, {});
          hide = !HasVisibleItems(*submenu);
          break;
        }
      }
    }
    if (hide) {
      model.SetVisibleAt(i, false);
    }
  }

  std::vector<ContextMenuEntry> entries;
  entries.reserve(model.GetItemCount());
  for (size_t i = 0; i < model.GetItemCount(); ++i) {
    entries.push_back(
        {.is_separator = model.GetTypeAt(i) == ui::MenuModel::TYPE_SEPARATOR,
         .visible = model.IsVisibleAt(i)});
  }
  const std::vector<bool> visible = CollapseContextMenuSeparators(entries);
  // Back to front so earlier indices stay valid. Nothing holds separator
  // indices: upstream InitMenu() removes stray separators the same way. The
  // Views menu built in Init() is rebuilt by the caller; Cocoa builds its menu
  // after this.
  for (size_t i = entries.size(); i-- > 0;) {
    if (entries[i].is_separator && !visible[i]) {
      model.RemoveItemAt(i);
    }
  }
}

}  // namespace

void HideGoogleOnlyContextMenuItems(
    ui::SimpleMenuModel* menu,
    std::initializer_list<ui::SimpleMenuModel*> submenus) {
  if (!menu || !IsShellEnabled()) {
    return;
  }
  FilterModel(*menu, submenus);
}

void HideGoogleOnlyPageContextMenuItems(ui::SimpleMenuModel* menu_model) {
  if (!menu_model || !IsShellEnabled()) {
    return;
  }
  ui::SimpleMenuModel* video_frame = nullptr;
  ui::SimpleMenuModel* contextual_tasks = nullptr;
  for (size_t i = 0; i < menu_model->GetItemCount(); ++i) {
    if (menu_model->GetTypeAt(i) != ui::MenuModel::TYPE_SUBMENU) {
      continue;
    }
    // Both are ui::SimpleMenuModel members of RenderViewContextMenu.
    const int id = menu_model->GetCommandIdAt(i);
    if (id == IDC_CONTENT_CONTEXT_VIDEO_FRAME) {
      video_frame =
          static_cast<ui::SimpleMenuModel*>(menu_model->GetSubmenuModelAt(i));
    } else if (id == IDC_CONTENT_CONTEXT_CONTEXTUAL_TASKS_SUBMENU) {
      contextual_tasks =
          static_cast<ui::SimpleMenuModel*>(menu_model->GetSubmenuModelAt(i));
    }
  }
  FilterModel(*menu_model, {video_frame, contextual_tasks});
}

}  // namespace zan
