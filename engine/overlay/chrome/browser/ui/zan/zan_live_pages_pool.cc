#include "chrome/browser/ui/zan/zan_live_pages_pool.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "chrome/browser/media/webrtc/media_capture_devices_dispatcher.h"
#include "chrome/browser/media/webrtc/media_stream_capture_indicator.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_service_factory.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "components/performance_manager/public/graph/page_node.h"
#include "components/performance_manager/public/performance_manager.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/sessions/core/session_id.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/common/page_type.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace zan {
namespace {

const char kPoolUserDataKey = 0;

Profile* RegularProfileOrNull(Profile* profile, bool allow_shutting_down) {
  if (!profile || !profile->IsRegularProfile() || profile->IsOffTheRecord() ||
      profile->IsGuestSession() ||
      (!allow_shutting_down && profile->ShutdownStarted())) {
    return nullptr;
  }
  return profile;
}

bool IsCapturingMedia(content::WebContents* wc) {
  auto* disp = wc ? MediaCaptureDevicesDispatcher::GetInstance() : nullptr;
  auto ind = disp ? disp->GetMediaStreamCaptureIndicator() : nullptr;
  return ind && (ind->IsCapturingUserMedia(wc) || ind->IsBeingMirrored(wc) ||
                 ind->IsCapturingTab(wc) || ind->IsCapturingWindow(wc) ||
                 ind->IsCapturingDisplay(wc));
}

bool HasUserEdits(content::WebContents* wc) {
  if (!wc) return false;
  if (performance_manager::PerformanceManager::IsAvailable()) {
    if (auto node = performance_manager::PerformanceManager::
            GetPrimaryPageNodeForWebContents(wc)) {
      return node->HadUserEdits();
    }
  }
  return wc->NeedToFireBeforeUnload();
}

void CleanupOrphanedCompanion(
    base::WeakPtr<BrowserWindowInterface> weak_browser,
    base::WeakPtr<content::WebContents> weak_wc,
    std::string pin_id,
    bool require_unsplit,
    bool unload_requested) {
  auto* browser = weak_browser.get();
  auto* wc = weak_wc.get();
  TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
  if (!browser || !wc || browser->IsDeleteScheduled() || !model ||
      model->closing_all() || GetTabLivePageCompanionPinId(wc) != pin_id) {
    return;
  }
  const int idx = model->GetIndexOfWebContents(wc);
  if (idx != TabStripModel::kNoTab &&
      (!require_unsplit || !model->GetSplitForTab(idx))) {
    CloseLivePageCompanionTab(browser, model, idx, unload_requested);
  }
}

void PostCleanupOrphanedCompanion(BrowserWindowInterface* browser,
                                  content::WebContents* wc,
                                  const std::string& pin_id,
                                  bool require_unsplit,
                                  bool unload_requested) {
  if (!browser || !wc) return;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&CleanupOrphanedCompanion, browser->GetWeakPtr(),
                     wc->GetWeakPtr(), pin_id, require_unsplit,
                     unload_requested));
}

BrowserWindowInterface* ResolveBrowserForModel(
    BrowserWindowInterface* candidate,
    TabStripModel* model) {
  if (!model) return nullptr;
  if (candidate && candidate->GetTabStripModel() == model) return candidate;
  BrowserWindowInterface* found = nullptr;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* window) {
        if (window && window->GetTabStripModel() == model) found = window;
        return !found;
      });
  return found;
}

}  // namespace

class ZanLivePagesPool::MountedObserver final
    : public content::WebContentsObserver {
 public:
  MountedObserver(ZanLivePagesPool* pool,
                  std::string pin_id,
                  content::WebContents* wc)
      : content::WebContentsObserver(wc),
        pool_(pool),
        pin_id_(std::move(pin_id)),
        crashed_(wc && wc->IsCrashed()) {
    if (wc) {
      if (auto* entry = wc->GetController().GetLastCommittedEntry()) {
        has_error_ = entry->GetPageType() == content::PAGE_TYPE_ERROR;
      }
    }
  }

  bool has_error() const { return has_error_; }
  bool crashed() const { return crashed_; }

  void TitleWasSet(content::NavigationEntry* entry) override {
    pool_->NotifyItemStateChanged();
  }
  void DidStartLoading() override { pool_->NotifyItemStateChanged(); }
  void DidStopLoading() override { pool_->NotifyItemStateChanged(); }
  void DidFinishNavigation(content::NavigationHandle* handle) override {
    if (!handle || !handle->IsInPrimaryMainFrame() || !handle->HasCommitted()) {
      return;
    }
    has_error_ = handle->IsErrorPage();
    crashed_ = false;
    pool_->NotifyItemStateChanged();
  }
  void OnAudioStateChanged(bool audible) override {
    pool_->NotifyItemStateChanged();
  }
  void PrimaryMainFrameRenderProcessGone(
      base::TerminationStatus status) override {
    crashed_ = true;
    pool_->NotifyItemStateChanged();
  }
  void WebContentsDestroyed() override {
    const std::string pin_id = pin_id_;
    pool_->ClearMounted(pin_id, web_contents());
  }

 private:
  raw_ptr<ZanLivePagesPool> pool_;
  std::string pin_id_;
  bool has_error_ = false;
  bool crashed_ = false;
};

struct ZanLivePagesPool::Entry {
  void ClearMount() {
    mounted_browser = nullptr;
    mounted_contents.reset();
    mounted_observer.reset();
  }

  MountKind kind = MountKind::kWarm;
  uint64_t last_used_seq = 0;
  raw_ptr<BrowserWindowInterface> mounted_browser = nullptr;
  base::WeakPtr<content::WebContents> mounted_contents;
  // Destroy mounted_observer before warm_contents during Entry teardown.
  std::unique_ptr<content::WebContents> warm_contents;
  std::unique_ptr<MountedObserver> mounted_observer;
};

