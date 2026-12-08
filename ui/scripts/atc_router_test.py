#!/usr/bin/env python3
"""Production C++20 regression tests for Stage 3B-1 Air Traffic Control (ATC).

Compiles BOTH:
  1. The REAL `zan_atc_matcher.cc` directly (zero mocks) against 45+ security,
     boundary, port, IPv6, backslash, dot-segment, and priority assertions.
  2. The REAL extracted `ZanAtcRouter` production methods from `zan_atc.cc`
     under `-Wall -Wextra -Werror` (and ASan/UBSan on macOS/Linux):
       - Synchronous `ApplyGlobalPatch` (partial global patch preserves sibling
         collections; full read replaces missing keys).
       - Stale `target_space_id` gracefully clears space_id while routing to
         `target_profile_id`.
       - Target Profile guards reject unregistered, `IsOmitted()`, Guest, and
         `IsProfileIdDeletionInFlight()` targets.
       - Live Host + loaded target Profile -> `RouteIntoHost` + `space_routed`
         callback + `is_untrusted_launch` preserved.
       - Zero live Host windows (macOS Dock 0-window) + loaded target Profile ->
         `OpenInNewHostWindow` opens directly in target Profile with
         `is_untrusted_launch` preserved and notifies `space_routed`.
       - Unloaded target Profile -> async `LoadProfileByPath`:
           * live host -> `RouteIntoHost`
           * host closed during load -> `OpenInNewHostWindow`
           * load failed (`nullptr`) with surviving host showing Member ->
             `OpenFallbackUrl` opens in visible active Member (zero dropped URLs)
           * profile became deleting during load with 0 hosts ->
             `OpenFallbackUrl` opens new window in fallback loaded Profile
  3. Production source checks on `zan_shared_store.cc`, `zan_invar_sidebar.cc`,
     and `zan_shell_view.cc` (DeleteSpace ATC re-homing, atomic field patch on
     toggleAtcRule, strict JSON validation, default-mode EnsureInitialized).
"""

from pathlib import Path
from tempfile import TemporaryDirectory
import os
import platform
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
ATC_SRC = (ZAN_DIR / "zan_atc.cc").read_text(encoding="utf-8")
STORE_SRC = (ZAN_DIR / "zan_shared_store.cc").read_text(encoding="utf-8")
SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SHELL_VIEW_SRC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
SHELL_UI_SRC = (ZAN_DIR / "zan_shell_ui.cc").read_text(encoding="utf-8")
HOST_HANDLER_SRC = (ZAN_DIR / "zan_host_handler.cc").read_text(encoding="utf-8")
DATA_SOURCE_SRC = (ZAN_DIR / "zan_shell_data_source.cc").read_text(encoding="utf-8")
PATCHES_SRC = (ROOT / "engine/scripts/apply-patches.mjs").read_text(encoding="utf-8")


def take(source: str, start: str, end: str) -> str:
    idx = source.index(start)
    return source[idx : source.index(end, idx)]


# Verify key production wiring invariants in adjacent Chromium glue files.
assert 'ZanAtcRouter::GetInstance()->EnsureInitialized();' in SHELL_VIEW_SRC, (
    "ZanShellView must initialize ZanAtcRouter in both default and Invar modes"
)
assert 'ZanAtcRouter::GetInstance()->EnsureInitialized();' in SHELL_UI_SRC, (
    "ZanShellUIConfig must register ZanAtcRouter during RegisterChromeWebUIConfigs before StartupBrowserCreator::Start"
)
assert 'MakeCollectionFieldPatch("atcRules", *id, "enabled"' in SIDEBAR_SRC, (
    "toggleAtcRule must use atomic update-only MakeCollectionFieldPatch"
)
assert 'space_profile_mismatch' in SIDEBAR_SRC and 'invalid_target_space' in SIDEBAR_SRC, (
    "createAtcRule must validate JSON types and space/profile ownership"
)
assert 'if (activate_space && !self->cached_spaces_.empty()) {\n                  self->ReconcileActiveSpaceId();\n                }' in SIDEBAR_SRC, (
    "atc_routed_subscription_ must not wipe active_space_id_ before spaces load"
)
assert 'cached_atc_rules_.clear();' in SIDEBAR_SRC and 'if (!is_off_the_record) {\n    for (const base::Value& item : cached_atc_rules_)' in SIDEBAR_SRC, (
    "OTR/Guest sidebar must clear cached_atc_rules_ and emit empty atcRules in BuildSnapshot"
)
assert 'if (!host_is_private) {' in SIDEBAR_SRC, (
    "deleteSpace broadcast must not cache regular atcRules into OTR/Guest sidebar"
)
assert 'atc->RegisterSpaceRoutedCallback(' in HOST_HANDLER_SRC and 'atc->TakePendingRoutedSpace(' in HOST_HANDLER_SRC, (
    "default-mode ZanHostHandler must honor ATC targetSpaceId"
)
assert "type === 'atcSpaceRouted'" in DATA_SOURCE_SRC, (
    "zan_shell_data_source.cc must forward atcSpaceRouted to legacy shell without React changes"
)
assert 'rd->Set("targetSpaceId", fallback_space_id);' in STORE_SRC, (
    "DeleteSpaceOnIo must re-home ATC rules targeting the deleted Space"
)

ROUTER_METHODS = (
    take(ATC_SRC, "void ZanAtcRouter::LoadInitialRulesSync(", "void ZanAtcRouter::RefreshFromStore(")
    + "\n"
    + take(ATC_SRC, "void ZanAtcRouter::ApplyGlobalPatch(", "bool ZanAtcRouter::TryRouteExternalUrl(")
    + "\n"
    + take(ATC_SRC, "bool ZanAtcRouter::TryRouteExternalUrl(", "base::CallbackListSubscription ZanAtcRouter::RegisterSpaceRoutedCallback(")
)

DETERMINE_PATCH_SNIPPET = take(
    PATCHES_SRC,
    "  // ZAN_ATC_EXTERNAL_LINKS_V2: Route ONLY true external command-line HTTP(S)",
    "  // Return immediately if we start an async restore",
)

MAC_PATCH_SNIPPET = take(
    PATCHES_SRC,
    "  // ZAN_ATC_MAC_OPEN_URLS_V1: Route matching external HTTP(S) links BEFORE",
    "  int startupIndex = TabStripModel::kNoTab;",
)

