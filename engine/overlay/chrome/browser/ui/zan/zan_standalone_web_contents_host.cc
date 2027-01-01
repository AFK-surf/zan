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
#include "chrome/browser/sessions/session_tab_helper_factory.h"
#include "chrome/browser/translate/chrome_translate_client.h"
#include "chrome/browser/ui/autofill/autofill_client_provider.h"
#include "chrome/browser/ui/autofill/autofill_client_provider_factory.h"
#include "chrome/browser/ui/zan/zan_standalone_web_contents_policy.h"
#include "components/content_settings/browser/page_specific_content_settings.h"
#include "components/download/content/factory/navigation_monitor_factory.h"
#include "components/download/content/public/download_navigation_observer.h"
#include "components/download/public/common/download_interrupt_reasons.h"
#include "components/find_in_page/find_tab_helper.h"
#include "components/permissions/permission_request_manager.h"
#include "components/sessions/content/session_tab_helper.h"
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

#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
#include "base/memory/scoped_refptr.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/extensions/api/tabs/tabs_constants.h"
#include "chrome/browser/extensions/api/web_navigation/web_navigation_tab_observer.h"
#include "chrome/browser/extensions/extension_tab_util.h"
#include "chrome/browser/extensions/navigation_extension_enabler.h"
#include "chrome/browser/extensions/tab_helper.h"
#include "chrome/browser/extensions/window_controller.h"
#include "chrome/browser/extensions/window_controller_list.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "extensions/browser/event_router.h"
#include "extensions/browser/extension_web_contents_observer.h"
#include "extensions/browser/view_type_utils.h"
#include "extensions/common/constants.h"
#include "extensions/common/event_args.h"
#include "extensions/common/mojom/context_type.mojom.h"
#include "extensions/common/mojom/view_type.mojom.h"
#include "ui/base/base_window.h"
#include "ui/base/mojom/window_show_state.mojom.h"
#include "ui/base/ui_base_types.h"
#endif

namespace zan {

#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)

namespace {

constexpr const char* StandaloneExtensionWindowStateName(
    StandaloneExtensionWindowState state) noexcept {
  switch (state) {
    case StandaloneExtensionWindowState::kMinimized:
      return "minimized";
    case StandaloneExtensionWindowState::kFullscreen:
      return "fullscreen";
    case StandaloneExtensionWindowState::kMaximized:
      return "maximized";
    case StandaloneExtensionWindowState::kNormal:
      return "normal";
  }
  return "normal";
}

}  // namespace

class ZanStandaloneWebContentsHost::StandaloneBaseWindow final
    : public ui::BaseWindow {
 public:
  explicit StandaloneBaseWindow(views::Widget* host_widget)
      : host_widget_(host_widget) {}
  StandaloneBaseWindow(const StandaloneBaseWindow&) = delete;
  StandaloneBaseWindow& operator=(const StandaloneBaseWindow&) = delete;
  ~StandaloneBaseWindow() = default;

  bool IsActive() const override {
    views::Widget* widget = AliveWidget();
    return widget && widget->IsActive();
  }

  bool IsMaximized() const override {
    views::Widget* widget = AliveWidget();
    return widget && widget->IsMaximized();
  }

  bool IsMinimized() const override {
    views::Widget* widget = AliveWidget();
    return widget && widget->IsMinimized();
  }

  bool IsFullscreen() const override {
    views::Widget* widget = AliveWidget();
    return widget && widget->IsFullscreen();
  }

  gfx::NativeWindow GetNativeWindow() const override {
    views::Widget* widget = AliveWidget();
    return widget ? widget->GetNativeWindow() : gfx::NativeWindow();
  }

  gfx::Rect GetRestoredBounds() const override {
    views::Widget* widget = AliveWidget();
    return widget ? widget->GetRestoredBounds() : gfx::Rect();
  }

  ui::mojom::WindowShowState GetRestoredState() const override {
    views::Widget* widget = AliveWidget();
    switch (ResolveStandaloneExtensionWindowState(
        widget != nullptr, widget && widget->IsMinimized(),
        widget && widget->IsFullscreen(), widget && widget->IsMaximized())) {
      case StandaloneExtensionWindowState::kMinimized:
        return ui::mojom::WindowShowState::kMinimized;
      case StandaloneExtensionWindowState::kFullscreen:
        return ui::mojom::WindowShowState::kFullscreen;
      case StandaloneExtensionWindowState::kMaximized:
        return ui::mojom::WindowShowState::kMaximized;
      case StandaloneExtensionWindowState::kNormal:
        return ui::mojom::WindowShowState::kNormal;
    }
    return ui::mojom::WindowShowState::kNormal;
  }

  gfx::Rect GetBounds() const override {
    views::Widget* widget = AliveWidget();
    return widget ? widget->GetWindowBoundsInScreen() : gfx::Rect();
  }

  void Show() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Show();
    }
  }

  void Hide() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Hide();
    }
  }

  bool IsVisible() const override {
    views::Widget* widget = AliveWidget();
    return widget && widget->IsVisible();
  }

  void ShowInactive() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->ShowInactive();
    }
  }

  void Close() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Close();
    }
  }

  void Activate() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Activate();
    }
  }

  void Deactivate() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Deactivate();
    }
  }

