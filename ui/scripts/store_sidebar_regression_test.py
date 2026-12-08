#!/usr/bin/env python3
"""Production-branch C++20 regression tests for ZanSharedStore & ZanInvarSidebar.

Compiles and runs real production logic extracted from `zan_shared_store.cc` and
`zan_invar_sidebar.cc` together with `zan_profile_gate.cc` under -Wall -Wextra
-Werror (and ASan/UBSan on macOS/Linux) using lightweight in-memory stand-ins
for Chromium `base::Value` containers.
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
STORE_SRC = (ZAN_DIR / "zan_shared_store.cc").read_text(encoding="utf-8")


def take(source: str, start: str, end: str) -> str:
    idx = source.index(start)
    return source[idx : source.index(end, idx)]


HARNESS_CODE = (
    r"""
#include "chrome/browser/ui/zan/zan_profile_delete.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

using std::string;
using zan::RemapLegacySpaceId;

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

namespace base {
template <class K, class V>
using flat_map = std::map<K, V>;

struct DictValue;
struct ListValue;

struct Value {
  std::shared_ptr<DictValue> dict;
  std::shared_ptr<ListValue> list;
  string str;
  bool scalar = false;
  double number = 0;
  bool numeric = false;

  Value() = default;
  Value(string s) : str(std::move(s)), scalar(true) {}
  Value(const char* s) : Value(string(s)) {}
  Value(bool b) : Value(string(b ? "true" : "false")) {}
  Value(double n) : number(n), numeric(true) {}
  Value(const DictValue& d);
  Value(const ListValue& l);

  const string* GetIfString() const { return scalar ? &str : nullptr; }
  bool is_none() const { return !scalar && !numeric && !dict && !list; }
  DictValue* GetIfDict() { return dict.get(); }
  const DictValue* GetIfDict() const { return dict.get(); }
  Value Clone() const;
};

struct DictValue : std::map<string, Value> {
  using std::map<string, Value>::map;
  Value* Find(const string& s) {
    auto i = find(s);
    return i == end() ? nullptr : &i->second;
  }
  const Value* Find(const string& s) const {
    auto i = find(s);
    return i == end() ? nullptr : &i->second;
  }
  const string* FindString(const string& s) const {
    auto v = Find(s);
    return v ? v->GetIfString() : nullptr;
  }
  ListValue* FindList(const string& s) {
    auto v = Find(s);
    return v ? v->list.get() : nullptr;
  }
  const ListValue* FindList(const string& s) const {
    auto v = Find(s);
    return v ? v->list.get() : nullptr;
  }
  DictValue* FindDict(const string& s) {
    auto v = Find(s);
    return v ? v->dict.get() : nullptr;
  }
  const DictValue* FindDict(const string& s) const {
    auto v = Find(s);
    return v ? v->dict.get() : nullptr;
  }
  void Set(string s, Value v) { insert_or_assign(std::move(s), std::move(v)); }
  void Remove(string s) { erase(s); }
  DictValue Clone() const {
    DictValue d;
    for (const auto& [k, v] : *this) d.Set(k, v.Clone());
    return d;
  }
};

struct ListValue : std::vector<Value> {
  using std::vector<Value>::vector;
  void Append(Value v) { push_back(std::move(v)); }
  ListValue Clone() const {
    ListValue l;
    for (const auto& v : *this) l.Append(v.Clone());
    return l;
  }
};

Value::Value(const DictValue& d) : dict(std::make_shared<DictValue>(d)) {}
Value::Value(const ListValue& l) : list(std::make_shared<ListValue>(l)) {}
Value Value::Clone() const {
  if (dict) return dict->Clone();
  if (list) return list->Clone();
  return *this;
}

struct FilePath {
  std::filesystem::path p;
  FilePath() = default;
  explicit FilePath(std::filesystem::path path) : p(std::move(path)) {}
  FilePath AppendASCII(const string& seg) const { return FilePath(p / seg); }
  FilePath RemoveExtension() const {
    auto copy = p;
    copy.replace_extension();
    return FilePath(copy);
  }
  FilePath BaseName() const { return FilePath(p.filename()); }
  string AsUTF8Unsafe() const { return p.string(); }
  bool empty() const { return p.empty(); }
  bool operator==(const FilePath& o) const { return p == o.p; }
  bool operator!=(const FilePath& o) const { return p != o.p; }
};

struct File {
  enum Error {
    FILE_OK = 0,
    FILE_ERROR_FAILED = -1,
    FILE_ERROR_ACCESS_DENIED = -5,
  };
};

#define FILE_PATH_LITERAL(x) x

inline bool DirectoryExists(const FilePath& path) {
  std::error_code ec;
  return std::filesystem::is_directory(path.p, ec);
}

struct FileEnumerator {
  static constexpr int FILES = 1;
  enum class FolderSearchPolicy { MATCH_ONLY, ALL };
  enum class ErrorPolicy { IGNORE_ERRORS, STOP_ENUMERATION };
  std::vector<FilePath> entries;
  size_t idx = 0;
  File::Error error = File::FILE_OK;
  FileEnumerator(const FilePath& dir,
                 bool,
                 int,
                 const char* ext_pat,
                 FolderSearchPolicy = FolderSearchPolicy::MATCH_ONLY,
                 ErrorPolicy err_policy = ErrorPolicy::IGNORE_ERRORS) {
    std::error_code ec;
    string suffix = ext_pat ? string(ext_pat) : string();
    if (!suffix.empty() && suffix[0] == '*') suffix.erase(0, 1);
    std::filesystem::directory_iterator it(dir.p, ec);
    if (ec) {
      if (err_policy == ErrorPolicy::STOP_ENUMERATION) {
        error = File::FILE_ERROR_ACCESS_DENIED;
      }
      return;
    }
    for (const auto& e : it) {
      std::error_code eec;
      if (!e.is_regular_file(eec)) continue;
      string name = e.path().filename().string();
      if (suffix.empty() ||
          (name.size() >= suffix.size() &&
           name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)) {
        entries.push_back(FilePath(e.path()));
      }
    }
  }
  FilePath Next() {
    if (idx >= entries.size()) return FilePath();
    return entries[idx++];
  }
  File::Error GetError() const { return error; }
};

inline bool g_fail_delete_file = false;

inline bool PathExists(const FilePath& path) {
  std::error_code ec;
  return std::filesystem::exists(path.p, ec);
}

inline bool DeleteFile(const FilePath& path) {
  if (g_fail_delete_file) return false;
  std::error_code ec;
  return std::filesystem::remove(path.p, ec);
}

inline string SerializeValue(const Value& v);
inline string SerializeDict(const DictValue& d) {
  string out = "{";
  bool first = true;
  for (const auto& [k, v] : d) {
    if (!first) out += ",";
    first = false;
    out += "\"" + k + "\":" + SerializeValue(v);
  }
  out += "}";
  return out;
}
inline string SerializeList(const ListValue& l) {
  string out = "[";
  for (size_t i = 0; i < l.size(); ++i) {
    if (i > 0) out += ",";
    out += SerializeValue(l[i]);
  }
  out += "]";
  return out;
}
inline string SerializeValue(const Value& v) {
  if (v.dict) return SerializeDict(*v.dict);
  if (v.list) return SerializeList(*v.list);
  if (v.scalar) return "\"" + v.str + "\"";
  if (v.numeric) return std::to_string(v.number);
  return "null";
}

inline std::optional<string> WriteJson(const DictValue& d) {
  return SerializeDict(d);
}

}  // namespace base

