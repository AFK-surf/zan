#include "chrome/browser/ui/zan/zan_atc.h"

#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/keep_alive_registry/keep_alive_registry.h"
#include "components/keep_alive_registry/keep_alive_types.h"
#include "components/keep_alive_registry/scoped_keep_alive.h"
#include "components/sessions/content/session_tab_helper.h"
#include "ui/base/base_window.h"
#include "ui/base/mojom/window_open_disposition.mojom.h"
#include "ui/base/page_transition_types.h"
#include "url/origin.h"

namespace zan {

namespace {

ProfileAttributesEntry* FindProfileEntryById(ProfileManager* pm,
                                             const std::string& profile_id) {
  if (!pm || profile_id.empty()) {
    return nullptr;
  }
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (entry && entry->GetPath().BaseName().AsUTF8Unsafe() == profile_id) {
      return entry;
    }
  }
  return nullptr;
}

ProfileAttributesEntry* FindProfileEntryByPath(ProfileManager* pm,
                                               const base::FilePath& path) {
  if (!pm || path.empty()) {
    return nullptr;
  }
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (entry && entry->GetPath() == path) {
      return entry;
    }
  }
  return nullptr;
}

bool IsEligibleTargetEntry(ProfileManager* pm,
                           const ProfileAttributesEntry* entry,
                           const std::string& profile_id) {
  if (!pm || !entry || entry->IsOmitted()) {
    return false;
  }
  const base::FilePath path = entry->GetPath();
  if (path.empty() || path == ProfileManager::GetGuestProfilePath()) {
    return false;
  }
  return !IsProfileIdDeletionInFlight(pm, profile_id, path);
}

bool IsEligibleLoadedProfile(const Profile* profile) {
  return profile && !profile->IsOffTheRecord() && !profile->IsGuestSession() &&
         !IsProfileDeletionInFlight(profile);
}

std::unique_ptr<ScopedKeepAlive> AcquireProcessKeepAlive() {
  if (g_browser_process && g_browser_process->IsShuttingDown()) {
    return nullptr;
  }
  auto* registry = KeepAliveRegistry::GetInstance();
  if (!registry || registry->IsShuttingDown()) {
    return nullptr;
  }
  return std::make_unique<ScopedKeepAlive>(KeepAliveOrigin::PROFILE_MANAGER,
                                           KeepAliveRestartOption::DISABLED);
}

int OpenUrlDirectlyInBrowser(BrowserWindowInterface* browser,
                             const GURL& target_url,
                             bool is_untrusted_launch,
                             bool open_in_background = false) {
  if (!browser || !target_url.is_valid()) {
    return 0;
  }
  const bool has_existing_tabs =
      browser->GetTabStripModel() && !browser->GetTabStripModel()->empty();
  const bool bg = open_in_background && has_existing_tabs;
  NavigateParams params(browser, target_url, ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
  params.disposition = bg ? ui::mojom::WindowOpenDisposition::kNewBackgroundTab
                          : ui::mojom::WindowOpenDisposition::kNewForegroundTab;
  params.tabstrip_add_types =
      bg ? AddTabTypes::ADD_NONE : AddTabTypes::ADD_ACTIVE;
  if (is_untrusted_launch) {
    params.initiator_origin = ::url::Origin();
  }
  Navigate(&params);
  if (ui::BaseWindow* win = browser->GetWindow()) {
    if (bg) {
      if (!win->IsVisible()) {
        win->ShowInactive();
      }
    } else {
      win->Show();
      win->Activate();
    }
  }
  if (params.navigated_or_inserted_contents) {
    return sessions::SessionTabHelper::IdForTab(
               params.navigated_or_inserted_contents)
        .id();
  }
  return 0;
}

}  // namespace

// static
ZanAtcRouter* ZanAtcRouter::GetInstance() {
  static base::NoDestructor<ZanAtcRouter> instance;
  return instance.get();
}

ZanAtcRouter::ZanAtcRouter() = default;
ZanAtcRouter::~ZanAtcRouter() = default;

