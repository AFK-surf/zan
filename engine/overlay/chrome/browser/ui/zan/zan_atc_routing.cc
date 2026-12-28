#include "chrome/browser/ui/zan/zan_atc_routing.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/command_line.h"
#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/scoped_observation.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/sessions/session_restore_observer.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "chrome/common/chrome_switches.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
#include "components/prefs/pref_service.h"
#include "content/public/common/content_switches.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"

namespace zan {

bool RouteLittleZanExternalLinks(Profile* profile, StartupTabs& tabs, const base::CommandLine& command);

namespace {

constexpr size_t kMaxAtcGlobalJsonBytes = 8 * 1024 * 1024;

struct DeferredRestoreAtcItem {
  base::WeakPtr<Profile> fallback_profile; StartupTab tab; base::CommandLine command; AtcRouteDecision decision;
  std::shared_ptr<AtcOnceDelivery> delivery; std::unique_ptr<ScopedKeepAlive> keep_alive;
  std::unique_ptr<ScopedProfileKeepAlive> profile_keep_alive;
};
struct PendingRecoveryAtcItem { std::shared_ptr<AtcOnceDelivery> delivery; StartupTab tab; base::CommandLine command; };

void FlushRestoreAtcQueue(Profile* restored_profile);
void FlushRecoveryAtcQueue(Profile* added_profile);
void ClearRecoveryAtcQueue();
void RefreshAtcCacheAsync();

struct AtcSessionRestoreObserver : public SessionRestoreObserver {
  void OnProfileSessionRestored(Profile* profile, int, int) override { FlushRestoreAtcQueue(profile); }
};
struct AtcRecoveryProfileObserver : public ProfileManagerObserver {
  void OnProfileAdded(Profile* profile) override { FlushRecoveryAtcQueue(profile); }
  void OnProfileManagerDestroying() override { ClearRecoveryAtcQueue(); }
};
struct AtcStoreCache {
  AtcMirrorState mirror;
  bool local_seed_done = false, read_in_flight = false, refresh_needed = false, restore_observer_registered = false;
  base::CallbackListSubscription subscription;
  AtcAsyncSlotPool slot_pool{kMaxAtcRecoveryQueue};
  std::vector<DeferredRestoreAtcItem> restore_queue;
  AtcBoundedRecoveryQueue<PendingRecoveryAtcItem> recovery_queue;
  AtcSessionRestoreObserver restore_observer;
  AtcRecoveryProfileObserver recovery_observer;
  base::ScopedObservation<ProfileManager, ProfileManagerObserver> pm_obs{&recovery_observer};
};

AtcStoreCache& GetAtcStoreCache() { static base::NoDestructor<AtcStoreCache> cache; return *cache; }

std::unique_ptr<ScopedKeepAlive> TryMakeAtcKeepAlive() {
  if (browser_shutdown::HasShutdownStarted() || browser_shutdown::IsTryingToQuit()) return nullptr;
  return std::make_unique<ScopedKeepAlive>(KeepAliveOrigin::PANEL, KeepAliveRestartOption::DISABLED);
}
std::unique_ptr<ScopedProfileKeepAlive> TryMakeAtcProfileKeepAlive(Profile* profile) {
  if (!profile || !profile->IsRegularProfile() || IsProfileDeletionInFlight(profile)) return nullptr;
  return ScopedProfileKeepAlive::TryAcquire(profile, ProfileKeepAliveOrigin::kBrowserWindow);
}
std::string FindOwnerProfileForRule(const AtcMirrorState& state, const AtcRule& rule) {
  if (!rule.target_space_id.empty()) {
    for (const AtcSpace& sp : state.spaces) if (sp.id == rule.target_space_id && IsValidAtcProfileId(sp.profile_id)) return sp.profile_id;
  }
  if (!rule.target_space_name.empty()) {
    for (const AtcSpace& sp : state.spaces)
      if (!sp.id.empty() && atc_detail::EqualsIgnoreCaseAscii(sp.name, rule.target_space_name) && IsValidAtcProfileId(sp.profile_id)) return sp.profile_id;
  }
  return IsValidAtcProfileId(rule.target_profile_id) ? rule.target_profile_id : std::string();
}
void PersistAtcMirrorToLocalState(const AtcMirrorState& state) {
  PrefService* ls = g_browser_process ? g_browser_process->local_state() : nullptr;
  if (!ls || !ls->FindPreference(kAtcRulesCachePref)) return;
  base::DictValue mirror; base::ListValue rules_out, spaces_out;
  for (const AtcSpace& sp : state.spaces) {
    if (sp.id.empty() || !IsValidAtcProfileId(sp.profile_id)) continue;
    base::DictValue d; d.Set("id", sp.id); if (!sp.name.empty()) d.Set("name", sp.name); d.Set("profileId", sp.profile_id);
    spaces_out.Append(std::move(d));
  }
  for (const AtcRule& r : state.rules) if (const std::string pid = FindOwnerProfileForRule(state, r); IsValidAtcProfileId(pid)) rules_out.Append(SerializeAtcRuleForStore(r, pid));
  mirror.Set("atcRules", std::move(rules_out)); mirror.Set("spaces", std::move(spaces_out)); ls->SetDict(kAtcRulesCachePref, std::move(mirror));
}
void SeedAtcCacheFromLocalStateIfNeeded() {
  AtcStoreCache& c = GetAtcStoreCache();
  if (c.local_seed_done) return;
  PrefService* ls = g_browser_process ? g_browser_process->local_state() : nullptr;
  if (!ls || !ls->FindPreference(kAtcRulesCachePref)) return;
  if (ls->HasPrefPath(kAtcRulesCachePref)) {
    const base::DictValue& m = ls->GetDict(kAtcRulesCachePref); AtcMirrorSnapshot snap;
    if (const base::ListValue* sp = m.FindList("spaces")) snap.spaces = ParseAtcSpacesFromList(*sp);
    if (const base::ListValue* rl = m.FindList("atcRules")) snap.rules = ParseAtcRulesFromList(*rl, true);
    SeedAtcStateFromMirror(c.mirror, std::move(snap), true); c.local_seed_done = true; return;
  }
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return;
  const base::FilePath path = pm->user_data_dir().AppendASCII("Zan").AppendASCII("global.json");
  base::File probe(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid()) {
    if (probe.error_details() == base::File::FILE_ERROR_NOT_FOUND) {
      if (ApplyAtcStoreReadResult(c.mirror, c.mirror.epoch, AtcStoreReadStatus::kNotFound, {}).persist_mirror) PersistAtcMirrorToLocalState(c.mirror);
      c.local_seed_done = true;
    }
    return;
  }
  probe.Close(); std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, kMaxAtcGlobalJsonBytes)) return;
  auto parsed = base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!parsed) return;
  AtcMirrorSnapshot snap;
  if (const base::ListValue* sp = parsed->FindList("spaces")) snap.spaces = ParseAtcSpacesFromList(*sp);
  if (const base::ListValue* rl = parsed->FindList("atcRules")) snap.rules = ParseAtcRulesFromList(*rl);
  if (ApplyAtcStoreReadResult(c.mirror, c.mirror.epoch, AtcStoreReadStatus::kOk, std::move(snap)).persist_mirror) PersistAtcMirrorToLocalState(c.mirror);
  c.local_seed_done = true;
}
void ApplyGlobalRead(uint64_t req_epoch, const std::string* raw_status, const base::DictValue* global) {
  AtcStoreCache& c = GetAtcStoreCache();
  const AtcStoreReadStatus status = raw_status ? ParseAtcStoreReadStatus(*raw_status, global != nullptr) : AtcStoreReadStatus::kError;
  AtcMirrorSnapshot snap;
  if (status == AtcStoreReadStatus::kOk && global) {
    if (const base::ListValue* sp = global->FindList("spaces")) snap.spaces = ParseAtcSpacesFromList(*sp);
    if (const base::ListValue* rl = global->FindList("atcRules")) snap.rules = ParseAtcRulesFromList(*rl);
  }
  if (ApplyAtcStoreReadResult(c.mirror, req_epoch, status, std::move(snap)).persist_mirror) {
    PersistAtcMirrorToLocalState(c.mirror); c.local_seed_done = true;
  }
}
void OnAtcStoreRead(uint64_t req_epoch, base::DictValue state) {
  AtcStoreCache& c = GetAtcStoreCache();
  c.read_in_flight = false;
  ApplyGlobalRead(req_epoch, state.FindString("globalStatus"), state.FindDict("global"));
  if (c.refresh_needed) { c.refresh_needed = false; RefreshAtcCacheAsync(); }
}
void RefreshAtcCacheAsync() {
  AtcStoreCache& c = GetAtcStoreCache();
  auto* store = ZanSharedStore::GetInstance();
  if (!store) return;
  if (c.read_in_flight) { c.refresh_needed = true; return; }
  c.read_in_flight = true;
  store->ReadState("Default", base::BindOnce(&OnAtcStoreRead, c.mirror.epoch));
}
bool TryRescanLiveProfilesForFallback(const std::shared_ptr<AtcOnceDelivery>& delivery,
                                      const StartupTab& tab, const base::CommandLine& command) {
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm || delivery->delivered()) return delivery->delivered();
  if (Profile* last = pm->GetLastUsedProfileIfLoaded(); last && delivery->CompleteOpen(OpenAtcFallbackTabWithGuarantee(last, tab, command))) return true;
  for (Profile* p : pm->GetLoadedProfiles()) if (p && delivery->CompleteOpen(OpenAtcFallbackTabWithGuarantee(p, tab, command))) return true;
  return false;
}
// Releases active keep-alives once parked in passive recovery_queue so shutdown is never blocked.
void HandleExhaustedFallback(std::shared_ptr<AtcOnceDelivery> delivery, const StartupTab& tab,
                             const base::CommandLine& command, std::unique_ptr<ScopedKeepAlive>,
                             std::unique_ptr<ScopedProfileKeepAlive>) {
  if (delivery->delivered() || TryRescanLiveProfilesForFallback(delivery, tab, command)) return;
  if (browser_shutdown::HasShutdownStarted() || browser_shutdown::IsTryingToQuit()) return;
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return;
  AtcStoreCache& c = GetAtcStoreCache();
  if (c.recovery_queue.Push({std::move(delivery), tab, command}) && !c.pm_obs.IsObserving()) c.pm_obs.Observe(pm);
}
void FlushRecoveryAtcQueue(Profile* added_profile) {
  if (!added_profile || !added_profile->IsRegularProfile() || IsProfileDeletionInFlight(added_profile)) return;
  AtcStoreCache& c = GetAtcStoreCache();
  if (c.recovery_queue.empty()) return;
  for (PendingRecoveryAtcItem& item : c.recovery_queue.TakeAll()) {
    if (item.delivery->delivered()) continue;
    if (!item.delivery->CompleteOpen(OpenAtcFallbackTabWithGuarantee(added_profile, item.tab, item.command)) &&
        !browser_shutdown::HasShutdownStarted() && !browser_shutdown::IsTryingToQuit()) c.recovery_queue.Push(std::move(item));
  }
  if (c.recovery_queue.empty() && c.pm_obs.IsObserving()) c.pm_obs.Reset();
}
void ClearRecoveryAtcQueue() { AtcStoreCache& c = GetAtcStoreCache(); c.recovery_queue.Clear(); c.pm_obs.Reset(); }

