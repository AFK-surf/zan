#include "chrome/browser/ui/zan/zan_live_pages_rail.h"

#include <cmath>
#include <map>
#include <memory>
#include <string_view>
#include <utility>

#include "base/callback_list.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/devtools/devtools_window.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_live_pages_overlay.h"
#include "chrome/browser/ui/zan/zan_live_pages_policy.h"
#include "chrome/browser/ui/zan/zan_live_pages_pool.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/tabs/public/split_tab_data.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/display/screen.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#include "ui/compositor/layer.h"
#elif BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif

namespace zan {
namespace {

class ZanLivePagesRailView;

bool IsRegularNormalBrowser(const BrowserWindowInterface* browser) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return false;
  }
  const Profile* p = browser->GetProfile();
  return p && p->IsRegularProfile() && !p->IsOffTheRecord() &&
         !p->IsGuestSession();
}

std::map<const views::View*, ZanLivePagesRailView*>& RailsByContainer() {
  static base::NoDestructor<std::map<const views::View*, ZanLivePagesRailView*>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, ZanLivePagesRailView*>&
RailsByHostBrowser() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, ZanLivePagesRailView*>>
      map;
  return *map;
}

std::string ReadString(const base::DictValue* dict, const char* key) {
  const auto* v = dict ? dict->FindString(key) : nullptr;
  return v ? *v : std::string();
}

bool IsLivePagesCommand(std::string_view method) {
  return method == "openLivePage" || method == "closeLivePageOverlay" ||
         method == "pinLivePageToSplit" || method == "openLivePageAsTab" ||
         method == "unloadLivePage" || method == "reloadLivePage" ||
         method == "setLivePageCardWidth" || method == "bindLivePagesFolder" ||
         method == "unbindLivePagesFolder" ||
         method == "setLivePagesEnabled" || method == "openLivePageDevTools";
}

bool IsPopupCommand(std::string_view method) {
  return method == "popupGeometry" || method == "popupOpen" ||
         method == "popupUpdate" || method == "popupClose";
}

std::string PinnedSplitPinIdForBrowser(BrowserWindowInterface* browser) {
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  if (!model || model->active_index() == TabStripModel::kNoTab) return {};
  auto split = model->GetSplitForTab(model->active_index());
  const auto* data = split ? model->GetSplitData(*split) : nullptr;
  if (!data) return {};
  for (tabs::TabInterface* tab : data->ListTabs()) {
    content::WebContents* wc = tab ? tab->GetContents() : nullptr;
    if (wc && IsLivePageCompanionWebContents(wc)) {
      return GetTabLivePageCompanionPinId(wc);
    }
  }
  return {};
}

std::string_view UnloadLivePagePin(ZanLivePagesPool* pool,
                                   BrowserWindowInterface* browser,
                                   const std::string& pin_id) {
  if (!pool || pin_id.empty()) return live_pages_wire::kErrInvalidPin;
  if (!pool->HasLiveInstance(pin_id)) return live_pages_wire::kErrNotLive;
  if (auto* target = pool->FindMountedBrowser(pin_id)) {
    if (auto* ov = ZanLivePagesOverlay::ForBrowser(target);
        ov && ov->active_pin_id() == pin_id) {
      if (ov->IsModalLocked()) return live_pages_wire::kErrWindowUnavailable;
      ov->CloseOverlay(/*unload=*/true, /*restore_focus=*/target == browser);
      return {};
    }
    TabStripModel* tm = target->GetTabStripModel();
    if (auto* wc = pool->FindMountedContents(pin_id); tm && wc) {
      const int idx = tm->GetIndexOfWebContents(wc);
      if (idx != TabStripModel::kNoTab) {
        CloseLivePageCompanionTab(target, tm, idx, /*unload_requested=*/true);
        return {};
      }
    }
  }
  pool->UnloadWarm(pin_id);
  return {};
}

std::string_view OpenLivePageAsTab(ZanLivePagesPool* pool,
                                   BrowserWindowInterface* browser,
                                   ZanLivePagesOverlay* overlay,
                                   const std::string& pin_arg) {
  const std::string pin_id =
      !pin_arg.empty() ? pin_arg : overlay->active_pin_id();
  if (auto kind = pool->GetMountKind(pin_id);
      kind && *kind == ZanLivePagesPool::MountKind::kSplit) {
    TabStripModel* dst = browser->GetTabStripModel();
    auto* target = pool->FindMountedBrowser(pin_id);
    TabStripModel* tm = target ? target->GetTabStripModel() : nullptr;
    auto* wc = pool->FindMountedContents(pin_id);
    const int idx = (tm && wc) ? tm->GetIndexOfWebContents(wc)
                               : TabStripModel::kNoTab;
    if (dst && idx != TabStripModel::kNoTab) {
      if (wc->IsFullscreen()) wc->ExitFullscreen(/*will_cause_resize=*/false);
      if (target == browser && tm->count() == 1) {
        ClearTabLivePageCompanion(wc, /*keep_session_excluded=*/false);
        pool->ClearMounted(pin_id, wc);
        tm->ActivateTabAt(idx);
        RestoreLivePageTabToSession(browser, tm, wc,
                                    /*already_inserted=*/false);
        return {};
      }
      auto owned = tm->DetachWebContentsAtForInsertion(idx);
      if (!owned) return live_pages_wire::kErrWindowUnavailable;
      base::WeakPtr<content::WebContents> raw_weak = owned->GetWeakPtr();
      ClearTabLivePageCompanion(owned.get(), /*keep_session_excluded=*/false);
      pool->ClearMounted(pin_id, owned.get());
      dst->AppendWebContents(std::move(owned), /*foreground=*/true);
      if (raw_weak) {
        RestoreLivePageTabToSession(browser, dst, raw_weak.get(),
                                    /*already_inserted=*/true);
      }
      return {};
    }
  }
  return overlay->OpenAsTab(pin_id);
}