void RegisterLivePagesProfilePrefs(PrefRegistrySimple* registry) {
  if (!registry) return;
  registry->RegisterBooleanPref(kLivePagesExplicitlyDisabledPref, false);
}

void MarkWebContentsAsLivePageCompanion(BrowserWindowInterface* browser,
                                        content::WebContents* wc,
                                        const std::string& pin_id) {
  if (!wc || pin_id.empty()) return;
  SetTabLivePageCompanion(wc, pin_id);
  if (auto* pool = browser ? ZanLivePagesPool::Get(browser->GetProfile())
                           : nullptr) {
    pool->RegisterBrowser(browser);
  }
}

bool IsSameOriginLivePageNavigation(const GURL& base_url,
                                    const GURL& target_url) {
  return base_url.is_valid() && target_url.is_valid() &&
         base_url.SchemeIsHTTPOrHTTPS() && target_url.SchemeIsHTTPOrHTTPS() &&
         url::Origin::Create(base_url).IsSameOriginWith(
             url::Origin::Create(target_url));
}

bool CloseLivePageCompanionTab(BrowserWindowInterface* browser,
                               TabStripModel* model,
                               int index,
                               bool unload_requested) {
  if (!model || index < 0 || index >= model->count()) return false;
  content::WebContents* wc = model->GetWebContentsAt(index);
  const std::string pin_id = GetTabLivePageCompanionPinId(wc);
  if (pin_id.empty()) return false;
  Profile* profile = browser ? browser->GetProfile() : nullptr;
  auto* pool = ZanLivePagesPool::GetIfExists(profile);
  const LivePageCloseAction action = ResolveLivePageCloseAction(
      unload_requested, pool != nullptr && !pin_id.empty());
  // Exit fullscreen before DetachWebContentsAtForInsertion clears delegate.
  if (wc->IsFullscreen()) wc->ExitFullscreen(/*will_cause_resize=*/false);
  if (auto split = model->GetSplitForTab(index)) model->RemoveSplit(*split);
  if (model->count() == 1 && !model->closing_all() && profile &&
      ShouldUseEmptyPlaceholderForEmptyBrowser(browser)) {
    auto ph = content::WebContents::Create(
        content::WebContents::CreateParams(profile));
    MarkAsEmptyPlaceholderTab(ph.get());
    model->AppendWebContents(std::move(ph), /*foreground=*/false);
  }
  const int refreshed = model->GetIndexOfWebContents(wc);
  if (refreshed == TabStripModel::kNoTab) return false;
  auto owned = model->DetachWebContentsAtForInsertion(refreshed);
  if (!owned) return false;
  if (auto* h = sessions::SessionTabHelper::FromWebContents(owned.get())) {
    h->SetWindowID(SessionID::InvalidValue());
  }
  const bool keep_excluded = action == LivePageCloseAction::kParkWarmNoOverlay;
  ClearTabLivePageCompanion(owned.get(), keep_excluded);
  if (keep_excluded) {
    pool->RegisterBrowser(browser);
    pool->ParkWarm(pin_id, std::move(owned));
  } else if (pool) {
    pool->ClearMounted(pin_id, owned.get());
    pool->UnloadWarm(pin_id);
  }
  return true;
}

void RestoreLivePageTabToSession(BrowserWindowInterface* browser,
                                 TabStripModel* model,
                                 content::WebContents* wc,
                                 bool already_inserted) {
  if (!browser || !model || !wc) return;
  const int idx = model->GetIndexOfWebContents(wc);
  if (idx == TabStripModel::kNoTab) return;
  auto* helper = sessions::SessionTabHelper::FromWebContents(wc);
  if (helper) helper->SetWindowID(browser->GetSessionID());
  auto* service =
      SessionServiceFactory::GetForProfileIfExisting(browser->GetProfile());
  if (!service) return;
  if (!already_inserted) service->TabInserted(wc);
  service->TabRestored(wc, model->IsTabPinned(idx));
  if (helper) {
    service->SetTabIndexInWindow(browser->GetSessionID(), helper->session_id(),
                                 idx);
  }
  if (model->active_index() == idx) {
    service->SetSelectedTabInWindow(browser->GetSessionID(), idx);
  }
}

void SyncLivePagesFromStoreIfReady(Profile* profile,
                                   bool folders_loaded,
                                   bool profile_matches,
                                   const base::ListValue& folders,
                                   const base::ListValue& pinned_tabs) {
  if (!ShouldSyncLivePagesStoreSnapshot(folders_loaded, profile_matches)) {
    return;
  }
  if (auto* pool = ZanLivePagesPool::GetIfExists(profile)) {
    pool->SyncFromStore(folders, pinned_tabs);
  }
}

bool TransferLivePageCompanionOnReplace(BrowserWindowInterface* browser,
                                        content::WebContents* old_wc,
                                        content::WebContents* new_wc) {
  const std::string pin_id = GetTabLivePageCompanionPinId(old_wc);
  if (pin_id.empty()) return false;
  ClearTabLivePageCompanion(old_wc);
  auto* pool = browser ? ZanLivePagesPool::GetIfExists(browser->GetProfile())
                       : nullptr;
  if (new_wc && new_wc->GetBrowserContext() == old_wc->GetBrowserContext() &&
      pool && pool->enabled() && pool->IsPinInBoundFolder(pin_id)) {
    MarkWebContentsAsLivePageCompanion(browser, new_wc, pin_id);
    pool->NoteMounted(pin_id, ZanLivePagesPool::MountKind::kSplit, browser,
                      new_wc);
    return true;
  }
  if (new_wc) ClearTabLivePageCompanion(new_wc);
  if (pool) pool->ClearMounted(pin_id, old_wc);
  return false;
}