class AtcPendingAsyncFallback {
 public:
  AtcPendingAsyncFallback(std::shared_ptr<AtcOnceDelivery> delivery, AtcAsyncCandidateQueue<base::FilePath> queue,
                          StartupTab tab, base::CommandLine command, std::unique_ptr<ScopedKeepAlive> ka,
                          std::unique_ptr<ScopedProfileKeepAlive> pka)
      : delivery_(std::move(delivery)), queue_(std::move(queue)), tab_(std::move(tab)), command_(std::move(command)),
        keep_alive_(ka ? std::move(ka) : TryMakeAtcKeepAlive()), profile_keep_alive_(std::move(pka)) {}
  ~AtcPendingAsyncFallback() {
    if (delivery_->delivered() || continued_ || browser_shutdown::HasShutdownStarted() || browser_shutdown::IsTryingToQuit()) return;
    continued_ = true;
    if (queue_.HasRemaining()) {
      auto next = std::make_unique<AtcPendingAsyncFallback>(delivery_, std::move(queue_), tab_, command_, std::move(keep_alive_), std::move(profile_keep_alive_));
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE, base::BindOnce(&AtcPendingAsyncFallback::Start, std::move(next)));
    } else {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&HandleExhaustedFallback, delivery_, tab_, command_, std::move(keep_alive_), std::move(profile_keep_alive_)));
    }
  }
  static void Start(std::unique_ptr<AtcPendingAsyncFallback> self) {
    ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
    if (!pm || self->delivery_->delivered()) return;
    while (auto next_path = self->queue_.TakeNext()) {
      if (next_path->empty() || *next_path == ProfileManager::GetGuestProfilePath() ||
          IsProfileIdDeletionInFlight(pm, next_path->BaseName().AsUTF8Unsafe(), *next_path)) continue;
      if (Profile* loaded = pm->GetProfileByPath(*next_path)) {
        if (self->delivery_->CompleteOpen(OpenAtcFallbackTabWithGuarantee(loaded, self->tab_, self->command_))) return;
        continue;
      }
      pm->LoadProfileByPath(*next_path, /*incognito=*/false,
          base::BindOnce([](std::unique_ptr<AtcPendingAsyncFallback> s, Profile* loaded) {
            if (s->delivery_->CompleteOpen(OpenAtcFallbackTabWithGuarantee(loaded, s->tab_, s->command_))) return;
            s->continued_ = true;
            Start(std::make_unique<AtcPendingAsyncFallback>(
                s->delivery_, std::move(s->queue_), s->tab_, s->command_, std::move(s->keep_alive_), std::move(s->profile_keep_alive_)));
          }, std::move(self)));
      return;
    }
    self->continued_ = true;
    HandleExhaustedFallback(self->delivery_, self->tab_, self->command_, std::move(self->keep_alive_), std::move(self->profile_keep_alive_));
  }
 private:
  std::shared_ptr<AtcOnceDelivery> delivery_;
  AtcAsyncCandidateQueue<base::FilePath> queue_;
  bool continued_ = false; StartupTab tab_; base::CommandLine command_;
  std::unique_ptr<ScopedKeepAlive> keep_alive_; std::unique_ptr<ScopedProfileKeepAlive> profile_keep_alive_;
};