void DispatchLivePagesCommandAsync(BrowserWindowInterface* browser,
                                   std::string_view method,
                                   const base::DictValue* params,
                                   base::OnceCallback<void(std::string)> done) {
  auto finish = [&](std::string_view e) {
    std::move(done).Run(std::string(e));
  };
  auto* pool = IsRegularNormalBrowser(browser)
                   ? ZanLivePagesPool::Get(browser->GetProfile())
                   : nullptr;
  if (!pool) return finish(live_pages_wire::kErrWindowUnavailable);
  if (method == "bindLivePagesFolder") {
    return pool->BindFolderAsync(ReadString(params, "folderId"),
                                 std::move(done));
  }
  if (method == "unbindLivePagesFolder") {
    return pool->UnbindFolderAsync(/*user_initiated=*/true, std::move(done));
  }
  if (method == "setLivePagesEnabled") {
    pool->SetEnabled(params && params->FindBool("enabled").value_or(false));
    return finish({});
  }
  if (method == "setLivePageCardWidth") {
    std::optional<double> raw =
        params ? params->FindDouble("widthDip") : std::nullopt;
    if (!raw && params) raw = params->FindDouble("width");
    const int w = raw ? static_cast<int>(std::lround(*raw))
                      : kLivePagesCardDefaultWidthDip;
    pool->SetCardWidthDip(w);
    return finish({});
  }
  auto* overlay = ZanLivePagesOverlay::ForBrowser(browser);
  if (!overlay) return finish(live_pages_wire::kErrWindowUnavailable);
  const std::string pin_id = ReadString(params, "pinId");
  const std::string resolved_pin =
      !pin_id.empty() ? pin_id : overlay->active_pin_id();
  std::string_view err;
  if (method == "openLivePage") {
    err = overlay->OpenPin(pin_id, ReadString(params, "url"));
  } else if (method == "closeLivePageOverlay") {
    if (overlay->IsModalLocked()) {
      err = live_pages_wire::kErrWindowUnavailable;
    } else {
      overlay->CloseOverlay(/*unload=*/false, /*restore_focus=*/true);
    }
  } else if (method == "pinLivePageToSplit") {
    err = overlay->PinToSplit(pin_id);
  } else if (method == "openLivePageAsTab") {
    err = OpenLivePageAsTab(pool, browser, overlay, pin_id);
  } else if (method == "unloadLivePage") {
    err = UnloadLivePagePin(pool, browser, resolved_pin);
  } else if (method == "reloadLivePage" || method == "openLivePageDevTools") {
    if (resolved_pin.empty()) {
      err = live_pages_wire::kErrInvalidPin;
    } else if (auto* wc = pool->FindMountedContents(resolved_pin)) {
      if (method == "reloadLivePage") {
        wc->GetController().Reload(content::ReloadType::NORMAL, true);
      } else {
        DevToolsWindow::OpenDevToolsWindow(
            wc, DevToolsOpenedByAction::kMainMenuOrMainShortcut);
      }
    } else {
      err = live_pages_wire::kErrNotLive;
    }
  } else {
    err = live_pages_wire::kErrInvalidPin;
  }
  std::move(done).Run(std::string(err));
}

class ZanLivePagesRailView final : public views::View {
  METADATA_HEADER(ZanLivePagesRailView, views::View)

 public:
  ZanLivePagesRailView(views::View* container,
                       BrowserWindowInterface* host_browser)
      : container_(container), host_browser_(host_browser->GetWeakPtr()) {
    SetVisible(false);
    host_ = AddChildView(std::make_unique<views::NativeViewHost>());
    RailsByContainer()[container_] = this;
    RailsByHostBrowser()[host_browser] = this;
    profile_sub_ = ZanWindowGroupManager::GetInstance()
                       ->RegisterActiveProfileChangedCallback(
                           base::BindRepeating(
                               &ZanLivePagesRailView::OnActiveProfileChanged,
                               alive_weak_.GetWeakPtr()));
    RebindActiveBrowser(host_browser);
  }