inline constexpr size_t kMaxStateFileBytes = 8u * 1024u * 1024u;

inline bool WriteJsonAtomicallyOnIo(const base::FilePath& path, string json) {
  std::error_code ec;
  std::filesystem::create_directories(path.p.parent_path(), ec);
  std::ofstream ofs(path.p, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) return false;
  ofs.write(json.data(), static_cast<std::streamsize>(json.size()));
  ofs.flush();
  return ofs.good();
}

inline string ReadFileText(const base::FilePath& path) {
  std::ifstream ifs(path.p, std::ios::binary);
  std::ostringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
}

using D = base::DictValue;
using L = base::ListValue;
constexpr size_t kMaxFavoritesPerProfile = 8;
"""
    + take(STORE_SRC, "base::ListValue UnionSpacesById(", "// Single authoritative collection")
    + take(SIDEBAR_SRC, "std::string EffectiveSpaceProfileId(", "base::DictValue MakeCollectionUpsertPatch(")
    + "\nstd::pair<D, D> RunLegacyMigration(D* parsed, string profile_id) {\n"
    + take(SIDEBAR_SRC, "  base::DictValue global_patch;", "  auto write_profile_step")
    + "  return {global_patch, profile_patch};\n}\n"
    + take(SIDEBAR_SRC, "base::DictValue MakeCollectionUpsertPatch(", "bool IsBlankOrInternalNewTab(")
    + r"""
struct Profile {};
struct BrowserWindowInterface {};
struct ZanInvarSidebar {
  BrowserWindowInterface* browser_ = nullptr;
  string active;
  string cached_favorites_profile_id_;
  string cached_favorites_;
  string cached_folders_;
  string cached_archived_tabs_;
  string cached_tab_meta_by_url_;
  string restoring_archive_ids_;
  base::flat_map<string, base::flat_map<int, std::pair<string, string>>>
      tab_placements_by_profile_;

  string GetActiveProfileId() { return active; }
  void RebindActiveTabStripObserver() {}
  void ReconcileActiveSpaceId() {}
  void RefreshSharedStoreState() {}
  void PushSnapshot() {}
  void OnActiveProfileChanged(BrowserWindowInterface*, Profile*);
};
"""
    + take(SIDEBAR_SRC, "void ZanInvarSidebar::OnActiveProfileChanged(", "bool ZanInvarSidebar::Init()")
    + "\nbool RunDeleteSpaceProfileRehome(D& prof_candidate, const string& space_id, const string& fallback_space_id) {\n"
    + take(STORE_SRC, "      bool prof_changed = false;", "      if (prof_changed)")
    + "  return prof_changed;\n}\n"
    + r"""
struct DeleteProfileGlobalRes {
  bool ok = false;
  string error;
  bool global_changed = false;
  bool global_updated = false;
  D updated_global_patch;
  D candidate;
};

struct DiskStoreHarness {
  enum class FileStatus { kOk, kNotFound, kError };
  FileStatus io_global_status_ = FileStatus::kOk;
  D io_global_;
  base::flat_map<string, FileStatus> io_profile_status_;
  base::flat_map<string, D> io_profiles_;

  DeleteProfileGlobalRes RunDeleteProfileFullDisk(
      base::FilePath root,
      const string& profile_id,
      const string& surviving_profile_id) {
    DeleteProfileGlobalRes out;
    auto IsSafeProfileId = [](const string& s) { return !s.empty(); };
    if (io_global_status_ == FileStatus::kError) {
      out.error = "existing_global_unreadable";
      return out;
    }
    const bool has_verified_survivor =
        !surviving_profile_id.empty() && IsSafeProfileId(surviving_profile_id) &&
        surviving_profile_id != profile_id;
    if (profile_id == "Default" && !has_verified_survivor) {
      bool has_other_owner_space = false;
      if (io_global_status_ == FileStatus::kOk) {
        if (const base::ListValue* spaces = io_global_.FindList("spaces")) {
          for (const auto& item : *spaces) {
            const auto* dict = item.GetIfDict();
            const std::string* owner =
                dict ? dict->FindString("profileId") : nullptr;
            if (owner && !owner->empty() && *owner != "Default") {
              has_other_owner_space = true;
              break;
            }
          }
        }
      }
      if (!has_other_owner_space) {
        out.error = "cannot_delete_sole_default_profile";
        return out;
      }
    }
"""
    + take(
        STORE_SRC,
        "  std::optional<base::DictValue> prev_global_backup;",
        "}\n\nZanSharedStore::IoWriteResult ZanSharedStore::ReconcileOrphanedProfilesOnIo(",
    )
    + r"""
  }

  using IoWriteResult = DeleteProfileGlobalRes;
  void EnsureGlobalLoadedOnIo(const base::FilePath&) {}
  static bool IsSafeProfileId(const string& s) { return !s.empty(); }
  IoWriteResult DeleteProfileOnIo(base::FilePath root,
                                  string profile_id,
                                  string surviving_profile_id) {
    return RunDeleteProfileFullDisk(std::move(root), profile_id,
                                    surviving_profile_id);
  }
  IoWriteResult ReconcileOrphanedProfilesOnIo(
      base::FilePath root,
      std::set<std::string> live_profile_ids,
      std::string fallback_profile_id) {
"""
    + take(
        STORE_SRC,
        "  IoWriteResult out;\n  if (live_profile_ids.empty()) {",
        "}\n\nZanSharedStore::IoWriteResult ZanSharedStore::DeleteSpaceOnIo(",
    )
    + r"""
  }
};

DeleteProfileGlobalRes RunDeleteProfileGlobalStep(
    const D& io_global_,
    bool global_is_ok,
    bool global_is_error,
    const string& profile_id,
    const string& surviving_profile_id) {
  DiskStoreHarness h;
  h.io_global_ = io_global_.Clone();
  h.io_global_status_ = global_is_error
                            ? DiskStoreHarness::FileStatus::kError
                            : (global_is_ok
                                   ? DiskStoreHarness::FileStatus::kOk
                                   : DiskStoreHarness::FileStatus::kNotFound);
  auto tmp = std::filesystem::temp_directory_path() / "zan_store_reg_step";
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
  std::filesystem::create_directories(tmp / "profiles", ec);
  auto res = h.RunDeleteProfileFullDisk(base::FilePath(tmp), profile_id,
                                        surviving_profile_id);
  res.candidate = h.io_global_.Clone();
  res.global_changed = res.global_updated;
  std::filesystem::remove_all(tmp, ec);
  return res;
}
"""
    + r"""
