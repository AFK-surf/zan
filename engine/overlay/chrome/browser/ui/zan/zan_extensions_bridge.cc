#include "chrome/browser/ui/zan/zan_extensions_bridge.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/i18n/case_conversion.h"
#include "base/location.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/extensions/extensions_container.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/toolbar/toolbar_action_view_model.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "components/sessions/content/session_tab_helper.h"
#include "content/public/browser/web_contents.h"
#include "extensions/browser/extension_action.h"
#include "extensions/browser/extension_action_manager.h"
#include "extensions/browser/extension_host.h"
#include "extensions/browser/extension_host_registry.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/common/extension.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/webui/web_ui_util.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_rep.h"

namespace zan {

namespace {

// Encode at 2x so 16px sidebar icons stay crisp on Retina / 200% displays.
constexpr float kIconScale = 2.0f;

std::string IconDataUrl(const gfx::Image& image) {
  if (image.IsEmpty()) {
    return std::string();
  }
  const gfx::ImageSkia skia = image.AsImageSkia();
  if (skia.isNull()) {
    return std::string();
  }
  const gfx::ImageSkiaRep& rep = skia.GetRepresentation(kIconScale);
  if (rep.is_null()) {
    return std::string();
  }
  return webui::GetBitmapDataUrl(rep.GetBitmap());
}

}  // namespace

ZanExtensionsBridge::ZanExtensionsBridge(BrowserWindowInterface* browser,
                                         base::RepeatingClosure on_changed)
    : browser_(browser), on_changed_(std::move(on_changed)) {
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  model_ = profile ? ToolbarActionsModel::Get(profile) : nullptr;
  if (model_) {
    observation_.Observe(model_.get());
  }
  if (profile) {
    if (auto* host_registry =
            extensions::ExtensionHostRegistry::Get(profile)) {
      host_registry_observation_.Observe(host_registry);
    }
  }
}

ZanExtensionsBridge::~ZanExtensionsBridge() = default;

base::ListValue ZanExtensionsBridge::ListActions() {
  base::ListValue list;
  if (!model_ || !browser_ || !model_->actions_initialized()) {
    return list;
  }

  // Pinned actions first in the user's native toolbar order, then the rest
  // alphabetically by name.
  const std::vector<ToolbarActionsModel::ActionId>& pinned =
      model_->pinned_action_ids();
  std::vector<std::pair<std::u16string, ToolbarActionsModel::ActionId>> rest;
  for (const ToolbarActionsModel::ActionId& id : model_->action_ids()) {
    if (!std::ranges::contains(pinned, id)) {
      rest.emplace_back(base::i18n::ToLower(model_->GetExtensionName(id)), id);
    }
  }
  std::sort(rest.begin(), rest.end());

  for (const ToolbarActionsModel::ActionId& id : pinned) {
    if (model_->HasAction(id)) {
      list.Append(SerializeAction(id, /*pinned=*/true));
    }
  }
  for (const auto& [unused_name, id] : rest) {
    list.Append(SerializeAction(id, /*pinned=*/false));
  }
  return list;
}

base::DictValue ZanExtensionsBridge::SerializeAction(const std::string& id,
                                                     bool pinned) {
  base::DictValue dict;
  dict.Set("id", id);
  dict.Set("name", base::UTF16ToUTF8(model_->GetExtensionName(id)));
  dict.Set("pinned", pinned);

  Profile* profile = browser_->GetProfile();
  TabStripModel* tab_strip = browser_->GetTabStripModel();
  content::WebContents* active_wc =
      tab_strip ? tab_strip->GetActiveWebContents() : nullptr;
  // IdForTab() returns SessionID::InvalidValue() (-1 ==
  // ExtensionAction::kDefaultTabId) for a null WebContents, so the action's
  // global state is used when no tab is active.
  const int tab_id = sessions::SessionTabHelper::IdForTab(active_wc).id();

  const extensions::Extension* extension =
      extensions::ExtensionRegistry::Get(profile)->GetExtensionById(
          id, extensions::ExtensionRegistry::ENABLED);
  extensions::ExtensionAction* action =
      extension ? extensions::ExtensionActionManager::Get(profile)
                      ->GetExtensionAction(*extension)
                : nullptr;

  ToolbarActionViewModel* view_model = nullptr;
  if (ExtensionsContainer* container = ExtensionsContainer::From(*browser_)) {
    view_model = container->GetActionForId(id);
    EnsureIconObserver(id);
  }

  bool enabled = false;
  if (view_model && active_wc) {
    enabled = view_model->IsEnabled(active_wc);
  } else if (action) {
    enabled = action->GetIsVisible(tab_id);
  }
  dict.Set("enabled", enabled);
  dict.Set("hasPopup", action ? action->HasPopup(tab_id) : false);

  if (action) {
    // Raw action icon without the native badge overlay: the shell draws the
    // badge itself so it scales with the sidebar.
    gfx::Image icon = action->GetExplicitlySetIcon(tab_id);
    if (icon.IsEmpty()) {
      icon = action->GetDeclarativeIcon(tab_id);
    }
    if (icon.IsEmpty()) {
      icon = action->GetDefaultIconImage();
    }
    const std::string icon_url = IconDataUrl(icon);
    if (!icon_url.empty()) {
      dict.Set("iconDataUrl", icon_url);
    }

    const std::string badge_text = action->GetDisplayBadgeText(tab_id);
    if (!badge_text.empty()) {
      dict.Set("badgeText", badge_text);
      const SkColor bg = action->GetBadgeBackgroundColor(tab_id);
      if (SkColorGetA(bg) != 0) {
        dict.Set("badgeColor",
                 base::StringPrintf("#%02X%02X%02X", SkColorGetR(bg),
                                    SkColorGetG(bg), SkColorGetB(bg)));
      }
    }
  }
  return dict;
}

void ZanExtensionsBridge::EnsureIconObserver(const std::string& id) {
  if (icon_subscriptions_.contains(id)) {
    return;
  }
  ExtensionsContainer* container =
      browser_ ? ExtensionsContainer::From(*browser_) : nullptr;
  ToolbarActionViewModel* view_model =
      container ? container->GetActionForId(id) : nullptr;
  if (!view_model) {
    return;
  }
  // Default icons load asynchronously (extensions::IconImage); the native view
  // model fires this once pixels arrive, so the shell gets the real icon.
  icon_subscriptions_.emplace(
      id, view_model->RegisterIconUpdateObserver(
              base::BindRepeating(&ZanExtensionsBridge::ScheduleNotify,
                                  weak_factory_.GetWeakPtr())));
}

std::string ZanExtensionsBridge::TriggerAction(const std::string& id) {
  if (!model_ || !browser_) {
    return "extensions_unavailable";
  }
  if (!model_->HasAction(id)) {
    return "extension_not_found";
  }
  ExtensionsContainer* container = ExtensionsContainer::From(*browser_);
  if (!container) {
    return "extensions_container_unavailable";
  }
  ToolbarActionViewModel* view_model = container->GetActionForId(id);
  if (!view_model) {
    return "extension_not_found";
  }
  // Ensure the native toolbar is visible and laid out before anchoring a
  // real MV3 popup so ExtensionsToolbarDesktop never anchors off-screen.
  Profile* profile = browser_->GetProfile();
  TabStripModel* tab_strip = browser_->GetTabStripModel();
  content::WebContents* active_wc =
      tab_strip ? tab_strip->GetActiveWebContents() : nullptr;
  const int tab_id = sessions::SessionTabHelper::IdForTab(active_wc).id();
  const extensions::Extension* extension =
      profile ? extensions::ExtensionRegistry::Get(profile)->GetExtensionById(
                    id, extensions::ExtensionRegistry::ENABLED)
              : nullptr;
  extensions::ExtensionAction* action =
      extension ? extensions::ExtensionActionManager::Get(profile)
                      ->GetExtensionAction(*extension)
                : nullptr;
  const bool has_popup = action && action->HasPopup(tab_id);
  const bool was_hidden = IsTopToolbarHiddenForBrowser(browser_);
  if (has_popup && (was_hidden || !temp_toolbar_action_id_.empty())) {
    if (was_hidden) {
      SetTopToolbarVisible(browser_, true);
    }
    temp_toolbar_action_id_ = id;
    temp_toolbar_fallback_timer_.Start(
        FROM_HERE, base::Seconds(2),
        base::BindOnce(
            &ZanExtensionsBridge::RestoreTemporaryToolbarIfPopupClosed,
            weak_factory_.GetWeakPtr()));
  }
  // kMenuEntry: same path as clicking the entry in Chrome's Extensions menu.
  // ExtensionsToolbarDesktop pops an unpinned action out into the toolbar and
  // anchors the real MV3 popup there (or runs action.onClicked).
  view_model->ExecuteUserAction(
      ToolbarActionViewModel::InvocationSource::kMenuEntry);
  return std::string();
}

void ZanExtensionsBridge::CancelTemporaryToolbarReveal() {
  temp_toolbar_action_id_.clear();
  temp_toolbar_fallback_timer_.Stop();
}

void ZanExtensionsBridge::OnExtensionHostDestroyed(
    content::BrowserContext* browser_context,
    extensions::ExtensionHost* host) {
  if (temp_toolbar_action_id_.empty() || !host || !browser_ ||
      host->extension_id() != temp_toolbar_action_id_) {
    return;
  }
  Profile* host_profile =
      browser_context ? Profile::FromBrowserContext(browser_context) : nullptr;
  Profile* browser_profile = browser_->GetProfile();
  if (!host_profile || !browser_profile ||
      host_profile->GetOriginalProfile() !=
          browser_profile->GetOriginalProfile()) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanExtensionsBridge::RestoreTemporaryToolbarIfPopupClosed,
                     weak_factory_.GetWeakPtr()));
}