  ~ZanLivePagesRailView() override {
    DismissOwnedPopup();
    Release();
    RailsByContainer().erase(container_);
    std::erase_if(RailsByHostBrowser(),
                  [this](const auto& kv) { return kv.second == this; });
    overlay_.reset();
  }

  bool mounted() const { return surface_ > 0; }
  bool IsSurfaceAvailable() const {
    if (!mounted() || !loader_) return false;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    if (loader_ != ZanInvarLoader::Get() &&
        !ZanInvarLoader::RemoteIfLoaded()) {
      return false;
    }
#endif
    return true;
  }
  bool CanMountLoader() const {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    auto* loader = ZanInvarLoader::ForSurface(live_pages_wire::kSurfaceKind);
#else
    auto* loader = ZanInvarLoader::Get();
#endif
    return loader && loader->is_loaded() && loader->attach_ex() &&
           ShouldGateLivePages(kLivePagesHostRuntimeEnabled,
                               loader->capabilities());
  }
  BrowserWindowInterface* host_browser() const { return host_browser_.get(); }

  // Pure const query: zero side-effects, zero GetViewByID scan.
  bool ShouldShowRail() const {
    auto* pool = ActivePool();
    return kLivePagesHostRuntimeEnabled && IsSurfaceAvailable() && pool &&
           pool->HasActiveBoundFolder();
  }

  PopupOrigin CurrentPopupOrigin() const {
    return {sidebar_ ? sidebar_->window_id() : std::string(),
            sidebar_ ? sidebar_->GetActiveProfileId() : std::string(),
            {surface_, surface_instance_ ? ((1ull << 62) | surface_instance_)
                                         : 0ull},
            profile_epoch_};
  }

  void* NativePopupView() const {
    return (mounted() && loader_ && loader_->native_view())
               ? loader_->native_view()(surface_)
               : nullptr;
  }

  void FinishPopupPointer(bool restore_previous) {
    if (!FinishPopupPointerPlatform(NativePopupView(), restore_previous) &&
        restore_previous) {
      FocusActivePage();
    }
  }

  void PreparePopupEscapeFocus() {
    if (void* native = NativePopupView()) {
      FocusInvarNativeViewPlatform(host_, native);
    }
  }

  gfx::Rect PopupScreenWorkArea() const {
    if (!GetWidget() || !IsDrawn()) return {};
    auto* top = GetWidget()->GetTopLevelWidget();
    if (!top) return {};
    gfx::Rect rect;
    if (auto* screen = display::Screen::Get()) {
      rect = screen->GetDisplayNearestWindow(top->GetNativeWindow())
                 .work_area();
    }
    if (rect.IsEmpty()) rect = top->GetClientAreaBoundsInScreen();
    const gfx::Point origin = GetBoundsInScreen().origin();
    rect.Offset(-origin.x(), -origin.y());
    return rect;
  }

  gfx::Point RailOriginInScreen() const {
    return (GetWidget() && IsDrawn()) ? GetBoundsInScreen().origin()
                                      : gfx::Point();
  }

  void Update(base::WeakPtr<ZanInvarSidebar> sidebar,
              ZanOverlayWidget* overlay_widget,
              const base::DictValue& snapshot) {
    const bool bound = !!sidebar_;
    sidebar_ = std::move(sidebar);
    overlay_widget_ = overlay_widget ? overlay_widget->GetWeakPtr() : nullptr;
    const bool prev_dark = dark_mode_;
    dark_mode_ = snapshot.FindBool("darkMode").value_or(false);
    RebindIfActiveBrowserChanged();
    if (overlay_ && prev_dark != dark_mode_) overlay_->NotifyThemeChanged();
    auto* pool = ActivePool();
    auto* bv = BrowserView::GetBrowserViewForBrowser(host_browser_.get());
    const bool want = kLivePagesHostRuntimeEnabled && last_vertical_ &&
                      !(bv && bv->IsFullscreen()) && sidebar_ &&
                      sidebar_->IsAttached() && GetWidget() && pool &&
                      pool->HasActiveBoundFolder() && CanMountLoader();
    if ((!bound && sidebar_) || want != IsSurfaceAvailable()) {
      if (parent()) parent()->InvalidateLayout();
    }
    Push();
  }