void ZanAtcRouter::EnsureInitialized() {
  if (initialized_) {
    return;
  }
  initialized_ = true;

  RegisterExternalUrlRouter(base::BindRepeating(
      [](base::WeakPtr<ZanAtcRouter> self, const GURL& url,
         BrowserWindowInterface* source_browser, bool is_untrusted_launch,
         bool open_in_background) {
        return self ? self->TryRouteExternalUrl(url, source_browser,
                                                is_untrusted_launch,
                                                open_in_background)
                    : false;
      },
      weak_factory_.GetWeakPtr()));

  if (auto* store = ZanSharedStore::GetInstance()) {
    store_subscription_ = store->RegisterChangeCallback(base::BindRepeating(
        [](base::WeakPtr<ZanAtcRouter> self, uintptr_t /*origin_id*/,
           const base::DictValue& payload) {
          if (!self) {
            return;
          }
          const std::string* scope = payload.FindString("scope");
          if (scope && *scope == "profile") {
            return;
          }
          if (const base::DictValue* data = payload.FindDict("data")) {
            self->ApplyGlobalPatch(*data, /*replace_missing=*/false);
            if (self->has_initial_load_) {
              // Invalidate any older in-flight read; incremental global patch
              // already carries authoritative lists for every mutated key.
              ++self->read_seq_;
              return;
            }
          }
          self->RefreshFromStore();
        },
        weak_factory_.GetWeakPtr()));
    RefreshFromStore();
  }
}

void ZanAtcRouter::LoadInitialRulesSync() {
  if (has_initial_load_) {
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store) {
    return;
  }
  base::DictValue global;
  const auto status = store->ReadGlobalSync(&global);
  if (status == ZanSharedStore::SyncReadStatus::kOk) {
    has_initial_load_ = true;
    ++read_seq_;
    ApplyGlobalPatch(global, /*replace_missing=*/true);
  } else if (status == ZanSharedStore::SyncReadStatus::kNotFound) {
    has_initial_load_ = true;
    ++read_seq_;
  }
}

void ZanAtcRouter::RefreshFromStore() {
  auto* store = ZanSharedStore::GetInstance();
  if (!store) {
    return;
  }
  const uint64_t seq = ++read_seq_;
  store->ReadState(
      "Default",
      base::BindOnce(&ZanAtcRouter::OnStoreRead, weak_factory_.GetWeakPtr(),
                     seq));
}

void ZanAtcRouter::OnStoreRead(uint64_t seq, base::DictValue state) {
  if (seq != read_seq_) {
    return;
  }
  const std::string* status = state.FindString("globalStatus");
  if (!status || (*status != "ok" && *status != "not_found")) {
    return;
  }
  has_initial_load_ = true;
  if (const base::DictValue* global = state.FindDict("global")) {
    ApplyGlobalPatch(*global, /*replace_missing=*/true);
  }
}

void ZanAtcRouter::ApplyGlobalPatch(const base::DictValue& global,
                                    bool replace_missing) {
  if (const base::ListValue* spaces = global.FindList("spaces")) {
    space_to_profile_.clear();
    for (const base::Value& item : *spaces) {
      const base::DictValue* sp = item.GetIfDict();
      if (!sp) {
        continue;
      }
      const std::string* sid = sp->FindString("id");
      if (!sid || sid->empty()) {
        continue;
      }
      const std::string* pid = sp->FindString("profileId");
      space_to_profile_[*sid] = (pid && !pid->empty()) ? *pid : "Default";
    }
  } else if (replace_missing) {
    space_to_profile_.clear();
  }

  if (const base::ListValue* atc = global.FindList("atcRules")) {
    rules_.clear();
    rules_.reserve(atc->size());
    for (const base::Value& item : *atc) {
      const base::DictValue* dict = item.GetIfDict();
      if (!dict) {
        continue;
      }
      const std::string* pat = dict->FindString("pattern");
      if (!pat || pat->empty()) {
        continue;
      }
      AtcRule rule;
      if (const std::string* id = dict->FindString("id")) {
        rule.id = *id;
      }
      rule.pattern = *pat;
      if (const std::string* sid = dict->FindString("targetSpaceId")) {
        rule.target_space_id = *sid;
      }
      if (const std::string* pid = dict->FindString("targetProfileId")) {
        rule.target_profile_id = *pid;
      }
      rule.enabled = dict->FindBool("enabled").value_or(true);
      rules_.push_back(std::move(rule));
    }
  } else if (replace_missing) {
    rules_.clear();
  }
}

void ZanAtcRouter::RecordPendingRoutedSpace(const BrowserWindowInterface* host,
                                            const std::string& space_id,
                                            const std::string& profile_id,
                                            int tab_id,
                                            bool activate_space) {
  if (!host || space_id.empty()) {
    return;
  }
  if (pending_routed_spaces_.size() >= 16) {
    pending_routed_spaces_.clear();
  }
  pending_routed_spaces_[host] =
      PendingRoutedSpace{space_id, profile_id, tab_id, activate_space};
}

