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
// Production-extracted tab evacuation + handoff harness for PR #53 P1 #2.
namespace ev_test {
namespace gfx { struct Rect { bool IsEmpty() const { return true; } }; }
namespace tabs { struct TabModel { string title; bool pinned = false; }; }
using GURL = string;
struct Profile { string id; };
struct TabStripModel {
  std::vector<std::unique_ptr<tabs::TabModel>> tabs;
  int active = -1;
  bool empty() const { return tabs.empty(); }
  int count() const { return static_cast<int>(tabs.size()); }
  int active_index() const { return active; }
  bool IsTabPinned(int i) const { return i >= 0 && i < count() && tabs[i]->pinned; }
  std::unique_ptr<tabs::TabModel> DetachTabAtForInsertion(int idx) {
    auto t = std::move(tabs[idx]);
    tabs.erase(tabs.begin() + idx);
    if (tabs.empty()) active = -1;
    else if (active >= count()) active = count() - 1;
    return t;
  }
  void AppendTab(std::unique_ptr<tabs::TabModel> tab, bool foreground) {
    tabs.push_back(std::move(tab));
    if (foreground || active < 0) active = count() - 1;
  }
  void SetTabPinned(int idx, bool pinned) {
    if (idx >= 0 && idx < count()) tabs[idx]->pinned = pinned;
  }
};
struct BrowserWindowInterface {
  enum class CreationStatus { kOk, kFail };
  static constexpr int TYPE_NORMAL = 1;
  Profile* prof = nullptr;
  bool is_member = false;
  bool shown = false;
  bool closed = false;
  TabStripModel model;
  Profile* GetProfile() const { return prof; }
  int GetType() const { return TYPE_NORMAL; }
  TabStripModel* GetTabStripModel() { return &model; }
};
struct BrowserWindowCreateParams {
  Profile* prof;
  gfx::Rect initial_bounds;
  BrowserWindowCreateParams(Profile* p, bool) : prof(p) {}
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
struct GlobalBrowserCollection {
  std::vector<BrowserWindowInterface*> browsers;
  static GlobalBrowserCollection* GetInstance() {
    static GlobalBrowserCollection inst;
    return &inst;
  }
  template <class Fn>
  void ForEach(Fn fn, BrowserCollection::Order) {
    for (auto* b : browsers) {
      if (!fn(b)) break;
    }
  }
};
inline bool IsMemberBrowser(BrowserWindowInterface* b) { return b && b->is_member; }
inline string ProfileIdFor(Profile* p) { return p ? p->id : string(); }
inline zan::ProfileDeleteCoordinator g_del_coord;
inline zan::ProfileDeleteCoordinator& GlobalProfileDeleteCoordinator() { return g_del_coord; }
inline bool g_create_window_ok = true;
inline std::vector<std::unique_ptr<BrowserWindowInterface>> g_created_windows;
inline BrowserWindowInterface::CreationStatus GetBrowserWindowCreationStatusForProfile(Profile&) {
  return BrowserWindowInterface::CreationStatus::kOk;
}
inline BrowserWindowInterface* CreateBrowserWindow(BrowserWindowCreateParams params) {
  if (!g_create_window_ok) return nullptr;
  auto b = std::make_unique<BrowserWindowInterface>();
  b->prof = params.prof;
  BrowserWindowInterface* raw = b.get();
  g_created_windows.push_back(std::move(b));
  return raw;
}
namespace chrome {
inline void AddTabAt(BrowserWindowInterface* b, const GURL& url, int, bool fg) {
  auto t = std::make_unique<tabs::TabModel>();
  t->title = url;
  b->model.AppendTab(std::move(t), fg);
}
}  // namespace chrome
namespace views {
struct Widget {
  BrowserWindowInterface* b;
  void Show() { b->shown = true; }
  void Close() { b->closed = true; }
};
}  // namespace views
struct BrowserView {
  views::Widget w;
  static BrowserView* GetBrowserViewForBrowser(BrowserWindowInterface* b) {
    static std::map<BrowserWindowInterface*, std::unique_ptr<BrowserView>> map;
    auto& slot = map[b];
    if (!slot) {
      slot = std::make_unique<BrowserView>();
      slot->w.b = b;
    }
    return slot.get();
  }
  views::Widget* GetWidget() { return &w; }
};
"""
    + take(
        SIDEBAR_SRC,
        "BrowserWindowInterface* FindExistingSurvivingHostForProfile(",
        "}  // namespace\n\nZanInvarSidebar::PendingArchive::PendingArchive()",
    )
    + "\n}  // namespace ev_test\n"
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

    // 10b. Real successful delete MUST remove profiles/Profile 1.json on disk
    //      and persist pruned global.json on disk.
    DiskStoreHarness h_ok;
    h_ok.io_global_ = initial_global.Clone();
    h_ok.io_profile_status_["Profile 1"] = DiskStoreHarness::FileStatus::kOk;
    auto ok_res = h_ok.RunDeleteProfileFullDisk(root, "Profile 1", "Default");
    Expect(ok_res.ok && ok_res.global_updated,
           "real-FS DeleteProfileOnIo succeeds");
    Expect(!base::PathExists(p1_path),
           "profiles/Profile 1.json actually deleted from disk");
    Expect(ReadFileText(global_path).find("Profile 1::work") == string::npos,
           "global.json on disk no longer contains deleted Profile 1 Space");
    Expect(h_ok.io_profile_status_["Profile 1"] ==
               DiskStoreHarness::FileStatus::kNotFound,
           "in-memory profile status updated to kNotFound");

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

  // 12. Production EvacuateAndEnsureSurvivingHost lossless tab preservation
  //     across handoff success, CreateBrowserWindow failure, and reuse-other-host
  //     (regression for PR #53 Astra R1 P1 #2).
  {
    using namespace ev_test;
    auto make_tab = [](const string& title, bool pinned) {
      auto t = std::make_unique<tabs::TabModel>();
      t->title = title;
      t->pinned = pinned;
      return t;
    };

    // 12a. Host A + member B (2 live tabs: draft [pinned], reference [active]),
    //      CreateBrowserWindow FAILS -> B keeps BOTH original live tabs untouched!
    ev_test::Profile pa{"A"}, pb{"B"}, pc{"C"};
    ev_test::BrowserWindowInterface host_a; host_a.prof = &pa;
    ev_test::BrowserWindowInterface member_b; member_b.prof = &pb; member_b.is_member = true;
    member_b.model.AppendTab(make_tab("draft", true), false);
    member_b.model.AppendTab(make_tab("reference", false), true);
    ZanWindowGroup group_a;
    group_a.host_b = &host_a;
    group_a.members.push_back({&pb, &member_b});
    ZanWindowGroupManager::GetInstance()->groups = {&group_a};
    GlobalBrowserCollection::GetInstance()->browsers = {&host_a, &member_b};
    g_created_windows.clear();

    g_create_window_ok = false;
    Expect(!EvacuateAndEnsureSurvivingHost(&pa, &pb, /*needs_host_handoff=*/true, {}),
           "handoff aborts cleanly when CreateBrowserWindow fails");
    Expect(member_b.model.count() == 2 &&
               member_b.model.tabs[0]->title == "draft" &&
               member_b.model.tabs[1]->title == "reference",
           "surviving Profile B retains ALL 2 live tabs on CreateBrowserWindow failure");

    // 12b. CreateBrowserWindow SUCCEEDS -> B's 2 live tabs move losslessly into
    //      next_host (pinned & active preserved, NO dummy newtab added)!
    g_create_window_ok = true;
    Expect(EvacuateAndEnsureSurvivingHost(&pa, &pb, /*needs_host_handoff=*/true, {}),
           "handoff succeeds when CreateBrowserWindow succeeds");
    Expect(member_b.model.empty(), "member_b drained cleanly after lossless move");
    Expect(g_created_windows.size() == 1u && g_created_windows[0]->shown,
           "replacement host window created and shown");
    auto& dst_b = g_created_windows[0]->model;
    Expect(dst_b.count() == 2 &&
               dst_b.tabs[0]->title == "draft" && dst_b.tabs[0]->pinned &&
               dst_b.tabs[1]->title == "reference" && dst_b.active == 1,
           "next_host preserves B's exact 2 live tabs, pinned flag, and active index");

    // 12c. Reuse-other-host (needs_host_handoff=false because Host C exists) while
    //      Host A STILL hosts member B (2 live tabs) -> B's 2 tabs evacuated cleanly!
    ev_test::BrowserWindowInterface host_c; host_c.prof = &pc;
    ev_test::BrowserWindowInterface member_b2; member_b2.prof = &pb; member_b2.is_member = true;
    member_b2.model.AppendTab(make_tab("unsaved-form", false), true);
    member_b2.model.AppendTab(make_tab("docs", false), false);
    group_a.members = {{&pb, &member_b2}};
    GlobalBrowserCollection::GetInstance()->browsers = {&host_a, &host_c, &member_b2};
    g_created_windows.clear();

    Expect(EvacuateAndEnsureSurvivingHost(&pa, nullptr, /*needs_host_handoff=*/false, {}),
           "evacuation succeeds even when needs_host_handoff is false");
    Expect(member_b2.model.empty(), "member_b2 drained cleanly");
    Expect(g_created_windows.size() == 1u &&
               g_created_windows[0]->prof == &pb &&
               g_created_windows[0]->model.count() == 2 &&
               g_created_windows[0]->model.tabs[0]->title == "unsaved-form" &&
               g_created_windows[0]->model.tabs[1]->title == "docs",
           "member B's 2 live tabs preserved in dedicated host B even when reusing host C");

    ZanWindowGroupManager::GetInstance()->groups.clear();
    GlobalBrowserCollection::GetInstance()->browsers.clear();
    g_created_windows.clear();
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
