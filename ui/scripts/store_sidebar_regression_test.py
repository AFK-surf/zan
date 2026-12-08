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
GROUP_SRC = (ZAN_DIR / "zan_window_group.cc").read_text(encoding="utf-8")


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
#include <tuple>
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
  bool MatchesExtension(const char* ext) const {
    if (!ext) return false;
    string name = p.filename().string();
    string e(ext);
    return name.size() >= e.size() &&
           name.compare(name.size() - e.size(), e.size(), e) == 0;
  }
  bool empty() const { return p.empty(); }
  bool operator==(const FilePath& o) const { return p == o.p; }
  bool operator!=(const FilePath& o) const { return p != o.p; }
};

struct File {
  enum Error {
    FILE_OK = 0,
    FILE_ERROR_FAILED = -1,
    FILE_ERROR_NOT_FOUND = -4,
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
        if (ec == std::errc::no_such_file_or_directory) {
          error = File::FILE_ERROR_NOT_FOUND;
        } else {
          error = File::FILE_ERROR_ACCESS_DENIED;
        }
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

template <class F, class... Args>
auto BindOnce(F f, Args... args) {
  return [f = std::move(f), tup = std::make_tuple(std::move(args)...)](
             auto... rest) mutable {
    return std::apply(
        [&](auto&&... bound) { return f(std::move(bound)..., std::move(rest)...); },
        std::move(tup));
  };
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
// Production-extracted ZanWindowGroup deleting-host/target member-attachment lock
// & HasActiveMembersForHostProfile harness (runs REAL EnsureMember, ShowProfile,
// DestroyAllMembers, and HasActiveMembersForHostProfile from zan_window_group.cc
// against the REAL zan::GlobalProfileDeleteCoordinator()).
namespace del_test {
using zan::GlobalProfileDeleteCoordinator;

namespace content {
struct WebContents { int id = 0; };
}  // namespace content

namespace views {
struct Widget {
  int close_calls = 0;
  bool visible = true;
  void Close() { ++close_calls; }
  void SetVisibilityChangedAnimationsEnabled(bool) {}
  void Show() { visible = true; }
  void Activate() {}
  bool IsVisible() const { return visible; }
};
}  // namespace views

namespace gfx {
struct Rect {
  bool IsEmpty() const { return true; }
};
}  // namespace gfx

struct GURL {
  string spec;
  explicit GURL(const char* s = "") : spec(s ? s : "") {}
  bool is_valid() const { return !spec.empty(); }
};

struct Profile {
  string id;
  Profile* original = nullptr;
  bool otr = false;
  bool guest = false;
  base::FilePath path;
  explicit Profile(string i, Profile* orig = nullptr, bool is_otr = false)
      : id(std::move(i)),
        original(orig),
        otr(is_otr),
        path("/tmp/profiles/" + id) {}
  Profile* GetOriginalProfile() { return original ? original : this; }
  const Profile* GetOriginalProfile() const { return original ? original : this; }
  bool IsOffTheRecord() const { return otr; }
  bool IsGuestSession() const { return guest; }
  base::FilePath GetPath() const { return path; }
};

struct TabStripModel {
  std::vector<content::WebContents*> tabs;
  bool empty() const { return tabs.empty(); }
  int count() const { return static_cast<int>(tabs.size()); }
};

struct BrowserWindowInterface {
  enum class CreationStatus { kOk };
  Profile* prof = nullptr;
  TabStripModel model;
  views::Widget widget;
  Profile* GetProfile() const { return prof; }
  TabStripModel* GetTabStripModel() { return &model; }
};

struct ScopedPendingMemberProfile {
  explicit ScopedPendingMemberProfile(Profile*) {}
};

struct BrowserWindowCreateParams {
  Profile* p;
  bool can_resize = true;
  bool can_maximize = true;
  bool can_fullscreen = true;
  gfx::Rect initial_bounds;
  BrowserWindowCreateParams(Profile* profile, bool) : p(profile) {}
};

inline BrowserWindowInterface g_created_member_browser;
inline int g_created_member_count = 0;

inline BrowserWindowInterface* CreateBrowserWindow(BrowserWindowCreateParams p) {
  ++g_created_member_count;
  g_created_member_browser.prof = p.p;
  g_created_member_browser.model.tabs.clear();
  g_created_member_browser.widget = views::Widget{};
  return &g_created_member_browser;
}
inline BrowserWindowInterface::CreationStatus
GetBrowserWindowCreationStatusForProfile(Profile&) {
  return BrowserWindowInterface::CreationStatus::kOk;
}
inline void RegisterMemberBrowser(BrowserWindowInterface*) {}
inline views::Widget* WidgetForBrowser(BrowserWindowInterface* b) {
  return b ? &b->widget : nullptr;
}
inline bool AttachAndConfigureMemberWindowPlatform(views::Widget*,
                                                   views::Widget*) {
  return true;
}
inline void SyncMemberWindowBoundsPlatform(views::Widget*,
                                           views::Widget*,
                                           const gfx::Rect&) {}
inline string ProfileIdFor(const Profile* p) {
  if (!p) return string();
  const Profile* orig = p->GetOriginalProfile();
  return (orig ? orig : p)->GetPath().BaseName().AsUTF8Unsafe();
}

namespace chrome {
inline void AddTabAt(BrowserWindowInterface* b, GURL, int, bool) {
  static content::WebContents tab{456};
  if (b) b->model.tabs.push_back(&tab);
}
}  // namespace chrome

struct MemberHandle {
  BrowserWindowInterface* p = nullptr;
  MemberHandle() = default;
  explicit MemberHandle(BrowserWindowInterface* b) : p(b) {}
  BrowserWindowInterface* get() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};

struct ZanWindowGroup {
  BrowserWindowInterface* host_ = nullptr;
  Profile* active_profile_ = nullptr;
  std::map<Profile*, MemberHandle> members_;
  views::Widget* GetHostWidget() { return WidgetForBrowser(host_); }
  gfx::Rect GetHostContentBoundsInScreen() { return {}; }
  BrowserWindowInterface* active_member() {
    auto it = members_.find(active_profile_);
    return it == members_.end() ? nullptr : it->second.get();
  }
  void HideMember(BrowserWindowInterface*) {}
  void SetHostContentVisible(bool) {}
  std::vector<std::pair<Profile*, BrowserWindowInterface*>>
  GetSurvivingMembers() const {
    std::vector<std::pair<Profile*, BrowserWindowInterface*>> out;
    for (const auto& [p, b] : members_) {
      if (p && b && (!host_ || p != host_->GetProfile())) {
        out.emplace_back(p, b.get());
      }
    }
    return out;
  }
  BrowserWindowInterface* EnsureMember(Profile* member_profile,
                                       const GURL& initial_url);
  bool ShowProfile(Profile* target_profile, const GURL& initial_url);
  void DestroyAllMembers();
};

struct ZanWindowGroupManager {
  std::map<BrowserWindowInterface*, std::shared_ptr<ZanWindowGroup>> groups_;
  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager inst;
    return &inst;
  }
  void NotifyActiveProfileChanged(BrowserWindowInterface*, Profile*) {}
  std::vector<ZanWindowGroup*> GetGroupsForHostProfile(Profile* host_profile) const;
  bool HasActiveMembersForHostProfile(Profile* host_profile) const;
};

"""
    + take(
        GROUP_SRC,
        "BrowserWindowInterface* ZanWindowGroup::EnsureMember(",
        "bool ZanWindowGroup::CloseProfileMember(",
    )
    + "\n"
    + take(
        GROUP_SRC,
        "void ZanWindowGroup::DestroyAllMembers()",
        "void ZanWindowGroup::OnBrowserClosed(",
    )
    + "\n"
    + take(
        GROUP_SRC,
        "std::vector<ZanWindowGroup*> ZanWindowGroupManager::GetGroupsForHostProfile(",
        "void ZanWindowGroupManager::CloseProfileMembersAcrossAllGroups(",
    )
    + "\n}  // namespace del_test\n"
    + r"""
// Production-extracted legacy migration write-continuation + omitted-profile
// ID collection harnesses (PR #55 Astra R1 P1 #1 & P1 #3).
zan::ProfileMigrationGate& GlobalProfileMigrationGate() {
  static zan::ProfileMigrationGate g;
  return g;
}
using zan::GlobalProfileDeleteCoordinator;

namespace mig_callback_test {
struct RecordingStore {
  int write_profile_calls = 0;
  static RecordingStore* GetInstance() {
    static RecordingStore s;
    return &s;
  }
  template <class Cb>
  void WriteProfile(string, D, uintptr_t, Cb cb) {
    ++write_profile_calls;
    cb(true, 1u, string(), D());
  }
};

using ZanSharedStore = RecordingStore;

auto CaptureWriteProfileStep(string profile_id, uint64_t migration_token, D profile_patch) {
"""
    + take(
        SIDEBAR_SRC,
        "  auto write_profile_step = base::BindOnce(",
        "\n  if (!GlobalProfileMigrationGate().IsMigrationTokenActive(",
    )
    + r"""
  return write_profile_step;
}

struct ProfileAttributesEntry {
  string id;
  bool omitted = false;
  bool IsOmitted() const { return omitted; }
  base::FilePath GetPath() const { return base::FilePath(id); }
};
struct FakePM {
  std::vector<ProfileAttributesEntry*> entries;
  FakePM& GetProfileAttributesStorage() { return *this; }
  const std::vector<ProfileAttributesEntry*>& GetAllProfilesAttributes() const {
    return entries;
  }
};
struct LiveIdsResult {
  std::set<string> live_ids;
  string fallback_pid;
};
LiveIdsResult CollectLiveIds(FakePM* pm) {
  using ZanSharedStore = DiskStoreHarness;
"""
    + take(
        SIDEBAR_SRC,
        "  std::set<std::string> live_ids;",
        "  if (live_ids.empty()) {",
    )
    + r"""
  return {std::move(live_ids), std::move(fallback_pid)};
}
}  // namespace mig_callback_test
"""
    + r"""
struct TabPlacement {
  string space_id;
  string folder_id;
};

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

      // 10e. Unsearchable parent `Zan/` dir MUST ALSO fail reconcile (PR #55 Astra R1 P2).
      Expect(WriteJsonAtomicallyOnIo(ghost_path, "{\"favorites\":[]}"),
             "re-seed Ghost.json for unsearchable parent Zan/ test");
      std::filesystem::permissions(perm_root,
                                   std::filesystem::perms::none, ec);
      DiskStoreHarness h_parent;
      h_parent.io_global_status_ = DiskStoreHarness::FileStatus::kNotFound;
      auto parent_fail = h_parent.ReconcileOrphanedProfilesOnIo(
          base::FilePath(perm_root), {"Default"}, "Default");
      std::filesystem::permissions(perm_root,
                                   std::filesystem::perms::owner_all, ec);
      Expect(!parent_fail.ok && parent_fail.error == "profiles_dir_scan_failed",
             "unsearchable parent Zan/ dir fails reconcile so retry stays armed");
      Expect(base::PathExists(ghost_path),
             "Ghost.json untouched while parent Zan/ was unsearchable");
      auto parent_retry = h_parent.ReconcileOrphanedProfilesOnIo(
          base::FilePath(perm_root), {"Default"}, "Default");
      Expect(parent_retry.ok && !base::PathExists(ghost_path),
             "retry deletes Ghost.json once parent Zan/ permissions recover");
    }
#endif

