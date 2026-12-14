#include "chrome/browser/ui/zan/zan_edge_sidebar_controller.h"

#include <algorithm>
#include <utility>

#include "base/auto_reset.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/file_select_helper.h"
#include "chrome/browser/media/webrtc/media_capture_devices_dispatcher.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#if BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif
#include "components/javascript_dialogs/app_modal_dialog_manager.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/file_select_listener.h"
#include "content/public/browser/invalidate_type.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace zan {

static_assert(kEdgeSidebarRailWidthDip == kZanEdgeSidebarRailWidthDip);

namespace {
bool Fail(std::string* error_out, const char* code) {
  if (error_out) *error_out = code;
  return false;
}
}  // namespace
class ZanEdgeSidebarController::AppPageObserver : public content::WebContentsObserver {
 public:
  AppPageObserver(content::WebContents* contents, std::string app_id,
                  base::WeakPtr<ZanEdgeSidebarController> owner)
      : content::WebContentsObserver(contents), app_id_(std::move(app_id)), owner_(std::move(owner)) {}
  ~AppPageObserver() override = default;
  void TitleWasSet(content::NavigationEntry* entry) override {
    if (owner_ && web_contents()) owner_->HandleAppTitleChanged(app_id_, web_contents());
  }
  void WebContentsDestroyed() override {
    if (owner_) owner_->HandleAppContentsDestroyed(app_id_, web_contents());
  }
 private:
  const std::string app_id_;
  base::WeakPtr<ZanEdgeSidebarController> owner_;
};
ZanEdgeSidebarController::LiveAppEntry::LiveAppEntry() = default;
ZanEdgeSidebarController::LiveAppEntry::LiveAppEntry(LiveAppEntry&&) = default;
ZanEdgeSidebarController::LiveAppEntry& ZanEdgeSidebarController::LiveAppEntry::operator=(LiveAppEntry&&) = default;
ZanEdgeSidebarController::LiveAppEntry::~LiveAppEntry() = default;
ZanEdgeSidebarController::ZanEdgeSidebarController(base::RepeatingClosure on_state_changed,
                                                   ActiveBrowserGetter active_browser_getter,
                                                   RailInvoke on_rail_invoke)
    : on_state_changed_(std::move(on_state_changed)),
      active_browser_getter_(std::move(active_browser_getter)),
      on_rail_invoke_(std::move(on_rail_invoke)) {}