HARNESS_CODE = (
    r"""
#include "chrome/browser/ui/zan/zan_atc_matcher.h"

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace base {

class FilePath {
 public:
  FilePath() = default;
  explicit FilePath(std::string p) : path_(std::move(p)) {}
  bool empty() const { return path_.empty(); }
  FilePath BaseName() const {
    auto slash = path_.rfind('/');
    return FilePath(slash == std::string::npos ? path_ : path_.substr(slash + 1));
  }
  const std::string& AsUTF8Unsafe() const { return path_; }
  bool operator==(const FilePath& o) const = default;

 private:
  std::string path_;
};

class Value;
class DictValue;
class ListValue {
 public:
  ListValue();
  ListValue(const ListValue&);
  ListValue(ListValue&&) noexcept;
  ListValue& operator=(const ListValue&);
  ListValue& operator=(ListValue&&) noexcept;
  ~ListValue();
  void Append(Value v);
  size_t size() const;
  std::vector<Value>::const_iterator begin() const;
  std::vector<Value>::const_iterator end() const;

 private:
  std::vector<Value> items_;
};

class DictValue {
 public:
  void clear() { map_.clear(); }
  void Set(std::string k, std::string v);
  void Set(std::string k, bool v);
  void Set(std::string k, ListValue v);
  const std::string* FindString(const std::string& k) const;
  std::optional<bool> FindBool(const std::string& k) const;
  const ListValue* FindList(const std::string& k) const;

 private:
  std::map<std::string, std::shared_ptr<Value>> map_;
};

class Value {
 public:
  using Storage = std::variant<std::monostate, bool, std::string, DictValue, ListValue>;
  Value() = default;
  explicit Value(bool b) : v_(b) {}
  explicit Value(std::string s) : v_(std::move(s)) {}
  explicit Value(DictValue d) : v_(std::move(d)) {}
  explicit Value(ListValue l) : v_(std::move(l)) {}
  const DictValue* GetIfDict() const { return std::get_if<DictValue>(&v_); }
  const std::string* GetIfString() const { return std::get_if<std::string>(&v_); }
  const bool* GetIfBool() const { return std::get_if<bool>(&v_); }
  const ListValue* GetIfList() const { return std::get_if<ListValue>(&v_); }

 private:
  Storage v_;
};

inline ListValue::ListValue() = default;
inline ListValue::ListValue(const ListValue&) = default;
inline ListValue::ListValue(ListValue&&) noexcept = default;
inline ListValue& ListValue::operator=(const ListValue&) = default;
inline ListValue& ListValue::operator=(ListValue&&) noexcept = default;
inline ListValue::~ListValue() = default;
inline void ListValue::Append(Value v) { items_.push_back(std::move(v)); }
inline size_t ListValue::size() const { return items_.size(); }
inline std::vector<Value>::const_iterator ListValue::begin() const { return items_.begin(); }
inline std::vector<Value>::const_iterator ListValue::end() const { return items_.end(); }
inline void DictValue::Set(std::string k, std::string v) {
  map_[std::move(k)] = std::make_shared<Value>(std::move(v));
}
inline void DictValue::Set(std::string k, bool v) {
  map_[std::move(k)] = std::make_shared<Value>(v);
}
inline void DictValue::Set(std::string k, ListValue v) {
  map_[std::move(k)] = std::make_shared<Value>(std::move(v));
}
inline const std::string* DictValue::FindString(const std::string& k) const {
  auto it = map_.find(k);
  return (it != map_.end() && it->second) ? it->second->GetIfString() : nullptr;
}
inline std::optional<bool> DictValue::FindBool(const std::string& k) const {
  auto it = map_.find(k);
  if (it != map_.end() && it->second) {
    if (const bool* b = it->second->GetIfBool()) return *b;
  }
  return std::nullopt;
}
inline const ListValue* DictValue::FindList(const std::string& k) const {
  auto it = map_.find(k);
  return (it != map_.end() && it->second) ? it->second->GetIfList() : nullptr;
}

template <typename K, typename V>
using flat_map = std::map<K, V>;

template <typename T>
struct WeakPtr {
  T* ptr = nullptr;
  explicit operator bool() const { return ptr != nullptr; }
  T* operator->() const { return ptr; }
};

template <typename T>
class WeakPtrFactory {
 public:
  explicit WeakPtrFactory(T* owner) : owner_(owner) {}
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{owner_}; }

 private:
  T* owner_;
};

template <typename Fn, typename Obj, typename... Args>
auto BindOnce(Fn fn, WeakPtr<Obj> self, Args&&... args) {
  auto state = std::make_shared<std::tuple<std::decay_t<Args>...>>(
      std::forward<Args>(args)...);
  return [fn, self, state = std::move(state)](auto&&... call_args) mutable {
    if (!self) return;
    auto local = std::move(state);
    std::apply(
        [&](auto&&... bound) {
          (self.ptr->*fn)(std::forward<decltype(bound)>(bound)...,
                          std::forward<decltype(call_args)>(call_args)...);
        },
        std::move(*local));
  };
}

}  // namespace base

class GURL {
 public:
  GURL() = default;
  explicit GURL(std::string s) : spec_(std::move(s)) {}
  bool is_valid() const { return !spec_.empty() && spec_.find("://") != std::string::npos; }
  bool SchemeIsHTTPOrHTTPS() const {
    return spec_.rfind("https://", 0) == 0 || spec_.rfind("http://", 0) == 0;
  }
  const std::string& spec() const { return spec_; }

 private:
  std::string spec_;
};

struct Profile {
  base::FilePath path;
  bool otr = false;
  bool guest = false;
  bool deleting = false;
  bool allow_window_creation = true;
  const base::FilePath& GetPath() const { return path; }
  bool IsOffTheRecord() const { return otr; }
  bool IsGuestSession() const { return guest; }
};

struct ProfileAttributesEntry {
  base::FilePath path;
  bool omitted = false;
  const base::FilePath& GetPath() const { return path; }
  bool IsOmitted() const { return omitted; }
};

struct ProfileAttributesStorage {
  std::vector<ProfileAttributesEntry*> entries;
  const std::vector<ProfileAttributesEntry*>& GetAllProfilesAttributes() const {
    return entries;
  }
};

struct PendingLoad {
  base::FilePath path;
  std::function<void(Profile*)> cb;
};

struct ProfileManager {
  ProfileAttributesStorage storage;
  std::map<std::string, Profile*> loaded;
  base::FilePath last_used_dir;
  std::vector<PendingLoad> pending_loads;

  static base::FilePath GetGuestProfilePath() { return base::FilePath("/u/Guest Profile"); }
  ProfileAttributesStorage& GetProfileAttributesStorage() { return storage; }
  Profile* GetProfileByPath(const base::FilePath& p) const {
    auto it = loaded.find(p.AsUTF8Unsafe());
    return it != loaded.end() ? it->second : nullptr;
  }
  base::FilePath GetLastUsedProfileDir() const { return last_used_dir; }
  std::vector<Profile*> GetLoadedProfiles() const {
    std::vector<Profile*> out;
    for (const auto& [k, v] : loaded) out.push_back(v);
    return out;
  }
  void LoadProfileByPath(const base::FilePath& p, bool /*incognito*/,
                         std::function<void(Profile*)> cb) {
    pending_loads.push_back(PendingLoad{p, std::move(cb)});
  }
};

struct BrowserProcess {
  ProfileManager* pm = nullptr;
  bool shutting_down = false;
  ProfileManager* profile_manager() const { return pm; }
  bool IsShuttingDown() const { return shutting_down; }
};
BrowserProcess* g_browser_process = nullptr;

struct TabStripModel {
  std::vector<std::string> urls;
};

struct BrowserWindowInterface {
  enum class CreationStatus { kOk, kErrorProfileUnsuitable };
  Profile* profile = nullptr;
  TabStripModel model;
  bool shown = false;
  Profile* GetProfile() const { return profile; }
  TabStripModel* GetTabStripModel() { return &model; }
};

struct BrowserWindowCreateParams {
  Profile* profile;
  bool from_user_gesture;
  BrowserWindowCreateParams(Profile* p, bool ug) : profile(p), from_user_gesture(ug) {}
};

struct OpenedNav {
  BrowserWindowInterface* browser;
  std::string url;
  bool untrusted;
  bool open_in_background;
};
std::vector<OpenedNav> g_direct_opens;
std::vector<std::unique_ptr<BrowserWindowInterface>> g_created_hosts;
bool g_force_create_window_fail = false;
int g_next_tab_id = 100;
int g_live_keep_alives = 0;
int g_total_keep_alives = 0;

struct ScopedKeepAlive {
  ScopedKeepAlive() { ++g_live_keep_alives; ++g_total_keep_alives; }
  ~ScopedKeepAlive() { --g_live_keep_alives; }
};

std::unique_ptr<ScopedKeepAlive> AcquireProcessKeepAlive() {
  if (g_browser_process && g_browser_process->IsShuttingDown()) return nullptr;
  return std::make_unique<ScopedKeepAlive>();
}

BrowserWindowInterface::CreationStatus GetBrowserWindowCreationStatusForProfile(
    const Profile& profile) {
  return profile.allow_window_creation
             ? BrowserWindowInterface::CreationStatus::kOk
             : BrowserWindowInterface::CreationStatus::kErrorProfileUnsuitable;
}

BrowserWindowInterface* CreateBrowserWindow(BrowserWindowCreateParams params) {
  if (g_force_create_window_fail || !params.profile) return nullptr;
  auto b = std::make_unique<BrowserWindowInterface>();
  b->profile = params.profile;
  auto* raw = b.get();
  g_created_hosts.push_back(std::move(b));
  return raw;
}

namespace zan {

std::set<std::string> g_deleting_profile_ids;

bool IsProfileIdDeletionInFlight(ProfileManager* /*pm*/,
                                 const std::string& profile_id,
                                 const base::FilePath& /*profile_path*/) {
  return g_deleting_profile_ids.contains(profile_id);
}

bool IsProfileDeletionInFlight(const Profile* profile) {
  if (!profile) return false;
  return profile->deleting ||
         g_deleting_profile_ids.contains(profile->GetPath().BaseName().AsUTF8Unsafe());
}

struct ZanSharedStore {
  enum class SyncReadStatus { kOk, kNotFound, kError };
  static ZanSharedStore* instance;
  static ZanSharedStore* GetInstance() { return instance; }
  SyncReadStatus sync_status = SyncReadStatus::kNotFound;
  base::DictValue sync_global;
  int sync_reads = 0;
  SyncReadStatus ReadGlobalSync(base::DictValue* out) {
    ++sync_reads;
    if (sync_status == SyncReadStatus::kOk && out) {
      *out = sync_global;
    }
    return sync_status;
  }
};
ZanSharedStore* ZanSharedStore::instance = nullptr;

ProfileAttributesEntry* FindProfileEntryById(ProfileManager* pm,
                                             const std::string& profile_id) {
  if (!pm || profile_id.empty()) return nullptr;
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
  if (!pm || path.empty()) return nullptr;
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
  if (!pm || !entry || entry->IsOmitted()) return false;
  const base::FilePath path = entry->GetPath();
  if (path.empty() || path == ProfileManager::GetGuestProfilePath()) return false;
  return !IsProfileIdDeletionInFlight(pm, profile_id, path);
}

bool IsEligibleLoadedProfile(const Profile* profile) {
  return profile && !profile->IsOffTheRecord() && !profile->IsGuestSession() &&
         !IsProfileDeletionInFlight(profile);
}

int OpenUrlDirectlyInBrowser(BrowserWindowInterface* browser,
                             const GURL& url,
                             bool is_untrusted_launch,
                             bool open_in_background = false) {
  if (!browser || !url.is_valid()) return 0;
  browser->model.urls.push_back(url.spec());
  browser->shown = !open_in_background;
  g_direct_opens.push_back(OpenedNav{browser, url.spec(), is_untrusted_launch, open_in_background});
  return ++g_next_tab_id;
}

struct GroupOpenRecord {
  BrowserWindowInterface* host;
  Profile* target_profile;
  std::string url;
  bool untrusted;
  bool open_in_background;
  int tab_id;
};
std::vector<GroupOpenRecord> g_group_opens;

struct ZanWindowGroup {
  BrowserWindowInterface* host = nullptr;
  Profile* active_prof = nullptr;
  BrowserWindowInterface* active_mem = nullptr;
  bool fail_open = false;

  Profile* active_profile() const { return active_prof; }
  BrowserWindowInterface* active_member() const { return active_mem; }
  bool ShowProfile(Profile* p, const GURL&) {
    active_prof = p;
    if (host && p == host->GetProfile()) active_mem = nullptr;
    return true;
  }
  bool OpenUrlInProfile(Profile* target_profile,
                        const GURL& url,
                        bool is_untrusted_launch,
                        bool open_in_background = false,
                        int* out_tab_id = nullptr) {
    if (fail_open) return false;
    if (!open_in_background) {
      active_prof = target_profile;
    }
    const int tid = ++g_next_tab_id;
    if (out_tab_id) *out_tab_id = tid;
    g_group_opens.push_back(
        GroupOpenRecord{host, target_profile, url.spec(), is_untrusted_launch, open_in_background, tid});
    return true;
  }
};

struct ZanWindowGroupManager {
  static ZanWindowGroupManager* instance;
  static ZanWindowGroupManager* GetInstance() { return instance; }

  BrowserWindowInterface* any_host = nullptr;
  std::map<BrowserWindowInterface*, BrowserWindowInterface*> member_to_host;
  std::map<BrowserWindowInterface*, std::unique_ptr<ZanWindowGroup>> groups;

  BrowserWindowInterface* GetHostForBrowser(BrowserWindowInterface* b) const {
    if (!b) return nullptr;
    if (auto it = member_to_host.find(b); it != member_to_host.end()) return it->second;
    return b == any_host ? b : nullptr;
  }
  BrowserWindowInterface* FindAnyHostWindow() const { return any_host; }
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface* host) const {
    auto it = groups.find(host);
    return it != groups.end() ? it->second.get() : nullptr;
  }
  ZanWindowGroup* GetOrCreateGroup(BrowserWindowInterface* host) {
    auto& g = groups[host];
    if (!g) {
      g = std::make_unique<ZanWindowGroup>();
      g->host = host;
      g->active_prof = host->GetProfile();
    }
    return g.get();
  }
};
ZanWindowGroupManager* ZanWindowGroupManager::instance = nullptr;

struct AtcRouteTarget {
  std::string rule_id;
  std::string pattern;
  std::string space_id;
  std::string profile_id;
};

struct PendingRoutedSpace {
  std::string space_id;
  std::string profile_id;
  int tab_id = 0;
  bool activate_space = true;
};

struct SpaceRoutedEvent {
  BrowserWindowInterface* host;
  std::string space_id;
  std::string profile_id;
  int tab_id;
  bool activate_space;
};

struct SpaceRoutedCallbackList {
  std::vector<SpaceRoutedEvent> events;
  void Notify(BrowserWindowInterface* host,
              const std::string& space_id,
              const std::string& profile_id,
              int tab_id,
              bool activate_space) {
    events.push_back(SpaceRoutedEvent{host, space_id, profile_id, tab_id, activate_space});
  }
};

class ZanAtcRouter {
 public:
  void LoadInitialRulesSync();
  void ApplyGlobalPatch(const base::DictValue& global, bool replace_missing);
  void RecordPendingRoutedSpace(const BrowserWindowInterface* host,
                                const std::string& space_id,
                                const std::string& profile_id,
                                int tab_id,
                                bool activate_space);
  std::optional<PendingRoutedSpace> TakePendingRoutedSpace(
      const BrowserWindowInterface* host);
  std::optional<AtcRouteTarget> ResolveRoute(const GURL& url) const;
  bool TryRouteExternalUrl(const GURL& url,
                           BrowserWindowInterface* source_browser,
                           bool is_untrusted_launch,
                           bool open_in_background = false);
  bool RouteIntoHost(BrowserWindowInterface* host,
                     Profile* target_profile,
                     const AtcRouteTarget& target,
                     const GURL& url,
                     bool is_untrusted_launch,
                     bool open_in_background);
  bool OpenInNewHostWindow(Profile* target_profile,
                           const AtcRouteTarget& target,
                           const GURL& url,
                           bool is_untrusted_launch);
  void OpenFallbackUrl(const GURL& url,
                       bool is_untrusted_launch,
                       bool open_in_background,
                       const base::FilePath& fallback_profile_path,
                       bool allow_async_reload);
  void OnTargetProfileLoaded(AtcRouteTarget target,
                             GURL url,
                             bool is_untrusted_launch,
                             bool open_in_background,
                             base::FilePath fallback_profile_path,
                             std::unique_ptr<ScopedKeepAlive> keep_alive,
                             Profile* loaded_profile);
  void OnFallbackProfileLoaded(GURL url,
                               bool is_untrusted_launch,
                               bool open_in_background,
                               std::unique_ptr<ScopedKeepAlive> keep_alive,
                               Profile* loaded_profile);

  bool has_initial_load_ = false;
  uint64_t read_seq_ = 0;
  std::vector<AtcRule> rules_;
  base::flat_map<std::string, std::string> space_to_profile_;
  base::flat_map<const BrowserWindowInterface*, PendingRoutedSpace> pending_routed_spaces_;
  SpaceRoutedCallbackList space_routed_callbacks_;
  base::WeakPtrFactory<ZanAtcRouter> weak_factory_{this};
};

"""
    + ROUTER_METHODS
    + r"""
}  // namespace zan

namespace {

int g_failures = 0;
int g_assertions = 0;

void Expect(bool cond, const char* msg) {
  ++g_assertions;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_failures;
  }
}

base::DictValue MakeSpace(std::string id, std::string pid) {
  base::DictValue d;
  d.Set("id", std::move(id));
  d.Set("profileId", std::move(pid));
  return d;
}

base::DictValue MakeRule(std::string id, std::string pat, std::string pid,
                         std::string sid, bool enabled = true) {
  base::DictValue d;
  d.Set("id", std::move(id));
  d.Set("pattern", std::move(pat));
  if (!pid.empty()) d.Set("targetProfileId", std::move(pid));
  if (!sid.empty()) d.Set("targetSpaceId", std::move(sid));
  d.Set("enabled", enabled);
  return d;
}

void RunMatcherTests() {
  using zan::AtcPatternMatchesUrl;
  using zan::AtcRule;
  using zan::MatchAtcRules;
  using zan::NormalizeAtcPattern;

  // 1. Bare domain, subdomain, label-suffix spoof, userinfo spoof.
  Expect(AtcPatternMatchesUrl("github.com", "https://github.com/AFK-surf/zan"), "exact host");
  Expect(AtcPatternMatchesUrl("github.com", "https://gist.github.com/abc"), "subdomain");
  Expect(!AtcPatternMatchesUrl("github.com", "https://evilgithub.com/abc"), "reject suffix spoof");
  Expect(!AtcPatternMatchesUrl("github.com", "https://github.com@evil.com/abc"), "reject userinfo spoof");

  // 2. Backslash authority & pattern hardening.
  Expect(!AtcPatternMatchesUrl("github.com", "https://evil.com\\@github.com/abc"),
         "reject backslash-userinfo spoofing github.com");
  Expect(AtcPatternMatchesUrl("github.com", "https://github.com\\@evil.com/abc"),
         "WHATWG backslash ends authority at github.com");
  Expect(NormalizeAtcPattern("github.com\\org").empty(), "reject backslash in pattern");

  // 3. Wildcard subdomain strict boundary & IPv6 safety.
  Expect(AtcPatternMatchesUrl("*.linear.app", "https://app.linear.app/issue/1"), "wildcard match");
  Expect(AtcPatternMatchesUrl("*.linear.app", "https://a.b.linear.app/"), "nested wildcard");
  Expect(!AtcPatternMatchesUrl("*.linear.app", "https://linear.app/"), "wildcard rejects apex");
  Expect(!AtcPatternMatchesUrl("*.linear.app", "https://notlinear.app/"), "wildcard rejects suffix");
  Expect(AtcPatternMatchesUrl("[::1]:8080", "http://[::1]:8080/api"), "IPv6 host+port match");
  Expect(!AtcPatternMatchesUrl("[::1]:8080", "http://[::1]:9090/api"), "IPv6 port mismatch");
  Expect(NormalizeAtcPattern("*.[::1]").empty(), "reject wildcard IPv6");

  // 4. Strict port validation (1..65535) & default port normalization.
  Expect(AtcPatternMatchesUrl("localhost:3000", "http://localhost:3000/app"), "explicit port");
  Expect(!AtcPatternMatchesUrl("localhost:3000", "http://localhost:4000/app"), "port mismatch");
  Expect(AtcPatternMatchesUrl("localhost", "http://localhost:3000/app"), "portless matches any port");
  Expect(AtcPatternMatchesUrl("https://github.com:443", "https://github.com/a"),
         "https default port 443 stripped");
  Expect(AtcPatternMatchesUrl("http://example.com:80", "http://example.com/a"),
         "http default port 80 stripped");
  Expect(NormalizeAtcPattern("example.com:443") == "example.com:443",
         "explicit port 443 preserved in normalized pattern");
  Expect(AtcPatternMatchesUrl("example.com:443", "https://example.com/"),
         "example.com:443 matches standard HTTPS URL without explicit port");
  Expect(!AtcPatternMatchesUrl("example.com:443", "http://example.com/"),
         "example.com:443 does not match plain HTTP (port 80)");
  Expect(AtcPatternMatchesUrl("example.com:80", "http://example.com/"),
         "example.com:80 matches standard HTTP URL without explicit port");
  Expect(!AtcPatternMatchesUrl("example.com:80", "https://example.com/"),
         "example.com:80 does not match HTTPS (port 443)");
  Expect(AtcPatternMatchesUrl("*.example.com:443", "https://app.example.com/"),
         "wildcard subdomain with :443 matches HTTPS subdomain");
  Expect(NormalizeAtcPattern("https://github.com.:443") == "github.com",
         "trailing dot before default port normalized");
  Expect(NormalizeAtcPattern("github.com.:8080") == "github.com:8080",
         "trailing dot before explicit port normalized");
  Expect(NormalizeAtcPattern("localhost:0").empty(), "reject port 0");
  Expect(NormalizeAtcPattern("localhost:65536").empty(), "reject port > 65535");
  Expect(NormalizeAtcPattern("localhost:abc").empty(), "reject non-numeric port");
  Expect(NormalizeAtcPattern("localhost:").empty(), "reject empty port");
  Expect(NormalizeAtcPattern("a:b:c").empty(), "reject multiple colons");
  Expect(NormalizeAtcPattern("..github.com").empty(), "reject leading double dot");
  Expect(NormalizeAtcPattern(".github.com").empty(), "reject leading dot");
  Expect(NormalizeAtcPattern("foo..bar.com").empty(), "reject empty label");

  // 5. Path prefix boundary, RFC 3986 dot-segments, and wildcard hygiene.
  Expect(AtcPatternMatchesUrl("docs.google.com/spreadsheets",
                              "https://docs.google.com/spreadsheets/d/123"), "path child");
  Expect(AtcPatternMatchesUrl("docs.google.com/spreadsheets",
                              "https://docs.google.com/spreadsheets"), "path exact");
  Expect(!AtcPatternMatchesUrl("docs.google.com/spreadsheets",
                               "https://docs.google.com/spreadsheets-evil/1"), "reject sibling path");
  Expect(!AtcPatternMatchesUrl("github.com/org",
                               "https://github.com/org/../other/repo"),
         "RFC 3986 dot-segment resolves out of /org");
  Expect(AtcPatternMatchesUrl("github.com/org",
                              "https://github.com/./org/repo"),
         "RFC 3986 single-dot normalizes to /org/repo");
  Expect(NormalizeAtcPattern("HTTPS://Docs.Google.COM/spreadsheets/*") ==
             "docs.google.com/spreadsheets",
         "trailing /* normalized");
  Expect(NormalizeAtcPattern("github.com/org*").empty(), "reject partial-segment wildcard");
  Expect(NormalizeAtcPattern("github.com/a/*/b").empty(), "reject mid-path wildcard");
  Expect(NormalizeAtcPattern("github.com/a/../b").empty(), "reject .. in pattern");
  Expect(NormalizeAtcPattern("github.com/a/./b").empty(), "reject . in pattern");
  Expect(NormalizeAtcPattern("github.com/a//b").empty(), "reject empty // segment in pattern");

  // 6. Non-http(s) rejection & priority order.
  Expect(!AtcPatternMatchesUrl("github.com", "chrome://github.com/"), "reject chrome://");
  Expect(!AtcPatternMatchesUrl("github.com", "javascript:alert('github.com')"), "reject js:");
  Expect(!AtcPatternMatchesUrl("github.com", "file:///github.com/index.html"), "reject file://");
  Expect(NormalizeAtcPattern("*").empty() && NormalizeAtcPattern("*.").empty(), "reject bare wildcard");

  std::vector<AtcRule> rules = {
      {"r1", "github.com", "sp-off", "Profile 2", false},
      {"r2", "github.com/AFK-surf", "sp-work", "Profile 1", true},
      {"r3", "github.com", "sp-home", "Default", true},
  };
  auto m1 = MatchAtcRules(rules, "https://github.com/AFK-surf/zan");
  Expect(m1.has_value() && *m1 == 1u, "priority skips disabled, hits specific first");
  auto m2 = MatchAtcRules(rules, "https://github.com/other/repo");
  Expect(m2.has_value() && *m2 == 2u, "falls through to broader rule");
  Expect(!MatchAtcRules(rules, "https://example.org/").has_value(), "no match returns nullopt");
}

void RunRouterTests() {
  Profile p_default{base::FilePath("/u/Default"), false, false, false, true};
  Profile p_work{base::FilePath("/u/Profile 1"), false, false, false, true};
  Profile p_omitted{base::FilePath("/u/Profile 2"), false, false, false, true};
  Profile p_guest{ProfileManager::GetGuestProfilePath(), false, true, false, true};

  ProfileAttributesEntry e_default{p_default.path, false};
  ProfileAttributesEntry e_work{p_work.path, false};
  ProfileAttributesEntry e_omitted{p_omitted.path, true};
  ProfileAttributesEntry e_guest{p_guest.path, false};

  ProfileManager pm;
  pm.storage.entries = {&e_default, &e_work, &e_omitted, &e_guest};
  pm.loaded[p_default.path.AsUTF8Unsafe()] = &p_default;
  pm.loaded[p_work.path.AsUTF8Unsafe()] = &p_work;
  pm.last_used_dir = p_default.path;

  BrowserProcess bp{&pm, false};
  g_browser_process = &bp;

  zan::ZanWindowGroupManager mgr;
  zan::ZanWindowGroupManager::instance = &mgr;

  BrowserWindowInterface host_browser;
  host_browser.profile = &p_default;
  mgr.any_host = &host_browser;

  zan::ZanSharedStore store;
  zan::ZanSharedStore::instance = &store;
  zan::ZanAtcRouter router;

  // 0. Cold start: TryRouteExternalUrl synchronously loads global.json before
  //    async ReadState completes so process cold start never skips ATC rules.
  {
    base::DictValue cold_global;
    base::ListValue sp_cold;
    sp_cold.Append(base::Value(MakeSpace("sp-eng", "Profile 1")));
    cold_global.Set("spaces", std::move(sp_cold));
    base::ListValue r_cold;
    r_cold.Append(base::Value(MakeRule("r-cold", "cold.example", "Profile 1", "sp-eng")));
    cold_global.Set("atcRules", std::move(r_cold));
    store.sync_status = zan::ZanSharedStore::SyncReadStatus::kOk;
    store.sync_global = std::move(cold_global);
    mgr.any_host = nullptr;
    g_created_hosts.clear();
    g_direct_opens.clear();
    Expect(router.TryRouteExternalUrl(GURL("https://cold.example/ticket"), nullptr, false),
           "cold start synchronously loads global.json and routes before first window");
    Expect(store.sync_reads == 1 && g_created_hosts.size() == 1u &&
               g_created_hosts[0]->profile == &p_work,
           "cold start opens first window directly in Profile 1");
    auto pending = router.TakePendingRoutedSpace(g_created_hosts[0].get());
    Expect(pending.has_value() && pending->space_id == "sp-eng" &&
               !router.TakePendingRoutedSpace(g_created_hosts[0].get()).has_value(),
           "cold start records one-shot PendingRoutedSpace for late-attaching sidebar");
    mgr.any_host = &host_browser;
  }

  // 1. ApplyGlobalPatch: partial update preserves sibling collection.
  base::DictValue init_global;
  base::ListValue sp_list;
  sp_list.Append(base::Value(MakeSpace("sp-home", "Default")));
  sp_list.Append(base::Value(MakeSpace("sp-eng", "Profile 1")));
  init_global.Set("spaces", std::move(sp_list));
  base::ListValue r_list;
  r_list.Append(base::Value(MakeRule("r-work", "github.com/AFK-surf", "Profile 1", "sp-eng")));
  r_list.Append(base::Value(MakeRule("r-omitted", "omitted.test", "Profile 2", "")));
  r_list.Append(base::Value(MakeRule("r-guest", "guest.test", "Guest Profile", "")));
  init_global.Set("atcRules", std::move(r_list));
  router.ApplyGlobalPatch(init_global, /*replace_missing=*/true);

  base::DictValue spaces_only;
  base::ListValue sp_list2;
  sp_list2.Append(base::Value(MakeSpace("sp-home", "Default")));
  sp_list2.Append(base::Value(MakeSpace("sp-eng", "Profile 1")));
  spaces_only.Set("spaces", std::move(sp_list2));
  router.ApplyGlobalPatch(spaces_only, /*replace_missing=*/false);
  Expect(router.rules_.size() == 3u, "partial spaces patch preserves atcRules");

  // 2. Live host + loaded profile -> RouteIntoHost + space_routed + untrusted preserved.
  zan::g_group_opens.clear();
  router.space_routed_callbacks_.events.clear();
  Expect(router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/zan"), &host_browser,
                                    /*is_untrusted_launch=*/true),
         "live host routes matched URL");
  Expect(zan::g_group_opens.size() == 1u && zan::g_group_opens[0].target_profile == &p_work &&
             zan::g_group_opens[0].untrusted,
         "RouteIntoHost opens in Profile 1 with untrusted=true");
  Expect(router.space_routed_callbacks_.events.size() == 2u &&
             router.space_routed_callbacks_.events[0].tab_id == 0 &&
             router.space_routed_callbacks_.events[0].activate_space &&
             router.space_routed_callbacks_.events[1].space_id == "sp-eng" &&
             router.space_routed_callbacks_.events[1].tab_id > 0 &&
             router.space_routed_callbacks_.events[1].activate_space,
         "space_routed pre-notifies and post-notifies sp-eng with tab_id");

  // 2b. --open-in-background routes tab in background without stealing focus/Space.
  zan::g_group_opens.clear();
  router.space_routed_callbacks_.events.clear();
  Expect(router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/bg"), &host_browser,
                                    /*is_untrusted_launch=*/false,
                                    /*open_in_background=*/true),
         "background external link routes into target Profile");
  Expect(zan::g_group_opens.size() == 1u && zan::g_group_opens[0].open_in_background,
         "open_in_background=true propagated to ZanWindowGroup::OpenUrlInProfile");
  Expect(router.space_routed_callbacks_.events.size() == 1u &&
             !router.space_routed_callbacks_.events[0].activate_space &&
             router.space_routed_callbacks_.events[0].tab_id == zan::g_group_opens[0].tab_id,
         "background route binds tab_id to sp-eng without activating Space");

  // 3. Stale target_space_id clears space_id while preserving target_profile_id.
  {
    base::DictValue stale_sp;
    base::ListValue sp_no_eng;
    sp_no_eng.Append(base::Value(MakeSpace("sp-home", "Default")));
    stale_sp.Set("spaces", std::move(sp_no_eng));
    router.ApplyGlobalPatch(stale_sp, /*replace_missing=*/false);
    auto resolved = router.ResolveRoute(GURL("https://github.com/AFK-surf/zan"));
    Expect(resolved.has_value() && resolved->profile_id == "Profile 1" &&
               resolved->space_id.empty(),
           "deleted space clears space_id and falls back to target_profile_id");
    // Restore sp-eng
    router.ApplyGlobalPatch(spaces_only, /*replace_missing=*/false);
  }

  // 4. Guards: reject omitted, guest, and deleting profiles.
  Expect(!router.TryRouteExternalUrl(GURL("https://omitted.test/a"), &host_browser, false),
         "reject omitted target profile");
  Expect(!router.TryRouteExternalUrl(GURL("https://guest.test/a"), &host_browser, false),
         "reject guest target profile");
  zan::g_deleting_profile_ids.insert("Profile 1");
  Expect(!router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/zan"), &host_browser, false),
         "reject deleting target profile");
  zan::g_deleting_profile_ids.clear();

  // 5. Zero live host windows (macOS Dock) + loaded target profile -> OpenInNewHostWindow.
  mgr.any_host = nullptr;
  g_created_hosts.clear();
  g_direct_opens.clear();
  router.space_routed_callbacks_.events.clear();
  Expect(router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/zan"), nullptr, true),
         "0-window loaded target opens new host directly in Profile 1");
  Expect(g_created_hosts.size() == 1u && g_created_hosts[0]->profile == &p_work,
         "new host created for Profile 1 (not Default)");
  Expect(g_direct_opens.size() == 1u && g_direct_opens[0].untrusted,
         "0-window new host preserves is_untrusted_launch");
  Expect(router.space_routed_callbacks_.events.size() == 1u &&
             router.space_routed_callbacks_.events[0].host == g_created_hosts[0].get() &&
             router.space_routed_callbacks_.events[0].space_id == "sp-eng",
         "0-window new host notifies space_routed");

  // 6. Unloaded target profile -> async LoadProfileByPath:
  //    (a) host closes while loading -> OpenInNewHostWindow on load completion.
  pm.loaded.erase(p_work.path.AsUTF8Unsafe());
  mgr.any_host = &host_browser;
  pm.pending_loads.clear();
  g_created_hosts.clear();
  g_direct_opens.clear();
  Expect(router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/zan"), &host_browser, true),
         "unloaded profile queues LoadProfileByPath and consumes URL");
  Expect(pm.pending_loads.size() == 1u, "LoadProfileByPath queued");
  mgr.any_host = nullptr;  // Host closed while profile was loading!
  pm.loaded[p_work.path.AsUTF8Unsafe()] = &p_work;
  pm.pending_loads[0].cb(&p_work);
  Expect(g_created_hosts.size() == 1u && g_created_hosts[0]->profile == &p_work &&
             g_direct_opens.size() == 1u && g_direct_opens[0].untrusted,
         "host closed during load opens new host in Profile 1 (zero drop)");

  //    (b) async load FAILS (nullptr) while surviving host displays a Member ->
  //        OpenFallbackUrl opens directly in the visible Member (zero drop).
  pm.loaded.erase(p_work.path.AsUTF8Unsafe());
  pm.pending_loads.clear();
  g_direct_opens.clear();
  BrowserWindowInterface member_browser;
  Profile p_member{base::FilePath("/u/Profile 3"), false, false, false, true};
  member_browser.profile = &p_member;
  mgr.any_host = &host_browser;
  auto* grp = mgr.GetOrCreateGroup(&host_browser);
  grp->active_prof = &p_member;
  grp->active_mem = &member_browser;
  Expect(router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/fail"), &host_browser, true),
         "unloaded profile queues second load");
  Expect(pm.pending_loads.size() == 1u, "second LoadProfileByPath queued");
  pm.pending_loads[0].cb(nullptr);  // Load failed!
  Expect(g_direct_opens.size() == 1u && g_direct_opens[0].browser == &member_browser &&
             g_direct_opens[0].url == "https://github.com/AFK-surf/fail" &&
             g_direct_opens[0].untrusted,
         "load failure falls back to visible active Member (zero drop)");

  //    (c) async load resolves to deleting profile with 0 hosts ->
  //        OpenFallbackUrl creates fallback host in Default (zero drop).
  pm.pending_loads.clear();
  g_created_hosts.clear();
  g_direct_opens.clear();
  mgr.any_host = nullptr;
  Expect(router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/del"), nullptr, true),
         "0-window unloaded profile queues load");
  zan::g_deleting_profile_ids.insert("Profile 1");
  pm.pending_loads[0].cb(&p_work);
  Expect(g_created_hosts.size() == 1u && g_created_hosts[0]->profile == &p_default &&
             g_direct_opens.size() == 1u && g_direct_opens[0].url == "https://github.com/AFK-surf/del",
         "deleting target on 0-window load falls back to Default host (zero drop)");
  zan::g_deleting_profile_ids.clear();

  //    (d) source Host closes AND source Profile unloads while target load fails ->
  //        OpenFallbackUrl reloads registered fallback Profile from disk (zero drop)
  //        and holds ScopedKeepAlive across both async loads.
  pm.loaded.clear();
  pm.loaded[p_default.path.AsUTF8Unsafe()] = &p_default;
  mgr.any_host = &host_browser;
  pm.pending_loads.clear();
  g_created_hosts.clear();
  g_direct_opens.clear();
  zan::g_group_opens.clear();
  g_total_keep_alives = 0;
  Expect(router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/unloaded-fb"),
                                    &host_browser, true),
         "target load consumes URL");
  Expect(g_live_keep_alives == 1 && pm.pending_loads.size() == 1u,
         "ScopedKeepAlive held while target LoadProfileByPath is pending");
  mgr.any_host = nullptr;
  pm.loaded.clear();  // Source Profile unloaded from memory!
  pm.pending_loads[0].cb(nullptr);  // Target load failed!
  Expect(pm.pending_loads.size() == 2u && pm.pending_loads[1].path == p_default.path,
         "unloaded source Profile triggers fallback LoadProfileByPath");
  Expect(g_live_keep_alives == 1, "ScopedKeepAlive held across fallback reload");
  pm.loaded[p_default.path.AsUTF8Unsafe()] = &p_default;
  pm.pending_loads[1].cb(&p_default);
  Expect(g_created_hosts.size() == 1u && g_created_hosts[0]->profile == &p_default &&
             g_direct_opens.size() == 1u &&
             g_direct_opens[0].url == "https://github.com/AFK-surf/unloaded-fb" &&
             g_direct_opens[0].untrusted && g_live_keep_alives == 0,
         "fallback async reload opens consumed URL exactly once and releases keep-alive");

  // 7. Shutdown guard returns false cleanly.
  bp.shutting_down = true;
  Expect(!router.TryRouteExternalUrl(GURL("https://github.com/AFK-surf/zan"), &host_browser, false),
         "shutdown skips routing");
}

}  // namespace

int main() {
  RunMatcherTests();
  RunRouterTests();
  if (g_failures != 0) {
    std::cerr << g_failures << " ATC router test(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "ATC_ROUTER_TEST_OK (" << g_assertions << " assertions passed)\n";
  return EXIT_SUCCESS;
}
"""
)


