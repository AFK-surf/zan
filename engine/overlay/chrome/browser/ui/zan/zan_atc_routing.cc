#include "chrome/browser/ui/zan/zan_atc_routing.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/sessions/session_restore_observer.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "chrome/common/chrome_switches.h"
#include "components/prefs/pref_service.h"
#include "content/public/common/content_switches.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"

namespace zan {

bool RouteLittleZanExternalLinks(Profile* profile, StartupTabs& tabs, const base::CommandLine& command);

namespace {

struct DeferredRestoreAtcItem {
  base::WeakPtr<Profile> fallback_profile;
  StartupTab tab;
  base::CommandLine command;
  AtcRouteDecision decision;
  AtcFallbackCallback fallback;
};

void FlushRestoreAtcQueue(Profile* restored_profile);

struct AtcSessionRestoreObserver : public SessionRestoreObserver {
  void OnProfileSessionRestored(Profile* profile, int, int) override {
    FlushRestoreAtcQueue(profile);
  }
};

struct AtcStoreCache {
  bool loaded = false;
  bool read_in_flight = false;
  bool refresh_needed = false;
  uint64_t epoch = 0;
  std::vector<AtcRule> rules;
  std::vector<AtcSpace> spaces;
  base::CallbackListSubscription subscription;
  std::vector<DeferredRestoreAtcItem> restore_queue;
  AtcSessionRestoreObserver restore_observer;
  bool restore_observer_registered = false;
};

AtcStoreCache& GetAtcStoreCache() {
  static base::NoDestructor<AtcStoreCache> cache;
  return *cache;
}

void PersistAtcMirrorToLocalState(const AtcStoreCache& cache) {
  PrefService* ls = g_browser_process ? g_browser_process->local_state() : nullptr;
  if (!ls || !ls->FindPreference(kAtcRulesCachePref)) return;
  base::DictValue mirror;
  base::ListValue rules_out, spaces_out;
  for (const AtcRule& r : cache.rules) rules_out.Append(SerializeAtcRuleForStore(r, {}));
  for (const AtcSpace& sp : cache.spaces) {
    base::DictValue d;
    d.Set("id", sp.id);
    if (!sp.name.empty()) d.Set("name", sp.name);
    d.Set("profileId", sp.profile_id.empty() ? std::string("Default") : sp.profile_id);
    spaces_out.Append(std::move(d));
  }
  mirror.Set("atcRules", std::move(rules_out));
  mirror.Set("spaces", std::move(spaces_out));
  ls->SetDict(kAtcRulesCachePref, std::move(mirror));
}

void SeedAtcCacheFromLocalStateIfNeeded() {
  AtcStoreCache& c = GetAtcStoreCache();
  if (c.loaded) return;
  PrefService* ls = g_browser_process ? g_browser_process->local_state() : nullptr;
  if (!ls || !ls->FindPreference(kAtcRulesCachePref)) return;
  const base::DictValue& m = ls->GetDict(kAtcRulesCachePref);
  c.spaces = m.FindList("spaces") ? ParseAtcSpacesFromList(*m.FindList("spaces")) : std::vector<AtcSpace>{};
  c.rules = m.FindList("atcRules") ? ParseAtcRulesFromList(*m.FindList("atcRules")) : std::vector<AtcRule>{};
  c.loaded = true;
}

void RefreshAtcCacheAsync();

void OnAtcStoreRead(uint64_t req_epoch, base::DictValue state) {
  AtcStoreCache& c = GetAtcStoreCache();
  c.read_in_flight = false;
  if (req_epoch == c.epoch) {
    const std::string* status = state.FindString("globalStatus");
    if (status && (*status == "ok" || *status == "not_found")) {
      if (const base::DictValue* global = state.FindDict("global")) {
        UpdateAtcCacheFromGlobalDict(*global);
      } else {
        ++c.epoch; c.rules.clear(); c.spaces.clear(); c.loaded = true;
        PersistAtcMirrorToLocalState(c);
      }
    } else {
      ++c.epoch; c.rules.clear(); c.spaces.clear(); c.loaded = false;
      PersistAtcMirrorToLocalState(c);
    }
  }
  if (c.refresh_needed) { c.refresh_needed = false; RefreshAtcCacheAsync(); }
}

void RefreshAtcCacheAsync() {
  AtcStoreCache& c = GetAtcStoreCache();
  auto* store = ZanSharedStore::GetInstance();
  if (!store) return;
  if (c.read_in_flight) { c.refresh_needed = true; return; }
  c.read_in_flight = true;
  store->ReadState("Default", base::BindOnce(&OnAtcStoreRead, c.epoch));
}

void EnsureAtcCacheSubscribed() {
  AtcStoreCache& c = GetAtcStoreCache();
  if (c.subscription) return;
  if (auto* store = ZanSharedStore::GetInstance()) {
    c.subscription = store->RegisterChangeCallback(base::BindRepeating(
        [](uintptr_t, const base::DictValue& payload) {
          const std::string* scope = payload.FindString("scope");
          if (scope && *scope == "profile") return;
          AtcStoreCache& cache = GetAtcStoreCache();
          if (const base::DictValue* data = payload.FindDict("data")) {
            bool touched = false;
            if (const base::ListValue* sp = data->FindList("spaces")) { cache.spaces = ParseAtcSpacesFromList(*sp); touched = true; }
            if (const base::ListValue* rl = data->FindList("atcRules")) { cache.rules = ParseAtcRulesFromList(*rl); touched = true; }
            if (touched) { ++cache.epoch; cache.loaded = true; PersistAtcMirrorToLocalState(cache); }
          }
          RefreshAtcCacheAsync();
        }));
  }
  RefreshAtcCacheAsync();
}

void OpenUrlInFallbackProfile(Profile* target, const StartupTab& tab, const base::CommandLine& command) {
  if (!target || !target->IsRegularProfile() || IsProfileDeletionInFlight(target) || !tab.url.is_valid()) return;
  StartupTabs fallback_tabs{tab};
  if (RouteLittleZanExternalLinks(target, fallback_tabs, command) && fallback_tabs.empty()) return;
  NavigateParams nav_params(target, tab.url, ui::PAGE_TRANSITION_LINK);
  nav_params.disposition = WindowOpenDisposition::kNewForegroundTab;
  nav_params.window_action = NavigateParams::WindowAction::kShowWindow;
  ::Navigate(&nav_params);
}

void InvokeAtcFallback(Profile* fallback_profile, const StartupTab& tab,
                       const base::CommandLine& command, const AtcFallbackCallback& fallback) {
  if (fallback_profile && fallback_profile->IsRegularProfile() && !IsProfileDeletionInFlight(fallback_profile)) {
    if (fallback) { fallback.Run(tab); return; }
    OpenUrlInFallbackProfile(fallback_profile, tab, command);
    return;
  }
  if (!tab.url.is_valid()) return;
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return;
  if (Profile* loaded = pm->GetLastUsedProfileIfLoaded()) { OpenUrlInFallbackProfile(loaded, tab, command); return; }
  const base::FilePath last_dir = pm->GetLastUsedProfileDir();
  if (!last_dir.empty()) {
    pm->LoadProfileByPath(last_dir, /*incognito=*/false,
        base::BindOnce([](StartupTab t, base::CommandLine cmd, Profile* p) { OpenUrlInFallbackProfile(p, t, cmd); }, tab, command));
  }
}

ProfileAttributesEntry* FindProfileEntry(ProfileManager* pm, const std::string& profile_id) {
  if (!pm || profile_id.empty()) return nullptr;
  for (ProfileAttributesEntry* e : pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (e && e->GetPath().BaseName().AsUTF8Unsafe() == profile_id) return e;
  }
  return nullptr;
}

bool HasDisqualifyingAtcSwitch(const base::CommandLine& command) {
  for (const char* flag : {switches::kKioskMode, switches::kOpenInNewWindow, switches::kSameTab,
       switches::kOpenInBackground, switches::kNoStartupWindow, switches::kSilentLaunch,
       switches::kApp, switches::kAppId, switches::kTestType, switches::kEnableAutomation,
       switches::kRemoteDebuggingPort, switches::kRemoteDebuggingPipe}) {
    if (command.HasSwitch(flag)) return true;
  }
  return false;
}

bool OpenUrlInTargetProfileAndSpace(Profile* target_profile, const GURL& url, const std::string& space_id) {
  if (!target_profile || !target_profile->IsRegularProfile() || IsProfileDeletionInFlight(target_profile) ||
      !url.is_valid() || space_id.empty()) return false;
  if (!IsAtcSpaceOwnedByProfile(space_id, target_profile->GetPath().BaseName().AsUTF8Unsafe())) return false;
  base::WeakPtr<BrowserWindowInterface> window;
  BrowserWindowInterface* target = ZanInvarSidebar::PrepareAtcTarget(target_profile, space_id, &window);
  if (!target || !window) return false;
  NavigateParams nav_params(target, url, ui::PAGE_TRANSITION_LINK);
  nav_params.disposition = WindowOpenDisposition::kNewForegroundTab;
  nav_params.window_action = NavigateParams::WindowAction::kNoAction;
  ::Navigate(&nav_params);
  if (!nav_params.navigated_or_inserted_contents) return false;
  if (window && window->GetWindow() && window->GetWindow()->IsMinimized()) window->GetWindow()->Restore();
  if (window && window->GetWindow()) {
    window->GetWindow()->Show();
    if (window && window->GetWindow()) window->GetWindow()->Activate();
  }
  return true;
}

void OpenUrlInLoadedProfile(base::WeakPtr<Profile> fallback_profile, StartupTab tab, base::CommandLine command,
                            std::string space_id, AtcFallbackCallback fallback, Profile* loaded) {
  if (!OpenUrlInTargetProfileAndSpace(loaded, tab.url, space_id)) {
    InvokeAtcFallback(fallback_profile.get(), tab, command, fallback);
  }
}

bool DispatchAtcDecision(Profile* fallback_profile, const StartupTab& tab, const base::CommandLine& command,
                         const AtcRouteDecision& decision, const AtcFallbackCallback& fallback) {
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return false;
  if (fallback_profile && decision.profile_id == fallback_profile->GetPath().BaseName().AsUTF8Unsafe()) {
    return OpenUrlInTargetProfileAndSpace(fallback_profile, tab.url, decision.space_id);
  }
  ProfileAttributesEntry* entry = FindProfileEntry(pm, decision.profile_id);
  if (!entry || IsProfileIdDeletionInFlight(pm, decision.profile_id, entry->GetPath())) return false;
  if (Profile* loaded = pm->GetProfileByPath(entry->GetPath())) {
    return OpenUrlInTargetProfileAndSpace(loaded, tab.url, decision.space_id);
  }
  pm->LoadProfileByPath(entry->GetPath(), /*incognito=*/false,
      base::BindOnce(&OpenUrlInLoadedProfile,
                     fallback_profile ? fallback_profile->GetWeakPtr() : base::WeakPtr<Profile>(),
                     tab, command, decision.space_id, fallback));
  return true;
}

bool CanTargetProfileBeResolved(Profile* fallback_profile, const std::string& profile_id) {
  if (fallback_profile && fallback_profile->GetPath().BaseName().AsUTF8Unsafe() == profile_id) {
    return !IsProfileDeletionInFlight(fallback_profile);
  }
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  ProfileAttributesEntry* entry = FindProfileEntry(pm, profile_id);
  return entry && !IsProfileIdDeletionInFlight(pm, profile_id, entry->GetPath());
}

void FlushRestoreAtcQueue(Profile* restored_profile) {
  AtcStoreCache& c = GetAtcStoreCache();
  std::vector<DeferredRestoreAtcItem> ready, remaining;
  for (DeferredRestoreAtcItem& item : c.restore_queue) {
    Profile* p = item.fallback_profile.get();
    if ((restored_profile && p && p != restored_profile) || (!restored_profile && p && SessionRestore::IsRestoring(p))) {
      remaining.push_back(std::move(item));
    } else {
      ready.push_back(std::move(item));
    }
  }
  c.restore_queue = std::move(remaining);
  if (c.restore_queue.empty() && c.restore_observer_registered) {
    SessionRestore::RemoveObserver(&c.restore_observer);
    c.restore_observer_registered = false;
  }
  for (const DeferredRestoreAtcItem& item : ready) {
    Profile* p = item.fallback_profile.get();
    if (!DispatchAtcDecision(p, item.tab, item.command, item.decision, item.fallback)) {
      InvokeAtcFallback(p, item.tab, item.command, item.fallback);
    }
  }
}

void EnqueueAfterRestore(Profile* profile, const StartupTab& tab, const base::CommandLine& command,
                         AtcRouteDecision decision, AtcFallbackCallback fallback) {
  AtcStoreCache& c = GetAtcStoreCache();
  c.restore_queue.push_back({profile ? profile->GetWeakPtr() : base::WeakPtr<Profile>(),
                             tab, command, std::move(decision), std::move(fallback)});
  if (!c.restore_observer_registered) {
    SessionRestore::AddObserver(&c.restore_observer);
    c.restore_observer_registered = true;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE, base::BindOnce(&FlushRestoreAtcQueue, nullptr));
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

void UpdateAtcCacheFromGlobalDict(const base::DictValue& global) {
  AtcStoreCache& c = GetAtcStoreCache();
  ++c.epoch;
  c.spaces = global.FindList("spaces") ? ParseAtcSpacesFromList(*global.FindList("spaces")) : std::vector<AtcSpace>{};
  c.rules = global.FindList("atcRules") ? ParseAtcRulesFromList(*global.FindList("atcRules")) : std::vector<AtcRule>{};
  c.loaded = true;
  PersistAtcMirrorToLocalState(c);
}

void UpdateAtcRulesFromList(const base::ListValue& rules) {
  AtcStoreCache& c = GetAtcStoreCache();
  ++c.epoch;
  c.rules = ParseAtcRulesFromList(rules);
  PersistAtcMirrorToLocalState(c);
}

bool IsAtcSpaceOwnedByProfile(const std::string& space_id, const std::string& profile_id) {
  if (space_id.empty() || profile_id.empty()) return false;
  const AtcStoreCache& c = GetAtcStoreCache();
  if (!c.loaded) return false;
  for (const AtcSpace& sp : c.spaces) {
    if (sp.id == space_id) return (sp.profile_id.empty() ? std::string("Default") : sp.profile_id) == profile_id;
  }
  return false;
}

std::vector<AtcRule> ParseAtcRulesFromList(const base::ListValue& list) {
  std::vector<AtcRule> out;
  for (const base::Value& item : list) {
    if (out.size() >= kMaxAtcRules) break;
    const base::DictValue* dict = item.GetIfDict();
    const std::string* id = dict ? dict->FindString("id") : nullptr;
    if (!id || id->empty()) continue;
    AtcRule rule;
    rule.id = *id;
    if (const base::Value* v = dict->Find("targetSpaceId")) { if (!v->is_string()) continue; rule.target_space_id = v->GetString(); }
    if (const base::Value* v = dict->Find("targetSpaceName")) { if (!v->is_string()) continue; rule.target_space_name = v->GetString(); }
    if (rule.target_space_id.empty() && rule.target_space_name.empty()) continue;
    if (const base::Value* v = dict->Find("enabled")) { if (!v->is_bool()) continue; rule.enabled = v->GetBool(); }
    std::optional<AtcMatchKind> outer_kind;
    if (const base::Value* mt = dict->Find("matchType")) {
      outer_kind = mt->is_string() ? ParseAtcMatchKind(mt->GetString()) : std::nullopt;
      if (!outer_kind) continue;
    }
    if (const base::Value* sc = dict->Find("sourceComponents")) {
      const base::ListValue* comps = sc->GetIfList();
      if (!comps || comps->empty() || comps->size() > kMaxAtcConditionsPerRule) continue;
      bool ok = true;
      for (const base::Value& comp : *comps) {
        const base::DictValue* cd = comp.GetIfDict();
        const base::DictValue* um = cd ? cd->FindDictByDottedPath("componentType.urlMatch") : nullptr;
        const auto kind = um ? ParseArcComponentKind(um->FindDict("_0")) : std::nullopt;
        const std::string* pat = um ? um->FindString("_1") : nullptr;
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
        for (const base::Value& p : *pats) {
          if (!p.is_string() || !IsValidAtcPattern(p.GetString())) { ok = false; break; }
          rule.conditions.push_back({kind, p.GetString()});
        }
        if (!ok || rule.conditions.empty()) continue;
      } else { continue; }
    }
    out.push_back(std::move(rule));
  }
  return out;
}

std::vector<AtcSpace> ParseAtcSpacesFromList(const base::ListValue& list) {
  std::vector<AtcSpace> out;
  for (const base::Value& item : list) {
    const base::DictValue* dict = item.GetIfDict();
    const std::string* id = dict ? dict->FindString("id") : nullptr;
    if (!id || id->empty()) continue;
    const std::string* name = dict->FindString("name");
    const std::string* pid = dict->FindString("profileId");
    out.push_back({*id, name ? *name : std::string(), (pid && !pid->empty()) ? *pid : std::string("Default")});
  }
  return out;
}

base::DictValue SerializeAtcRuleForSnapshot(const AtcRule& rule) {
  base::DictValue out;
  out.Set("id", rule.id);
  out.Set("targetSpaceId", rule.target_space_id);
  if (!rule.target_space_name.empty()) out.Set("targetSpaceName", rule.target_space_name);
  out.Set("enabled", rule.enabled);
  if (!rule.conditions.empty()) {
    out.Set("matchType", std::string(AtcMatchKindToString(rule.conditions.front().kind)));
    out.Set("pattern", rule.conditions.front().pattern);
  }
  base::ListValue patterns;
  for (const AtcCondition& cond : rule.conditions) patterns.Append(cond.pattern);
  out.Set("patterns", std::move(patterns));
  return out;
}

base::DictValue SerializeAtcRuleForStore(const AtcRule& rule, const std::string& profile_id) {
  base::DictValue out = SerializeAtcRuleForSnapshot(rule);
  out.Set("targetProfileId", profile_id.empty() ? std::string("Default") : profile_id);
  base::ListValue components;
  size_t idx = 0;
  for (const AtcCondition& cond : rule.conditions) {
    base::DictValue match;
    match.Set("_0", base::DictValue().Set(std::string(AtcMatchKindToString(cond.kind)), base::DictValue()));
    match.Set("_1", cond.pattern);
    base::DictValue comp;
    comp.Set("id", rule.id + "-c" + std::to_string(idx++));
    comp.Set("componentType", base::DictValue().Set("urlMatch", std::move(match)));
    components.Append(std::move(comp));
  }
  out.Set("sourceComponents", std::move(components));
  return out;
}

bool RouteAtcExternalLinks(Profile* profile, StartupTabs& tabs, const base::CommandLine& command,
                           bool defer_after_restore, AtcFallbackCallback fallback) {
  if (!profile || !profile->IsRegularProfile() || tabs.empty() || HasDisqualifyingAtcSwitch(command)) return false;
  EnsureAtcCacheSubscribed();
  SeedAtcCacheFromLocalStateIfNeeded();
  const AtcStoreCache& c = GetAtcStoreCache();
  if (c.rules.empty() || c.spaces.empty()) return false;
  std::vector<GURL> direct;
  if (BUILDFLAG(IS_WIN)) {
    for (const auto& arg : command.GetArgs()) {
      GURL url(base::FilePath(arg).AsUTF8Unsafe());
      if (url.is_valid() && url.SchemeIsHTTPOrHTTPS()) direct.push_back(std::move(url));
    }
  }
  return std::erase_if(tabs, [&](const StartupTab& tab) {
           auto it = std::ranges::find(direct, tab.url);
           const bool indirect = tab.is_untrusted_launch || (BUILDFLAG(IS_WIN) && it == direct.end());
           if (!ShouldAllowAtcExternalLink(tab.url.scheme(), indirect, profile->IsRegularProfile(), false)) return false;
           std::optional<AtcRouteDecision> decision = ResolveAtcRoute(tab.url.spec(), c.rules, c.spaces);
           if (!decision || !CanTargetProfileBeResolved(profile, decision->profile_id)) return false;
           if (it != direct.end()) direct.erase(it);
           if (defer_after_restore || SessionRestore::IsRestoring(profile)) {
             EnqueueAfterRestore(profile, tab, command, std::move(*decision), fallback);
             return true;
           }
           return DispatchAtcDecision(profile, tab, command, *decision, fallback);
         }) != 0;
}

}  // namespace zan