std::optional<PendingRoutedSpace> ZanAtcRouter::TakePendingRoutedSpace(
    const BrowserWindowInterface* host) {
  if (!host) {
    return std::nullopt;
  }
  auto it = pending_routed_spaces_.find(host);
  if (it == pending_routed_spaces_.end()) {
    return std::nullopt;
  }
  PendingRoutedSpace out = std::move(it->second);
  pending_routed_spaces_.erase(it);
  return out;
}

std::optional<AtcRouteTarget> ZanAtcRouter::ResolveRoute(
    const GURL& url) const {
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS() || rules_.empty()) {
    return std::nullopt;
  }
  auto matched_idx = MatchAtcRules(rules_, url.spec());
  if (!matched_idx) {
    return std::nullopt;
  }
  const AtcRule& rule = rules_[*matched_idx];
  std::string profile_id = rule.target_profile_id;
  std::string space_id;
  if (!rule.target_space_id.empty()) {
    if (auto it = space_to_profile_.find(rule.target_space_id);
        it != space_to_profile_.end() && !it->second.empty()) {
      space_id = rule.target_space_id;
      profile_id = it->second;
    }
    // If `target_space_id` no longer exists in `space_to_profile_`, leave
    // `space_id` empty and still route to `rule.target_profile_id`.
  }
  if (profile_id.empty()) {
    profile_id = "Default";
  }
  AtcRouteTarget target;
  target.rule_id = rule.id;
  target.pattern = rule.pattern;
  target.space_id = std::move(space_id);
  target.profile_id = std::move(profile_id);
  return target;
}

bool ZanAtcRouter::TryRouteExternalUrl(const GURL& url,
                                       BrowserWindowInterface* source_browser,
                                       bool is_untrusted_launch,
                                       bool open_in_background) {
  if (g_browser_process && g_browser_process->IsShuttingDown()) {
    return false;
  }
  if (!has_initial_load_) {
    LoadInitialRulesSync();
  }
  auto target = ResolveRoute(url);
  if (!target) {
    return false;
  }
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  ProfileAttributesEntry* entry =
      FindProfileEntryById(pm, target->profile_id);
  if (!IsEligibleTargetEntry(pm, entry, target->profile_id)) {
    return false;
  }

  auto* mgr = ZanWindowGroupManager::GetInstance();
  BrowserWindowInterface* host =
      mgr ? mgr->GetHostForBrowser(source_browser) : nullptr;
  if (!host && mgr) {
    host = mgr->FindAnyHostWindow();
  }

  if (Profile* loaded = pm->GetProfileByPath(entry->GetPath())) {
    if (!IsEligibleLoadedProfile(loaded)) {
      return false;
    }
    if (host && RouteIntoHost(host, loaded, *target, url, is_untrusted_launch,
                              open_in_background)) {
      return true;
    }
    // Zero live host windows (e.g. cold start or macOS Dock 0-window external
    // link) or existing host refused routing: open directly in a new Host
    // window for the target Profile instead of spawning a blank Default window.
    return OpenInNewHostWindow(loaded, *target, url, is_untrusted_launch);
  }

  // Target Profile is valid on disk but not yet loaded in memory: load it
  // asynchronously and consume the URL so no wrong-Profile tab opens. Hold a
  // process keep-alive across the async load (critical on cold start / 0-window
  // launches) and record a fallback profile path so OnTargetProfileLoaded can
  // never silently drop URLs.
  base::FilePath fallback_path;
  if (host && IsEligibleLoadedProfile(host->GetProfile())) {
    fallback_path = host->GetProfile()->GetPath();
  } else if (source_browser &&
             IsEligibleLoadedProfile(source_browser->GetProfile())) {
    fallback_path = source_browser->GetProfile()->GetPath();
  } else {
    fallback_path = pm->GetLastUsedProfileDir();
  }
  pm->LoadProfileByPath(
      entry->GetPath(), /*incognito=*/false,
      base::BindOnce(&ZanAtcRouter::OnTargetProfileLoaded,
                     weak_factory_.GetWeakPtr(), std::move(*target), url,
                     is_untrusted_launch, open_in_background,
                     std::move(fallback_path), AcquireProcessKeepAlive()));
  return true;
}

