#!/usr/bin/env python3
"""Production C++20 regression tests for Stage 3B-2a native DeleteProfileHelper.

Extracts and runs the REAL production code from `zan_window_group.cc` and
`zan_invar_sidebar.cc` together with `zan_profile_gate.cc` under
`-Wall -Wextra -Werror` (and ASan/UBSan on macOS/Linux), modeling Chromium
M159's real `ScopedProfileKeepAlive(kProfileDeletionProcess)` + `MARKED`
lifecycle and covering ALL Astra PR #59/#61 probes:
  1. Serial beforeunload across multiple windows (A1 dirty + A2 idle + B open):
     - Duplicate deleteProfile(A) -> "profile_deleting" (0 duplicate schedules)
     - Concurrent deleteProfile(B) -> "cannot_delete_last_profile"
     - Late member attach on IDLE A2 blocked via kProfileDeletionProcess
     - Unrelated navigation cancel on IDLE A2 keeps kProfileDeletionProcess=1
     - Stay on A1 triggers ~ScopedProfileKeepAlive (posted UI task under M159
       kDestroyProfileOnBrowserClose) -> retry succeeds even after closing A1/A2
  2. Native chrome://profile-picker + Settings interleaved deletion (Astra P1 #1):
     - Picker schedules A (acquires kProfileDeletionProcess=1, waits on A's
       beforeunload without calling any Zan RPC); Settings in B tries to delete
       sole remaining B -> rejected with "cannot_delete_last_profile" (schedules==1)
  3. Ordinary manual close of B1 (beforeunload open) while B2 stays open:
     - kProfileDeletionProcess == 0 -> deleteProfile(A) succeeds & B2 allows members
       (while B1 itself blocks member attach via UnloadController)
  4. 3-profile warm survivor GetLastUsedProfileDir() fidelity (Profile 2, not Profile 1)
  5. Warm survivor already has an open regular Host -> 0 duplicate windows
  6. Cold survivor B (unloaded): kProfileDeletionProcess stays 1 across
     CreateProfileAsync(B); OnDeleteProfileSurvivorLoaded opens B once;
     OnProfileWillBeRemoved opens 0 duplicates
  7. External chrome://profile-picker deletion of unused profile (0 open hosts):
     - Cleans ZanSharedStore(permanent=true) and opens 0 unwanted windows
  8. Store DeleteProfile failure re-arms OrphanReconcileNeeded();
     MaybeReconcileOrphanedProfiles retains IsOmitted() & picks visible fallback
  9. createSpace rejects explicit invalid profileId="../bad" (Astra P2 #1),
     plus deleting, in-flight, omitted, and unregistered owners; keeps a checked
     icon and theme (replying the new Space's id) and refuses bad ones
 10. Archive write failure & restoreArchivedTab rollback:
     - During cancellable beforeunload (kProfileDeletionProcess=1, NOT committed):
       failed archive write STILL reopens tab X and restore rollback STILL
       re-upserts backup -> Stay loses 0 tabs (Astra P1 #2)!
     - Live kUnchecked profile still writes/rolls back
     - Committed deletion (kDeleting / MARKED) suppresses archive write & rollback
 11. OTR/Guest requester rejected, active member host rejected, sole profile
     rejected, BuildSnapshot emits isOffTheRecord & filters deleting profiles
 12. deleteProfile store broadcast: permanent=true locks deleted profile without
     re-locking a recreated live profile; permanent=false resets to kUnchecked
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice as take

GROUP_SRC = (ZAN_DIR / "zan_window_group.cc").read_text(encoding="utf-8")
SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")


HARNESS_CODE = (
    r"""
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_space_theme_policy.h"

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

template <class K, class V>
using flat_map = std::map<K, V>;

template <class T>
using WeakPtr = T*;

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
  bool empty() const { return p.empty(); }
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
struct ListValue;
struct Value {
  enum class Kind { kNone, kBool, kInt, kDouble, kString, kDict, kList };
  Kind kind = Kind::kNone;
  bool b = false;
  int i = 0;
  double d = 0.0;
  string str;
  std::shared_ptr<DictValue> dict;
  std::shared_ptr<ListValue> list;
  Value() = default;
  explicit Value(bool v) : kind(Kind::kBool), b(v) {}
  explicit Value(int v) : kind(Kind::kInt), i(v) {}
  explicit Value(double v) : kind(Kind::kDouble), d(v) {}
  explicit Value(string s) : kind(Kind::kString), str(std::move(s)) {}
  explicit Value(const char* s) : kind(Kind::kString), str(s) {}
  explicit Value(DictValue dv);
  explicit Value(ListValue lv);
  bool is_none() const { return kind == Kind::kNone; }
  bool is_string() const { return kind == Kind::kString; }
  const string& GetString() const { return str; }
  const string* GetIfString() const {
    return kind == Kind::kString ? &str : nullptr;
  }
  std::optional<bool> GetIfBool() const {
    return kind == Kind::kBool ? std::optional<bool>(b) : std::nullopt;
  }
  const DictValue* GetIfDict() const {
    return kind == Kind::kDict ? dict.get() : nullptr;
  }
  const ListValue* GetIfList() const {
    return kind == Kind::kList ? list.get() : nullptr;
  }
};

struct ListValue {
  std::vector<Value> items;
  void Append(Value v) { items.push_back(std::move(v)); }
  void Append(DictValue dv);
  size_t size() const { return items.size(); }
  bool empty() const { return items.empty(); }
  auto begin() const { return items.begin(); }
  auto end() const { return items.end(); }
  ListValue Clone() const { return *this; }
  void clear() { items.clear(); }
};

struct DictValue : std::map<string, Value> {
  using std::map<string, Value>::map;
  void Set(string k, Value v) { insert_or_assign(std::move(k), std::move(v)); }
  void Set(string k, string v) { insert_or_assign(std::move(k), Value(std::move(v))); }
  void Set(string k, const char* v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, bool v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, int v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, double v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, DictValue v) { insert_or_assign(std::move(k), Value(std::move(v))); }
  void Set(string k, ListValue v) { insert_or_assign(std::move(k), Value(std::move(v))); }
  const Value* Find(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : &it->second;
  }
  const string* FindString(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfString();
  }
  std::optional<bool> FindBool(const string& k) const {
    auto it = find(k);
    return it == end() ? std::nullopt : it->second.GetIfBool();
  }
  const ListValue* FindList(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfList();
  }
  const DictValue* FindDict(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfDict();
  }
  std::optional<double> FindDouble(const string& k) const {
    auto it = find(k);
    if (it == end()) return std::nullopt;
    if (it->second.kind == Value::Kind::kDouble) return it->second.d;
    if (it->second.kind == Value::Kind::kInt) return static_cast<double>(it->second.i);
    return std::nullopt;
  }
  DictValue Clone() const { return *this; }
};

Value::Value(DictValue dv)
    : kind(Kind::kDict), dict(std::make_shared<DictValue>(std::move(dv))) {}
Value::Value(ListValue lv)
    : kind(Kind::kList), list(std::make_shared<ListValue>(std::move(lv))) {}
void ListValue::Append(DictValue dv) { items.emplace_back(std::move(dv)); }

struct DoNothing {
  template <class... Args>
  void operator()(Args&&...) const {}
};

