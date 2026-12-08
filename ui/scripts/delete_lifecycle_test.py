#!/usr/bin/env python3
"""Production C++20 lifecycle regression tests for Stage 3B-2a deleteProfile.

Extracts and runs the REAL production logic from `zan_invar_sidebar.cc` and
`zan_window_group.cc` together with `zan_profile_delete.cc` and
`zan_profile_gate.cc` under `-Wall -Wextra -Werror` (and ASan/UBSan on
macOS/Linux), exercising:
  1. In-flight legacy migration token invalidation across WriteGlobal -> WriteProfile;
  2. OTR/Incognito host protection & deleting-host member attachment lock;
  3. Startup orphan reconcile ID collection retaining IsOmitted() profiles;
  4. `deleteProfile` broadcast `permanent` flag vs OnProfileWasRemoved ordering;
  5. Guest/OTR requester rejection BEFORE coordinator/close/delete;
  6. In-flight `restoreArchivedTab` rollback & `PendingArchive` write-back
     blocked after MarkDeleting while preserved on normal window close;
  7. Verbatim `PendingProfileDeleteSession` using `UnloadController` +
     `chrome::AddClosingAllBrowsersCallback`:
     - Stay (`OnBeforeUnloadResult(false)`) NEVER cancels downloads, NEVER shuts
       down SessionService, resets UnloadController, closes hidden handoff host,
       and allows immediate retry;
     - Overlapping global quit (`OnClosingAllBrowsersChanged`) releases all locks
       and keep-alives immediately so Cmd+Q Stay never leaves stuck locks;
     - Mid-flight closure of `preallocated_handoff_host_` (or of the sole
       surviving host) re-allocates & shows a replacement host before commit
       (guaranteeing >= 1 visible normal window), and aborts cleanly if
       re-allocation fails;
     - Unloaded profile deletion & transient store failure re-arming retry.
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
#include "chrome/browser/ui/zan/zan_profile_delete.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"

#include <algorithm>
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
  bool is_valid() const { return !spec.empty(); }
};

namespace base {
template <class K, class V>
using flat_map = std::map<K, V>;

template <class T>
using raw_ptr = T*;

template <class T>
class AutoReset {
 public:
  AutoReset(T* ptr, T new_val) : ptr_(ptr), old_(*ptr) { *ptr_ = new_val; }
  ~AutoReset() { *ptr_ = old_; }
 private:
  T* ptr_;
  T old_;
};

struct CallbackListSubscription {
  std::function<void()> unsub;
  CallbackListSubscription() = default;
  explicit CallbackListSubscription(std::function<void()> fn)
      : unsub(std::move(fn)) {}
  CallbackListSubscription(CallbackListSubscription&& o) noexcept
      : unsub(std::move(o.unsub)) {
    o.unsub = nullptr;
  }
  CallbackListSubscription& operator=(CallbackListSubscription&& o) noexcept {
    if (this != &o) {
      if (unsub) unsub();
      unsub = std::move(o.unsub);
      o.unsub = nullptr;
    }
    return *this;
  }
  ~CallbackListSubscription() {
    if (unsub) unsub();
  }
};

template <class T>
class NoDestructor {
 public:
  T& operator*() { return val_; }
  T* operator->() { return &val_; }
 private:
  T val_{};
};

template <class T>
struct WeakPtr {
  std::shared_ptr<T*> slot;
  WeakPtr() = default;
  explicit WeakPtr(std::shared_ptr<T*> s) : slot(std::move(s)) {}
  explicit operator bool() const { return slot && *slot != nullptr; }
  T* operator->() const { return *slot; }
  T* get() const { return slot ? *slot : nullptr; }
};

template <class T>
struct WeakPtrFactory {
  std::shared_ptr<T*> slot;
  explicit WeakPtrFactory(T* obj) : slot(std::make_shared<T*>(obj)) {}
  ~WeakPtrFactory() { *slot = nullptr; }
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>(slot); }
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
  bool operator==(const FilePath& o) const { return p == o.p; }
  bool operator!=(const FilePath& o) const { return p != o.p; }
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
  DictValue* GetIfDict() { return dict.get(); }
  const DictValue* GetIfDict() const { return dict.get(); }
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
  const DictValue* FindDict(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfDict();
  }
};

Value::Value(DictValue d) : dict(std::make_shared<DictValue>(std::move(d))) {}

template <class F, class... Args>
auto BindOnce(F f, Args... args) {
  return [f = std::move(f), ... args = std::move(args)](auto&&... rest) mutable {
    if constexpr (std::is_member_function_pointer_v<F>) {
      auto tup = std::forward_as_tuple(args...);
      auto& weak = std::get<0>(tup);
      if (weak) {
        std::apply(
            [&](auto&&, auto&&... bound) {
              (weak.get()->*f)(std::forward<decltype(bound)>(bound)...,
                               std::forward<decltype(rest)>(rest)...);
            },
            std::move(tup));
      }
    } else {
      f(std::move(args)..., std::forward<decltype(rest)>(rest)...);
    }
  };
}

template <class F, class W>
auto BindRepeating(F f, W weak) {
  return [f, weak](auto&&... rest) {
    if (weak) {
      (weak.get()->*f)(std::forward<decltype(rest)>(rest)...);
    }
  };
}

inline auto DoNothing() {
  return [](auto&&...) {};
}
}  // namespace base

using base::raw_ptr;

namespace zan {
ProfileMigrationGate& GlobalProfileMigrationGate() {
  static ProfileMigrationGate gate;
  return gate;
}
bool& OrphanReconcileNeeded() {
  static bool needed = false;
  return needed;
}
}  // namespace zan

// --- Minimal Chromium stand-ins for verbatim PendingProfileDeleteSession &
//     UnloadController / ClosingAllBrowsers / ZanWindowGroup tests ---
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

namespace views {
struct Widget {
  int show_calls = 0;
  int close_calls = 0;
  bool visible = false;
  void Show() { ++show_calls; visible = true; }
  void Close() { ++close_calls; visible = false; }
  void Hide() { visible = false; }
  void SetVisibilityChangedAnimationsEnabled(bool) {}
};
}  // namespace views

struct TabStripModel {
  int tab_count = 0;
  bool empty() const { return tab_count == 0; }
  int count() const { return tab_count; }
};

struct UnloadController {
  bool has_beforeunload = false;
  bool confirmed = false;
  int run_calls = 0;
  int reset_calls = 0;
  std::function<void(bool)> pending_cb;

  bool RunBeforeUnloadForShutdown(bool skip_beforeunload,
                                  std::function<void(bool)> cb) {
    ++run_calls;
    if (skip_beforeunload || !has_beforeunload || confirmed) {
      return false;
    }
    pending_cb = std::move(cb);
    return true;
  }
  void ResetBeforeUnloadForShutdown() {
    ++reset_calls;
    confirmed = false;
    pending_cb = nullptr;
  }
  void Deliver(bool proceed) {
    if (proceed) confirmed = true;
    auto cb = std::move(pending_cb);
    pending_cb = nullptr;
    if (cb) cb(proceed);
  }
  static UnloadController* From(struct BrowserWindowInterface* b);
};

struct BrowserWindowInterface {
  enum Type { TYPE_NORMAL, TYPE_APP };
  enum class CreationStatus { kOk, kError };
  Type type = TYPE_NORMAL;
  bool is_member = false;
  Profile* prof = nullptr;
  TabStripModel model;
  views::Widget widget;
  UnloadController unload;
  Type GetType() const { return type; }
  Profile* GetProfile() { return prof; }
  const Profile* GetProfile() const { return prof; }
  TabStripModel* GetTabStripModel() { return &model; }
  const TabStripModel* GetTabStripModel() const { return &model; }
};

UnloadController* UnloadController::From(BrowserWindowInterface* b) {
  return b ? &b->unload : nullptr;
}

namespace zan {
bool IsMemberBrowser(const BrowserWindowInterface* b) {
  return b && b->is_member;
}
}  // namespace zan

struct BrowserView {
  BrowserWindowInterface* b = nullptr;
  views::Widget* GetWidget() { return b ? &b->widget : nullptr; }
  static BrowserView* GetBrowserViewForBrowser(BrowserWindowInterface* br) {
    static std::map<BrowserWindowInterface*, BrowserView> views_map;
    if (!br) return nullptr;
    auto& bv = views_map[br];
    bv.b = br;
    return &bv;
  }
};

struct BrowserCollectionObserver {
  virtual ~BrowserCollectionObserver() = default;
  virtual void OnBrowserClosed(BrowserWindowInterface*) {}
};

struct GlobalBrowserCollection {
  std::vector<BrowserWindowInterface*> browsers;
  std::set<BrowserCollectionObserver*> observers;
  static GlobalBrowserCollection* GetInstance() {
    static GlobalBrowserCollection inst;
    return &inst;
  }
  void AddBrowser(BrowserWindowInterface* b) { browsers.push_back(b); }
  void RemoveBrowser(BrowserWindowInterface* b) {
    browsers.erase(std::remove(browsers.begin(), browsers.end(), b),
                   browsers.end());
    auto copy = observers;
    for (auto* o : copy) o->OnBrowserClosed(b);
  }
  void AddObserver(BrowserCollectionObserver* o) { observers.insert(o); }
  void RemoveObserver(BrowserCollectionObserver* o) { observers.erase(o); }
  template <class Fn>
  void ForEach(Fn fn) {
    auto copy = browsers;
    for (auto* b : copy) {
      if (!fn(b)) break;
    }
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
    virtual void OnProfileWasRemoved(const base::FilePath&, const std::u16string&) {}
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
  void RemoveProfileAndNotify(const base::FilePath& p) {
    auto copy1 = observers;
    for (auto* o : copy1) {
      if (observers.contains(o)) o->OnProfileWillBeRemoved(p);
    }
    entries.erase(p);
    auto copy2 = observers;
    for (auto* o : copy2) {
      if (observers.contains(o)) o->OnProfileWasRemoved(p, u"");
    }
  }
};

namespace ProfileMetrics {
enum ProfileDelete { DELETE_PROFILE_SETTINGS };
}

int g_download_cancel_calls = 0;
int g_session_service_shutdown_calls = 0;

struct DeleteProfileHelper {
  int schedule_calls = 0;
  ProfileAttributesStorage* storage = nullptr;
  bool auto_complete_removal = true;
  template <class Cb>
  void MaybeScheduleProfileForDeletion(const base::FilePath& p,
                                       Cb,
                                       ProfileMetrics::ProfileDelete) {
    ++schedule_calls;
    // Mirrors M159 DeleteProfileHelper::MaybeScheduleProfileForDeletion:
    // downloads & SessionService are ONLY touched once Chromium actually
    // schedules deletion (AFTER Zan's beforeunload check confirmed!).
    ++g_download_cancel_calls;
    ++g_session_service_shutdown_calls;
    if (auto_complete_removal && storage) {
      storage->RemoveProfileAndNotify(p);
    }
  }
};

struct ProfileManager {
  ProfileAttributesStorage storage;
  DeleteProfileHelper delete_helper;
  std::map<base::FilePath, Profile*> loaded_profiles;
  ProfileManager() { delete_helper.storage = &storage; }
  base::FilePath user_data_dir() const { return base::FilePath("/ud"); }
  ProfileAttributesStorage& GetProfileAttributesStorage() { return storage; }
  DeleteProfileHelper& GetDeleteProfileHelper() { return delete_helper; }
  Profile* GetProfileByPath(const base::FilePath& p) {
    auto it = loaded_profiles.find(p);
    return it == loaded_profiles.end() ? nullptr : it->second;
  }
  template <class Cb>
  void LoadProfileByPath(const base::FilePath& p, bool, Cb cb) {
    cb(GetProfileByPath(p));
  }
};

struct BrowserProcess {
  ProfileManager* pm = nullptr;
  ProfileManager* profile_manager() { return pm; }
};
BrowserProcess* g_browser_process = nullptr;

enum class KeepAliveOrigin { PROFILE_MANAGER };
enum class KeepAliveRestartOption { DISABLED };
int g_live_keep_alives = 0;
struct ScopedKeepAlive {
  ScopedKeepAlive(KeepAliveOrigin, KeepAliveRestartOption) { ++g_live_keep_alives; }
  ~ScopedKeepAlive() { --g_live_keep_alives; }
};

enum class ProfileKeepAliveOrigin { kProfileDeletionProcess };
int g_live_profile_keep_alives = 0;
struct ScopedProfileKeepAlive {
  ScopedProfileKeepAlive(Profile*, ProfileKeepAliveOrigin) {
    ++g_live_profile_keep_alives;
  }
  ~ScopedProfileKeepAlive() { --g_live_profile_keep_alives; }
};

struct BrowserWindowCreateParams {
  Profile* prof;
  BrowserWindowCreateParams(Profile* p, bool) : prof(p) {}
};
bool g_allow_handoff_window = true;
std::vector<std::unique_ptr<BrowserWindowInterface>> g_created_handoffs;
BrowserWindowInterface::CreationStatus GetBrowserWindowCreationStatusForProfile(
    const Profile&) {
  return g_allow_handoff_window ? BrowserWindowInterface::CreationStatus::kOk
                                : BrowserWindowInterface::CreationStatus::kError;
}
BrowserWindowInterface* CreateBrowserWindow(BrowserWindowCreateParams params) {
  auto b = std::make_unique<BrowserWindowInterface>();
  b->prof = params.prof;
  auto* raw = b.get();
  g_created_handoffs.push_back(std::move(b));
  GlobalBrowserCollection::GetInstance()->AddBrowser(raw);
  return raw;
}

namespace chrome {
void AddTabAt(BrowserWindowInterface* b, const GURL&, int, bool) {
  if (b) ++b->model.tab_count;
}
std::map<uint64_t, std::function<void(bool)>> g_closing_callbacks;
uint64_t g_next_closing_id = 1;

base::CallbackListSubscription AddClosingAllBrowsersCallback(
    std::function<void(bool)> cb) {
  uint64_t id = g_next_closing_id++;
  g_closing_callbacks[id] = std::move(cb);
  return base::CallbackListSubscription([id]() { g_closing_callbacks.erase(id); });
}
void NotifyClosingAllBrowsers(bool closing) {
  auto copy = g_closing_callbacks;
  for (auto& [id, cb] : copy) {
    if (g_closing_callbacks.contains(id)) cb(closing);
  }
}
}  // namespace chrome

namespace zan {
struct ZanSharedStore {
  int delete_calls = 0;
  int write_profile_calls = 0;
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
};

base::DictValue MakeCollectionUpsertPatch(const string&, base::DictValue) {
  return base::DictValue();
}

struct ZanInvarSidebar {
  BrowserWindowInterface* browser_ = nullptr;
  int reply_count = 0;
  bool last_reply_ok = false;
  string last_reply_err;
  bool last_store_cleaned = false;
  int snapshot_count = 0;
  base::flat_map<string, int> tab_placements_by_profile_;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};

  void Reply(int32_t, uint64_t, bool ok, const base::Value& val) {
    ++reply_count;
    last_reply_ok = ok;
    if (const string* s = val.GetIfString()) {
      last_reply_err = *s;
    } else if (const base::DictValue* d = val.GetIfDict()) {
      last_store_cleaned = d->FindBool("storeCleaned").value_or(false);
    }
  }
  void PushSnapshot() { ++snapshot_count; }
  void RefreshSharedStoreState() {}

  // Verbatim deleteProfile requester guard from zan_invar_sidebar.cc
  bool CheckDeleteRequester(int32_t reply_surface_id, uint64_t req_id) {
"""
    + take(
        SIDEBAR_SRC,
        "    Profile* requester_profile = browser_ ? browser_->GetProfile() : nullptr;",
        '    const std::string* raw_id = params.FindString("id");',
    ).replace("return;", "return false;")
    + r"""
    return true;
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

  // Verbatim restoreArchivedTab rollback guard from zan_invar_sidebar.cc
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

  // Verbatim PendingArchive write-back guard from zan_invar_sidebar.cc
  void RunPendingArchiveWrite(const string& profile_id) {
    struct Pending { string profile_id; } pending{profile_id};
    base::DictValue archived;
    auto* store = ZanSharedStore::GetInstance();
"""
    + take(
        SIDEBAR_SRC,
        "      if (!GlobalProfileMigrationGate().IsWritable(pending.profile_id) ||",
        "      store->WriteProfile(",
    )
    + r"""
    store->WriteProfile(pending.profile_id, std::move(archived), 0,
                        [](bool, uint64_t, string, base::DictValue) {});
  }
};

// Verbatim ZanWindowGroup member-lock + OTR host matching
string GroupProfileIdFor(const Profile* profile);
struct ZanWindowGroupManager;
struct ZanWindowGroup {
  BrowserWindowInterface* host_ = nullptr;
  Profile* active_profile_ = nullptr;
  std::map<Profile*, raw_ptr<BrowserWindowInterface>> members_;
  bool member_created = false;
  BrowserWindowInterface fake_member;

  std::map<Profile*, raw_ptr<BrowserWindowInterface>> GetSurvivingMembers() const {
    return members_;
  }
  BrowserWindowInterface* EnsureMember(Profile* member_profile,
                                       const GURL& /*initial_url*/) {
"""
    + take(
        GROUP_SRC,
        "  if (!host_ || !host_->GetProfile() || !member_profile ||",
        "  if (auto it = members_.find(member_profile)",
    ).replace("ProfileIdFor(", "GroupProfileIdFor(")
    + r"""
    member_created = true;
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
    ).replace("ProfileIdFor(", "GroupProfileIdFor(")
    + r"""
    BrowserWindowInterface* member = EnsureMember(target_profile, initial_url);
    if (!member) return false;
    active_profile_ = target_profile;
    return true;
  }
};