ZanEdgeSidebarController::~ZanEdgeSidebarController() { Reset(); }
BrowserWindowInterface* ZanEdgeSidebarController::GetActiveBrowser() const {
  return active_browser_getter_ ? active_browser_getter_.Run() : nullptr;
}
views::WebView* ZanEdgeSidebarController::GetPanelWebView() const {
  return static_cast<views::WebView*>(panel_web_view_tracker_.view());
}
void ZanEdgeSidebarController::SetContext(Profile* active_profile) {
  if (active_profile_ == active_profile) return;
  active_profile_ = active_profile;
  pref_registrar_.Reset();
  // Switching active Profile (Route D member) tears down live keep-alive panel
  // apps asynchronously so cookies/sessions never bleed across Profiles.
  DestroyAllLiveApps(/*defer_delete=*/true);
  panel_open_ = false;
  active_app_id_.clear();
  if (views::WebView* panel = GetPanelWebView()) {
    panel->SetWebContents(nullptr);
    panel->SetVisible(false);
  }
  if (active_profile_ && active_profile_->GetPrefs()) {
    pref_registrar_.Init(active_profile_->GetPrefs());
    auto cb = base::BindRepeating(&ZanEdgeSidebarController::OnPrefChanged, weak_factory_.GetWeakPtr());
    pref_registrar_.Add(kEdgeSidebarEnabledPref, cb);
    pref_registrar_.Add(kEdgeSidebarAppsPref, cb);
    pref_registrar_.Add(kEdgeSidebarPanelWidthPref, cb);
  }
  LoadFromPrefs();
  SyncRail();
  InvalidateHostLayout();
}
void ZanEdgeSidebarController::Reset() {
  pref_registrar_.Reset();
  DestroyAllLiveApps(/*defer_delete=*/false);
  pending_contents_.clear();
  panel_open_ = false;
  active_app_id_.clear();
  UnbindHostBrowserView(/*host_is_deleting=*/false);
  active_profile_ = nullptr;
}
void ZanEdgeSidebarController::BindHostBrowserView(views::View* browser_view) {
  if (host_browser_view_ == browser_view) return;
  UnbindHostBrowserView(/*host_is_deleting=*/false);
  if (!browser_view) return;
  host_browser_view_ = browser_view;
  host_view_observation_.Observe(browser_view);
  SetEdgeSidebarReservedWidthCallback(
      browser_view, base::BindRepeating(&ZanEdgeSidebarController::GetReservedWidth, base::Unretained(this)));
  SyncRail();
}
void ZanEdgeSidebarController::UnbindHostBrowserView(bool host_is_deleting) {
  UnmountRail(host_is_deleting);
  if (views::WebView* panel = GetPanelWebView()) {
    panel->SetWebContents(nullptr);
    if (!host_is_deleting && host_browser_view_ && panel->parent() == host_browser_view_) {
      host_browser_view_->RemoveChildViewT(panel);
    }
  }
  panel_web_view_tracker_.SetView(nullptr);
  if (host_browser_view_) {
    ClearEdgeSidebarReservedWidthCallback(host_browser_view_);
    host_view_observation_.Reset();
    host_browser_view_ = nullptr;
  }
}
void ZanEdgeSidebarController::OnViewIsDeleting(views::View* observed_view) {
  if (rail_host_ && observed_view == rail_host_.get()) {
    UnmountRail(/*host_is_deleting=*/true);
    return;
  }
  if (observed_view == host_browser_view_) {
    DestroyAllLiveApps(/*defer_delete=*/false);
    UnbindHostBrowserView(/*host_is_deleting=*/true);
  }
}
int ZanEdgeSidebarController::GetReservedWidth(int window_width_dip) const {
  return ComputeEdgeSidebarReservedWidth(enabled_, panel_open_, panel_width_dip_, window_width_dip);
}
base::DictValue ZanEdgeSidebarController::BuildSnapshotDict() const {
  base::DictValue dict;
  dict.Set("enabled", enabled_);
  dict.Set("activeAppId", enabled_ && panel_open_ ? active_app_id_ : std::string());
  dict.Set("panelOpen", enabled_ && panel_open_);
  dict.Set("panelWidth", panel_width_dip_);
  base::ListValue list;
  for (const EdgeSidebarApp& app : apps_) {
    base::DictValue item;
    item.Set("id", app.id); item.Set("url", app.url); item.Set("title", app.title);
    item.Set("faviconUrl", app.favicon_url); item.Set("unread", app.unread_badge);
    list.Append(std::move(item));
  }
  dict.Set("apps", std::move(list));
  return dict;
}
void ZanEdgeSidebarController::LoadFromPrefs() {
  PrefService* prefs = active_profile_ ? active_profile_->GetPrefs() : nullptr;
  if (!prefs) {
    enabled_ = false; panel_open_ = false; panel_width_dip_ = kEdgeSidebarDefaultPanelWidthDip;
    apps_.clear(); active_app_id_.clear();
    return;
  }
  enabled_ = prefs->GetBoolean(kEdgeSidebarEnabledPref);
  panel_width_dip_ = ClampEdgeSidebarPanelWidth(prefs->GetInteger(kEdgeSidebarPanelWidthPref), 0);
  base::flat_map<std::string, bool> prev_unread;
  for (const EdgeSidebarApp& app : apps_) prev_unread[app.id] = app.unread_badge;
  std::vector<EdgeSidebarApp> parsed;
  for (const base::Value& entry : prefs->GetList(kEdgeSidebarAppsPref)) {
    const base::DictValue* d = entry.GetIfDict();
    if (!d) continue;
    EdgeSidebarApp app;
    if (const std::string* s = d->FindString("id")) app.id = *s;
    if (const std::string* s = d->FindString("url")) app.url = *s;
    if (const std::string* s = d->FindString("title")) app.title = *s;
    if (const std::string* s = d->FindString("faviconUrl")) app.favicon_url = *s;
    if (auto it = prev_unread.find(app.id); it != prev_unread.end()) app.unread_badge = it->second;
    parsed.push_back(std::move(app));
  }
  apps_ = NormalizeEdgeSidebarApps(parsed);
  if (!enabled_) {
    panel_open_ = false; active_app_id_.clear();
    DestroyAllLiveApps(/*defer_delete=*/true);
    if (views::WebView* panel = GetPanelWebView()) {
      panel->SetWebContents(nullptr);
      panel->SetVisible(false);
    }
    return;
  }
  // Evict any live WebContents whose app was deleted (e.g. from another window).
  std::vector<std::string> orphans;
  for (const auto& [id, _] : live_apps_) {
    if (!FindAppById(id)) orphans.push_back(id);
  }
  for (const std::string& id : orphans) DestroyLiveApp(id, /*defer_delete=*/true);
  if (!active_app_id_.empty() && !FindAppById(active_app_id_)) {
    panel_open_ = false; active_app_id_.clear();
  }
}
void ZanEdgeSidebarController::PersistAppsToPrefs() {
  PrefService* prefs = active_profile_ ? active_profile_->GetPrefs() : nullptr;
  if (!prefs) return;
  base::ListValue list;
  for (const EdgeSidebarApp& app : apps_) {
    base::DictValue item;
    item.Set("id", app.id); item.Set("url", app.url); item.Set("title", app.title);
    if (!app.favicon_url.empty()) item.Set("faviconUrl", app.favicon_url);
    list.Append(std::move(item));
  }
  base::AutoReset<bool> writing(&writing_pref_, true);
  prefs->SetList(kEdgeSidebarAppsPref, std::move(list));
}
void ZanEdgeSidebarController::OnPrefChanged() {
  if (writing_pref_) return;
  LoadFromPrefs(); SyncRail(); InvalidateHostLayout(); NotifyStateChanged();
}
bool ZanEdgeSidebarController::SetEnabled(bool enabled, std::string* error_out) {
  PrefService* prefs = active_profile_ ? active_profile_->GetPrefs() : nullptr;
  if (!prefs) return Fail(error_out, "no_active_profile");
  enabled_ = enabled;
  if (!enabled_) {
    panel_open_ = false; active_app_id_.clear();
    DestroyAllLiveApps(/*defer_delete=*/true);
    if (views::WebView* panel = GetPanelWebView()) {
      panel->SetWebContents(nullptr);
      panel->SetVisible(false);
    }
  }
  { base::AutoReset<bool> writing(&writing_pref_, true); prefs->SetBoolean(kEdgeSidebarEnabledPref, enabled_); }
  SyncRail(); InvalidateHostLayout(); NotifyStateChanged();
  return true;
}
bool ZanEdgeSidebarController::AddApp(const base::DictValue& params, base::DictValue* added_out, std::string* error_out) {
  if (!active_profile_ || !active_profile_->GetPrefs()) return Fail(error_out, "no_active_profile");
  const std::string* raw_url = params.FindString("url");
  if (!raw_url || raw_url->empty()) return Fail(error_out, "missing_url");
  const std::string* raw_title = params.FindString("title");
  const std::string* raw_favicon = params.FindString("faviconUrl");
  auto added = AddEdgeSidebarApp(
      apps_, *raw_url, raw_title ? std::string_view(*raw_title) : std::string_view(),
      raw_favicon ? std::string_view(*raw_favicon) : std::string_view(), error_out);
  if (!added) return false;
  PersistAppsToPrefs();
  if (added_out) {
    added_out->Set("id", added->id); added_out->Set("url", added->url);
    added_out->Set("title", added->title); added_out->Set("faviconUrl", added->favicon_url);
    added_out->Set("unread", false);
  }
  NotifyStateChanged();
  return true;
}
bool ZanEdgeSidebarController::RemoveApp(const std::string& app_id, std::string* error_out) {
  if (!RemoveEdgeSidebarApp(apps_, app_id)) return Fail(error_out, "app_not_found");
  const bool was_active = (active_app_id_ == app_id);
  DestroyLiveApp(app_id, /*defer_delete=*/true);
  if (was_active) { panel_open_ = false; active_app_id_.clear(); }
  PersistAppsToPrefs(); InvalidateHostLayout(); NotifyStateChanged();
  return true;
}
bool ZanEdgeSidebarController::ReorderApps(const base::ListValue& ids, std::string* error_out) {
  std::vector<std::string> ordered;
  for (const base::Value& v : ids) {
    if (const std::string* s = v.GetIfString(); s && !s->empty()) ordered.push_back(*s);
  }
  if (!ReorderEdgeSidebarApps(apps_, ordered)) return Fail(error_out, "invalid_order");
  PersistAppsToPrefs(); NotifyStateChanged();
  return true;
}
bool ZanEdgeSidebarController::ToggleApp(const std::string& app_id, std::string* error_out) {
  if (!enabled_) return Fail(error_out, "edge_sidebar_disabled");
  EdgeSidebarApp* app = FindAppById(app_id);
  if (!app) return Fail(error_out, "app_not_found");
  if (panel_open_ && active_app_id_ == app_id) return ClosePanel();
  if (!EnsurePanelWebView()) return Fail(error_out, "no_host");
  if (!GetOrCreateLiveContents(*app)) return Fail(error_out, "create_failed");
  active_app_id_ = app->id;
  panel_open_ = true;
  app->unread_badge = false;
  TouchEdgeSidebarLru(lru_slots_, app->id, ++lru_seq_);
  EvictExcessLiveContents();
  AttachActiveWebContents(); InvalidateHostLayout(); NotifyStateChanged();
  return true;
}
bool ZanEdgeSidebarController::ClosePanel() {
  if (!panel_open_) return true;
  panel_open_ = false;
  InvalidateHostLayout(); NotifyStateChanged();
  return true;
}
bool ZanEdgeSidebarController::ResizePanel(int width_dip, std::string* error_out) {
  PrefService* prefs = active_profile_ ? active_profile_->GetPrefs() : nullptr;
  if (!prefs) return Fail(error_out, "no_active_profile");
  // Persist global [320, 640] preference; layout applies window_w * 0.45 cap dynamically.
  panel_width_dip_ = ClampEdgeSidebarPanelWidth(width_dip, /*window_width_dip=*/0);
  { base::AutoReset<bool> writing(&writing_pref_, true); prefs->SetInteger(kEdgeSidebarPanelWidthPref, panel_width_dip_); }
  InvalidateHostLayout(); NotifyStateChanged();
  return true;
}
bool ZanEdgeSidebarController::ReloadApp(const std::string& app_id, std::string* error_out) {
  const std::string target_id = app_id.empty() ? active_app_id_ : app_id;
  if (target_id.empty() || !FindAppById(target_id)) return Fail(error_out, "app_not_found");
  if (auto it = live_apps_.find(target_id); it != live_apps_.end() && it->second.contents) {
    it->second.contents->GetController().Reload(content::ReloadType::NORMAL, true);
    return true;
  }
  return Fail(error_out, "app_not_loaded");
}
bool ZanEdgeSidebarController::OpenAppInTab(const std::string& app_id, std::string* error_out) {
  BrowserWindowInterface* browser = GetActiveBrowser();
  if (!browser) return Fail(error_out, "no_active_browser");
  const std::string target_id = app_id.empty() ? active_app_id_ : app_id;
  const EdgeSidebarApp* app = FindAppById(target_id);
  if (!app) return Fail(error_out, "app_not_found");
  std::string target_url = app->url;
  if (auto it = live_apps_.find(target_id); it != live_apps_.end() && it->second.contents) {
    if (const GURL& live_url = it->second.contents->GetVisibleURL();
        live_url.is_valid() && IsAllowedEdgeSidebarUrl(live_url.spec())) target_url = live_url.spec();
  }
  const GURL url(target_url);
  if (!url.is_valid() || !IsAllowedEdgeSidebarUrl(url.spec())) return Fail(error_out, "invalid_url");
  NavigateParams nav_params(browser, url, ui::PAGE_TRANSITION_LINK);
  nav_params.disposition = WindowOpenDisposition::kNewForegroundTab;
  ::Navigate(&nav_params);
  return true;
}
bool ZanEdgeSidebarController::EnsurePanelWebView() {
  if (GetPanelWebView()) return true;
  if (!host_browser_view_) return false;
  // Pass nullptr BrowserContext so WebView never dangles across Route D profile switches.
  auto web_view = std::make_unique<views::WebView>(nullptr);
  web_view->SetID(kZanEdgeSidebarPanelViewId);
  web_view->SetVisible(false);
  views::WebView* added = host_browser_view_->AddChildView(std::move(web_view));
  panel_web_view_tracker_.SetView(added);
  return added != nullptr;
}
void ZanEdgeSidebarController::AttachActiveWebContents() {
  views::WebView* panel = GetPanelWebView();
  if (!panel) return;
  if (!enabled_ || !panel_open_ || active_app_id_.empty()) { panel->SetWebContents(nullptr); return; }
  if (auto it = live_apps_.find(active_app_id_);
      it != live_apps_.end() && it->second.contents &&
      panel->web_contents() != it->second.contents.get()) {
    panel->SetWebContents(it->second.contents.get());
  }
}
content::WebContents* ZanEdgeSidebarController::GetOrCreateLiveContents(const EdgeSidebarApp& app) {
  if (auto it = live_apps_.find(app.id); it != live_apps_.end() && it->second.contents) return it->second.contents.get();
  if (!active_profile_) return nullptr;
  const GURL url(app.url);
  if (!url.is_valid() || !IsAllowedEdgeSidebarUrl(url.spec())) return nullptr;
  LiveAppEntry entry;
  entry.contents = content::WebContents::Create(content::WebContents::CreateParams(active_profile_));
  entry.contents->SetDelegate(this);
  entry.observer = std::make_unique<AppPageObserver>(entry.contents.get(), app.id, weak_factory_.GetWeakPtr());
  content::NavigationController::LoadURLParams load_params(url);
  load_params.transition_type = ui::PAGE_TRANSITION_LINK;
  entry.contents->GetController().LoadURLWithParams(load_params);
  content::WebContents* raw = entry.contents.get();
  live_apps_[app.id] = std::move(entry);
  return raw;
}
void ZanEdgeSidebarController::EvictExcessLiveContents() {
  for (const std::string& id : SelectEdgeSidebarEvictions(lru_slots_, active_app_id_, kMaxLiveEdgeSidebarApps)) {
    DestroyLiveApp(id, /*defer_delete=*/true);
  }
}
void ZanEdgeSidebarController::DestroyLiveApp(const std::string& app_id, bool defer_delete) {
  RemoveEdgeSidebarLruSlot(lru_slots_, app_id);
  auto it = live_apps_.find(app_id);
  if (it == live_apps_.end()) return;
  LiveAppEntry entry = std::move(it->second);
  live_apps_.erase(it);
  entry.observer.reset();
  if (entry.contents) {
    javascript_dialogs::AppModalDialogManager::GetInstance()->CancelDialogs(entry.contents.get(), true);
    if (views::WebView* panel = GetPanelWebView(); panel && panel->web_contents() == entry.contents.get()) {
      panel->SetWebContents(nullptr);
    }
    entry.contents->SetDelegate(nullptr);
    if (defer_delete) { pending_contents_.push_back(std::move(entry.contents)); PostDeletePending(); }
  }
}
void ZanEdgeSidebarController::DestroyAllLiveApps(bool defer_delete) {
  std::vector<std::string> ids;
  ids.reserve(live_apps_.size());
  for (const auto& [id, _] : live_apps_) ids.push_back(id);
  for (const std::string& id : ids) DestroyLiveApp(id, defer_delete);
  lru_slots_.clear();
}
void ZanEdgeSidebarController::PostDeletePending() {
  if (!base::SequencedTaskRunner::HasCurrentDefault()) { DeletePending(); return; }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanEdgeSidebarController::DeletePending, weak_factory_.GetWeakPtr()));
}
void ZanEdgeSidebarController::DeletePending() { std::vector<std::unique_ptr<content::WebContents>> batch; batch.swap(pending_contents_); }
EdgeSidebarApp* ZanEdgeSidebarController::FindAppById(const std::string& app_id) {
  for (EdgeSidebarApp& app : apps_) { if (app.id == app_id) return &app; }
  return nullptr;
}
const EdgeSidebarApp* ZanEdgeSidebarController::FindAppById(const std::string& app_id) const {
  for (const EdgeSidebarApp& app : apps_) { if (app.id == app_id) return &app; }
  return nullptr;
}
std::string ZanEdgeSidebarController::FindAppIdForContents(const content::WebContents* contents) const {
  if (!contents) return {};
  for (const auto& [id, entry] : live_apps_) { if (entry.contents.get() == contents) return id; }
  return {};
}
void ZanEdgeSidebarController::HandleAppTitleChanged(const std::string& app_id, content::WebContents* contents) {
  auto live_it = live_apps_.find(app_id);
  EdgeSidebarApp* app = FindAppById(app_id);
  if (live_it == live_apps_.end() || !app || !contents) return;
  const std::string new_title = base::UTF16ToUTF8(contents->GetTitle());
  const bool next_unread = ResolveEdgeSidebarUnreadState(
      app->unread_badge, enabled_ && panel_open_ && active_app_id_ == app_id, live_it->second.last_title, new_title);
  live_it->second.last_title = new_title;
  if (app->unread_badge != next_unread) { app->unread_badge = next_unread; NotifyStateChanged(); }
}
void ZanEdgeSidebarController::HandleAppContentsDestroyed(const std::string& app_id,
                                                          const content::WebContents* destroyed) {
  // Copy before observer.reset() frees AppPageObserver::app_id_.
  const std::string id_copy = app_id;
  if (views::WebView* panel = GetPanelWebView();
      panel && (panel->web_contents() == destroyed || active_app_id_ == id_copy)) {
    panel->SetWebContents(nullptr);
  }
  RemoveEdgeSidebarLruSlot(lru_slots_, id_copy);
  if (auto it = live_apps_.find(id_copy); it != live_apps_.end()) {
    it->second.observer.reset(); it->second.contents.release(); live_apps_.erase(it);
  }
  if (active_app_id_ == id_copy && panel_open_) {
    panel_open_ = false; active_app_id_.clear(); InvalidateHostLayout(); NotifyStateChanged();
  }
}
void ZanEdgeSidebarController::SyncRail() {
  if (!enabled_ || !host_browser_view_) {
    UnmountRail(/*host_is_deleting=*/false);
    return;
  }
  if (rail_surface_id_ > 0 || !host_browser_view_->GetWidget()) return;
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  // An older library builds its sidebar for an unknown kind: it is asked first.
  if (!IsInvarUiEnabled() || !loader->EnsureLoaded() || !loader->is_loaded() ||
      !loader->HasCapability(ZAN_INVAR_CAP_EDGE_RAIL)) return;
  auto* host = host_browser_view_->AddChildView(std::make_unique<views::NativeViewHost>());
  host->SetID(kZanEdgeSidebarRailViewId);
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable), 0u, &ZanEdgeSidebarController::OnRailInvokeThunk,
      /*set_drag_rects=*/nullptr, /*on_unhandled_key=*/nullptr};
  constexpr char kKind[] = "edge_rail";
  const int32_t sid = loader->attach()(kKind, static_cast<uint32_t>(sizeof(kKind) - 1), /*clear_bg=*/0, &kVtable, this);
  void* nv = sid > 0 ? loader->native_view()(sid) : nullptr;
  if (!nv || !AttachInvarNativeViewPlatform(host, nv)) {
    // Never mounted: the id is still this attach's, detached as its own; no rail drawn (its 46 DIP stay frame).
    if (sid > 0) loader->detach()(sid);
    host_browser_view_->RemoveChildViewT(host);
    return;
  }
  rail_host_ = host;
  rail_surface_id_ = sid;
  rail_native_view_ = reinterpret_cast<uintptr_t>(nv);
  rail_pushed_.clear();
  rail_host_observation_.Observe(host);
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this), host_browser_view_->GetWidget());
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
}
bool ZanEdgeSidebarController::OwnsRailView() const {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  return rail_surface_id_ > 0 && loader->is_loaded() &&
         reinterpret_cast<uintptr_t>(loader->native_view()(rail_surface_id_)) == rail_native_view_;
}
void ZanEdgeSidebarController::SyncRailBounds() {
  // (Windows: the child HWND follows its host's place and shown state; macOS: NativeViewHost already does)
  if (rail_host_ && OwnsRailView()) {
    SyncInvarNativeViewBoundsPlatform(rail_host_.get(), reinterpret_cast<void*>(rail_native_view_));
  }
}
void ZanEdgeSidebarController::UnmountRail(bool host_is_deleting) {
  views::NativeViewHost* host = rail_host_;
  const bool owns = OwnsRailView();
  rail_host_ = nullptr;
  rail_host_observation_.Reset();
#if BUILDFLAG(IS_WIN)
  if (rail_surface_id_ > 0) ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
  // Invar's view out of its host first (the ABI's detach order), then the surface: only while the id is still the
  // rail's (one Invar closed and gave another surface is never touched; the host lets go of nothing of its).
  if (host) DetachInvarNativeViewPlatform(host, owns ? reinterpret_cast<void*>(rail_native_view_) : nullptr);
  if (owns) ZanInvarLoader::Get()->detach()(rail_surface_id_);
  rail_surface_id_ = -1;
  rail_native_view_ = 0;
  rail_pushed_.clear();
  if (host && !host_is_deleting && host_browser_view_ && host->parent() == host_browser_view_) {
    host_browser_view_->RemoveChildViewT(host);
  }
}
void ZanEdgeSidebarController::OnViewBoundsChanged(views::View* observed_view) {
  if (observed_view == rail_host_.get() || observed_view == host_browser_view_.get()) SyncRailBounds();
}
void ZanEdgeSidebarController::OnViewVisibilityChanged(views::View* observed_view, views::View* /*starting_view*/,
                                                       bool /*visible*/) {
  // Fullscreen or a horizontal tab strip hides the rail's host: its child HWND hides with it.
  if (observed_view == rail_host_.get() || observed_view == host_browser_view_.get()) SyncRailBounds();
}
void ZanEdgeSidebarController::OnViewAddedToWidget(views::View* observed_view) {
  if (observed_view == host_browser_view_.get()) SyncRail();
}
void ZanEdgeSidebarController::OnViewRemovedFromWidget(views::View* observed_view) {
  // Before the window's own HWND goes (and takes the rail's child with it): the rail leaves first.
  if (observed_view == host_browser_view_.get()) UnmountRail(/*host_is_deleting=*/false);
}
void ZanEdgeSidebarController::PushRail(const base::DictValue& snap) {
  // Only the surface this rail mounted is written: an id Invar closed and gave another surface never is.
  if (!OwnsRailView()) return;
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  base::DictValue rail;
  for (const char* key : {"windowId", "darkMode", "activeProfileId", "activeSpaceId", "activeTabId", "activeUrl",
                          "faviconScope", "isOffTheRecord", "spaces", "edgeSidebar"}) {
    if (const base::Value* v = snap.Find(key)) rail.Set(key, v->Clone());
  }
  // The page shown alone, for `+` to name what it adds.
  base::ListValue tabs;
  const std::optional<int> active_tab = snap.FindInt("activeTabId");
  if (const base::ListValue* all = snap.FindList("tabs"); all && active_tab) {
    for (const base::Value& tab : *all) {
      if (const base::DictValue* d = tab.GetIfDict(); d && d->FindInt("id") == active_tab) {
        tabs.Append(tab.Clone());
        break;
      }
    }
  }
  rail.Set("tabs", std::move(tabs));
  std::optional<std::string> encoded = base::WriteJson(rail);
  if (!encoded || *encoded == rail_pushed_) return;
  rail_pushed_ = *encoded;
  loader->push_snapshot()(rail_surface_id_, rail_pushed_.data(), static_cast<uint32_t>(rail_pushed_.size()));
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
}
// static
void ZanEdgeSidebarController::OnRailInvokeThunk(void* host_ctx, uint64_t req_id, const char* method,
                                                 uint32_t method_len, const char* params_json, uint32_t params_len) {
  auto* self = static_cast<ZanEdgeSidebarController*>(host_ctx);
  if (!self || !method || self->rail_surface_id_ <= 0 || !self->on_rail_invoke_) return;
  const std::string m(method, method_len);
  // The rail asks for the Edge sidebar's own calls and nothing else of the window's.
  if (!IsEdgeSidebarRailMethod(m)) return;
  self->on_rail_invoke_.Run(req_id, self->rail_surface_id_, m,
                            params_json && params_len > 0 ? std::string(params_json, params_len) : std::string("{}"));
}
void ZanEdgeSidebarController::InvalidateHostLayout() { if (host_browser_view_) host_browser_view_->InvalidateLayout(); }
void ZanEdgeSidebarController::NotifyStateChanged() { if (on_state_changed_) on_state_changed_.Run(); }
content::WebContents* ZanEdgeSidebarController::OpenURLFromTab(
    content::WebContents* source, const content::OpenURLParams& params,
    base::OnceCallback<void(content::NavigationHandle&)> navigation_handle_callback) {
  if (FindAppIdForContents(source).empty() || !IsAllowedEdgeSidebarUrl(params.url.spec())) return nullptr;
  if (params.disposition == WindowOpenDisposition::kCurrentTab) {
    content::NavigationController::LoadURLParams load_params(params);
    auto handle = source->GetController().LoadURLWithParams(load_params);
    if (handle && navigation_handle_callback) std::move(navigation_handle_callback).Run(*handle);
    return source;
  }
  BrowserWindowInterface* browser = GetActiveBrowser();
  if (!browser || (params.disposition != WindowOpenDisposition::kNewForegroundTab &&
                   params.disposition != WindowOpenDisposition::kNewBackgroundTab &&
                   params.disposition != WindowOpenDisposition::kNewPopup)) return nullptr;
  NavigateParams nav_params(browser, params.url, params.transition);
  nav_params.FillNavigateParamsFromOpenURLParams(params);
  nav_params.source_contents = source;
  auto handle = ::Navigate(&nav_params);
  if (handle && navigation_handle_callback) std::move(navigation_handle_callback).Run(*handle);
  return nav_params.navigated_or_inserted_contents;
}
content::WebContents* ZanEdgeSidebarController::AddNewContents(
    content::WebContents* source, std::unique_ptr<content::WebContents> new_contents,
    const GURL& target_url, WindowOpenDisposition disposition,
    const blink::mojom::WindowFeatures& window_features, bool user_gesture, bool* was_blocked) {
  BrowserWindowInterface* browser = GetActiveBrowser();
  if (!user_gesture || !browser || !IsAllowedEdgeSidebarPopupTargetUrl(target_url.spec())) {
    if (was_blocked) *was_blocked = true;
    return nullptr;
  }
  return chrome::AddWebContents(browser, source, std::move(new_contents),
                                target_url, disposition, window_features);
}
void ZanEdgeSidebarController::NavigationStateChanged(content::WebContents* source,
                                                      content::InvalidateTypes changed_flags) {
  if (!(changed_flags & content::INVALIDATE_TYPE_TITLE)) return;
  if (const std::string app_id = FindAppIdForContents(source); !app_id.empty()) HandleAppTitleChanged(app_id, source);
}
void ZanEdgeSidebarController::CloseContents(content::WebContents* source) {
  const std::string app_id = FindAppIdForContents(source);
  if (app_id.empty()) return;
  const bool was_active = (active_app_id_ == app_id);
  DestroyLiveApp(app_id, /*defer_delete=*/true);
  if (was_active) { panel_open_ = false; active_app_id_.clear(); InvalidateHostLayout(); }
  NotifyStateChanged();
}
content::JavaScriptDialogManager* ZanEdgeSidebarController::GetJavaScriptDialogManager(content::WebContents* source) {
  return javascript_dialogs::AppModalDialogManager::GetInstance();
}
bool ZanEdgeSidebarController::HandleKeyboardEvent(content::WebContents* source,
                                                   const input::NativeWebKeyboardEvent& event) {
  views::Widget* widget = host_browser_view_ ? host_browser_view_->GetWidget() : nullptr;
  return widget && unhandled_keyboard_event_handler_.HandleKeyboardEvent(event, widget->GetFocusManager());
}
void ZanEdgeSidebarController::RunFileChooser(content::RenderFrameHost* render_frame_host,
                                              scoped_refptr<content::FileSelectListener> listener,
                                              const blink::mojom::FileChooserParams& params) {
  content::WebContents* wc = render_frame_host ? content::WebContents::FromRenderFrameHost(render_frame_host) : nullptr;
  if (!wc || FindAppIdForContents(wc).empty()) { if (listener) listener->FileSelectionCanceled(); return; }
  FileSelectHelper::RunFileChooser(render_frame_host, std::move(listener), params);
}
void ZanEdgeSidebarController::EnumerateDirectory(content::WebContents* web_contents,
                                                  scoped_refptr<content::FileSelectListener> listener,
                                                  const base::FilePath& path) {
  if (!web_contents || FindAppIdForContents(web_contents).empty()) { if (listener) listener->FileSelectionCanceled(); return; }
  FileSelectHelper::EnumerateDirectory(web_contents, std::move(listener), path);
}
void ZanEdgeSidebarController::RequestMediaAccessPermission(content::WebContents* web_contents,
                                                            const content::MediaStreamRequest& request,
                                                            content::MediaResponseCallback callback) {
  // Bare panel WebContents have no PermissionRequestManager tab helper in PR-1;
  // delegate to MediaCaptureDevicesDispatcher (same safe-deny baseline until promoted via OpenAppInTab).
  MediaCaptureDevicesDispatcher::GetInstance()->ProcessMediaAccessRequest(web_contents, request, std::move(callback));
}
bool ZanEdgeSidebarController::CheckMediaAccessPermission(content::RenderFrameHost* render_frame_host,
                                                          const url::Origin& security_origin,
                                                          blink::mojom::MediaStreamType type) {
  return MediaCaptureDevicesDispatcher::GetInstance()->CheckMediaAccessPermission(
      render_frame_host, security_origin, type);
}

}  // namespace zan