bool HandleLivePageCompanionInserted(BrowserWindowInterface* target_browser,
                                     TabStripModel* model,
                                     content::WebContents* wc) {
  const std::string pin_id = GetTabLivePageCompanionPinId(wc);
  if (pin_id.empty()) return false;
  auto* resolved = ResolveBrowserForModel(target_browser, model);
  if (!resolved || !model) return true;
  if (auto* pool = ZanLivePagesPool::GetIfExists(resolved->GetProfile())) {
    pool->HandleCompanionInserted(resolved, model, wc);
  } else if (!model->closing_all()) {
    PostCleanupOrphanedCompanion(resolved, wc, pin_id, false, true);
  }
  return true;
}

bool HandleLivePageCompanionInvoke(const std::string& method,
                                   base::DictValue* mutable_params,
                                   BrowserWindowInterface* browser,
                                   TabStripModel* model) {
  if (!model) return false;
  if (method == "archiveTab") {
    int idx = model->active_index();
    if (auto id = mutable_params ? mutable_params->FindInt("id")
                                 : std::nullopt) {
      idx = TabStripModel::kNoTab;
      for (int i = 0; i < model->count() && idx == TabStripModel::kNoTab; ++i) {
        auto* wc = model->GetWebContentsAt(i);
        if (wc && sessions::SessionTabHelper::IdForTab(wc).id() == *id) {
          idx = i;
        }
      }
    }
    return idx >= 0 && idx < model->count() &&
           CloseLivePageCompanionTab(browser, model, idx);
  }
  if (method == "clearToday" && mutable_params) {
    if (auto* ids = mutable_params->FindList("ids")) {
      ids->EraseIf([](const base::Value& item) {
        return item.is_int() && IsLivePageCompanionSessionTabId(item.GetInt());
      });
    }
  }
  return false;
}

ZanLivePagesPool::PendingOp::PendingOp() = default;
ZanLivePagesPool::PendingOp::PendingOp(PendingOp&&) = default;
ZanLivePagesPool::PendingOp& ZanLivePagesPool::PendingOp::operator=(
    PendingOp&&) = default;
ZanLivePagesPool::PendingOp::~PendingOp() = default;

ZanLivePagesPool::ZanLivePagesPool(Profile* profile)
    : profile_(profile),
      pressure_reg_(base::MemoryPressureListenerTag::kLruRendererCache, this) {
  if (PrefService* prefs = profile_ ? profile_->GetPrefs() : nullptr;
      prefs && prefs->FindPreference(kLivePagesExplicitlyDisabledPref)) {
    bind_state_.RestoreExplicitlyDisabled(
        prefs->GetBoolean(kLivePagesExplicitlyDisabledPref));
  }
  if (auto* disp = MediaCaptureDevicesDispatcher::GetInstance()) {
    media_indicator_ = disp->GetMediaStreamCaptureIndicator();
    if (media_indicator_) media_obs_.Observe(media_indicator_.get());
  }
}

ZanLivePagesPool::~ZanLivePagesPool() {
  destroying_ = true;
  media_obs_.Reset();
  for (auto& [_, reg] : browsers_) {
    if (reg.model) reg.model->RemoveObserver(this);
  }
  UnloadAllWarm();
}

ZanLivePagesPool* ZanLivePagesPool::Get(Profile* profile) {
  Profile* regular = RegularProfileOrNull(profile, false);
  if (!regular) return nullptr;
  if (auto* existing = GetIfExists(regular)) return existing;
  auto owned = std::make_unique<ZanLivePagesPool>(regular);
  auto* pool = owned.get();
  regular->SetUserData(&kPoolUserDataKey, std::move(owned));
  return pool;
}

ZanLivePagesPool* ZanLivePagesPool::GetIfExists(Profile* profile) {
  Profile* regular = RegularProfileOrNull(profile, true);
  return regular ? static_cast<ZanLivePagesPool*>(
                       regular->GetUserData(&kPoolUserDataKey))
                 : nullptr;
}

bool ZanLivePagesPool::RegisterBrowser(BrowserWindowInterface* browser) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
      !RegularProfileOrNull(browser->GetProfile(), false)) {
    return false;
  }
  if (browsers_.contains(browser)) return true;
  BrowserReg reg;
  reg.close_sub = browser->RegisterBrowserDidClose(base::BindRepeating(
      &ZanLivePagesPool::OnBrowserDidClose, base::Unretained(this)));
  reg.model = browser->GetTabStripModel();
  if (reg.model) reg.model->AddObserver(this);
  browsers_.emplace(browser, std::move(reg));
  return true;
}

void ZanLivePagesPool::HandleCompanionInserted(
    BrowserWindowInterface* target_browser,
    TabStripModel* model,
    content::WebContents* wc) {
  const std::string pin_id = GetTabLivePageCompanionPinId(wc);
  if (pin_id.empty() || !wc || !model || !target_browser ||
      target_browser->GetTabStripModel() != model) {
    return;
  }
  const bool bound = bind_state_.enabled && bound_pin_ids_.contains(pin_id);
  const bool valid = bound && target_browser->GetProfile() == profile_ &&
                     Profile::FromBrowserContext(wc->GetBrowserContext()) ==
                         profile_ &&
                     RegisterBrowser(target_browser);
  if (valid) {
    NoteMounted(pin_id, MountKind::kSplit, target_browser, wc);
  } else {
    ClearMounted(pin_id, wc);
  }
  if (!model->closing_all()) {
    PostCleanupOrphanedCompanion(target_browser, wc, pin_id, valid, !valid);
  }
}

ZanLivePagesPool::BoundPinInfo::BoundPinInfo() = default;
ZanLivePagesPool::BoundPinInfo::BoundPinInfo(std::string id,
                                             std::string u,
                                             std::string t)
    : pin_id(std::move(id)), url(std::move(u)), title(std::move(t)) {}
ZanLivePagesPool::BoundPinInfo::BoundPinInfo(const BoundPinInfo&) = default;
ZanLivePagesPool::BoundPinInfo::BoundPinInfo(BoundPinInfo&&) = default;
ZanLivePagesPool::BoundPinInfo& ZanLivePagesPool::BoundPinInfo::operator=(
    const BoundPinInfo&) = default;