// Production-extracted OTR/Incognito & late-window beforeunload cancellation +
// HasActiveSurvivingMembers harness for PR #54 (Stage 3B-2a). Runs the REAL
// extracted bodies of ObserveMatchingBrowser, OnBrowserCreated,
// OnTabStripModelChanged, OnBeforeUnloadCancelled, and HasActiveSurvivingMembers
// from zan_invar_sidebar.cc so mutating any unlock or observation line fails!
namespace del_test {
template <class T>
using raw_ptr = T*;

namespace content {
struct WebContents { int id = 0; };
struct WebContentsObserver {
  WebContents* wc_;
  explicit WebContentsObserver(WebContents* wc) : wc_(wc) {}
  virtual ~WebContentsObserver() = default;
  WebContents* web_contents() const { return wc_; }
  virtual void BeforeUnloadFired(bool) {}
  virtual void BeforeUnloadDialogCancelled() {}
  virtual void WebContentsDestroyed() {}
};
}  // namespace content

namespace views {
struct Widget {
  int close_calls = 0;
  void Close() { ++close_calls; }
};
}  // namespace views

struct Profile {
  string id;
  Profile* original = nullptr;
  base::FilePath path;
  Profile(string i, Profile* orig)
      : id(std::move(i)), original(orig), path("/tmp/profiles/" + id) {}
  Profile* GetOriginalProfile() { return original ? original : this; }
  base::FilePath GetPath() const { return path; }
};

struct TabStripSelectionChange {};
struct TabStripModelChange {
  enum Type { kInserted, kRemoved };
  struct ContentsWithIndex { content::WebContents* contents = nullptr; };
  struct Insert { std::vector<ContentsWithIndex> contents; };
  Type kind = kInserted;
  Insert ins;
  Type type() const { return kind; }
  const Insert* GetInsert() const { return &ins; }
};

struct TabStripModel;
struct TabStripModelObserver {
  virtual ~TabStripModelObserver() = default;
  virtual void OnTabStripModelChanged(TabStripModel*,
                                      const TabStripModelChange&,
                                      const TabStripSelectionChange&) {}
  virtual void OnTabStripModelDestroyed(TabStripModel*) {}
};

struct TabStripModel {
  std::vector<content::WebContents*> tabs;
  std::vector<TabStripModelObserver*> observers;
  bool empty() const { return tabs.empty(); }
  int count() const { return static_cast<int>(tabs.size()); }
  content::WebContents* GetWebContentsAt(int i) { return tabs[i]; }
  void AddObserver(TabStripModelObserver* o) { observers.push_back(o); }
  void RemoveObserver(TabStripModelObserver* o) {
    std::erase(observers, o);
  }
  void InsertTab(content::WebContents* wc) {
    tabs.push_back(wc);
    TabStripModelChange ch;
    ch.kind = TabStripModelChange::kInserted;
    ch.ins.contents.push_back({wc});
    TabStripSelectionChange sel;
    auto copy = observers;
    for (auto* o : copy) o->OnTabStripModelChanged(this, ch, sel);
  }
};

struct BrowserWindowInterface {
  Profile* prof = nullptr;
  TabStripModel model;
  views::Widget widget;
  Profile* GetProfile() const { return prof; }
  TabStripModel* GetTabStripModel() { return &model; }
};

struct BrowserView {
  views::Widget* widget = nullptr;
  views::Widget* GetWidget() { return widget; }
  static BrowserView* GetBrowserViewForBrowser(BrowserWindowInterface* b) {
    static std::map<BrowserWindowInterface*, BrowserView> views_map;
    if (!b) return nullptr;
    auto& bv = views_map[b];
    bv.widget = &b->widget;
    return &bv;
  }
};

struct ZanWindowGroup {
  BrowserWindowInterface* host_b = nullptr;
  std::vector<std::pair<Profile*, BrowserWindowInterface*>> members;
  std::vector<std::pair<Profile*, BrowserWindowInterface*>> GetSurvivingMembers() const {
    return members;
  }
};
struct ZanWindowGroupManager {
  std::vector<ZanWindowGroup*> groups;
  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager inst;
    return &inst;
  }
  std::vector<ZanWindowGroup*> GetGroupsForHostProfile(Profile* p) const {
    std::vector<ZanWindowGroup*> out;
    for (auto* g : groups) {
      if (g && g->host_b && g->host_b->prof == p) out.push_back(g);
    }
    return out;
  }
};
struct BrowserCollection { enum class Order { kActivation }; };
struct BrowserCollectionObserver {
  virtual ~BrowserCollectionObserver() = default;
  virtual void OnBrowserCreated(BrowserWindowInterface*) {}
  virtual void OnBrowserClosed(BrowserWindowInterface*) {}
};
struct GlobalBrowserCollection {
  std::vector<BrowserWindowInterface*> browsers;
  std::vector<BrowserCollectionObserver*> observers;
  static GlobalBrowserCollection* GetInstance() {
    static GlobalBrowserCollection inst;
    return &inst;
  }
  void AddObserver(BrowserCollectionObserver* o) { observers.push_back(o); }
  void RemoveObserver(BrowserCollectionObserver* o) { std::erase(observers, o); }
  void NotifyCreated(BrowserWindowInterface* b) {
    browsers.push_back(b);
    auto copy = observers;
    for (auto* o : copy) o->OnBrowserCreated(b);
  }
  template <class Fn>
  void ForEach(Fn fn, BrowserCollection::Order) {
    for (auto* b : browsers) {
      if (!fn(b)) break;
    }
  }
};

inline bool IsBrowserAliveInCollection(BrowserWindowInterface* target) {
  if (!target) return false;
  auto& b = GlobalBrowserCollection::GetInstance()->browsers;
  return std::find(b.begin(), b.end(), target) != b.end();
}
inline string ProfileIdFor(Profile* p) { return p ? p->id : string(); }
inline zan::ProfileDeleteCoordinator g_del_coord;
inline zan::ProfileDeleteCoordinator& GlobalProfileDeleteCoordinator() { return g_del_coord; }
inline zan::ProfileMigrationGate g_mig_gate;
inline zan::ProfileMigrationGate& GlobalProfileMigrationGate() { return g_mig_gate; }

// Authoritative mirror of Chromium's `ProfilesToDelete()` map from
// `chrome/browser/profiles/nuke_profile_directory_utils.cc`.
inline std::set<string>& ProfilesToDeleteMap() {
  static std::set<string> s;
  return s;
}
inline bool ScheduleProfileDirectoryForDeletion(const base::FilePath& path) {
  return ProfilesToDeleteMap().insert(path.AsUTF8Unsafe()).second;
}
inline void CancelProfileDeletion(const base::FilePath& path) {
  ProfilesToDeleteMap().erase(path.AsUTF8Unsafe());
}

struct FakeSidebar {
  int refresh_calls = 0;
  int snapshot_calls = 0;
  int reply_calls = 0;
  bool last_reply_ok = true;
  string last_reply_val;
  void RefreshSharedStoreState() { ++refresh_calls; }
  void PushSnapshot() { ++snapshot_calls; }
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    ++reply_calls;
    last_reply_ok = ok;
    last_reply_val = v.GetIfString() ? *v.GetIfString() : "";
  }
};
inline std::map<BrowserWindowInterface*, FakeSidebar*>& LiveSidebarsByHost() {
  static std::map<BrowserWindowInterface*, FakeSidebar*> m;
  return m;
}
struct FakeObservation {
  GlobalBrowserCollection* col = nullptr;
  BrowserCollectionObserver* obs = nullptr;
  void Observe(GlobalBrowserCollection* c, BrowserCollectionObserver* o) {
    col = c;
    obs = o;
    if (col && obs) col->AddObserver(obs);
  }
  void Reset() {
    if (col && obs) col->RemoveObserver(obs);
    col = nullptr;
    obs = nullptr;
  }
};
struct NoopObservation {
  void Reset() {}
};