void InvokeAtcFallback(Profile* fallback_profile, const StartupTab& tab, const base::CommandLine& command,
                       std::shared_ptr<AtcOnceDelivery> delivery, std::unique_ptr<ScopedKeepAlive> ka,
                       std::unique_ptr<ScopedProfileKeepAlive> pka) {
  if (!tab.url.is_valid() || delivery->delivered()) return;
  if (!ka) ka = TryMakeAtcKeepAlive();
  if (!pka) pka = TryMakeAtcProfileKeepAlive(fallback_profile);
  std::set<base::FilePath> tried;
  auto try_loaded = [&](Profile* p) -> bool {
    if (!p) return false;
    tried.insert(p->GetPath());
    return delivery->CompleteOpen(OpenAtcFallbackTabWithGuarantee(p, tab, command));
  };
  if (try_loaded(fallback_profile)) return;
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return;
  if (Profile* last = pm->GetLastUsedProfileIfLoaded(); last && !tried.contains(last->GetPath()) && try_loaded(last)) return;
  for (Profile* loaded : pm->GetLoadedProfiles()) if (loaded && !tried.contains(loaded->GetPath()) && try_loaded(loaded)) return;
  AtcAsyncCandidateQueue<base::FilePath> queue; std::set<base::FilePath> queued;
  auto add = [&](const base::FilePath& path) {
    if (path.empty() || path == ProfileManager::GetGuestProfilePath() || tried.contains(path) || queued.contains(path) ||
        IsProfileIdDeletionInFlight(pm, path.BaseName().AsUTF8Unsafe(), path)) return;
    queued.insert(path); queue.candidates.push_back(path);
  };
  add(pm->GetLastUsedProfileDir());
  const auto entries = pm->GetProfileAttributesStorage().GetAllProfilesAttributes();
  for (ProfileAttributesEntry* e : entries) if (e && !e->IsOmitted() && e->GetPath().BaseName().AsUTF8Unsafe() == "Default") add(e->GetPath());
  for (ProfileAttributesEntry* e : entries) if (e && !e->IsOmitted()) add(e->GetPath());
  if (queue.HasRemaining()) AtcPendingAsyncFallback::Start(std::make_unique<AtcPendingAsyncFallback>(std::move(delivery), std::move(queue), tab, command, std::move(ka), std::move(pka)));
  else HandleExhaustedFallback(std::move(delivery), tab, command, std::move(ka), std::move(pka));
}

