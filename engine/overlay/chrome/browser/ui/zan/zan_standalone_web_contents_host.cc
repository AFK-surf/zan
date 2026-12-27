#include "chrome/browser/ui/zan/zan_standalone_web_contents_host.h"

#include <string>
#include <utility>

#include "base/auto_reset.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/content_settings/page_specific_content_settings_delegate.h"
#include "chrome/browser/external_protocol/external_protocol_handler.h"
#include "chrome/browser/external_protocol/external_protocol_observer.h"
#include "chrome/browser/favicon/favicon_utils.h"
#include "chrome/browser/password_manager/chrome_password_manager_client.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_key.h"
#include "chrome/browser/ui/autofill/autofill_client_provider.h"
#include "chrome/browser/ui/autofill/autofill_client_provider_factory.h"
#include "chrome/browser/ui/zan/zan_standalone_web_contents_policy.h"
#include "components/content_settings/browser/page_specific_content_settings.h"
#include "components/download/content/factory/navigation_monitor_factory.h"
#include "components/download/content/public/download_navigation_observer.h"
#include "components/download/public/common/download_interrupt_reasons.h"
#include "components/find_in_page/find_tab_helper.h"
#include "components/permissions/permission_request_manager.h"
#include "components/web_modal/web_contents_modal_dialog_manager.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/download_item_utils.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/view.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace zan {

ZanStandaloneWebContentsHost::ZanStandaloneWebContentsHost() = default;

ZanStandaloneWebContentsHost::~ZanStandaloneWebContentsHost() {
  DetachForPromoteOrDestroy();
}

void ZanStandaloneWebContentsHost::Attach(
    content::WebContents* web_contents,
    Profile* profile,
    views::Widget* host_widget,
    views::View* content_view,
    base::RepeatingCallback<void(bool blocked)> on_blocked_changed) {
  if (web_contents && profile && web_contents == web_contents_.get() &&
      host_widget == host_widget_.get() &&
      content_view == content_view_.get()) {
    on_blocked_changed_ = std::move(on_blocked_changed);
    active_primary_main_frame_nav_id_.reset();
    download_auto_close_armed_ = false;
    ++main_frame_nav_generation_;
    InvalidatePendingDownloadAutoClose();
    if (host_widget_ && !host_widget_->IsClosed() &&
        !widget_observation_.IsObservingSource(host_widget_)) {
      widget_observation_.Reset();
      widget_observation_.Observe(host_widget_);
    }
    if (auto* download_manager = profile->GetDownloadManager();
        download_manager &&
        !download_manager_observation_.IsObservingSource(download_manager)) {
      download_manager_observation_.Reset();
      download_manager_observation_.Observe(download_manager);
    }
    return;
  }

  const bool same_wc =
      (web_contents != nullptr && web_contents == web_contents_.get());
  const bool prev_owned = created_permission_request_manager_;

  DetachForPromoteOrDestroy(/*for_promote=*/false);
  if (!web_contents || !profile) {
    return;
  }

  web_contents_ = web_contents;
  host_widget_ = host_widget;
  content_view_ = content_view;
  on_blocked_changed_ = std::move(on_blocked_changed);
  active_primary_main_frame_nav_id_.reset();
  download_auto_close_armed_ = false;
  Observe(web_contents);

  // External protocol launch permission tracking (calls PermitLaunchUrl on
  // user interaction so ExternalProtocolHandler::LaunchUrl does not BLOCK).
  external_protocol_observer_ =
      std::make_unique<ExternalProtocolObserver>(web_contents);

  // Web-modal dialog manager + host (ExternalProtocolDialog, HTTP Auth,
  // File System Access, Passkey, etc.).
  web_modal::WebContentsModalDialogManager::CreateForWebContents(web_contents);
  if (auto* manager =
          web_modal::WebContentsModalDialogManager::FromWebContents(
              web_contents)) {
    manager->SetDelegate(this);
  }

  // Idempotent TabFeatures helpers safe for handoff into TabStripModel.
  if (!content_settings::PageSpecificContentSettings::
          GetDelegateForWebContents(web_contents)) {
    content_settings::PageSpecificContentSettings::CreateForWebContents(
        web_contents,
        std::make_unique<PageSpecificContentSettingsDelegate>(web_contents));
  }
  const bool had_permission_request_manager =
      permissions::PermissionRequestManager::FromWebContents(web_contents) !=
      nullptr;
  permissions::PermissionRequestManager::CreateForWebContents(web_contents);
  created_permission_request_manager_ =
      ResolveStandalonePermissionManagerOwnershipOnAttach(
          same_wc, prev_owned, had_permission_request_manager);
  zoom::ZoomController::CreateForWebContents(web_contents);

  if (auto* monitor = download::NavigationMonitorFactory::GetForKey(
          profile->GetProfileKey())) {
    download_navigation_observer_ =
        std::make_unique<download::DownloadNavigationObserver>(web_contents,
                                                               monitor);
  }

  autofill::AutofillClientProvider& autofill_provider =
      autofill::AutofillClientProviderFactory::GetForProfile(profile);
  autofill_provider.CreateClientForWebContents(web_contents);
  if (!autofill_provider.uses_platform_autofill()) {
    ChromePasswordManagerClient::CreateForWebContents(web_contents);
  }

  find_in_page::FindTabHelper::CreateForWebContents(web_contents);
  favicon::CreateContentFaviconDriverForWebContents(web_contents);

  if (auto* download_manager = profile->GetDownloadManager()) {
    download_manager_observation_.Observe(download_manager);
  }

  if (host_widget_ && !host_widget_->IsClosed()) {
    widget_observation_.Observe(host_widget_);
  }
}