    // 10f. Existing EMPTY `profiles/` dir + orphan Space/ATC in global.json
    //      MUST succeed and prune global.json (PR #55 Astra R1 Windows P2).
    {
      auto empty_root = tmp / "empty_profiles_dir";
      std::filesystem::create_directories(empty_root / "profiles", ec);
      base::FilePath eg_path(empty_root / "global.json");
      D eg{
          {"spaces",
           L{D{{"id", "work"}, {"profileId", "Default"}},
             D{{"id", "Ghost::work"}, {"profileId", "Ghost"}}}},
          {"atcRules",
           L{D{{"id", "r1"}, {"targetProfileId", "Ghost"}, {"targetSpaceId", "Ghost::work"}}}},
      };
      Expect(WriteJsonAtomicallyOnIo(eg_path, *base::WriteJson(eg)),
             "seed global.json beside empty profiles/");
      DiskStoreHarness h_empty;
      h_empty.io_global_ = eg.Clone();
      auto empty_res = h_empty.ReconcileOrphanedProfilesOnIo(
          base::FilePath(empty_root), {"Default"}, "Default");
      Expect(empty_res.ok && empty_res.global_updated,
             "empty existing profiles/ dir still cleans orphan global.json refs");
      Expect(ReadFileText(eg_path).find("Ghost") == string::npos,
             "orphan Ghost space and ATC rule pruned beside empty profiles/");
    }