#if BUILDFLAG(IS_ANDROID)
  bool CanResize(ui::WindowResizePrecheckResult& result) const override {
    result = ui::WindowResizePrecheckResult::kOk;
    return false;
  }
#endif

  void Maximize() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Maximize();
    }
  }

  void Minimize() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Minimize();
    }
  }

  void Restore() override {
    if (views::Widget* widget = AliveWidget()) {
      widget->Restore();
    }
  }

  void SetBounds(const gfx::Rect& bounds) override {
    if (views::Widget* widget = AliveWidget()) {
      widget->SetBounds(bounds);
    }
  }

  void FlashFrame(bool flash) override {
    if (views::Widget* widget = AliveWidget()) {
      widget->FlashFrame(flash);
    }
  }

  ui::ZOrderLevel GetZOrderLevel() const override {
    views::Widget* widget = AliveWidget();
    return widget ? widget->GetZOrderLevel() : ui::ZOrderLevel::kNormal;
  }

  void SetZOrderLevel(ui::ZOrderLevel order) override {
    if (views::Widget* widget = AliveWidget()) {
      widget->SetZOrderLevel(order);
    }
  }

 private:
  views::Widget* AliveWidget() const {
    return (host_widget_ && !host_widget_->IsClosed()) ? host_widget_.get()
                                                       : nullptr;
  }

  raw_ptr<views::Widget> host_widget_ = nullptr;
};