template <class Fn, class... Bound>
auto BindOnce(Fn fn, Bound&&... bound) {
  return [fn = std::move(fn),
          tup = std::make_tuple(std::forward<Bound>(bound)...)](
             auto&&... args) mutable {
    return std::apply(
        [&](auto&&... b) {
          return std::invoke(fn, std::forward<decltype(b)>(b)...,
                             std::forward<decltype(args)>(args)...);
        },
        std::move(tup));
  };
}

enum TrimPositions { TRIM_ALL };
void TrimWhitespaceASCII(const string& in, TrimPositions, string* out) {
  size_t s = 0;
  while (s < in.size() && (in[s] == ' ' || in[s] == '\t' || in[s] == '\n')) ++s;
  size_t e = in.size();
  while (e > s && (in[e - 1] == ' ' || in[e - 1] == '\t' || in[e - 1] == '\n')) --e;
  *out = in.substr(s, e - s);
}

string UTF16ToUTF8(const std::u16string& s) {
  string out;
  for (char16_t c : s) out.push_back(static_cast<char>(c));
  return out;
}

struct Uuid {
  string val;
  static Uuid GenerateRandomV4() {
    static int seq = 0;
    return Uuid{"uuid-" + std::to_string(++seq)};
  }
  string AsLowercaseString() const { return val; }
};

struct Time {
  static Time Now() { return Time{}; }
  double InMillisecondsFSinceUnixEpoch() const { return 1700000000000.0; }
};

}  // namespace base

enum class ProfileKeepAliveOrigin {
  kBrowserWindow = 0,
  kProfileDeletionProcess = 32,
};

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

namespace content {
struct WebContents {
  int tab_id = 0;
  string url;
};
}  // namespace content

namespace sessions {
struct SessionID {
  int v = 0;
  int id() const { return v; }
};
struct SessionTabHelper {
  static SessionID IdForTab(content::WebContents* wc) {
    return SessionID{wc ? wc->tab_id : 0};
  }
};
}  // namespace sessions

enum class TabRemovedReason { kDeleted, kInsertedIntoOtherTabStrip };

struct TabStripModel {
  std::vector<content::WebContents*> tabs;
  int count() const { return static_cast<int>(tabs.size()); }
  bool empty() const { return tabs.empty(); }
  content::WebContents* GetWebContentsAt(int i) const {
    return (i >= 0 && i < count()) ? tabs[static_cast<size_t>(i)] : nullptr;
  }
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
  Profile* GetProfile() { return prof; }
  const Profile* GetProfile() const { return prof; }
  Type GetType() const { return type; }
  TabStripModel* GetTabStripModel() { return &model; }
  const TabStripModel* GetTabStripModel() const { return &model; }
};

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
    auto copy = browsers;
    for (auto* b : copy) {
      if (!fn(b)) break;
    }
  }
};

// Simulated Chromium nuke_profile_directory_utils state.
std::set<base::FilePath> g_marked_for_deletion;
bool IsProfileDirectoryMarkedForDeletion(const base::FilePath& path) {
  return g_marked_for_deletion.contains(path);
}

struct ProfileMetrics {
  enum ProfileDelete { DELETE_PROFILE_SETTINGS = 0 };
};

struct ProfileAttributesEntry {
  base::FilePath path;
  std::u16string name;
  bool omitted = false;
  base::FilePath GetPath() const { return path; }
  std::u16string GetName() const { return name; }
  bool IsOmitted() const { return omitted; }
};

struct ProfileAttributesStorage {
  struct Observer {
    virtual ~Observer() = default;
    virtual void OnProfileAdded(const base::FilePath&) {}
    virtual void OnProfileWillBeRemoved(const base::FilePath&) {}
    virtual void OnProfileWasRemoved(const base::FilePath&, const std::u16string&) {}
    virtual void OnProfileNameChanged(const base::FilePath&, const std::u16string&) {}
    virtual void OnProfileIsOmittedChanged(const base::FilePath&) {}
  };
  std::set<Observer*> observers;
  std::vector<ProfileAttributesEntry> entries;
  void AddObserver(Observer* o) { observers.insert(o); }
  void RemoveObserver(Observer* o) { observers.erase(o); }
  ProfileAttributesEntry* GetProfileAttributesWithPath(const base::FilePath& p) {
    for (auto& e : entries) {
      if (e.path == p) return &e;
    }
    return nullptr;
  }
  std::vector<ProfileAttributesEntry*> GetAllProfilesAttributes() {
    std::vector<ProfileAttributesEntry*> out;
    for (auto& e : entries) out.push_back(&e);
    return out;
  }
  void RemoveProfileEntry(const base::FilePath& p) {
    for (auto* o : std::set<Observer*>(observers)) {
      o->OnProfileWillBeRemoved(p);
    }
    std::u16string removed_name;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
      if (it->path == p) {
        removed_name = it->name;
        entries.erase(it);
        break;
      }
    }
    for (auto* o : std::set<Observer*>(observers)) {
      o->OnProfileWasRemoved(p, removed_name);
    }
  }
};

struct ProfileManagerObserver {
  virtual ~ProfileManagerObserver() = default;
  virtual void OnProfileAdded(Profile*) {}
  virtual void OnProfileMarkedForPermanentDeletion(Profile*) {}
  virtual void OnProfileManagerDestroying() {}
};

struct ProfileManager;

struct DeleteProfileHelper {
  struct ScheduledCall {
    base::FilePath path;
    std::function<void(Profile*)> cb;
  };
  ProfileManager* pm = nullptr;
  std::vector<ScheduledCall> calls;
  std::function<void(const base::FilePath&, std::function<void(Profile*)>)> on_schedule;
  template <class Cb>
  void MaybeScheduleProfileForDeletion(const base::FilePath& dir,
                                       Cb cb,
                                       ProfileMetrics::ProfileDelete);
};

struct ProfileManager {
  ProfileAttributesStorage storage;
  DeleteProfileHelper delete_helper{this, {}, nullptr};
  std::set<ProfileManagerObserver*> observers;
  std::map<base::FilePath, Profile*> loaded_profiles;
  std::map<base::FilePath, std::map<ProfileKeepAliveOrigin, int>> keep_alives;
  base::FilePath last_used;
  std::vector<std::pair<base::FilePath, std::function<void(Profile*)>>> pending_loads;