void ZanStandaloneWebContentsHost::DetachForPromoteOrDestroy(bool for_promote) {
  if (detaching_) {
    return;
  }
  base::AutoReset<bool> detaching(&detaching_, true);

  active_primary_main_frame_nav_id_.reset();
  download_auto_close_armed_ = false;
  ++main_frame_nav_generation_;
  InvalidatePendingDownloadAutoClose();
  download_manager_observation_.Reset();
  widget_observation_.Reset();
  Observe(nullptr);
  external_protocol_observer_.reset();
  download_navigation_observer_.reset();

  if (content::WebContents* wc = web_contents_.get()) {
    if (auto* manager =
            web_modal::WebContentsModalDialogManager::FromWebContents(wc)) {
      manager->CloseAllDialogs();
      manager->SetDelegate(nullptr);
    }
    // PermissionRequestManager adopts TabInterface only on construction (and
    // tab discard). On an idle Promote handoff into TabStripModel, removing
    // our self-created manager lets TabFeatures::Init recreate it bound to the
    // new TabInterface (for Split View activation updates). When any request
    // is in progress or queued in pending_permission_requests_, skip removal
    // to preserve the queue and satisfy ~PermissionRequestManager DCHECKs
    // without expanding engine/patches/ (Chromium falls back to built-in
    // OnVisibilityChanged gating).
    if (auto* prm =
            permissions::PermissionRequestManager::FromWebContents(wc);
        prm && ShouldResetStandalonePermissionRequestManagerOnDetach(
                   created_permission_request_manager_, for_promote,
                   wc->IsBeingDestroyed(), prm->IsRequestInProgress(),
                   prm->has_pending_requests())) {
      wc->RemoveUserData(permissions::PermissionRequestManager::UserDataKey());
    }
  }

  created_permission_request_manager_ = false;
  web_contents_ = nullptr;
  host_widget_ = nullptr;
  content_view_ = nullptr;
  on_blocked_changed_.Reset();

  for (auto& observer : observer_list_) {
    observer.OnHostDestroying();
  }
}

namespace {

// The opt-in navigation log (zan_standalone_nav_log_policy.h): off unless
// --vmodule=zan_standalone_web_contents_host=1, and then local only.
StandaloneNavLogHistory NavLogHistoryOf(content::WebContents* contents) {
  auto& controller = contents->GetController();
  auto* entry = controller.GetLastCommittedEntry();
  return {.entry_id = entry ? entry->GetUniqueID() : 0,
          .entry_index = controller.GetLastCommittedEntryIndex(),
          .pending_index = controller.GetPendingEntryIndex(),
          .entry_count = controller.GetEntryCount(),
          .can_go_back = controller.CanGoBack(),
          .can_go_forward = controller.CanGoForward()};
}

void LogPrimaryMainFrameNavigation(content::NavigationHandle* handle,
                                   bool finished) {
  if (!VLOG_IS_ON(1) || !handle || !handle->IsInPrimaryMainFrame() ||
      !handle->GetWebContents()) {
    return;
  }
  const GURL& url = handle->GetURL();
  const std::string logged_url =
      StandaloneNavLogUrl(url.scheme(), url.host(), url.port(), url.path());
  const ui::PageTransition transition = handle->GetPageTransition();
  VLOG(1) << FormatStandaloneNavLog(
      {.finished = finished,
       .navigation_id = handle->GetNavigationId(),
       .url = logged_url,
       .transition = ui::PageTransitionGetCoreTransitionString(transition),
       .same_document = handle->IsSameDocument(),
       .renderer_initiated = handle->IsRendererInitiated(),
       .user_gesture = handle->HasUserGesture(),
       .forward_back = (transition & ui::PAGE_TRANSITION_FORWARD_BACK) != 0,
       .client_redirect =
           (transition & ui::PAGE_TRANSITION_CLIENT_REDIRECT) != 0,
       .committed = finished && handle->HasCommitted(),
       .history = NavLogHistoryOf(handle->GetWebContents())});
}

}  // namespace

