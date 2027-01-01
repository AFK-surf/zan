#ifndef CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_WEB_CONTENTS_HOST_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_WEB_CONTENTS_HOST_H_

#include <cstdint>
#include <memory>
#include <optional>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_standalone_nav_log_policy.h"
#include "components/download/public/common/download_item.h"
#include "components/sessions/core/session_id.h"
#include "components/web_modal/web_contents_modal_dialog_host.h"
#include "components/web_modal/web_contents_modal_dialog_manager_delegate.h"
#include "content/public/browser/download_manager.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/web_contents_observer.h"
#include "extensions/buildflags/buildflags.h"
#include "ui/base/page_transition_types.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class ExternalProtocolObserver;
class GURL;
class Profile;

namespace content {
class NavigationHandle;
class WebContents;
}  // namespace content

namespace download {
class DownloadNavigationObserver;
}  // namespace download

#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
namespace extensions {
class NavigationExtensionEnabler;
}  // namespace extensions
#endif

namespace url {
class Origin;
}  // namespace url

namespace views {
class View;
}  // namespace views

namespace zan {

// Shared TabFeatures-aligned capability host for standalone WebContents that
// live outside a Browser's TabStripModel (Little Zan and Peek).
//
// Attaches idempotent tab helpers (external protocol observer, web-modal dialog
// manager + host, page-specific content settings, permission request manager,
// zoom controller, download navigation observer, autofill + password manager,
// find-in-page, favicon driver, session tab helper, translate client, extension
// tab/webNavigation helpers + standalone WindowController) and tears down owned
// observers, standalone window registration, and modal dialog delegate bindings
// cleanly before Promote or destruction so TabFeatures::Init takes over with
// zero DCHECKs or dangling delegates.
class ZanStandaloneWebContentsHost final
    : public content::WebContentsObserver,
      public content::DownloadManager::Observer,
      public download::DownloadItem::Observer,
      public web_modal::WebContentsModalDialogManagerDelegate,
      public web_modal::WebContentsModalDialogHost,
      public views::WidgetObserver {
 public:
  ZanStandaloneWebContentsHost();
  ZanStandaloneWebContentsHost(const ZanStandaloneWebContentsHost&) = delete;
  ZanStandaloneWebContentsHost& operator=(const ZanStandaloneWebContentsHost&) =
      delete;
  ~ZanStandaloneWebContentsHost() override;

  // Attaches standalone capabilities to `web_contents` hosted inside
  // `host_widget` / `content_view`. Safe to call after a previous Attach()
  // (detaches the prior binding first).
  void Attach(content::WebContents* web_contents,
              Profile* profile,
              views::Widget* host_widget,
              views::View* content_view,
              base::RepeatingCallback<void(bool blocked)> on_blocked_changed =
                  base::RepeatingCallback<void(bool)>());

  // Closes active web-modal dialogs, clears the modal dialog manager delegate,
  // notifies ModalDialogHostObservers of host destruction, and releases owned
  // WebContentsObservers before Promote or teardown. Pass `for_promote = true`
  // only when handing the WebContents into a Browser TabStripModel so an idle
  // self-created PermissionRequestManager can be reset for TabInterface
  // adoption. Idempotent.
  void DetachForPromoteOrDestroy(bool for_promote = false);

  // Returns true if a web-modal dialog is currently active on the attached
  // WebContents.
  bool IsModalDialogActive() const;

  // Returns true when this standalone host has armed or scheduled automatic
  // close for an empty initial direct-download navigation.
  bool IsPendingAutoCloseForDownload() const;

  // Forwards a user-initiated navigation targeting an allowed external scheme
  // (e.g. monoid://, mailto:, slack://) to Chromium's ExternalProtocolHandler.
  // Returns true when handled as an external protocol launch.
  static bool MaybeLaunchExternalProtocol(
      content::WebContents* source,
      const GURL& url,
      ui::PageTransition transition,
      bool user_gesture,
      const std::optional<url::Origin>& initiating_origin,
      content::WeakDocumentPtr initiator_document);

  // Notes, in the opt-in navigation log, a history step the window is about to
  // take on its own behalf, so that a step nothing here asked for stands out.
  void LogHistoryRequest(StandaloneHistorySource source, int step);

  // content::WebContentsObserver:
  void DidStartNavigation(
      content::NavigationHandle* navigation_handle) override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void WebContentsDestroyed() override;

  // content::DownloadManager::Observer:
  void OnDownloadCreated(content::DownloadManager* manager,
                         download::DownloadItem* item) override;
  void ManagerGoingDown(content::DownloadManager* manager) override;

  // download::DownloadItem::Observer:
  void OnDownloadUpdated(download::DownloadItem* item) override;
  void OnDownloadRemoved(download::DownloadItem* item) override;
  void OnDownloadDestroyed(download::DownloadItem* item) override;

  // web_modal::WebContentsModalDialogManagerDelegate:
  void SetWebContentsBlocked(content::WebContents* web_contents,
                             bool blocked) override;
  web_modal::WebContentsModalDialogHost* GetWebContentsModalDialogHost(
      content::WebContents* web_contents) override;
  bool IsWebContentsVisible(content::WebContents* web_contents) override;

  // web_modal::WebContentsModalDialogHost:
  gfx::NativeView GetHostView() const override;
  gfx::Point GetDialogPosition(const gfx::Size& size) override;
  gfx::Size GetMaximumDialogSize() override;
  void AddObserver(web_modal::ModalDialogHostObserver* observer) override;
  void RemoveObserver(web_modal::ModalDialogHostObserver* observer) override;
  void NotifyPositionRequiresUpdate() override;

  // views::WidgetObserver:
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetDestroying(views::Widget* widget) override;

 private:
#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
  class StandaloneBaseWindow;
  class StandaloneExtensionWindowController;
#endif

  void DetachInternal(bool for_promote, bool for_reattach_same_web_contents);
  void InvalidatePendingDownloadAutoClose();
  void MaybeAutoCloseForDownload(download::DownloadItem* item);
  void CloseIfStillEmptyForDownload(uint64_t expected_generation);
  gfx::Rect GetHostBounds() const;
  gfx::Rect GetContentBoundsInHost() const;

  raw_ptr<content::WebContents> web_contents_ = nullptr;
  raw_ptr<views::Widget> host_widget_ = nullptr;
  raw_ptr<views::View> content_view_ = nullptr;
  base::RepeatingCallback<void(bool)> on_blocked_changed_;
  bool detaching_ = false;
  bool created_permission_request_manager_ = false;
  bool download_close_scheduled_ = false;
  bool download_auto_close_armed_ = false;
  std::optional<int64_t> active_primary_main_frame_nav_id_;
  uint64_t main_frame_nav_generation_ = 0;

  std::unique_ptr<ExternalProtocolObserver> external_protocol_observer_;
  std::unique_ptr<download::DownloadNavigationObserver>
      download_navigation_observer_;
#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
  SessionID owned_extension_window_id_ = SessionID::InvalidValue();
  // Declared before `extension_window_controller_` so reverse-order teardown
  // unregisters from WindowControllerList while `standalone_base_window_` is
  // still alive.
  std::unique_ptr<StandaloneBaseWindow> standalone_base_window_;
  std::unique_ptr<StandaloneExtensionWindowController>
      extension_window_controller_;
  std::unique_ptr<extensions::NavigationExtensionEnabler>
      navigation_extension_enabler_;
#endif

  base::ObserverList<web_modal::ModalDialogHostObserver> observer_list_;
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  base::ScopedObservation<content::DownloadManager,
                          content::DownloadManager::Observer>
      download_manager_observation_{this};
  base::ScopedMultiSourceObservation<download::DownloadItem,
                                     download::DownloadItem::Observer>
      download_item_observations_{this};
  base::WeakPtrFactory<ZanStandaloneWebContentsHost> weak_ptr_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_WEB_CONTENTS_HOST_H_
