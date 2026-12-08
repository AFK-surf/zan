#ifndef CHROME_BROWSER_UI_ZAN_ZAN_HOST_HANDLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_HOST_HANDLER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/types/optional_ref.h"
#include "base/values.h"
#include "chrome/browser/picture_in_picture/picture_in_picture_window_manager.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "components/blocked_content/url_list_manager.h"
#include "components/webapps/browser/banners/app_banner_manager.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_ui_message_handler.h"

namespace zan {

class ZanDataBridge;
class ZanExtensionsBridge;
class ZanShellWebContentsTag;

class ZanHostHandler : public content::WebUIMessageHandler,
                       public content::WebContentsObserver,
                       public TabStripModelObserver,
                       public blocked_content::UrlListManager::Observer,
                       public webapps::AppBannerManager::Observer,
                       public PictureInPictureWindowManager::Observer {
 public:
  explicit ZanHostHandler(ZanShellWebContentsTag* tag);
  ZanHostHandler(const ZanHostHandler&) = delete;
  ZanHostHandler& operator=(const ZanHostHandler&) = delete;
  ~ZanHostHandler() override;

  void RegisterMessages() override;
  void OnJavascriptAllowed() override;
  void OnJavascriptDisallowed() override;

  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
  void OnTabWillBeRemoved(tabs::TabInterface* tab, int index) override;
  void OnTabChangedAt(tabs::TabInterface* tab,
                      TabChangeType change_type) override;
  void OnTabPinnedStateChanged(tabs::TabInterface* tab, int index) override;
  void OnSplitTabChanged(const SplitTabChange& change) override;
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;

  // blocked_content::UrlListManager::Observer:
  void BlockedUrlAdded(int32_t id, const GURL& url) override;
  void OnUrlListManagerDestroying(
      blocked_content::UrlListManager* manager) override;

  // webapps::AppBannerManager::Observer:
  void OnInstallableWebAppStatusUpdated(
      webapps::InstallableWebAppCheckResult result,
      base::optional_ref<const webapps::WebAppBannerData> data) override;
  void OnInstall() override;

  // content::WebContentsObserver:
  void WebContentsDestroyed() override;

  // PictureInPictureWindowManager::Observer:
  void OnEnterPictureInPicture() override;
  void OnExitPictureInPicture() override;

 private:
  void StopObserving();
  void RebindActiveTabStripObserver();
  void ResetActiveTabObservers();
  void UpdateActiveTabObservers();
  void OnActiveTabWillDiscardContents(tabs::TabInterface* tab,
                                      content::WebContents* old_contents,
                                      content::WebContents* new_contents);
  void SubscribeToNativeSurfaces();
  void EmitOverlayRequest(const base::Value& request);
  void EmitSharedStateChange(uintptr_t origin_id,
                             const base::DictValue& payload);
  void EmitAtcSpaceRouted(const std::string& space_id,
                          int tab_id,
                          bool activate_space);
  void HandleInvoke(const base::ListValue& args);
  void Resolve(int request_id, base::Value result);
  void Reject(int request_id, const std::string& message);
  void EmitEvent(const std::string& type, base::Value payload);

  base::DictValue BuildSnapshot();
  void PushSnapshot();
  void PushExtensions();
  bool HandleExtensionsInvoke(int request_id,
                              const std::string& method,
                              const base::DictValue& params);
  bool HandlePrimitivesInvoke(int request_id,
                              const std::string& method,
                              const base::DictValue& params);
  std::optional<int> FindTabIndexById(int tab_id) const;
  content::WebContents* ResolveTargetWebContents(
      const base::DictValue& params) const;

  raw_ptr<ZanShellWebContentsTag> tag_;
  raw_ptr<TabStripModel> observed_model_ = nullptr;
  // Both are safe to outlive their lists (CallbackListSubscription unbinds
  // through a WeakPtr), which matters because the surfaces are destroyed
  // before the sidebar WebContents that owns this handler.
  base::CallbackListSubscription peek_state_subscription_;
  base::CallbackListSubscription overlay_request_subscription_;
  base::CallbackListSubscription shared_store_subscription_;
  base::CallbackListSubscription window_group_subscription_;
  base::CallbackListSubscription atc_routed_subscription_;
  base::CallbackListSubscription will_discard_subscription_;
  base::ScopedObservation<blocked_content::UrlListManager,
                          blocked_content::UrlListManager::Observer>
      popup_blocker_observation_{this};
  base::ScopedObservation<webapps::AppBannerManager,
                          webapps::AppBannerManager::Observer>
      app_banner_observation_{this};
  base::ScopedObservation<PictureInPictureWindowManager,
                          PictureInPictureWindowManager::Observer>
      pip_observation_{this};
  std::unique_ptr<ZanExtensionsBridge> extensions_;
  std::unique_ptr<ZanDataBridge> data_bridge_;
  int64_t revision_ = 0;
  uint64_t show_profile_seq_ = 0;
  base::WeakPtrFactory<ZanHostHandler> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_HOST_HANDLER_H_
