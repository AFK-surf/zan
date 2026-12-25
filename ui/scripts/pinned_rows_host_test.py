#!/usr/bin/env python3
"""Production C++20 host test of the Profile's pins in a window: rows with no tab opened by what is asked of them,
moves past the strip's end, unloading a wandered pin, a refused write, a deleted Space brought back, a deleted folder
brought back and deleted again, a Space's deletion redone over other redos, and two Profiles with the same pages pinned.

Compiles the real methods of `zan_invar_sidebar.cc`. Evidence tier: Mock host (no Chromium).
"""

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice

CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
HEADER = (ZAN_DIR / "zan_invar_sidebar.h").read_text(encoding="utf-8")

HELPERS = extract_slice(CC, "base::DictValue MakeCollectionUpsertPatch(", "// The items of `field` named in")
HELPERS += extract_slice(CC, "// The pins closed or unpinned in this process", "// Discarded, or restored")
PINS = extract_slice(CC, "const base::DictValue* ZanInvarSidebar::FindPin(", "void ZanInvarSidebar::KeepPinCurrent(")
PINS += extract_slice(CC, "void ZanInvarSidebar::AppendHeldBackPins(", "void ZanInvarSidebar::ImportSessionPlacements(")
PINS += extract_braced(CC, "bool ZanInvarSidebar::UnloadTabToPin(")
PINS += extract_slice(CC, "zan::DeleteSpaceUndoRecord ZanInvarSidebar::CollectDeleteSpaceUndoRecord(",
                      "bool ZanInvarSidebar::UndoDeleteSpace(")
PINS += extract_slice(CC, "void ZanInvarSidebar::OnDeletedSpaceRestored(", "void ZanInvarSidebar::OnTabWillBeRemoved(")
PINS += extract_braced(CC, "void ZanInvarSidebar::OnSpaceLeftProfile(")
PINS += extract_braced(CC, "void ZanInvarSidebar::OnSpaceProfileSet(")
PINS += extract_slice(CC, "void ZanInvarSidebar::TakeProfileWrite(", "bool ZanInvarSidebar::UndoSpaceIntoFolder(")
PINS += extract_braced(CC, "void ZanInvarSidebar::OnSpaceOutOfFolder(")
# (a folder's deletion recorded, undone and redone)
PINS += extract_slice(CC, "bool ZanInvarSidebar::FindFolder(", "// Delete Space recorded, undone and redone")
PINS += extract_braced(CC, "bool ZanInvarSidebar::HandleRedoTabOperationShortcut()")
RPCS = "".join(extract_braced(CC, f'if (method == "{m}")')
               for m in ("createTab", "moveTab", "setTabPinned", "unloadTab", "deleteFolder"))
# (what a tab gone from the strip does to its pin)
REMOVED = extract_slice(CC, "if (p_it != tab_placements_by_profile_.end()) {\n        // A pin closed",
                        "p_it->second.erase(tid);\n", include_end=True) + "}"

READ = extract_braced(CC, 'if (const base::ListValue* pins = prof->FindList("pinnedTabs"))')

