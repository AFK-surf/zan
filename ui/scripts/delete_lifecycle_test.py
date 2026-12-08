#!/usr/bin/env python3
"""Production C++20 lifecycle regression tests for native Stage 3B-2a deleteProfile.

Extracts and runs the REAL production logic from `zan_invar_sidebar.cc` and
`zan_window_group.cc` together with `zan_profile_gate.cc` under
`-Wall -Wextra -Werror` (and ASan/UBSan on macOS/Linux), covering:
  1. Single-owner `ZanProfileRemovalObserver`:
     - `OnProfileMarkedForPermanentDeletion` locks ProfileMigrationGate ONLY
       after Chromium irreversibly commits deletion (never on Stay);
     - `OnProfileWillBeRemoved` picks visible surviving fallback and invokes
       `ZanSharedStore::DeleteProfile(..., permanent=true)` (re-arming
       `OrphanReconcileNeeded` on transient store failure);
     - `OnProfileAdded` resets gate; `OnProfileManagerDestroying` detaches both
       ScopedObservations cleanly on shutdown.
  2. `ZanWindowGroup` OTR-safe host lookup & `IsProfileClosingOrDeleting`:
     - Rejects OTR/Guest hosts & targets and matches OTR hosts by
       `GetOriginalProfile()`;
     - Blocks attaching late members onto a host whose browser has
       `UnloadController::is_attempting_to_close_browser() == true` (during
       Chromium's `MaybeScheduleProfileForDeletion` beforeunload pause) and
       automatically unblocks on Stay when `ResetBeforeUnloadForShutdown()`
       clears `is_attempting_to_close_browser()`!
  3. Guest / OTR `deleteProfile` requester rejection BEFORE calling Chromium's
     `MaybeScheduleProfileForDeletion`.
  4. In-flight `restoreArchivedTab` rollback, `PendingArchiveObserver` write-back,
     and `OnLegacyLocalStorageLoaded` migration token:
     - All 3 STILL SUCCEED during `beforeunload` / Stay (zero lost archives!);
     - All 3 are BLOCKED after `OnProfileMarkedForPermanentDeletion` /
       `OnProfileWillBeRemoved` (zero resurrection of deleted Profile JSON!).
  5. Startup orphan reconcile ID collector retaining `IsOmitted()` profiles +
     `deleteProfile` broadcast `permanent=true/false` semantics.
"""

from pathlib import Path
from tempfile import TemporaryDirectory
import os
import platform
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
GROUP_SRC = (ZAN_DIR / "zan_window_group.cc").read_text(encoding="utf-8")


def take(source: str, start: str, end: str) -> str:
    idx = source.index(start)
    return source[idx : source.index(end, idx)]