namespace base_stub {
template <class T>
using WeakPtr = T*;
}

struct TestSession : public BrowserCollectionObserver,
                     public TabStripModelObserver {
  base_stub::WeakPtr<FakeSidebar> reply_self_ = nullptr;
  int32_t reply_surface_id_ = 1;
  uint64_t req_id_ = 7;
  string target_pid_;
  base::FilePath target_path_;
  BrowserWindowInterface* preallocated_handoff_host_ = nullptr;
  bool settled_ = false;
  bool cancel_check_pending_ = false;
  NoopObservation storage_observation_;
  FakeObservation browser_collection_observation_;
  std::vector<raw_ptr<TabStripModel>> observed_models_;
  struct CancelTabObserver : public content::WebContentsObserver {
    TestSession* session_;
    CancelTabObserver(content::WebContents* wc, TestSession* s)
        : content::WebContentsObserver(wc), session_(s) {}
    void BeforeUnloadFired(bool proceed) override;
    void BeforeUnloadDialogCancelled() override;
    void WebContentsDestroyed() override;
  };
  std::vector<std::unique_ptr<CancelTabObserver>> tab_observers_;

  static std::map<string, std::unique_ptr<TestSession>>& Registry() {
    static std::map<string, std::unique_ptr<TestSession>> reg;
    return reg;
  }

  ~TestSession() override { CleanupObservations(); }

  void StartObserving(Profile* loaded_target) {
    target_pid_ = loaded_target->id;
    target_path_ = loaded_target->GetPath();
    if (auto* collection = GlobalBrowserCollection::GetInstance()) {
      browser_collection_observation_.Observe(collection, this);
      collection->ForEach(
          [this](BrowserWindowInterface* b) {
            ObserveMatchingBrowser(b);
            return true;
          },
          BrowserCollection::Order::kActivation);
    }
  }

  void ObserveMatchingBrowser(BrowserWindowInterface* browser);
  void ObserveTab(content::WebContents* wc);
  void OnTabDestroyed(content::WebContents* wc);
  void CleanupObservations();
  void OnBrowserCreated(BrowserWindowInterface* browser) override;
  void OnBrowserClosed(BrowserWindowInterface* browser) override;
  void OnTabStripModelChanged(TabStripModel* tab_strip_model,
                              const TabStripModelChange& change,
                              const TabStripSelectionChange& selection) override;
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;
  void ScheduleCancelCheck() {
    if (settled_ || cancel_check_pending_) return;
    cancel_check_pending_ = true;
    CheckIfNativeDeletionCancelled();
  }
  void CheckIfNativeDeletionCancelled();
  void OnBeforeUnloadCancelled();
};

void TestSession::CancelTabObserver::BeforeUnloadFired(bool proceed) {
"""
    + take(
        SIDEBAR_SRC,
        "  if (!proceed && session_) {",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::CancelTabObserver::\n    BeforeUnloadDialogCancelled()",
    )
    + r"""
}

void TestSession::CancelTabObserver::BeforeUnloadDialogCancelled() {
"""
    + take(
        SIDEBAR_SRC,
        "  if (session_) {\n    session_->ScheduleCancelCheck();",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::CancelTabObserver::\n    WebContentsDestroyed()",
    )
    + r"""
}

void TestSession::CancelTabObserver::WebContentsDestroyed() {
"""
    + take(
        SIDEBAR_SRC,
        "  if (session_) {\n    session_->OnTabDestroyed(web_contents());",
        "}\n\nZanInvarSidebar::PendingProfileDeleteSession::PendingProfileDeleteSession(",
    )
    + r"""
}

void TestSession::ObserveMatchingBrowser(BrowserWindowInterface* browser) {
"""
    + take(
        SIDEBAR_SRC,
        "  // Match Chromium's TryToCloseBrowsersForProfile(match_original_profile=true)",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::ObserveTab(",
    )
    + r"""
}

void TestSession::ObserveTab(content::WebContents* wc) {
"""
    + take(
        SIDEBAR_SRC,
        "  if (settled_ || !wc) {",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::OnTabDestroyed(",
    )
    + r"""
}

void TestSession::OnTabDestroyed(content::WebContents* wc) {
"""
    + take(
        SIDEBAR_SRC,
        "  std::erase_if(tab_observers_, [wc](const auto& obs) {",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::CleanupObservations()",
    )
    + r"""
}

void TestSession::CleanupObservations() {
"""
    + take(
        SIDEBAR_SRC,
        "  storage_observation_.Reset();",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::OnBrowserCreated(",
    )
    + r"""
}

void TestSession::OnBrowserCreated(BrowserWindowInterface* browser) {
"""
    + take(
        SIDEBAR_SRC,
        "  ObserveMatchingBrowser(browser);",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::OnBrowserClosed(",
    )
    + r"""
}

void TestSession::OnBrowserClosed(BrowserWindowInterface* browser) {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::PendingProfileDeleteSession::OnBrowserClosed(\n    BrowserWindowInterface* browser) {",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::OnTabStripModelChanged(",
    ).split(") {\n", 1)[1]
    + r"""
}

void TestSession::OnTabStripModelChanged(TabStripModel* /*tab_strip_model*/,
                                         const TabStripModelChange& change,
                                         const TabStripSelectionChange& /*selection*/) {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::PendingProfileDeleteSession::OnTabStripModelChanged(",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::OnTabStripModelDestroyed(",
    ).split(") {\n", 1)[1]
    + r"""
}

void TestSession::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::PendingProfileDeleteSession::OnTabStripModelDestroyed(",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::ScheduleCancelCheck()",
    ).split(") {\n", 1)[1]
    + r"""
}

void TestSession::CheckIfNativeDeletionCancelled() {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::PendingProfileDeleteSession::\n    CheckIfNativeDeletionCancelled() {",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::OnBeforeUnloadCancelled()",
    ).split(") {\n", 1)[1]
    + r"""
}