PATCH_PROBE_CODE = (
    r"""
#include <cstdlib>
#include <iostream>
#include <vector>

namespace chrome::startup { enum class IsProcessStartup { kYes, kNo }; }
enum class LaunchResult { kNormally, kWithGivenUrls };
namespace headless { bool ShouldProcessHeadlessCommands() { return false; } }
namespace switches { enum S { kIncognito, kGuest, kOpenInNewWindow, kSameTab, kOpenInBackground }; }

struct Cmd {
  bool background = false;
  bool HasSwitch(switches::S s) const {
    return background && s == switches::kOpenInBackground;
  }
};
struct Profile {
  bool IsGuestSession() const { return false; }
  bool IsOffTheRecord() const { return false; }
};
struct GURL {
  bool http = true;
  bool SchemeIsHTTPOrHTTPS() const { return http; }
};
struct StartupTab {
  enum class Type { kNormal, kPinned };
  GURL url;
  Type type = Type::kNormal;
  bool is_untrusted_launch = false;
};
using StartupTabs = std::vector<StartupTab>;
struct BrowserWindowInterface {};

namespace zan {
int g_route_calls = 0;
bool g_last_bg = false;
bool g_consume = true;
bool TryRouteExternalUrl(const GURL&, BrowserWindowInterface*, bool, bool open_in_background) {
  ++g_route_calls;
  g_last_bg = open_in_background;
  return g_consume;
}
}  // namespace zan

BrowserWindowInterface* GetExistingBrowserForOpenBehavior(
    Profile*, chrome::startup::IsProcessStartup ps) {
  static BrowserWindowInterface warm_host;
  return ps == chrome::startup::IsProcessStartup::kNo ? &warm_host : nullptr;
}

bool RunDetermineHook(chrome::startup::IsProcessStartup process_startup,
                      LaunchResult launch_result,
                      StartupTabs tabs,
                      bool background,
                      bool& fell_through_to_restore) {
  struct { LaunchResult launch_result; } result{launch_result};
  Profile p;
  Profile* profile_ = &p;
  bool is_incognito_or_guest = false;
  bool is_post_crash_launch = false;
  Cmd cmd{background};
  Cmd* command_line_ = &cmd;
  fell_through_to_restore = false;
  auto runner = [&]() {
"""
    + DETERMINE_PATCH_SNIPPET
    + r"""
    fell_through_to_restore = true;
  };
  runner();
  return !fell_through_to_restore;
}

struct MacTabStrip { int cnt = 1; int count() const { return cnt; } };
struct MacBrowser : BrowserWindowInterface { MacTabStrip ts; MacTabStrip* GetTabStripModel() { return &ts; } };

bool RunMacHook(MacBrowser* browser, const StartupTabs& tabs, bool& created_window, bool& closed_ntp) {
  Profile p;
  Profile* profile = &p;
  created_window = false;
  closed_ntp = false;
  auto runner = [&]() {
"""
    + MAC_PATCH_SNIPPET
    + r"""
    (void)zan_effective_tabs;
    if (!browser) created_window = true;
    else if (browser->GetTabStripModel()->count() == 1) closed_ntp = true;
  };
  runner();
  return !created_window && !closed_ntp;
}

int main() {
  int fails = 0;
  auto check = [&](bool ok, const char* msg) {
    if (!ok) { std::cerr << "FAIL: " << msg << "\n"; ++fails; }
  };
  bool fell = false;
  // 1. Cold start (kYes) with external URL routes and returns early before restore/window creation.
  zan::g_route_calls = 0; zan::g_last_bg = false;
  check(RunDetermineHook(chrome::startup::IsProcessStartup::kYes, LaunchResult::kWithGivenUrls,
                         {{GURL{true}, StartupTab::Type::kNormal, false},
                          {GURL{true}, StartupTab::Type::kPinned, false}},
                         false, fell),
        "cold start returns early when external URL consumed");
  check(zan::g_route_calls == 1 && !fell, "cold start routes external URL (1) and skips kPinned (0)");

  // 2. Normal startup (kNormally, prefs/pinned tabs) NEVER invokes ATC.
  zan::g_route_calls = 0;
  check(!RunDetermineHook(chrome::startup::IsProcessStartup::kNo, LaunchResult::kNormally,
                          {{GURL{true}, StartupTab::Type::kNormal, false},
                           {GURL{true}, StartupTab::Type::kPinned, false}},
                          false, fell),
        "warm kNormally falls through");
  check(zan::g_route_calls == 0 && fell, "warm kNormally produces 0 ATC calls");

  // 3. Warm start with kPinned only -> 0 ATC calls.
  zan::g_route_calls = 0;
  check(!RunDetermineHook(chrome::startup::IsProcessStartup::kNo, LaunchResult::kWithGivenUrls,
                          {{GURL{true}, StartupTab::Type::kPinned, false}},
                          false, fell),
        "kPinned falls through");
  check(zan::g_route_calls == 0, "kPinned never routed as external URL");

  // 4. Warm start with --open-in-background passes open_in_background=true.
  zan::g_route_calls = 0; zan::g_last_bg = false;
  check(RunDetermineHook(chrome::startup::IsProcessStartup::kNo, LaunchResult::kWithGivenUrls,
                         {{GURL{true}, StartupTab::Type::kNormal, false}},
                         true, fell),
        "warm background external URL consumed");
  check(zan::g_route_calls == 1 && zan::g_last_bg, "open_in_background=true passed to router");

  // 5. macOS 0-window external link routes BEFORE CreateBrowserWindow.
  bool created = false, closed_ntp = false;
  zan::g_route_calls = 0;
  check(RunMacHook(nullptr, {{GURL{true}, StartupTab::Type::kNormal, false}}, created, closed_ntp),
        "macOS 0-window external link skips CreateBrowserWindow");
  check(zan::g_route_calls == 1 && !created, "macOS 0-window created_window=0");

  // 6. macOS 1-NTP Host window external link routes BEFORE closing sole NTP.
  MacBrowser host_ntp;
  host_ntp.ts.cnt = 1;
  zan::g_route_calls = 0;
  check(RunMacHook(&host_ntp, {{GURL{true}, StartupTab::Type::kNormal, false}}, created, closed_ntp),
        "macOS 1-NTP Host window skips closing sole NTP");
  check(zan::g_route_calls == 1 && !closed_ntp, "macOS 1-NTP closed_ntp=0");

  if (fails != 0) return EXIT_FAILURE;
  std::cout << "ATC_PATCH_PROBE_OK (12 assertions passed)\n";
  return EXIT_SUCCESS;
}
"""
)