ProfileAttributesEntry* FindProfileEntry(ProfileManager* pm, const std::string& profile_id) {
  if (!pm || !IsValidAtcProfileId(profile_id)) return nullptr;
  for (ProfileAttributesEntry* e : pm->GetProfileAttributesStorage().GetAllProfilesAttributes())
    if (e && e->GetPath().BaseName().AsUTF8Unsafe() == profile_id) return e;
  return nullptr;
}
bool HasDisqualifyingAtcSwitch(const base::CommandLine& command) {
  for (const char* flag : {switches::kKioskMode, switches::kOpenInNewWindow, switches::kSameTab,
       switches::kOpenInBackground, switches::kNoStartupWindow, switches::kSilentLaunch,
       switches::kApp, switches::kAppId, switches::kTestType, switches::kEnableAutomation,
       switches::kRemoteDebuggingPort, switches::kRemoteDebuggingPipe}) if (command.HasSwitch(flag)) return true;
  return false;
}
bool OpenUrlInTargetProfileAndSpace(Profile* target_profile, const GURL& url, const std::string& space_id) {
  if (!target_profile || !target_profile->IsRegularProfile() || IsProfileDeletionInFlight(target_profile) || !url.is_valid() || space_id.empty()) return false;
  if (!IsAtcSpaceOwnedByProfile(space_id, target_profile->GetPath().BaseName().AsUTF8Unsafe())) return false;
  base::WeakPtr<BrowserWindowInterface> window;
  BrowserWindowInterface* target = ZanInvarSidebar::PrepareAtcTarget(target_profile, space_id, &window);
  if (!target || !window) return false;
  NavigateParams nav_params(target, url, ui::PAGE_TRANSITION_LINK);
  nav_params.disposition = WindowOpenDisposition::kNewForegroundTab; nav_params.window_action = NavigateParams::WindowAction::kNoAction;
  ::Navigate(&nav_params);
  if (!nav_params.navigated_or_inserted_contents) return false;
  if (window && window->GetWindow() && window->GetWindow()->IsMinimized()) window->GetWindow()->Restore();
  if (window && window->GetWindow()) { window->GetWindow()->Show(); if (window && window->GetWindow()) window->GetWindow()->Activate(); }
  return true;
}