  bool Prepare(bool vertical, bool fullscreen) {
    last_vertical_ = vertical;
    RebindIfActiveBrowserChanged();
    auto* pool = ActivePool();
    const bool want = kLivePagesHostRuntimeEnabled && vertical && !fullscreen &&
                      sidebar_ && sidebar_->IsAttached() && GetWidget() &&
                      pool && pool->HasActiveBoundFolder();
    if (!want) {
      Release();
      return false;
    }
    if (IsSurfaceAvailable()) return true;
    if (mounted()) {
      auto alive = alive_weak_.GetWeakPtr();
      Release();
      if (!alive) return false;
    }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    loader_ = ZanInvarLoader::ForSurface(live_pages_wire::kSurfaceKind);
#else
    loader_ = ZanInvarLoader::Get();
#endif
    if (!loader_ || !loader_->EnsureLoaded() || !loader_->attach_ex() ||
        !ShouldGateLivePages(kLivePagesHostRuntimeEnabled,
                             loader_->capabilities())) {
      return false;
    }
    static constexpr ZanInvarHostVtable kHost = {
        sizeof(ZanInvarHostVtable), 0, &Invoke, nullptr, nullptr};
    const auto attach = [&] {
      return loader_->attach_ex()(live_pages_wire::kSurfaceKind.data(),
                                  live_pages_wire::kSurfaceKind.size(),
                                  /*clear_bg=*/1, /*flags=*/0, &kHost, this);
    };
    int id = attach();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    const bool remote = loader_ == ZanInvarLoader::RemoteIfLoaded();
    while (id <= 0 && remote && ZanOverlayWidget::ReclaimHiddenFor(loader_)) {
      id = attach();
    }
#endif
    if (id <= 0) return false;
    if (!AttachInvarNativeViewPlatform(host_, loader_->native_view()(id),
                                       /*forward_browser_shortcuts=*/true,
                                       Key())) {
      loader_->detach()(id);
      return false;
    }
    surface_ = id;
    ++surface_instance_;
    SetVisible(true);
#if BUILDFLAG(IS_MAC)
    if (remote) {
      if (!host_->layer()) host_->SetPaintToLayer();
      host_->layer()->SetFillsBoundsOpaquely(false);
      remote_fallback_sub_ = RegisterMacRemoteFallbackCallback(
          base::BindRepeating(&ZanLivePagesRailView::OnRemoteFallback,
                              alive_weak_.GetWeakPtr()));
    }
#elif BUILDFLAG(IS_WIN)
    if (remote) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&ZanLivePagesRailView::OnRemoteFallback,
                              alive_weak_.GetWeakPtr()));
    }
#endif
    if (sidebar_) sidebar_->ScheduleCoalescedSnapshot();
    Push();
    return IsSurfaceAvailable();
  }

  void OnPopupClosed(const PopupOrigin& origin,
                     base::DictValue& event,
                     PopupFocusReturn focus) {
    if (!mounted() || origin != CurrentPopupOrigin()) return;
    auto alive = alive_weak_.GetWeakPtr();
    const uint64_t epoch = profile_epoch_;
    auto* top = GetWidget() ? GetWidget()->GetTopLevelWidget() : nullptr;
    const bool owns = top && CanFocusPopupWindowPlatform(top);
#if BUILDFLAG(IS_WIN)
    if (focus == PopupFocusReturn::kPrevious && owns) FocusActivePage();
    if (!alive || !IsPopupOriginAlive(epoch, origin)) return;
#endif
    const bool restore = focus == PopupFocusReturn::kSidebar && owns;
    void* native = NativePopupView();
    if (restore && native) {
      FocusInvarNativeViewPlatform(host_, native);
    }
    if (!alive || !IsPopupOriginAlive(epoch, origin)) return;
    pending_popup_closed_ = event.Clone();
    pending_popup_closed_->Set(
        "restoreFocus",
        restore && owns && InvarNativeViewHasFocusPlatform(NativePopupView()));
    last_json_.clear();
    Push();
  }

  void Sync() {
    if (!mounted() || !GetWidget()) return;
    auto weak = weak_.GetWeakPtr();
    host_->SetBoundsRect(GetLocalBounds());
    if (!weak) return;
    SyncInvarNativeViewBoundsPlatform(host_, loader_->native_view()(surface_),
                                      0, 0, false, false, false, 0, 0);
    if (!weak) return;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader_, surface_, host_, 0);