void ZanExtensionsBridge::OnExtensionHostRegistryShutdown(
    extensions::ExtensionHostRegistry* registry) {
  host_registry_observation_.Reset();
  CancelTemporaryToolbarReveal();
}

void ZanExtensionsBridge::RestoreTemporaryToolbarIfPopupClosed() {
  if (temp_toolbar_action_id_.empty() || !browser_) {
    return;
  }
  ExtensionsContainer* container = ExtensionsContainer::From(*browser_);
  ToolbarActionViewModel* view_model =
      container ? container->GetActionForId(temp_toolbar_action_id_) : nullptr;
  if (view_model && view_model->IsShowingPopup()) {
    return;
  }
  CancelTemporaryToolbarReveal();
  SetTopToolbarVisible(browser_, false);
}

std::string ZanExtensionsBridge::SetPinned(const std::string& id,
                                           bool pinned) {
  if (!model_ || !browser_) {
    return "extensions_unavailable";
  }
  if (!model_->HasAction(id)) {
    return "extension_not_found";
  }
  if (model_->IsActionPinned(id) == pinned) {
    return std::string();
  }
  // SetActionVisibility() DCHECKs both of these.
  if (model_->IsActionForcePinned(id)) {
    return "pin_forced_by_policy";
  }
  if (browser_->GetProfile()->IsOffTheRecord()) {
    return "pin_disallowed_incognito";
  }
  model_->SetActionVisibility(id, pinned);
  return std::string();
}