string GroupProfileIdFor(const Profile* profile) {
"""
    + take(GROUP_SRC, "  if (!profile) {", "\n}\n")
    + r"""
}

struct ZanWindowGroupManager {
  std::map<BrowserWindowInterface*, std::shared_ptr<ZanWindowGroup>> groups_;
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
        "\n}\n\nvoid ZanWindowGroupManager::CloseProfileMembersAcrossAllGroups(",
    )
    + r"""
  }
};

// Verbatim PendingProfileDeleteSession from zan_invar_sidebar.cc
"""
    + take(
        SIDEBAR_SRC,
        "views::Widget* WidgetForBrowserWindow(",
        "}  // namespace\n\nvoid ZanInvarSidebar::RefreshSharedStoreState()",
    )
    + r"""

// Verbatim migration continuation callback from zan_invar_sidebar.cc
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

// Verbatim MaybeReconcileOrphanedProfiles ID collector from zan_invar_sidebar.cc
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

  // 1. In-flight legacy migration token invalidation across WriteGlobal -> WriteProfile.
  {
    auto& gate = GlobalProfileMigrationGate();
    auto* store = ZanSharedStore::GetInstance();
    store->write_profile_calls = 0;
    Expect(gate.OnStoreRead("Late", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "initial read starts migration");
    const uint64_t tok1 = gate.ActiveMigrationToken("Late");
    auto step1 = CaptureWriteProfileStep("Late", tok1, base::DictValue());
    gate.MarkDeleting("Late");
    step1(true, 1u, string(), base::DictValue());
    Expect(store->write_profile_calls == 0 && !gate.IsWritable("Late"),
           "late WriteGlobal callback after MarkDeleting MUST NOT submit WriteProfile");

    gate.CancelDeletion("Late");
    Expect(gate.OnStoreRead("Late", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "after CancelDeletion, fresh migration starts");
    const uint64_t tok2 = gate.ActiveMigrationToken("Late");
    step1(true, 1u, string(), base::DictValue());
    Expect(store->write_profile_calls == 0,
           "stale token 1 rejected even while token 2 is migrating");
    auto step2 = CaptureWriteProfileStep("Late", tok2, base::DictValue());
    step2(true, 1u, string(), base::DictValue());
    Expect(store->write_profile_calls == 1 && gate.IsWritable("Late"),
           "active token 2 submits WriteProfile and transitions to kReady");
    gate.ResetProfile("Late");
  }

  // 2. OTR host protection & deleting-host member lock.
  {
    Profile regular_a{"A"}, otr_a{"A", true, false, &regular_a}, prof_b{"B"};
    BrowserWindowInterface host_otr, host_a2;
    host_otr.prof = &otr_a;
    host_a2.prof = &regular_a;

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
    Expect(mgr->GetGroupsForHostProfile(&regular_a).size() == 1 &&
               mgr->HasActiveMembersForHostProfile(&regular_a),
           "GetGroupsForHostProfile & HasActiveMembers match OTR host by original profile");
    mgr->groups_.clear();

    auto g_a2 = std::make_shared<ZanWindowGroup>();
    g_a2->host_ = &host_a2;
    g_a2->active_profile_ = &regular_a;
    GlobalProfileDeleteCoordinator().TryBeginDelete("A", {"A", "B"}, {"A"});
    Expect(!g_a2->ShowProfile(&prof_b, GURL("about:blank")),
           "deleting host A2 blocks late member B attachment");
    GlobalProfileDeleteCoordinator().FinishDelete("A");
    Expect(g_a2->ShowProfile(&prof_b, GURL("about:blank")),
           "after cancel, host A2 can attach member B again");
  }

  // 3. Startup orphan reconcile retains IsOmitted() registered profiles.
  {
    pm.storage.entries.clear();
    pm.storage.entries[base::FilePath("/ud/Default")] = {"Default", false};
    pm.storage.entries[base::FilePath("/ud/Profile 1")] = {"Profile 1", true};
    auto [live_ids, fb] = CollectReconcileLiveIds(&pm);
    Expect(live_ids.size() == 2 && live_ids.contains("Profile 1") &&
               fb == "Default",
           "reconcile retains omitted Profile 1 and prefers visible Default");
  }

  // 4. `deleteProfile` broadcast `permanent` flag vs OnProfileWasRemoved.
  {
    auto& coord = GlobalProfileDeleteCoordinator();
    auto& gate = GlobalProfileMigrationGate();
    ZanInvarSidebar sb;
    pm.storage.entries.clear();
    pm.storage.entries[base::FilePath("/ud/Default")] = {"Default", false};

    coord.TryBeginDelete("LateNotice", {"Default", "LateNotice"}, {"Default"});
    gate.MarkDeleting("LateNotice");
    coord.MarkCommitted("LateNotice");
    coord.ClearCommitted("LateNotice");
    base::DictValue perm_ev;
    perm_ev.Set("scope", "deleteProfile");
    perm_ev.Set("profileId", "LateNotice");
    perm_ev.Set("permanent", true);
    sb.ApplyDeleteBroadcast(perm_ev);
    Expect(gate.OnStoreRead("LateNotice", "ok", "not_found") ==
               StoreReadAction::kNone,
           "late permanent=true broadcast keeps deleted profile locked");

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
    gate.ResetProfile("LateNotice");
  }

  // 5. Astra PR #58 P1 #1: Guest & OTR requester MUST be rejected BEFORE
  //    coordinator/downloads/close/delete.
  {
    Profile regular{"Default"}, otr{"Default", true, false, &regular},
        guest{"Guest", false, true, nullptr};
    BrowserWindowInterface b_reg, b_otr, b_guest;
    b_reg.prof = &regular;
    b_otr.prof = &otr;
    b_guest.prof = &guest;
    ZanInvarSidebar sb;

    sb.browser_ = &b_otr;
    Expect(!sb.CheckDeleteRequester(1, 10) && !sb.last_reply_ok &&
               sb.last_reply_err == "off_the_record_disallowed",
           "OTR requester rejected with off_the_record_disallowed");
    sb.browser_ = &b_guest;
    Expect(!sb.CheckDeleteRequester(1, 11) && !sb.last_reply_ok &&
               sb.last_reply_err == "off_the_record_disallowed",
           "Guest requester rejected with off_the_record_disallowed");
    sb.browser_ = &b_reg;
    Expect(sb.CheckDeleteRequester(1, 12),
           "regular host requester allowed past OTR/Guest gate");
  }

  // 6. Astra PR #58 P1 #2: In-flight restoreArchivedTab rollback & PendingArchive
  //    write-back MUST NOT resurrect a deleted Profile, while normal window close
  //    (live Profile) still preserves archive rollback!
  {
    auto& gate = GlobalProfileMigrationGate();
    auto* store = ZanSharedStore::GetInstance();
    ZanInvarSidebar sb;

    // Live Profile normal window close: rollback & archive still write.
    gate.OnStoreRead("LiveArch", "ok", "ok");
    store->write_profile_calls = 0;
    sb.RunRestoreRollback("LiveArch", /*created_wc=*/false);
    sb.RunPendingArchiveWrite("LiveArch");
    Expect(store->write_profile_calls == 2,
           "normal window close on live Profile preserves archive rollback & pending archive");

    // Deleting / permanently deleted Profile: BOTH write-backs blocked!
    gate.MarkDeleting("LiveArch");
    store->write_profile_calls = 0;
    sb.RunRestoreRollback("LiveArch", /*created_wc=*/false);
    sb.RunPendingArchiveWrite("LiveArch");
    Expect(store->write_profile_calls == 0,
           "deleting/deleted Profile blocks both restoreArchivedTab rollback and PendingArchive write-back");
    gate.ResetProfile("LiveArch");
  }

  // 7. Verbatim PendingProfileDeleteSession suites (Astra PR #58 P1 #3, P2 #4, P2 #5):
  {
    Profile def_p{"Default"}, p1{"Profile 1"};
    auto* gbc = GlobalBrowserCollection::GetInstance();
    auto* store = ZanSharedStore::GetInstance();

    auto reset_env = [&]() {
      gbc->browsers.clear();
      g_created_handoffs.clear();
      g_allow_handoff_window = true;
      pm.storage.entries.clear();
      pm.storage.entries[def_p.GetPath()] = {"Default", false};
      pm.storage.entries[p1.GetPath()] = {"Profile 1", false};
      pm.loaded_profiles.clear();
      pm.loaded_profiles[def_p.GetPath()] = &def_p;
      pm.loaded_profiles[p1.GetPath()] = &p1;
      pm.delete_helper.schedule_calls = 0;
      g_download_cancel_calls = 0;
      g_session_service_shutdown_calls = 0;
      store->delete_calls = 0;
      GlobalProfileMigrationGate().ResetProfile("Default");
      GlobalProfileMigrationGate().ResetProfile("Profile 1");
    };

    // 7a. Stay (`OnBeforeUnloadResult(false)`) — Astra P2 #4:
    //     ZERO CancelDownloads, ZERO SessionService shutdown, ZERO
    //     MaybeScheduleProfileForDeletion, UnloadController reset, hidden
    //     handoff closed without ever showing!
    reset_env();
    BrowserWindowInterface host_def;
    host_def.prof = &def_p;
    host_def.unload.has_beforeunload = true;
    gbc->AddBrowser(&host_def);

    ZanInvarSidebar req;
    auto plan = GlobalProfileDeleteCoordinator().TryBeginDelete(
        "Default", {"Default", "Profile 1"}, {"Default"});
    Expect(plan.allowed && plan.needs_host_handoff, "7a plan needs handoff");
    GlobalProfileMigrationGate().MarkDeleting("Default");
    auto sess = std::make_unique<PendingProfileDeleteSession>(
        "Default", def_p.GetPath(), "Profile 1", p1.GetPath(), true,
        req.weak_factory_.GetWeakPtr(), 1, 100);
    auto* raw_sess = sess.get();
    ActiveDeleteSessions()["Default"] = std::move(sess);
    raw_sess->Start();

    Expect(host_def.unload.run_calls == 1 && host_def.unload.pending_cb != nullptr,
           "7a waits on UnloadController::RunBeforeUnloadForShutdown");
    Expect(g_download_cancel_calls == 0 && g_session_service_shutdown_calls == 0,
           "7a BEFORE Stay/Leave: downloads NOT cancelled and SessionService NOT shut down");
    Expect(g_created_handoffs.size() == 1 &&
               g_created_handoffs[0]->widget.show_calls == 0,
           "7a hidden handoff created, never shown");

    host_def.unload.Deliver(false);  // User clicks Stay!
    Expect(g_download_cancel_calls == 0 && g_session_service_shutdown_calls == 0,
           "7a AFTER Stay: downloads still running & SessionService still alive");
    Expect(host_def.unload.reset_calls == 1,
           "7a Stay resets UnloadController beforeunload state");
    Expect(g_created_handoffs[0]->widget.show_calls == 0 &&
               g_created_handoffs[0]->widget.close_calls == 1,
           "7a Stay closes hidden handoff without showing");
    Expect(pm.delete_helper.schedule_calls == 0 && store->delete_calls == 0 &&
               g_live_keep_alives == 0 && g_live_profile_keep_alives == 0 &&
               !GlobalProfileDeleteCoordinator().IsExcluded("Default") &&
               ActiveDeleteSessions().empty(),
           "7a Stay leaves Profile intact and releases all locks/keep-alives");

    // 7b. Overlapping global quit (`Cmd+Q` / BrowserCloseManager) while waiting
    //     on beforeunload — Astra P1 #3:
    //     OnClosingAllBrowsersChanged releases all locks & keep-alives so Cmd+Q
    //     Stay never leaves stuck locks and same-session retry works!
    reset_env();
    BrowserWindowInterface host_def2;
    host_def2.prof = &def_p;
    host_def2.unload.has_beforeunload = true;
    gbc->AddBrowser(&host_def2);

    GlobalProfileDeleteCoordinator().TryBeginDelete(
        "Default", {"Default", "Profile 1"}, {"Default"});
    GlobalProfileMigrationGate().MarkDeleting("Default");
    auto sess_q = std::make_unique<PendingProfileDeleteSession>(
        "Default", def_p.GetPath(), "Profile 1", p1.GetPath(), true,
        req.weak_factory_.GetWeakPtr(), 1, 101);
    auto* raw_q = sess_q.get();
    ActiveDeleteSessions()["Default"] = std::move(sess_q);
    raw_q->Start();

    // BrowserCloseManager hijacks host_def2.unload.pending_cb and broadcasts closing=true,
    // then user clicks Stay (closing=false).
    host_def2.unload.pending_cb = nullptr;
    chrome::NotifyClosingAllBrowsers(true);
    chrome::NotifyClosingAllBrowsers(false);
    Expect(!GlobalProfileDeleteCoordinator().IsExcluded("Default") &&
               !GlobalProfileDeleteCoordinator().IsPinnedSurvivor("Profile 1") &&
               g_live_keep_alives == 0 && g_live_profile_keep_alives == 0 &&
               ActiveDeleteSessions().empty() &&
               pm.delete_helper.schedule_calls == 0,
           "7b overlapping Cmd+Q releases all locks/keep-alives without deleting Profile");
    auto retry_plan = GlobalProfileDeleteCoordinator().TryBeginDelete(
        "Default", {"Default", "Profile 1"}, {"Default"});
    Expect(retry_plan.allowed, "7b same-session retry succeeds after Cmd+Q Stay");
    GlobalProfileDeleteCoordinator().FinishDelete("Default");

    // 7c. Mid-flight closure of preallocated_handoff_host_ before Leave — Astra P2 #5:
    //     Session MUST re-allocate a fresh replacement host and SHOW it on commit
    //     so visible normal host count >= 1!
    reset_env();
    BrowserWindowInterface host_def3;
    host_def3.prof = &def_p;
    host_def3.unload.has_beforeunload = true;
    gbc->AddBrowser(&host_def3);

    GlobalProfileDeleteCoordinator().TryBeginDelete(
        "Default", {"Default", "Profile 1"}, {"Default"});
    GlobalProfileMigrationGate().MarkDeleting("Default");
    auto sess_h = std::make_unique<PendingProfileDeleteSession>(
        "Default", def_p.GetPath(), "Profile 1", p1.GetPath(), true,
        req.weak_factory_.GetWeakPtr(), 1, 102);
    auto* raw_h = sess_h.get();
    ActiveDeleteSessions()["Default"] = std::move(sess_h);
    raw_h->Start();

    Expect(g_created_handoffs.size() == 1, "7c initial hidden handoff created");
    // Simulate handoff closing externally while beforeunload is open!
    gbc->RemoveBrowser(g_created_handoffs[0].get());
    // Now user clicks Leave!
    host_def3.unload.Deliver(true);
    Expect(g_created_handoffs.size() == 2,
           "7c re-allocated fresh replacement host after first handoff closed mid-flight");
    Expect(g_created_handoffs[1]->widget.show_calls == 1 &&
               g_created_handoffs[1]->widget.visible,
           "7c re-allocated replacement host IS SHOWN at commit (visible host >= 1)");
    Expect(pm.delete_helper.schedule_calls == 1 &&
               g_download_cancel_calls == 1 &&
               g_session_service_shutdown_calls == 1 &&
               store->delete_calls == 1 && store->last_delete_permanent,
           "7c commits deletion cleanly after re-allocating handoff");
    Expect(ActiveDeleteSessions().empty(), "7c session erased after OnProfileWasRemoved");

    // 7d. Mid-flight closure of the ONLY pre-existing surviving host window
    //     (when needs_host_handoff was false at t=0!) -> re-creates replacement
    //     host if allowed, OR aborts with handoff_window_failed if creation fails!
    reset_env();
    BrowserWindowInterface host_def4, host_p1_existing;
    host_def4.prof = &def_p;
    host_def4.unload.has_beforeunload = true;
    host_p1_existing.prof = &p1;
    gbc->AddBrowser(&host_def4);
    gbc->AddBrowser(&host_p1_existing);

    GlobalProfileDeleteCoordinator().TryBeginDelete(
        "Default", {"Default", "Profile 1"}, {"Default", "Profile 1"});
    GlobalProfileMigrationGate().MarkDeleting("Default");
    auto sess_fail_h = std::make_unique<PendingProfileDeleteSession>(
        "Default", def_p.GetPath(), "Profile 1", p1.GetPath(),
        /*needs_host_handoff=*/false, req.weak_factory_.GetWeakPtr(), 1, 103);
    auto* raw_fh = sess_fail_h.get();
    ActiveDeleteSessions()["Default"] = std::move(sess_fail_h);
    raw_fh->Start();

    // User closes the surviving Profile 1 window mid-flight, and creating a new
    // replacement window fails -> MUST abort instead of leaving 0 windows!
    gbc->RemoveBrowser(&host_p1_existing);
    g_allow_handoff_window = false;
    host_def4.unload.Deliver(true);
    Expect(pm.delete_helper.schedule_calls == 0 && store->delete_calls == 0 &&
               !req.last_reply_ok && req.last_reply_err == "handoff_window_failed" &&
               ActiveDeleteSessions().empty(),
           "7d aborts cleanly with handoff_window_failed when last surviving host vanishes and re-create fails");

    // 7e. Unloaded profile deletion + transient store failure re-arms OrphanReconcileNeeded.
    reset_env();
    Profile p2{"Profile 2"};
    pm.storage.entries[p2.GetPath()] = {"Profile 2", false};
    BrowserWindowInterface host_p1_live;
    host_p1_live.prof = &p1;
    gbc->AddBrowser(&host_p1_live);
    store->next_delete_ok = false;
    OrphanReconcileNeeded() = false;

    GlobalProfileDeleteCoordinator().TryBeginDelete(
        "Profile 2", {"Profile 1", "Profile 2"}, {"Profile 1"});
    GlobalProfileMigrationGate().MarkDeleting("Profile 2");
    auto sess_unloaded = std::make_unique<PendingProfileDeleteSession>(
        "Profile 2", p2.GetPath(), "Profile 1", p1.GetPath(), false,
        req.weak_factory_.GetWeakPtr(), 1, 104);
    auto* raw_u = sess_unloaded.get();
    ActiveDeleteSessions()["Profile 2"] = std::move(sess_unloaded);
    raw_u->Start();
    Expect(pm.delete_helper.schedule_calls == 1 && store->delete_calls == 1 &&
               OrphanReconcileNeeded() && ActiveDeleteSessions().empty(),
           "7e unloaded profile deletes cleanly and re-arms OrphanReconcileNeeded on store error");
    store->next_delete_ok = true;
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
            str(ZAN_DIR / "zan_profile_delete.cc"),
            str(src),
            "-o",
            str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