#endif
    Push();
  }

  void RemovedFromWidget() override {
    DismissOwnedPopup();
    Release();
    views::View::RemovedFromWidget();
  }

  void VisibilityChanged(views::View* from, bool visible) override {
    views::View::VisibilityChanged(from, visible);
    if (!visible) DismissOwnedPopup();
    Sync();
  }

  void Layout(PassKey) override {
    LayoutSuperclass<views::View>(this);
    Sync();
  }

 private:
  uint64_t Key() const { return reinterpret_cast<uint64_t>(this); }

  ZanLivePagesPool* ActivePool() const {
    return active_browser_
               ? ZanLivePagesPool::GetIfExists(active_browser_->GetProfile())
               : nullptr;
  }

  bool IsPopupOriginAlive(uint64_t epoch, const PopupOrigin& origin) const {
    return epoch == profile_epoch_ && mounted() &&
           origin == CurrentPopupOrigin();
  }

  void FocusActivePage() {
    if (!active_browser_) return;
    if (auto* page =
            active_browser_->GetTabStripModel()->GetActiveWebContents()) {
      page->Focus();
    }
  }

  BrowserWindowInterface* ResolveActiveBrowser() const {
    if (sidebar_) return sidebar_->GetActiveBrowser();
    if (!host_browser_) return nullptr;
    if (auto* g = ZanWindowGroupManager::GetInstance()->GetGroupForHost(
            host_browser_.get())) {
      if (auto* member = g->active_member()) return member;
    }
    return host_browser_.get();
  }

  void OnActiveProfileChanged(BrowserWindowInterface* host, Profile*) {
    if (host == host_browser_.get()) {
      RebindActiveBrowser(ResolveActiveBrowser());
    }
  }

  void RebindIfActiveBrowserChanged() {
    RebindActiveBrowser(ResolveActiveBrowser());
  }

  void RebindActiveBrowser(BrowserWindowInterface* next) {
    BrowserWindowInterface* target =
        IsRegularNormalBrowser(next) ? next : nullptr;
    if (active_bound_ && target == active_browser_.get() &&
        (!overlay_ || target != nullptr)) {
      return;
    }
    active_bound_ = true;
    ++profile_epoch_;
    pool_sub_ = {};
    pool_item_sub_ = {};
    DismissOwnedPopup();
    if (overlay_) {
      overlay_->CloseOverlay(/*unload=*/false, /*restore_focus=*/false);
      overlay_.reset();
    }
    last_json_.clear();
    pending_popup_closed_.reset();

    if (target) {
      active_browser_ = target->GetWeakPtr();
      overlay_ = std::make_unique<ZanLivePagesOverlay>(target);
      if (auto* pool = ZanLivePagesPool::Get(target->GetProfile())) {
        pool_sub_ = pool->RegisterChangedCallback(base::BindRepeating(
            &ZanLivePagesRailView::OnPoolStructureChanged,
            alive_weak_.GetWeakPtr()));
        pool_item_sub_ = pool->RegisterItemStateChangedCallback(
            base::BindRepeating(&ZanLivePagesRailView::Push,
                                alive_weak_.GetWeakPtr()));
      }
    } else {
      active_browser_.reset();
      Release();
    }
    if (parent()) parent()->InvalidateLayout();
    if (mounted()) Push();
  }

  void OnPoolStructureChanged() {
    auto* pool = ActivePool();
    if (!pool || !pool->HasActiveBoundFolder()) DismissOwnedPopup();
    if (parent()) parent()->InvalidateLayout();
    if (sidebar_) sidebar_->ScheduleCoalescedSnapshot();
    Push();
  }

  void DismissOwnedPopup() {
    if (overlay_widget_ && surface_ > 0) {
      overlay_widget_->DismissPopupForOriginSurface(
          CurrentPopupOrigin().surface);
    }
  }

  void Release() {
    if (!mounted()) return;
    DismissOwnedPopup();
    const int id = std::exchange(surface_, -1);
    weak_.InvalidateWeakPtrs();
    last_json_.clear();
    pending_popup_closed_.reset();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
    SyncRemoteLayer(loader_, id, nullptr, 0);
#endif
    auto weak = alive_weak_.GetWeakPtr();
    ZanInvarLoader* owner = loader_.get();
    loader_ = nullptr;
    DetachInvarNativeViewPlatform(host_, owner->native_view()(id));
    owner->detach()(id);
    if (weak) SetVisible(false);
    if (weak && sidebar_) sidebar_->ScheduleCoalescedSnapshot();
  }

  void Push() {
    auto* pool = ActivePool();
    if (!mounted() || !pool || !host_browser_ || !sidebar_ ||
        active_browser_.get() != sidebar_->GetActiveBrowser() ||
        !GetWidget() || !loader_ || !loader_->push_snapshot()) {
      return;
    }
    const bool rail_on_right =
        !IsSidebarSideRightActiveForBrowser(host_browser_.get());
    constexpr bool kIsWin =
#if BUILDFLAG(IS_WIN)
        true;
#else
        false;
#endif
    auto* bv = BrowserView::GetBrowserViewForBrowser(host_browser_.get());
    // Subtract view y() so UI never double-pads native clearance.
    const int top_clear = ComputeLivePagesRailTopClearanceDip(
        kIsWin, rail_on_right,
        IsTopToolbarHiddenForBrowser(host_browser_.get()),
        bv && bv->IsFullscreen(), y());
    const std::string ov_pin =
        overlay_ && overlay_->IsOpen() ? overlay_->active_pin_id() : "";
    const std::string split_pin =
        PinnedSplitPinIdForBrowser(active_browser_.get());
    base::DictValue snap;
    snap.Set("version", live_pages_wire::kProtocolVersion);
    snap.Set("windowId", sidebar_ ? sidebar_->window_id() : std::string());
    snap.Set("activeProfileId",
             sidebar_ ? sidebar_->GetActiveProfileId() : std::string());
    snap.Set("enabled", pool->HasActiveBoundFolder());
    snap.Set("railOnRight", rail_on_right);
    snap.Set("railWidthDip", kLivePagesRailWidthDip);
    snap.Set("topClearanceDip", top_clear);
    snap.Set("cardWidthDip", pool->card_width_dip());
    snap.Set("boundFolderId", pool->bound_folder_id());
    snap.Set("boundFolderName", pool->bound_folder_name());
    snap.Set("activeOverlayPinId", ov_pin);
    snap.Set("pinnedSplitPinId", split_pin);
    snap.Set("canPinToSplit", overlay_ && overlay_->CanPinToSplit());
    snap.Set("darkMode", dark_mode_);
    snap.Set("items", pool->BuildItemsSnapshot(ov_pin, split_pin));
    if (pending_popup_closed_) {
      snap.Set("popupClosed", std::move(*pending_popup_closed_));
      pending_popup_closed_.reset();
    }
    auto json = base::WriteJson(snap);
    if (!json || *json == last_json_) return;
    last_json_ = *json;
    loader_->push_snapshot()(surface_, json->data(), json->size());
  }

  void SendReply(uint64_t epoch,
                 uint64_t request,
                 bool ok,
                 const base::Value& value) {
    if (!mounted() || epoch != profile_epoch_ || !request || !loader_ ||
        !loader_->invoke_reply()) {
      return;
    }
    const std::string payload =
        base::WriteJson(value).value_or(ok ? "true" : "false");
    loader_->invoke_reply()(surface_, request, ok, payload.data(),
                            payload.size());
  }

  static void Invoke(void* ctx,
                     uint64_t request,
                     const char* method,
                     uint32_t length,
                     const char* json,
                     uint32_t size) {
    auto* self = static_cast<ZanLivePagesRailView*>(ctx);
    if (!self->mounted()) return;
    const bool valid = method && json && length <= 64 && size <= 4096;
    const std::string_view m = valid ? std::string_view(method, length) : "";
    if (m == "popupGeometry" || m == "popupClose") {
      NotePopupPointerRequestPlatform(self->NativePopupView());
    }
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&ZanLivePagesRailView::Dispatch,
                       self->weak_.GetWeakPtr(), self->profile_epoch_, request,
                       std::string(m),
                       valid ? std::string(json, size) : ""));
  }

  void Dispatch(uint64_t epoch,
                uint64_t request,
                std::string method,
                std::string json) {
    if (epoch != profile_epoch_ || !mounted()) return;
    if (IsPopupCommand(method)) {
      return HandlePopupDispatch(epoch, request, method, json);
    }
    if (method == "openCommandOverlay") {
      if (sidebar_) {
        sidebar_->HandleOverlayInvokeJson(0, 0, method, json);
        return SendReply(epoch, request, true, base::Value(true));
      }
      return SendReply(epoch, request, false,
                       base::Value(live_pages_wire::kErrWindowUnavailable));
    }
    if (!loader_ || !ShouldGateLivePages(kLivePagesHostRuntimeEnabled,
                                         loader_->capabilities())) {
      return SendReply(epoch, request, false,
                       base::Value(live_pages_wire::kErrCapabilityMissing));
    }
    BrowserWindowInterface* active = ResolveActiveBrowser();
    if (!active || active != active_browser_.get()) {
      return SendReply(epoch, request, false,
                       base::Value(live_pages_wire::kErrWindowUnavailable));
    }
    auto parsed = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
    DispatchLivePagesCommandAsync(
        active, method, parsed ? &*parsed : nullptr,
        base::BindOnce(
            [](base::WeakPtr<ZanLivePagesRailView> self, uint64_t ep,
               uint64_t req, std::string err) {
              if (!self || ep != self->profile_epoch_) return;
              const bool ok = err.empty();
              self->SendReply(ep, req, ok,
                              ok ? base::Value(true) : base::Value(err));
              self->Push();
            },
            weak_.GetWeakPtr(), epoch, request));
  }

  void HandlePopupDispatch(uint64_t epoch,
                           uint64_t request,
                           const std::string& method,
                           const std::string& json) {
    auto parsed = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
    if (!overlay_widget_ || !parsed) {
      SendReply(epoch, request, false, base::Value(false));
      return;
    }
    auto alive = alive_weak_.GetWeakPtr();
    const PopupOrigin origin = CurrentPopupOrigin();
    base::Value result = overlay_widget_->HandlePopup(
        method, *parsed, origin.surface, origin, PopupScreenWorkArea(),
        RailOriginInScreen());
    if (!alive || !IsPopupOriginAlive(epoch, origin)) return;
    if (overlay_widget_ && method == "popupGeometry" && !result.is_none()) {
      overlay_widget_->ArmPendingSidebarPopupExpiry(origin);
    } else if (overlay_widget_ && method == "popupOpen" && result.is_none()) {
      if (const auto* pid = parsed->FindString("popupId");
          pid && !pid->empty() &&
          overlay_widget_->ConsumeCancelledPendingPopup(*pid)) {
        result = base::Value("dismissed");
      }
    }
    if (!alive || !IsPopupOriginAlive(epoch, origin)) return;
    const bool ok =
        !result.is_none() &&
        !(method == "popupOpen" && result.is_string() &&
          result.GetString() == "dismissed");
    SendReply(epoch, request, ok, result);
  }