void TestSession::OnBeforeUnloadCancelled() {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::PendingProfileDeleteSession::OnBeforeUnloadCancelled() {",
        "}\n\nvoid ZanInvarSidebar::PendingProfileDeleteSession::OnProfileWillBeRemoved(",
    ).split(") {\n", 1)[1].replace("base::WeakPtr<ZanInvarSidebar>", "base_stub::WeakPtr<FakeSidebar>")
    + r"""
}

"""
    + take(
        SIDEBAR_SRC,
        "bool HasActiveSurvivingMembers(Profile* target_profile) {",
        "\n}  // namespace\n\nZanInvarSidebar::PendingProfileDeleteSession::CancelTabObserver::",
    )
    + "\n}  // namespace del_test\n"
    + r"""
struct TabPlacement {
  string space_id;
  string folder_id;
};

zan::ProfileMigrationGate& GlobalProfileMigrationGate() {
  static zan::ProfileMigrationGate g;
  return g;
}

struct DeleteRestoreSidebar {
  L cached_spaces_;
  string active_space_id_ = "lab";
  base::flat_map<string, base::flat_map<int, TabPlacement>>
      tab_placements_by_profile_;
  void PushSnapshot() {}
  string GetActiveProfileId() { return "Default"; }

  void ApplyDeleteBroadcast(const D& payload) {
    auto* self = this;
"""
    + take(
        SIDEBAR_SRC,
        '                const std::string* scope = payload.FindString("scope");',
        '                if (scope && *scope == "profile"',
    ).replace(
        "const std::string* changed_pid =",
        "[[maybe_unused]] const std::string* changed_pid =",
    )
    + r"""
  }

  void ApplyGlobalRead(const D& state) {
    const string global_status = "ok";
"""
    + take(
        SIDEBAR_SRC,
        '  if (global_status == "ok" || global_status == "not_found") {',
        "  // Only apply per-Profile",
    )
    + r"""
  }

  void ApplyRestoreWithSpace(const string& archived_space_id) {
    auto* target_sidebar = this;
    string restore_pid = "Default";
"""
    + take(
        SIDEBAR_SRC,
        "                    std::string resolved_space_id = archived_space_id;",
        "                  }\n                }\n                if (self)",
    ).replace("sessions::SessionTabHelper::IdForTab(created_wc).id()", "42")
    + r"""
  }
};

int main() {
  // 1. Corrupt global.json + healthy profile.json MUST remain non-writable.
  {
    zan::ProfileMigrationGate gate;
    gate.OnStoreRead("Default", "error", "ok");
    Expect(!gate.IsWritable("Default"),
           "corrupt global + healthy profile blocks writes");
  }

  // 2. Dual legacy Profile migration in BOTH orders & repeated twice:
  //    3 + 3 Spaces, 3 preserved preferences, remapped folder/archive/meta refs,
  //    and cross-Profile ATC targetSpaceId mapped by targetProfileId.
  {
    D legacy;
    L old_spaces;
    for (string x : {"work", "life", "lab"}) {
      old_spaces.Append(D{{"id", x}});
    }
    legacy.Set("spaces", old_spaces);
    legacy.Set("appearanceOverride", "dark");
    legacy.Set("autoArchiveHours", 48.0);
    legacy.Set("pageZoomByHost", D{{"sample.test", 125.0}});
    legacy.Set("folders", L{D{{"id", "f"}, {"spaceId", "work"}}});
    legacy.Set("archivedTabs", L{D{{"id", "a"}, {"spaceId", "lab"}}});
    legacy.Set("tabMetaByUrl", D{{"test", D{{"spaceId", "life"}}}});
    legacy.Set("atcRules",
               L{D{{"id", "route"},
                   {"targetProfileId", "Default"},
                   {"targetSpaceId", "work"}}});

    for (bool reverse : {false, true}) {
      L merged;
      for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < 2; ++i) {
          string pid = (static_cast<bool>(i) != reverse) ? "Profile 1" : "Default";
          auto [g, p] = RunLegacyMigration(&legacy, pid);
          merged = UnionSpacesById(merged, *g.FindList("spaces"));
          Expect(*p.FindString("appearanceOverride") == "dark",
                 "appearanceOverride preserved");
          Expect(p.Find("autoArchiveHours")->number == 48.0,
                 "autoArchiveHours preserved");
          Expect(p.FindDict("pageZoomByHost")->Find("sample.test")->number == 125.0,
                 "pageZoomByHost preserved");
          Expect(*p.FindList("folders")->at(0).dict->FindString("spaceId") ==
                     RemapLegacySpaceId(pid, "work"),
                 "folder spaceId remapped");
          Expect(*p.FindList("archivedTabs")->at(0).dict->FindString("spaceId") ==
                     RemapLegacySpaceId(pid, "lab"),
                 "archivedTab spaceId remapped");
          Expect(*p.FindDict("tabMetaByUrl")->FindDict("test")->FindString("spaceId") ==
                     RemapLegacySpaceId(pid, "life"),
                 "tabMetaByUrl spaceId remapped");
        }
      }
      Expect(merged.size() == 6u, "both profiles retain all 3 spaces each");
      int p1_count = 0;
      for (const auto& v : merged) {
        if (*v.dict->FindString("profileId") == "Profile 1") {
          ++p1_count;
        }
      }
      Expect(p1_count == 3, "Profile 1 owns 3 distinct spaces");
    }

    auto [g, p] = RunLegacyMigration(&legacy, "Profile 1");
    D global_state, eff;
    Expect(ApplyCollectionOps(global_state, *g.FindDict("__ops"), eff).empty(),
           "ATC __ops merge succeeds");
    const D& rule = *global_state.FindList("atcRules")->at(0).dict;
    Expect(*rule.FindString("targetProfileId") == "Default",
           "cross-profile ATC targetProfileId preserved");
    Expect(*rule.FindString("targetSpaceId") == "work",
           "cross-profile ATC targetSpaceId mapped under targetProfileId");
  }

  // 3. Same-window A -> B -> A Profile roundtrip keeps still-open tab placements.
  {
    ZanInvarSidebar sb;
    sb.active = sb.cached_favorites_profile_id_ = "Default";
    sb.tab_placements_by_profile_["Default"][42] = {"life", "reading"};
    sb.active = "Profile 1";
    sb.OnActiveProfileChanged(nullptr, nullptr);
    sb.cached_favorites_profile_id_ = "Profile 1";
    sb.active = "Default";
    sb.OnActiveProfileChanged(nullptr, nullptr);
    Expect(sb.tab_placements_by_profile_["Default"].contains(42) &&
               sb.tab_placements_by_profile_["Default"][42] ==
                   std::make_pair(string("life"), string("reading")),
           "A -> B -> A preserves live tab 42 space and folder");
  }

  // 4. Stale toggleFolderCollapsed never resurrects a deleted folder or
  //    overwrites a concurrent DeleteSpace spaceId re-home.
  {
    D state, eff;
    auto apply = [&](D patch) {
      return ApplyCollectionOps(state, *patch.FindDict("__ops"), eff);
    };
    state.Set("folders", L{D{{"id", "f"}, {"spaceId", "new"}}});
    D toggle_patch = MakeCollectionFieldPatch("folders", "f", "collapsed", true);
    Expect(apply(toggle_patch).empty(), "patch on existing folder succeeds");
    Expect(*state.FindList("folders")->at(0).dict->FindString("spaceId") == "new",
           "patch preserves latest spaceId on disk");
    Expect(apply(MakeCollectionRemovePatch("folders", "f")).empty(),
           "folder delete succeeds");
    Expect(apply(toggle_patch) == "folder_not_found",
           "stale toggle after delete fails with folder_not_found");
    Expect(state.FindList("folders")->empty(),
           "deleted folder is never resurrected");
  }

  // 5. Two concurrent windows racing for the 8th favorite slot: 9th fails
  //    atomically with favorites_full instead of silently truncating.
  {
    D state, eff;
    auto apply = [&](D patch) {
      return ApplyCollectionOps(state, *patch.FindDict("__ops"), eff);
    };
    for (int i = 0; i < 9; ++i) {
      string err = apply(
          MakeCollectionUpsertPatch("favorites", D{{"id", std::to_string(i)}}));
      Expect(i < 8 ? err.empty() : err == "favorites_full",
             "8th favorite succeeds, 9th returns favorites_full");
    }
    Expect(state.FindList("favorites")->size() == 8u,
           "favorites remains capped at 8");
  }

  // 6. DeleteSpace re-homes folders, tabMetaByUrl, AND archivedTabs to fallback.
  {
    D prof{
        {"folders", L{D{{"id", "f"}, {"spaceId", "lab"}}}},
        {"tabMetaByUrl", D{{"https://a.test/", D{{"spaceId", "lab"}}}}},
        {"archivedTabs", L{D{{"id", "a"}, {"spaceId", "lab"}}}},
    };
    Expect(RunDeleteSpaceProfileRehome(prof, "lab", "work"),
           "DeleteSpace reports profile updated");
    Expect(*prof.FindList("folders")->at(0).dict->FindString("spaceId") == "work",
           "DeleteSpace re-homes folder spaceId");
    Expect(*prof.FindDict("tabMetaByUrl")->FindDict("https://a.test/")->FindString("spaceId") == "work",
           "DeleteSpace re-homes tabMetaByUrl spaceId");
    Expect(*prof.FindList("archivedTabs")->at(0).dict->FindString("spaceId") == "work",
           "DeleteSpace re-homes archivedTabs spaceId");
  }

  // 7. Concurrent deleteSpace + restoreArchivedTab race: BOTH legal callback
  //    orderings (refresh -> restore AND restore -> refresh) MUST land on the
  //    valid fallback Space "work", never the deleted Space "lab".
  {
    L before{D{{"id", "work"}}, D{{"id", "lab"}}, D{{"id", "life"}}};
    L remaining{D{{"id", "work"}}, D{{"id", "life"}}};
    D payload{{"scope", "deleteSpace"},
              {"data", D{{"deletedSpaceId", "lab"},
                         {"fallbackSpaceId", "work"},
                         {"ownerProfileId", "Default"},
                         {"spaces", remaining}}}};
    D state{{"global", D{{"spaces", remaining}}}};
    for (bool read_first : {true, false}) {
      DeleteRestoreSidebar sb;
      sb.cached_spaces_ = before.Clone();
      sb.ApplyDeleteBroadcast(payload);
      if (read_first) sb.ApplyGlobalRead(state);
      sb.ApplyRestoreWithSpace("lab");
      if (!read_first) sb.ApplyGlobalRead(state);
      Expect(sb.tab_placements_by_profile_.at("Default").at(42).space_id ==
                 "work",
             "concurrent deleteSpace + restore lands on valid fallback Space");
    }
  }

  // 8. DeleteProfileOnIo production logic: corrupt global refused, sole Default
  //    without survivor refused, Default with verified survivor rebinds sole
  //    Space & prunes orphaned ATC rules, Profile 1 deletion preserves Default.
  {
    D g_single{
        {"spaces", L{D{{"id", "work"}, {"profileId", "Default"}}}},
        {"atcRules",
         L{D{{"id", "r1"}, {"targetProfileId", "Default"}, {"targetSpaceId", "work"}},
           D{{"id", "r2"}, {"targetProfileId", "Profile 1"}, {"targetSpaceId", "p1-sp"}}}},
    };
    auto err_corrupt =
        RunDeleteProfileGlobalStep(g_single, false, true, "Profile 1", "Default");
    Expect(!err_corrupt.ok && err_corrupt.error == "existing_global_unreadable",
           "DeleteProfile refuses when global.json is corrupt");

    auto err_sole =
        RunDeleteProfileGlobalStep(g_single, true, false, "Default", "");
    Expect(!err_sole.ok && err_sole.error == "cannot_delete_sole_default_profile",
           "DeleteProfile refuses deleting Default without verified survivor");

    auto ok_handoff =
        RunDeleteProfileGlobalStep(g_single, true, false, "Default", "Profile 1");
    Expect(ok_handoff.ok && ok_handoff.global_changed,
           "DeleteProfile allows deleting Default with verified Profile 1 survivor");
    Expect(ok_handoff.candidate.FindList("spaces")->size() == 1u &&
               *ok_handoff.candidate.FindList("spaces")->at(0).dict->FindString("profileId") ==
                   "Profile 1",
           "sole Space rebound to surviving Profile 1");
    Expect(ok_handoff.candidate.FindList("atcRules")->size() == 1u &&
               *ok_handoff.candidate.FindList("atcRules")->at(0).dict->FindString("id") == "r2",
           "ATC rule targeting deleted Default pruned while Profile 1 rule kept");

    D g_dual{
        {"spaces",
         L{D{{"id", "work"}, {"profileId", "Default"}},
           D{{"id", "Profile 1::work"}, {"profileId", "Profile 1"}}}},
        {"atcRules",
         L{D{{"id", "r-def"}, {"targetProfileId", "Default"}, {"targetSpaceId", "work"}},
           D{{"id", "r-p1-prof"}, {"targetProfileId", "Profile 1"}, {"targetSpaceId", "work"}},
           D{{"id", "r-p1-sp"}, {"targetProfileId", "Default"}, {"targetSpaceId", "Profile 1::work"}}}},
    };
    auto ok_p1 =
        RunDeleteProfileGlobalStep(g_dual, true, false, "Profile 1", "Default");
    Expect(ok_p1.ok && ok_p1.global_changed, "DeleteProfile removes Profile 1 cleanly");
    Expect(ok_p1.candidate.FindList("spaces")->size() == 1u &&
               *ok_p1.candidate.FindList("spaces")->at(0).dict->FindString("id") == "work",
           "Default Space preserved when Profile 1 deleted");
    Expect(ok_p1.candidate.FindList("atcRules")->size() == 1u &&
               *ok_p1.candidate.FindList("atcRules")->at(0).dict->FindString("id") == "r-def",
           "ATC rules targeting deleted Profile 1 or its Space both pruned");
  }

  // 10. Real filesystem DeleteProfileOnIo test + rollback on base::DeleteFile failure
  //     (mutation guard: removing base::DeleteFile(path) MUST fail this test!).
  {
    auto tmp = std::filesystem::temp_directory_path() / "zan_store_real_fs_delete";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "profiles", ec);

    base::FilePath root(tmp);
    base::FilePath global_path = root.AppendASCII("global.json");
    base::FilePath p1_path = root.AppendASCII("profiles").AppendASCII("Profile 1.json");
    D initial_global{
        {"spaces",
         L{D{{"id", "work"}, {"profileId", "Default"}},
           D{{"id", "Profile 1::work"}, {"profileId", "Profile 1"}}}},
    };
    const string orig_global_text = *base::WriteJson(initial_global);
    Expect(WriteJsonAtomicallyOnIo(global_path, orig_global_text),
           "seed global.json on disk");
    Expect(WriteJsonAtomicallyOnIo(p1_path, "{\"favorites\":[{\"id\":\"f1\"}]}"),
           "seed profiles/Profile 1.json on disk");

    // 10a. Simulated base::DeleteFile failure MUST roll global.json back byte-for-byte.
    DiskStoreHarness h_fail;
    h_fail.io_global_ = initial_global.Clone();
    h_fail.io_profile_status_["Profile 1"] = DiskStoreHarness::FileStatus::kOk;
    base::g_fail_delete_file = true;
    auto fail_res = h_fail.RunDeleteProfileFullDisk(root, "Profile 1", "Default");
    base::g_fail_delete_file = false;
    Expect(!fail_res.ok && fail_res.error == "disk_delete_failed",
           "DeleteFile failure returns disk_delete_failed");
    Expect(!fail_res.global_updated, "global_updated cleared on rollback");
    Expect(ReadFileText(global_path) == orig_global_text,
           "global.json rolled back byte-for-byte on DeleteFile failure");
    Expect(base::PathExists(p1_path),
           "Profile 1.json still exists after failed delete");

    // 10b. Recovery after Chromium already removed Profile 1 (only Default remains
    //      live) and filesystem becomes writable again: ReconcileOrphanedProfilesOnIo
    //      MUST delete the orphan Profile 1.json and prune its orphan Space on disk!
    //      (regression for PR #53 Astra R2 P1 #2).
    auto rec_res =
        h_fail.ReconcileOrphanedProfilesOnIo(root, {"Default"}, "Default");
    Expect(rec_res.ok && rec_res.global_updated,
           "orphan reconciliation succeeds once filesystem recovers");
    Expect(!base::PathExists(p1_path),
           "orphan profiles/Profile 1.json deleted by ReconcileOrphanedProfilesOnIo");
    Expect(ReadFileText(global_path).find("Profile 1::work") == string::npos,
           "orphan Space pruned from global.json on disk by ReconcileOrphanedProfilesOnIo");

    // 10c. Real successful direct delete MUST remove profiles/Profile 2.json on disk
    //      and persist pruned global.json on disk.
    base::FilePath p2_path = root.AppendASCII("profiles").AppendASCII("Profile 2.json");
    D g2{
        {"spaces",
         L{D{{"id", "work"}, {"profileId", "Default"}},
           D{{"id", "Profile 2::work"}, {"profileId", "Profile 2"}}}},
    };
    Expect(WriteJsonAtomicallyOnIo(global_path, *base::WriteJson(g2)),
           "seed global.json for direct delete");
    Expect(WriteJsonAtomicallyOnIo(p2_path, "{\"favorites\":[]}"),
           "seed profiles/Profile 2.json on disk");
    DiskStoreHarness h_ok;
    h_ok.io_global_ = g2.Clone();
    h_ok.io_profile_status_["Profile 2"] = DiskStoreHarness::FileStatus::kOk;
    auto ok_res = h_ok.RunDeleteProfileFullDisk(root, "Profile 2", "Default");
    Expect(ok_res.ok && ok_res.global_updated,
           "real-FS DeleteProfileOnIo succeeds");
    Expect(!base::PathExists(p2_path),
           "profiles/Profile 2.json actually deleted from disk");
    Expect(ReadFileText(global_path).find("Profile 2::work") == string::npos,
           "global.json on disk no longer contains deleted Profile 2 Space");
    Expect(h_ok.io_profile_status_["Profile 2"] ==
               DiskStoreHarness::FileStatus::kNotFound,
           "in-memory profile status updated to kNotFound");

#ifndef _WIN32
    // 10d. Unreadable `profiles/` dir MUST fail ReconcileOrphanedProfilesOnIo
    //      (preserving retry flag) rather than silently clearing it, and must
    //      clean up once permissions recover (PR #54 Astra R1 P2).
    if (::geteuid() != 0) {
      auto perm_root = tmp / "perm_check";
      std::filesystem::create_directories(perm_root / "profiles", ec);
      base::FilePath ghost_path(perm_root / "profiles" / "Ghost.json");
      Expect(WriteJsonAtomicallyOnIo(ghost_path, "{\"favorites\":[]}"),
             "seed Ghost.json for unreadable dir scan test");
      std::filesystem::permissions(perm_root / "profiles",
                                   std::filesystem::perms::none, ec);
      DiskStoreHarness h_perm;
      h_perm.io_global_ = D{{"spaces", L{D{{"id", "work"}, {"profileId", "Default"}}}}};
      auto scan_fail = h_perm.ReconcileOrphanedProfilesOnIo(
          base::FilePath(perm_root), {"Default"}, "Default");
      std::filesystem::permissions(perm_root / "profiles",
                                   std::filesystem::perms::owner_all, ec);
      Expect(!scan_fail.ok && scan_fail.error == "profiles_dir_scan_failed",
             "unreadable profiles/ fails reconcile so retry flag stays armed");
      Expect(base::PathExists(ghost_path),
             "Ghost.json still present while profiles/ was unreadable");

      auto scan_retry = h_perm.ReconcileOrphanedProfilesOnIo(
          base::FilePath(perm_root), {"Default"}, "Default");
      Expect(scan_retry.ok, "retry reconcile succeeds after permissions recover");
      Expect(!base::PathExists(ghost_path),
             "Ghost.json deleted once profiles/ becomes readable again");
    }
#endif

    std::filesystem::remove_all(tmp, ec);
  }

  // 11. Broadcast deleteProfile keeps Profile in kDeleting (NEVER ResetProfile)
  //     so a still-closing window cannot trigger legacy migration on not_found
  //     (regression for PR #53 Astra R1 P1 #4).
  {
    DeleteRestoreSidebar sb;
    GlobalProfileMigrationGate().OnStoreRead("Profile 1", "ok", "ok");
    Expect(GlobalProfileMigrationGate().IsWritable("Profile 1"),
           "Profile 1 writable before delete broadcast");
    D payload{{"scope", "deleteProfile"}, {"profileId", "Profile 1"}};
    sb.ApplyDeleteBroadcast(payload);
    Expect(!GlobalProfileMigrationGate().IsWritable("Profile 1"),
           "deleteProfile broadcast locks Profile 1 in kDeleting");
    Expect(GlobalProfileMigrationGate().OnStoreRead("Profile 1", "ok", "not_found") ==
               zan::StoreReadAction::kNone,
           "post-broadcast not_found read NEVER starts legacy migration");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
  }

  // 12. Production OTR/Incognito & late-created window/tab beforeunload cancel
  //     (runs REAL extracted OnBeforeUnloadCancelled body) + concurrent host
  //     HasActiveSurvivingMembers guard (PR #54 Astra R1 P1 #1, P1 #2 & mutation).
  {
    using namespace del_test;
    del_test::Profile regular_a{"A", nullptr};
    regular_a.original = &regular_a;
    del_test::Profile otr_a{"A", &regular_a};
    del_test::Profile regular_b{"B", nullptr};
    regular_b.original = &regular_b;
    del_test::Profile regular_def{"Default", nullptr};
    regular_def.original = &regular_def;

    content::WebContents wc_a{101};
    content::WebContents wc_late_otr{102};
    content::WebContents wc_late_tab{103};
    content::WebContents wc_b{202};
    del_test::BrowserWindowInterface win_a;
    win_a.prof = &regular_a;
    win_a.model.tabs = {&wc_a};
    del_test::BrowserWindowInterface late_incog_a;
    late_incog_a.prof = &otr_a;
    late_incog_a.model.tabs = {&wc_late_otr};
    del_test::BrowserWindowInterface win_b;
    win_b.prof = &regular_b;
    win_b.model.tabs = {&wc_b};
    del_test::BrowserWindowInterface hidden_handoff;
    hidden_handoff.prof = &regular_def;

    FakeSidebar reply_sb;
    LiveSidebarsByHost().clear();
    LiveSidebarsByHost()[&win_b] = &reply_sb;

    // 12a. Late-created OTR window clicking Stay unlocks REAL coordinator & gate,
    //      closes hidden pre-allocated replacement host, and erases session;
    //      meanwhile an unrelated single-tab Cmd+W cancel while Chromium's
    //      ProfilesToDelete still holds A MUST NOT prematurely settle!
    ProfilesToDeleteMap().clear();
    GlobalBrowserCollection::GetInstance()->browsers = {&win_a, &win_b, &hidden_handoff};
    g_mig_gate.OnStoreRead("A", "ok", "ok");
    auto d1 = g_del_coord.TryBeginDelete("A", {"A", "B", "Default"}, {"A", "B"});
    Expect(d1.allowed, "initial delete A allowed");
    g_mig_gate.MarkDeleting("A");
    Expect(ScheduleProfileDirectoryForDeletion(regular_a.GetPath()),
           "Chromium DeleteProfileHelper schedules A in ProfilesToDelete");

    auto sess1 = std::make_unique<TestSession>();
    sess1->reply_self_ = &reply_sb;
    sess1->preallocated_handoff_host_ = &hidden_handoff;
    sess1->StartObserving(&regular_a);
    TestSession* sess1_raw = sess1.get();
    TestSession::Registry()["A"] = std::move(sess1);
    Expect(sess1_raw->tab_observers_.size() == 1u,
           "initial regular browser A tab observed (B excluded)");

    // Open a late OTR window for A while delete is waiting on beforeunload!
    GlobalBrowserCollection::GetInstance()->NotifyCreated(&late_incog_a);
    Expect(sess1_raw->tab_observers_.size() == 2u,
           "late-created OTR browser of A dynamically receives CancelTabObserver");

    // Also insert a late tab into that OTR window!
    late_incog_a.model.InsertTab(&wc_late_tab);
    Expect(sess1_raw->tab_observers_.size() == 3u,
           "late-inserted tab inside OTR browser dynamically receives CancelTabObserver");

    // Unrelated single-tab Cmd+W Stay while ProfilesToDelete STILL holds A:
    // MUST NOT cancel the profile deletion or close hidden handoff!
    sess1_raw->tab_observers_.back()->BeforeUnloadDialogCancelled();
    Expect(TestSession::Registry().contains("A"),
           "unrelated single-tab Stay does NOT settle session while ProfilesToDelete holds A");
    Expect(hidden_handoff.widget.close_calls == 0,
           "unrelated single-tab Stay keeps hidden pre-allocated handoff host alive");

    // BeforeUnloadFired(true) must NOT cancel.
    sess1_raw->tab_observers_.back()->BeforeUnloadFired(true);
    Expect(TestSession::Registry().contains("A"),
           "BeforeUnloadFired(true) does not settle session");

    // Now Chromium actually aborts CloseAllBrowsersWithProfile on the late OTR tab
    // (calling CancelProfileDeletion(A)) and notifies BeforeUnloadDialogCancelled!
    CancelProfileDeletion(regular_a.GetPath());
    sess1_raw->tab_observers_.back()->BeforeUnloadDialogCancelled();
    Expect(!TestSession::Registry().contains("A"),
           "late OTR cancel erases session from Registry");
    Expect(!ProfilesToDeleteMap().contains(regular_a.GetPath().AsUTF8Unsafe()),
           "CheckIfNativeDeletionCancelled leaves Chromium ProfilesToDelete clean");
    Expect(hidden_handoff.widget.close_calls == 1,
           "late OTR cancel silently closes hidden pre-allocated handoff host");
    Expect(reply_sb.reply_calls == 1 && !reply_sb.last_reply_ok &&
               reply_sb.last_reply_val == "profile_delete_cancelled",
           "late OTR cancel replies profile_delete_cancelled");
    Expect(g_mig_gate.IsWritable("A"),
           "REAL OnBeforeUnloadCancelled restores A to writable (mutation guard)");
    auto retry = g_del_coord.TryBeginDelete("A", {"A", "B", "Default"}, {"A", "B"});
    Expect(retry.allowed,
           "REAL OnBeforeUnloadCancelled releases coordinator lock for retry (mutation guard)");

    // 12b. Second session exercises BeforeUnloadFired(false) path end-to-end.
    g_mig_gate.MarkDeleting("A");
    Expect(ScheduleProfileDirectoryForDeletion(regular_a.GetPath()),
           "second delete schedules A in ProfilesToDelete");
    auto sess2 = std::make_unique<TestSession>();
    sess2->reply_self_ = &reply_sb;
    sess2->StartObserving(&regular_a);
    TestSession* sess2_raw = sess2.get();
    TestSession::Registry()["A"] = std::move(sess2);
    CancelProfileDeletion(regular_a.GetPath());
    sess2_raw->tab_observers_[0]->BeforeUnloadFired(false);
    Expect(!TestSession::Registry().contains("A") && g_mig_gate.IsWritable("A"),
           "BeforeUnloadFired(false) executes REAL OnBeforeUnloadCancelled");
    auto retry2 = g_del_coord.TryBeginDelete("A", {"A", "B", "Default"}, {"A", "B"});
    Expect(retry2.allowed, "retry after BeforeUnloadFired(false) allowed");
    g_del_coord.FinishDelete("A");
    ProfilesToDeleteMap().clear();

    // 12c. Concurrent delete: B starts deleting (still cancellable via beforeunload)
    //      while hosted in A -> HasActiveSurvivingMembers(&A) MUST STILL block A!
    del_test::BrowserWindowInterface host_a;
    host_a.prof = &regular_a;
    ZanWindowGroup group_a;
    group_a.host_b = &host_a;
    group_a.members = {{&regular_b, &win_b}};
    ZanWindowGroupManager::GetInstance()->groups = {&group_a};
    auto bdel = g_del_coord.TryBeginDelete("B", {"A", "B", "Default"}, {"A", "Default"});
    Expect(bdel.allowed, "concurrent delete B allowed while Default survives");
    Expect(HasActiveSurvivingMembers(&regular_a),
           "HasActiveSurvivingMembers STILL blocks host A while member B is in-flight deleting");
    g_del_coord.FinishDelete("B");
    Expect(HasActiveSurvivingMembers(&regular_a),
           "HasActiveSurvivingMembers still blocks host A after member B clicks Stay");
    win_b.model.tabs.clear();
    Expect(!HasActiveSurvivingMembers(&regular_a),
           "HasActiveSurvivingMembers returns false once member B has 0 tabs");

    TestSession::Registry().clear();
    LiveSidebarsByHost().clear();
    ZanWindowGroupManager::GetInstance()->groups.clear();
    GlobalBrowserCollection::GetInstance()->browsers.clear();
  }

  std::cout << "STORE_SIDEBAR_REGRESSION_OK (" << g_assertions
            << " assertions passed)\n";
  return 0;
}
"""
)


def main() -> int:
    cxx = os.environ.get("CXX", "clang++")
    is_unix = platform.system() in ("Darwin", "Linux")
    with TemporaryDirectory() as tmp:
        src = Path(tmp) / "store_sidebar_regression.cc"
        exe = Path(tmp) / ("store_sidebar_regression.exe" if not is_unix else "store_sidebar_regression")
        src.write_text(HARNESS_CODE, encoding="utf-8")
        cmd = [
            cxx,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-range-loop-construct",
        ]
        if is_unix:
            cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        cmd += [
            f"-I{ROOT / 'engine/overlay'}",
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