ZanLivePagesPool::BoundPinInfo& ZanLivePagesPool::BoundPinInfo::operator=(
    BoundPinInfo&&) = default;
ZanLivePagesPool::BoundPinInfo::~BoundPinInfo() = default;

void ZanLivePagesPool::SyncFromStore(const base::ListValue& folders,
                                     const base::ListValue& pinned_tabs) {
  SyncFromStoreImpl(folders, pinned_tabs, /*cleanup_losers=*/true,
                    /*from_reload=*/false);
}

void ZanLivePagesPool::SyncFromStoreImpl(const base::ListValue& folders,
                                         const base::ListValue& pinned_tabs,
                                         bool cleanup_losers,
                                         bool from_reload) {
  store_folders_.clear();
  store_pins_by_folder_.clear();
  std::string winner;
  double winner_ts = -1.0;
  std::vector<std::string> live_pages_ids;
  for (const base::Value& item : folders) {
    const auto* dict = item.GetIfDict();
    const auto* id = dict ? dict->FindString("id") : nullptr;
    if (!id || id->empty()) continue;
    StoreFolderMeta meta;
    meta.is_live = IsLiveFolderDictRecord(*dict);
    meta.live_pages = dict->FindBool("livePages").value_or(false);
    meta.updated_at_ms = dict->FindDouble("updated_at_ms").value_or(0.0);
    if (const auto* name = dict->FindString("name")) meta.name = *name;
    if (!meta.is_live && meta.live_pages) {
      live_pages_ids.push_back(*id);
      if (IsBetterLivePagesWinner(meta.updated_at_ms, *id, winner_ts, winner)) {
        winner = *id;
        winner_ts = meta.updated_at_ms;
      }
    }
    store_folders_[*id] = std::move(meta);
  }
  for (const base::Value& item : pinned_tabs) {
    const auto* dict = item.GetIfDict();
    const auto* id = dict ? dict->FindString("id") : nullptr;
    const auto* fid = dict ? dict->FindString("folderId") : nullptr;
    if (!id || id->empty() || !fid || fid->empty()) continue;
    const auto* url = dict->FindString("url");
    const auto* title = dict->FindString("title");
    store_pins_by_folder_[*fid].emplace_back(
        *id, url ? *url : std::string(), title ? *title : std::string());
  }
  if (!pending_write_ || from_reload) {
    bind_state_.ApplyStoreWinner(winner);
  }
  RebuildBoundPinsFromStore();
  if (cleanup_losers && !pending_write_ && !winner.empty() &&
      live_pages_ids.size() >= 2) {
    std::vector<std::string> losers;
    for (const std::string& id : live_pages_ids) {
      if (id != winner) losers.push_back(id);
    }
    if (!losers.empty()) {
      pending_write_ = true;
      WriteFolderFlagsPatch(
          {}, losers, winner,
          base::BindOnce(&ZanLivePagesPool::CommitCleanupWrite,
                         weak_.GetWeakPtr(), losers));
    }
  }
}

void ZanLivePagesPool::BindFolderAsync(const std::string& folder_id,
                                       OpCallback cb) {
  auto it = store_folders_.find(folder_id);
  if (folder_id.empty() || it == store_folders_.end()) {
    std::move(cb).Run(std::string(live_pages_wire::kErrFolderNotFound));
    return;
  }
  if (it->second.is_live) {
    std::move(cb).Run(std::string(live_pages_wire::kErrLiveFolderConflict));
    return;
  }
  const uint64_t intent_seq = bind_state_.CaptureBindIntent();
  if (pending_write_) {
    PendingOp op;
    op.kind = PendingOpKind::kBind;
    op.folder_id = folder_id;
    op.intent_seq = intent_seq;
    op.cb = std::move(cb);
    QueuePendingOp(std::move(op));
    return;
  }
  StartBindWrite(folder_id, intent_seq, std::move(cb));
}

void ZanLivePagesPool::UnbindFolderAsync(bool user_initiated, OpCallback cb) {
  const uint64_t intent_seq = bind_state_.CaptureBindIntent();
  if (pending_write_) {
    PendingOp op;
    op.kind = PendingOpKind::kUnbind;
    op.intent_seq = intent_seq;
    op.user_initiated = user_initiated;
    op.cb = std::move(cb);
    QueuePendingOp(std::move(op));
    return;
  }
  StartUnbindWrite(user_initiated, intent_seq, std::move(cb));
}

void ZanLivePagesPool::SetEnabled(bool enabled) {
  const bool changed = bind_state_.SetEnabled(enabled);
  PersistExplicitlyDisabled();
  if (!changed) return;
  RebuildBoundPinsFromStore();
}

void ZanLivePagesPool::SetCardWidthDip(int width_dip) {
  const int clamped =
      ClampLivePagesCardWidthDip(width_dip, kLivePagesCardMaxWidthDip);
  if (card_width_dip_ == clamped) return;
  card_width_dip_ = clamped;
  NotifyChanged();
}

base::CallbackListSubscription ZanLivePagesPool::RegisterChangedCallback(
    base::RepeatingClosure cb) {
  return changed_callbacks_.Add(std::move(cb));
}

base::CallbackListSubscription
ZanLivePagesPool::RegisterItemStateChangedCallback(base::RepeatingClosure cb) {
  return item_state_callbacks_.Add(std::move(cb));
}