HARNESS_CODE = (
    r"""
#include "chrome/browser/ui/zan/zan_profile_gate.h"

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
#include <vector>

using std::string;

namespace {
int g_assertions = 0;
void Expect(bool cond, const char* msg) {
  ++g_assertions;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}
}  // namespace

struct GURL {
  string spec;
  GURL() = default;
  explicit GURL(string s) : spec(std::move(s)) {}
};

namespace base {
inline auto DoNothing() { return []() {}; }
enum TrimMode { TRIM_ALL };
inline void TrimWhitespaceASCII(const string& s, TrimMode, string* out) { *out = s; }
struct Uuid {
  static Uuid GenerateRandomV4() { return {}; }
  string AsLowercaseString() const { return "space-uuid-1"; }
};
template <class K, class V>
using flat_map = std::map<K, V>;

template <class T>
using raw_ptr = T*;

template <class T>
class NoDestructor {
 public:
  T& operator*() { return val_; }
  T* operator->() { return &val_; }
 private:
  T val_{};
};

template <class Source, class Observer>
class ScopedObservation {
 public:
  explicit ScopedObservation(Observer* obs) : obs_(obs) {}
  ~ScopedObservation() { Reset(); }
  void Observe(Source* src) {
    Reset();
    src_ = src;
    if (src_) src_->AddObserver(obs_);
  }
  void Reset() {
    if (src_) {
      src_->RemoveObserver(obs_);
      src_ = nullptr;
    }
  }
  bool IsObserving() const { return src_ != nullptr; }

 private:
  Observer* obs_;
  Source* src_ = nullptr;
};

struct FilePath {
  string p;
  FilePath() = default;
  explicit FilePath(string s) : p(std::move(s)) {}
  FilePath AppendASCII(const string& s) const {
    return FilePath(p.empty() ? s : p + "/" + s);
  }
  FilePath BaseName() const {
    auto pos = p.find_last_of('/');
    return FilePath(pos == string::npos ? p : p.substr(pos + 1));
  }
  string AsUTF8Unsafe() const { return p; }
  bool empty() const { return p.empty(); }
  bool operator==(const FilePath& o) const { return p == o.p; }
  bool operator<(const FilePath& o) const { return p < o.p; }
};

struct DictValue;
struct Value {
  string str;
  bool has_str = false;
  bool b = false;
  bool has_bool = false;
  std::shared_ptr<DictValue> dict;
  Value() = default;
  explicit Value(string s) : str(std::move(s)), has_str(true) {}
  explicit Value(const char* s) : str(s), has_str(true) {}
  explicit Value(bool v) : b(v), has_bool(true) {}
  explicit Value(DictValue d);
  const string* GetIfString() const { return has_str ? &str : nullptr; }
  std::optional<bool> GetIfBool() const {
    return has_bool ? std::optional<bool>(b) : std::nullopt;
  }
};

struct DictValue : std::map<string, Value> {
  using std::map<string, Value>::map;
  void Set(string k, Value v) { insert_or_assign(std::move(k), std::move(v)); }
  void Set(string k, string v) { Set(std::move(k), Value(std::move(v))); }
  void Set(string k, const char* v) { Set(std::move(k), Value(v)); }
  void Set(string k, bool v) { Set(std::move(k), Value(v)); }
  const string* FindString(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfString();
  }
  std::optional<bool> FindBool(const string& k) const {
    auto it = find(k);
    return it == end() ? std::nullopt : it->second.GetIfBool();
  }
};

Value::Value(DictValue d) : dict(std::make_shared<DictValue>(std::move(d))) {}

template <class F, class... Args>
auto BindOnce(F f, Args... args) {
  return [f = std::move(f), ... args = std::move(args)](auto&&... rest) mutable {
    f(std::move(args)..., std::forward<decltype(rest)>(rest)...);
  };
}
}  // namespace base

using base::raw_ptr;

struct Profile {
  string id;
  bool otr = false;
  bool guest = false;
  Profile* original = nullptr;
  Profile* GetOriginalProfile() { return original ? original : this; }
  const Profile* GetOriginalProfile() const { return original ? original : this; }
  bool IsOffTheRecord() const { return otr; }
  bool IsGuestSession() const { return guest; }
  base::FilePath GetPath() const { return base::FilePath("/ud/" + id); }
};

struct TabStripModel {
  int tab_count = 0;
  int count() const { return tab_count; }
  bool empty() const { return tab_count == 0; }
};

struct BaseWindowStub {
  int show_calls = 0;
  int activate_calls = 0;
  void Show() { ++show_calls; }
  void Activate() { ++activate_calls; }
};

struct UnloadController {
  bool attempting_close = false;
  bool is_attempting_to_close_browser() const { return attempting_close; }
  static UnloadController* From(struct BrowserWindowInterface* b);
};

struct BrowserCollection {
  enum class Order { kActivation };
};

struct BrowserWindowInterface {
  enum Type { TYPE_NORMAL, TYPE_POPUP };
  Profile* prof = nullptr;
  Type type = TYPE_NORMAL;
  TabStripModel model;
  UnloadController unload;
  BaseWindowStub window;
  Profile* GetProfile() { return prof; }
  const Profile* GetProfile() const { return prof; }
  Type GetType() const { return type; }
  TabStripModel* GetTabStripModel() { return &model; }
  const TabStripModel* GetTabStripModel() const { return &model; }
  BaseWindowStub* GetWindow() { return &window; }
};

struct BrowserWindowCreateParams {
  Profile* profile = nullptr;
  bool from_user_gesture = false;
  BrowserWindowCreateParams(Profile* p, bool g)
      : profile(p), from_user_gesture(g) {}
};

namespace views {
struct Widget {
  int* close_counter = nullptr;
  int* closed_with_tabs_counter = nullptr;
  BrowserWindowInterface* owner = nullptr;
  void Close() {
    if (close_counter) ++*close_counter;
    if (closed_with_tabs_counter && owner && !owner->model.empty()) {
      ++*closed_with_tabs_counter;
    }
  }
};
}  // namespace views

int g_widget_closes = 0;
int g_non_empty_member_closes = 0;
int g_moved_tabs_total = 0;
bool g_allow_create_browser = true;
std::vector<std::unique_ptr<BrowserWindowInterface>> g_created_browsers;
std::map<BrowserWindowInterface*, views::Widget> g_widgets;

views::Widget* WidgetForBrowser(BrowserWindowInterface* b) {
  if (!b) return nullptr;
  auto& w = g_widgets[b];
  w.close_counter = &g_widget_closes;
  w.closed_with_tabs_counter = &g_non_empty_member_closes;
  w.owner = b;
  return &w;
}

UnloadController* UnloadController::From(BrowserWindowInterface* b) {
  return b ? &b->unload : nullptr;
}

struct GlobalBrowserCollection {
  std::vector<BrowserWindowInterface*> browsers;
  static GlobalBrowserCollection* GetInstance() {
    static GlobalBrowserCollection inst;
    return &inst;
  }
  template <class Fn>
  void ForEach(Fn fn, BrowserCollection::Order = BrowserCollection::Order::kActivation) {
    for (auto* b : browsers) {
      if (!fn(b)) break;
    }
  }
};

BrowserWindowInterface* CreateBrowserWindow(BrowserWindowCreateParams params) {
  if (!g_allow_create_browser || !params.profile) return nullptr;
  auto b = std::make_unique<BrowserWindowInterface>();
  b->prof = params.profile;
  auto* raw = b.get();
  g_created_browsers.push_back(std::move(b));
  GlobalBrowserCollection::GetInstance()->browsers.push_back(raw);
  return raw;
}

namespace chrome {
void MoveTabsToExistingWindow(BrowserWindowInterface* src,
                              BrowserWindowInterface* dst,
                              const std::vector<int>& indices) {
  if (!src || !dst) return;
  int moved = static_cast<int>(indices.size());
  if (moved > src->model.tab_count) moved = src->model.tab_count;
  src->model.tab_count -= moved;
  dst->model.tab_count += moved;
  g_moved_tabs_total += moved;
}
}  // namespace chrome

struct ProfileMetrics {
  enum ProfileDelete { DELETE_PROFILE_SETTINGS };
};

namespace profiles {
int g_open_window_calls = 0;
Profile* g_last_opened_profile = nullptr;
std::vector<std::unique_ptr<BrowserWindowInterface>> g_opened_hosts;
template <class Cb>
void OpenBrowserWindowForProfile(Cb,
                                 bool /*always_create*/,
                                 bool /*is_new_profile*/,
                                 bool /*open_command_line_urls*/,
                                 Profile* profile) {
  ++g_open_window_calls;
  g_last_opened_profile = profile;
  auto b = std::make_unique<BrowserWindowInterface>();
  b->prof = profile;
  b->model.tab_count = 1;
  GlobalBrowserCollection::GetInstance()->browsers.push_back(b.get());
  g_opened_hosts.push_back(std::move(b));
}
}  // namespace profiles

struct DeleteProfileHelper {
  int schedule_calls = 0;
  base::FilePath last_path;
  std::function<void(Profile*)> last_callback;
  void MaybeScheduleProfileForDeletion(
      const base::FilePath& path,
      std::function<void(Profile*)> cb,
      ProfileMetrics::ProfileDelete) {
    if (last_path == path) return;
    ++schedule_calls;
    last_path = path;
    last_callback = std::move(cb);
  }
};

struct ProfileAttributesEntry {
  string id;
  bool omitted = false;
  bool IsOmitted() const { return omitted; }
  base::FilePath GetPath() const { return base::FilePath("/ud/" + id); }
};

struct ProfileAttributesStorage {
  struct Observer {
    virtual ~Observer() = default;
    virtual void OnProfileWillBeRemoved(const base::FilePath&) {}
    virtual void OnProfileAdded(const base::FilePath&) {}
  };
  std::map<base::FilePath, ProfileAttributesEntry> entries;
  std::set<Observer*> observers;
  void AddObserver(Observer* o) { observers.insert(o); }
  void RemoveObserver(Observer* o) { observers.erase(o); }
  ProfileAttributesEntry* GetProfileAttributesWithPath(const base::FilePath& p) {
    auto it = entries.find(p);
    return it == entries.end() ? nullptr : &it->second;
  }
  std::vector<ProfileAttributesEntry*> GetAllProfilesAttributes() {
    std::vector<ProfileAttributesEntry*> out;
    for (auto& [k, v] : entries) out.push_back(&v);
    return out;
  }
};

struct ProfileManagerObserver {
  virtual ~ProfileManagerObserver() = default;
  virtual void OnProfileAdded(Profile*) {}
  virtual void OnProfileMarkedForPermanentDeletion(Profile*) {}
  virtual void OnProfileManagerDestroying() {}
};

struct ProfileManager {
  ProfileAttributesStorage storage;
  DeleteProfileHelper delete_helper;
  std::map<base::FilePath, Profile*> loaded_profiles;
  std::map<base::FilePath, Profile*> cold_profiles;
  std::vector<std::function<void()>> pending_loads;
  std::set<ProfileManagerObserver*> observers;
  void AddObserver(ProfileManagerObserver* o) { observers.insert(o); }
  void RemoveObserver(ProfileManagerObserver* o) { observers.erase(o); }
  base::FilePath user_data_dir() const { return base::FilePath("/ud"); }
  ProfileAttributesStorage& GetProfileAttributesStorage() { return storage; }
  DeleteProfileHelper& GetDeleteProfileHelper() { return delete_helper; }
  Profile* GetProfileByPath(const base::FilePath& p) {
    auto it = loaded_profiles.find(p);
    return it == loaded_profiles.end() ? nullptr : it->second;
  }
  template <class Cb>
  void LoadProfileByPath(const base::FilePath& p, bool /*incognito*/, Cb cb) {
    pending_loads.push_back([this, p, cb = std::move(cb)]() mutable {
      Profile* found = GetProfileByPath(p);
      if (!found) {
        auto it = cold_profiles.find(p);
        if (it != cold_profiles.end()) {
          found = it->second;
          loaded_profiles[p] = found;
        }
      }
      cb(found);
    });
  }
  void FlushPendingLoads() {
    auto jobs = std::move(pending_loads);
    pending_loads.clear();
    for (auto& fn : jobs) fn();
  }
  void NotifyMarkedForPermanentDeletion(Profile* p) {
    for (auto* o : observers) o->OnProfileMarkedForPermanentDeletion(p);
  }
  void NotifyWillBeRemoved(const base::FilePath& p) {
    for (auto* o : storage.observers) o->OnProfileWillBeRemoved(p);
  }
  void NotifyAdded(const base::FilePath& p) {
    for (auto* o : storage.observers) o->OnProfileAdded(p);
  }
  void NotifyDestroying() {
    auto copy = observers;
    for (auto* o : copy) o->OnProfileManagerDestroying();
  }
};

struct BrowserProcess {
  ProfileManager* pm = nullptr;
  bool shutting_down = false;
  ProfileManager* profile_manager() { return pm; }
  bool IsShuttingDown() const { return shutting_down; }
};
BrowserProcess* g_browser_process = nullptr;

namespace zan {
struct ZanWindowGroup;
struct ZanWindowGroupManager;
bool IsMemberBrowser(BrowserWindowInterface* b);
void RescueMembersForHostProfileStub(Profile* host_profile);

struct ZanSharedStore {
  int delete_calls = 0;
  int write_profile_calls = 0;
  int write_global_calls = 0;
  string last_global_space_owner;
  bool last_delete_permanent = false;
  string last_delete_pid;
  string last_delete_fallback;
  bool next_delete_ok = true;

  static ZanSharedStore* GetInstance() {
    static ZanSharedStore s;
    return &s;
  }
  static bool IsSafeProfileId(const string& id) { return !id.empty(); }
  template <class Cb>
  void WriteGlobal(base::DictValue patch, uintptr_t, Cb cb) {
    ++write_global_calls;
    if (const string* owner = patch.FindString("profileId")) {
      last_global_space_owner = *owner;
    }
    cb(true, 1u, string(), base::DictValue());
  }
  template <class Cb>
  void WriteProfile(string, base::DictValue, uintptr_t, Cb cb) {
    ++write_profile_calls;
    cb(true, 1u, string(), base::DictValue());
  }
  template <class Cb>
  void DeleteProfile(const string& pid,
                     uintptr_t,
                     Cb cb,
                     const string& fb,
                     bool permanent) {
    ++delete_calls;
    last_delete_pid = pid;
    last_delete_fallback = fb;
    last_delete_permanent = permanent;
    cb(next_delete_ok, 1u, next_delete_ok ? string() : string("disk_err"),
       base::DictValue());
  }
  template <class Cb>
  void ReconcileOrphanedProfiles(std::set<string>, string, uintptr_t, Cb cb) {
    cb(true, 1u, string(), base::DictValue());
  }
};

base::DictValue MakeCollectionUpsertPatch(const string&, base::DictValue d) {
  return d;
}

// Verbatim ProfileIdFor + IsProfileClosingOrDeleting from zan_window_group.cc
"""
    + take(
        GROUP_SRC,
        "std::string ProfileIdFor(const Profile* profile) {",
        "base::DictValue RectToDict(",
    )
    + take(
        GROUP_SRC,
        "bool IsProfileClosingOrDeleting(const Profile* profile) {",
        "ZanWindowGroup::ZanWindowGroup(",
    )
    + r"""
struct ZanWindowGroup {
  BrowserWindowInterface* host_ = nullptr;
  Profile* active_profile_ = nullptr;
  std::map<Profile*, raw_ptr<BrowserWindowInterface>> members_;
  BrowserWindowInterface fake_member;

  std::map<Profile*, raw_ptr<BrowserWindowInterface>> GetSurvivingMembers() const {
    return members_;
  }
  void RescueSurvivingMembers();
  void DestroyAllMembers();
  BrowserWindowInterface* EnsureMember(Profile* member_profile,
                                       const GURL& /*initial_url*/) {
"""
    + take(
        GROUP_SRC,
        "  if (!host_ || !host_->GetProfile() || !member_profile ||",
        "  if (auto it = members_.find(member_profile)",
    )
    + r"""
    fake_member.prof = member_profile;
    fake_member.model.tab_count = 1;
    members_[member_profile] = &fake_member;
    return &fake_member;
  }
  bool ShowProfile(Profile* target_profile, const GURL& initial_url) {
    if (!host_ || !target_profile) return false;
    if (target_profile == host_->GetProfile()) {
      active_profile_ = target_profile;
      return true;
    }
"""
    + take(
        GROUP_SRC,
        "  // Block switching an OTR/Guest host onto a member Profile",
        "  BrowserWindowInterface* member = EnsureMember(",
    )
    + r"""
    BrowserWindowInterface* member = EnsureMember(target_profile, initial_url);
    if (!member) return false;
    active_profile_ = target_profile;
    return true;
  }
};

struct ZanWindowGroupManager {
  std::map<BrowserWindowInterface*, std::shared_ptr<ZanWindowGroup>> groups_;
  std::set<BrowserWindowInterface*> member_browsers_;
  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager mgr;
    return &mgr;
  }
  std::vector<ZanWindowGroup*> GetGroupsForHostProfile(Profile* host_profile) const {
"""
    + take(
        GROUP_SRC,
        "  std::vector<ZanWindowGroup*> out;",
        "bool ZanWindowGroupManager::HasActiveMembersForHostProfile(",
    )
    + r"""
  bool HasActiveMembersForHostProfile(Profile* host_profile) const {
"""
    + take(
        GROUP_SRC,
        "  if (!host_profile) {\n    return false;\n  }",
        "\n}\n\nvoid ZanWindowGroupManager::RescueSurvivingMembersForHostProfile(",
    )
    + r"""
  }
  void RescueSurvivingMembersForHostProfile(Profile* host_profile) {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::RescueSurvivingMembersForHostProfile(",
        "\n}\n\nbase::CallbackListSubscription",
    ).split("{\n", 1)[1]
    + r"""
  }
};