class AtcPendingAsyncDelivery {
 public:
  AtcPendingAsyncDelivery(Profile* fallback_profile, StartupTab tab, base::CommandLine command, std::string space_id,
                          std::shared_ptr<AtcOnceDelivery> delivery, std::unique_ptr<ScopedKeepAlive> ka,
                          std::unique_ptr<ScopedProfileKeepAlive> pka)
      : delivery_(std::move(delivery)),
        fallback_profile_(fallback_profile ? fallback_profile->GetWeakPtr() : base::WeakPtr<Profile>()),
        tab_(std::move(tab)), command_(std::move(command)), space_id_(std::move(space_id)),
        keep_alive_(ka ? std::move(ka) : TryMakeAtcKeepAlive()),
        profile_keep_alive_(pka ? std::move(pka) : TryMakeAtcProfileKeepAlive(fallback_profile)) {}
  ~AtcPendingAsyncDelivery() {
    if (!delivery_->delivered() && !fallback_started_ && !browser_shutdown::HasShutdownStarted() && !browser_shutdown::IsTryingToQuit()) {
      fallback_started_ = true;
      InvokeAtcFallback(fallback_profile_.get(), tab_, command_, delivery_, std::move(keep_alive_), std::move(profile_keep_alive_));
    }
  }
  void OnTargetProfileLoaded(Profile* loaded) {
    if (delivery_->CompleteOpen(OpenUrlInTargetProfileAndSpace(loaded, tab_.url, space_id_))) return;
    if (!fallback_started_) {
      fallback_started_ = true;
      InvokeAtcFallback(fallback_profile_.get(), tab_, command_, delivery_, std::move(keep_alive_), std::move(profile_keep_alive_));
    }
  }
 private:
  std::shared_ptr<AtcOnceDelivery> delivery_; bool fallback_started_ = false;
  base::WeakPtr<Profile> fallback_profile_; StartupTab tab_; base::CommandLine command_; std::string space_id_;
  std::unique_ptr<ScopedKeepAlive> keep_alive_; std::unique_ptr<ScopedProfileKeepAlive> profile_keep_alive_;
};