    std::filesystem::remove_all(tmp, ec);
  }

  // 11. Broadcast deleteProfile: locks kDeleting ONLY when Chromium Profile
  //     deletion is active/committed; resets gate when legacy deleteProfileState
  //     only cleared Zan state for a still-live Profile (PR #55 Astra R1 P2).
  {
    DeleteRestoreSidebar sb;
    GlobalProfileMigrationGate().OnStoreRead("Profile 1", "ok", "ok");
    Expect(GlobalProfileMigrationGate().IsWritable("Profile 1"),
           "Profile 1 writable before delete broadcast");

    // 11a. Active Chromium Profile deletion -> kDeleting.
    auto d = GlobalProfileDeleteCoordinator().TryBeginDelete(
        "Profile 1", {"Default", "Profile 1"}, {"Default"});
    Expect(d.allowed, "begin real delete for Profile 1");
    D payload{{"scope", "deleteProfile"}, {"profileId", "Profile 1"}};
    sb.ApplyDeleteBroadcast(payload);
    Expect(!GlobalProfileMigrationGate().IsWritable("Profile 1"),
           "deleteProfile broadcast locks deleting Profile 1 in kDeleting");
    Expect(GlobalProfileMigrationGate().OnStoreRead("Profile 1", "ok", "not_found") ==
               zan::StoreReadAction::kNone,
           "post-broadcast not_found read NEVER starts legacy migration");
    GlobalProfileDeleteCoordinator().FinishDelete("Profile 1");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");

    // 11b. Legacy deleteProfileState on still-live Profile -> ResetProfile (NOT stuck kDeleting!).
    GlobalProfileMigrationGate().OnStoreRead("Profile 1", "ok", "ok");
    Expect(GlobalProfileMigrationGate().IsWritable("Profile 1"),
           "live Profile 1 writable before deleteProfileState");
    sb.ApplyDeleteBroadcast(payload);
    Expect(GlobalProfileMigrationGate().state("Profile 1") ==
               zan::ProfileMigrationState::kUnchecked,
           "legacy deleteProfileState resets gate instead of permanently locking live Profile");
    Expect(GlobalProfileMigrationGate().OnStoreRead("Profile 1", "ok", "not_found") ==
               zan::StoreReadAction::kStartLegacyMigration,
           "live Profile 1 can re-enter healthy lifecycle after deleteProfileState");
    GlobalProfileMigrationGate().OnNoLegacyData("Profile 1");
    Expect(GlobalProfileMigrationGate().IsWritable("Profile 1"),
           "live Profile 1 becomes writable again after deleteProfileState");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
  }