void ZanExtensionsBridge::OpenExtensionsPage() {
  if (browser_) {
    chrome::ExecuteCommand(browser_, IDC_MANAGE_EXTENSIONS);
  }
}

void ZanExtensionsBridge::NotifyActiveTabChanged() {
  ScheduleNotify();
}

void ZanExtensionsBridge::OnToolbarActionAdded(
    const ToolbarActionsModel::ActionId& id) {
  ScheduleNotify();
}

void ZanExtensionsBridge::OnToolbarActionRemoved(
    const ToolbarActionsModel::ActionId& id) {
  icon_subscriptions_.erase(id);
  ScheduleNotify();
}

void ZanExtensionsBridge::OnToolbarActionUpdated(
    const ToolbarActionsModel::ActionId& id) {
  ScheduleNotify();
}

void ZanExtensionsBridge::OnToolbarModelInitialized() {
  ScheduleNotify();
}

void ZanExtensionsBridge::OnToolbarPinnedActionsChanged() {
  ScheduleNotify();
}

void ZanExtensionsBridge::OnToolbarActionsModelShutdown() {
  icon_subscriptions_.clear();
  observation_.Reset();
  model_ = nullptr;
}

void ZanExtensionsBridge::ScheduleNotify() {
  if (notify_pending_) {
    return;
  }
  notify_pending_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanExtensionsBridge::FlushNotify,
                                weak_factory_.GetWeakPtr()));
}

void ZanExtensionsBridge::FlushNotify() {
  notify_pending_ = false;
  if (on_changed_) {
    on_changed_.Run();
  }
}

}  // namespace zan