void ZanStandaloneWebContentsHost::LogHistoryRequest(
    StandaloneHistorySource source,
    int step) {
  if (VLOG_IS_ON(1) && web_contents_) {
    VLOG(1) << FormatStandaloneHistoryLog(source, step,
                                          NavLogHistoryOf(web_contents_.get()));
  }
}

void ZanStandaloneWebContentsHost::DidStartNavigation(
    content::NavigationHandle* navigation_handle) {
  LogPrimaryMainFrameNavigation(navigation_handle, /*finished=*/false);
  if (navigation_handle &&
      ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation(
          navigation_handle->IsInPrimaryMainFrame(),
          navigation_handle->IsSameDocument())) {
    active_primary_main_frame_nav_id_ = navigation_handle->GetNavigationId();
    download_auto_close_armed_ = false;
    ++main_frame_nav_generation_;
    InvalidatePendingDownloadAutoClose();
  }
}

void ZanStandaloneWebContentsHost::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  LogPrimaryMainFrameNavigation(navigation_handle, /*finished=*/true);
  if (!navigation_handle || !navigation_handle->IsInPrimaryMainFrame() ||
      navigation_handle->IsSameDocument()) {
    return;
  }
  const bool navigation_id_matches =
      active_primary_main_frame_nav_id_.has_value() &&
      navigation_handle->GetNavigationId() ==
          *active_primary_main_frame_nav_id_;
  if (!navigation_id_matches) {
    return;
  }
  download_auto_close_armed_ =
      ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
          navigation_handle->IsInPrimaryMainFrame(),
          navigation_handle->IsSameDocument(), navigation_id_matches,
          navigation_handle->IsDownload(), navigation_handle->HasCommitted());
}

void ZanStandaloneWebContentsHost::WebContentsDestroyed() {
  DetachForPromoteOrDestroy();
}

void ZanStandaloneWebContentsHost::InvalidatePendingDownloadAutoClose() {
  weak_ptr_factory_.InvalidateWeakPtrs();
  download_close_scheduled_ = false;
  download_item_observations_.RemoveAllObservations();
}

void ZanStandaloneWebContentsHost::OnDownloadCreated(
    content::DownloadManager* manager,
    download::DownloadItem* item) {
  if (detaching_ || !manager ||
      !download_manager_observation_.IsObservingSource(manager) || !item ||
      !web_contents_) {
    return;
  }
  const bool web_contents_matches =
      content::DownloadItemUtils::GetWebContents(item) == web_contents_.get();
  if (!ShouldObserveStandaloneDownloadItem(download_auto_close_armed_,
                                           web_contents_matches,
                                           item->IsTransient(),
                                           item->IsSavePackageDownload())) {
    return;
  }
  if (!download_item_observations_.IsObservingSource(item)) {
    download_item_observations_.AddObservation(item);
  }
  MaybeAutoCloseForDownload(item);
  if (item->GetState() != download::DownloadItem::IN_PROGRESS &&
      download_item_observations_.IsObservingSource(item)) {
    download_item_observations_.RemoveObservation(item);
  }
}

void ZanStandaloneWebContentsHost::ManagerGoingDown(
    content::DownloadManager* manager) {
  if (!manager || !download_manager_observation_.IsObservingSource(manager)) {
    return;
  }
  active_primary_main_frame_nav_id_.reset();
  download_auto_close_armed_ = false;
  ++main_frame_nav_generation_;
  InvalidatePendingDownloadAutoClose();
  download_manager_observation_.Reset();
}

void ZanStandaloneWebContentsHost::OnDownloadUpdated(
    download::DownloadItem* item) {
  if (!item) {
    return;
  }
  MaybeAutoCloseForDownload(item);
  const bool web_contents_matches =
      web_contents_ &&
      content::DownloadItemUtils::GetWebContents(item) == web_contents_.get();
  if ((item->GetState() != download::DownloadItem::IN_PROGRESS ||
       !ShouldObserveStandaloneDownloadItem(download_auto_close_armed_,
                                            web_contents_matches,
                                            item->IsTransient(),
                                            item->IsSavePackageDownload())) &&
      download_item_observations_.IsObservingSource(item)) {
    download_item_observations_.RemoveObservation(item);
  }
}