void ZanLivePagesPool::ParkWarm(const std::string& pin_id,
                                std::unique_ptr<content::WebContents> wc) {
  if (pin_id.empty() || !wc) return;
  if (auto* h = sessions::SessionTabHelper::FromWebContents(wc.get())) {
    h->SetWindowID(SessionID::InvalidValue());
  }
  if (browsers_.empty() || !profile_ || profile_->ShutdownStarted()) {
    ClearTabLivePageCompanion(wc.get(), /*keep_session_excluded=*/false);
    wc.reset();
    return;
  }
  if (wc->IsFullscreen()) wc->ExitFullscreen(/*will_cause_resize=*/false);
  ClearTabLivePageCompanion(wc.get(), /*keep_session_excluded=*/true);
  wc->SetDelegate(nullptr);
  wc->WasHidden();
  Entry& entry = entries_[pin_id];
  entry.kind = MountKind::kWarm;
  entry.last_used_seq = ++seq_;
  entry.ClearMount();
  if (entry.warm_contents) {
    ClearTabLivePageCompanion(entry.warm_contents.get(), false);
    entry.warm_contents.reset();
  }
  entry.warm_contents = std::move(wc);
  entry.mounted_observer =
      std::make_unique<MountedObserver>(this, pin_id,
                                        entry.warm_contents.get());
  EnforceWarmLimit(kLivePagesWarmPoolLimit);
  NotifyChanged();
}

std::unique_ptr<content::WebContents> ZanLivePagesPool::TakeWarm(
    const std::string& pin_id) {
  auto it = entries_.find(pin_id);
  if (it == entries_.end() || !it->second.warm_contents) return nullptr;
  it->second.mounted_observer.reset();
  auto wc = std::move(it->second.warm_contents);
  if (!it->second.mounted_contents) entries_.erase(it);
  return wc;
}

void ZanLivePagesPool::NoteMounted(const std::string& pin_id,
                                   MountKind kind,
                                   BrowserWindowInterface* browser,
                                   content::WebContents* wc) {
  if (pin_id.empty() || !wc) return;
  Entry& entry = entries_[pin_id];
  entry.kind = kind;
  entry.last_used_seq = ++seq_;
  entry.mounted_browser =
      (browser && RegisterBrowser(browser)) ? browser : nullptr;
  entry.mounted_contents = wc->GetWeakPtr();
  entry.mounted_observer.reset();
  if (entry.warm_contents && entry.warm_contents.get() != wc) {
    ClearTabLivePageCompanion(entry.warm_contents.get(), false);
  }
  entry.warm_contents.reset();
  entry.mounted_observer = std::make_unique<MountedObserver>(this, pin_id, wc);
  NotifyChanged();
}

void ZanLivePagesPool::ClearMounted(const std::string& pin_id,
                                    const content::WebContents* wc) {
  auto it = entries_.find(pin_id);
  if (it == entries_.end()) return;
  if (!it->second.mounted_contents && it->second.warm_contents) return;
  if (wc && it->second.mounted_contents &&
      it->second.mounted_contents.get() != wc) {
    return;
  }
  it->second.ClearMount();
  if (!it->second.warm_contents) entries_.erase(it);
  NotifyChanged();
}

bool ZanLivePagesPool::UnloadWarm(const std::string& pin_id) {
  auto it = entries_.find(pin_id);
  if (it == entries_.end() || !it->second.warm_contents) return false;
  it->second.mounted_observer.reset();
  ClearTabLivePageCompanion(it->second.warm_contents.get(), false);
  it->second.warm_contents.reset();
  if (!it->second.mounted_contents) entries_.erase(it);
  NotifyChanged();
  return true;
}

void ZanLivePagesPool::UnloadAllWarm() {
  bool removed = false;
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->second.warm_contents) {
      it->second.mounted_observer.reset();
      ClearTabLivePageCompanion(it->second.warm_contents.get(), false);
      it->second.warm_contents.reset();
      removed = true;
    }
    it = !it->second.mounted_contents ? entries_.erase(it) : std::next(it);
  }
  if (removed) NotifyChanged();
}

bool ZanLivePagesPool::HasLiveInstance(const std::string& pin_id) const {
  auto it = entries_.find(pin_id);
  return it != entries_.end() &&
         (it->second.mounted_contents || it->second.warm_contents);
}

BrowserWindowInterface* ZanLivePagesPool::FindMountedBrowser(
    const std::string& pin_id) const {
  auto it = entries_.find(pin_id);
  return (it != entries_.end() && it->second.mounted_contents)
             ? it->second.mounted_browser.get()
             : nullptr;
}

content::WebContents* ZanLivePagesPool::FindMountedContents(
    const std::string& pin_id) const {
  auto it = entries_.find(pin_id);
  if (it == entries_.end()) return nullptr;
  if (it->second.mounted_contents) return it->second.mounted_contents.get();
  return it->second.warm_contents.get();
}

std::optional<ZanLivePagesPool::MountKind> ZanLivePagesPool::GetMountKind(
    const std::string& pin_id) const {
  auto it = entries_.find(pin_id);
  if (it == entries_.end() ||
      (!it->second.mounted_contents && !it->second.warm_contents)) {
    return std::nullopt;
  }
  return it->second.kind;
}

std::optional<std::string_view> ZanLivePagesPool::FindBoundPinUrl(
    const std::string& pin_id) const {
  for (const auto& info : bound_pins_) {
    if (info.pin_id == pin_id) return std::string_view(info.url);
  }
  return std::nullopt;
}

std::optional<std::string_view> ZanLivePagesPool::FindBoundPinTitle(
    const std::string& pin_id) const {
  for (const auto& info : bound_pins_) {
    if (info.pin_id == pin_id) return std::string_view(info.title);
  }
  return std::nullopt;
}