bool ZanAtcRouter::RouteIntoHost(BrowserWindowInterface* host,
                                 Profile* target_profile,
                                 const AtcRouteTarget& target,
                                 const GURL& url,
                                 bool is_untrusted_launch,
                                 bool open_in_background) {
  auto* mgr = ZanWindowGroupManager::GetInstance();
  if (!mgr || !host || !IsEligibleLoadedProfile(target_profile)) {
    return false;
  }
  ZanWindowGroup* group = mgr->GetOrCreateGroup(host);
  if (!group) {
    return false;
  }
  if (!target.space_id.empty() && !open_in_background) {
    // Pre-notify before tab insertion so legacy default-mode WebUI switches
    // activeSpaceId on the ordered IPC channel before the new tab snapshot.
    space_routed_callbacks_.Notify(host, target.space_id, target.profile_id,
                                   /*tab_id=*/0, /*activate_space=*/true);
  }
  int routed_tab_id = 0;
  if (!group->OpenUrlInProfile(target_profile, url, is_untrusted_launch,
                               open_in_background, &routed_tab_id)) {
    return false;
  }
  if (!target.space_id.empty()) {
    space_routed_callbacks_.Notify(host, target.space_id, target.profile_id,
                                   routed_tab_id,
                                   /*activate_space=*/!open_in_background);
  }
  return true;
}

bool ZanAtcRouter::OpenInNewHostWindow(Profile* target_profile,
                                       const AtcRouteTarget& target,
                                       const GURL& url,
                                       bool is_untrusted_launch) {
  if ((g_browser_process && g_browser_process->IsShuttingDown()) ||
      !IsEligibleLoadedProfile(target_profile) || !url.is_valid()) {
    return false;
  }
  if (GetBrowserWindowCreationStatusForProfile(*target_profile) !=
      BrowserWindowInterface::CreationStatus::kOk) {
    return false;
  }
  BrowserWindowCreateParams params(target_profile, /*from_user_gesture=*/true);
  BrowserWindowInterface* new_host = CreateBrowserWindow(std::move(params));
  if (!new_host || !new_host->GetTabStripModel()) {
    return false;
  }
  const int routed_tab_id = OpenUrlDirectlyInBrowser(
      new_host, url, is_untrusted_launch, /*open_in_background=*/false);
  if (!target.space_id.empty()) {
    RecordPendingRoutedSpace(new_host, target.space_id, target.profile_id,
                             routed_tab_id, /*activate_space=*/true);
    space_routed_callbacks_.Notify(new_host, target.space_id, target.profile_id,
                                   routed_tab_id, /*activate_space=*/true);
  }
  return true;
}

void ZanAtcRouter::OpenFallbackUrl(const GURL& url,
                                   bool is_untrusted_launch,
                                   bool open_in_background,
                                   const base::FilePath& fallback_profile_path,
                                   bool allow_async_reload) {
  if ((g_browser_process && g_browser_process->IsShuttingDown()) ||
      !url.is_valid()) {
    return;
  }
  auto* mgr = ZanWindowGroupManager::GetInstance();
  if (BrowserWindowInterface* surviving_host =
          mgr ? mgr->FindAnyHostWindow() : nullptr) {
    BrowserWindowInterface* visible_browser = surviving_host;
    if (ZanWindowGroup* group = mgr->GetGroupForHost(surviving_host)) {
      if (BrowserWindowInterface* member = group->active_member();
          member && IsEligibleLoadedProfile(member->GetProfile())) {
        visible_browser = member;
      } else if (!open_in_background &&
                 group->active_profile() != surviving_host->GetProfile()) {
        group->ShowProfile(surviving_host->GetProfile(), GURL());
      }
    }
    OpenUrlDirectlyInBrowser(visible_browser, url, is_untrusted_launch,
                             open_in_background);
    return;
  }
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) {
    return;
  }
  auto try_open_for_profile = [&](Profile* candidate) -> bool {
    if (!IsEligibleLoadedProfile(candidate)) {
      return false;
    }
    if (GetBrowserWindowCreationStatusForProfile(*candidate) !=
        BrowserWindowInterface::CreationStatus::kOk) {
      return false;
    }
    BrowserWindowCreateParams params(candidate, /*from_user_gesture=*/true);
    BrowserWindowInterface* new_host = CreateBrowserWindow(std::move(params));
    if (!new_host || !new_host->GetTabStripModel()) {
      return false;
    }
    OpenUrlDirectlyInBrowser(new_host, url, is_untrusted_launch,
                             /*open_in_background=*/false);
    return true;
  };
  if (!fallback_profile_path.empty() &&
      try_open_for_profile(pm->GetProfileByPath(fallback_profile_path))) {
    return;
  }
  if (try_open_for_profile(pm->GetProfileByPath(pm->GetLastUsedProfileDir()))) {
    return;
  }
  for (Profile* loaded : pm->GetLoadedProfiles()) {
    if (try_open_for_profile(loaded)) {
      return;
    }
  }
  if (!allow_async_reload) {
    return;
  }
  // Source Host closed and its Profile unloaded while target load failed:
  // reload an eligible registered fallback Profile from disk so the already-
  // consumed external URL is never silently dropped.
  auto pick_registered_path = [&](const base::FilePath& path) -> base::FilePath {
    if (ProfileAttributesEntry* e = FindProfileEntryByPath(pm, path)) {
      const std::string pid = e->GetPath().BaseName().AsUTF8Unsafe();
      if (IsEligibleTargetEntry(pm, e, pid)) {
        return e->GetPath();
      }
    }
    return base::FilePath();
  };
  base::FilePath reload_path = pick_registered_path(fallback_profile_path);
  if (reload_path.empty()) {
    reload_path = pick_registered_path(pm->GetLastUsedProfileDir());
  }
  if (reload_path.empty()) {
    for (ProfileAttributesEntry* e :
         pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
      if (!e) {
        continue;
      }
      const std::string pid = e->GetPath().BaseName().AsUTF8Unsafe();
      if (IsEligibleTargetEntry(pm, e, pid)) {
        reload_path = e->GetPath();
        break;
      }
    }
  }
  if (!reload_path.empty()) {
    pm->LoadProfileByPath(
        reload_path, /*incognito=*/false,
        base::BindOnce(&ZanAtcRouter::OnFallbackProfileLoaded,
                       weak_factory_.GetWeakPtr(), url, is_untrusted_launch,
                       open_in_background, AcquireProcessKeepAlive()));
  }
}