void ZanStandaloneWebContentsHost::OnDownloadRemoved(
    download::DownloadItem* item) {
  if (item && download_item_observations_.IsObservingSource(item)) {
    download_item_observations_.RemoveObservation(item);
  }
}

void ZanStandaloneWebContentsHost::OnDownloadDestroyed(
    download::DownloadItem* item) {
  if (item && download_item_observations_.IsObservingSource(item)) {
    download_item_observations_.RemoveObservation(item);
  }
}

void ZanStandaloneWebContentsHost::MaybeAutoCloseForDownload(
    download::DownloadItem* item) {
  if (!item || !web_contents_) {
    return;
  }
  const bool is_blocked_with_notification =
      item->GetLastReason() ==
          download::DOWNLOAD_INTERRUPT_REASON_FILE_BLOCKED &&
      item->GetInsecureDownloadStatus() !=
          download::DownloadItem::InsecureDownloadStatus::SILENT_BLOCK;
  const uint64_t expected_generation = main_frame_nav_generation_;
  const StandaloneDownloadAutoCloseState state{
      .download_auto_close_armed = download_auto_close_armed_,
      .web_contents_matches =
          content::DownloadItemUtils::GetWebContents(item) ==
          web_contents_.get(),
      .detaching = detaching_,
      .close_scheduled = download_close_scheduled_,
      .is_initial_navigation =
          web_contents_->GetController().IsInitialNavigation(),
      .is_save_package_download = item->IsSavePackageDownload(),
      .is_transient = item->IsTransient(),
      .is_modal_dialog_active = IsModalDialogActive(),
      .target_path_determined = !item->GetTargetFilePath().empty(),
      .is_cancelled = item->GetState() == download::DownloadItem::CANCELLED,
      .is_blocked_with_notification = is_blocked_with_notification,
      .expected_navigation_generation = expected_generation,
      .current_navigation_generation = main_frame_nav_generation_,
  };
  if (!ShouldAutoCloseStandaloneOnDownload(state)) {
    return;
  }
  download_close_scheduled_ = true;
  if (download_item_observations_.IsObservingSource(item)) {
    download_item_observations_.RemoveObservation(item);
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanStandaloneWebContentsHost::CloseIfStillEmptyForDownload,
                     weak_ptr_factory_.GetWeakPtr(), expected_generation));
}

void ZanStandaloneWebContentsHost::CloseIfStillEmptyForDownload(
    uint64_t expected_generation) {
  if (detaching_ || !web_contents_ || !download_auto_close_armed_ ||
      expected_generation != main_frame_nav_generation_ ||
      !web_contents_->GetController().IsInitialNavigation() ||
      IsModalDialogActive()) {
    download_close_scheduled_ = false;
    return;
  }
  web_contents_->Close();
}

bool ZanStandaloneWebContentsHost::IsModalDialogActive() const {
  if (!web_contents_) {
    return false;
  }
  auto* manager = web_modal::WebContentsModalDialogManager::FromWebContents(
      web_contents_.get());
  return manager && manager->IsDialogActive();
}

// static
bool ZanStandaloneWebContentsHost::MaybeLaunchExternalProtocol(
    content::WebContents* source,
    const GURL& url,
    ui::PageTransition transition,
    bool user_gesture,
    const std::optional<url::Origin>& initiating_origin,
    content::WeakDocumentPtr initiator_document) {
  if (!source || !url.is_valid() ||
      !ShouldLaunchStandaloneExternalProtocol(url.scheme(), user_gesture)) {
    return false;
  }

  content::RenderFrameHost* initiator_rfh =
      initiator_document.AsRenderFrameHostIfValid();
  content::RenderFrameHost* fenced_check_rfh =
      initiator_rfh ? initiator_rfh : source->GetPrimaryMainFrame();
  const bool is_in_fenced_frame_tree =
      fenced_check_rfh ? fenced_check_rfh->IsNestedWithinFencedFrame() : false;
  // Never synthesize a top-level origin when neither initiating_origin nor
  // initiator_document was supplied (e.g. AddNewContents from a cross-origin
  // iframe): ExternalProtocolDialog safely omits "always allow" for nullopt.
  std::optional<url::Origin> origin = initiating_origin;
  if (!origin && initiator_rfh) {
    origin = initiator_rfh->GetLastCommittedOrigin();
  }

  content::WebContents::Getter web_contents_getter = base::BindRepeating(
      [](base::WeakPtr<content::WebContents> weak_wc) -> content::WebContents* {
        return weak_wc.get();
      },
      source->GetWeakPtr());

  ExternalProtocolHandler::LaunchUrl(
      url, std::move(web_contents_getter), transition,
      /*has_user_gesture=*/true, is_in_fenced_frame_tree, origin,
      std::move(initiator_document));
  return true;
}