  // 12. Production ZanWindowGroup deleting-host/target member-attachment lock
  //     & HasActiveMembersForHostProfile guard (ingests PR #54 Astra R1 P1 #1
  //     and R2 P1 #1 against REAL zan_window_group.cc & GlobalProfileDeleteCoordinator).
  {
    using namespace del_test;
    del_test::Profile prof_a{"A"};
    del_test::Profile prof_b{"B"};
    del_test::BrowserWindowInterface host_a;
    host_a.prof = &prof_a;

    auto group_a = std::make_shared<ZanWindowGroup>();
    group_a->host_ = &host_a;
    group_a->active_profile_ = &prof_a;
    auto* mgr = ZanWindowGroupManager::GetInstance();
    mgr->groups_.clear();
    mgr->groups_[&host_a] = group_a;

    // 12a. Host A passes active-member check (0 members) and begins deletion.
    //      While A is deleting, late/async ShowProfile(B) & EnsureMember(B)
    //      MUST be rejected so DestroyAllMembers() NEVER closes a fresh B tab!
    g_created_member_count = 0;
    Expect(!mgr->HasActiveMembersForHostProfile(&prof_a),
           "empty host A has no active members before delete");
    auto da = GlobalProfileDeleteCoordinator().TryBeginDelete(
        "A", {"A", "B"}, {"A", "B"});
    Expect(da.allowed, "delete A allowed while B survives");
    Expect(!group_a->ShowProfile(&prof_b, GURL("about:blank")),
           "ShowProfile(B) rejected while host A is in-flight deleting");
    Expect(group_a->EnsureMember(&prof_b, GURL("about:blank")) == nullptr,
           "EnsureMember(B) rejected while host A is in-flight deleting");
    Expect(g_created_member_count == 0,
           "no member Browser created while host A is deleting");
    group_a->DestroyAllMembers();
    Expect(g_created_member_browser.widget.close_calls == 0,
           "DestroyAllMembers closes 0 B windows when late attach was blocked");

    // 12b. Once A's deletion is cancelled, switching host A -> member B succeeds!
    GlobalProfileDeleteCoordinator().FinishDelete("A");
    Expect(group_a->ShowProfile(&prof_b, GURL("about:blank")),
           "ShowProfile(B) succeeds after A deletion is cancelled");
    Expect(g_created_member_count == 1 && g_created_member_browser.model.count() == 1,
           "member B created with 1 live tab after A cancel");

    // 12c. Concurrent delete: B starts deleting (still cancellable via beforeunload)
    //      while hosted inside A -> HasActiveMembersForHostProfile(&A) MUST STILL
    //      block A from deleting!
    auto db = GlobalProfileDeleteCoordinator().TryBeginDelete(
        "B", {"A", "B", "Default"}, {"A", "Default"});
    Expect(db.allowed, "concurrent delete B allowed while Default survives");
    Expect(mgr->HasActiveMembersForHostProfile(&prof_a),
           "HasActiveMembersForHostProfile STILL blocks host A while member B is deleting");

    // 12d. A deleting target Profile B cannot attach to another surviving host either.
    del_test::Profile prof_def{"Default"};
    del_test::BrowserWindowInterface host_def;
    host_def.prof = &prof_def;
    ZanWindowGroup group_def;
    group_def.host_ = &host_def;
    group_def.active_profile_ = &prof_def;
    Expect(!group_def.ShowProfile(&prof_b, GURL("about:blank")),
           "ShowProfile(B) on another host rejected while B is deleting");

    GlobalProfileDeleteCoordinator().FinishDelete("B");
    Expect(mgr->HasActiveMembersForHostProfile(&prof_a),
           "HasActiveMembersForHostProfile still blocks host A after B cancels");
    g_created_member_browser.model.tabs.clear();
    Expect(!mgr->HasActiveMembersForHostProfile(&prof_a),
           "HasActiveMembersForHostProfile returns false once B has 0 tabs");

    // 12e. Incognito/OTR host of A cannot attach regular member B, AND
    //      production GetGroupsForHostProfile/HasActiveMembersForHostProfile
    //      matches by GetOriginalProfile() defensively (PR #55 Astra R1 P1 #2).
    del_test::Profile otr_a{"A", &prof_a, /*is_otr=*/true};
    del_test::BrowserWindowInterface incog_host;
    incog_host.prof = &otr_a;
    auto incog_group = std::make_shared<ZanWindowGroup>();
    incog_group->host_ = &incog_host;
    incog_group->active_profile_ = &otr_a;
    mgr->groups_.clear();
    mgr->groups_[&incog_host] = incog_group;
    Expect(!incog_group->ShowProfile(&prof_b, GURL("about:blank")),
           "OTR host refuses attaching regular member B");
    Expect(incog_group->EnsureMember(&prof_b, GURL("about:blank")) == nullptr,
           "OTR host EnsureMember returns nullptr");
    // Even if a member existed on an OTR host, GetGroupsForHostProfile(&prof_a)
    // still finds it via GetOriginalProfile().
    del_test::BrowserWindowInterface fake_m;
    fake_m.prof = &prof_b;
    content::WebContents live_t{99};
    fake_m.model.tabs = {&live_t};
    incog_group->members_.emplace(&prof_b, MemberHandle(&fake_m));
    Expect(mgr->GetGroupsForHostProfile(&prof_a).size() == 1u,
           "REAL GetGroupsForHostProfile matches OTR host by GetOriginalProfile");
    Expect(mgr->HasActiveMembersForHostProfile(&prof_a),
           "HasActiveMembersForHostProfile detects member on OTR host of A");

    mgr->groups_.clear();
  }