def main() -> int:
    cxx = os.environ.get("CXX", "clang++")
    is_win = platform.system() == "Windows"
    with TemporaryDirectory(prefix="zan_atc_router_test_") as td:
        src_path = Path(td) / "atc_router_test.cc"
        bin_path = Path(td) / ("atc_router_test.exe" if is_win else "atc_router_test")
        src_path.write_text(HARNESS_CODE, encoding="utf-8")
        cmd = [
            cxx,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'engine/overlay'}",
            str(ZAN_DIR / "zan_atc_matcher.cc"),
            str(src_path),
            "-o",
            str(bin_path),
        ]
        if not is_win:
            cmd[4:4] = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            sys.stderr.write(res.stdout)
            sys.stderr.write(res.stderr)
            return res.returncode
        run = subprocess.run([str(bin_path)], capture_output=True, text=True)
        sys.stdout.write(run.stdout)
        sys.stderr.write(run.stderr)
        if run.returncode != 0:
            return run.returncode

        probe_src = Path(td) / "atc_patch_probe.cc"
        probe_bin = Path(td) / ("atc_patch_probe.exe" if is_win else "atc_patch_probe")
        probe_src.write_text(PATCH_PROBE_CODE, encoding="utf-8")
        pcmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(probe_src), "-o", str(probe_bin)]
        pres = subprocess.run(pcmd, capture_output=True, text=True)
        if pres.returncode != 0:
            sys.stderr.write(pres.stdout)
            sys.stderr.write(pres.stderr)
            return pres.returncode
        prun = subprocess.run([str(probe_bin)], capture_output=True, text=True)
        sys.stdout.write(prun.stdout)
        sys.stderr.write(prun.stderr)
        return prun.returncode


if __name__ == "__main__":
    raise SystemExit(main())