base::ListValue ZanLivePagesPool::BuildItemsSnapshot(
    const std::string& overlay_pin_id,
    const std::string& split_pin_id) const {
  base::ListValue items;
  for (const auto& info : bound_pins_) {
    const bool active_in_overlay =
        !overlay_pin_id.empty() && info.pin_id == overlay_pin_id;
    const bool pinned_in_split =
        !split_pin_id.empty() && info.pin_id == split_pin_id;
    base::DictValue item;
    item.Set("pinId", info.pin_id);
    std::string title = info.title;
    std::string url = info.url;
    std::string state = "cold";
    bool audible = false;
    bool capturing_media = false;
    LivePageUnreadInfo unread;
    if (auto it = entries_.find(info.pin_id); it != entries_.end()) {
      content::WebContents* wc = it->second.mounted_contents
                                     ? it->second.mounted_contents.get()
                                     : it->second.warm_contents.get();
      if (wc) {
        const bool crashed =
            it->second.mounted_observer &&
            it->second.mounted_observer->crashed();
        const bool has_error =
            it->second.mounted_observer &&
            it->second.mounted_observer->has_error();
        if (crashed) {
          state = "crashed";
        } else if (has_error) {
          state = "error";
        } else if (pinned_in_split || it->second.kind == MountKind::kSplit) {
          state = "pinned";
        } else if (active_in_overlay ||
                   it->second.kind == MountKind::kOverlay) {
          state = "floating";
        } else if (wc->IsLoading()) {
          state = "loading";
        } else {
          state = "warm";
        }
        audible = wc->IsCurrentlyAudible();
        capturing_media = IsCapturingMedia(wc);
        const std::string live_title = base::UTF16ToUTF8(wc->GetTitle());
        if (!live_title.empty()) title = live_title;
        const GURL& live_url = wc->GetVisibleURL();
        if (live_url.is_valid()) url = live_url.spec();
        unread = ParseLivePageUnreadFromTitle(title);
      }
    }
    item.Set("url", url);
    item.Set("title", title);
    item.Set("state", state);
    item.Set("audible", audible);
    item.Set("capturingMedia", capturing_media);
    item.Set("unreadCount", unread.count);
    item.Set("hasUnreadDot", unread.has_dot);
    item.Set("activeInOverlay", active_in_overlay);
    item.Set("pinnedInSplit", pinned_in_split);
    items.Append(std::move(item));
  }
  return items;
}

void ZanLivePagesPool::OnSplitTabChanged(const SplitTabChange& change) {
  if (change.type != SplitTabChange::Type::kRemoved) return;
  const auto* removed = change.GetRemovedChange();
  if (!removed || !change.model || change.model->closing_all() ||
      removed->reason() ==
          SplitTabChange::SplitTabRemoveReason::kDetachedToAnotherTabstrip) {
    return;
  }
  BrowserWindowInterface* owner = nullptr;
  for (const auto& [browser, reg] : browsers_) {
    if (reg.model == change.model) owner = browser;
  }
  if (!owner) return;
  for (const auto& [tab, _] : removed->tabs()) {
    content::WebContents* wc = tab ? tab->GetContents() : nullptr;
    const std::string pin_id = GetTabLivePageCompanionPinId(wc);
    if (!wc || pin_id.empty()) continue;
    PostCleanupOrphanedCompanion(owner, wc, pin_id, /*require_unsplit=*/true,
                                 /*unload_requested=*/false);
  }
}

void ZanLivePagesPool::OnTabStripModelDestroyed(TabStripModel* model) {
  for (auto& [_, reg] : browsers_) {
    if (reg.model == model) {
      model->RemoveObserver(this);
      reg.model = nullptr;
    }
  }
}

void ZanLivePagesPool::OnBrowserDidClose(BrowserWindowInterface* browser) {
  if (auto it = browsers_.find(browser); it != browsers_.end()) {
    if (it->second.model) it->second.model->RemoveObserver(this);
    browsers_.erase(it);
  }
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (it->second.mounted_browser == browser) {
      it->second.ClearMount();
      if (!it->second.warm_contents) {
        it = entries_.erase(it);
        continue;
      }
      it->second.kind = MountKind::kWarm;
    }
    ++it;
  }
  if (browsers_.empty()) UnloadAllWarm();
  NotifyChanged();
}

void ZanLivePagesPool::OnIsCapturingVideoChanged(content::WebContents* wc,
                                                 bool) {
  OnMediaCaptureChanged(wc);
}

void ZanLivePagesPool::OnIsCapturingAudioChanged(content::WebContents* wc,
                                                 bool) {
  OnMediaCaptureChanged(wc);
}

void ZanLivePagesPool::OnIsBeingMirroredChanged(content::WebContents* wc,
                                                bool) {
  OnMediaCaptureChanged(wc);
}

void ZanLivePagesPool::OnIsCapturingTabChanged(content::WebContents* wc, bool) {
  OnMediaCaptureChanged(wc);
}

void ZanLivePagesPool::OnIsCapturingWindowChanged(content::WebContents* wc,
                                                  bool) {
  OnMediaCaptureChanged(wc);
}

void ZanLivePagesPool::OnIsCapturingDisplayChanged(content::WebContents* wc,
                                                   bool) {
  OnMediaCaptureChanged(wc);
}

void ZanLivePagesPool::OnMediaCaptureChanged(content::WebContents* wc) {
  if (!wc || destroying_) return;
  for (const auto& [_, entry] : entries_) {
    if (entry.mounted_contents.get() == wc ||
        entry.warm_contents.get() == wc) {
      NotifyItemStateChanged();
      return;
    }
  }
}