#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  void OnRemoteFallback() {
    remote_fallback_sub_ = {};
    if (!mounted() || !loader_ || loader_ == ZanInvarLoader::Get()) return;
    auto alive = alive_weak_.GetWeakPtr();
    Release();
    if (!alive) return;
    if (parent()) parent()->InvalidateLayout();
  }
#endif

  raw_ptr<views::View> container_;
  base::WeakPtr<BrowserWindowInterface> host_browser_;
  base::WeakPtr<BrowserWindowInterface> active_browser_;
  base::WeakPtr<ZanInvarSidebar> sidebar_;
  base::WeakPtr<ZanOverlayWidget> overlay_widget_;
  std::unique_ptr<ZanLivePagesOverlay> overlay_;
  raw_ptr<views::NativeViewHost> host_ = nullptr;
  raw_ptr<ZanInvarLoader> loader_ = nullptr;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  base::CallbackListSubscription profile_sub_;
  base::CallbackListSubscription pool_sub_;
  base::CallbackListSubscription pool_item_sub_;
  int surface_ = -1;
  uint64_t surface_instance_ = 0;
  uint64_t profile_epoch_ = 0;
  bool active_bound_ = false;
  bool last_vertical_ = true;
  bool dark_mode_ = false;
  std::string last_json_;
  std::optional<base::DictValue> pending_popup_closed_;
  base::WeakPtrFactory<ZanLivePagesRailView> weak_{this};
  base::WeakPtrFactory<ZanLivePagesRailView> alive_weak_{this};
};