class ZanStandaloneWebContentsHost::StandaloneExtensionWindowController final
    : public extensions::WindowController,
      public BrowserCollectionObserver {
 public:
  StandaloneExtensionWindowController(ui::BaseWindow* base_window,
                                      Profile* profile,
                                      SessionID session_id,
                                      content::WebContents* web_contents)
      : extensions::WindowController(base_window, profile),
        session_id_(session_id),
        web_contents_(web_contents) {
    extensions::WindowControllerList::GetInstance()->AddExtensionWindow(this);
    if (auto* collection = GlobalBrowserCollection::GetInstance()) {
      browser_collection_observation_.Observe(collection);
    }
    if (base_window && base_window->IsActive()) {
      MarkActivated();
    }
  }

  StandaloneExtensionWindowController(
      const StandaloneExtensionWindowController&) = delete;
  StandaloneExtensionWindowController& operator=(
      const StandaloneExtensionWindowController&) = delete;

  ~StandaloneExtensionWindowController() override {
    browser_collection_observation_.Reset();
    extensions::WindowControllerList::GetInstance()->RemoveExtensionWindow(
        this);
  }

  void MarkActivated() {
    static uint64_t next_seq = 0;
    last_activated_seq_ = ++next_seq;
  }

  bool IsEnumeratedStandaloneWindow() const override { return true; }

  uint64_t GetStandaloneLastActivatedSeq() const override {
    return last_activated_seq_;
  }

  void OnBrowserActivated(BrowserWindowInterface* browser) override {
    if (!browser ||
        !extensions::ExtensionTabUtil::BrowserSupportsTabs(browser)) {
      return;
    }
    if (window() && window()->IsActive()) {
      return;
    }
    Profile* browser_profile = browser->GetProfile();
    if (!browser_profile || !profile()) {
      return;
    }
    if (browser_profile == profile() ||
        profile()->IsSameOrParent(browser_profile) ||
        browser_profile->IsSameOrParent(profile())) {
      last_activated_seq_ = 0;
    }
  }

  int GetWindowId() const override { return session_id_.id(); }

  std::string GetWindowTypeText() const override {
    return extensions::api::tabs::ToString(
        extensions::api::tabs::WindowType::kPopup);
  }

  void SetFullscreenMode(bool /*is_fullscreen*/,
                         const GURL& /*extension_url*/) const override {}

  content::WebContents* GetActiveTab() const override {
    return web_contents_.get();
  }

  int GetTabCount() const override { return web_contents_ ? 1 : 0; }

  content::WebContents* GetWebContentsAt(int i) const override {
    return i == 0 ? web_contents_.get() : nullptr;
  }

  // Excluded from Browser-only window creation and mutation APIs; opts in to
  // read-only tabs.query / windows.getAll via IsEnumeratedStandaloneWindow()
  // while remaining resolvable by GetTabById() and GetWindowControllerOfTab().
  bool IsVisibleToTabsAPIForExtension(
      const extensions::Extension* /*extension*/,
      bool /*include_dev_tools_windows*/) const override {
    return false;
  }

  base::DictValue CreateWindowValueForExtension(
      const extensions::Extension* extension,
      PopulateTabBehavior populate_tab_behavior,
      extensions::mojom::ContextType context) const override {
    base::DictValue dict;
    const ui::BaseWindow* win = window();
    dict.Set(extension_misc::kId, session_id_.id());
    dict.Set("type", GetWindowTypeText());
    dict.Set("focused", win && win->IsActive());
    dict.Set("incognito", profile()->IsOffTheRecord());
    dict.Set("alwaysOnTop",
             win && win->GetZOrderLevel() == ui::ZOrderLevel::kFloatingWindow);
    dict.Set("state", StandaloneExtensionWindowStateName(
                          ResolveStandaloneExtensionWindowState(
                              win != nullptr, win && win->IsMinimized(),
                              win && win->IsFullscreen(),
                              win && win->IsMaximized())));
    const gfx::Rect bounds =
        win ? (win->IsMinimized() ? win->GetRestoredBounds() : win->GetBounds())
            : gfx::Rect();
    dict.Set("left", bounds.x());
    dict.Set("top", bounds.y());
    dict.Set("width", bounds.width());
    dict.Set("height", bounds.height());
    if (populate_tab_behavior == kPopulateTabs) {
      dict.Set(extensions::ExtensionTabUtil::kTabsKey,
               CreateTabList(extension, context));
    }
    return dict;
  }

  base::ListValue CreateTabList(
      const extensions::Extension* extension,
      extensions::mojom::ContextType context) const override {
    base::ListValue tab_list;
    if (!web_contents_) {
      return tab_list;
    }
    const extensions::ExtensionTabUtil::ScrubTabBehavior scrub =
        extensions::ExtensionTabUtil::GetScrubTabBehavior(extension, context,
                                                          web_contents_.get());
    tab_list.Append(extensions::ExtensionTabUtil::CreateTabObject(
                        web_contents_.get(), scrub, extension, nullptr, 0)
                        .ToValue());
    return tab_list;
  }

  bool OpenOptionsPage(const extensions::Extension* /*extension*/,
                       const GURL& /*url*/,
                       bool /*open_in_tab*/) override {
    return false;
  }

 private:
  const SessionID session_id_;
  raw_ptr<content::WebContents> web_contents_ = nullptr;
  uint64_t last_activated_seq_ = 0;
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_collection_observation_{this};
};

#endif  // BUILDFLAG(ENABLE_EXTENSIONS_CORE)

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
#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
    if (host_widget_ && !host_widget_->IsClosed() && host_widget_->IsActive() &&
        extension_window_controller_) {
      extension_window_controller_->MarkActivated();
    }
#endif
    return;
  }

  const bool same_wc =
      (web_contents != nullptr && web_contents == web_contents_.get());
  const bool prev_owned = created_permission_request_manager_;

  DetachInternal(/*for_promote=*/false,
                 /*for_reattach_same_web_contents=*/same_wc);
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

  CreateSessionServiceTabHelper(web_contents);
  ChromeTranslateClient::CreateForWebContents(web_contents);