  // 13. Production late legacy-migration WriteProfile continuation MUST bail
  //     out without submitting WriteProfile once MarkDeleting invalidates the
  //     migration token (PR #55 Astra R1 P1 #1).
  {
    using namespace mig_callback_test;
    auto& gate = GlobalProfileMigrationGate();
    gate.ResetProfile("Late");
    Expect(gate.OnStoreRead("Late", "ok", "not_found") ==
               zan::StoreReadAction::kStartLegacyMigration,
           "start migration #1 for Late");
    const uint64_t tok1 = gate.ActiveMigrationToken("Late");
    RecordingStore::GetInstance()->write_profile_calls = 0;
    auto pending = CaptureWriteProfileStep("Late", tok1, D{});
    gate.MarkDeleting("Late");
    pending(true, 1u, string(), D());
    Expect(!gate.IsWritable("Late"), "Late remains non-writable after stale callback");
    Expect(RecordingStore::GetInstance()->write_profile_calls == 0,
           "stale WriteGlobal continuation NEVER submits WriteProfile after MarkDeleting");

    // Even if deletion is cancelled and migration #2 starts, stale tok1 MUST NOT write!
    gate.CancelDeletion("Late");
    Expect(gate.OnStoreRead("Late", "ok", "not_found") ==
               zan::StoreReadAction::kStartLegacyMigration,
           "start migration #2 for Late");
    auto stale_again = CaptureWriteProfileStep("Late", tok1, D{});
    stale_again(true, 2u, string(), D());
    Expect(RecordingStore::GetInstance()->write_profile_calls == 0,
           "stale tok1 NEVER submits WriteProfile even during migration #2");
  }