BEGIN_METADATA(ZanLivePagesRailView)
END_METADATA

ZanLivePagesRailView* FindByContainer(const views::View* container) {
  auto it = RailsByContainer().find(container);
  return it != RailsByContainer().end() ? it->second : nullptr;
}

ZanLivePagesRailView* FindByHostBrowser(const BrowserWindowInterface* browser) {
  auto it = RailsByHostBrowser().find(browser);
  return it != RailsByHostBrowser().end() ? it->second : nullptr;
}

ZanLivePagesRailView* FindByPopupSurface(PopupSurface surface) {
  for (const auto& [_, rail] : RailsByHostBrowser()) {
    if (rail && rail->mounted() &&
        rail->CurrentPopupOrigin().surface == surface) {
      return rail;
    }
  }
  return nullptr;
}

ZanLivePagesRailView* FindByPopupOrigin(const PopupOrigin& origin) {
  auto* rail = FindByPopupSurface(origin.surface);
  return (rail && rail->CurrentPopupOrigin() == origin) ? rail : nullptr;
}

}  // namespace

void InstallLivePagesRail(views::View* container,
                          BrowserWindowInterface* browser) {
  if (!kLivePagesHostRuntimeEnabled || !container || !IsShellEnabled() ||
      IsMemberBrowser(browser) || !IsRegularNormalBrowser(browser)) {
    return;
  }
  container->AddChildView(
      std::make_unique<ZanLivePagesRailView>(container, browser));
}

int LivePagesRailReservedWidth(const views::View* container,
                               bool vertical,
                               bool fullscreen) {
  if (!vertical || fullscreen) return 0;
  auto* rail = FindByContainer(container);
  return (rail && rail->ShouldShowRail()) ? kLivePagesRailWidthDip : 0;
}

LivePagesRailLayoutResult PrepareLivePagesRailLayout(
    views::View* container,
    bool vertical,
    bool fullscreen,
    const gfx::Rect& visual_area,
    bool sidebar_on_right) {
  auto* rail = FindByContainer(container);
  if (!rail) return {};
  if (!rail->Prepare(vertical, fullscreen)) {
    return {rail, gfx::Rect(), /*visible=*/false, 0, 0};
  }
  const bool rail_on_right = !sidebar_on_right;
  constexpr bool kIsWin =
#if BUILDFLAG(IS_WIN)
      true;
#else
      false;
#endif
  const int top_clear = ComputeLivePagesRailTopClearanceDip(
      kIsWin, rail_on_right,
      IsTopToolbarHiddenForBrowser(rail->host_browser()), fullscreen,
      visual_area.y());
  const int w = kLivePagesRailWidthDip;
  const int x = rail_on_right ? (visual_area.right() - w) : visual_area.x();
  const int y = visual_area.y() + top_clear;
  const int h = LivePagesMaxInt(0, visual_area.height() - top_clear);
  return {rail, gfx::Rect(x, y, w, h), true, rail_on_right ? 0 : w,
          rail_on_right ? w : 0};
}

int LivePagesRightRailInsetDip(const BrowserWindowInterface* browser) {
  auto* rail = FindByHostBrowser(browser);
  return (rail && rail->ShouldShowRail() &&
          !IsSidebarSideRightActiveForBrowser(browser))
             ? kLivePagesRailWidthDip
             : 0;
}

