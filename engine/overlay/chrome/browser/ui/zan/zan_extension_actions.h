#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EXTENSION_ACTIONS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EXTENSION_ACTIONS_H_

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/toolbar/toolbar_actions_model.h"
#include "extensions/browser/extension_action_icon_factory.h"

class BrowserWindowInterface;
class Profile;

namespace content {
class WebContents;
}

namespace extensions {
class Extension;
class ExtensionAction;
}

namespace views {
class View;
}

namespace zan {

class ZanExtensionsBridge : public ToolbarActionsModel::Observer,
                            public ProfileObserver {
 public:
  explicit ZanExtensionsBridge(base::RepeatingClosure on_changed);
  ZanExtensionsBridge(const ZanExtensionsBridge&) = delete;
  ZanExtensionsBridge& operator=(const ZanExtensionsBridge&) = delete;
  ~ZanExtensionsBridge() override;

  void SetProfile(Profile* profile,
                  const std::string& icon_scope_key,
                  const std::string& window_id);
  void Reset();

  base::ListValue BuildSnapshotList(content::WebContents* active_contents,
                                    bool* any_icon_pushed = nullptr);

  bool TriggerAction(BrowserWindowInterface* browser,
                     const std::string& extension_id,
                     views::View* anchor_view);

  void CloseActivePopup(views::View* anchor_view);
  bool SetPinned(const std::string& extension_id, bool pinned);

  // ToolbarActionsModel::Observer:
  void OnToolbarActionAdded(const ToolbarActionsModel::ActionId& id) override;
  void OnToolbarActionRemoved(const ToolbarActionsModel::ActionId& id) override;
  void OnToolbarActionUpdated(const ToolbarActionsModel::ActionId& id) override;
  void OnToolbarModelInitialized() override;
  void OnToolbarPinnedActionsChanged() override;
  void OnToolbarActionsModelShutdown() override;

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override;

 private:
  class IconEntry;

  bool IsActionEnabled(const extensions::Extension* ext,
                       extensions::ExtensionAction* action,
                       content::WebContents* active_contents,
                       int tab_id) const;
  void EnsureIconFactories();
  void NotifyChanged();
  void OnIconFactoryUpdated(const std::string& extension_id);

  base::RepeatingClosure on_changed_;
  raw_ptr<Profile> profile_ = nullptr;
  raw_ptr<ToolbarActionsModel> model_ = nullptr;
  std::string icon_scope_key_;
  std::string window_id_;
  std::string active_popup_ext_id_;
  uint64_t active_popup_seq_ = 0;
  std::map<std::string, std::unique_ptr<IconEntry>> icon_entries_;
  base::ScopedObservation<ToolbarActionsModel, ToolbarActionsModel::Observer>
      model_observation_{this};
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  base::WeakPtrFactory<ZanExtensionsBridge> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EXTENSION_ACTIONS_H_