  // 14. Production MaybeReconcileOrphanedProfiles ID collector MUST retain
  //     omitted-but-registered Chromium Profiles while preferring visible
  //     Profiles for fallback_pid (PR #55 Astra R1 P1 #3).
  {
    using namespace mig_callback_test;
    ProfileAttributesEntry vis_def{"Default", false};
    ProfileAttributesEntry omitted_p1{"Profile 1", true};
    FakePM pm{{&omitted_p1, &vis_def}};
    auto collected = CollectLiveIds(&pm);
    Expect(collected.live_ids.size() == 2u &&
               collected.live_ids.contains("Default") &&
               collected.live_ids.contains("Profile 1"),
           "omitted registered Profile 1 is retained in live_ids");
    Expect(collected.fallback_pid == "Default",
           "visible Default chosen as fallback_pid over omitted Profile 1");

    auto tmp = std::filesystem::temp_directory_path() / "zan_omitted_keep";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "profiles", ec);
    base::FilePath p1_state(tmp / "profiles" / "Profile 1.json");
    Expect(WriteJsonAtomicallyOnIo(p1_state, "{\"favorites\":[]}"),
           "seed omitted Profile 1 state");
    DiskStoreHarness h;
    h.io_global_status_ = DiskStoreHarness::FileStatus::kNotFound;
    auto rec = h.ReconcileOrphanedProfilesOnIo(
        base::FilePath(tmp), collected.live_ids, collected.fallback_pid);
    Expect(rec.ok && base::PathExists(p1_state),
           "startup reconcile preserves omitted-but-registered Profile 1 state");
    std::filesystem::remove_all(tmp, ec);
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
