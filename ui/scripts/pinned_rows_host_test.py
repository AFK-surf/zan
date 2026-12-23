#!/usr/bin/env python3
"""Production C++20 host test of the Profile's pins in a window: rows with no tab opened by what is asked of them,
moves past the strip's end, unloading a wandered pin, a refused write, a deleted Space brought back, and two Profiles
with the same pages pinned.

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
                      "void ZanInvarSidebar::OnSpaceDeletedByUser(")
PINS += extract_slice(CC, "void ZanInvarSidebar::OnDeletedSpaceRestored(", "void ZanInvarSidebar::OnTabWillBeRemoved(")
RPCS = "".join(extract_braced(CC, f'if (method == "{m}")') for m in ("createTab", "moveTab", "setTabPinned", "unloadTab"))
# (what a tab gone from the strip does to its pin)
REMOVED = extract_slice(CC, "if (p_it != tab_placements_by_profile_.end()) {\n        // A pin closed",
                        "p_it->second.erase(tid);\n", include_end=True) + "}"

READ = extract_braced(CC, 'if (const base::ListValue* pins = prof->FindList("pinnedTabs"))')

HARNESS = stubs.STD_INCLUDES + r"""
#include <array>
#include <span>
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
namespace base {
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
    Entry e = std::move(tabs[static_cast<size_t>(i)]);
    tabs.erase(tabs.begin() + i);
    e.pinned = pinned;
    tabs.insert(tabs.begin() + IndexOfFirstNonPinnedTab(), std::move(e));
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
  using WriteCallback = std::function<void(bool, uint64_t, std::string, base::DictValue)>;
  base::ListValue pins;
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

struct ShellView {
  void DismissActionToast() {}
  void HandleBrowserShortcut(const char*) {}
};
struct NavResolution { GURL url; };
NavResolution ResolveNavUrl(Profile*, const std::string& raw) { return {GURL(raw)}; }
void SaveWindowSpace(BrowserWindowInterface*, const std::string&) {}
}  // namespace zan
namespace chrome {
void AddTabAt(BrowserWindowInterface*, const GURL&, int, bool);
}  // namespace chrome
namespace zan {

struct ZanInvarSidebar {
""" + extract_braced(HEADER, "  struct TabPlacement") + r""";
  BrowserWindowInterface* browser;
  int next_tab = 100;
  std::string rehome;  // The Space a tab of none is put in.
  int pushes = 0, saves = 0;
  std::string reply;
  std::string active_space_id_ = "s1";
  std::string profile_id_ = "Default", cached_favorites_profile_id_ = profile_id_;
  bool folders_loaded_for_profile_ = true;
  bool pin_sync_scheduled_ = false;
  bool suppress_background_tab_toast_ = false;
  int suppress_close_tab_undo_depth_ = 0;
  base::ListValue cached_spaces_, cached_folders_, cached_pins_;
  mutable std::set<int> held_back_rows_;
  std::map<int, int> opened_pin_rows_;
  std::map<std::string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  std::unique_ptr<ShellView> shell_view_;
  TabUndoStack tab_undo_stack_;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};

  explicit ZanInvarSidebar(BrowserWindowInterface* b) : browser(b) {}
  BrowserWindowInterface* GetActiveBrowser() const { return browser; }
  std::string GetActiveProfileId() const { return profile_id_; }
  std::string EffectiveSpaceId(const base::ListValue*) const { return active_space_id_; }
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
  void Reply(int, uint64_t, bool ok, base::Value value) {
    reply = ok ? "ok" : value.GetString();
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
  void OnDeletedSpaceRestored(const std::string&, DeleteSpaceUndoRecord, const base::DictValue&);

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
    store.refuse = false;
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