#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
  // TabHelper's constructor dereferences ExtensionWebContentsObserver, which
  // is absent on profiles with extensions disabled.
  if (extensions::ExtensionWebContentsObserver::GetForWebContents(
          web_contents)) {
    auto* session_tab_helper =
        sessions::SessionTabHelper::FromWebContents(web_contents);
    const bool existing_window_id_valid =
        session_tab_helper && session_tab_helper->window_id().is_valid();
    if (ShouldAssignStandaloneExtensionWindowIdOnAttach(
            session_tab_helper != nullptr, existing_window_id_valid)) {
      const SessionID standalone_window_id = SessionID::NewUnique();
      standalone_base_window_ =
          std::make_unique<StandaloneBaseWindow>(host_widget_);
      extension_window_controller_ =
          std::make_unique<StandaloneExtensionWindowController>(
              standalone_base_window_.get(), profile, standalone_window_id,
              web_contents);
      session_tab_helper->SetWindowID(standalone_window_id);
      owned_extension_window_id_ = standalone_window_id;
    }
    if (extensions::GetViewType(web_contents) ==
        extensions::mojom::ViewType::kInvalid) {
      extensions::SetViewType(web_contents,
                              extensions::mojom::ViewType::kTabContents);
    }
    extensions::WebNavigationTabObserver::CreateForWebContents(web_contents);
    extensions::TabHelper::CreateForWebContents(web_contents);
    navigation_extension_enabler_ =
        std::make_unique<extensions::NavigationExtensionEnabler>(web_contents);
  }
#endif  // BUILDFLAG(ENABLE_EXTENSIONS_CORE)

  if (auto* download_manager = profile->GetDownloadManager()) {
    download_manager_observation_.Observe(download_manager);
  }

  if (host_widget_ && !host_widget_->IsClosed()) {
    widget_observation_.Observe(host_widget_);
  }
}

void ZanStandaloneWebContentsHost::DetachForPromoteOrDestroy(bool for_promote) {
  DetachInternal(for_promote, /*for_reattach_same_web_contents=*/false);
}

void ZanStandaloneWebContentsHost::DetachInternal(
    bool for_promote,
    bool for_reattach_same_web_contents) {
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
#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
  navigation_extension_enabler_.reset();
  const SessionID removed_window_id = owned_extension_window_id_;
  int removed_tab_id = -1;
  Profile* removed_profile = nullptr;
#endif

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
#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
    removed_tab_id = extensions::ExtensionTabUtil::GetTabId(wc);
    removed_profile = Profile::FromBrowserContext(wc->GetBrowserContext());
    if (auto* session_tab_helper =
            sessions::SessionTabHelper::FromWebContents(wc);
        session_tab_helper &&
        ShouldResetStandaloneExtensionWindowIdOnDetach(
            owned_extension_window_id_.is_valid(),
            session_tab_helper->window_id() == owned_extension_window_id_,
            wc->IsBeingDestroyed())) {
      session_tab_helper->SetWindowID(SessionID::InvalidValue());
    }
#endif
  }

#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
  extension_window_controller_.reset();
  standalone_base_window_.reset();
  owned_extension_window_id_ = SessionID::InvalidValue();
#endif

  created_permission_request_manager_ = false;
  web_contents_ = nullptr;
  host_widget_ = nullptr;
  content_view_ = nullptr;
  on_blocked_changed_.Reset();

#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
  if (removed_profile &&
      ShouldDispatchStandaloneTabRemovedOnDetach(
          removed_window_id.is_valid(), SessionID::IsValidValue(removed_tab_id),
          for_promote, for_reattach_same_web_contents)) {
    if (auto* event_router = extensions::EventRouter::Get(removed_profile)) {
      auto args = base::MakeRefCounted<extensions::EventArgs>();
      args->data.Append(removed_tab_id);
      base::DictValue object_args;
      object_args.Set(extensions::tabs_constants::kWindowIdKey,
                      removed_window_id.id());
      object_args.Set(extensions::tabs_constants::kIsWindowClosingKey, true);
      args->data.Append(std::move(object_args));
      auto event = std::make_unique<extensions::Event>(
          extensions::events::TABS_ON_REMOVED,
          extensions::api::tabs::OnRemoved::kEventName, std::move(args),
          removed_profile);
      event->user_gesture = extensions::EventRouter::UserGestureState::kUnknown;
      event_router->BroadcastEvent(std::move(event));
    }
  }
#endif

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

bool ZanStandaloneWebContentsHost::IsPendingAutoCloseForDownload() const {
  if (download_close_scheduled_) {
    return true;
  }
  return download_auto_close_armed_ && web_contents_ &&
         web_contents_->GetController().IsInitialNavigation() &&
         !IsModalDialogActive();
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

void ZanStandaloneWebContentsHost::OnWidgetActivationChanged(
    views::Widget* widget,
    bool active) {
#if BUILDFLAG(ENABLE_EXTENSIONS_CORE)
  if (widget == host_widget_ && active && extension_window_controller_) {
    extension_window_controller_->MarkActivated();
  }
#endif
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
