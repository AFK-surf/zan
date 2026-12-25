#!/usr/bin/env python3
"""Production-branch C++20 regression tests for ZanSharedStore & ZanInvarSidebar.

Compiles and runs real production logic extracted from `zan_shared_store.cc` and
`zan_invar_sidebar.cc` together with `zan_profile_gate.cc` under -Wall -Wextra
-Werror (and ASan/UBSan on macOS/Linux) using lightweight in-memory stand-ins
for Chromium `base::Value` containers.
"""

import sys

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice as take

SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
STORE_SRC = (ZAN_DIR / "zan_shared_store.cc").read_text(encoding="utf-8")


HARNESS_CODE = (
    r"""
#include "chrome/browser/ui/zan/zan_onboarding_policy.h"
#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_sidebar_dismiss_policy.h"
""" + stubs.STD_INCLUDES + r"""#include <cmath>
#include <limits>

#define BUILDFLAG_INTERNAL_IS_WIN() (0)
#define BUILDFLAG(x) BUILDFLAG_INTERNAL_##x()

using std::string;
using zan::RemapLegacySpaceId;

""" + stubs.EXPECT + r"""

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
  Value(int n) : Value(static_cast<double>(n)) {}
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
  std::optional<double> FindDouble(const string& s) const {
    auto v = Find(s);
    if (!v || !v->numeric) return std::nullopt;
    return v->number;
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
  std::optional<Value> Extract(const string& s) {
    auto it = find(s);
    if (it == end()) {
      return std::nullopt;
    }
    Value out = std::move(it->second);
    erase(it);
    return out;
  }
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
constexpr size_t kMaxFavoritesPerProfile = 12;
constexpr size_t kMaxArchivedTabsPerProfile = 200;
"""
    + take(STORE_SRC, "base::ListValue UnionSpacesById(", "// Single authoritative collection")
    + take(SIDEBAR_SRC, "std::string EffectiveSpaceProfileId(", "base::DictValue MakeCollectionUpsertPatch(")
    + take(SIDEBAR_SRC, "base::DictValue MakeCollectionUpsertPatch(", "bool IsBlankOrInternalNewTab(")
    + r"""
struct Profile {};
constexpr int IDC_NEW_WINDOW = 34000;
constexpr int IDC_NEW_INCOGNITO_WINDOW = 34001;
struct BrowserWindowInterface {
  int disabled_command = 0;
};
namespace chrome {
bool IsCommandEnabled(BrowserWindowInterface* browser, int command) {
  return command != browser->disabled_command;
}
}  // namespace chrome

"""
    + take(SIDEBAR_SRC, "bool IsWindowCommandEnabled(", "int ResolveCommandId(")
    + r"""
struct ZanSpaceTipWidget { static bool IsAvailable() { return true; } };
D WindowCapabilities(BrowserWindowInterface* browser_,
                     BrowserWindowInterface* current,
                     zan::SidebarTransientDismissState transient_dismiss_ = {},
                     int app_menu_toggle_seq_ = 0,
                     int host_ui_action_seq_ = 0,
                     std::string host_ui_action_ = {}) {
  auto GetActiveBrowser = [current] { return current; };
  const struct {
    bool IsRailInPlaceHostCapEnabled() const { return false; }
    bool IsRightSideActive() const { return false; }
  }* shell_view_ = nullptr;
  D snap, caps;
"""
    + take(SIDEBAR_SRC, '  caps.Set("privateWindowV1"', '  snap.Set("windowId"')
    + r"""
  return snap;
}

struct TabStripModel {
  static constexpr int kNoTab = -1;
  int selected = 0;
  int active_index() const { return selected; }
};
struct WindowCommandProbe {
  BrowserWindowInterface* browser_;
  int dispatched = 0;
  int replies = 0;
  void Reply(int surface, uint64_t request, bool ok, const base::Value& value) {
    ++replies;
    Expect(surface == 3 && request == 7 && !ok && value.str == "command_disabled",
           "disabled command replies to its caller");
  }
  void Dispatch(BrowserWindowInterface* active_browser, TabStripModel* model,
                int cmd_id) {
    constexpr int reply_surface_id = 3, req_id = 7;
"""
    + take(SIDEBAR_SRC, '    if ((cmd_id == IDC_NEW_WINDOW', '    content::WebContents* active_wc')
    + r"""
    ++dispatched;
  }
};

void ResetPopupPointerPlatform(void* p) { ++*static_cast<int*>(p); }
struct ZanInvarSidebar {
  struct ShellView { void DismissActionToast() {} };
  ShellView* shell_view_ = nullptr;
  int pointer_resets = 0;
  void* NativePopupOpenerView(bool) { return &pointer_resets; }
  unsigned profile_revision_ = 0;
  BrowserWindowInterface* browser_ = nullptr;
  string active;
  string active_space_id_;
  string cached_favorites_profile_id_;
  bool folders_loaded_for_profile_ = false;
  string cached_favorites_;
  string cached_folders_;
  string cached_archived_tabs_;
  string cached_pins_;
  string cached_tab_meta_by_url_;
  string restoring_archive_ids_;
  struct MockFaviconFetcher {
    int reset_count = 0;
    void Reset() { ++reset_count; }
  };
  std::unique_ptr<MockFaviconFetcher> favicon_fetcher_ =
      std::make_unique<MockFaviconFetcher>();
  base::flat_map<string, base::flat_map<int, std::pair<string, string>>>
      tab_placements_by_profile_;

  struct MockArcImport {
    std::vector<Profile*> changes;
    void ProfileChanged(Profile* profile) { changes.push_back(profile); }
  };
  std::unique_ptr<MockArcImport> arc_import_ = std::make_unique<MockArcImport>();

  struct MockOmniboxSession {
    int reset_count = 0;
    void Reset() { ++reset_count; }
  };
  std::unique_ptr<MockOmniboxSession> omnibox_session_ =
      std::make_unique<MockOmniboxSession>();
  string cached_omnibox_profile_id_;
  uint64_t omnibox_session_generation_ = 1;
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
  int downloads_sync_count = 0;
  int boosts_sync_count = 0;
  void SyncAllOpenTabFavicons() {}
  void SyncExtensionsBridge() { ++extensions_sync_count; }
  void SyncDownloadObserver() { ++downloads_sync_count; }
  void SyncBoostManager() { ++boosts_sync_count; }
  void PushSnapshot() {}
  void BindTopToolbarPreference(Profile*) {}
  void CancelActiveTabDrag(bool) {}
  void NotifyOtherSidebarsWindowListChanged(Profile*, bool = true) {}
  void OnActiveProfileChanged(BrowserWindowInterface*, Profile*);
};
"""
    + take(SIDEBAR_SRC, "void ZanInvarSidebar::OnActiveProfileChanged(", "bool ZanInvarSidebar::Init()")
    # (what it keeps of it for RestoreSpace: store_io_test.py checks the round trip)
    + take(STORE_SRC, "bool TakeSpaceOutOfProfile(", "// What a TakeSpaceOutOfProfile took")
    + "\nbool RunDeleteSpaceProfileCleanup(D& prof_candidate, const string& space_id) {\n"
    + "  base::DictValue snapshot;\n  return TakeSpaceOutOfProfile(space_id, prof_candidate, &snapshot);\n}\n"
    + r"""
struct TabPlacement {
  string space_id = {};
  string folder_id = {};
  string essential_id = {};
};

struct DeleteRestoreSidebar {
  struct ShellView { void DismissActionToast() {} };
  ShellView* shell_view_ = nullptr;
  L cached_spaces_;
  string active_space_id_ = "lab";
  base::flat_map<string, base::flat_map<int, TabPlacement>>
      tab_placements_by_profile_;
  string last_closed_space_id_;
  string last_closed_fallback_id_;
  string last_closed_owner_pid_;
  void PushSnapshot() {}
  void OnSpaceLeftProfile(const D&, bool) {}
  void OnSpaceIntoFolder(const D&) {}
  void OnSpaceOutOfFolder(const D&, bool) {}
  string GetActiveProfileId() { return "Default"; }
  void CloseTabsForDeletedSpace(const string& deleted_space_id,
                                const string& fallback_space_id,
                                const string& owner_profile_id,
                                const string& /*prev_active_space_id*/) {
    last_closed_space_id_ = deleted_space_id;
    last_closed_fallback_id_ = fallback_space_id;
    last_closed_owner_pid_ = owner_profile_id;
    for (auto& [pid_key, pmap] : tab_placements_by_profile_) {
      if (!owner_profile_id.empty() && pid_key != owner_profile_id) continue;
      for (auto it = pmap.begin(); it != pmap.end();) {
        if (it->second.space_id == deleted_space_id) {
          if (!it->second.essential_id.empty()) {
            it->second.space_id = fallback_space_id;
            it->second.folder_id.clear();
            ++it;
          } else {
            it = pmap.erase(it);
          }
        } else {
          ++it;
        }
      }
    }
  }

  void ApplyDeleteBroadcast(const D& payload) {
    const uintptr_t origin_id = 0;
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

"""
    + take(
        SIDEBAR_SRC,
        "std::optional<uint32_t> ParseDownloadIdParam(",
        "void OnDeleteProfileSurvivorLoaded(",
    )
    + r"""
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
  struct MockDownloadObserver {
    int calls = 0;
    string last_method;
    uint32_t last_id = 0;
    bool PerformAction(const string& m, uint32_t id) {
      ++calls; last_method = m; last_id = id; return true;
    }
  };
  std::unique_ptr<MockExtBridge> extensions_bridge_;
  std::unique_ptr<MockDownloadObserver> download_observer_;
  int sync_calls = 0;
  int download_sync_calls = 0;
  int refresh_calls = 0;
  int reply_count = 0;
  bool last_ok = false;
  string cached_update_status_ = "ready";

  void SyncExtensionsBridge() {
    ++sync_calls;
    extensions_bridge_ = std::make_unique<MockExtBridge>();
  }
  void SyncDownloadObserver() {
    ++download_sync_calls;
    download_observer_ = std::make_unique<MockDownloadObserver>();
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
  {
    BrowserWindowInterface host, member;
    TabStripModel model;
    D absent = WindowCapabilities(nullptr, &member);
    Expect(!absent.Find("sidebarDismissSeq"), "no dismissal on initial snapshot");
    zan::SidebarTransientDismissState dismiss;
    dismiss.SetTransientOpen(true);
    dismiss.TriggerDismiss();
    D updated = WindowCapabilities(&host, &member, dismiss);
    Expect(updated.Find("sidebarDismissSeq") && updated.Find("sidebarDismissSeq")->number == 1,
           "dismissal sequence reaches the snapshot");
    // The macOS menu bar's ask for a sidebar panel: none until asked, then counted with what it asks.
    Expect(!absent.Find("hostUiActionSeq") && !absent.Find("hostUiAction"), "no panel asked on initial snapshot");
    D asked = WindowCapabilities(&host, &member, {}, 0, 3, "library:archive");
    Expect(asked.Find("hostUiActionSeq") && asked.Find("hostUiActionSeq")->number == 3 &&
               asked.FindString("hostUiAction") && *asked.FindString("hostUiAction") == "library:archive",
           "the menu bar's ask reaches the snapshot");
    Expect(absent.FindBool("canOpenWindow") == false &&
               absent.FindBool("canOpenIncognito") == false,
           "absent browser cannot open either window");
    for (int id : {IDC_NEW_WINDOW, IDC_NEW_INCOGNITO_WINDOW}) {
      host.disabled_command = id;
      D snap = WindowCapabilities(&host, &member);
      const D* caps = snap.FindDict("hostCaps");
      Expect(caps && caps->FindBool("sidebarTransientDismissV1") == true &&
                 caps->FindBool("privateWindowV1") == true &&
                 snap.FindBool("canOpenWindow") == (id != IDC_NEW_WINDOW) &&
                 snap.FindBool("canOpenIncognito") == (id != IDC_NEW_INCOGNITO_WINDOW),
             "host advertises support independently of each command's policy");
      WindowCommandProbe probe{&host};
      probe.Dispatch(&member, &model, id);
      host.disabled_command = 0;
      member.disabled_command = id;
      D restricted = WindowCapabilities(&host, &member);
      Expect(restricted.FindBool("canOpenWindow") == (id != IDC_NEW_WINDOW) &&
                 restricted.FindBool("canOpenIncognito") == (id != IDC_NEW_INCOGNITO_WINDOW),
             "a stricter active Space disables only its restricted command");
      for (auto* current : {&host, static_cast<BrowserWindowInterface*>(nullptr)}) {
        D regular = WindowCapabilities(&host, current);
        Expect(regular.FindBool("canOpenWindow") == true &&
                   regular.FindBool("canOpenIncognito") == true,
               "switching back to the host clears member restrictions");
      }
      probe.Dispatch(&member, &model, id);
      member.disabled_command = 0;
      probe.Dispatch(nullptr, &model, id);
      probe.Dispatch(&host, nullptr, id);
      probe.browser_ = nullptr;
      probe.Dispatch(&host, &model, id);
      probe.browser_ = &host;
      model.selected = TabStripModel::kNoTab;
      probe.Dispatch(&host, &model, id);
      Expect(probe.replies == 6 && probe.dispatched == 0,
             "disabled policies, missing browsers, strip or selection block dispatch");
      model.selected = 0;
      probe.Dispatch(&host, &model, id);
      probe.Dispatch(&member, &model, id);
      Expect(probe.replies == 6 && probe.dispatched == 2,
             "enabled commands reach Chromium on host and member");
    }
  }

  // 1. Corrupt global.json + healthy profile.json MUST remain non-writable.
  {
    zan::ProfileMigrationGate gate;
    gate.OnStoreRead("Default", "error", "ok");
    Expect(!gate.IsWritable("Default"),
           "corrupt global + healthy profile blocks writes");
  }

  // 3. Same-window A -> B -> A Profile roundtrip keeps still-open tab placements.
  {
    Profile a, b;
    ZanInvarSidebar sb;
    sb.active = sb.cached_favorites_profile_id_ = "Default";
    sb.cached_omnibox_profile_id_ = "Default";
    sb.cached_omnibox_seq_ = 7;
    sb.cached_omnibox_query_ = "sec";
    sb.cached_omnibox_matches_ = {1, 2};
    sb.tab_placements_by_profile_["Default"][42] = {"life", "reading"};
    sb.active = "Profile 1";
    sb.OnActiveProfileChanged(nullptr, &b);
    Expect(sb.favicon_fetcher_->reset_count == 1 &&
               sb.omnibox_session_->reset_count == 1 &&
               sb.omnibox_session_generation_ == 2u &&
               sb.extensions_sync_count == 1 &&
               sb.downloads_sync_count == 1 &&
               sb.boosts_sync_count == 1 &&
               sb.cached_omnibox_profile_id_.empty() &&
               sb.cached_omnibox_seq_ == 0 &&
               sb.cached_omnibox_query_.empty() &&
               sb.cached_omnibox_matches_.empty(),
           "profile switch resets omnibox session and cached matches");
    sb.cached_favorites_profile_id_ = "Profile 1";
    sb.active = "Default";
    sb.OnActiveProfileChanged(nullptr, &a);
    Expect(sb.arc_import_->changes == std::vector<Profile*>{&b, &a},
           "Arc import receives each active Profile once, in switch order");
    Expect(sb.pointer_resets == 2 && sb.profile_revision_ == 2 &&
               sb.omnibox_session_generation_ == 3u &&
               sb.tab_placements_by_profile_["Default"].contains(42) &&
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

  // 4b. renameFolder patches only `name`, preserving spaceId/parentId/collapsed
  //     and never resurrecting a deleted folder.
  {
    D state, eff;
    auto apply = [&](D patch) {
      return ApplyCollectionOps(state, *patch.FindDict("__ops"), eff);
    };
    state.Set("folders", L{D{{"id", "f"}, {"name", "Old"}, {"spaceId", "sp1"},
                             {"parentId", "p0"}, {"collapsed", true}}});
    D rename_patch = MakeCollectionFieldPatch("folders", "f", "name", std::string("New Name"));
    Expect(apply(rename_patch).empty(), "rename patch on existing folder succeeds");
    const auto& fl = *state.FindList("folders")->at(0).dict;
    Expect(*fl.FindString("name") == "New Name" &&
               *fl.FindString("spaceId") == "sp1" &&
               *fl.FindString("parentId") == "p0" &&
               fl.FindBool("collapsed").value_or(false),
           "rename patch updates only name and preserves spaceId/parentId/collapsed");
    Expect(apply(MakeCollectionRemovePatch("folders", "f")).empty(),
           "folder delete before stale rename succeeds");
    Expect(apply(rename_patch) == "folder_not_found",
           "stale rename after delete fails with folder_not_found");
    Expect(state.FindList("folders")->empty(),
           "deleted folder is never resurrected by rename");
  }

  // Space edits must still match the owner on the FIFO runner, even if the
  // window saw the old owner before a concurrent Profile deletion.
  {
    D state, eff;
    const D patch = MakeCollectionItemPatch(
        "spaces", "work", D{{"name", "Edited"}, {"icon", ""}}, "Default");
    auto apply = [&] { return ApplyCollectionOps(state, *patch.FindDict("__ops"), eff); };
    Expect(apply() == "space_not_found" && !state.Find("spaces"),
           "stale edit cannot resurrect a deleted Space");
    D space{{"id", "work"}, {"name", "Work"}, {"icon", "icon:heart"},
            {"profileId", "Profile 1"}, {"theme", D{{"mode", "dark"}}},
            {"accentColor", "#ABCDEF"}};
    state.Set("spaces", L{space});
    Expect(apply() == "space_not_found" && eff.empty() &&
               *state.FindList("spaces")->front().dict->FindString("name") == "Work",
           "same id rebound to another Profile rejects stale edits");
    space.Remove("profileId");
    state.Set("spaces", L{space});
    Expect(apply().empty(), "legacy Spaces belong to Default");
    const auto& edited = *state.FindList("spaces")->front().dict;
    Expect(*edited.FindString("name") == "Edited" && edited.FindString("icon")->empty() &&
               *edited.FindDict("theme")->FindString("mode") == "dark" &&
               *edited.FindString("accentColor") == "#ABCDEF" &&
               !edited.Find("profileId") && !edited.Find("expectedProfileId"),
           "name and icon share one patch and preserve the latest theme");
  }

  // A new order of a Profile's Spaces: the Spaces named take that order among
  // the places they hold; a Space this window never saw keeps its place, a
  // Space deleted meanwhile is not brought back, another Profile's Space
  // refuses the whole order.
  {
    D state, eff;
    auto ids = [&] {
      string out;
      for (const auto& v : *state.FindList("spaces")) out += *v.dict->FindString("id") + ",";
      return out;
    };
    auto order = [&](L wanted, const string& pid) {
      const D patch = MakeCollectionOrderPatch("spaces", std::move(wanted), pid);
      return ApplyCollectionOps(state, *patch.FindDict("__ops"), eff);
    };
    state.Set("spaces", L{D{{"id", "a"}}, D{{"id", "x"}, {"profileId", "Profile 1"}},
                          D{{"id", "b"}, {"name", "B"}}, D{{"id", "c"}}, D{{"id", "new"}}});
    Expect(order(L{"c", "a", "b"}, "Default").empty() && ids() == "c,x,a,b,new,",
           "the named Spaces reorder among their own places; others keep theirs");
    Expect(*state.FindList("spaces")->at(3).dict->FindString("name") == "B" &&
               eff.FindList("spaces") && eff.FindList("spaces")->size() == 5u,
           "items move whole and the applied list is reported");
    Expect(order(L{"b", "gone", "b", "c"}, "Default").empty() && ids() == "b,x,a,c,new,",
           "a deleted Space is passed over, a repeat counts once");
    Expect(order(L{"x", "a"}, "Default") == "space_not_found" && ids() == "b,x,a,c,new,",
           "another Profile's Space refuses the order, nothing moved");
    Expect(order(L{"x"}, "Profile 1").empty() && ids() == "b,x,a,c,new,",
           "its own Profile may name it");
    Expect(order(L{"a", "b"}, "") == "space_not_found", "no expected Profile, no order");
  }

  // 5. Two concurrent windows racing for the 12th favorite slot: 13th fails
  //    atomically with favorites_full instead of silently truncating.
  {
    D state, eff;
    auto apply = [&](D patch) {
      return ApplyCollectionOps(state, *patch.FindDict("__ops"), eff);
    };
    for (int i = 0; i < 13; ++i) {
      string err = apply(
          MakeCollectionUpsertPatch("favorites", D{{"id", std::to_string(i)}}));
      Expect(i < 12 ? err.empty() : err == "favorites_full",
             "12th favorite succeeds, 13th returns favorites_full");
    }
    Expect(state.FindList("favorites")->size() == 12u,
           "favorites remains capped at 12");
  }

  // 6. DeleteSpace removes folders (including nested subfolders), tabMetaByUrl
  //    entries, and archivedTabs belonging to the deleted Space, while keeping
  //    other Spaces' items and global Favorites untouched.
  {
    D prof{
        {"folders", L{D{{"id", "f-lab"}, {"spaceId", "lab"}},
                      D{{"id", "f-lab-child"}, {"parentId", "f-lab"}},
                      D{{"id", "f-work"}, {"spaceId", "work"}}}},
        {"tabMetaByUrl", D{{"https://a.test/", D{{"spaceId", "lab"}}},
                           {"https://child.test/", D{{"folderId", "f-lab-child"}}},
                           {"https://keep.test/", D{{"spaceId", "work"}}}}},
        {"archivedTabs", L{D{{"id", "a-lab"}, {"spaceId", "lab"}},
                           D{{"id", "a-work"}, {"spaceId", "work"}}}},
        {"favorites", L{D{{"id", "fav-1"}, {"url", "https://fav.test/"}}}},
    };
    Expect(RunDeleteSpaceProfileCleanup(prof, "lab"),
           "DeleteSpace reports profile updated");
    Expect(prof.FindList("folders")->size() == 1 &&
               *prof.FindList("folders")->at(0).dict->FindString("id") == "f-work",
           "DeleteSpace removes deleted Space folders and nested subfolders");
    Expect(prof.FindDict("tabMetaByUrl")->FindDict("https://a.test/") == nullptr &&
               prof.FindDict("tabMetaByUrl")->FindDict("https://child.test/") == nullptr &&
               prof.FindDict("tabMetaByUrl")->FindDict("https://keep.test/") != nullptr,
           "DeleteSpace removes deleted Space tabMetaByUrl and preserves other Spaces");
    Expect(prof.FindList("archivedTabs")->size() == 1 &&
               *prof.FindList("archivedTabs")->at(0).dict->FindString("id") == "a-work",
           "DeleteSpace removes deleted Space archivedTabs and preserves other Spaces");
    Expect(prof.FindList("favorites")->size() == 1,
           "DeleteSpace preserves global favorites");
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
    rpc.Dispatch("openDownloadItem", D{{"id", 7.0}}, 1, 12);
    Expect(rpc.download_sync_calls == 1 && rpc.download_observer_ &&
               rpc.download_observer_->calls == 1 &&
               rpc.download_observer_->last_method == "openDownloadItem" &&
               rpc.download_observer_->last_id == 7u && rpc.last_ok,
           "openDownloadItem dispatches to download_observer_->PerformAction");
    rpc.Dispatch("showDownloadInFolder", D{{"id", 8.0}}, 1, 13);
    rpc.Dispatch("cancelDownload", D{{"id", 9.0}}, 1, 14);
    rpc.Dispatch("pauseDownload", D{{"id", 10.0}}, 1, 15);
    rpc.Dispatch("resumeDownload", D{{"id", 11.0}}, 1, 16);
    Expect(rpc.download_observer_->calls == 5 &&
               rpc.download_observer_->last_method == "resumeDownload" &&
               rpc.download_observer_->last_id == 11u && rpc.last_ok,
           "all five download IPC methods dispatch cleanly");
    rpc.Dispatch("cancelDownload", D{{"id", 0.0}}, 1, 17);
    Expect(!rpc.last_ok && rpc.download_observer_->calls == 5,
           "zero download id is rejected");
    rpc.Dispatch("cancelDownload", D{{"id", 1.5}}, 1, 18);
    Expect(!rpc.last_ok && rpc.download_observer_->calls == 5,
           "fractional download id is rejected");
  }

  std::cout << "STORE_SIDEBAR_REGRESSION_OK (" << g_assertions
            << " assertions passed)\n";
  return 0;
}
"""
)


def main() -> int:
    compile_and_run(
        HARNESS_CODE,
        "store_sidebar_regression",
        extra_flags=["-Wno-range-loop-construct"],
        extra_sources=[ZAN_DIR / "zan_profile_gate.cc"],
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