void ZanStandaloneWebContentsHost::SetWebContentsBlocked(
    content::WebContents* web_contents,
    bool blocked) {
  if (detaching_ || !web_contents || web_contents != web_contents_.get()) {
    return;
  }
  if (on_blocked_changed_) {
    on_blocked_changed_.Run(blocked);
  }
}

web_modal::WebContentsModalDialogHost*
ZanStandaloneWebContentsHost::GetWebContentsModalDialogHost(
    content::WebContents* web_contents) {
  if (!web_contents || web_contents != web_contents_.get() || !host_widget_ ||
      host_widget_->IsClosed()) {
    return nullptr;
  }
  return this;
}

bool ZanStandaloneWebContentsHost::IsWebContentsVisible(
    content::WebContents* web_contents) {
  return web_contents && web_contents == web_contents_.get() && host_widget_ &&
         !host_widget_->IsClosed() && host_widget_->IsVisible();
}

gfx::NativeView ZanStandaloneWebContentsHost::GetHostView() const {
  return (host_widget_ && !host_widget_->IsClosed())
             ? host_widget_->GetNativeView()
             : gfx::NativeView();
}

gfx::Rect ZanStandaloneWebContentsHost::GetHostBounds() const {
  if (!host_widget_ || host_widget_->IsClosed()) {
    return gfx::Rect();
  }
  if (views::View* root = host_widget_->GetRootView()) {
    return root->GetLocalBounds();
  }
  return gfx::Rect(host_widget_->GetWindowBoundsInScreen().size());
}

gfx::Rect ZanStandaloneWebContentsHost::GetContentBoundsInHost() const {
  const gfx::Rect host_bounds = GetHostBounds();
  if (!host_widget_ || host_widget_->IsClosed() || !content_view_) {
    return host_bounds;
  }
  views::View* root = host_widget_->GetRootView();
  if (!root || !root->Contains(content_view_)) {
    return host_bounds;
  }
  const gfx::Rect converted = views::View::ConvertRectToTarget(
      content_view_.get(), root, content_view_->GetLocalBounds());
  return converted.IsEmpty() ? host_bounds : converted;
}

gfx::Point ZanStandaloneWebContentsHost::GetDialogPosition(
    const gfx::Size& size) {
  const gfx::Rect host = GetHostBounds();
  const gfx::Rect content = GetContentBoundsInHost();
  const StandaloneModalPoint pos = ComputeStandaloneModalPosition(
      {host.x(), host.y(), host.width(), host.height()},
      {content.x(), content.y(), content.width(), content.height()},
      {size.width(), size.height()});
  return gfx::Point(pos.x, pos.y);
}

gfx::Size ZanStandaloneWebContentsHost::GetMaximumDialogSize() {
  const gfx::Rect content = GetContentBoundsInHost();
  const StandaloneModalSize max_size = ComputeStandaloneModalMaxSize(
      {content.x(), content.y(), content.width(), content.height()});
  return gfx::Size(max_size.width, max_size.height);
}

void ZanStandaloneWebContentsHost::AddObserver(
    web_modal::ModalDialogHostObserver* observer) {
  observer_list_.AddObserver(observer);
}

void ZanStandaloneWebContentsHost::RemoveObserver(
    web_modal::ModalDialogHostObserver* observer) {
  observer_list_.RemoveObserver(observer);
}

void ZanStandaloneWebContentsHost::NotifyPositionRequiresUpdate() {
  for (auto& observer : observer_list_) {
    observer.OnPositionRequiresUpdate();
  }
}

void ZanStandaloneWebContentsHost::OnWidgetBoundsChanged(
    views::Widget* widget,
    const gfx::Rect& /*new_bounds*/) {
  if (widget == host_widget_) {
    NotifyPositionRequiresUpdate();
  }
}

void ZanStandaloneWebContentsHost::OnWidgetDestroying(views::Widget* widget) {
  if (widget == host_widget_) {
    DetachForPromoteOrDestroy();
  }
}

}  // namespace zan