bool DispatchAtcDecision(Profile* fallback_profile, const StartupTab& tab, const base::CommandLine& command,
                         const AtcRouteDecision& decision, std::shared_ptr<AtcOnceDelivery> delivery,
                         std::unique_ptr<ScopedKeepAlive>& ka, std::unique_ptr<ScopedProfileKeepAlive>& pka) {
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm || !IsValidAtcProfileId(decision.profile_id)) return false;
  if (fallback_profile && decision.profile_id == fallback_profile->GetPath().BaseName().AsUTF8Unsafe()) {
    const bool ok = OpenUrlInTargetProfileAndSpace(fallback_profile, tab.url, decision.space_id);
    if (delivery) delivery->CompleteOpen(ok); return ok;
  }
  ProfileAttributesEntry* entry = FindProfileEntry(pm, decision.profile_id);
  if (!entry || IsProfileIdDeletionInFlight(pm, decision.profile_id, entry->GetPath())) return false;
  if (Profile* loaded = pm->GetProfileByPath(entry->GetPath())) {
    const bool ok = OpenUrlInTargetProfileAndSpace(loaded, tab.url, decision.space_id);
    if (delivery) delivery->CompleteOpen(ok); return ok;
  }
  if (!delivery) { auto slot = GetAtcStoreCache().slot_pool.TryReserve(); if (!slot) return false; delivery = std::make_shared<AtcOnceDelivery>(std::move(slot)); }
  auto pending = std::make_unique<AtcPendingAsyncDelivery>(fallback_profile, tab, command, decision.space_id, std::move(delivery), std::move(ka), std::move(pka));
  pm->LoadProfileByPath(entry->GetPath(), /*incognito=*/false,
      base::BindOnce([](std::unique_ptr<AtcPendingAsyncDelivery> d, Profile* p) { d->OnTargetProfileLoaded(p); }, std::move(pending)));
  return true;
}
bool CanTargetProfileBeResolved(Profile* fallback_profile, const std::string& profile_id) {
  if (!IsValidAtcProfileId(profile_id)) return false;
  if (fallback_profile && fallback_profile->GetPath().BaseName().AsUTF8Unsafe() == profile_id) return !IsProfileDeletionInFlight(fallback_profile);
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  ProfileAttributesEntry* entry = FindProfileEntry(pm, profile_id);
  return entry && !IsProfileIdDeletionInFlight(pm, profile_id, entry->GetPath());
}
void FlushRestoreAtcQueue(Profile* restored_profile) {
  AtcStoreCache& c = GetAtcStoreCache();
  std::vector<DeferredRestoreAtcItem> ready, remaining;
  for (DeferredRestoreAtcItem& item : c.restore_queue) {
    Profile* p = item.fallback_profile.get();
    if ((restored_profile && p && p != restored_profile) || (!restored_profile && p && SessionRestore::IsRestoring(p))) remaining.push_back(std::move(item));
    else ready.push_back(std::move(item));
  }
  c.restore_queue = std::move(remaining);
  if (c.restore_queue.empty() && c.restore_observer_registered) { SessionRestore::RemoveObserver(&c.restore_observer); c.restore_observer_registered = false; }
  for (DeferredRestoreAtcItem& item : ready) {
    Profile* p = item.fallback_profile.get();
    if (!DispatchAtcDecision(p, item.tab, item.command, item.decision, item.delivery, item.keep_alive, item.profile_keep_alive)) {
      InvokeAtcFallback(p, item.tab, item.command, std::move(item.delivery), std::move(item.keep_alive), std::move(item.profile_keep_alive));
    }
  }
}
bool EnqueueAfterRestore(Profile* profile, const StartupTab& tab, const base::CommandLine& command, AtcRouteDecision decision) {
  AtcStoreCache& c = GetAtcStoreCache();
  auto slot = c.slot_pool.TryReserve();
  if (!slot) return false;
  c.restore_queue.push_back({profile ? profile->GetWeakPtr() : base::WeakPtr<Profile>(), tab, command, std::move(decision),
                             std::make_shared<AtcOnceDelivery>(std::move(slot)), TryMakeAtcKeepAlive(), TryMakeAtcProfileKeepAlive(profile)});
  if (!c.restore_observer_registered) { SessionRestore::AddObserver(&c.restore_observer); c.restore_observer_registered = true; }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE, base::BindOnce(&FlushRestoreAtcQueue, nullptr));
  return true;
}
std::optional<AtcMatchKind> ParseArcComponentKind(const base::DictValue* spec) {
  if (!spec || spec->size() != 1) return std::nullopt;
  if (spec->FindDict("contains")) return AtcMatchKind::kContains;
  if (spec->FindDict("equals") || spec->FindDict("exact")) return AtcMatchKind::kEquals;
  if (spec->FindDict("domain") || spec->FindDict("host")) return AtcMatchKind::kDomain;
  if (spec->FindDict("prefix") || spec->FindDict("startsWith")) return AtcMatchKind::kPrefix;
  if (spec->FindDict("wildcard") || spec->FindDict("glob")) return AtcMatchKind::kWildcard;
  return std::nullopt;
}

}  // namespace