void ZanLivePagesPool::RebuildBoundPinsFromStore() {
  bound_pin_ids_.clear();
  bound_pins_.clear();
  bound_folder_name_.clear();
  if (auto nit = store_folders_.find(bind_state_.bound_folder_id);
      !bind_state_.bound_folder_id.empty() && nit != store_folders_.end()) {
    bound_folder_name_ = nit->second.name;
  }
  if (auto it = store_pins_by_folder_.find(bind_state_.bound_folder_id);
      HasActiveBoundFolder() && it != store_pins_by_folder_.end()) {
    bound_pins_ = it->second;
    for (const auto& info : bound_pins_) bound_pin_ids_.insert(info.pin_id);
  }
  std::vector<std::string> tracked;
  for (const auto& [id, _] : entries_) tracked.push_back(id);
  for (const std::string& removed : SelectRemovedLivePagePinIds(
           tracked, {bound_pin_ids_.begin(), bound_pin_ids_.end()})) {
    UnloadWarm(removed);
  }
  std::vector<BrowserWindowInterface*> browsers;
  for (const auto& [browser, _] : browsers_) browsers.push_back(browser);
  for (BrowserWindowInterface* browser : browsers) {
    TabStripModel* model = browser ? browser->GetTabStripModel() : nullptr;
    if (!model) continue;
    for (int i = model->count() - 1; i >= 0; --i) {
      const std::string pid =
          GetTabLivePageCompanionPinId(model->GetWebContentsAt(i));
      if (!pid.empty() && !bound_pin_ids_.contains(pid)) {
        CloseLivePageCompanionTab(browser, model, i, /*unload_requested=*/true);
      }
    }
  }
  if (last_notified_enabled_ != bind_state_.enabled ||
      last_notified_bound_id_ != bind_state_.bound_folder_id ||
      last_notified_folder_name_ != bound_folder_name_ ||
      last_notified_pins_ != bound_pins_) {
    last_notified_enabled_ = bind_state_.enabled;
    last_notified_bound_id_ = bind_state_.bound_folder_id;
    last_notified_folder_name_ = bound_folder_name_;
    last_notified_pins_ = bound_pins_;
    NotifyChanged();
  }
}

void ZanLivePagesPool::QueuePendingOp(PendingOp op) {
  OpCallback superseded;
  if (queued_op_) superseded = std::move(queued_op_->cb);
  queued_op_ = std::move(op);
  if (superseded) {
    std::move(superseded).Run(
        std::string(live_pages_wire::kErrWindowUnavailable));
  }
}

void ZanLivePagesPool::DrainQueuedOp() {
  if (destroying_ || pending_write_ || !queued_op_) return;
  PendingOp op = std::move(*queued_op_);
  queued_op_.reset();
  if (op.kind == PendingOpKind::kBind) {
    StartBindWrite(op.folder_id, op.intent_seq, std::move(op.cb));
  } else {
    StartUnbindWrite(op.user_initiated, op.intent_seq, std::move(op.cb));
  }
}

void ZanLivePagesPool::StartBindWrite(const std::string& folder_id,
                                      uint64_t intent_seq,
                                      OpCallback cb) {
  auto it = store_folders_.find(folder_id);
  if (folder_id.empty() || it == store_folders_.end()) {
    std::move(cb).Run(std::string(live_pages_wire::kErrFolderNotFound));
    return;
  }
  if (it->second.is_live) {
    std::move(cb).Run(std::string(live_pages_wire::kErrLiveFolderConflict));
    return;
  }
  std::vector<std::string> clear_ids;
  for (const auto& [id, meta] : store_folders_) {
    if (id != folder_id &&
        (meta.live_pages || id == bind_state_.bound_folder_id)) {
      clear_ids.push_back(id);
    }
  }
  if (folder_id == bind_state_.bound_folder_id && it->second.live_pages &&
      clear_ids.empty() &&
      (bind_state_.enabled || intent_seq != bind_state_.intent_seq)) {
    std::move(cb).Run({});
    return;
  }
  pending_write_ = true;
  WriteFolderFlagsPatch(
      folder_id, clear_ids, {},
      base::BindOnce(&ZanLivePagesPool::CommitBindWrite, weak_.GetWeakPtr(),
                     folder_id, clear_ids, intent_seq, std::move(cb)));
}

void ZanLivePagesPool::StartUnbindWrite(bool user_initiated,
                                        uint64_t intent_seq,
                                        OpCallback cb) {
  std::vector<std::string> clear_ids;
  for (const auto& [id, meta] : store_folders_) {
    if (meta.live_pages || id == bind_state_.bound_folder_id) {
      clear_ids.push_back(id);
    }
  }
  if (clear_ids.empty()) {
    bind_state_.ApplyUnbindCommit(user_initiated, intent_seq);
    PersistExplicitlyDisabled();
    RebuildBoundPinsFromStore();
    std::move(cb).Run({});
    return;
  }
  pending_write_ = true;
  WriteFolderFlagsPatch(
      {}, clear_ids, {},
      base::BindOnce(&ZanLivePagesPool::CommitUnbindWrite, weak_.GetWeakPtr(),
                     clear_ids, user_initiated, intent_seq, std::move(cb)));
}

void ZanLivePagesPool::WriteFolderFlagsPatch(
    const std::string& bind_folder_id,
    const std::vector<std::string>& clear_folder_ids,
    const std::string& expect_winner_id,
    base::OnceCallback<void(bool, std::string)> cb) {
  const std::string pid =
      profile_ ? profile_->GetBaseName().AsUTF8Unsafe() : std::string();
  if (!ZanSharedStore::IsSafeProfileId(pid)) {
    std::move(cb).Run(false, "invalid_profile");
    return;
  }
  const double now_ms = base::Time::Now().InMillisecondsFSinceUnixEpoch();
  base::ListValue patches;
  if (!bind_folder_id.empty()) {
    base::DictValue fields;
    fields.Set("id", bind_folder_id);
    fields.Set("livePages", true);
    fields.Set("updated_at_ms", now_ms);
    patches.Append(std::move(fields));
  }
  for (const std::string& cid : clear_folder_ids) {
    base::DictValue fields;
    fields.Set("id", cid);
    fields.Set("livePages", false);
    fields.Set("updated_at_ms", now_ms);
    patches.Append(std::move(fields));
  }
  base::DictValue op;
  op.Set("patch", std::move(patches));
  if (!expect_winner_id.empty()) {
    op.Set("expectLivePagesWinnerId", expect_winner_id);
  }
  base::DictValue ops;
  ops.Set("folders", std::move(op));
  base::DictValue patch;
  patch.Set("__ops", std::move(ops));
  ZanSharedStore::GetInstance()->WriteProfile(
      pid, std::move(patch), reinterpret_cast<uintptr_t>(this),
      base::BindOnce(
          [](base::OnceCallback<void(bool, std::string)> done, bool ok,
             uint64_t, std::string error, base::DictValue) {
            std::move(done).Run(ok, std::move(error));
          },
          std::move(cb)));
}