void UpdateLivePagesRail(BrowserWindowInterface* host_browser,
                         base::WeakPtr<ZanInvarSidebar> sidebar,
                         ZanOverlayWidget* overlay_widget,
                         const base::DictValue& snapshot) {
  if (auto* rail = FindByHostBrowser(host_browser)) {
    rail->Update(std::move(sidebar), overlay_widget, snapshot);
  }
}

void AppendLivePagesSidebarSnapshot(BrowserWindowInterface* host_browser,
                                    BrowserWindowInterface* active_browser,
                                    uint32_t ui_caps,
                                    base::DictValue& caps,
                                    base::DictValue& snap) {
  if (!IsRegularNormalBrowser(active_browser) ||
      !ShouldGateLivePages(kLivePagesHostRuntimeEnabled, ui_caps)) {
    return;
  }
  caps.Set("livePagesV1", true);
  auto* pool = ZanLivePagesPool::GetIfExists(active_browser->GetProfile());
  auto* rail = FindByHostBrowser(host_browser);
  const std::string bound_id = pool ? pool->bound_folder_id() : std::string();
  const bool rail_ready =
      pool && pool->HasActiveBoundFolder() && rail &&
      rail->IsSurfaceAvailable();
  snap.Set("livePagesEnabled", rail_ready);
  snap.Set("livePagesBoundFolderId", bound_id);
}

bool HandleLivePageSidebarInvoke(
    const std::string& method,
    base::DictValue* mutable_params,
    BrowserWindowInterface* active_browser,
    TabStripModel* model,
    uint32_t ui_caps,
    base::OnceCallback<void(bool, const base::Value&)> reply) {
  if (HandleLivePageCompanionInvoke(method, mutable_params, active_browser,
                                    model)) {
    std::move(reply).Run(true, base::Value(true));
    return true;
  }
  if (!IsLivePagesCommand(method)) return false;
  if (!ShouldGateLivePages(kLivePagesHostRuntimeEnabled, ui_caps)) {
    std::move(reply).Run(false,
                         base::Value(live_pages_wire::kErrCapabilityMissing));
    return true;
  }
  DispatchLivePagesCommandAsync(
      active_browser, method, mutable_params,
      base::BindOnce(
          [](base::OnceCallback<void(bool, const base::Value&)> done,
             std::string err) {
            const bool ok = err.empty();
            std::move(done).Run(ok, ok ? base::Value(true) : base::Value(err));
          },
          std::move(reply)));
  return true;
}

base::Value HandleSidebarOrLivePagesRailPopup(
    ZanOverlayWidget* overlay,
    const std::string& method,
    const base::DictValue& params,
    PopupCaller caller,
    const PopupOrigin& sidebar_origin,
    const gfx::Rect& sidebar_work_area,
    const gfx::Point& sidebar_origin_in_screen) {
  if (!overlay) return {};
  if (!caller.sidebar &&
      overlay->popup_owner_origin().surface != sidebar_origin.surface) {
    auto* rail = FindByPopupSurface(overlay->popup_owner_origin().surface);
    if (rail) {
      return overlay->HandlePopup(method, params, caller.surface,
                                  rail->CurrentPopupOrigin(),
                                  rail->PopupScreenWorkArea(),
                                  rail->RailOriginInScreen());
    }
    return {};
  }
  return overlay->HandlePopup(method, params, caller.surface, sidebar_origin,
                              sidebar_work_area, sidebar_origin_in_screen);
}

bool IsLivePagesRailPopupOriginCurrent(const PopupOrigin& origin) {
  return FindByPopupOrigin(origin) != nullptr;
}

std::optional<bool> LivePagesRailPointerStarted(const PopupOrigin& origin,
                                                bool keyboard) {
  auto* rail = FindByPopupOrigin(origin);
  return rail ? std::optional<bool>(PointerStartedInSidebarPlatform(
                    rail->NativePopupView(), keyboard))
              : std::nullopt;
}

void FinishLivePagesRailPopupPointer(const PopupOrigin& origin,
                                     bool restore_previous) {
  if (auto* rail = FindByPopupOrigin(origin)) {
    rail->FinishPopupPointer(restore_previous);
  }
}

void PrepareLivePagesRailPopupEscapeFocus(const PopupOrigin& origin) {
  if (auto* rail = FindByPopupOrigin(origin)) {
    rail->PreparePopupEscapeFocus();
  }
}

void NotifyLivePagesRailPopupClosed(ZanOverlayWidget* overlay,
                                    const PopupOrigin& origin,
                                    uint64_t revision,
                                    base::DictValue& event,
                                    PopupFocusReturn focus) {
  if (!overlay || overlay->root_revision() != revision) return;
  if (auto* rail = FindByPopupSurface(origin.surface)) {
    rail->OnPopupClosed(origin, event, focus);
  }
}

}  // namespace zan