bool IsMemberBrowser(BrowserWindowInterface* b) {
  return ZanWindowGroupManager::GetInstance()->member_browsers_.contains(b);
}

"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroup::RescueSurvivingMembers() {",
        "void ZanWindowGroup::OnBrowserClosed(",
    ).replace("member.get()", "member").replace("it->second.get()", "it->second")
    + r"""

// Verbatim OrphanReconcile + HasSurvivingRegularHost + EnsureSurvivingHostAfterRemoval
// + ZanProfileRemovalObserver from zan_invar_sidebar.cc
"""
    + take(
        SIDEBAR_SRC,
        "bool& OrphanReconcileNeeded() {",
        "base::flat_map<BrowserWindowInterface*, ZanInvarSidebar*>&",
    )
    + r"""

struct ZanInvarSidebar {
  BrowserWindowInterface* browser_ = nullptr;
  int reply_count = 0;
  bool last_reply_ok = false;
  string last_reply_err;
  string active_profile_id_stub = "Profile 1";
  base::flat_map<string, int> tab_placements_by_profile_;

  string GetActiveProfileId() const { return active_profile_id_stub; }

  void Reply(int32_t, uint64_t, bool ok, const base::Value& val) {
    ++reply_count;
    last_reply_ok = ok;
    if (const string* s = val.GetIfString()) {
      last_reply_err = *s;
    } else {
      last_reply_err.clear();
    }
  }

  void HandleCreateSpace(int32_t reply_surface_id,
                         uint64_t req_id,
                         const base::DictValue& params) {
    const std::string method = "createSpace";
    auto* store = ZanSharedStore::GetInstance();
    auto send_write_reply = [this, reply_surface_id, req_id](
                                bool ok, uint64_t, std::string err,
                                base::DictValue) {
      Reply(reply_surface_id, req_id, ok,
            ok ? base::Value(true) : base::Value(std::move(err)));
    };
"""
    + take(
        SIDEBAR_SRC,
        '    if (method == "createSpace") {',
        '    const std::string* id = params.FindString("id");',
    )
    + r"""
  }

  void HandleDeleteProfile(int32_t reply_surface_id,
                           uint64_t req_id,
                           const base::DictValue& params) {
    const std::string method = "deleteProfile";
"""
    + take(
        SIDEBAR_SRC,
        '  if (method == "deleteProfile") {',
        '  Reply(reply_surface_id, req_id, false, base::Value("unknown_method"));',
    )
    + r"""
  }

  void ApplyDeleteBroadcast(const base::DictValue& payload) {
    auto* self = this;
    const std::string* scope = payload.FindString("scope");
    const std::string* changed_pid = payload.FindString("profileId");
"""
    + take(
        SIDEBAR_SRC,
        '                if (scope && *scope == "deleteProfile") {',
        '                if (const base::DictValue* data = payload.FindDict("data")) {',
    )
    + r"""
    }
  }

  void RunRestoreRollback(const string& restore_pid, bool created_wc) {
    base::DictValue backup_item;
"""
    + take(
        SIDEBAR_SRC,
        "                if (!created_wc) {",
        "                  if (self) {",
    )
    + r"""
    }
  }

  void RunPendingArchiveWrite(const string& profile_id) {
    struct Pending {
      string profile_id;
      int32_t reply_surface_id = 1;
      uint64_t req_id = 99;
    } pending{profile_id};
    base::DictValue archived;
    auto* store = ZanSharedStore::GetInstance();
"""
    + take(
        SIDEBAR_SRC,
        "      if (GlobalProfileMigrationGate().state(pending.profile_id) ==",
        "      store->WriteProfile(",
    ).replace("continue;", "return;")
    + r"""
    store->WriteProfile(pending.profile_id, std::move(archived), 0,
                        [](bool, uint64_t, string, base::DictValue) {});
  }
};

auto CaptureWriteProfileStep(string profile_id,
                             uint64_t migration_token,
                             base::DictValue profile_patch) {
"""
    + take(
        SIDEBAR_SRC,
        "  auto write_profile_step = base::BindOnce(",
        "\n  if (!GlobalProfileMigrationGate().IsMigrationTokenActive(profile_id,",
    )
    + r"""
  return write_profile_step;
}

std::pair<std::set<string>, string> CollectReconcileLiveIds(ProfileManager* pm) {
"""
    + take(
        SIDEBAR_SRC,
        "  std::set<std::string> live_ids;",
        "  if (live_ids.empty()) {",
    )
    + r"""
  return {std::move(live_ids), std::move(fallback_pid)};
}

}  // namespace zan

int main() {
  using namespace zan;
  ProfileManager pm;
  BrowserProcess bp;
  bp.pm = &pm;
  g_browser_process = &bp;
  auto* store = ZanSharedStore::GetInstance();
  auto* gbc = GlobalBrowserCollection::GetInstance();

  // 1. Single-owner ZanProfileRemovalObserver lifecycle:
  //    Attaches once, locks gate ONLY on permanent deletion commit (NEVER on Stay),
  //    cleans ZanSharedStore with permanent=true, re-arms OrphanReconcileNeeded
  //    on transient failure, unlocks on OnProfileAdded, and detaches on teardown!
  {
    ZanProfileRemovalObserver::EnsureAttached(&pm);
    Expect(pm.observers.size() == 1 && pm.storage.observers.size() == 1,
           "ZanProfileRemovalObserver attached cleanly to ProfileManager & Storage");

    Profile def_p{"Default"}, p1{"Profile 1"};
    pm.storage.entries[def_p.GetPath()] = {"Default", false};
    pm.storage.entries[p1.GetPath()] = {"Profile 1", false};
    auto& gate = GlobalProfileMigrationGate();
    gate.OnStoreRead("Profile 1", "ok", "ok");

    // 1a. During beforeunload / Stay (before Chromium commits deletion):
    //     Profile stays kReady -> archive rollback & PendingArchive SUCCEED!
    ZanInvarSidebar sb;
    store->write_profile_calls = 0;
    sb.RunRestoreRollback("Profile 1", /*created_wc=*/false);
    sb.RunPendingArchiveWrite("Profile 1");
    Expect(store->write_profile_calls == 2,
           "during beforeunload / after Stay, archive rollback & PendingArchive still succeed");

    // 1b. Chromium irreversibly commits deletion: OnProfileMarkedForPermanentDeletion
    //     sets kDeleting immediately -> late archive rollback, PendingArchive, AND
    //     in-flight legacy migration are ALL blocked!
    pm.NotifyMarkedForPermanentDeletion(&p1);
    Expect(!gate.IsWritable("Profile 1") &&
               gate.state("Profile 1") == ProfileMigrationState::kDeleting,
           "OnProfileMarkedForPermanentDeletion locks Profile in kDeleting");
    store->write_profile_calls = 0;
    sb.RunRestoreRollback("Profile 1", /*created_wc=*/false);
    sb.RunPendingArchiveWrite("Profile 1");
    Expect(store->write_profile_calls == 0,
           "after commit, restoreArchivedTab rollback & PendingArchive cannot resurrect Profile");

    // 1c. OnProfileWillBeRemoved deletes ZanSharedStore with permanent=true and
    //     picks visible survivor Default; transient store error arms retry!
    store->delete_calls = 0;
    store->next_delete_ok = false;
    OrphanReconcileNeeded() = false;
    pm.NotifyWillBeRemoved(p1.GetPath());
    Expect(store->delete_calls == 1 && store->last_delete_pid == "Profile 1" &&
               store->last_delete_fallback == "Default" &&
               store->last_delete_permanent,
           "OnProfileWillBeRemoved cleans ZanSharedStore with permanent=true & visible fallback");
    Expect(OrphanReconcileNeeded(),
           "transient DeleteProfile failure re-arms OrphanReconcileNeeded");
    store->next_delete_ok = true;

    // 1d. OnProfileAdded resets gate for fresh Profile; OnProfileManagerDestroying
    //     detaches both observations cleanly (0 dangling observers on shutdown!).
    pm.NotifyAdded(p1.GetPath());
    Expect(gate.state("Profile 1") == ProfileMigrationState::kUnchecked,
           "OnProfileAdded resets gate for recreated/new Profile");
    pm.NotifyDestroying();
    Expect(pm.observers.empty() && pm.storage.observers.empty(),
           "OnProfileManagerDestroying detaches both ScopedObservations cleanly");
  }

  // 2. Late legacy migration WriteGlobal -> WriteProfile blocked after commit.
  {
    auto& gate = GlobalProfileMigrationGate();
    store->write_profile_calls = 0;
    Expect(gate.OnStoreRead("LateMig", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "LateMig starts migration");
    const uint64_t tok1 = gate.ActiveMigrationToken("LateMig");
    auto step1 = CaptureWriteProfileStep("LateMig", tok1, base::DictValue());
    gate.MarkDeleting("LateMig");
    step1(true, 1u, string(), base::DictValue());
    Expect(store->write_profile_calls == 0 && !gate.IsWritable("LateMig"),
           "in-flight migration callback blocked after MarkDeleting");
    gate.ResetProfile("LateMig");
  }

  // 3. ZanWindowGroup OTR-safe lookup & UnloadController-driven late-member lock:
  //    No custom lock state — blocks while host A1 has is_attempting_to_close_browser()
  //    and automatically unblocks when Chromium resets UnloadController on Stay!
  {
    gbc->browsers.clear();
    Profile reg_a{"A"}, otr_a{"A", true, false, &reg_a}, prof_b{"B"};
    BrowserWindowInterface host_a1, host_a2, host_otr;
    host_a1.prof = &reg_a;
    host_a2.prof = &reg_a;
    host_otr.prof = &otr_a;
    gbc->browsers = {&host_a1, &host_a2, &host_otr};

    auto g_otr = std::make_shared<ZanWindowGroup>();
    g_otr->host_ = &host_otr;
    g_otr->active_profile_ = &otr_a;
    Expect(!g_otr->ShowProfile(&prof_b, GURL("about:blank")),
           "OTR host refuses attaching member Profile B");

    BrowserWindowInterface pre_mem;
    pre_mem.prof = &prof_b;
    pre_mem.model.tab_count = 1;
    g_otr->members_[&prof_b] = &pre_mem;
    auto* mgr = ZanWindowGroupManager::GetInstance();
    mgr->groups_[&host_otr] = g_otr;
    Expect(mgr->GetGroupsForHostProfile(&reg_a).size() == 1 &&
               mgr->HasActiveMembersForHostProfile(&reg_a),
           "OTR host matched by GetOriginalProfile() in active-member check");
    mgr->groups_.clear();

    // Host A1 enters ordinary single-window beforeunload while A2 stays open:
    // A1 refuses late members, while sibling A2 remains usable!
    auto g_a1 = std::make_shared<ZanWindowGroup>();
    g_a1->host_ = &host_a1;
    g_a1->active_profile_ = &reg_a;
    auto g_a2 = std::make_shared<ZanWindowGroup>();
    g_a2->host_ = &host_a2;
    g_a2->active_profile_ = &reg_a;
    host_a1.unload.attempting_close = true;
    Expect(!g_a1->ShowProfile(&prof_b, GURL("about:blank")),
           "closing host A1 blocks late member attachment on A1 itself");
    Expect(g_a2->ShowProfile(&prof_b, GURL("about:blank")),
           "ordinary close of A1 does NOT block sibling host A2");
    g_a2->members_.clear();
    // When Chromium runs CloseAllBrowsersWithProfile(A), ALL browsers of A
    // (A1, A2, host_otr) enter attempting_close -> A2 also blocks late B!
    host_a2.unload.attempting_close = true;
    host_otr.unload.attempting_close = true;
    Expect(!g_a2->ShowProfile(&prof_b, GURL("about:blank")),
           "CloseAllBrowsersWithProfile blocks late member B on A2");
    // Stay -> Chromium clears attempting_close -> A2 immediately unblocks!
    host_a1.unload.attempting_close = false;
    host_a2.unload.attempting_close = false;
    host_otr.unload.attempting_close = false;
    Expect(g_a2->ShowProfile(&prof_b, GURL("about:blank")),
           "Stay automatically unblocks host A2 member attachment with zero custom locks");
    gbc->browsers.clear();
  }

  // 4. Full production deleteProfile handler:
  //    - Guest & OTR requester rejected BEFORE calling DeleteProfileHelper;
  //    - Concurrent beforeunload on the ONLY other profile blocks deleting the
  //      last surviving profile, and automatically unblocks on Stay;
  //    - Active members on host reject with profile_has_active_member_tabs;
  //    - Post-commit fallback callback opens a new window ONLY when no regular
  //      non-member Host window remains alive (never shows hidden members!).
  {
    pm.storage.entries.clear();
    pm.loaded_profiles.clear();
    pm.delete_helper.schedule_calls = 0;
    gbc->browsers.clear();
    auto* mgr = ZanWindowGroupManager::GetInstance();
    mgr->groups_.clear();
    mgr->member_browsers_.clear();

    Profile def_p{"Default"}, p1{"Profile 1"},
        otr{"Default", true, false, &def_p}, guest{"Guest", false, true, nullptr};
    pm.storage.entries[def_p.GetPath()] = {"Default", false};
    pm.storage.entries[p1.GetPath()] = {"Profile 1", false};
    pm.loaded_profiles[def_p.GetPath()] = &def_p;
    pm.loaded_profiles[p1.GetPath()] = &p1;

    BrowserWindowInterface b_def, b_p1, b_otr, b_guest;
    b_def.prof = &def_p;
    b_p1.prof = &p1;
    b_otr.prof = &otr;
    b_guest.prof = &guest;
    gbc->browsers = {&b_def, &b_p1};

    base::DictValue del_p1;
    del_p1.Set("id", "Profile 1");
    base::DictValue del_def;
    del_def.Set("id", "Default");

    ZanInvarSidebar sb;
    sb.browser_ = &b_otr;
    sb.HandleDeleteProfile(1, 10, del_p1);
    Expect(!sb.last_reply_ok && sb.last_reply_err == "off_the_record_disallowed" &&
               pm.delete_helper.schedule_calls == 0,
           "OTR requester rejected before MaybeScheduleProfileForDeletion");

    sb.browser_ = &b_guest;
    sb.HandleDeleteProfile(1, 11, del_p1);
    Expect(!sb.last_reply_ok && sb.last_reply_err == "off_the_record_disallowed" &&
               pm.delete_helper.schedule_calls == 0,
           "Guest requester rejected before MaybeScheduleProfileForDeletion");

    // If Profile 1 is mid-beforeunload, Default cannot be deleted too!
    sb.browser_ = &b_def;
    b_p1.unload.attempting_close = true;
    sb.HandleDeleteProfile(1, 12, del_def);
    Expect(!sb.last_reply_ok && sb.last_reply_err == "cannot_delete_last_profile" &&
               pm.delete_helper.schedule_calls == 0,
           "cannot delete Default while sole other Profile 1 is mid-beforeunload");

    // Once Profile 1 clicks Stay, deleting Profile 1 is allowed again!
    b_p1.unload.attempting_close = false;
    sb.HandleDeleteProfile(1, 13, del_p1);
    Expect(sb.last_reply_ok && pm.delete_helper.schedule_calls == 1 &&
               pm.delete_helper.last_path == p1.GetPath(),
           "regular deleteProfile delegates cleanly to MaybeScheduleProfileForDeletion");

    // Fallback callback: while b_def Host is alive, do NOT open extra window;
    // even if a hidden member browser exists, only non-member regular hosts count!
    profiles::g_open_window_calls = 0;
    profiles::g_last_opened_profile = nullptr;
    pm.delete_helper.last_callback(&def_p);
    Expect(profiles::g_open_window_calls == 0,
           "fallback callback does not open duplicate window when regular Host lives");

    // If only an OTR window (and/or a member window) remains, open a fresh Host!
    gbc->browsers = {&b_otr};
    pm.delete_helper.last_callback(&def_p);
    Expect(profiles::g_open_window_calls == 1 &&
               profiles::g_last_opened_profile == &def_p,
           "fallback callback opens surviving Profile window when 0 regular Hosts remain");

    // Deleting a profile already marked kDeleting returns profile_deleting.
    GlobalProfileMigrationGate().MarkDeleting("Profile 1");
    sb.HandleDeleteProfile(1, 14, del_p1);
    Expect(!sb.last_reply_ok && sb.last_reply_err == "profile_deleting",
           "already-deleting profile rejected with profile_deleting");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
    // 6. Astra PR #59 R1 regression probes (ALL 2 P1 + 4 C++ P2 ingested):
    // 6a. Sole host A self-delete with warm survivor B (no windows):
    //     Branch A (M159 invokes callback BEFORE closing A) AND
    //     Branch B (B already last-used, M159 skips callback entirely!) ->
    //     BOTH open EXACTLY 1 surviving B window (0 duplicates, never 0 windows)!
    {
      ZanProfileRemovalObserver::EnsureAttached(&pm);
      pm.storage.entries.clear();
      pm.loaded_profiles.clear();
      pm.cold_profiles.clear();
      pm.pending_loads.clear();
      pm.delete_helper.schedule_calls = 0;
      pm.delete_helper.last_path = base::FilePath();
      gbc->browsers.clear();
      profiles::g_open_window_calls = 0;
      profiles::g_last_opened_profile = nullptr;
      profiles::g_opened_hosts.clear();

      Profile a{"Default"}, b{"Profile 1"};
      pm.storage.entries[a.GetPath()] = {a.id, false};
      pm.storage.entries[b.GetPath()] = {b.id, false};
      pm.loaded_profiles[a.GetPath()] = &a;
      pm.loaded_profiles[b.GetPath()] = &b;
      BrowserWindowInterface wa;
      wa.prof = &a;
      gbc->browsers = {&wa};

      ZanInvarSidebar sb;
      sb.browser_ = &wa;
      base::DictValue del_a;
      del_a.Set("id", a.id);
      sb.HandleDeleteProfile(1, 100, del_a);
      Expect(sb.last_reply_ok && pm.delete_helper.schedule_calls == 1,
             "P1-1a: initial delete scheduled");
      // M159 lifetime_desktop.cc:261 invokes on_close_success BEFORE closing wa!
      pm.NotifyMarkedForPermanentDeletion(&a);
      pm.NotifyWillBeRemoved(a.GetPath());
      pm.storage.entries.erase(a.GetPath());
      pm.delete_helper.last_callback(&b);
      Expect(profiles::g_open_window_calls == 1 &&
                 profiles::g_last_opened_profile == &b,
             "P1-1a: warm survivor B opened EXACTLY once even while A is still in GlobalBrowserCollection");

      // Branch B: B already last-used -> Chromium skips last_callback completely!
      GlobalProfileMigrationGate().ResetProfile(a.id);
      pm.storage.entries[a.GetPath()] = {a.id, false};
      gbc->browsers = {&wa};
      profiles::g_open_window_calls = 0;
      profiles::g_last_opened_profile = nullptr;
      profiles::g_opened_hosts.clear();
      pm.NotifyMarkedForPermanentDeletion(&a);
      pm.NotifyWillBeRemoved(a.GetPath());
      pm.storage.entries.erase(a.GetPath());
      Expect(profiles::g_open_window_calls == 1 &&
                 profiles::g_last_opened_profile == &b,
             "P1-1b: warm last-used survivor B opened once via OnProfileWillBeRemoved even when helper skips callback");

      // Branch C: cold survivor B (not in loaded_profiles) -> LoadProfileByPath opens B once!
      GlobalProfileMigrationGate().ResetProfile(a.id);
      pm.storage.entries[a.GetPath()] = {a.id, false};
      pm.loaded_profiles.erase(b.GetPath());
      pm.cold_profiles[b.GetPath()] = &b;
      gbc->browsers = {&wa};
      profiles::g_open_window_calls = 0;
      profiles::g_last_opened_profile = nullptr;
      profiles::g_opened_hosts.clear();
      pm.NotifyMarkedForPermanentDeletion(&a);
      pm.NotifyWillBeRemoved(a.GetPath());
      pm.FlushPendingLoads();
      Expect(profiles::g_open_window_calls == 1 &&
                 profiles::g_last_opened_profile == &b,
             "P1-1c: cold survivor B loaded & opened once via EnsureSurvivingHostAfterRemoval");

      // 6b. P2-1: Stale createSpace targeting removed/deleting owner is rejected!
      store->write_global_calls = 0;
      store->last_global_space_owner.clear();
      base::DictValue delayed_space;
      delayed_space.Set("name", "Work");
      delayed_space.Set("profileId", a.id);
      sb.HandleCreateSpace(1, 101, delayed_space);
      Expect(!sb.last_reply_ok && store->write_global_calls == 0 &&
                 store->last_global_space_owner.empty(),
             "P2-1: stale createSpace for removed/deleting owner writes 0 globals");

      // 6c. P2-3: Duplicate deleteProfile while target is mid-beforeunload returns
      //     profile_deleting with 0 extra schedule calls, and retry succeeds on Stay!
      pm.NotifyAdded(a.GetPath());
      pm.storage.entries[a.GetPath()] = {a.id, false};
      pm.loaded_profiles[a.GetPath()] = &a;
      pm.loaded_profiles[b.GetPath()] = &b;
      BrowserWindowInterface wb1, wb2;
      wb1.prof = &b;
      wb2.prof = &b;
      gbc->browsers = {&wa, &wb1};
      pm.delete_helper.schedule_calls = 0;
      pm.delete_helper.last_path = base::FilePath();
      sb.browser_ = &wb1;
      sb.HandleDeleteProfile(1, 102, del_a);
      Expect(sb.last_reply_ok && pm.delete_helper.schedule_calls == 1,
             "P2-3: first deleteProfile succeeds");
      wa.unload.attempting_close = true;
      sb.HandleDeleteProfile(1, 103, del_a);
      Expect(!sb.last_reply_ok && sb.last_reply_err == "profile_deleting" &&
                 pm.delete_helper.schedule_calls == 1,
             "P2-3: duplicate deleteProfile during beforeunload returns profile_deleting");
      wa.unload.attempting_close = false;
      pm.delete_helper.last_path = base::FilePath();
      sb.HandleDeleteProfile(1, 104, del_a);
      Expect(sb.last_reply_ok && pm.delete_helper.schedule_calls == 2,
             "P2-3: Stay clears attempting_close so retry deleteProfile succeeds");

      // 6d. P2-2: Ordinary close of B1 (with B2 open) does NOT block deleting A!
      gbc->browsers = {&wa, &wb1, &wb2};
      wb1.unload.attempting_close = true;
      pm.delete_helper.last_path = base::FilePath();
      sb.HandleDeleteProfile(1, 105, del_a);
      Expect(sb.last_reply_ok,
             "P2-2: ordinary close of B1 while B2 stays open allows deleting A");
      wb1.unload.attempting_close = false;

      // 6e. P1-2: Native Profile Picker deleting Host A rescues surviving Member B's
      //     live tabs intact into a real top-level B Host (0 non-empty member closes)!
      gbc->browsers = {&wa, &wb1};
      g_widget_closes = 0;
      g_non_empty_member_closes = 0;
      g_moved_tabs_total = 0;
      g_created_browsers.clear();
      g_allow_create_browser = true;
      wb1.model.tab_count = 3;
      auto* mgr = ZanWindowGroupManager::GetInstance();
      mgr->groups_.clear();
      mgr->member_browsers_.clear();
      mgr->member_browsers_.insert(&wb1);
      auto g = std::make_shared<ZanWindowGroup>();
      g->host_ = &wa;
      g->active_profile_ = &b;
      g->members_[&b] = &wb1;
      mgr->groups_[&wa] = g;
      Expect(mgr->HasActiveMembersForHostProfile(&a),
             "P1-2: Settings guard still detects active member on Host A");
      // Native Profile Picker skips Settings and triggers OnProfileMarkedForPermanentDeletion(A)!
      pm.NotifyMarkedForPermanentDeletion(&a);
      g->DestroyAllMembers();
      Expect(g_moved_tabs_total == 3 && wb1.model.tab_count == 0 &&
                 g_non_empty_member_closes == 0 &&
                 g_created_browsers.size() == 1 &&
                 g_created_browsers[0]->model.tab_count == 3,
             "P1-2: native Picker host deletion rescues all 3 live tabs of B intact with 0 non-empty member closes");
      mgr->groups_.clear();
      mgr->member_browsers_.clear();
      g_created_browsers.clear();
      GlobalProfileMigrationGate().ResetProfile(a.id);

      // 6f. P2-4: Live Profile receiving legacy permanent=false reset (kUnchecked)
      //     does NOT drop in-flight PendingArchive or restore rollback!
      GlobalProfileMigrationGate().OnStoreRead(a.id, "ok", "ok");
      base::DictValue legacy_reset;
      legacy_reset.Set("scope", "deleteProfile");
      legacy_reset.Set("profileId", a.id);
      legacy_reset.Set("permanent", false);
      sb.ApplyDeleteBroadcast(legacy_reset);
      store->write_profile_calls = 0;
      sb.last_reply_err.clear();
      sb.RunPendingArchiveWrite(a.id);
      sb.RunRestoreRollback(a.id, /*created_wc=*/false);
      Expect(store->write_profile_calls == 2 &&
                 sb.last_reply_err != "profile_deleting",
             "P2-4: live profile in kUnchecked after legacy reset keeps archive & restore rollback");

      pm.NotifyDestroying();
      gbc->browsers.clear();
      profiles::g_opened_hosts.clear();
    }

    pm.NotifyDestroying();
    Expect(pm.observers.empty() && pm.storage.observers.empty(),
           "ZanProfileRemovalObserver detached cleanly on final teardown");
    gbc->browsers.clear();
  }

  // 5. Startup orphan reconcile retains IsOmitted() + deleteProfile broadcast semantics.
  {
    pm.storage.entries.clear();
    pm.storage.entries[base::FilePath("/ud/Default")] = {"Default", false};
    pm.storage.entries[base::FilePath("/ud/Profile 1")] = {"Profile 1", true};
    auto [live_ids, fb] = CollectReconcileLiveIds(&pm);
    Expect(live_ids.size() == 2 && live_ids.contains("Profile 1") &&
               fb == "Default",
           "reconcile retains IsOmitted() Profile 1 and picks visible Default");

    auto& gate = GlobalProfileMigrationGate();
    ZanInvarSidebar sb;
    base::DictValue perm_ev;
    perm_ev.Set("scope", "deleteProfile");
    perm_ev.Set("profileId", "Gone");
    perm_ev.Set("permanent", true);
    sb.ApplyDeleteBroadcast(perm_ev);
    Expect(gate.OnStoreRead("Gone", "ok", "not_found") ==
               StoreReadAction::kNone,
           "permanent=true broadcast locks deleted profile");

    gate.MarkDeleting("Default");
    base::DictValue legacy_ev;
    legacy_ev.Set("scope", "deleteProfile");
    legacy_ev.Set("profileId", "Default");
    legacy_ev.Set("permanent", false);
    sb.ApplyDeleteBroadcast(legacy_ev);
    Expect(gate.OnStoreRead("Default", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "legacy permanent=false broadcast unlocks live profile");
    gate.ResetProfile("Default");
    gate.ResetProfile("Gone");
  }

  std::cout << "DELETE_LIFECYCLE_TEST_OK (" << g_assertions
            << " assertions passed)\n";
  return 0;
}
"""
)


def main() -> int:
    cxx = os.environ.get("CXX", "clang++")
    is_unix = platform.system() in ("Darwin", "Linux")
    with TemporaryDirectory() as tmp:
        src = Path(tmp) / "delete_lifecycle_test.cc"
        exe = Path(tmp) / (
            "delete_lifecycle_test.exe" if not is_unix else "delete_lifecycle_test"
        )
        src.write_text(HARNESS_CODE, encoding="utf-8")
        cmd = [
            cxx,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'engine/overlay'}",
        ]
        if is_unix:
            cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        cmd += [
            str(ZAN_DIR / "zan_profile_gate.cc"),
            str(src),
            "-o",
            str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