void ZanAtcRouter::OnTargetProfileLoaded(
    AtcRouteTarget target,
    GURL url,
    bool is_untrusted_launch,
    bool open_in_background,
    base::FilePath fallback_profile_path,
    std::unique_ptr<ScopedKeepAlive> /*keep_alive*/,
    Profile* loaded_profile) {
  if (g_browser_process && g_browser_process->IsShuttingDown()) {
    return;
  }
  if (IsEligibleLoadedProfile(loaded_profile)) {
    auto* mgr = ZanWindowGroupManager::GetInstance();
    BrowserWindowInterface* host = mgr ? mgr->FindAnyHostWindow() : nullptr;
    if (host && RouteIntoHost(host, loaded_profile, target, url,
                              is_untrusted_launch, open_in_background)) {
      return;
    }
    if (OpenInNewHostWindow(loaded_profile, target, url, is_untrusted_launch)) {
      return;
    }
  }
  // Never silently drop a consumed external link if the target Profile failed
  // to load, started deleting, or could not create a window.
  OpenFallbackUrl(url, is_untrusted_launch, open_in_background,
                  fallback_profile_path, /*allow_async_reload=*/true);
}

void ZanAtcRouter::OnFallbackProfileLoaded(
    GURL url,
    bool is_untrusted_launch,
    bool open_in_background,
    std::unique_ptr<ScopedKeepAlive> /*keep_alive*/,
    Profile* loaded_profile) {
  if ((g_browser_process && g_browser_process->IsShuttingDown()) ||
      !url.is_valid()) {
    return;
  }
  if (IsEligibleLoadedProfile(loaded_profile) &&
      GetBrowserWindowCreationStatusForProfile(*loaded_profile) ==
          BrowserWindowInterface::CreationStatus::kOk) {
    BrowserWindowCreateParams params(loaded_profile,
                                     /*from_user_gesture=*/true);
    if (BrowserWindowInterface* new_host =
            CreateBrowserWindow(std::move(params));
        new_host && new_host->GetTabStripModel()) {
      OpenUrlDirectlyInBrowser(new_host, url, is_untrusted_launch,
                               /*open_in_background=*/false);
      return;
    }
  }
  OpenFallbackUrl(url, is_untrusted_launch, open_in_background,
                  base::FilePath(), /*allow_async_reload=*/false);
}

base::CallbackListSubscription ZanAtcRouter::RegisterSpaceRoutedCallback(
    SpaceRoutedCallbackList::CallbackType callback) {
  return space_routed_callbacks_.Add(std::move(callback));
}

}  // namespace zan