  void AddObserver(ProfileManagerObserver* o) { observers.insert(o); }
  void RemoveObserver(ProfileManagerObserver* o) { observers.erase(o); }
  ProfileAttributesStorage& GetProfileAttributesStorage() { return storage; }
  DeleteProfileHelper& GetDeleteProfileHelper() { return delete_helper; }
  base::FilePath GetLastUsedProfileDir() { return last_used; }
  static base::FilePath GetGuestProfilePath() {
    return base::FilePath("/ud/Guest Profile");
  }
  Profile* GetProfileByPath(const base::FilePath& p) const {
    auto it = loaded_profiles.find(p);
    return it == loaded_profiles.end() ? nullptr : it->second;
  }
  std::map<ProfileKeepAliveOrigin, int> GetKeepAlivesByPath(
      const base::FilePath& p) {
    auto it = keep_alives.find(p);
    return it == keep_alives.end() ? std::map<ProfileKeepAliveOrigin, int>()
                                   : it->second;
  }
  void SimulateCancelDeletionKeepAlive(const base::FilePath& p) {
    auto it = keep_alives.find(p);
    if (it != keep_alives.end()) {
      auto oit = it->second.find(ProfileKeepAliveOrigin::kProfileDeletionProcess);
      if (oit != it->second.end() && oit->second > 0) --oit->second;
    }
  }
  template <class Cb>
  bool LoadProfileByPath(const base::FilePath& p, bool /*incognito*/, Cb cb) {
    if (Profile* loaded = GetProfileByPath(p)) {
      cb(loaded);
      return true;
    }
    pending_loads.emplace_back(p, std::move(cb));
    return true;
  }
  void NotifyMarkedForPermanentDeletion(Profile* p) {
    for (auto* o : std::set<ProfileManagerObserver*>(observers)) {
      o->OnProfileMarkedForPermanentDeletion(p);
    }
  }
  void NotifyAdded(const base::FilePath& p) {
    for (auto* o : std::set<ProfileAttributesStorage::Observer*>(storage.observers)) {
      o->OnProfileAdded(p);
    }
  }
  void NotifyDestroying() {
    for (auto* o : std::set<ProfileManagerObserver*>(observers)) {
      o->OnProfileManagerDestroying();
    }
  }
};

template <class Cb>
void DeleteProfileHelper::MaybeScheduleProfileForDeletion(
    const base::FilePath& dir,
    Cb cb,
    ProfileMetrics::ProfileDelete) {
  std::function<void(Profile*)> fn = std::move(cb);
  calls.push_back(ScheduledCall{dir, fn});
  // Model real M159 DeleteProfileHelper::MaybeScheduleProfileForDeletion:
  // acquires ScopedProfileKeepAlive(kProfileDeletionProcess) for loaded profile
  // regardless of whether invoked from Zan Settings or native Profile Picker.
  if (pm && pm->GetProfileByPath(dir) != nullptr) {
    pm->keep_alives[dir][ProfileKeepAliveOrigin::kProfileDeletionProcess]++;
  }
  if (on_schedule) on_schedule(dir, fn);
}

struct BrowserProcess {
  ProfileManager* pm = nullptr;
  bool shutting_down = false;
  ProfileManager* profile_manager() { return pm; }
  bool IsShuttingDown() const { return shutting_down; }
};
BrowserProcess* g_browser_process = nullptr;

// Track OpenBrowserWindowForProfile calls and materialize a live Host browser.
std::vector<string> g_opened_survivor_profiles;
std::vector<std::unique_ptr<BrowserWindowInterface>> g_opened_browsers;

namespace profiles {
template <class Cb>
void OpenBrowserWindowForProfile(Cb, bool, bool, bool, Profile* p) {
  if (!p) return;
  g_opened_survivor_profiles.push_back(p->id);
  auto b = std::make_unique<BrowserWindowInterface>();
  b->prof = p;
  GlobalBrowserCollection::GetInstance()->browsers.push_back(b.get());
  g_opened_browsers.push_back(std::move(b));
}
}  // namespace profiles

namespace zan {

std::set<BrowserWindowInterface*> g_member_browsers;
bool IsMemberBrowser(BrowserWindowInterface* b) {
  return g_member_browsers.contains(b);
}
void UnregisterMemberBrowser(BrowserWindowInterface* b) {
  g_member_browsers.erase(b);
}
void UnregisterMemberShellPromoter(BrowserWindowInterface*) {}
void DropMemberRestore(BrowserWindowInterface*) {}
inline bool IsEmptyPlaceholderTab(const content::WebContents*) { return false; }

struct ZanSharedStore {
  struct DeleteCall {
    string pid;
    string fallback;
    bool permanent = false;
  };
  struct ReconcileCall {
    std::set<string> live_ids;
    string fallback;
  };
  std::vector<DeleteCall> delete_calls;
  std::vector<ReconcileCall> reconcile_calls;
  std::vector<string> write_profile_pids;
  std::vector<string> write_global_spaces;
  base::DictValue last_global_patch;
  bool next_delete_ok = true;
  bool next_write_profile_ok = true;
  bool next_reconcile_ok = true;