void ZanLivePagesPool::CommitBindWrite(std::string folder_id,
                                       std::vector<std::string> cleared_ids,
                                       uint64_t intent_seq,
                                       OpCallback cb,
                                       bool ok,
                                       std::string error) {
  auto self = weak_.GetWeakPtr();
  if (!ok) {
    std::move(cb).Run(
        error == "folder_not_found"
            ? std::string(live_pages_wire::kErrFolderNotFound)
            : std::string(live_pages_wire::kErrWindowUnavailable));
    if (!self) return;
    ReloadFromStoreAndDrain();
    return;
  }
  for (const std::string& cid : cleared_ids) {
    if (auto cit = store_folders_.find(cid); cit != store_folders_.end()) {
      cit->second.live_pages = false;
    }
  }
  if (auto it = store_folders_.find(folder_id); it != store_folders_.end()) {
    it->second.live_pages = true;
  }
  bind_state_.ApplyBindCommit(folder_id, intent_seq);
  PersistExplicitlyDisabled();
  RebuildBoundPinsFromStore();
  std::move(cb).Run({});
  if (!self) return;
  pending_write_ = false;
  DrainQueuedOp();
}

void ZanLivePagesPool::CommitUnbindWrite(std::vector<std::string> cleared_ids,
                                         bool user_initiated,
                                         uint64_t intent_seq,
                                         OpCallback cb,
                                         bool ok,
                                         std::string error) {
  auto self = weak_.GetWeakPtr();
  const bool single_deleted =
      !ok && error == "folder_not_found" && cleared_ids.size() == 1;
  if (!ok && !single_deleted) {
    std::move(cb).Run(std::string(live_pages_wire::kErrWindowUnavailable));
    if (!self) return;
    ReloadFromStoreAndDrain();
    return;
  }
  for (const std::string& cid : cleared_ids) {
    if (auto cit = store_folders_.find(cid); cit != store_folders_.end()) {
      cit->second.live_pages = false;
    }
  }
  bind_state_.ApplyUnbindCommit(user_initiated, intent_seq);
  PersistExplicitlyDisabled();
  RebuildBoundPinsFromStore();
  std::move(cb).Run({});
  if (!self) return;
  if (!ok) {
    ReloadFromStoreAndDrain();
    return;
  }
  pending_write_ = false;
  DrainQueuedOp();
}

void ZanLivePagesPool::CommitCleanupWrite(std::vector<std::string> cleared_ids,
                                          bool ok,
                                          std::string) {
  if (!ok) {
    ReloadFromStoreAndDrain();
    return;
  }
  for (const std::string& cid : cleared_ids) {
    if (auto cit = store_folders_.find(cid); cit != store_folders_.end()) {
      cit->second.live_pages = false;
    }
  }
  pending_write_ = false;
  DrainQueuedOp();
}

void ZanLivePagesPool::ReloadFromStoreAndDrain() {
  const std::string pid =
      profile_ ? profile_->GetBaseName().AsUTF8Unsafe() : std::string();
  if (!ZanSharedStore::IsSafeProfileId(pid)) {
    pending_write_ = false;
    DrainQueuedOp();
    return;
  }
  ZanSharedStore::GetInstance()->ReadState(
      pid,
      base::BindOnce(
          [](base::WeakPtr<ZanLivePagesPool> self, base::DictValue state) {
            if (!self) return;
            if (state.FindBool("hasProfile").value_or(false)) {
              const auto* prof = state.FindDict("profile");
              const auto* folders = prof ? prof->FindList("folders") : nullptr;
              const auto* pinned =
                  prof ? prof->FindList("pinnedTabs") : nullptr;
              if (folders && pinned) {
                self->SyncFromStoreImpl(*folders, *pinned,
                                        /*cleanup_losers=*/false,
                                        /*from_reload=*/true);
              }
            }
            if (!self) return;
            self->pending_write_ = false;
            self->DrainQueuedOp();
          },
          weak_.GetWeakPtr()));
}

void ZanLivePagesPool::PersistExplicitlyDisabled() {
  if (!profile_ || profile_->ShutdownStarted()) return;
  if (PrefService* prefs = profile_->GetPrefs();
      prefs && prefs->FindPreference(kLivePagesExplicitlyDisabledPref)) {
    prefs->SetBoolean(kLivePagesExplicitlyDisabledPref,
                      bind_state_.explicitly_disabled);
  }
}

void ZanLivePagesPool::EnforceWarmLimit(size_t limit) {
  std::vector<LivePagesPoolEntryInfo> infos;
  for (const auto& [id, entry] : entries_) {
    if (!entry.warm_contents) continue;
    content::WebContents* wc = entry.warm_contents.get();
    infos.push_back({id, entry.last_used_seq, /*is_warm_hidden=*/true,
                     wc->IsCurrentlyAudible(), IsCapturingMedia(wc),
                     HasUserEdits(wc), /*is_fullscreen=*/false});
  }
  for (const std::string& victim : SelectLivePagesEvictions(infos, limit)) {
    UnloadWarm(victim);
  }
}

void ZanLivePagesPool::OnMemoryPressure(base::MemoryPressureLevel level) {
  if (level == base::MEMORY_PRESSURE_LEVEL_CRITICAL) EnforceWarmLimit(0);
  else if (level == base::MEMORY_PRESSURE_LEVEL_MODERATE) EnforceWarmLimit(1);
}

void ZanLivePagesPool::NotifyChanged() {
  if (!destroying_) changed_callbacks_.Notify();
}

void ZanLivePagesPool::NotifyItemStateChanged() {
  if (!destroying_) item_state_callbacks_.Notify();
}

}  // namespace zan