void EnsureAtcStoreSubscribed() {
  SeedAtcCacheFromLocalStateIfNeeded();
  AtcStoreCache& c = GetAtcStoreCache();
  if (c.subscription) return;
  if (auto* store = ZanSharedStore::GetInstance()) {
    c.subscription = store->RegisterChangeCallback(base::BindRepeating(
        [](uintptr_t, const base::DictValue& payload) {
          const std::string* scope = payload.FindString("scope");
          if (scope && *scope == "profile") return;
          AtcStoreCache& cache = GetAtcStoreCache();
          SeedAtcCacheFromLocalStateIfNeeded();
          if (const base::DictValue* data = payload.FindDict("data")) {
            std::optional<std::vector<AtcSpace>> sp_patch; std::optional<std::vector<AtcRule>> rl_patch;
            if (const base::ListValue* sp = data->FindList("spaces")) sp_patch = ParseAtcSpacesFromList(*sp);
            if (const base::ListValue* rl = data->FindList("atcRules")) rl_patch = ParseAtcRulesFromList(*rl);
            if (ApplyAtcStorageCommit(cache.mirror, std::move(sp_patch), std::move(rl_patch)).persist_mirror) {
              PersistAtcMirrorToLocalState(cache.mirror); cache.local_seed_done = true;
            }
          }
          RefreshAtcCacheAsync();
        }));
  }
  RefreshAtcCacheAsync();
}
uint64_t CurrentAtcCacheEpoch() { return GetAtcStoreCache().mirror.epoch; }
void UpdateAtcCacheFromGlobalRead(uint64_t req_epoch, const std::string& global_status, const base::DictValue* global) {
  ApplyGlobalRead(req_epoch, &global_status, global);
}
void UpdateAtcRulesFromStorageCommit(const base::ListValue& rules) {
  AtcStoreCache& c = GetAtcStoreCache(); SeedAtcCacheFromLocalStateIfNeeded();
  if (ApplyAtcStorageCommit(c.mirror, std::nullopt, ParseAtcRulesFromList(rules)).persist_mirror) {
    PersistAtcMirrorToLocalState(c.mirror); c.local_seed_done = true;
  }
}
bool IsAtcSpaceOwnedByProfile(const std::string& space_id, const std::string& profile_id) {
  const AtcStoreCache& c = GetAtcStoreCache();
  return IsAtcSpaceOwnedByProfilePolicy(c.mirror.spaces, c.mirror.loaded, space_id, profile_id);
}
bool OpenAtcFallbackTabWithGuarantee(Profile* target, const StartupTab& tab, const base::CommandLine& command) {
  if (!target || !target->IsRegularProfile() || IsProfileDeletionInFlight(target) || !tab.url.is_valid()) return false;
  StartupTabs fallback_tabs{tab};
  if (RouteLittleZanExternalLinks(target, fallback_tabs, command) && fallback_tabs.empty()) return true;
  BrowserWindowInterface* browser = nullptr;
  GlobalBrowserCollection::GetInstance()->ForEach([&](BrowserWindowInterface* b) {
    if (b->GetType() != BrowserWindowInterface::TYPE_NORMAL || b->IsDeleteScheduled() || b->GetProfile() != target) return true;
    browser = b; return false;
  }, BrowserCollection::Order::kActivation);
  if (!browser && GetBrowserWindowCreationStatusForProfile(*target) == BrowserWindowInterface::CreationStatus::kOk)
    browser = CreateBrowserWindow(BrowserWindowCreateParams(target, true));
  if (!browser) return false;
  base::WeakPtr<BrowserWindowInterface> wb = browser->GetWeakPtr();
  NavigateParams nav(browser, tab.url, ui::PAGE_TRANSITION_LINK);
  nav.disposition = WindowOpenDisposition::kNewForegroundTab; nav.window_action = NavigateParams::WindowAction::kShowWindow;
  ::Navigate(&nav);
  if (!nav.navigated_or_inserted_contents) return false;
  if (wb && wb->GetWindow()) {
    if (wb->GetWindow()->IsMinimized()) wb->GetWindow()->Restore();
    if (wb && wb->GetWindow()) wb->GetWindow()->Show();
    if (wb && wb->GetWindow()) wb->GetWindow()->Activate();
  }
  return true;
}
std::vector<AtcRule> ParseAtcRulesFromList(const base::ListValue& list, bool require_target_profile_id) {
  std::vector<AtcRule> out;
  for (const base::Value& item : list) {
    if (out.size() >= kMaxAtcRules) break;
    const base::DictValue* dict = item.GetIfDict(); const std::string* id = dict ? dict->FindString("id") : nullptr;
    if (!id || id->empty()) continue;
    AtcRule rule; rule.id = *id;
    if (const base::Value* v = dict->Find("targetSpaceId")) { if (!v->is_string()) continue; rule.target_space_id = v->GetString(); }
    if (const base::Value* v = dict->Find("targetSpaceName")) { if (!v->is_string()) continue; rule.target_space_name = v->GetString(); }
    if (rule.target_space_id.empty() && rule.target_space_name.empty()) continue;
    if (const base::Value* v = dict->Find("targetProfileId")) {
      if (!v->is_string() || !IsValidAtcProfileId(v->GetString()) || !ZanSharedStore::IsSafeProfileId(v->GetString())) continue;
      rule.target_profile_id = v->GetString();
    } else if (require_target_profile_id) continue;
    if (const base::Value* v = dict->Find("enabled")) { if (!v->is_bool()) continue; rule.enabled = v->GetBool(); }
    std::optional<AtcMatchKind> outer_kind;
    if (const base::Value* mt = dict->Find("matchType")) { outer_kind = mt->is_string() ? ParseAtcMatchKind(mt->GetString()) : std::nullopt; if (!outer_kind) continue; }
    if (const base::Value* sc = dict->Find("sourceComponents")) {
      const base::ListValue* comps = sc->GetIfList();
      if (!comps || comps->empty() || comps->size() > kMaxAtcConditionsPerRule) continue;
      bool ok = true;
      for (const base::Value& comp : *comps) {
        const base::DictValue* cd = comp.GetIfDict(); const base::DictValue* um = cd ? cd->FindDictByDottedPath("componentType.urlMatch") : nullptr;
        const auto kind = um ? ParseArcComponentKind(um->FindDict("_0")) : std::nullopt; const std::string* pat = um ? um->FindString("_1") : nullptr;
        if (!kind || !pat || !IsValidAtcPattern(*pat)) { ok = false; break; }
        rule.conditions.push_back({*kind, *pat});
      }
      if (!ok || rule.conditions.empty()) continue;
    } else {
      const AtcMatchKind kind = outer_kind.value_or(AtcMatchKind::kContains);
      if (const base::Value* pv = dict->Find("pattern")) {
        if (!pv->is_string() || !IsValidAtcPattern(pv->GetString())) continue;
        rule.conditions.push_back({kind, pv->GetString()});
      } else if (const base::Value* psv = dict->Find("patterns")) {
        const base::ListValue* pats = psv->GetIfList();
        if (!pats || pats->empty() || pats->size() > kMaxAtcConditionsPerRule) continue;
        bool ok = true;
        for (const base::Value& p : *pats) { if (!p.is_string() || !IsValidAtcPattern(p.GetString())) { ok = false; break; } rule.conditions.push_back({kind, p.GetString()}); }
        if (!ok || rule.conditions.empty()) continue;
      } else continue;
    }
    out.push_back(std::move(rule));
  }
  return out;
}
std::vector<AtcSpace> ParseAtcSpacesFromList(const base::ListValue& list) {
  std::vector<AtcSpace> out;
  for (const base::Value& item : list) {
    const base::DictValue* dict = item.GetIfDict(); const std::string* id = dict ? dict->FindString("id") : nullptr;
    const std::string* pid = dict ? dict->FindString("profileId") : nullptr;
    if (!id || id->empty() || !pid || !IsValidAtcProfileId(*pid) || !ZanSharedStore::IsSafeProfileId(*pid)) continue;
    const std::string* name = dict->FindString("name"); out.push_back({*id, name ? *name : std::string(), *pid});
  }
  return out;
}
base::DictValue SerializeAtcRuleForSnapshot(const AtcRule& rule) {
  base::DictValue out; out.Set("id", rule.id); out.Set("targetSpaceId", rule.target_space_id);
  if (!rule.target_space_name.empty()) out.Set("targetSpaceName", rule.target_space_name);
  out.Set("enabled", rule.enabled);
  if (!rule.conditions.empty()) { out.Set("matchType", std::string(AtcMatchKindToString(rule.conditions.front().kind))); out.Set("pattern", rule.conditions.front().pattern); }
  base::ListValue patterns; for (const AtcCondition& cond : rule.conditions) patterns.Append(cond.pattern);
  out.Set("patterns", std::move(patterns)); return out;
}
base::DictValue SerializeAtcRuleForStore(const AtcRule& rule, const std::string& profile_id) {
  base::DictValue out = SerializeAtcRuleForSnapshot(rule); if (IsValidAtcProfileId(profile_id)) out.Set("targetProfileId", profile_id);
  base::ListValue components; size_t idx = 0;
  for (const AtcCondition& cond : rule.conditions) {
    base::DictValue match; match.Set("_0", base::DictValue().Set(std::string(AtcMatchKindToString(cond.kind)), base::DictValue())); match.Set("_1", cond.pattern);
    base::DictValue comp; comp.Set("id", rule.id + "-c" + std::to_string(idx++)); comp.Set("componentType", base::DictValue().Set("urlMatch", std::move(match)));
    components.Append(std::move(comp));
  }
  out.Set("sourceComponents", std::move(components)); return out;
}
bool RouteAtcExternalLinks(Profile* profile, StartupTabs& tabs, const base::CommandLine& command, bool defer_after_restore) {
  if (!profile || !profile->IsRegularProfile() || tabs.empty() || HasDisqualifyingAtcSwitch(command)) return false;
  EnsureAtcStoreSubscribed();
  const AtcMirrorState& m = GetAtcStoreCache().mirror;
  if (m.rules.empty() || m.spaces.empty()) return false;
  std::vector<GURL> direct;
  if (BUILDFLAG(IS_WIN)) {
    for (const auto& arg : command.GetArgs()) { GURL url(base::FilePath(arg).AsUTF8Unsafe()); if (url.is_valid() && url.SchemeIsHTTPOrHTTPS()) direct.push_back(std::move(url)); }
  }
  return std::erase_if(tabs, [&](const StartupTab& tab) {
           auto it = std::ranges::find(direct, tab.url);
           const bool indirect = tab.is_untrusted_launch || (BUILDFLAG(IS_WIN) && it == direct.end());
           if (!ShouldAllowAtcExternalLink(tab.url.scheme(), indirect, profile->IsRegularProfile(), false)) return false;
           std::optional<AtcRouteDecision> decision = ResolveAtcRoute(tab.url.spec(), m.rules, m.spaces);
           if (!decision || !CanTargetProfileBeResolved(profile, decision->profile_id)) return false;
           if (it != direct.end()) direct.erase(it);
           if (defer_after_restore || SessionRestore::IsRestoring(profile)) return EnqueueAfterRestore(profile, tab, command, std::move(*decision));
           std::unique_ptr<ScopedKeepAlive> ka; std::unique_ptr<ScopedProfileKeepAlive> pka;
           return DispatchAtcDecision(profile, tab, command, *decision, nullptr, ka, pka);
         }) != 0;
}

}  // namespace zan