HARNESS = stubs.STD_INCLUDES + r"""
#include <array>
#include <span>
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"

namespace {
""" + stubs.checker("PINNED_ROWS_FAIL") + r"""
std::vector<std::function<void()>> g_tasks;
void Drain() {
  while (!g_tasks.empty()) {
    auto tasks = std::exchange(g_tasks, {});
    for (auto& task : tasks) task();
  }
}
}  // namespace

#define FROM_HERE 0
#define BUILDFLAG(flag) true
namespace base {
using OnceClosure = std::function<void()>;
""" + stubs.BASE_VALUES + stubs.BASE_TAB_LIFETIME + stubs.BASE_NO_DESTRUCTOR + r"""
struct DoNothing {
  template <class... A>
  void operator()(A&&...) const {}
};
template <class F, class... B>
auto BindOnce(F f, B... bound) {
  return [f, bound...](auto&&... args) mutable {
    if constexpr (std::is_member_function_pointer_v<F>) {
      [&](auto weak, auto... rest) { if (weak) (weak.get()->*f)(rest...); }(bound..., std::move(args)...);
    } else {
      f(std::move(bound)..., std::move(args)...);
    }
  };
}
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() { static SequencedTaskRunner r; return &r; }
  template <class F>
  void PostTask(int, F f) { g_tasks.push_back(f); }
};
struct Uuid {
  static Uuid GenerateRandomV4() { return {}; }
  std::string AsLowercaseString() const { static int n = 0; return "uuid-" + std::to_string(++n); }
};
struct TimeTicks {};
struct Time {};
enum TrimPositions { TRIM_ALL };
void TrimWhitespaceASCII(const std::string& in, TrimPositions, std::string* out) {
  const auto b = in.find_first_not_of(' ');
  *out = b == std::string::npos ? "" : in.substr(b, in.find_last_not_of(' ') - b + 1);
}
std::string UTF16ToUTF8(const std::string& s) { return s; }
std::string UTF8ToUTF16(const std::string& s) { return s; }
constexpr int JSON_PARSE_CHROMIUM_EXTENSIONS = 0;
struct JSONReader {
  static inline std::map<std::string, DictValue> said;
  static std::optional<DictValue> ReadDict(const std::string& json, int) {
    const auto it = said.find(json);
    return it == said.end() ? std::nullopt : std::optional(it->second);
  }
};
// (written under a name of its own, which ReadDict reads back)
std::optional<std::string> WriteJson(const DictValue& dict) {
  const std::string json = "json-" + std::to_string(JSONReader::said.size());
  JSONReader::said[json] = dict;
  return json;
}
}  // namespace base

struct GURL {
  std::string s;
  GURL() = default;
  explicit GURL(std::string_view v) : s(Canon(v)) {}
  static std::string Canon(std::string_view v) {
    auto lower_ascii = [](char c) {
      return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    };
    auto prefix_ci = [&](std::string_view p) {
      if (v.size() < p.size()) return false;
      for (size_t i = 0; i < p.size(); ++i) {
        if (lower_ascii(v[i]) != p[i]) return false;
      }
      return true;
    };
    size_t auth_start = 0;
    if (prefix_ci("http://")) auth_start = 7;
    else if (prefix_ci("https://")) auth_start = 8;
    else return std::string(v);
    size_t auth_end = auth_start;
    while (auth_end < v.size() && v[auth_end] != '/' && v[auth_end] != '?' && v[auth_end] != '#') {
      ++auth_end;
    }
    if (auth_end == auth_start) return std::string(v);
    std::string out;
    out.reserve(v.size() + 1);
    for (size_t i = 0; i < auth_end; ++i) out.push_back(lower_ascii(v[i]));
    if (auth_end == v.size() || v[auth_end] == '?' || v[auth_end] == '#') {
      out.push_back('/');
    }
    out.append(v.substr(auth_end));
    return out;
  }
  const std::string& spec() const { return s; }
  bool is_valid() const { return !s.empty(); }
  bool is_empty() const { return s.empty(); }
};
bool operator==(const std::string& a, const GURL& b) { return a == b.s; }

namespace content {
struct WebContents {
  int id = 0;
  GURL url;
  std::string title = {};
  bool asleep = false;
  std::shared_ptr<WebContents*> slot = std::make_shared<WebContents*>(this);
  ~WebContents() { *slot = nullptr; }
  const GURL& GetVisibleURL() const { return url; }
  const GURL& GetLastCommittedURL() const { return url; }
  std::string GetTitle() const { return title; }
  bool ShouldShowLoadingUI() const { return false; }
  base::WeakPtr<WebContents> GetWeakPtr() { return {slot}; }
};
}  // namespace content
struct SessionID {
  static SessionID NewUnique() { static int last = 5000; return {++last}; }
  int id() const { return id_; }
  int id_;
};

""" + stubs.TAB_STRIP_TYPES + r"""
namespace sessions {
struct SerializedUserAgentOverride {};
struct SerializedNavigationEntry {
  GURL url;
  std::string title;
  void set_index(int) {}
  void set_virtual_url(GURL u) { url = std::move(u); }
  void set_title(std::string t) { title = std::move(t); }
  void set_transition_type(int) {}
};
}  // namespace sessions
namespace ui { constexpr int PAGE_TRANSITION_AUTO_BOOKMARK = 0; }
enum TabCloseTypes { CLOSE_NONE };
namespace tabs {
struct TabInterface {
  content::WebContents* wc;
  struct Handle {
    base::WeakPtr<content::WebContents> at;
    std::shared_ptr<TabInterface> tab;
    TabInterface* Get() const { return at ? tab.get() : nullptr; }
  };
  content::WebContents* GetContents() const { return wc; }
  Handle GetHandle() const { return {wc->GetWeakPtr(), std::make_shared<TabInterface>(*this)}; }
};
}  // namespace tabs

class TabStripModel {
 public:
  static constexpr int kNoTab = -1;
""" + stubs.TAB_STRIP_MEMBERS + r"""
  std::function<void(content::WebContents*)> on_removed;
  tabs::TabInterface asked_{};
  int GetIndexOfWebContents(const content::WebContents* wc) const {
    for (int i = 0; i < count(); ++i) if (GetWebContentsAt(i) == wc) return i;
    return kNoTab;
  }
  int IndexOfFirstNonPinnedTab() const {
    return static_cast<int>(std::ranges::count_if(tabs, [](const Entry& e) { return e.pinned; }));
  }
  tabs::TabInterface* GetTabAtIndex(int i) { asked_ = {GetWebContentsAt(i)}; return &asked_; }
  void ActivateTabAt(int i) { active = i; }
  void MoveWebContentsAt(int from, int to, bool) {
    Entry e = std::move(tabs[static_cast<size_t>(from)]);
    tabs.erase(tabs.begin() + from);
    tabs.insert(tabs.begin() + to, std::move(e));
  }
  void SetTabPinned(int i, bool pinned) {
    const content::WebContents* front = GetActiveWebContents();  // (still the page in front)
    Entry e = std::move(tabs[static_cast<size_t>(i)]);
    tabs.erase(tabs.begin() + i);
    e.pinned = pinned;
    tabs.insert(tabs.begin() + IndexOfFirstNonPinnedTab(), std::move(e));
    active = GetIndexOfWebContents(front);
  }
  void CloseWebContentsAt(int i, int) {
    Entry gone = std::move(tabs[static_cast<size_t>(i)]);
    tabs.erase(tabs.begin() + i);
    on_removed(gone.wc.get());
  }
};
TabStripModelObserver::~TabStripModelObserver() = default;

struct Profile {
  bool IsOffTheRecord() const { return false; }
};
struct BrowserWindowInterface {
  Profile profile;
  TabStripModel* model = nullptr;
  std::shared_ptr<BrowserWindowInterface*> slot = std::make_shared<BrowserWindowInterface*>(this);
  Profile* GetProfile() { return &profile; }
  bool IsDeleteScheduled() const { return false; }
  TabStripModel* GetTabStripModel() const { return model; }
  base::WeakPtr<BrowserWindowInterface> GetWeakPtr() { return {slot}; }
};

enum class TabRemovedReason { kDeleted };
struct Removed { TabRemovedReason remove_reason = TabRemovedReason::kDeleted; };

namespace zan {
constexpr char kTabPlacement[] = "zan.tabPlacement";
struct SessionPlacement {
  std::string space_id, folder_id;
  std::string pinned_url = {}, essential_id = {}, pin_id = {}, reset_from_url = {};
};
std::vector<SessionPlacement> g_placed;
std::string SerializePlacement(SessionPlacement p) {
  g_placed.push_back(std::move(p));
  return std::to_string(g_placed.size() - 1);
}
bool IsEmptyPlaceholderTab(content::WebContents*) { return false; }
bool IsTabAsleep(content::WebContents* wc) { return wc->asleep; }
std::string ProfileIdFor(Profile*) { return "Default"; }
bool ProfileStoreWritable(Profile*, const std::string&, std::string*) { return true; }
std::string FavoriteIdForUrl(const std::string& url) { return url; }
std::optional<int> FindTabIndexById(TabStripModel* model, int id) {
  for (int i = 0; i < model->count(); ++i) if (model->GetWebContentsAt(i)->id == id) return i;
  return std::nullopt;
}

// The Profile's file: `pinnedTabs` as the real store's item operations leave it.
struct ZanSharedStore {
  struct WriteCallback : std::function<void(bool, uint64_t, std::string, base::DictValue)> {
    using std::function<void(bool, uint64_t, std::string, base::DictValue)>::function;
    void Run(bool ok, uint64_t ver, std::string err, base::DictValue applied) const {
      (*this)(ok, ver, std::move(err), std::move(applied));
    }
  };
  base::ListValue pins;
  // The Profile's folders, deleted and put back as the real store answers (store_io_test.py runs the real one).
  base::ListValue folders;
  int folder_writes = 0;
  std::string fail_restore;  // What RestoreFolder answers instead of restoring, while set.
  void DeleteFolder(const std::string&, const std::string& id, bool only_if_empty, uintptr_t, WriteCallback done) {
    g_tasks.push_back([this, id, only_if_empty, done] {
      ++folder_writes;
      std::set<std::string> gone_ids;
      bool holds_saved = false;
      for (bool grew = true; std::exchange(grew, false);) {
        for (const base::Value& folder : folders) {
          const std::string* parent = folder.GetDict().FindString("parentId");
          const std::string& fid = *folder.GetDict().FindString("id");
          const base::ListValue* items = folder.GetDict().FindList("items");
          if (fid == id && items && !items->empty()) holds_saved = true;
          if ((fid == id || (parent && gone_ids.contains(*parent))) && gone_ids.insert(fid).second) grew = true;
        }
      }
      if (gone_ids.empty()) { done(false, 1, "folder_not_found", {}); return; }
      if (only_if_empty && (holds_saved || gone_ids.size() > 1)) { done(false, 1, "folder_not_empty", {}); return; }
      base::ListValue kept, gone;
      for (size_t at = 0; at < folders.size(); ++at) {
        if (!gone_ids.contains(*folders[at].GetDict().FindString("id"))) { kept.Append(folders[at]); continue; }
        base::DictValue entry;
        entry.Set("index", static_cast<int>(at));
        entry.Set("folder", folders[at]);
        gone.Append(entry);
      }
      folders = kept;
      base::DictValue snapshot, applied;
      snapshot.Set("folderId", id);
      snapshot.Set("folders", gone);
      applied.Set("folders", folders);
      applied.Set("deletedSnapshot", snapshot);
      done(true, 1, "", applied);
    });
  }
  void RestoreFolder(const std::string&, base::DictValue snapshot, uintptr_t, WriteCallback done) {
    g_tasks.push_back([this, snapshot, done] {
      ++folder_writes;
      if (!fail_restore.empty()) { done(false, 1, fail_restore, {}); return; }
      for (const base::Value& entry : *snapshot.FindList("folders")) {
        const size_t was_at = static_cast<size_t>(*entry.GetDict().FindInt("index"));
        folders.insert(folders.begin() + static_cast<ptrdiff_t>(was_at < folders.size() ? was_at : folders.size()),
                       *entry.GetDict().Find("folder"));
      }
      base::DictValue applied;
      applied.Set("folders", folders);
      done(true, 1, "", applied);
    });
  }
  std::map<std::string, base::ListValue> others;  // (of the Profiles but "Default")
  bool refuse = false;
  static ZanSharedStore* GetInstance() { static ZanSharedStore store; return &store; }
  base::DictValue* Find(const std::string& id) {
    for (base::Value& pin : pins) if (*pin.GetDict().FindString("id") == id) return &pin.GetDict();
    return nullptr;
  }
  std::string Said(const std::string& id, const char* key) {
    const base::DictValue* pin = Find(id);
    const std::string* value = pin ? pin->FindString(key) : nullptr;
    return value ? *value : "";
  }
  void WriteProfile(const std::string& pid, base::DictValue patch, uintptr_t, WriteCallback done) {
    g_tasks.push_back([this, pid, patch, done] {
      if (pid != "Default") std::swap(pins, others[pid]);
      Write(patch, done);
      if (pid != "Default") std::swap(pins, others[pid]);
    });
  }
  void Write(const base::DictValue& patch, const WriteCallback& done) {
    const base::DictValue* op = patch.FindDict("__ops")->FindDict("pinnedTabs");
    if (refuse) { done(false, 1, "write_failed", {}); return; }
    const auto each = [&](const char* key, auto f) {
      if (const base::ListValue* items = op->FindList(key)) for (const base::Value& item : *items) f(item);
    };
    each("remove", [&](const base::Value& id) {
      pins.EraseIf([&](const base::Value& pin) { return *pin.GetDict().FindString("id") == id.GetString(); });
    });
    each("upsert", [&](const base::Value& item) {
      base::DictValue* pin = Find(*item.GetDict().FindString("id"));
      if (pin) *pin = item.GetDict(); else pins.Append(item);
    });
    each("patch", [&](const base::Value& item) {
      if (base::DictValue* pin = Find(*item.GetDict().FindString("id"))) pin->Merge(item.GetDict());
    });
    done(true, 1, "", {});
  }
};

struct ZanInvarLoader {
  unsigned capabilities = ZAN_INVAR_CAP_FOLDER_DELETE_ASK;
  static ZanInvarLoader* ForSidebar() { static ZanInvarLoader loader; return &loader; }
  bool HasCapability(unsigned cap) const { return (capabilities & cap) != 0; }
};
struct ShellView {
  std::vector<std::string> asked;  // The overlays the host opened by itself: intent, scope, what it names.
  int dismissed = 0;
  void DismissActionToast() { ++dismissed; }
  void HandleBrowserShortcut(const char*) {}
  void ShowCommandOverlay(const std::string& intent, const std::string& scope, const std::string& named) {
    asked.push_back(intent + " " + scope + " " + named);
  }
};
struct NavResolution { GURL url; };
NavResolution ResolveNavUrl(Profile*, const std::string& raw, const std::string&) { return {GURL(raw)}; }
void SaveWindowSpace(BrowserWindowInterface*, const std::string&) {}
struct ZanWindowGroup {
  std::function<void()> show;
  bool ShowProfile(Profile*, const GURL&) { show(); return true; }
};
struct ZanWindowGroupManager {
  static ZanWindowGroupManager* GetInstance() { static ZanWindowGroupManager manager; return &manager; }
  ZanWindowGroup* GetOrCreateGroup(BrowserWindowInterface*) { return &group; }
  ZanWindowGroup group;
};
}  // namespace zan
namespace chrome {
void AddTabAt(BrowserWindowInterface*, const GURL&, int, bool);
}  // namespace chrome
namespace zan {

struct ZanInvarSidebar {
""" + extract_braced(HEADER, "  struct TabPlacement") + r""";
  BrowserWindowInterface* browser;
  BrowserWindowInterface* browser_ = nullptr;
  int next_tab = 100;
  std::string rehome;  // The Space a tab of none is put in.
  int pushes = 0, saves = 0, tab_redos = 0;
  std::vector<int> tab_redo_ids;
  std::string reply;
  std::vector<std::string> toasts;
  std::string active_space_id_ = "s1";
  std::string profile_id_ = "Default", cached_favorites_profile_id_ = profile_id_;
  bool folders_loaded_for_profile_ = true;
  bool pin_sync_scheduled_ = false;
  bool suppress_background_tab_toast_ = false;
  int suppress_close_tab_undo_depth_ = 0;
  base::ListValue cached_spaces_, cached_folders_, cached_pins_;
  base::DictValue cached_tab_meta_by_url_;
  mutable std::set<int> held_back_rows_;
  std::map<int, int> opened_pin_rows_;
  std::map<std::string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  std::unique_ptr<ShellView> shell_view_;
  TabUndoStack tab_undo_stack_;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};

  explicit ZanInvarSidebar(BrowserWindowInterface* b) : browser(b) {}
  BrowserWindowInterface* GetActiveBrowser() const { return browser; }
  std::string GetActiveProfileId() const { return profile_id_; }
  std::string ActiveSpaceSearchEngine() const { return {}; }
  std::string EffectiveSpaceId(std::set<std::string>* profile_spaces) const {
    if (profile_spaces) *profile_spaces = {"s1", "s2"};
    return active_space_id_;
  }
  bool IsTabBoundToEssential(const std::string& pid, int id) const {
    const auto& at = tab_placements_by_profile_.at(pid);
    return at.contains(id) && !at.at(id).essential_id.empty();
  }
  TabPlacement* FindTabPlacement(const std::string& pid, int id) {
    auto& at = tab_placements_by_profile_[pid];
    return at.contains(id) ? &at.at(id) : nullptr;
  }
  void PushSnapshot() { ++pushes; }
  void ScheduleCoalescedSnapshot() {}
  void SaveSessionTab(content::WebContents*) { ++saves; SchedulePinSync(); }
  void SaveSessionPlacements() {
    for (int i = 0; i < browser->model->count(); ++i) SaveSessionTab(browser->model->GetWebContentsAt(i));
  }
  std::function<void()> undo;  // What the last toast's Undo button runs.
  void ShowToastIfActive(const std::string& message, std::function<void()> action) {
    toasts.push_back(message);
    undo = std::move(action);
  }
  std::vector<std::string> spaces_undone;
  bool UndoDeleteSpace(const std::string&, DeleteSpaceUndoRecord record) {
    spaces_undone.push_back(record.space_id);
    return true;
  }
  bool UndoSpaceIntoFolder(const std::string&, SpaceIntoFolderUndoRecord record) {
    spaces_undone.push_back(record.space_id);
    return true;
  }
  void UndoDeletionBySerial(const std::string& pid, uint64_t serial);
  bool RedoCloseTab(const std::string&, CloseTabRedoRecord record) {
    ++tab_redos;
    tab_redo_ids = std::move(record.tab_ids);
    return true;
  }
  void SaveTabPlacement(BrowserWindowInterface*, content::WebContents*, SessionPlacement) {}
  void ReadPins(const std::string& profile_id, const base::DictValue* prof);
  void RefreshSharedStoreState() {
    g_tasks.push_back([this] {
      auto& store = *ZanSharedStore::GetInstance();
      base::DictValue own;
      own.Set("pinnedTabs", profile_id_ == "Default" ? store.pins : store.others[profile_id_]);
      ReadPins(profile_id_, &own);
      SchedulePinSync();
    });
  }
  uint64_t mount_gen_ = 0;
  void Reply(int, uint64_t, bool ok, base::Value value) {
    reply = ok ? "ok" : value.GetString();
  }
  void ReplyForMount(int sid, uint64_t gen, uint64_t rid, bool ok,
                     base::Value value) {
    if (gen != mount_gen_) return;
    Reply(sid, rid, ok, std::move(value));
  }
  bool UnloadTabAtIndex(BrowserWindowInterface*, TabStripModel* model, int i) {
    model->GetWebContentsAt(i)->asleep = true;
    return true;
  }
  const base::DictValue* FindPin(const std::string& pin_id) const;
  std::set<std::string> HeldPins(TabStripModel* model) const;
  void SchedulePinSync();
  void SyncPins();
  void WritePin(const std::string&, base::DictValue, ZanSharedStore::WriteCallback);
  void ForgetPin(const std::string& profile_id, const std::string& pin_id);
  void RevivePin(const std::string& profile_id, const std::string& pin_id);
  int OpenHeldBackPin(BrowserWindowInterface* browser, int row_id);
  void OpenHeldBackPins(BrowserWindowInterface* browser, const std::string& method, base::DictValue& params);
  enum class OpenPinnedResult { kOpened, kFailed, kDetached };
  OpenPinnedResult OpenPinnedTabInPlace(BrowserWindowInterface* active_browser, TabStripModel* model,
                                        const std::string& target_spec, const base::DictValue& params);
  void HandlePinEdit(TabStripModel*, const std::string&, const base::DictValue&, int32_t, uint64_t);
  void AppendHeldBackPins(TabStripModel* model, base::ListValue& tabs) const;
  bool UnloadTabToPin(BrowserWindowInterface*, TabStripModel*, int);
  DeleteSpaceUndoRecord CollectDeleteSpaceUndoRecord(const std::string&) const;
  void OnSpaceDeletedByUser(const std::string&, DeleteSpaceUndoRecord, const base::DictValue&);
  void OnDeletedSpaceRestored(const std::string&, DeleteSpaceUndoRecord, const base::DictValue&);
  bool OpenTabsOfSpace(const std::string&, const DeleteSpaceUndoRecord&, bool* all_open = nullptr);
  struct { void OnSpaceDeleted(const std::string&, const std::string&) {} } space_active_tabs_;
  void OnSpaceLeftProfile(const base::DictValue&, bool);
  void OnSpaceProfileSet(const std::string&, Profile*, const base::DictValue&);
  void RebindActiveTabStripObserver() {}
  void CloseTabsForDeletedSpace(const std::string&, const std::string&, const std::string&, const std::string&) {
    Check(false, "tabs closed with none opened for them");
  }
  struct { void Begin() {} bool End() { return true; } } snapshot_batch_;
  void ActivateTabForActiveSpace(BrowserWindowInterface*) { ++fronted; }
  void SyncPinnedUrlForTab(TabStripModel* model, int index) {
    content::WebContents* wc = model->GetWebContentsAt(index);
    FindTabPlacement(profile_id_, wc->id)->pinned_url = model->IsTabPinned(index) ? wc->url.s : std::string();
  }
  void TakeProfileWrite(const std::string&, const base::DictValue&);
  void OnSpaceIntoFolder(const base::DictValue&);
  void OnSpaceOutOfFolder(const base::DictValue&, bool);
  void KeepTabOfActiveSpaceInFront(BrowserWindowInterface*);
  struct SpaceInFolder {
    std::string to_space_id;
    bool shown = false;
    std::vector<int> filed;
  };
  std::map<std::string, SpaceInFolder> spaces_in_folders_;
  std::string saved_space;
  void SaveWindowSpace(BrowserWindowInterface*, const std::string& id) { saved_space = id; }
  int fronted = 0;
  bool FindFolder(const std::string&, const std::string&, bool*) const;
  void TakeFolderWrite(const std::string&, const base::DictValue&);
  void DeleteFolderForUser(const std::string&, const std::string&, bool, ZanSharedStore::WriteCallback);
  bool AskToDeleteFolderAgain(const std::string&);
  void OnFolderDeletedByUser(const std::string&, const base::DictValue&);
  bool UndoDeleteFolder(const std::string&, DeleteFolderUndoRecord);
  void OnDeletedFolderRestored(const std::string&, DeleteFolderUndoRecord, const base::DictValue&);
  bool HandleRedoTabOperationShortcut();
  bool last_overlay_nav_committed_ = false;

  content::WebContents* Insert(int index, bool pinned, const std::string& url, SessionPlacement at) {
    auto wc = std::make_unique<content::WebContents>();
    wc->id = next_tab++;
    wc->url = GURL(url);
    content::WebContents* made = wc.get();
    if (at.space_id.empty()) at.space_id = rehome;
    auto& tabs = browser->model->tabs;
    tabs.insert(index < 0 ? tabs.end() : tabs.begin() + index, {std::move(wc), pinned, ""});
    tab_placements_by_profile_[profile_id_][made->id] = TabPlacement{
        at.space_id, at.folder_id, at.pinned_url, at.essential_id, at.reset_from_url, at.pin_id};
    SaveSessionTab(made);
    return made;
  }
  void Dispatch(const std::string& method, base::DictValue params) {
    BrowserWindowInterface* active_browser = browser;
    TabStripModel* model = browser->model;
    const int reply_surface_id = 1;
    const uint64_t req_id = 1;
    const std::string pid = profile_id_;
    ZanSharedStore::WriteCallback send_write_reply = [this](bool ok, uint64_t, std::string err, base::DictValue) {
      Reply(1, 1, ok, ok ? base::Value(true) : base::Value(err));
    };
    OpenHeldBackPins(browser, method, params);
    if (method == "renamePinnedTab" || method == "replacePinnedUrl") {
      HandlePinEdit(model, method, params, reply_surface_id, req_id);
      return;
    }
""" + RPCS + r"""
  }
  void OnRemoved(content::WebContents* wc) {
    TabStripModel* tab_strip_model = browser->model;
    struct { bool closing_all() const { return false; } } strip;
    (void)tab_strip_model;
    const int tid = wc->id;
    const Removed removed;
    const std::string& active_pid = profile_id_;
    auto p_it = tab_placements_by_profile_.find(active_pid);
""" + REMOVED.replace("tab_strip_model->closing_all()", "strip.closing_all()") + r"""
  }
};
}  // namespace zan

namespace chrome {
zan::ZanInvarSidebar* g_sidebar = nullptr;
bool g_fail_next_add = false;
content::WebContents* AddRestoredTab(BrowserWindowInterface*,
                                     const std::array<sessions::SerializedNavigationEntry, 1>& navs, int index, int,
                                     std::string, std::nullopt_t, bool, bool pin, base::TimeTicks, base::Time,
                                     std::nullptr_t, sessions::SerializedUserAgentOverride,
                                     std::map<std::string, std::string> extra, bool, bool) {
  auto* wc = g_sidebar->Insert(index, pin, navs[0].url.spec(),
                               zan::g_placed[std::stoul(extra.at(zan::kTabPlacement))]);
  wc->asleep = true;
  return wc;
}
content::WebContents* AddAndReturnTabAt(BrowserWindowInterface* browser, const GURL& url, int index, bool foreground) {
  if (g_fail_next_add) {
    g_fail_next_add = false;
    return nullptr;
  }
  auto* wc = g_sidebar->Insert(index, false, url.spec(), {g_sidebar->active_space_id_, ""});
  if (foreground && browser && browser->model) {
    browser->model->active = browser->model->GetIndexOfWebContents(wc);
  }
  return wc;
}
void AddTabAt(BrowserWindowInterface* browser, const GURL& url, int index, bool foreground) {
  (void)AddAndReturnTabAt(browser, url, index, foreground);
}
}  // namespace chrome

namespace zan {
""" + HELPERS + PINS + r"""
void ZanInvarSidebar::ReadPins(const std::string& profile_id, const base::DictValue* prof) {
""" + READ + r"""
}
}  // namespace zan

using D = base::DictValue;
base::DictValue Params(std::vector<std::pair<const char*, base::Value>> fields) {
  D d;
  for (auto& [k, v] : fields) d.Set(k, v);
  return d;
}
D Pin(const char* id, const char* space = "s1", const char* folder = "") {
  return Params({{"id", id}, {"url", "https://" + std::string(id) + ".test/"}, {"spaceId", space},
                 {"folderId", folder}, {"title", id}});
}

// The id a pin of the page with no Space is made with.
std::string a_pin(const std::string& page) { return "pin- https://" + page + ".test/"; }

struct World {
  TabStripModel model;
  BrowserWindowInterface browser;
  zan::ZanInvarSidebar bar{&browser};
  zan::ZanSharedStore& store = *zan::ZanSharedStore::GetInstance();
  std::map<std::string, int> row;
  explicit World(const char* second_profile = nullptr) {
    browser.model = &model;
    model.on_removed = [this](content::WebContents* wc) { bar.OnRemoved(wc); };
    chrome::g_sidebar = &bar;
    if (second_profile) {
      bar.profile_id_ = bar.cached_favorites_profile_id_ = second_profile;
      bar.next_tab = 200;
      return;
    }
    store.pins.clear();
    store.others.clear();
    store.folders.clear();
    store.folder_writes = 0;
    store.fail_restore.clear();
    store.refuse = false;
    zan::ZanInvarLoader::ForSidebar()->capabilities = ZAN_INVAR_CAP_FOLDER_DELETE_ASK;
    zan::ForgottenPins().clear();
    g_tasks.clear();
  }
  // Pins of the Profile this window has no tab for, told as rows.
  void Hold(std::vector<D> pins) {
    for (D& pin : pins) { store.pins.Append(pin); bar.cached_pins_.Append(pin); }
    Tell();
  }
  base::ListValue Tell() {
    base::ListValue rows;
    bar.AppendHeldBackPins(&model, rows);
    for (const base::Value& r : rows) row[*r.GetDict().FindString("title")] = *r.GetDict().FindInt("id");
    return rows;
  }
  int Tab(const char* url, bool pinned = false, zan::SessionPlacement at = {"s1", ""}) {
    return bar.Insert(pinned ? model.IndexOfFirstNonPinnedTab() : -1, pinned, url, at)->id;
  }
  zan::ZanInvarSidebar::TabPlacement& At(int i) {
    return *bar.FindTabPlacement(bar.profile_id_, model.GetWebContentsAt(i)->id);
  }
  // The strip, as the first letter of each tab's address after the scheme.
  std::string Strip() {
    std::string s;
    for (int i = 0; i < model.count(); ++i) s += model.GetWebContentsAt(i)->url.s[8];
    return s;
  }
};

int main() {
  {  // Both of two rows asked for in one call, the later first; then the row's old id again.
    World w;
    w.Hold({Pin("a"), Pin("b"), Pin("c")});
    D ids;
    ids.Set("ids", base::ListValue{w.row["b"], w.row["a"]});
    ids.Set("dropX", w.row["c"]);
    w.bar.OpenHeldBackPins(&w.browser, "batch", ids);
    const auto& got = *ids.FindList("ids");
    Check(w.Strip() == "ab" && got[0].GetInt() == 101 && got[1].GetInt() == 100, "both are their tabs");
    Check(*ids.FindInt("dropX") == w.row["c"], "a number that names no tab is left alone");
    Check(!w.bar.suppress_background_tab_toast_, "toasts as they were");
    w.bar.Dispatch("moveTab", Params({{"id", w.row["b"]}, {"beforeId", w.row["a"]}}));
    Check(w.bar.reply == "ok" && w.Strip() == "ba", "said by its row still, before the next snapshot");
  }
  {  // Moved elsewhere before the first sync: this window's move is the one kept.
    World w;
    w.Hold({Pin("a", "s1", "f1")});
    D p = Params({{"id", w.row["a"]}});
    w.bar.OpenHeldBackPins(&w.browser, "moveTabToFolder", p);
    w.At(0).space_id = "s2";
    w.At(0).folder_id = "f2";
    Drain();
    Check(w.At(0).space_id == "s2" && w.At(0).folder_id == "f2", "the move holds");
    Check(w.store.Said("a", "spaceId") == "s2" && w.store.Said("a", "folderId") == "f2", "and is the Profile's");
  }
  {  // A pin from before there were Spaces, moved to the one its tab was put in.
    World w;
    w.bar.rehome = "s1";
    w.Hold({Pin("a", "")});
    D p = Params({{"id", w.row["a"]}});
    w.bar.OpenHeldBackPins(&w.browser, "moveTabToFolder", p);
    Drain();
    Check(w.At(0).space_id == "s1" && w.store.Said("a", "spaceId") == "s1", "is in it, in the store too");
  }
  {  // Ends: Today's with rows held back, Pinned's after them, a tab before one, none before the first.
    World w;
    const int x = w.Tab("https://x.test/"), y = w.Tab("https://y.test/");
    const int p = w.Tab("https://p.test/", true, {"s1", "", "https://p.test/"});
    Drain();
    w.Hold({Pin("a"), Pin("b")});
    w.bar.Dispatch("moveTab", Params({{"id", x}, {"toIndex", 4}}));
    Check(w.bar.reply == "ok" && w.Strip() == "pyx", "Today's end, asked for past the strip's");
    w.bar.Dispatch("moveTab", Params({{"id", x}, {"toIndex", 2}}));
    Check(w.bar.reply == "ok" && w.Strip() == "pyx", "there already");
    w.bar.Dispatch("moveTab", Params({{"id", y}, {"toIndex", -1}}));
    Check(w.bar.reply == "invalid_move", "before the first is nowhere");
    w.bar.Dispatch("moveTab", Params({{"id", p}, {"toIndex", 4}, {"afterId", w.row["b"]}}));
    Check(w.bar.reply == "ok" && w.Strip() == "abpyx", "Pinned's end is after the rows held back");
    w.Hold({Pin("c"), Pin("d")});
    w.bar.Dispatch("moveTab", Params({{"id", p}, {"beforeId", w.row["d"]}}));
    Check(w.bar.reply == "ok" && w.Strip() == "abcpdyx", "before a row held back");
  }
  // A row let go at Today's end, however many are held back, the store and the snapshot in between or not.
  for (int n = 1; n <= 3; ++n) {
    for (int i = 0; i < n; ++i) {
      for (bool told : {false, true}) {
        World w;
        w.Tab("https://x.test/");
        w.Tab("https://y.test/");
        std::vector<D> pins;
        for (int k = 0; k < n; ++k) pins.push_back(Pin(std::string(1, static_cast<char>('a' + k)).c_str()));
        w.Hold(pins);
        const std::string name(1, static_cast<char>('a' + i));
        const int id = w.row[name];
        for (const char* phase : {"prepare", "move", "move"}) {
          D drag = Params({{"tabId", id}, {"phase", phase}});
          w.bar.OpenHeldBackPins(&w.browser, "tabDragUpdate", drag);
          Check(*drag.FindInt("tabId") == id && w.model.count() == 2, "carried, the row is what it was");
        }
        w.Tell();
        Check(w.row[name] == id, "told by the same id");
        w.bar.Dispatch("setTabPinned", Params({{"id", id}, {"pinned", false}}));
        if (told) { Drain(); w.Tell(); }
        w.bar.Dispatch("moveTab", Params({{"id", id}, {"toIndex", n + 1}}));
        Check(w.bar.reply == "ok" && w.Strip().ends_with("xy" + name), "last of Today");
      }
    }
  }
  {  // Let go over a page, it is its tab.
    World w;
    w.Hold({Pin("a")});
    D drop = Params({{"tabId", w.row["a"]}, {"phase", "drop"}});
    w.bar.OpenHeldBackPins(&w.browser, "tabDragUpdate", drop);
    Check(w.model.count() == 1 && *drop.FindInt("tabId") == 100, "opened as it is let go");
  }
  {  // Carried out sideways and called off, then carried again and let go on a page's half: paired as the tab it is now.
    World w;
    const int page = w.Tab("https://x.test/");
    w.Hold({Pin("a"), Pin("b")});
    const int row = w.row["b"];
    const auto carry = [&](std::vector<const char*> phases) {
      D drag;
      for (const char* phase : phases) {
        drag = Params({{"tabId", row}, {"phase", phase}});
        w.bar.OpenHeldBackPins(&w.browser, "tabDragUpdate", drag);
      }
      return *drag.FindInt("tabId");
    };
    Check(carry({"prepare", "move", "move", "cancel"}) == row && w.Strip() == "x", "called off, no tab is made");
    w.Tell();
    Check(w.row["b"] == row && w.bar.opened_pin_rows_.empty(), "and the row is what it was");
    const int id = carry({"prepare", "move", "drop"});
    Check(id != row && w.Strip() == "abx" && w.model.GetWebContentsAt(1)->id == id && w.At(1).pin_id == "b",
          "let go, it is its tab");
    const auto drop = zan::PlanWebViewDragDropAction(zan::WebViewDragZone::kWebViewRight, id, page, "");
    Check(drop.kind == zan::WebViewDragDropActionKind::kPairRight && drop.source_tab_id == id &&
              drop.target_tab_id == page, "to pair with the page");
    Check(carry({"drop"}) == id && w.model.count() == 3, "one tab, however often it is asked for by its row");
  }
  {  // Two Profiles with no Space and the same pages pinned: one pin id each, and what one lets go of the other keeps.
    World a;
    World b("Work");
    for (World* w : {&a, &b}) {
      for (const char* url : {"https://m.test/", "https://n.test/", "https://o.test/"}) {
        w->Tab(url, true, {"", "", url});
      }
    }
    Drain();
    auto& work = b.store.others["Work"];
    Check(a.At(0).pin_id == b.At(0).pin_id && a.store.pins.size() == 3 && work.size() == 3, "the same ids, in both files");
    b.model.GetWebContentsAt(1)->asleep = true;
    a.model.SetTabPinned(0, false);
    a.bar.SchedulePinSync();
    a.model.CloseWebContentsAt(0, CLOSE_NONE);
    Drain();
    Check(a.store.pins.size() == 1 && zan::ForgottenPins().size() == 2, "one unpinned and one closed here");
    D file;
    file.Set("pinnedTabs", work);
    b.bar.ReadPins("Work", &file);
    Check(b.bar.cached_pins_.size() == 3, "what is read there is read whole");
    for (int read = 0; read < 2; ++read) {
      b.bar.RefreshSharedStoreState();
      Drain();
    }
    Check(b.Strip() == "mno" && b.model.IndexOfFirstNonPinnedTab() == 3 && b.At(0).pin_id == a_pin("m") &&
              b.At(1).pin_id == a_pin("n"), "there both are pinned still, the one asleep too");
    Check(work.size() == 3 && b.bar.cached_pins_.size() == 3, "and in its file");
    // (closed there as well, then reopened there: only its own comes back)
    chrome::g_sidebar = &b.bar;
    const std::string gone = b.At(1).pin_id;
    b.model.CloseWebContentsAt(1, CLOSE_NONE);
    Drain();
    Check(work.size() == 2 && zan::ForgottenPins().contains({"Work", gone}), "closed there");
    b.bar.RevivePin("Work", gone);
    Drain();
    Check(work.size() == 3 && a.store.pins.size() == 1 && zan::ForgottenPins().contains({"Default", gone}),
          "brought back there only");
  }
  {  // And neither's rows are the other's.
    World a;
    World b("Work");
    for (World* w : {&a, &b}) {
      w->bar.cached_pins_.Append(Pin("a", ""));
      w->Tell();
    }
    Check(a.row["a"] != b.row["a"], "a row id each");
    D p = Params({{"id", a.row["a"]}});
    b.bar.OpenHeldBackPins(&b.browser, "activateTab", p);
    Check(*p.FindInt("id") == a.row["a"] && b.model.count() == 0, "the other's row opens nothing here");
    p = Params({{"id", b.row["a"]}});
    b.bar.OpenHeldBackPins(&b.browser, "activateTab", p);
    Check(*p.FindInt("id") == 200 && b.model.count() == 1 && a.model.count() == 0, "its own does");
    Drain();
  }
  {  // Unload Tab: a wandered pin wakes at its page; one at home, a Favorite's and a plain tab are only unloaded.
    World w;
    const int away = w.Tab("https://b.test/deep", true, {"s1", "", "https://a.test/"});
    const int home = w.Tab("https://h.test/", true, {"s1", "", "https://h.test/"});
    const int fav = w.Tab("https://g.test/deep", true, {"s1", "", "https://f.test/", "fav"});
    const int plain = w.Tab("https://t.test/");
    const int saves = w.bar.saves, pushes = w.bar.pushes;
    for (int id : {away, home, fav, plain}) w.bar.Dispatch("unloadTab", Params({{"id", id}}));
    Check(w.At(0).reset_from_url == "https://b.test/deep" && w.bar.saves == saves + 1 && w.bar.pushes == pushes + 1,
          "to wake at its pin, kept and told");
    for (int i = 0; i < 4; ++i) {
      Check(w.model.GetWebContentsAt(i)->asleep && (i == 0 || w.At(i).reset_from_url.empty()), "unloaded");
    }
  }
  {  // A name is said to be kept once it is, and is taken back when it is not.
    World w;
    const int id = w.Tab("https://a.test/", true, {"s1", "", "https://a.test/", "", "a"});
    w.Hold({Pin("a")});
    Drain();
    w.bar.Dispatch("renamePinnedTab", Params({{"id", id}, {"name", " Mail "}}));
    Check(w.bar.reply.empty(), "no answer before the write's");
    Drain();
    Check(w.bar.reply == "ok" && w.store.Said("a", "name") == "Mail", "kept");
    w.store.refuse = true;
    w.model.GetWebContentsAt(0)->url = GURL("https://b.test/");
    w.bar.Dispatch("renamePinnedTab", Params({{"id", id}, {"name", "Other"}}));
    Drain();
    Check(w.bar.reply == "write_failed" && *w.bar.FindPin("a")->FindString("name") == "Mail", "the name kept is back");
    w.bar.Dispatch("replacePinnedUrl", Params({{"id", id}}));
    Drain();
    Check(w.bar.reply == "write_failed" && w.At(0).pinned_url == "https://a.test/", "and so is the page");
  }
  {  // A Space deleted and brought back: its pin is the one it was, its page and name with it.
    World w;
    w.Tab("https://x.test/", false, {"s1", ""});
    w.Tab("https://b.test/deep", true, {"s2", "f", "https://a.test/", "", "a"});
    w.Tab("https://s.test/deep", true, {"s2", "", "https://c.test/", "", "c", "https://s.test/deep"});
    D named = Pin("a", "s2", "f");
    named.Set("name", "Mail");
    w.Hold({named, Pin("c", "s2")});
    Drain();
    auto record = w.bar.CollectDeleteSpaceUndoRecord("s2");
    Check(record.tabs.size() == 2 && record.tabs[1].url == "https://c.test/", "one asleep at its pin is there");
    record.snapshot_json = "gone";
    base::JSONReader::said["gone"] = Params({{"pinnedTabs", w.store.pins}});
    w.store.pins.clear();
    ++w.bar.suppress_close_tab_undo_depth_;
    w.model.CloseWebContentsAt(0, CLOSE_NONE);
    w.model.CloseWebContentsAt(0, CLOSE_NONE);
    --w.bar.suppress_close_tab_undo_depth_;
    w.bar.cached_pins_.clear();
    Check(zan::ForgottenPins().empty(), "pins gone with their Space are not let go of");
    w.store.pins = *base::JSONReader::said["gone"].FindList("pinnedTabs");
    w.bar.OnDeletedSpaceRestored("Default", record, {});
    Drain();
    Check(w.Strip() == "bcx" && w.At(0).pin_id == "a" && w.At(0).pinned_url == "https://a.test/" &&
              w.At(0).folder_id == "f" && w.At(1).pin_id == "c", "the tabs hold the pins they held");
    Check(w.store.pins.size() == 2 && w.store.Said("a", "name") == "Mail" &&
              w.store.Said("a", "url") == "https://a.test/", "one record each, as it was");
    // (closed by the user, it is let go of)
    w.model.CloseWebContentsAt(0, CLOSE_NONE);
    Drain();
    Check(zan::ForgottenPins().contains({"Default", "a"}) && w.store.pins.size() == 1, "a pin closed is gone");
  }
  {  // A Space given to another Profile by another window: this one's tabs of it stay open in the Space the Profile
     // falls back to, let go of the pins that went with it, and make none anew. The window that asked keeps its own.
    World w;
    w.bar.active_space_id_ = "s2";
    w.Tab("https://x.test/", false, {"s1", ""});
    w.Tab("https://a.test/", true, {"s2", "f", "https://a.test/", "", "a"});
    w.Tab("https://b.test/", false, {"s2", "f"});
    w.Hold({Pin("a", "s2", "f"), Pin("c", "s1")});
    Drain();
    D told = Params({{"spaceId", "s2"}, {"fallbackSpaceId", "s1"}, {"fromProfileId", "Default"}, {"toProfileId", "P"}});
    told.Set("spaces", base::ListValue{});
    told.Set("movedPins", base::ListValue{Pin("a", "s2", "f")});
    w.bar.OnSpaceLeftProfile(told, true);
    Check(w.At(0).space_id == "s2" && w.bar.active_space_id_ == "s2", "the window that asked moves its own");
    w.bar.OnSpaceLeftProfile(told, false);
    w.store.pins.EraseIf([](const base::Value& pin) { return *pin.GetDict().FindString("id") == "a"; });
    w.bar.RefreshSharedStoreState();
    Drain();
    Check(w.model.count() == 3 && w.bar.active_space_id_ == "s1", "its tabs are all open, the window on the fallback");
    for (int i = 0; i < 3; ++i) Check(w.At(i).space_id == "s1" && w.At(i).folder_id.empty() && !w.model.IsTabPinned(i), "in it, in no folder, unpinned");
    Check(w.store.pins.size() == 1 && w.store.pins.front().GetDict().FindString("id")->compare("c") == 0, "no pin made anew");
    w.bar.RevivePin("Default", "a");
    Drain();
    Check(w.store.pins.size() == 1 && !w.bar.FindPin("a"), "a tab of it opened again does not bring the pin back");
    told.Set("fromProfileId", "P");
    told.Set("toProfileId", "Default");
    w.bar.OnSpaceLeftProfile(told, false);
    Check(!zan::ForgottenPins().contains({"Default", "a"}), "given back, its pins are the Profile's again");
  }
  for (const char* shown : {"Default", "Q", "cut"}) {  // The window that asked, its Profile not loaded any more, or gone
    // to another Profile while the move was written, or a tab that would not open there: the Space's tabs are all open, in the one the Profile falls back to.
    World w;
    w.bar.active_space_id_ = "s2";
    w.Tab("https://a.test/", false, {"s2", ""});
    w.Tab("https://b.test/", false, {"s2", "f"});
    Drain();
    D told = Params({{"spaceId", "s2"}, {"fallbackSpaceId", "s1"}, {"fromProfileId", "Default"}, {"toProfileId", "P"}});
    told.Set("spaces", base::ListValue{});
    w.bar.OnSpaceLeftProfile(told, true);
    const bool cut = *shown == 'c';
    w.bar.profile_id_ = cut ? "Default" : shown;
    chrome::g_fail_next_add = cut;
    zan::ZanWindowGroupManager::GetInstance()->group.show = [&] { w.bar.profile_id_ = "P"; };
    w.bar.OnSpaceProfileSet("s2", *shown != 'D' ? &w.browser.profile : nullptr, told);
    Check(!chrome::g_fail_next_add, "the tab was asked for");
    w.bar.profile_id_ = "Default";
    Drain();
    Check(w.model.count() == 2 && w.At(0).space_id == "s1" && w.At(1).space_id == "s1" && w.At(1).folder_id.empty(), shown);
  }
  // The window that asked; another that showed the Space; one whose user has gone to another Space since; one that
  // shows another Profile all along.
  for (const char* const which : {"asked", "other", "left", "hidden"}) {
    const std::string kind = which;
    // A Space turned into a folder of another: its tabs stay open and are in it, pinned, those of a subfolder still
     // there, their records with them; undone, each is where it was.
    World w;
    w.bar.active_space_id_ = "s2";
    w.Tab("https://x.test/", false, {"s1", ""});
    w.Tab("https://a.test/", true, {"s2", "", "https://a.test/", "", "a"});
    w.Tab("https://b.test/", true, {"s2", "f", "https://b.test/", "", "b"});
    w.Tab("https://l.test/", false, {"s2", ""});
    const auto folder = [](const char* id, const char* space, const char* parent) {
      return Params({{"id", id}, {"spaceId", space}, {"parentId", parent}});
    };
    w.bar.cached_folders_ = base::ListValue{folder("f", "s2", "")};
    w.Hold({Pin("a", "s2"), Pin("b", "s2", "f"), Pin("c", "s1")});
    w.bar.RefreshSharedStoreState();
    Drain();
    const auto at = [&](const char* url) -> zan::ZanInvarSidebar::TabPlacement& {
      for (int i = 0; i < w.model.count(); ++i) if (w.model.GetWebContentsAt(i)->url.s == url) return w.At(i);
      Check(false, url);
      std::abort();
    };
    const auto pinned = [&](const char* url) {
      for (int i = 0; i < w.model.count(); ++i) if (w.model.GetWebContentsAt(i)->url.s == url) return w.model.IsTabPinned(i);
      return false;
    };
    const bool hidden = kind == "hidden";
    D wrote;
    wrote.Set("folders", base::ListValue{folder("f", "s1", "made"), folder("made", "s1", "")});
    wrote.Set("pinnedTabs", base::ListValue{Pin("a", "s1", "made"), Pin("b", "s1", "f"), Pin("c", "s1")});
    D told = Params({{"spaceId", "s2"}, {"toSpaceId", "s1"}, {"folderId", "made"}, {"ownerProfileId", "Default"}});
    told.Set("spaces", base::ListValue{});
    told.Set("profile", wrote);
    w.store.pins = *wrote.FindList("pinnedTabs");
    if (hidden) w.bar.profile_id_ = "P";
    if (kind == "left") {  // (the page in front is of a third Space)
      at("https://x.test/").space_id = "s3";
      w.model.ActivateTabAt(2);
    }
    w.bar.OnSpaceIntoFolder(told);
    w.bar.profile_id_ = "Default";
    Check(w.bar.saved_space == (hidden ? "" : "s1") && w.bar.fronted == (kind == "left"),
          "the Space it shows is saved, and a page of it is brought in front if none is");
    w.bar.RefreshSharedStoreState();
    Drain();
    Check(w.model.count() == 4 && w.bar.active_space_id_ == (hidden ? "s2" : "s1"), "every tab open, the window on the Space that holds the folder");
    Check(at("https://a.test/").folder_id == "made" && at("https://b.test/").folder_id == "f" && at("https://l.test/").folder_id == "made" &&
              at("https://x.test/").folder_id.empty(), "its tabs are in the folder, a subfolder's still in that");
    for (const char* url : {"https://a.test/", "https://b.test/", "https://l.test/"})
      Check(at(url).space_id == "s1" && (hidden || pinned(url)), "in the Space, pinned");
    Check(at("https://a.test/").pin_id == "a" && w.store.Said("a", "folderId") == "made" && w.store.Said("b", "folderId") == "f",
          "no record put back where it was");
    // Undone.
    if (kind == "left") w.bar.active_space_id_ = "s3";
    D back = Params({{"spaceId", "s2"}, {"folderId", "made"}, {"ownerProfileId", "Default"}});
    back.Set("spaces", base::ListValue{});
    D restored;
    restored.Set("folders", base::ListValue{folder("f", "s2", "")});
    base::ListValue pins{Pin("a", "s2"), Pin("b", "s2", "f"), Pin("c", "s1")};
    for (const base::Value& pin : w.store.pins) {
      const std::string& id = *pin.GetDict().FindString("id");
      if (id != "a" && id != "b" && id != "c") pins.Append(Pin(id.c_str(), "s1"));
    }
    restored.Set("pinnedTabs", pins);
    back.Set("profile", restored);
    w.store.pins = pins;
    if (hidden) w.bar.profile_id_ = "P";
    w.bar.OnSpaceOutOfFolder(back, kind == "asked");
    w.bar.profile_id_ = "Default";
    Check(w.bar.spaces_in_folders_.empty(), "nothing kept of it");
    w.bar.RefreshSharedStoreState();
    Drain();
    Check(w.bar.active_space_id_ == (kind == "left" ? "s3" : "s2") && w.bar.saved_space == (hidden ? "" : kind == "left" ? "s1" : "s2"), which);
    Check(at("https://a.test/").space_id == "s2" && at("https://a.test/").folder_id.empty() &&
              at("https://b.test/").folder_id == "f" && at("https://l.test/").space_id == "s2" && at("https://l.test/").folder_id.empty(),
          "undone, each tab is where it was and the window on the Space");
    Check(pinned("https://a.test/") && pinned("https://b.test/") && !pinned("https://l.test/") && w.store.pins.size() == 3,
          "the one the folder pinned is not pinned any more, nor is a record of it left");
  }
  {  // A folder deleted, brought back and deleted again (zan_tab_undo_policy.h): the tabs it and its subfolder held
     // here stay open and go back in, a pinned one's record with them; its redo asks again while it holds saved links.
    World w;
    w.bar.shell_view_ = std::make_unique<zan::ShellView>();
    D reading = Params({{"id", "f"}, {"name", "Reading"}, {"spaceId", "s1"}});
    reading.Set("items", base::ListValue{Params({{"id", "l1"}, {"url", "https://saved.test/"}})});
    for (const D& folder : {reading, Params({{"id", "f-sub"}, {"spaceId", "s1"}, {"parentId", "f"}}),
                            Params({{"id", "g"}, {"spaceId", "s1"}})}) {
      w.store.folders.Append(folder);
      w.bar.cached_folders_.Append(folder);
    }
    w.Tab("https://a.test/", true, {"s1", "f", "https://a.test/", "", "a"});
    w.Tab("https://b.test/", false, {"s1", "f"});
    w.Tab("https://c.test/", false, {"s1", "f-sub"});
    w.Tab("https://d.test/", false, {"s1", "g"});
    w.Tab("https://e.test/");
    w.Tab("https://h.test/", false, {"s1", "f"});
    w.Tab("https://i.test/", false, {"s1", "f"});
    w.Hold({Pin("a", "s1", "f")});
    Drain();
    std::string said;
    const auto reply = [&](bool ok, uint64_t, std::string err, base::DictValue) { said = ok ? "ok" : err; };
    w.bar.DeleteFolderForUser("Default", "nope", false, reply);
    Drain();
    Check(said == "folder_not_found" && w.bar.toasts.empty() && w.bar.tab_undo_stack_.Empty("Default") &&
              w.At(1).folder_id == "f", "a folder that is not there: nothing recorded, said or moved");
    const int pushes = w.bar.pushes;
    w.bar.DeleteFolderForUser("Default", "f", false, reply);
    Drain();
    Check(said == "ok" && w.model.count() == 7 && w.At(0).folder_id.empty() && w.At(1).folder_id.empty() &&
              w.At(2).folder_id.empty() && w.At(5).folder_id.empty() && w.At(3).folder_id == "g",
          "the tabs the folder and its subfolder held stay open, in no folder");
    Check(w.bar.cached_folders_.size() == 1 && w.bar.pushes > pushes && w.bar.toasts.size() == 1 &&
              w.bar.toasts[0] == "Folder deleted! Use \xE2\x8C\x98Z to undo.", "known gone at once, and said in a toast");
    Check(w.store.Said("a", "folderId").empty() && w.At(0).pin_id == "a", "its pinned tab's record is in no folder");
    // Meanwhile: one tab is filed elsewhere, one moved to another Space, one closed.
    w.At(1).folder_id = "g";
    w.At(5).space_id = "s2";
    w.model.CloseWebContentsAt(6, CLOSE_NONE);
    Drain();
    auto deleted = w.bar.tab_undo_stack_.Pop("Default");
    Check(deleted && deleted->kind == zan::TabUndoOpKind::kDeleteFolder && deleted->delete_folder.folder_id == "f" &&
              deleted->delete_folder.tabs.size() == 5 && w.bar.tab_undo_stack_.Empty("Default"),
          "one undo entry, with the tabs the folder held");
    Check(w.bar.UndoDeleteFolder("Default", deleted->delete_folder), "its undo asks the store for it back");
    Drain();
    Check(w.store.folders.size() == 3 && *w.store.folders[0].GetDict().FindString("id") == "f" &&
              *w.store.folders[1].GetDict().FindString("id") == "f-sub" && w.bar.cached_folders_.size() == 3,
          "the folder and its subfolder are back where they were");
    Check(w.At(0).folder_id == "f" && w.At(2).folder_id == "f-sub" && w.model.count() == 6,
          "the tabs they held are back in them");
    Check(w.At(1).folder_id == "g" && w.At(5).folder_id.empty() && w.At(5).space_id == "s2" && w.At(4).folder_id.empty(),
          "a tab filed elsewhere or moved to another Space since stays there, and a loose one loose");
    Check(w.store.Said("a", "folderId") == "f", "its pinned tab's record is in the folder again");
    Check(!w.bar.UndoDeleteFolder("Default", deleted->delete_folder) && w.store.folder_writes == 3,
          "back already: nothing to undo");
    // Redone: asked again in the window's dialog, nothing deleted until that is confirmed.
    auto redo = w.bar.tab_undo_stack_.PopRedo("Default");
    Check(redo && redo->kind == zan::TabUndoOpKind::kDeleteFolder && redo->folder_id == "f", "its redo is recorded");
    zan::TabRedoEntry closed;
    closed.kind = zan::TabUndoOpKind::kCloseTab;
    closed.close_tab.tab_ids = {w.model.GetWebContentsAt(4)->id};
    w.bar.tab_undo_stack_.PushRedo("Default", closed);
    w.bar.tab_undo_stack_.PushRedo("Default", *redo);
    Check(w.bar.HandleRedoTabOperationShortcut(), "the redo is taken");
    Drain();
    Check(w.bar.shell_view_->asked == std::vector<std::string>{"confirmDeleteFolder all f"} &&
              w.store.folders.size() == 3 && w.bar.tab_undo_stack_.RedoSize("Default") == 2,
          "a folder holding saved links is asked about again, and stays until that is confirmed");
    w.bar.Dispatch("deleteFolder", Params({{"id", "f"}}));  // (the dialog's Delete: no `onlyIfEmpty`)
    Drain();
    Check(w.bar.reply == "ok" && w.store.folders.size() == 1 && w.At(0).folder_id.empty() && w.bar.toasts.size() == 2 &&
              w.bar.tab_undo_stack_.Size("Default") == 1 && w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "confirmed: deleted again and recorded for undo, its redo used up and the other left");
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_redos == 1 && w.bar.shell_view_->asked.size() == 1,
          "the redo under it is the next");
  }
  {  // The Undo button of a deletion's toast undoes that deletion, whatever was done since, and once.
    World w;
    w.bar.shell_view_ = std::make_unique<zan::ShellView>();
    for (const char* id : {"e", "g"}) {
      const D folder = Params({{"id", id}, {"spaceId", "s1"}});
      w.store.folders.Append(folder);
      w.bar.cached_folders_.Append(folder);
    }
    w.Tab("https://a.test/", false, {"s1", "e"});
    Drain();
    w.bar.DeleteFolderForUser("Default", "e", false, base::DoNothing());
    Drain();
    const auto undo_e = w.bar.undo;
    zan::TabUndoEntry closed;
    closed.kind = zan::TabUndoOpKind::kCloseTab;
    closed.close_tab.tabs.emplace_back().url = "https://b.test/";
    w.bar.tab_undo_stack_.Push("Default", closed);
    undo_e();
    Drain();
    Check(w.store.folders.size() == 2 && w.At(0).folder_id == "e" && w.bar.tab_undo_stack_.Size("Default") == 1 &&
              w.bar.tab_undo_stack_.Pop("Default")->kind == zan::TabUndoOpKind::kCloseTab,
          "the folder is back with its tab, and the tab closed since is still closed and there to undo");
    Check(w.bar.shell_view_->dismissed == 1, "its toast goes as it is undone, by its key as well");
    const int writes = w.store.folder_writes;
    undo_e();
    Drain();
    Check(w.store.folder_writes == writes && w.store.folders.size() == 2, "undone already: nothing more");
    zan::DeleteSpaceUndoRecord record;
    record.space_id = "s2";
    D applied;
    applied.Set("deletedSnapshot", Params({{"id", "s2"}}));
    w.bar.OnSpaceDeletedByUser("Default", record, applied);
    w.bar.undo();
    w.bar.undo();
    Check(w.bar.spaces_undone == std::vector<std::string>{"s2"} && w.bar.tab_undo_stack_.Empty("Default"),
          "a Space's undoes the Space's, once");
    // (another Profile shown by then: its toast has no Undo, and one pressed too late takes nothing)
    w.bar.OnSpaceDeletedByUser("Default", record, applied);
    w.bar.profile_id_ = "Other";
    w.bar.undo();
    Check(w.bar.spaces_undone.size() == 1 && w.bar.tab_undo_stack_.Size("Default") == 1,
          "Undo in another Profile's window leaves the Space's there to undo");
    w.bar.undo = nullptr;
    w.bar.OnSpaceDeletedByUser("Default", record, applied);
    Check(!w.bar.undo, "nor is it offered there");
    w.bar.profile_id_ = "Default";
  }
  {  // A Space's deletion redone, asked again and confirmed, uses up its own redo alone: what was undone before it is
     // still there to redo, a folder's deletion the next. Another Space deleted is a new operation.
    World w;
    w.bar.shell_view_ = std::make_unique<zan::ShellView>();
    const D empty = Params({{"id", "e"}, {"spaceId", "s1"}});
    w.store.folders.Append(empty);
    w.bar.cached_folders_.Append(empty);
    Drain();
    zan::TabRedoEntry closed;
    closed.kind = zan::TabUndoOpKind::kCloseTab;
    closed.close_tab.tab_ids = {7};
    zan::TabRedoEntry folder;
    folder.kind = zan::TabUndoOpKind::kDeleteFolder;
    folder.folder_id = "e";
    const zan::TabRedoEntry space{zan::TabUndoOpKind::kDeleteSpace, "s2", {}};
    for (const zan::TabRedoEntry& undone : {closed, folder, space}) w.bar.tab_undo_stack_.PushRedo("Default", undone);
    Check(w.bar.HandleRedoTabOperationShortcut() &&
              w.bar.shell_view_->asked == std::vector<std::string>{"confirmDeleteSpace all s2"} &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 3 && w.bar.tab_undo_stack_.Empty("Default"),
          "the Space's deletion is asked about again, and no redo is used up until that is confirmed");
    // (confirmed: the dialog's `deleteSpace` deletes, and what the store answers is recorded)
    const auto deleted = [&](const char* space_id) {
      zan::DeleteSpaceUndoRecord record;
      record.space_id = space_id;
      record.was_active_space = true;
      record.tabs.emplace_back().url = "https://a.example/";
      D applied;
      applied.Set("deletedSnapshot", Params({{"id", space_id}}));
      w.bar.OnSpaceDeletedByUser("Default", record, applied);
    };
    deleted("s2");
    Check(w.bar.tab_undo_stack_.Size("Default") == 1 && w.bar.tab_undo_stack_.RedoSize("Default") == 2 &&
              w.bar.tab_undo_stack_.PeekRedo("Default")->folder_id == "e" &&
              w.bar.toasts == std::vector<std::string>{"Space deleted! Use \xE2\x8C\x98Z to undo."},
          "confirmed: recorded for undo and said, its own redo used up and the others left");
    Check(w.bar.HandleRedoTabOperationShortcut(), "the folder's redo is the next");
    Drain();
    Check(w.store.folders.empty() && w.bar.tab_undo_stack_.Size("Default") == 2 &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 1, "and deletes the folder again, the tab closure's left");
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_redos == 1 &&
              w.bar.tab_redo_ids == std::vector<int>{7} && w.bar.tab_undo_stack_.RedoSize("Default") == 0,
          "which is the last, and closes the tab it closed");
    // (what the two deletions left to undo: the folder's, then the Space's as the store answered it)
    const auto last = w.bar.tab_undo_stack_.Pop("Default");
    const auto first = w.bar.tab_undo_stack_.Pop("Default");
    const auto taken = first ? base::JSONReader::ReadDict(first->delete_space.snapshot_json, 0) : std::nullopt;
    Check(last && last->kind == zan::TabUndoOpKind::kDeleteFolder && last->delete_folder.folder_id == "e" && first &&
              first->kind == zan::TabUndoOpKind::kDeleteSpace && first->delete_space.space_id == "s2" && taken &&
              taken->FindString("id") && *taken->FindString("id") == "s2" &&
              first->delete_space.was_active_space && first->delete_space.tabs.size() == 1 &&
              first->delete_space.tabs[0].url == "https://a.example/" && w.bar.tab_undo_stack_.Empty("Default"),
          "both are there to undo, the Space's with its tabs and what the store took out");
    // (another Space than the one next to be redone, deleted from its menu)
    w.bar.tab_undo_stack_.PushRedo("Default", folder);
    w.bar.tab_undo_stack_.PushRedo("Default", space);
    deleted("s1");
    Check(w.bar.tab_undo_stack_.Size("Default") == 1 && w.bar.tab_undo_stack_.RedoSize("Default") == 0,
          "another Space deleted is a new operation: nothing is left to redo");
  }
  {  // An empty folder's deletion redone goes at once, as its menu's Unpack does; a folder gone since, or one to ask
     // about with no window to ask in, has nothing to redo.
    World w;
    w.bar.shell_view_ = std::make_unique<zan::ShellView>();
    const D empty = Params({{"id", "e"}, {"name", "Empty"}, {"spaceId", "s1"}});
    w.store.folders.Append(empty);
    w.bar.cached_folders_.Append(empty);
    w.Tab("https://a.test/", false, {"s1", "e"});
    Drain();
    const auto undo = [&] {
      auto entry = w.bar.tab_undo_stack_.Pop("Default");
      const bool asked = entry && w.bar.UndoDeleteFolder("Default", entry->delete_folder);
      Drain();
      return asked;
    };
    w.bar.DeleteFolderForUser("Default", "e", false, base::DoNothing());
    Drain();
    Check(undo() && w.At(0).folder_id == "e" && w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "an empty folder unpacked and brought back holds its tab again");
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_undo_stack_.RedoSize("Default") == 1 &&
              w.store.folders.size() == 1, "its redo deletes through the store, used up only once that is done");
    Drain();
    Check(w.bar.shell_view_->asked.empty() && w.store.folders.empty() && w.At(0).folder_id.empty() &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 0 && w.bar.tab_undo_stack_.Size("Default") == 1 &&
              w.bar.toasts.size() == 2, "deleted again at once, unasked, and recorded for undo");
    // Brought back once more, then deleted by another window: the redo has nothing to delete.
    Check(undo() && w.bar.cached_folders_.size() == 1, "back again");
    w.store.folders.clear();
    w.bar.cached_folders_.clear();
    const int writes = w.store.folder_writes;
    Check(!w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_undo_stack_.RedoSize("Default") == 0, "gone since: dropped");
    Drain();
    Check(w.store.folder_writes == writes && w.bar.toasts.size() == 2, "and nothing is asked of the store");
    // A folder that holds only a subfolder is asked about as well, and one that holds a saved link is never deleted
    // unasked: with no window to ask in, its redo is dropped.
    D kept = Params({{"id", "k"}, {"spaceId", "s1"}});
    kept.Set("items", base::ListValue{Params({{"id", "l1"}, {"url", "https://saved.test/"}})});
    for (const D& folder : {kept, Params({{"id", "p"}, {"spaceId", "s1"}}),
                            Params({{"id", "p-sub"}, {"spaceId", "s1"}, {"parentId", "p"}})}) {
      w.store.folders.Append(folder);
      w.bar.cached_folders_.Append(folder);
    }
    zan::TabRedoEntry again;
    again.kind = zan::TabUndoOpKind::kDeleteFolder;
    again.folder_id = "k";
    w.bar.tab_undo_stack_.PushRedo("Default", again);
    again.folder_id = "p";
    w.bar.tab_undo_stack_.PushRedo("Default", again);
    Check(w.bar.HandleRedoTabOperationShortcut() &&
              w.bar.shell_view_->asked == std::vector<std::string>{"confirmDeleteFolder all p"} &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 2, "a folder holding only a subfolder is asked about");
    // (a press drops the one redo it cannot ask about and is taken: the redo under it is the next press's)
    w.bar.shell_view_.reset();
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "no window to ask in: that redo is dropped, and it alone");
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_undo_stack_.RedoSize("Default") == 0 &&
              !w.bar.HandleRedoTabOperationShortcut(), "the next press drops the next, and one after has none to take");
    Drain();
    Check(w.store.folders.size() == 3 && w.store.folder_writes == writes, "the folders stay");
    // What another Profile's folder write left is not this window's to show, nor its folders this Profile's.
    D others_write;
    others_write.Set("folders", base::ListValue{});
    w.bar.TakeFolderWrite("Other", others_write);
    Check(w.bar.cached_folders_.size() == 3 && !w.bar.FindFolder("Other", "k", nullptr) &&
              w.bar.FindFolder("Default", "k", nullptr), "folders are kept and found per Profile");
  }
  {  // Where the store, another window or the window itself is not as the deleting window last saw them: a restore
     // not written (the disk, or no room left in the Profile's file) is still there to undo; a folder seen empty here
     // that holds something saved by now is not deleted unasked, by its redo or by its menu's Unpack; a Profile whose
     // folders are not read yet loses no redo; a UI library that cannot ask is not asked, and that redo alone is
     // dropped; a deletion answered after the window turned to another Profile is not said over that one.
    World w;
    w.bar.shell_view_ = std::make_unique<zan::ShellView>();
    const D empty = Params({{"id", "e"}, {"name", "Empty"}, {"spaceId", "s1"}});
    w.store.folders.Append(empty);
    w.bar.cached_folders_.Append(empty);
    Drain();
    const auto undo = [&] {
      auto entry = w.bar.tab_undo_stack_.Pop("Default");
      const bool asked = entry && w.bar.UndoDeleteFolder("Default", entry->delete_folder);
      Drain();
      return asked;
    };
    w.bar.DeleteFolderForUser("Default", "e", false, base::DoNothing());
    Drain();
    for (const char* not_written : {"disk_write_failed", "payload_too_large"}) {
      w.store.fail_restore = not_written;
      Check(undo() && w.store.folders.empty() && w.bar.cached_folders_.empty() &&
                w.bar.tab_undo_stack_.Size("Default") == 1 && w.bar.tab_undo_stack_.RedoSize("Default") == 0,
            "a restore not written: nothing back, nothing to redo, and the deletion still there to undo");
    }
    w.store.fail_restore.clear();
    Check(undo() && w.store.folders.size() == 1 && w.bar.cached_folders_.size() == 1 &&
              w.bar.tab_undo_stack_.Empty("Default") && w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "undone again, the folder is back");
    // Another window puts a subfolder in it, which this window has not read yet.
    w.store.folders.Append(Params({{"id", "e-sub"}, {"spaceId", "s1"}, {"parentId", "e"}}));
    const size_t toasts = w.bar.toasts.size();
    Check(w.bar.HandleRedoTabOperationShortcut(), "the redo of the folder seen empty is taken");
    Drain();
    Check(w.store.folders.size() == 2 && w.bar.toasts.size() == toasts && w.bar.tab_undo_stack_.Empty("Default") &&
              w.bar.shell_view_->asked == std::vector<std::string>{"confirmDeleteFolder all e"} &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "holding something saved by now, it is asked about and nothing is deleted");
    // (its menu's Unpack, `deleteFolder` with `onlyIfEmpty`, is refused as that redo is, and asked about in its place)
    w.bar.shell_view_->asked.clear();
    w.bar.Dispatch("deleteFolder", Params({{"id", "e"}, {"onlyIfEmpty", true}}));
    Drain();
    Check(w.bar.reply == "folder_not_empty" && w.store.folders.size() == 2 && w.bar.toasts.size() == toasts &&
              w.bar.tab_undo_stack_.Empty("Default") && w.bar.tab_undo_stack_.RedoSize("Default") == 1 &&
              w.bar.shell_view_->asked == std::vector<std::string>{"confirmDeleteFolder all e"},
          "its menu's Unpack: asked about, nothing deleted, and its redo left");
    // (a UI library that cannot ask about a folder the host names is not asked: once the window has read the
    // subfolder, the redo has no way to go and is dropped, the folder kept)
    zan::ZanInvarLoader::ForSidebar()->capabilities = 0;
    w.bar.shell_view_->asked.clear();
    Check(w.bar.HandleRedoTabOperationShortcut(), "seen empty still, its redo is tried again");
    Drain();
    Check(w.store.folders.size() == 2 && w.bar.shell_view_->asked.empty() &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 1, "refused again, with no dialog to ask in");
    w.bar.cached_folders_ = w.store.folders.Clone();
    const int writes = w.store.folder_writes;
    // (with a closed tab's redo under it, which that press must not run in its place)
    auto unaskable = w.bar.tab_undo_stack_.PopRedo("Default");
    zan::TabRedoEntry closed;
    closed.kind = zan::TabUndoOpKind::kCloseTab;
    closed.close_tab.tab_ids = {7};
    w.bar.tab_undo_stack_.PushRedo("Default", closed);
    w.bar.tab_undo_stack_.PushRedo("Default", *unaskable);
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.shell_view_->asked.empty() && w.bar.tab_redos == 0 &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "a library that cannot ask: the redo is dropped, and the one under it is not run in its place");
    Drain();
    Check(w.store.folders.size() == 2 && w.store.folder_writes == writes, "and the folder stays");
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_redos == 1 &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 0, "the redo under it is the next press's");
    zan::ZanInvarLoader::ForSidebar()->capabilities = ZAN_INVAR_CAP_FOLDER_DELETE_ASK;
    // A restore refused for what it is (its Profile's state gone) has nothing more to undo.
    w.bar.DeleteFolderForUser("Default", "e", false, base::DoNothing());
    Drain();
    w.store.fail_restore = "profile_not_found";
    Check(w.store.folders.empty() && undo() && w.store.folders.empty() && w.bar.tab_undo_stack_.Empty("Default") &&
              w.bar.tab_undo_stack_.RedoSize("Default") == 0, "a restore refused for good is not kept");
    w.store.fail_restore.clear();
    // The window turned to a Profile whose folders it has not read yet: its redo stays, and nothing is done.
    zan::TabRedoEntry again;
    again.kind = zan::TabUndoOpKind::kDeleteFolder;
    again.folder_id = "e";
    w.bar.tab_undo_stack_.PushRedo("Default", again);
    w.bar.cached_favorites_profile_id_.clear();
    const int writes_unread = w.store.folder_writes;
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "folders not read yet: the redo is kept");
    Drain();
    Check(w.store.folder_writes == writes_unread && w.bar.shell_view_->asked.empty(), "and nothing is asked or deleted");
    w.bar.cached_favorites_profile_id_ = "Default";
    // (nor where the read of them failed: an empty list that says nothing of the folder)
    w.bar.folders_loaded_for_profile_ = false;
    Check(w.bar.HandleRedoTabOperationShortcut() && w.bar.tab_undo_stack_.RedoSize("Default") == 1,
          "folders that could not be read: the redo is kept");
    Drain();
    Check(w.store.folder_writes == writes_unread && w.bar.shell_view_->asked.empty(), "and nothing is asked or deleted then");
    w.bar.folders_loaded_for_profile_ = true;
    w.bar.tab_undo_stack_.DropRedo("Default");
    // Deleted, and the window turned to another Profile before the store answered.
    w.store.folders.Append(empty);
    w.bar.cached_folders_ = w.store.folders.Clone();
    const size_t said = w.bar.toasts.size();
    w.bar.DeleteFolderForUser("Default", "e", false, base::DoNothing());
    w.bar.profile_id_ = "Other";
    w.bar.cached_favorites_profile_id_.clear();
    Drain();
    Check(w.store.folders.empty() && w.bar.toasts.size() == said && w.bar.tab_undo_stack_.Size("Default") == 1 &&
              w.bar.tab_undo_stack_.Empty("Other"),
          "answered after the window turned to another Profile: recorded under its own, and not said over the other");
    // (nor is one refused by then, for the saved link it holds, asked about over the other Profile)
    D held = Params({{"id", "h"}, {"spaceId", "s1"}});
    held.Set("items", base::ListValue{Params({{"id", "l1"}, {"url", "https://saved.test/"}})});
    w.store.folders.Append(held);
    w.bar.profile_id_ = "Default";
    w.bar.shell_view_->asked.clear();
    w.bar.Dispatch("deleteFolder", Params({{"id", "h"}, {"onlyIfEmpty", true}}));
    w.bar.profile_id_ = "Other";
    Drain();
    Check(w.bar.reply == "folder_not_empty" && w.store.folders.size() == 1 && w.bar.shell_view_->asked.empty(),
          "refused after the window turned to another Profile: kept, and not asked about over the other");
  }
  {  // A UI library from before `onlyIfEmpty` (it has no ZAN_INVAR_CAP_FOLDER_DELETE_ASK) names only the folder, for
     // its menu's Unpack as for a deletion it asked about: what this window last read of the folder stands in for what
     // that library saw. Read empty, it goes only while nothing is saved in it, and there is no dialog to ask in;
     // read holding something saved, it goes with its subfolders. What a library says is taken before that, and one
     // with the bit at its word.
    World w;
    w.bar.shell_view_ = std::make_unique<zan::ShellView>();
    zan::ZanInvarLoader::ForSidebar()->capabilities = 0;
    const D folder = Params({{"id", "f"}, {"name", "Seen empty"}, {"spaceId", "s1"}});
    const D sub = Params({{"id", "f-sub"}, {"spaceId", "s1"}, {"parentId", "f"}});
    const D other = Params({{"id", "o"}, {"spaceId", "s1"}});
    D linked = folder.Clone();
    linked.Set("items", base::ListValue{Params({{"id", "l1"}, {"url", "https://saved.test/"}})});
    const auto refused = [&](D named, const char* what) {
      w.bar.Dispatch("deleteFolder", std::move(named));
      Drain();
      Check(w.bar.reply == "folder_not_empty" && w.store.folders.size() == 2 && w.bar.shell_view_->asked.empty() &&
                w.bar.toasts.empty() && w.bar.tab_undo_stack_.Empty("Default"), what);
    };
    // Another window's undo puts its subfolder back, which this window has not read yet.
    w.bar.cached_folders_.Append(folder);
    w.store.folders.Append(folder);
    w.store.folders.Append(sub);
    refused(Params({{"id", "f"}}), "an older library's Unpack, a subfolder put back since: nothing deleted or asked");
    // (so with a link saved in it since, beside a folder of its own that the window has read)
    w.bar.cached_folders_.Append(other);
    w.store.folders.clear();
    w.store.folders.Append(linked);
    w.store.folders.Append(other);
    refused(Params({{"id", "f"}}), "an older library's Unpack, a link saved in it since: nothing deleted or asked");
    // (what a request says of the folder is taken before what the window has read of it, whatever its library)
    w.bar.cached_folders_ = w.store.folders.Clone();
    refused(Params({{"id", "f"}, {"onlyIfEmpty", true}}), "`onlyIfEmpty` is kept to without the bit as well");
    // Read holding the link, it was asked about in that library, or is its Settings' trash: it goes, and with the
    // subfolder put in it since, as the dialog's Delete of a library with the bit does.
    w.store.folders.Append(sub);
    w.bar.Dispatch("deleteFolder", Params({{"id", "f"}}));
    Drain();
    Check(w.bar.reply == "ok" && w.store.folders.size() == 1 && w.bar.toasts.size() == 1 &&
              w.bar.tab_undo_stack_.Size("Default") == 1 && w.bar.shell_view_->asked.empty(),
          "an older library's deletion of a folder read holding something saved goes with its subfolders");
    // Empty as read and as saved, its Unpack goes at once.
    w.store.folders.Append(folder);
    w.bar.cached_folders_ = w.store.folders.Clone();
    w.bar.Dispatch("deleteFolder", Params({{"id", "f"}}));
    Drain();
    Check(w.bar.reply == "ok" && w.store.folders.size() == 1 && w.bar.toasts.size() == 2,
          "an older library's Unpack of a folder still empty goes at once");
    // A library with the bit says `onlyIfEmpty` itself: naming only the folder is its dialog's Delete, whatever this
    // window has read of the folder.
    zan::ZanInvarLoader::ForSidebar()->capabilities = ZAN_INVAR_CAP_FOLDER_DELETE_ASK;
    w.store.folders.Append(folder);
    w.bar.cached_folders_ = w.store.folders.Clone();
    w.store.folders.Append(sub);
    w.bar.Dispatch("deleteFolder", Params({{"id", "f"}}));
    Drain();
    Check(w.bar.reply == "ok" && w.store.folders.size() == 1 && w.bar.toasts.size() == 3,
          "a library with the bit is taken at its word: no `onlyIfEmpty` is a deletion it asked about");
  }
  {  // Download commands carry download IDs, not tab IDs: OpenHeldBackPins must leave `id` intact and open 0 tabs.
    World w;
    w.Hold({Pin("a")});
    const int colliding_id = w.row["a"];
    for (const char* method : {"openDownloadItem", "showDownloadInFolder", "cancelDownload",
                               "pauseDownload", "resumeDownload"}) {
      D params = Params({{"id", colliding_id}});
      w.bar.OpenHeldBackPins(&w.browser, method, params);
      Check(*params.FindInt("id") == colliding_id && w.model.count() == 0,
            "download command keeps download id and opens 0 tabs");
    }
  }
  {  // createTab with pinned:true + folderId opens in-place pinned in folder, reuses live tab or held-back pin,
     // and plain createTab stays unpinned in Today.
    World w;
    w.bar.cached_folders_.Append(Params({{"id", "f1"}, {"name", "Docs"}, {"spaceId", "s2"}}));
    w.Tab("https://today.test/");
    // 1. Open saved folder item in place (inherits folder's spaceId "s2" when omitted).
    w.bar.Dispatch("createTab", Params({{"url", "https://guide.test/"}, {"pinned", true}, {"folderId", "f1"}}));
    Drain();
    Check(w.bar.reply == "ok" && w.model.count() == 2 && w.model.IsTabPinned(0), "opened in place as pinned tab");
    Check(w.model.active == 0 && w.At(0).space_id == "s2" && w.At(0).folder_id == "f1" &&
              w.At(0).pinned_url == "https://guide.test/", "placement set to folder f1 in space s2");
    Check(w.store.pins.size() == 1 && w.store.Said(w.At(0).pin_id, "folderId") == "f1" &&
              w.store.Said(w.At(0).pin_id, "spaceId") == "s2", "persisted as one pin in folder");
    // 2. Navigate away from pinned_url, activate Today tab, click same folder item again -> reuses live tab.
    w.model.GetWebContentsAt(0)->url = GURL("https://guide.test/subpage");
    w.model.ActivateTabAt(1);
    w.bar.Dispatch("createTab", Params({{"url", "https://guide.test/"}, {"pinned", true}, {"folderId", "f1"}}));
    Check(w.bar.reply == "ok" && w.model.count() == 2 && w.model.active == 0,
          "reuses existing live pinned tab without opening a second");
    // 3. Matching a held-back virtual pin row opens and activates that virtual row without creating a duplicate pin.
    w.Hold({Pin("h", "s2", "f1")});
    w.model.ActivateTabAt(1);
    w.bar.Dispatch("createTab",
                   Params({{"url", "https://h.test/"}, {"pinned", true}, {"folderId", "f1"}, {"spaceId", "s2"}}));
    Drain();
    Check(w.bar.reply == "ok" && w.model.count() == 3 && w.model.IsTabPinned(w.model.active) &&
              w.At(w.model.active).pin_id == "h" && w.store.pins.size() == 2,
          "reuses held-back pin without creating duplicate pin record");
    // 4. Plain createTab (no pinned, no folderId) still opens unpinned in Today.
    w.bar.Dispatch("createTab", Params({{"url", "https://plain.test/"}}));
    Check(w.bar.reply == "ok" && w.model.count() == 4 && !w.model.IsTabPinned(w.model.active) &&
              w.model.GetWebContentsAt(w.model.active)->url.spec() == "https://plain.test/",
          "plain createTab stays unpinned in Today");
  }
  {  // P1/P2 review regressions: trailing-slash-less URL normalization, folder spaceId override,
     // deterministic concurrent pin ID across two windows, and open_failed when AddAndReturnTabAt returns nullptr.
    World w;
    w.bar.cached_folders_.Append(Params({{"id", "f1"}, {"name", "Docs"}, {"spaceId", "s2"}}));
    w.Tab("https://today.test/");
    // 1. Legacy cached pin without trailing slash ("https://h.test") is reused by "https://h.test/".
    D legacy_pin = Params({{"id", "legacy-h"}, {"url", "https://h.test"}, {"spaceId", "s2"},
                           {"folderId", "f1"}, {"title", "H"}});
    w.Hold({legacy_pin});
    w.bar.Dispatch("createTab",
                   Params({{"url", "https://h.test/"}, {"pinned", true}, {"folderId", "f1"}, {"spaceId", "s1"}}));
    Drain();
    Check(w.bar.reply == "ok" && w.model.count() == 2 && w.At(0).pin_id == "legacy-h" &&
              w.At(0).space_id == "s2" && w.store.pins.size() == 1,
          "trailing-slash-less held-back pin reused even when request sends stale spaceId s1");
    // 2. Navigated live tab whose legacy pinned_url lacks trailing slash is reused by "https://h.test/".
    w.At(0).pinned_url = "https://h.test";
    w.model.GetWebContentsAt(0)->url = GURL("https://h.test/subpage");
    w.model.ActivateTabAt(1);
    w.bar.Dispatch("createTab",
                   Params({{"url", "https://h.test/"}, {"pinned", true}, {"folderId", "f1"}, {"spaceId", "s1"}}));
    Check(w.bar.reply == "ok" && w.model.count() == 2 && w.model.active == 0,
          "navigated live tab with legacy slash-less pinned_url is reused");
    // 3. Stale spaceId "s1" is overridden by valid folder f1's authoritative spaceId "s2" on fresh open.
    w.bar.Dispatch("createTab",
                   Params({{"url", "https://fresh.test"}, {"pinned", true}, {"folderId", "f1"}, {"spaceId", "s1"}}));
    Drain();
    Check(w.bar.reply == "ok" && w.model.count() == 3 && w.At(w.model.active).space_id == "s2" &&
              w.At(w.model.active).folder_id == "f1" && w.At(w.model.active).pinned_url == "https://fresh.test/",
          "folder spaceId s2 overrides stale request spaceId s1");
    // 4. AddAndReturnTabAt returning nullptr replies open_failed and creates 0 new pins.
    const size_t pins_before = w.store.pins.size();
    chrome::g_fail_next_add = true;
    w.bar.Dispatch("createTab",
                   Params({{"url", "https://fail.test/"}, {"pinned", true}, {"folderId", "f1"}, {"spaceId", "s2"}}));
    Drain();
    Check(w.bar.reply == "open_failed" && w.store.pins.size() == pins_before,
          "null AddAndReturnTabAt returns open_failed with 0 new pins");
  }
  {  // Concurrent creation in two windows of the same Profile produces one deterministic pin ID.
    World a;
    TabStripModel model_b;
    BrowserWindowInterface browser_b;
    browser_b.model = &model_b;
    zan::ZanInvarSidebar bar_b{&browser_b};
    bar_b.next_tab = 300;
    D fld = Params({{"id", "f1"}, {"name", "Docs"}, {"spaceId", "s2"}});
    a.bar.cached_folders_.Append(fld.Clone());
    bar_b.cached_folders_.Append(std::move(fld));
    chrome::g_sidebar = &a.bar;
    a.bar.Dispatch("createTab",
                   Params({{"url", "https://shared.test"}, {"pinned", true}, {"folderId", "f1"}, {"spaceId", "s2"}}));
    chrome::g_sidebar = &bar_b;
    bar_b.Dispatch("createTab",
                   Params({{"url", "https://shared.test/"}, {"pinned", true}, {"folderId", "f1"}, {"spaceId", "s2"}}));
    Drain();
    const std::string pid_a = a.At(0).pin_id;
    const std::string pid_b = bar_b.FindTabPlacement("Default", model_b.GetWebContentsAt(0)->id)->pin_id;
    Check(!pid_a.empty() && pid_a == pid_b && a.store.pins.size() == 1,
          "two windows concurrently opening same s2/f1 URL converge on one deterministic pin ID");
  }
  std::printf("PINNED_ROWS_PASS %d\n", g_checks);
}
"""

if __name__ == "__main__":
    compile_and_run(HARNESS, "pinned_rows_host_test")
