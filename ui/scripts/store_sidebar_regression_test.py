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
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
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
  std::optional<bool> FindBool(const string& s) const {
    auto v = Find(s);
    if (!v || !v->scalar) return std::nullopt;
    if (v->str == "true") return true;
    if (v->str == "false") return false;
    return std::nullopt;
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
}  // namespace base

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
  string active_space_id_;
  string cached_favorites_profile_id_;
  string cached_favorites_;
  string cached_folders_;
  string cached_archived_tabs_;
  string cached_tab_meta_by_url_;
  string restoring_archive_ids_;
  struct Tracker {
    int cancels = 0;
    void TryCancelAll() { ++cancels; }
  } favicon_task_tracker_;
  string requested_favicon_hosts_;
  base::flat_map<string, base::flat_map<int, std::pair<string, string>>>
      tab_placements_by_profile_;

  struct MockOmniboxSession {
    int reset_count = 0;
    void Reset() { ++reset_count; }
  };
  std::unique_ptr<MockOmniboxSession> omnibox_session_ =
      std::make_unique<MockOmniboxSession>();
  string cached_omnibox_profile_id_;
  int cached_omnibox_seq_ = 0;
  string cached_omnibox_query_;
  std::vector<int> cached_omnibox_matches_;

  string GetActiveProfileId() { return active; }
  int* GetActiveBrowser() { return nullptr; }
  static string WindowSpace(int*) { return {}; }
  void ImportSessionPlacements() {}
  void RebindActiveTabStripObserver() {}
  void ReconcileActiveSpaceId() {}
  void RefreshSharedStoreState() {}
  int extensions_sync_count = 0;
  void SyncAllOpenTabFavicons() {}
  void SyncExtensionsBridge() { ++extensions_sync_count; }
  void PushSnapshot() {}
  void BindTopToolbarPreference(Profile*) {}
  void OnActiveProfileChanged(BrowserWindowInterface*, Profile*);
};
"""
    + take(SIDEBAR_SRC, "void ZanInvarSidebar::OnActiveProfileChanged(", "bool ZanInvarSidebar::Init()")
    + "\nbool RunDeleteSpaceProfileRehome(D& prof_candidate, const string& space_id, const string& fallback_space_id) {\n"
    + take(STORE_SRC, "      bool prof_changed = false;", "      if (prof_changed)")
    + "  return prof_changed;\n}\n"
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

  void SaveSessionTab(int) {}
  void ApplyRestoreWithSpace(const string& archived_space_id) {
    constexpr int created_wc = 42;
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

struct SidebarRpcDispatchProbe {
  struct MockExtBridge {
    int calls = 0;
    string last_id;
    bool last_pinned = false;
    bool SetPinned(const string& id, bool pinned) {
      ++calls;
      last_id = id;
      last_pinned = pinned;
      return true;
    }
  };
  std::unique_ptr<MockExtBridge> extensions_bridge_;
  int sync_calls = 0;
  int refresh_calls = 0;
  int reply_count = 0;
  bool last_ok = false;
  string cached_update_status_ = "ready";

  void SyncExtensionsBridge() {
    ++sync_calls;
    extensions_bridge_ = std::make_unique<MockExtBridge>();
  }
  void RefreshUpdateStatusAsync() { ++refresh_calls; }
  D UpdateStatusToDict(const string& s) { return D{{"state", s}}; }
  void Reply(int, uint64_t, bool ok, base::Value) {
    ++reply_count;
    last_ok = ok;
  }

  void Dispatch(const string& method, const D& params,
                int reply_surface_id, uint64_t req_id) {
"""
    + take(
        SIDEBAR_SRC,
        '  if (method == "setExtensionPinned") {',
        '  if (method == "checkForUpdates") {',
    )
    + r"""
    Reply(reply_surface_id, req_id, false, base::Value("unknown_method"));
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
    sb.cached_omnibox_profile_id_ = "Default";
    sb.cached_omnibox_seq_ = 7;
    sb.cached_omnibox_query_ = "sec";
    sb.cached_omnibox_matches_ = {1, 2};
    sb.tab_placements_by_profile_["Default"][42] = {"life", "reading"};
    sb.active = "Profile 1";
    sb.OnActiveProfileChanged(nullptr, nullptr);
    Expect(sb.omnibox_session_->reset_count == 1 &&
               sb.extensions_sync_count == 1 &&
               sb.cached_omnibox_profile_id_.empty() &&
               sb.cached_omnibox_seq_ == 0 &&
               sb.cached_omnibox_query_.empty() &&
               sb.cached_omnibox_matches_.empty(),
           "profile switch resets omnibox session and cached matches");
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

  // 8. Production setExtensionPinned / getUpdateStatus RPC dispatch boundaries:
  //    setExtensionPinned must close and return cleanly before getUpdateStatus.
  {
    SidebarRpcDispatchProbe rpc;
    rpc.Dispatch("setExtensionPinned", D{{"id", "ext-1"}, {"pinned", true}}, 1, 10);
    Expect(rpc.sync_calls == 1 && rpc.extensions_bridge_ &&
               rpc.extensions_bridge_->calls == 1 &&
               rpc.extensions_bridge_->last_id == "ext-1" &&
               rpc.extensions_bridge_->last_pinned,
           "setExtensionPinned dispatches to extensions_bridge_->SetPinned");
    Expect(rpc.refresh_calls == 0 && rpc.reply_count == 1 && rpc.last_ok,
           "setExtensionPinned returns without falling into getUpdateStatus");
    rpc.Dispatch("getUpdateStatus", D{}, 1, 11);
    Expect(rpc.refresh_calls == 1 && rpc.reply_count == 2 && rpc.last_ok,
           "getUpdateStatus dispatches independently at top level");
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
            str(src),
            "-o",
            str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