  static ZanSharedStore* GetInstance() {
    static ZanSharedStore inst;
    return &inst;
  }
  static bool IsSafeProfileId(const string& id) {
    return !id.empty() && id.find('/') == string::npos &&
           id.find("..") == string::npos;
  }
  template <class Cb>
  void DeleteProfile(const string& pid,
                     uintptr_t,
                     Cb cb,
                     const string& fallback,
                     bool permanent) {
    delete_calls.push_back(DeleteCall{pid, fallback, permanent});
    cb(next_delete_ok, 1, next_delete_ok ? "" : "io_err", base::DictValue());
  }
  template <class Cb>
  void ReconcileOrphanedProfiles(std::set<string> live_ids,
                                 string fallback,
                                 uintptr_t,
                                 Cb cb) {
    reconcile_calls.push_back(ReconcileCall{std::move(live_ids), std::move(fallback)});
    cb(next_reconcile_ok, 1, next_reconcile_ok ? "" : "reconcile_err",
       base::DictValue());
  }
  template <class Cb>
  void WriteProfile(const string& pid,
                    base::DictValue,
                    uintptr_t,
                    Cb cb) {
    write_profile_pids.push_back(pid);
    cb(next_write_profile_ok, 1, next_write_profile_ok ? "" : "write_err",
       base::DictValue());
  }
  template <class Cb>
  void WriteGlobal(base::DictValue patch, uintptr_t, Cb cb) {
    write_global_spaces.push_back("space");
    last_global_patch = std::move(patch);
    cb(true, 1, "", base::DictValue());
  }
};

// Forward decls matching zan_window_group.h.
bool& OrphanReconcileNeeded();
bool IsProfileDeletionCommitted(const std::string& profile_id,
                                const base::FilePath& profile_path);
bool IsProfileIdDeletionInFlight(ProfileManager* pm,
                                 const std::string& profile_id,
                                 const base::FilePath& profile_path);
bool IsProfileDeletionInFlight(const Profile* profile);
bool HasRegularHostForProfile(const std::string& profile_id);
bool HasSurvivingRegularHost(const std::string& excluding_profile_id);
void EnsureSurvivingHostWindowForProfile(const std::string& deleted_pid,
                                         Profile* survivor);
void EnsureSurvivingHostAfterRemoval(ProfileManager* pm,
                                     const std::string& deleted_pid,
                                     const base::FilePath& deleted_path,
                                     const base::FilePath& fallback_path);

namespace {
"""
    + take(GROUP_SRC, "std::string ProfileIdFor(const Profile* profile) {", "base::DictValue RectToDict(")
    + take(GROUP_SRC, "bool HasChromiumProfileDeletionKeepAlive(", "}  // namespace\n")
    + r"""
}  // namespace

"""
    + take(GROUP_SRC, "bool& OrphanReconcileNeeded() {", "ZanWindowGroup::ZanWindowGroup(")
    + r"""

struct ZanWindowGroup {
  BrowserWindowInterface* host_ = nullptr;
  std::map<Profile*, BrowserWindowInterface*> members_;
  void OnBrowserClosed(BrowserWindowInterface*) {}
  void RescueSurvivingMembers() {}
  std::vector<std::pair<Profile*, BrowserWindowInterface*>> GetSurvivingMembers() const {
    std::vector<std::pair<Profile*, BrowserWindowInterface*>> out;
    for (auto& [p, b] : members_) out.emplace_back(p, b);
    return out;
  }
  bool CanAttachMemberCheck(Profile* member_profile) {
    if (!host_ || !host_->GetProfile() || !member_profile) return false;
    if (const UnloadController* host_uc = UnloadController::From(host_);
        (host_uc && host_uc->is_attempting_to_close_browser()) ||
        IsProfileDeletionInFlight(host_->GetProfile()) ||
        IsProfileDeletionInFlight(member_profile)) {
      return false;
    }
    return true;
  }
};

struct ZanWindowGroupManager : public ProfileManagerObserver,
                               public ProfileAttributesStorage::Observer {
  std::map<BrowserWindowInterface*, std::unique_ptr<ZanWindowGroup>> groups_;
  std::set<std::string> profiles_with_open_host_on_commit_;
  base::ScopedObservation<ProfileManager, ProfileManagerObserver>
      profile_manager_observation_{this};
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorage::Observer>
      profile_storage_observation_{this};

  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager inst;
    return &inst;
  }
  void EnsureProfileManagerObserved() {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::EnsureProfileManagerObserved() {",
        "ZanWindowGroup* ZanWindowGroupManager::GetGroupForHost(",
    ).split("{\n", 1)[1]
    + r"""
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
  void OnBrowserClosed(BrowserWindowInterface* browser) {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::OnBrowserClosed(BrowserWindowInterface* browser) {",
        "void ZanWindowGroupManager::OnProfileMarkedForPermanentDeletion(",
    ).split("{\n", 1)[1]
    + r"""
  void OnProfileMarkedForPermanentDeletion(Profile* profile) override {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::OnProfileMarkedForPermanentDeletion(",
        "void ZanWindowGroupManager::OnProfileManagerDestroying(",
    ).split("{\n", 1)[1]
    + r"""
  void OnProfileManagerDestroying() override {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::OnProfileManagerDestroying() {",
        "void ZanWindowGroupManager::OnProfileWillBeRemoved(",
    ).split("{\n", 1)[1]
    + r"""
  void OnProfileWillBeRemoved(const base::FilePath& profile_path) override {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::OnProfileWillBeRemoved(",
        "void ZanWindowGroupManager::OnProfileAdded(",
    ).split("{\n", 1)[1]
    + r"""
  using ProfileManagerObserver::OnProfileAdded;
  void OnProfileAdded(const base::FilePath& profile_path) override {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::OnProfileAdded(",
        "}  // namespace zan",
    ).split("{\n", 1)[1]
    + r"""
};

namespace {
"""
    + take(SIDEBAR_SRC, "ProfileAttributesEntry* FindProfileEntryById(", "std::string EffectiveSpaceProfileId(")
    + take(SIDEBAR_SRC, "base::DictValue MakeCollectionUpsertPatch(", "base::DictValue MakeCollectionRemovePatch(")
    + extract_braced(SIDEBAR_SRC, "std::string ReadSpaceThemeFields(")
    + "\n"
    + take(SIDEBAR_SRC, "bool IsBlankOrInternalNewTab(", "// Deterministic FNV-1a")
    + take(SIDEBAR_SRC, "void OnDeleteProfileSurvivorLoaded(", "}  // namespace")
    + r"""
}  // namespace

std::vector<string> g_reopened_urls;
std::pair<content::WebContents*, BrowserWindowInterface*> ReopenUrlInProfile(
    Profile* p, const string& url, bool, BrowserWindowInterface* = nullptr) {
  if (p) g_reopened_urls.push_back(p->id + ":" + url);
  return {nullptr, nullptr};
}

struct SidebarHarness;
using ZanInvarSidebar = SidebarHarness;

struct SidebarHarness : public ProfileManagerObserver,
                        public ProfileAttributesStorage::Observer {
  BrowserWindowInterface* browser_ = nullptr;
  BrowserWindowInterface* active_browser_override_ = nullptr;
  base::ScopedObservation<ProfileManager, ProfileManagerObserver>
      profile_manager_observation_{this};
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorage::Observer>
      profile_storage_observation_{this};
  int snapshot_pushes = 0;
  bool last_reply_ok = false;
  string last_reply_err;
  base::flat_map<string, base::flat_map<int, int>> tab_placements_by_profile_;
  base::ListValue cached_favorites_;
  base::ListValue cached_folders_;
  base::ListValue cached_archived_tabs_;
  base::DictValue cached_tab_meta_by_url_;
  string cached_favorites_profile_id_;
  struct WeakPtrHelper {
    SidebarHarness* p;
    SidebarHarness* GetWeakPtr() { return p; }
  };
  WeakPtrHelper weak_factory_{this};

  void ApplyDeleteProfileBroadcast(const base::DictValue& payload) {
    auto* self = this;
    const std::string* scope = payload.FindString("scope");
    const std::string* changed_pid = payload.FindString("profileId");
"""
    + take(
        SIDEBAR_SRC,
        '                if (scope && *scope == "deleteProfile") {',
        "                self->RefreshSharedStoreState();",
    )
    + r"""
  }

  void PushSnapshot() { ++snapshot_pushes; }
  BrowserWindowInterface* GetActiveBrowser() const {
    return active_browser_override_ ? active_browser_override_ : browser_;
  }
  string GetActiveProfileId() const {
    BrowserWindowInterface* b = GetActiveBrowser();
    return b ? ProfileIdFor(b->GetProfile()) : string();
  }
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    last_reply_ok = ok;
    last_reply_err = v.GetIfString() ? *v.GetIfString() : (ok ? "ok" : "err");
  }

  void OnProfileManagerDestroying() override {
    profile_storage_observation_.Reset();
    profile_manager_observation_.Reset();
  }
  using ProfileManagerObserver::OnProfileAdded;
  void OnProfileAdded(const base::FilePath&) override { PushSnapshot(); }
  void OnProfileWasRemoved(const base::FilePath&, const std::u16string&) override {
    PushSnapshot();
  }
  void OnProfileNameChanged(const base::FilePath&, const std::u16string&) override {
    PushSnapshot();
  }
  void OnProfileIsOmittedChanged(const base::FilePath&) override {
    PushSnapshot();
  }

  void MaybeReconcileOrphanedProfiles() {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::MaybeReconcileOrphanedProfiles() {",
        "void ZanInvarSidebar::RefreshSharedStoreState()",
    ).split("{\n", 1)[1]
    + r"""

  void InvokeCreateSpace(const base::DictValue& params) {
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
    auto* store = ZanSharedStore::GetInstance();
    const string method = "createSpace";
"""
    + take(
        SIDEBAR_SRC,
        "    if (method == \"createSpace\") {",
        "    const std::string* id = params.FindString(\"id\");",
    )
    + r"""
  }

  void InvokeDeleteProfile(const base::DictValue& params) {
    BrowserWindowInterface* active_browser = GetActiveBrowser();
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
    const string method = "deleteProfile";
"""
    + take(
        SIDEBAR_SRC,
        "  if (method == \"deleteProfile\") {",
        "  Reply(reply_surface_id, req_id, false, base::Value(\"unknown_method\"));",
    )
    + r"""
  }

  struct PendingArchive {
    string profile_id;
    base::FilePath profile_path;
    string url;
    string title;
    string space_id;
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
  };
  void RunPendingArchiveRemoval(PendingArchive pending, TabRemovedReason reason) {
    const bool transferred =
        reason == TabRemovedReason::kInsertedIntoOtherTabStrip;
"""
    + take(
        SIDEBAR_SRC,
        "  if (transferred) {",
        "\n}\n\nvoid ZanInvarSidebar::OnClearTodayTabSettled(",
    )
    + r"""
  }

  void RunRestoreRollback(string restore_pid, base::FilePath restore_profile_path,
                          base::DictValue backup_item) {
    content::WebContents* created_wc = nullptr;
    SidebarHarness* self = this;
    int32_t sid = 1;
    uint64_t rid = 1;
"""
    + take(
        SIDEBAR_SRC,
        "                if (!created_wc) {",
        "                // Apply restored spaceId",
    )
    + r"""
  }

  base::DictValue BuildSnapshotProfilesSubset() const {
    base::DictValue snap;
    const string active_profile_id = GetActiveProfileId();
    const bool is_off_the_record =
        !browser_ || !browser_->GetProfile() ||
        browser_->GetProfile()->IsOffTheRecord() ||
        browser_->GetProfile()->IsGuestSession();
    snap.Set("isOffTheRecord", is_off_the_record);
    base::ListValue profiles_out;
    if (ProfileManager* pm =
            g_browser_process ? g_browser_process->profile_manager() : nullptr) {
      for (ProfileAttributesEntry* entry :
           pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
        if (!entry || entry->IsOmitted()) continue;
        const std::string pid = entry->GetPath().BaseName().AsUTF8Unsafe();
        if (GlobalProfileMigrationGate().state(pid) ==
                ProfileMigrationState::kDeleting ||
            IsProfileDirectoryMarkedForDeletion(entry->GetPath())) {
          continue;
        }
        base::DictValue out;
        out.Set("id", pid);
        out.Set("name", base::UTF16ToUTF8(entry->GetName()));
        out.Set("active", pid == active_profile_id);
        profiles_out.Append(std::move(out));
      }
    }
    snap.Set("profiles", std::move(profiles_out));
    return snap;
  }
};

}  // namespace zan

int main() {
  using namespace zan;
  ProfileManager pm;
  BrowserProcess bp{&pm, false};
  g_browser_process = &bp;
  auto* col = GlobalBrowserCollection::GetInstance();
  auto* mgr = ZanWindowGroupManager::GetInstance();
  auto* store = ZanSharedStore::GetInstance();
  mgr->EnsureProfileManagerObserved();

  Profile prof_a{"Default", false, false, nullptr};
  Profile prof_b{"Profile 1", false, false, nullptr};
  Profile prof_c{"Profile 2", false, false, nullptr};
  Profile prof_otr{"Default", true, false, &prof_a};
  Profile prof_guest{"Guest Profile", false, true, nullptr};
  Profile prof_omitted{"System Profile", false, false, nullptr};

  auto reset_env = [&]() {
    col->browsers.clear();
    g_member_browsers.clear();
    g_marked_for_deletion.clear();
    g_opened_survivor_profiles.clear();
    g_opened_browsers.clear();
    g_reopened_urls.clear();
    pm.storage.entries.clear();
    pm.loaded_profiles.clear();
    pm.keep_alives.clear();
    pm.delete_helper.calls.clear();
    pm.delete_helper.on_schedule = nullptr;
    pm.pending_loads.clear();
    pm.last_used = base::FilePath();
    mgr->groups_.clear();
    mgr->profiles_with_open_host_on_commit_.clear();
    GlobalProfileMigrationGate().ResetProfile("Default");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
    GlobalProfileMigrationGate().ResetProfile("Profile 2");
    store->delete_calls.clear();
    store->reconcile_calls.clear();
    store->write_profile_pids.clear();
    store->write_global_spaces.clear();
    store->next_delete_ok = true;
    store->next_write_profile_ok = true;
    store->next_reconcile_ok = true;
    OrphanReconcileNeeded() = false;
  };

  base::DictValue del_a;
  del_a.Set("id", "Default");
  base::DictValue del_b;
  del_b.Set("id", "Profile 1");

  // =========================================================================
  // 1. Serial beforeunload (A1 dirty + A2 idle + B open) backed by Chromium's
  //    native ProfileKeepAliveOrigin::kProfileDeletionProcess:
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  content::WebContents tab_a1{101, "https://dirty.example"};
  content::WebContents tab_a2{102, "https://nav-cancel.example"};
  BrowserWindowInterface win_a1{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {{&tab_a1}}, {false}};
  BrowserWindowInterface win_a2{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {{&tab_a2}}, {false}};
  BrowserWindowInterface win_b{&prof_b, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  col->browsers = {&win_a1, &win_a2, &win_b};

  pm.delete_helper.on_schedule = [&](const base::FilePath& dir, std::function<void(Profile*)>) {
    if (dir == prof_a.GetPath()) {
      win_a1.unload.attempting_close = true;
      win_a2.unload.attempting_close = false;
    }
  };

  SidebarHarness sb_a;
  sb_a.browser_ = &win_a1;
  SidebarHarness sb_b;
  sb_b.browser_ = &win_b;

  sb_a.InvokeDeleteProfile(del_a);
  Expect(sb_a.last_reply_ok && pm.delete_helper.calls.size() == 1,
         "1a: initial deleteProfile(A) scheduled once");
  Expect(IsProfileDeletionInFlight(&prof_a),
         "1b: A reported in-flight via native kProfileDeletionProcess");

  sb_a.InvokeDeleteProfile(del_a);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "profile_deleting" &&
             pm.delete_helper.calls.size() == 1,
         "1c: duplicate deleteProfile(A) rejected with profile_deleting");

  sb_b.InvokeDeleteProfile(del_b);
  Expect(!sb_b.last_reply_ok && sb_b.last_reply_err == "cannot_delete_last_profile" &&
             pm.delete_helper.calls.size() == 1,
         "1d: concurrent deleteProfile(B) rejected while A is sole other profile deleting");

  ZanWindowGroup grp_a2;
  grp_a2.host_ = &win_a2;
  Expect(!grp_a2.CanAttachMemberCheck(&prof_b),
         "1e: late member attach on idle A2 blocked while A holds kProfileDeletionProcess");

  // User clicks Stay on A1 -> Chromium destroys on_close_success & drops kProfileDeletionProcess!
  win_a1.unload.attempting_close = false;
  pm.SimulateCancelDeletionKeepAlive(prof_a.GetPath());
  Expect(!IsProfileDeletionInFlight(&prof_a),
         "1f: Stay releases kProfileDeletionProcess and clears in-flight immediately");
  col->browsers = {&win_b};
  pm.delete_helper.on_schedule = nullptr;
  sb_b.InvokeDeleteProfile(del_a);
  Expect(sb_b.last_reply_ok && pm.delete_helper.calls.size() == 2,
         "1g: retry deleteProfile(A) from B after Stay + manual close succeeds");

  // =========================================================================
  // 2. Astra P1 #1 probe: Native chrome://profile-picker schedules A (never
  //    calls Zan RPC), waits on A's beforeunload -> Settings in B tries to
  //    delete sole remaining B -> MUST reject with cannot_delete_last_profile!
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"A", false},
      {prof_b.GetPath(), u"B", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  win_a1.unload.attempting_close = true;
  win_b.unload.attempting_close = false;
  col->browsers = {&win_a1, &win_b};
  sb_b.browser_ = &win_b;
  // Native Picker calls DeleteProfileHelper directly:
  pm.delete_helper.MaybeScheduleProfileForDeletion(
      prof_a.GetPath(), [](Profile*) {}, ProfileMetrics::DELETE_PROFILE_SETTINGS);
  sb_b.InvokeDeleteProfile(del_b);
  Expect(!sb_b.last_reply_ok &&
             sb_b.last_reply_err == "cannot_delete_last_profile" &&
             pm.delete_helper.calls.size() == 1,
         "2a (Astra P1 #1): Picker deleting A blocks Settings from deleting last B");
  sb_b.InvokeDeleteProfile(del_a);
  Expect(!sb_b.last_reply_ok && sb_b.last_reply_err == "profile_deleting" &&
             pm.delete_helper.calls.size() == 1,
         "2b: Picker deleting A also blocks duplicate Settings deleteProfile(A)");

  // =========================================================================
  // 3. Ordinary manual close of B1 (beforeunload open) while B2 stays open:
  //    kProfileDeletionProcess == 0 -> deleteProfile(A) succeeds & B2 allows members!
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  BrowserWindowInterface win_b1{&prof_b, BrowserWindowInterface::TYPE_NORMAL, {}, {true}};
  BrowserWindowInterface win_b2{&prof_b, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  win_a1.unload.attempting_close = false;
  col->browsers = {&win_a1, &win_b1, &win_b2};
  sb_a.browser_ = &win_a1;
  Expect(!IsProfileDeletionInFlight(&prof_b),
         "3a: ordinary manual close of B1 does NOT mark B as deleting");
  sb_a.InvokeDeleteProfile(del_a);
  Expect(sb_a.last_reply_ok && pm.delete_helper.calls.size() == 1,
         "3b: deleteProfile(A) succeeds while B1 has unrelated manual close");
  pm.SimulateCancelDeletionKeepAlive(prof_a.GetPath());
  ZanWindowGroup grp_b1{&win_b1, {}};
  ZanWindowGroup grp_b2{&win_b2, {}};
  Expect(!grp_b1.CanAttachMemberCheck(&prof_a),
         "3c: closing window B1 itself still blocks member attach");
  Expect(grp_b2.CanAttachMemberCheck(&prof_a),
         "3d: healthy sibling window B2 still allows member attach");

  // =========================================================================
  // 4. 3-profile warm survivor GetLastUsedProfileDir() fidelity (Profile 2!)
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
      {prof_c.GetPath(), u"Study", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  pm.loaded_profiles[prof_c.GetPath()] = &prof_c;
  pm.last_used = prof_c.GetPath();
  BrowserWindowInterface only_a{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  col->browsers = {&only_a};
  g_marked_for_deletion.insert(prof_a.GetPath());
  mgr->OnBrowserClosed(&only_a);
  col->browsers.clear();
  pm.NotifyMarkedForPermanentDeletion(&prof_a);
  pm.storage.RemoveProfileEntry(prof_a.GetPath());
  Expect(g_opened_survivor_profiles.size() == 1 &&
             g_opened_survivor_profiles[0] == "Profile 2",
         "4a: 3-profile warm survivor honors GetLastUsedProfileDir() == Profile 2");
  Expect(store->delete_calls.size() == 1 && store->delete_calls[0].pid == "Default" &&
             store->delete_calls[0].fallback == "Profile 2" &&
             store->delete_calls[0].permanent,
         "4b: store DeleteProfile receives permanent=true and visible fallback Profile 2");

  // =========================================================================
  // 5. Warm survivor ALREADY has an open regular Host -> 0 duplicate windows
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  pm.last_used = prof_b.GetPath();
  BrowserWindowInterface host_a5{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  BrowserWindowInterface host_b5{&prof_b, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  col->browsers = {&host_a5, &host_b5};
  g_marked_for_deletion.insert(prof_a.GetPath());
  mgr->OnBrowserClosed(&host_a5);
  col->browsers = {&host_b5};
  pm.NotifyMarkedForPermanentDeletion(&prof_a);
  pm.storage.RemoveProfileEntry(prof_a.GetPath());
  Expect(g_opened_survivor_profiles.empty(),
         "5: surviving regular Host already open -> 0 duplicate windows opened");

  // =========================================================================
  // 6. Cold survivor B (unloaded): kProfileDeletionProcess stays 1 across
  //    CreateProfileAsync(B); OnDeleteProfileSurvivorLoaded opens B once;
  //    OnProfileWillBeRemoved opens 0 duplicates.
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;  // B is COLD
  BrowserWindowInterface host_a6{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  col->browsers = {&host_a6};
  std::function<void(Profile*)> saved_cb;
  pm.delete_helper.on_schedule = [&](const base::FilePath&, std::function<void(Profile*)> cb) {
    saved_cb = std::move(cb);
    mgr->OnBrowserClosed(&host_a6);
    col->browsers.clear();
  };
  sb_a.browser_ = &host_a6;
  sb_a.InvokeDeleteProfile(del_a);
  Expect(sb_a.last_reply_ok && saved_cb, "6a: cold-survivor delete scheduled");
  Expect(IsProfileIdDeletionInFlight(&pm, "Default", prof_a.GetPath()),
         "6b: A stays in-flight via kProfileDeletionProcess while cold B loads");
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  pm.last_used = prof_b.GetPath();
  g_marked_for_deletion.insert(prof_a.GetPath());
  saved_cb(&prof_b);
  Expect(g_opened_survivor_profiles.size() == 1 &&
             g_opened_survivor_profiles[0] == "Profile 1",
         "6c: OnDeleteProfileSurvivorLoaded opened cold survivor Profile 1 once");
  pm.NotifyMarkedForPermanentDeletion(&prof_a);
  pm.storage.RemoveProfileEntry(prof_a.GetPath());
  Expect(g_opened_survivor_profiles.size() == 1,
         "6d: OnProfileWillBeRemoved does not open a duplicate window");

  // =========================================================================
  // 7. External chrome://profile-picker deletion of UNUSED profile (0 hosts):
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.last_used = prof_a.GetPath();
  g_marked_for_deletion.insert(prof_b.GetPath());
  pm.NotifyMarkedForPermanentDeletion(&prof_b);
  pm.storage.RemoveProfileEntry(prof_b.GetPath());
  Expect(store->delete_calls.size() == 1 && store->delete_calls[0].pid == "Profile 1" &&
             store->delete_calls[0].permanent,
         "7a: unused profile picker deletion cleans ZanSharedStore");
  Expect(g_opened_survivor_profiles.empty(),
         "7b: unused profile picker deletion with 0 hosts opens 0 unwanted windows");

  // =========================================================================
  // 8. Store DeleteProfile failure re-arms OrphanReconcileNeeded();
  //    MaybeReconcileOrphanedProfiles retains IsOmitted() & picks visible fallback!
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
      {prof_omitted.GetPath(), u"System", true},
  };
  pm.last_used = prof_a.GetPath();
  store->next_delete_ok = false;
  pm.storage.RemoveProfileEntry(prof_b.GetPath());
  Expect(OrphanReconcileNeeded(),
         "8a: DeleteProfile failure re-arms OrphanReconcileNeeded()");
  sb_a.MaybeReconcileOrphanedProfiles();
  Expect(store->reconcile_calls.size() == 1 &&
             store->reconcile_calls[0].live_ids.contains("Default") &&
             store->reconcile_calls[0].live_ids.contains("System Profile") &&
             !store->reconcile_calls[0].live_ids.contains("Profile 1") &&
             store->reconcile_calls[0].fallback == "Default",
         "8b: MaybeReconcileOrphanedProfiles retains IsOmitted() System Profile");
  Expect(!OrphanReconcileNeeded(), "8c: reconcile success clears flag");

  // =========================================================================
  // 9. createSpace rejects explicit invalid profileId="../bad" (Astra P2 #1),
  //    deleting, in-flight, omitted, and unregistered owners
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
      {prof_omitted.GetPath(), u"System", true},
  };
  BrowserWindowInterface host_a9{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  sb_a.browser_ = &host_a9;
  base::DictValue cs;
  cs.Set("name", "BadOwner");
  cs.Set("profileId", "../bad");
  sb_a.InvokeCreateSpace(cs);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "invalid_profile_id" &&
             store->write_global_spaces.empty(),
         "9a (Astra P2 #1): createSpace rejects explicit invalid profileId='../bad'");
  base::DictValue cs_wrong_type;
  cs_wrong_type.Set("name", "Example");
  cs_wrong_type.Set("profileId", true);
  sb_a.InvokeCreateSpace(cs_wrong_type);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "invalid_profile_id" &&
             store->write_global_spaces.empty(),
         "9a2 (Astra R3 probe): createSpace rejects non-string boolean profileId=true");
  cs_wrong_type.Set("profileId", 42);
  sb_a.InvokeCreateSpace(cs_wrong_type);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "invalid_profile_id" &&
             store->write_global_spaces.empty(),
         "9a3: createSpace rejects non-string integer profileId=42");
  GlobalProfileMigrationGate().MarkDeleting("Profile 1");
  cs.Set("profileId", "Profile 1");
  sb_a.InvokeCreateSpace(cs);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "profile_deleting" &&
             store->write_global_spaces.empty(),
         "9b: createSpace rejects kDeleting profile");
  cs.Set("profileId", "System Profile");
  sb_a.InvokeCreateSpace(cs);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "profile_not_found" &&
             store->write_global_spaces.empty(),
         "9c: createSpace rejects IsOmitted() profile");
  cs.Set("profileId", "Ghost99");
  sb_a.InvokeCreateSpace(cs);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "profile_not_found" &&
             store->write_global_spaces.empty(),
         "9d: createSpace rejects unregistered profile");
  base::DictValue cs_omitted_pid;
  cs_omitted_pid.Set("name", "DefaultOwner");
  sb_a.InvokeCreateSpace(cs_omitted_pid);
  Expect(sb_a.last_reply_ok && store->write_global_spaces.size() == 1,
         "9e: createSpace with omitted profileId defaults to active visible profile");
  // 9f-9h. Create a Space's optional icon and theme: kept as checked (the theme as updateSpaceTheme keeps one, with
  //        its accent), the reply the new Space's id; a bad icon or theme is refused before anything is written.
  auto with_theme = [](const char* color) {
    base::DictValue theme;
    base::ListValue points;
    base::DictValue pt;
    pt.Set("x", 0.25);
    pt.Set("y", 0.5);
    pt.Set("color", color);
    points.Append(std::move(pt));
    theme.Set("points", std::move(points));
    theme.Set("mode", "auto");
    theme.Set("grain", 0.2);
    theme.Set("intensity", 1);
    return theme;
  };
  base::DictValue cs_full;
  cs_full.Set("name", "Garden");
  cs_full.Set("icon", "icon:heart");
  cs_full.Set("theme", with_theme("#aabbcc"));
  sb_a.InvokeCreateSpace(cs_full);
  const base::ListValue* ups = nullptr;
  if (const base::DictValue* ops = store->last_global_patch.FindDict("__ops")) {
    if (const base::DictValue* spaces = ops->FindDict("spaces")) {
      ups = spaces->FindList("upsert");
    }
  }
  const base::DictValue* made = ups && ups->size() == 1 ? ups->items[0].GetIfDict() : nullptr;
  const base::DictValue* kept_theme = made ? made->FindDict("theme") : nullptr;
  Expect(sb_a.last_reply_ok && made && made->FindString("icon") && *made->FindString("icon") == "icon:heart" &&
             made->FindString("accentColor") && *made->FindString("accentColor") == "#AABBCC" && kept_theme &&
             kept_theme->FindList("points") && kept_theme->FindList("points")->size() == 1 &&
             made->FindString("id") && sb_a.last_reply_err == *made->FindString("id"),
         "9f: createSpace keeps a checked icon and theme and replies the new Space's id");
  const size_t writes_9 = store->write_global_spaces.size();
  base::DictValue cs_bad_icon;
  cs_bad_icon.Set("name", "Garden");
  cs_bad_icon.Set("icon", "abc");
  sb_a.InvokeCreateSpace(cs_bad_icon);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "invalid_space_icon" &&
             store->write_global_spaces.size() == writes_9,
         "9g: createSpace refuses an icon that is no glyph name or emoji");
  base::DictValue cs_bad_theme;
  cs_bad_theme.Set("name", "Garden");
  cs_bad_theme.Set("theme", with_theme("red"));
  sb_a.InvokeCreateSpace(cs_bad_theme);
  Expect(!sb_a.last_reply_ok && sb_a.last_reply_err == "invalid_theme_color" &&
             store->write_global_spaces.size() == writes_9,
         "9h: createSpace refuses a theme updateSpaceTheme would refuse");

  // =========================================================================
  // 10. Astra P1 #2 probe: failed archive write & restore rollback during
  //     CANCELLABLE beforeunload (kProfileDeletionProcess=1, NOT committed)
  //     MUST still reopen/re-upsert so Stay loses 0 tabs! Committed deletion
  //     (kDeleting / MARKED) suppresses both.
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"A", false},
      {prof_b.GetPath(), u"B", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  win_a1.unload.attempting_close = true;
  col->browsers = {&win_a1, &win_b};
  // A is in cancellable SCHEDULING (kProfileDeletionProcess=1, NOT marked):
  pm.delete_helper.MaybeScheduleProfileForDeletion(
      prof_a.GetPath(), [](Profile*) {}, ProfileMetrics::DELETE_PROFILE_SETTINGS);
  store->next_write_profile_ok = false;
  sb_b.RunPendingArchiveRemoval(
      {"Default", prof_a.GetPath(), "https://tab.example", "Tab", "sp1", 1, 1},
      TabRemovedReason::kDeleted);
  sb_b.RunRestoreRollback("Default", prof_a.GetPath(), base::DictValue());
  // User clicks Stay -> A survives! Tab MUST have been reopened & archive backup restored!
  win_a1.unload.attempting_close = false;
  pm.SimulateCancelDeletionKeepAlive(prof_a.GetPath());
  Expect(!IsProfileDeletionInFlight(&prof_a), "10a: Stay keeps A alive");
  Expect(g_reopened_urls.size() == 1 &&
             g_reopened_urls[0] == "Default:https://tab.example",
         "10b (Astra P1 #2): failed archive write during cancellable beforeunload reopens tab X");
  Expect(store->write_profile_pids.size() == 2 &&
             sb_b.last_reply_err == "profile_window_closed",
         "10c (Astra P1 #2): restore rollback during cancellable beforeunload preserves archive backup");

  // Live kUnchecked profile still writes/rolls back:
  GlobalProfileMigrationGate().ResetProfile("Default");
  store->write_profile_pids.clear();
  g_reopened_urls.clear();
  sb_a.RunPendingArchiveRemoval(
      {"Default", prof_a.GetPath(), "https://live.example", "Live", "sp1", 1, 1},
      TabRemovedReason::kDeleted);
  Expect(store->write_profile_pids.size() == 1 &&
             g_reopened_urls.size() == 1 &&
             g_reopened_urls[0] == "Default:https://live.example",
         "10d: live kUnchecked profile still writes archive and rolls back on failure");

  // Committed deletion (kDeleting / MARKED) suppresses both:
  GlobalProfileMigrationGate().MarkDeleting("Profile 1");
  store->write_profile_pids.clear();
  g_reopened_urls.clear();
  sb_a.RunPendingArchiveRemoval(
      {"Profile 1", prof_b.GetPath(), "https://dead.example", "Dead", "sp1", 1, 1},
      TabRemovedReason::kDeleted);
  Expect(store->write_profile_pids.empty() && g_reopened_urls.empty() &&
             sb_a.last_reply_err == "profile_deleting",
         "10e: committed kDeleting profile suppresses archive write and reopen rollback");
  sb_a.RunRestoreRollback("Profile 1", prof_b.GetPath(), base::DictValue());
  Expect(store->write_profile_pids.empty() &&
             sb_a.last_reply_err == "profile_deleting",
         "10f: committed kDeleting profile suppresses restoreArchivedTab re-upsert rollback");

  // =========================================================================
  // 11. OTR/Guest requester rejected, active member host rejected, sole profile
  //     rejected, BuildSnapshot emits isOffTheRecord & hides deleting profiles
  // =========================================================================
  reset_env();
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false},
      {prof_b.GetPath(), u"Work", false},
  };
  pm.loaded_profiles[prof_a.GetPath()] = &prof_a;
  pm.loaded_profiles[prof_b.GetPath()] = &prof_b;
  BrowserWindowInterface win_otr{&prof_otr, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  SidebarHarness sb_otr;
  sb_otr.browser_ = &win_otr;
  sb_otr.InvokeDeleteProfile(del_b);
  Expect(!sb_otr.last_reply_ok && sb_otr.last_reply_err == "off_the_record_disallowed",
         "11a: OTR window rejected on deleteProfile");
  auto otr_snap = sb_otr.BuildSnapshotProfilesSubset();
  Expect(otr_snap.FindBool("isOffTheRecord").value_or(false) == true,
         "11b: BuildSnapshot emits isOffTheRecord=true for OTR window");

  BrowserWindowInterface win_guest{&prof_guest, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  sb_otr.browser_ = &win_guest;
  sb_otr.InvokeDeleteProfile(del_b);
  Expect(!sb_otr.last_reply_ok && sb_otr.last_reply_err == "off_the_record_disallowed",
         "11c: Guest window rejected on deleteProfile");

  BrowserWindowInterface host_a11{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  content::WebContents mem_tab{202, "https://member.example"};
  BrowserWindowInterface mem_b11{&prof_b, BrowserWindowInterface::TYPE_NORMAL, {{&mem_tab}}, {false}};
  auto grp = std::make_unique<ZanWindowGroup>();
  grp->host_ = &host_a11;
  grp->members_[&prof_b] = &mem_b11;
  mgr->groups_[&host_a11] = std::move(grp);
  sb_a.browser_ = &host_a11;
  sb_a.InvokeDeleteProfile(del_a);
  Expect(!sb_a.last_reply_ok &&
             sb_a.last_reply_err == "profile_has_active_member_tabs",
         "11d: active member tabs reject deleteProfile(host)");

  g_marked_for_deletion.insert(prof_b.GetPath());
  auto reg_snap = sb_a.BuildSnapshotProfilesSubset();
  Expect(reg_snap.FindBool("isOffTheRecord").value_or(true) == false,
         "11e: BuildSnapshot emits isOffTheRecord=false for regular window");
  const base::ListValue* plist = reg_snap.FindList("profiles");
  Expect(plist && plist->size() == 1,
         "11f: BuildSnapshot filters out marked-for-deletion Profile 1");

  mgr->groups_.clear();
  sb_a.InvokeDeleteProfile(del_a);
  Expect(!sb_a.last_reply_ok &&
             sb_a.last_reply_err == "cannot_delete_last_profile",
         "11g: sole remaining visible profile rejected with cannot_delete_last_profile");

  // =========================================================================
  // 12. deleteProfile store broadcast: permanent vs reset vs recreated live
  // =========================================================================
  reset_env();
  pm.storage.entries = {{prof_a.GetPath(), u"Personal", false}};
  BrowserWindowInterface host_a12{&prof_a, BrowserWindowInterface::TYPE_NORMAL, {}, {false}};
  sb_a.browser_ = &host_a12;
  sb_a.tab_placements_by_profile_["Profile 1"][7] = 1;
  base::DictValue bc_perm;
  bc_perm.Set("scope", "deleteProfile");
  bc_perm.Set("profileId", "Profile 1");
  bc_perm.Set("permanent", true);
  sb_a.ApplyDeleteProfileBroadcast(bc_perm);
  Expect(GlobalProfileMigrationGate().state("Profile 1") ==
                 ProfileMigrationState::kDeleting &&
             !sb_a.tab_placements_by_profile_.contains("Profile 1"),
         "12a: permanent deleteProfile broadcast locks deleted profile & clears placements");
  base::DictValue bc_reset;
  bc_reset.Set("scope", "deleteProfile");
  bc_reset.Set("profileId", "Profile 1");
  bc_reset.Set("permanent", false);
  sb_a.ApplyDeleteProfileBroadcast(bc_reset);
  Expect(GlobalProfileMigrationGate().state("Profile 1") ==
             ProfileMigrationState::kUnchecked,
         "12b: non-permanent deleteProfile broadcast resets gate to kUnchecked");
  pm.storage.entries.push_back({prof_b.GetPath(), u"Work Recreated", false});
  sb_a.ApplyDeleteProfileBroadcast(bc_perm);
  Expect(GlobalProfileMigrationGate().state("Profile 1") ==
             ProfileMigrationState::kUnchecked,
         "12c: late permanent broadcast does not re-lock a recreated live profile");

  mgr->OnProfileManagerDestroying();
  std::cout << "DELETE_LIFECYCLE_TEST_PASS assertions=" << g_assertions << "\n";
  return 0;
}
"""
)


def main() -> int:
    compile_and_run(
        HARNESS_CODE,
        "delete_lifecycle_test",
        prefix="zan_delete_lifecycle_",
        extra_sources=[ZAN_DIR / "zan_profile_gate.cc"],
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
