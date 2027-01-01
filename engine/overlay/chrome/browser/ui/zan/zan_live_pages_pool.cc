#include "chrome/browser/ui/zan/zan_live_pages_pool.h"

#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/media/webrtc/media_capture_devices_dispatcher.h"
#include "chrome/browser/media/webrtc/media_stream_capture_indicator.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "components/performance_manager/public/graph/page_node.h"
#include "components/performance_manager/public/performance_manager.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/sessions/core/session_id.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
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

bool IsLiveFolderRecord(const base::DictValue& dict) {
  const std::string* live = dict.FindString("live");
  return dict.FindDict("live") != nullptr || (live && !live->empty());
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
      : content::WebContentsObserver(wc), pool_(pool),
        pin_id_(std::move(pin_id)) {}

  void WebContentsDestroyed() override {
    const std::string pin_id = pin_id_;
    pool_->ClearMounted(pin_id, web_contents());
  }

 private:
  raw_ptr<ZanLivePagesPool> pool_;
  std::string pin_id_;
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

void SyncLivePagesFromStoreIfReady(Profile* profile,
                                   bool folders_loaded,
                                   bool profile_matches,
                                   const base::ListValue& folders,
                                   const base::ListValue& pinned_tabs) {
  if (!ShouldSyncLivePagesStoreSnapshot(folders_loaded, profile_matches)) return;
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

ZanLivePagesPool::ZanLivePagesPool(Profile* profile)
    : profile_(profile),
      pressure_reg_(base::MemoryPressureListenerTag::kLruRendererCache, this) {}

ZanLivePagesPool::~ZanLivePagesPool() {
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
  const bool bound = enabled_ && bound_pin_ids_.contains(pin_id);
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
    PostCleanupOrphanedCompanion(target_browser, wc, pin_id, valid, !bound);
  }
}

void ZanLivePagesPool::SyncFromStore(const base::ListValue& folders,
                                     const base::ListValue& pinned_tabs) {
  store_folder_is_live_.clear();
  store_pins_by_folder_.clear();
  store_pin_urls_.clear();
  std::string flagged_id;
  for (const base::Value& item : folders) {
    const auto* dict = item.GetIfDict();
    const auto* id = dict ? dict->FindString("id") : nullptr;
    if (!id || id->empty()) continue;
    const bool is_live = IsLiveFolderRecord(*dict);
    store_folder_is_live_[*id] = is_live;
    if (!is_live && dict->FindBool("livePages").value_or(false) &&
        flagged_id.empty()) {
      flagged_id = *id;
    }
  }
  for (const base::Value& item : pinned_tabs) {
    const auto* dict = item.GetIfDict();
    const auto* id = dict ? dict->FindString("id") : nullptr;
    const auto* fid = dict ? dict->FindString("folderId") : nullptr;
    if (id && !id->empty() && fid && !fid->empty()) {
      store_pins_by_folder_[*fid].insert(*id);
      const auto* url = dict->FindString("url");
      store_pin_urls_[*id] = url ? *url : std::string();
    }
  }
  if (!bound_folder_id_.empty()) {
    auto it = store_folder_is_live_.find(bound_folder_id_);
    if (it == store_folder_is_live_.end() || it->second) {
      UnbindFolder(/*user_initiated=*/false);
      return;
    }
  } else if (!explicitly_unbound_ && !flagged_id.empty()) {
    bound_folder_id_ = flagged_id;
    enabled_ = true;
  }
  RebuildBoundPinsFromStore();
}

std::string_view ZanLivePagesPool::BindFolder(const std::string& folder_id) {
  auto it = store_folder_is_live_.find(folder_id);
  if (folder_id.empty() || it == store_folder_is_live_.end()) {
    return live_pages_wire::kErrFolderNotFound;
  }
  if (it->second) return live_pages_wire::kErrLiveFolderConflict;
  bound_folder_id_ = folder_id;
  enabled_ = true;
  explicitly_unbound_ = false;
  RebuildBoundPinsFromStore();
  return {};
}

void ZanLivePagesPool::UnbindFolder(bool user_initiated) {
  explicitly_unbound_ = user_initiated;
  bound_folder_id_.clear();
  SetEnabled(false);
}

void ZanLivePagesPool::SetEnabled(bool enabled) {
  const bool next_enabled = enabled && !bound_folder_id_.empty();
  if (enabled_ == next_enabled) return;
  enabled_ = next_enabled;
  RebuildBoundPinsFromStore();
}

base::CallbackListSubscription ZanLivePagesPool::RegisterChangedCallback(
    base::RepeatingClosure cb) {
  return changed_callbacks_.Add(std::move(cb));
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
  entry.warm_contents = std::move(wc);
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
  entry.mounted_observer = std::make_unique<MountedObserver>(this, pin_id, wc);
  entry.warm_contents.reset();
  NotifyChanged();
}

void ZanLivePagesPool::ClearMounted(const std::string& pin_id,
                                    const content::WebContents* wc) {
  auto it = entries_.find(pin_id);
  if (it == entries_.end()) return;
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
  it->second.warm_contents.reset();
  if (!it->second.mounted_contents) entries_.erase(it);
  return true;
}

void ZanLivePagesPool::UnloadAllWarm() {
  for (auto it = entries_.begin(); it != entries_.end();) {
    it->second.warm_contents.reset();
    it = !it->second.mounted_contents ? entries_.erase(it) : std::next(it);
  }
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
  if (!bound_pin_ids_.contains(pin_id)) return std::nullopt;
  auto it = store_pin_urls_.find(pin_id);
  return it != store_pin_urls_.end() ? std::string_view(it->second)
                                     : std::string_view();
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

void ZanLivePagesPool::RebuildBoundPinsFromStore() {
  bound_pin_ids_.clear();
  if (auto it = store_pins_by_folder_.find(bound_folder_id_);
      enabled_ && !bound_folder_id_.empty() &&
      it != store_pins_by_folder_.end()) {
    bound_pin_ids_ = it->second;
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
  NotifyChanged();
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
  changed_callbacks_.Notify();
}

}  // namespace zan
