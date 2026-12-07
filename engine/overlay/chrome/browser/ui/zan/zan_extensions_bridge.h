#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EXTENSIONS_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EXTENSIONS_BRIDGE_H_

#include <map>
#include <string>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/toolbar/toolbar_actions_model.h"
#include "extensions/browser/extension_host_registry.h"

class BrowserWindowInterface;

namespace zan {

// Bridges Chromium's native extension toolbar model (ToolbarActionsModel +
// ExtensionsContainer) to the Zan shell. Lists installed extension actions with
// icon/badge/pin state, triggers the real MV3 action (popup anchored by the
// native ExtensionsToolbarDesktop), and persists pin state through
// ToolbarActionsModel::SetActionVisibility.
class ZanExtensionsBridge
    : public ToolbarActionsModel::Observer,
      public extensions::ExtensionHostRegistry::Observer {
 public:
  // `on_changed` runs (coalesced, posted) whenever the action list, pin state,
  // icons or badges change.
  ZanExtensionsBridge(BrowserWindowInterface* browser,
                      base::RepeatingClosure on_changed);
  ZanExtensionsBridge(const ZanExtensionsBridge&) = delete;
  ZanExtensionsBridge& operator=(const ZanExtensionsBridge&) = delete;
  ~ZanExtensionsBridge() override;

  // Returns ZanExtensionAction[] (see shell/host-api.d.ts).
  base::ListValue ListActions();

  // Each returns an empty string on success, otherwise an error code that the
  // host handler forwards as the promise rejection reason.
  std::string TriggerAction(const std::string& id);
  std::string SetPinned(const std::string& id, bool pinned);
  void OpenExtensionsPage();

  // Called by the host handler when the active tab changes (per-tab badges).
  void NotifyActiveTabChanged();

  // Called when the user explicitly changes top toolbar visibility so any
  // pending popup-triggered auto-hide is cancelled.
  void CancelTemporaryToolbarReveal();

  // ToolbarActionsModel::Observer:
  void OnToolbarActionAdded(const ToolbarActionsModel::ActionId& id) override;
  void OnToolbarActionRemoved(const ToolbarActionsModel::ActionId& id) override;
  void OnToolbarActionUpdated(const ToolbarActionsModel::ActionId& id) override;
  void OnToolbarModelInitialized() override;
  void OnToolbarPinnedActionsChanged() override;
  void OnToolbarActionsModelShutdown() override;

  // extensions::ExtensionHostRegistry::Observer:
  void OnExtensionHostDestroyed(content::BrowserContext* browser_context,
                                extensions::ExtensionHost* host) override;
  void OnExtensionHostRegistryShutdown(
      extensions::ExtensionHostRegistry* registry) override;

 private:
  void ScheduleNotify();
  void FlushNotify();
  void EnsureIconObserver(const std::string& id);
  void RestoreTemporaryToolbarIfPopupClosed();
  base::DictValue SerializeAction(const std::string& id, bool pinned);

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<ToolbarActionsModel> model_ = nullptr;
  base::RepeatingClosure on_changed_;
  bool notify_pending_ = false;
  std::string temp_toolbar_action_id_;
  base::OneShotTimer temp_toolbar_fallback_timer_;
  std::map<std::string, base::CallbackListSubscription> icon_subscriptions_;
  base::ScopedObservation<ToolbarActionsModel, ToolbarActionsModel::Observer>
      observation_{this};
  base::ScopedObservation<extensions::ExtensionHostRegistry,
                          extensions::ExtensionHostRegistry::Observer>
      host_registry_observation_{this};
  base::WeakPtrFactory<ZanExtensionsBridge> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EXTENSIONS_BRIDGE_H_
