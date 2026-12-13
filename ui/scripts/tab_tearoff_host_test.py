#!/usr/bin/env python3
"""Production C++20 host test of Tab Tear-off RPCs (`detachTabToNewWindow`,
`moveTabToWindow`), `BuildOtherWindowsList`, and lifecycle refresh.

Extracts and compiles the real production `ZanTabBatchStripWatch`,
`ZanSnapshotBatchGuard`, `BuildOtherWindowsList`, `HandleDetachTabToNewWindow`,
`HandleMoveTabToWindow`, `NotifyOtherSidebarsWindowListChanged`, and dispatch
from `zan_invar_sidebar.cc` under -Wall -Wextra -Werror -Wunsafe-buffer-usage
(and ASan/UBSan on macOS/Linux).
Evidence tier: Mock host (production sidebar methods; no Chromium).
"""

import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SIDEBAR_CC = (
    ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc"
).read_text(encoding="utf-8")


def take(src: str, start: str, end: str) -> str:
    i = src.index(start)
    j = src.index(end, i)
    return src[i:j]


DISPATCH = take(
    SIDEBAR_CC,
    '  if (method == "detachTabToNewWindow") {',
    '  if (method == "pairSplitTabs") {',
)
GUARD_IMPL = take(
    SIDEBAR_CC,
    "// Whether the strip a batch runs on still stands",
    "zan::SplitDragTabState ZanInvarSidebar::ReadSplitDragTabState",
)
TEAROFF_IMPL = take(
    SIDEBAR_CC,
    "// Tab Tear-off (`detachTabToNewWindow`",
    "\n}  // namespace zan",
)

HARNESS = (
    r"""
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "chrome/browser/ui/zan/zan_profile_gate.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"
#include "chrome/browser/ui/zan/zan_tab_tearoff_policy.h"

namespace {
int g_checks = 0;
void Check(bool ok, const char* msg) {
  ++g_checks;
  if (!ok) {
    std::cerr << "TAB_TEAROFF_HOST_FAIL: " << msg << "\n";
    std::exit(1);
  }
}
}  // namespace

#define FROM_HERE 0

namespace base {
struct Value;

struct ListValue {
  std::vector<Value> items;
  size_t size() const;
  bool empty() const;
  void Append(Value v);
  const Value& operator[](size_t i) const;
  const std::vector<Value>& vec() const { return items; }
  std::vector<Value>::iterator begin();
  std::vector<Value>::iterator end();
  std::vector<Value>::const_iterator begin() const;
  std::vector<Value>::const_iterator end() const;
};

struct DictValue {
  std::map<std::string, std::shared_ptr<Value>> m;
  const Value* Find(const std::string& k) const;
  const std::string* FindString(const std::string& k) const;
  std::optional<bool> FindBool(const std::string& k) const;
  std::optional<int> FindInt(const std::string& k) const;
  void Set(const std::string& k, Value v);
};

struct Value {
  std::variant<std::monostate, int, bool, std::string, DictValue, ListValue> v;
  Value() = default;
  Value(int i) : v(i) {}
  Value(bool b) : v(b) {}
  Value(std::string s) : v(std::move(s)) {}
  Value(const char* s) : v(std::string(s)) {}
  Value(DictValue d) : v(std::move(d)) {}
  Value(ListValue l) : v(std::move(l)) {}
  bool is_none() const { return std::holds_alternative<std::monostate>(v); }
  bool is_int() const { return std::holds_alternative<int>(v); }
  bool is_bool() const { return std::holds_alternative<bool>(v); }
  bool is_string() const { return std::holds_alternative<std::string>(v); }
  int GetInt() const { return std::get<int>(v); }
  bool GetBool() const { return std::get<bool>(v); }
  const std::string& GetString() const { return std::get<std::string>(v); }
  const DictValue* GetIfDict() const { return std::get_if<DictValue>(&v); }
  const ListValue* GetIfList() const { return std::get_if<ListValue>(&v); }
};

size_t ListValue::size() const { return items.size(); }
bool ListValue::empty() const { return items.empty(); }
void ListValue::Append(Value v) { items.push_back(std::move(v)); }
const Value& ListValue::operator[](size_t i) const { return items[i]; }
std::vector<Value>::iterator ListValue::begin() { return items.begin(); }
std::vector<Value>::iterator ListValue::end() { return items.end(); }
std::vector<Value>::const_iterator ListValue::begin() const {
  return items.begin();
}
std::vector<Value>::const_iterator ListValue::end() const {
  return items.end();
}
const Value* DictValue::Find(const std::string& k) const {
  auto it = m.find(k);
  return it == m.end() ? nullptr : it->second.get();
}
const std::string* DictValue::FindString(const std::string& k) const {
  auto it = m.find(k);
  return it == m.end() ? nullptr : std::get_if<std::string>(&it->second->v);
}
std::optional<bool> DictValue::FindBool(const std::string& k) const {
  auto it = m.find(k);
  if (it == m.end()) return std::nullopt;
  if (auto* b = std::get_if<bool>(&it->second->v)) return *b;
  return std::nullopt;
}
std::optional<int> DictValue::FindInt(const std::string& k) const {
  auto it = m.find(k);
  if (it == m.end()) return std::nullopt;
  if (auto* i = std::get_if<int>(&it->second->v)) return *i;
  return std::nullopt;
}
void DictValue::Set(const std::string& k, Value v) {
  m[k] = std::make_shared<Value>(std::move(v));
}

std::string UTF16ToUTF8(const std::u16string& s) {
  std::string out;
  out.reserve(s.size());
  for (char16_t c : s) out.push_back(static_cast<char>(c));
  return out;
}

struct OneShotTimer {
  bool running = false;
  bool IsRunning() const { return running; }
  void Stop() { running = false; }
};

template <class T>
struct WeakPtr {
  std::shared_ptr<T*> slot;
  explicit operator bool() const { return slot && *slot != nullptr; }
  T* get() const { return slot ? *slot : nullptr; }
  T* operator->() const { return get(); }
};

template <class T>
struct WeakPtrFactory {
  std::shared_ptr<T*> slot;
  explicit WeakPtrFactory(T* p) : slot(std::make_shared<T*>(p)) {}
  ~WeakPtrFactory() { *slot = nullptr; }
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{slot}; }
};

template <class Fn, class Arg>
auto BindOnce(Fn&& fn, Arg&& arg) {
  return [f = std::forward<Fn>(fn),
          a = std::forward<Arg>(arg)]() mutable { f(std::move(a)); };
}

struct SequencedTaskRunner {
  std::vector<std::function<void()>> queue;
  static bool enabled;
  static SequencedTaskRunner* GetCurrentDefault() {
    static SequencedTaskRunner r;
    return &r;
  }
  static bool HasCurrentDefault() { return enabled; }
  void PostTask(int, std::function<void()> cb) {
    queue.push_back(std::move(cb));
  }
  void Drain() {
    while (!queue.empty()) {
      auto copy = std::move(queue);
      queue.clear();
      for (auto& cb : copy) cb();
    }
  }
};
bool SequencedTaskRunner::enabled = true;

}  // namespace base

struct GURL {
  std::string s;
  GURL() = default;
  explicit GURL(std::string v) : s(std::move(v)) {}
};

namespace content {
struct WebContents {
  int id = 0;
  std::u16string title;
  bool placeholder = false;
  const std::u16string& GetTitle() const { return title; }
};
}  // namespace content

namespace sessions {
struct SessionID {
  int v = -1;
  int id() const { return v; }
};
struct SessionTabHelper {
  static SessionID IdForTab(content::WebContents* wc) {
    return SessionID{wc ? wc->id : -1};
  }
};
}  // namespace sessions

namespace split_tabs {
struct SplitTabId {
  std::string s;
  std::string ToString() const { return s; }
  bool operator==(const SplitTabId& o) const { return s == o.s; }
};
}  // namespace split_tabs

class TabStripModel;
class TabStripModelObserver {
 public:
  virtual ~TabStripModelObserver();
  virtual void OnTabStripModelDestroyed(TabStripModel*) {}
  TabStripModel* watched_ = nullptr;
};

struct Profile {
  std::string id = "Default";
  bool otr = false;
  bool guest = false;
  bool allow_window_creation = true;
};

class TabStripModel {
 public:
  struct Entry {
    std::unique_ptr<content::WebContents> wc;
    bool pinned = false;
    std::string split;
  };
  std::vector<Entry> tabs;
  int active = 0;
  std::vector<TabStripModelObserver*> observers;
  std::function<void()> on_change;
  std::function<void(const std::string&)> on_remove_split;
  std::vector<std::string> removed_splits;

  ~TabStripModel() {
    auto copy = observers;
    for (auto* o : copy) {
      o->OnTabStripModelDestroyed(this);
      o->watched_ = nullptr;
    }
  }
  void AddObserver(TabStripModelObserver* o) {
    observers.push_back(o);
    o->watched_ = this;
  }
  void RemoveObserver(TabStripModelObserver* o) {
    observers.erase(std::remove(observers.begin(), observers.end(), o),
                    observers.end());
  }

  int count() const { return static_cast<int>(tabs.size()); }
  bool empty() const { return tabs.empty(); }
  int active_index() const { return active; }
  content::WebContents* GetWebContentsAt(int i) const {
    return tabs[static_cast<size_t>(i)].wc.get();
  }
  content::WebContents* GetActiveWebContents() const {
    return (active >= 0 && active < count()) ? GetWebContentsAt(active) : nullptr;
  }
  bool IsTabPinned(int i) const { return tabs[static_cast<size_t>(i)].pinned; }
  std::optional<split_tabs::SplitTabId> GetSplitForTab(int i) const {
    const std::string& s = tabs[static_cast<size_t>(i)].split;
    if (s.empty()) return std::nullopt;
    return split_tabs::SplitTabId{s};
  }
  void RemoveSplit(const split_tabs::SplitTabId& sid) {
    removed_splits.push_back(sid.s);
    for (auto& e : tabs) {
      if (e.split == sid.s) e.split.clear();
    }
    if (auto cb = on_change) cb();
    if (auto cb = on_remove_split) cb(sid.s);
  }
};

TabStripModelObserver::~TabStripModelObserver() {
  if (watched_) watched_->RemoveObserver(this);
}

struct MockBrowserProcess {
  bool shutting_down = false;
  bool IsShuttingDown() const { return shutting_down; }
};
MockBrowserProcess g_mock_browser_process;
MockBrowserProcess* g_browser_process = &g_mock_browser_process;

struct MockBaseWindow {
  int shows = 0;
  int activates = 0;
  int closes = 0;
  void Show() { ++shows; }
  void Activate() { ++activates; }
  void Close() { ++closes; }
};

struct BrowserWindowInterface {
  enum Type { TYPE_NORMAL = 0, TYPE_POPUP = 1 };
  enum class CreationStatus { kOk = 0, kErrorProfileUnsuitable = 1 };

  Type type = TYPE_NORMAL;
  Profile* profile = nullptr;
  TabStripModel* model = nullptr;
  MockBaseWindow window;
  bool has_window = true;
  bool is_member = false;
  bool closing = false;
  bool delete_scheduled = false;
  base::WeakPtrFactory<BrowserWindowInterface> weak_factory{this};

  Type GetType() const { return type; }
  Profile* GetProfile() const { return profile; }
  TabStripModel* GetTabStripModel() const { return model; }
  MockBaseWindow* GetWindow() { return has_window ? &window : nullptr; }
  base::WeakPtr<BrowserWindowInterface> GetWeakPtr() {
    return weak_factory.GetWeakPtr();
  }
};

struct UnloadController {
  bool closing = false;
  bool delete_scheduled = false;
  bool is_attempting_to_close_browser() const { return closing; }
  bool is_delete_scheduled() const { return delete_scheduled; }
  static const UnloadController* From(BrowserWindowInterface* b) {
    static thread_local UnloadController uc;
    if (!b) return nullptr;
    uc.closing = b->closing;
    uc.delete_scheduled = b->delete_scheduled;
    return &uc;
  }
};

struct BrowserCollection {
  enum class Order { kActivation };
};

struct GlobalBrowserCollection {
  std::vector<BrowserWindowInterface*> browsers;
  static GlobalBrowserCollection* GetInstance() {
    static GlobalBrowserCollection inst;
    return &inst;
  }
  template <class Fn>
  void ForEach(Fn&& fn, BrowserCollection::Order) {
    for (auto* b : browsers) {
      if (!fn(b)) break;
    }
  }
};

struct BrowserWindowCreateParams {
  Profile* profile = nullptr;
  bool from_user_gesture = false;
  BrowserWindowCreateParams(Profile* p, bool g)
      : profile(p), from_user_gesture(g) {}
};

BrowserWindowInterface::CreationStatus GetBrowserWindowCreationStatusForProfile(
    Profile& p) {
  return p.allow_window_creation
             ? BrowserWindowInterface::CreationStatus::kOk
             : BrowserWindowInterface::CreationStatus::kErrorProfileUnsuitable;
}

std::function<BrowserWindowInterface*(BrowserWindowCreateParams)>
    g_create_browser_window;
BrowserWindowInterface* CreateBrowserWindow(BrowserWindowCreateParams p) {
  return g_create_browser_window ? g_create_browser_window(std::move(p))
                                 : nullptr;
}

namespace chrome {
std::function<void(BrowserWindowInterface*, BrowserWindowInterface*,
                   const std::vector<int>&)>
    g_on_move_tabs;

void MoveTabsToExistingWindow(BrowserWindowInterface* src,
                              BrowserWindowInterface* dst,
                              const std::vector<int>& indices) {
  if (g_on_move_tabs) {
    g_on_move_tabs(src, dst, indices);
    return;
  }
  TabStripModel* sm = src->GetTabStripModel();
  TabStripModel* dm = dst->GetTabStripModel();
  // Verify no partial split is being detached!
  std::set<int> idx_set(indices.begin(), indices.end());
  for (int idx : indices) {
    const std::string& sp = sm->tabs[static_cast<size_t>(idx)].split;
    if (!sp.empty()) {
      for (int k = 0; k < sm->count(); ++k) {
        if (sm->tabs[static_cast<size_t>(k)].split == sp) {
          Check(idx_set.contains(k),
                "MoveTabsToExistingWindow received partial split!");
        }
      }
    }
  }
  // Extract in reverse order so indices stay valid, then append in order.
  std::vector<TabStripModel::Entry> moved;
  for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
    moved.insert(moved.begin(), std::move(sm->tabs[static_cast<size_t>(*it)]));
    sm->tabs.erase(sm->tabs.begin() + *it);
  }
  for (auto& e : moved) {
    dm->tabs.push_back(std::move(e));
  }
  if (!dm->tabs.empty()) dm->active = dm->count() - 1;
  if (sm->active >= sm->count()) sm->active = std::max(0, sm->count() - 1);
  if (dst->GetWindow()) dst->GetWindow()->Show();
  if (sm->on_change) sm->on_change();
  if (dm->on_change) dm->on_change();
}
}  // namespace chrome

namespace zan {

bool IsEmptyPlaceholderTab(content::WebContents* wc) {
  return wc && wc->placeholder;
}

bool IsMemberBrowser(BrowserWindowInterface* b) { return b && b->is_member; }

std::map<BrowserWindowInterface*, std::string>& SavedWindowSpaces() {
  static std::map<BrowserWindowInterface*, std::string> m;
  return m;
}
void SaveWindowSpace(BrowserWindowInterface* b, const std::string& space_id) {
  if (b) SavedWindowSpaces()[b] = space_id;
}

struct TabPlacement {
  std::string space_id;
  std::string folder_id;
  std::string pinned_url;
  std::string essential_id;
};

class ZanWindowGroup {
 public:
  BrowserWindowInterface* host_ = nullptr;
  Profile* active_profile_ = nullptr;
  std::map<Profile*, BrowserWindowInterface*> members_;
  std::function<bool(Profile*)> on_show_profile;
  int show_profile_calls = 0;

  Profile* active_profile() const { return active_profile_; }
  BrowserWindowInterface* active_member() const {
    if (!active_profile_ || (host_ && active_profile_ == host_->GetProfile())) {
      return nullptr;
    }
    auto it = members_.find(active_profile_);
    return it == members_.end() ? nullptr : it->second;
  }
  std::vector<std::pair<Profile*, BrowserWindowInterface*>>
  GetSurvivingMembers() const {
    std::vector<std::pair<Profile*, BrowserWindowInterface*>> out;
    for (const auto& [p, m] : members_) {
      if (p && m) out.emplace_back(p, m);
    }
    return out;
  }
  bool ShowProfile(Profile* p, const GURL&) {
    ++show_profile_calls;
    if (on_show_profile && !on_show_profile(p)) return false;
    active_profile_ = p;
    return true;
  }
};

class ZanWindowGroupManager {
 public:
  std::map<BrowserWindowInterface*, ZanWindowGroup*> groups;
  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager mgr;
    return &mgr;
  }
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface* host) const {
    auto it = groups.find(host);
    return it == groups.end() ? nullptr : it->second;
  }
};

class ZanInvarSidebar;

std::map<BrowserWindowInterface*, ZanInvarSidebar*>& LiveSidebarsByHost() {
  static std::map<BrowserWindowInterface*, ZanInvarSidebar*> m;
  return m;
}

ZanInvarSidebar* FindSidebarForBrowser(BrowserWindowInterface* browser);

class ZanInvarSidebar {
 public:
  friend class ZanSnapshotBatchGuard;
  BrowserWindowInterface* browser_ = nullptr;
  std::string window_id_;
  bool attached_to_host_view_ = true;
  int32_t surface_id_ = 1;
  std::string active_space_id_ = "s1";
  std::map<std::string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  zan::SnapshotBatch snapshot_batch_;
  base::OneShotTimer snapshot_coalesce_timer_;
  int pushes = 0;
  int coalesced_schedules = 0;
  bool replied = false;
  bool last_ok = false;
  base::Value last_val;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};

  ZanInvarSidebar(BrowserWindowInterface* b, std::string wid)
      : browser_(b), window_id_(std::move(wid)) {
    if (browser_) {
      LiveSidebarsByHost()[browser_] = this;
      NotifyOtherSidebarsWindowListChanged(browser_->GetProfile(), true);
    }
  }
  ~ZanInvarSidebar() {
    if (browser_) {
      LiveSidebarsByHost().erase(browser_);
      NotifyOtherSidebarsWindowListChanged(nullptr, true);
    }
  }

  const std::string& window_id() const { return window_id_; }
  bool IsAttached() const { return attached_to_host_view_ && surface_id_ > 0; }
  BrowserWindowInterface* GetActiveBrowser() const {
    if (!browser_) return nullptr;
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      if (ZanWindowGroup* g = mgr->GetGroupForHost(browser_)) {
        if (BrowserWindowInterface* m = g->active_member()) return m;
      }
    }
    return browser_;
  }
  std::string GetActiveProfileId() const {
    auto* a = GetActiveBrowser();
    return (a && a->GetProfile()) ? a->GetProfile()->id : std::string();
  }
  std::optional<int> FindTabIndexById(TabStripModel* m, int id) const {
    if (!m || id <= 0) return std::nullopt;
    for (int i = 0; i < m->count(); ++i) {
      if (m->GetWebContentsAt(i) && m->GetWebContentsAt(i)->id == id) return i;
    }
    return std::nullopt;
  }
  void PushSnapshot() {
    if (snapshot_batch_.Hold()) return;
    snapshot_coalesce_timer_.Stop();
    ++pushes;
  }
  void ScheduleCoalescedSnapshot() {
    ++coalesced_schedules;
    snapshot_coalesce_timer_.running = true;
  }
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    replied = true;
    last_ok = ok;
    last_val = v;
  }

  base::ListValue BuildOtherWindowsList() const;
  void HandleDetachTabToNewWindow(TabStripModel* model,
                                  const base::DictValue& params,
                                  int32_t reply_surface_id,
                                  uint64_t req_id);
  void HandleMoveTabToWindow(TabStripModel* model,
                             const base::DictValue& params,
                             int32_t reply_surface_id,
                             uint64_t req_id);
  void NotifyOtherSidebarsWindowListChanged(Profile* profile,
                                            bool exclude_self = true);

  void Dispatch(TabStripModel* model,
                const std::string& method,
                const base::DictValue& params) {
    replied = false;
    last_ok = false;
    last_val = base::Value();
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
"""
    + DISPATCH
    + r"""
  }
};

ZanInvarSidebar* FindSidebarForBrowser(BrowserWindowInterface* browser) {
  if (!browser) return nullptr;
  auto& map = LiveSidebarsByHost();
  if (auto it = map.find(browser); it != map.end()) return it->second;
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    for (const auto& [host, sb] : map) {
      if (ZanWindowGroup* g = mgr->GetGroupForHost(host);
          g && g->active_member() == browser) {
        return sb;
      }
    }
  }
  return nullptr;
}

"""
    + GUARD_IMPL
    + "\n"
    + TEAROFF_IMPL
    + r"""

}  // namespace zan

struct MockWindow {
  std::unique_ptr<TabStripModel> model = std::make_unique<TabStripModel>();
  std::unique_ptr<BrowserWindowInterface> browser =
      std::make_unique<BrowserWindowInterface>();
  std::unique_ptr<zan::ZanInvarSidebar> sidebar;

  MockWindow(Profile* profile, std::string wid, bool register_global = true) {
    browser->profile = profile;
    browser->model = model.get();
    sidebar = std::make_unique<zan::ZanInvarSidebar>(browser.get(),
                                                     std::move(wid));
    model->on_change = [this]() {
      if (sidebar) sidebar->PushSnapshot();
    };
    if (register_global) {
      GlobalBrowserCollection::GetInstance()->browsers.push_back(browser.get());
    }
  }

  ~MockWindow() {
    auto& bs = GlobalBrowserCollection::GetInstance()->browsers;
    bs.erase(std::remove(bs.begin(), bs.end(), browser.get()), bs.end());
  }

  void AddTab(int id, std::u16string title, bool placeholder = false,
              bool pinned = false, std::string split = "",
              std::string space_id = "s1", std::string folder_id = "",
              std::string essential_id = "") {
    auto wc = std::make_unique<content::WebContents>();
    wc->id = id;
    wc->title = std::move(title);
    wc->placeholder = placeholder;
    model->tabs.push_back(
        TabStripModel::Entry{std::move(wc), pinned, std::move(split)});
    if (sidebar && browser->profile) {
      sidebar->tab_placements_by_profile_[browser->profile->id][id] =
          zan::TabPlacement{std::move(space_id), std::move(folder_id), "",
                            std::move(essential_id)};
    }
  }
};

void ResetGlobals() {
  GlobalBrowserCollection::GetInstance()->browsers.clear();
  zan::LiveSidebarsByHost().clear();
  zan::ZanWindowGroupManager::GetInstance()->groups.clear();
  zan::GlobalTabPlacementHandoff().ClearAll();
  zan::SavedWindowSpaces().clear();
  base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
  g_mock_browser_process.shutting_down = false;
  g_create_browser_window = nullptr;
  chrome::g_on_move_tabs = nullptr;
}

int main() {
  // 1. BuildOtherWindowsList: activation order, Profile/OTR isolation, closing,
  //    placeholder title fallback, and ZanWindowGroup member resolution.
  {
    ResetGlobals();
    Profile p1{"Default", false, false, true};
    Profile p2{"Profile 2", false, false, true};
    Profile p_otr{"Default", true, false, true};

    MockWindow w1(&p1, "w1");
    w1.AddTab(1, u"Tab 1");
    MockWindow w2(&p1, "w2");
    w2.AddTab(2, u"Work Docs");
    w2.AddTab(3, u"Placeholder", /*placeholder=*/true);
    MockWindow w3(&p1, "w3");
    w3.AddTab(4, u"", /*placeholder=*/true);  // 0 real tabs -> "Zan Window"
    MockWindow w_closing(&p1, "w-closing");
    w_closing.browser->closing = true;
    w_closing.AddTab(5, u"Closing");
    MockWindow w_p2(&p2, "w-p2");
    w_p2.AddTab(6, u"Other Profile");
    MockWindow w_otr(&p_otr, "w-otr");
    w_otr.AddTab(7, u"Incognito");
    MockWindow w_otr2(&p_otr, "w-otr2");
    w_otr2.AddTab(8, u"Incognito 2");

    // Host w_group has host profile p2, with surviving member for p1!
    MockWindow w_group(&p2, "w-group");
    w_group.AddTab(9, u"P2 Host Tab");
    TabStripModel member_model;
    auto mwc = std::make_unique<content::WebContents>();
    mwc->id = 10;
    mwc->title = u"P1 Member Tab";
    member_model.tabs.push_back(TabStripModel::Entry{std::move(mwc), false, ""});
    BrowserWindowInterface member_browser;
    member_browser.profile = &p1;
    member_browser.model = &member_model;
    member_browser.is_member = true;
    GlobalBrowserCollection::GetInstance()->browsers.push_back(&member_browser);
    zan::ZanWindowGroup grp;
    grp.host_ = w_group.browser.get();
    grp.active_profile_ = &p2;
    grp.members_[&p1] = &member_browser;
    zan::ZanWindowGroupManager::GetInstance()->groups[w_group.browser.get()] = &grp;

    base::ListValue list = w1.sidebar->BuildOtherWindowsList();
    Check(list.size() == 3, "w1 sees w2, w3, and w-group (member p1)");
    Check(*list[0].GetIfDict()->FindString("windowId") == "w2" &&
              *list[0].GetIfDict()->FindString("title") == "Work Docs" &&
              *list[0].GetIfDict()->FindInt("tabCount") == 1,
          "w2 entry has real title and real tab count");
    Check(*list[1].GetIfDict()->FindString("windowId") == "w3" &&
              *list[1].GetIfDict()->FindString("title") == "Zan Window" &&
              *list[1].GetIfDict()->FindInt("tabCount") == 0,
          "w3 placeholder-only falls back to 'Zan Window' with tabCount 0");
    Check(*list[2].GetIfDict()->FindString("windowId") == "w-group" &&
              *list[2].GetIfDict()->FindString("title") == "P1 Member Tab" &&
              *list[2].GetIfDict()->FindInt("tabCount") == 1,
          "w-group exposes p1 member title and tabCount");

    // OTR window only sees same OTR Profile* window.
    base::ListValue otr_list = w_otr.sidebar->BuildOtherWindowsList();
    Check(otr_list.size() == 1 &&
              *otr_list[0].GetIfDict()->FindString("windowId") == "w-otr2",
          "OTR window only sees sibling OTR window");
  }

  // 2. detachTabToNewWindow: only_tab, creation blocked/failed, partial split
  //    pre-break, full split preserved, placement handoff normalization.
  {
    ResetGlobals();
    Profile p1{"Default", false, false, true};
    MockWindow w1(&p1, "w1");
    MockWindow w_other(&p1, "w-other");
    w_other.AddTab(99, u"Other");
    base::SequencedTaskRunner::GetCurrentDefault()->Drain();
    w_other.sidebar->coalesced_schedules = 0;

    w1.AddTab(10, u"A", false, true, "sp-1", "s2", "folder-1", "ess-1");
    w1.AddTab(20, u"B", false, true, "sp-1", "s2", "folder-1", "");
    w1.AddTab(30, u"C", false, false, "", "s1", "", "");

    // Malformed params rejected.
    base::DictValue bad;
    bad.Set("ids", 42);
    w1.sidebar->Dispatch(w1.model.get(), "detachTabToNewWindow", bad);
    Check(!w1.sidebar->last_ok &&
              *w1.sidebar->last_val.GetIfDict()->FindString("reason") == "invalid_ids",
          "non-list ids rejected");

    // Window creation blocked -> window_creation_blocked.
    p1.allow_window_creation = false;
    base::DictValue req1;
    req1.Set("id", 10);
    w1.sidebar->Dispatch(w1.model.get(), "detachTabToNewWindow", req1);
    Check(!w1.sidebar->last_ok &&
              *w1.sidebar->last_val.GetIfDict()->FindString("reason") ==
                  "window_creation_blocked",
          "creation blocked rejected");
    p1.allow_window_creation = true;

    // CreateBrowserWindow returning nullptr -> window_creation_failed, 0 leaked
    // handoff, AND source split sp-1 remains 100% intact (P1-3)!
    g_create_browser_window = [](BrowserWindowCreateParams) { return nullptr; };
    w1.sidebar->Dispatch(w1.model.get(), "detachTabToNewWindow", req1);
    Check(!w1.sidebar->last_ok &&
              *w1.sidebar->last_val.GetIfDict()->FindString("reason") ==
                  "window_creation_failed",
          "null target returns window_creation_failed");
    Check(zan::GlobalTabPlacementHandoff().size() == 0,
          "failed window creation leaks zero handoff entries");
    Check(w1.model->removed_splits.empty() &&
              w1.model->tabs[0].split == "sp-1" &&
              w1.model->tabs[1].split == "sp-1",
          "P1-3: failed CreateBrowserWindow leaves source split intact");

    // P1-1: CreateBrowserWindow succeeds, but source strip mutates to only_tab
    // mid-creation -> newly created 0-tab target window MUST be Close()d!
    {
      std::unique_ptr<MockWindow> zombie_win;
      g_create_browser_window = [&](BrowserWindowCreateParams params) {
        zombie_win = std::make_unique<MockWindow>(params.profile, "w-zombie");
        // Remove tabs 20 & 30 mid-creation so tab 10 becomes only_tab!
        w1.model->tabs.erase(w1.model->tabs.begin() + 2);
        w1.model->tabs.erase(w1.model->tabs.begin() + 1);
        return zombie_win->browser.get();
      };
      w1.sidebar->Dispatch(w1.model.get(), "detachTabToNewWindow", req1);
      Check(!w1.sidebar->last_ok &&
                *w1.sidebar->last_val.GetIfDict()->FindString("reason") ==
                    "only_tab",
            "P1-1: mid-creation shrink rejects as only_tab");
      Check(zombie_win && zombie_win->browser->window.closes == 1,
            "P1-1: empty zombie target window explicitly closed on early exit");
      // Restore tabs 20 & 30 for subsequent checks.
      w1.AddTab(20, u"B", false, true, "sp-1", "space-work", "folder-1", "");
      w1.AddTab(30, u"C", false, false, "", "s1", "", "");
      w1.model->tabs[0].split = "sp-1";
      w1.sidebar->tab_placements_by_profile_["Default"][10].space_id =
          "space-work";
    }

    // Detach partial split (tab 10 in non-default "space-work") -> breaks sp-1,
    // creates new window (starts with empty active_space_id_), inherits
    // "space-work" into active_space_id_ & SaveWindowSpace (P1-4), clears
    // folder_id, erases source placement, notifies w_other.
    std::unique_ptr<MockWindow> created_win;
    g_create_browser_window = [&](BrowserWindowCreateParams params) {
      Check(params.profile == &p1 && params.from_user_gesture,
            "CreateBrowserWindow receives src_profile and from_user_gesture=true");
      created_win = std::make_unique<MockWindow>(params.profile, "w-new-1");
      created_win->sidebar->active_space_id_.clear();
      return created_win->browser.get();
    };
    w1.sidebar->Dispatch(w1.model.get(), "detachTabToNewWindow", req1);
    Check(w1.sidebar->last_ok, "detach single partial-split tab succeeds");
    Check(*w1.sidebar->last_val.GetIfDict()->FindBool("ok") == true &&
              *w1.sidebar->last_val.GetIfDict()->FindInt("movedCount") == 1 &&
              *w1.sidebar->last_val.GetIfDict()->FindString("targetWindowId") ==
                  "w-new-1",
          "detach reply returns ok/movedCount/targetWindowId");
    Check((w1.model->removed_splits == std::vector<std::string>{"sp-1"}),
          "partial split pre-broken before MoveTabsToExistingWindow");
    Check(created_win && created_win->model->count() == 1 &&
              created_win->model->GetWebContentsAt(0)->id == 10,
          "tab 10 moved to new window");
    Check(created_win->browser->window.shows >= 1 &&
              created_win->browser->window.activates == 1,
          "new window shown and activated");
    Check(created_win->sidebar->active_space_id_ == "space-work" &&
              zan::SavedWindowSpaces()[created_win->browser.get()] ==
                  "space-work",
          "P1-4: new window inherits detached tab's Space and calls SaveWindowSpace");
    // Verify placement handoff normalized: space preserved, folder_id cleared!
    std::string hs, hf;
    Check(zan::GlobalTabPlacementHandoff().Take("Default", 10, &hs, &hf) &&
              hs == "space-work" && hf.empty(),
          "handoff preserves space_id and clears folder_id");
    Check(!w1.sidebar->tab_placements_by_profile_["Default"].contains(10),
          "source placement erased for moved tab 10");
    base::SequencedTaskRunner::GetCurrentDefault()->Drain();
    Check(w_other.sidebar->coalesced_schedules >= 1,
          "other same-profile sidebar notified of new window");

    // Full split pair detached together (no RemoveSplit).
    w1.AddTab(40, u"D", false, false, "sp-2", "s1", "", "");
    w1.AddTab(50, u"E", false, false, "sp-2", "s1", "", "");
    w1.model->removed_splits.clear();
    std::unique_ptr<MockWindow> created_win2;
    g_create_browser_window = [&](BrowserWindowCreateParams params) {
      created_win2 = std::make_unique<MockWindow>(params.profile, "w-new-2");
      return created_win2->browser.get();
    };
    base::DictValue req_full;
    base::ListValue ids;
    ids.Append(50);
    ids.Append(40);
    ids.Append(50);  // duplicate
    req_full.Set("ids", std::move(ids));
    w1.sidebar->Dispatch(w1.model.get(), "detachTabToNewWindow", req_full);
    Check(w1.sidebar->last_ok &&
              *w1.sidebar->last_val.GetIfDict()->FindInt("movedCount") == 2,
          "full split pair detach succeeds with movedCount == 2");
    Check(w1.model->removed_splits.empty(),
          "full split pair NOT broken before move");
    Check(created_win2->model->count() == 2 &&
              created_win2->model->tabs[0].split == "sp-2" &&
              created_win2->model->tabs[1].split == "sp-2",
          "full split pair moved intact in strip order");
  }

  // 3. moveTabToWindow: ZanWindowGroup ShowProfile switch + last real tab allowed.
  {
    ResetGlobals();
    Profile p1{"Default", false, false, true};
    Profile p2{"Profile 2", false, false, true};

    MockWindow src(&p1, "w-src");
    src.AddTab(100, u"Last Tab", false, false, "sp-move", "s1", "f1", "");
    src.AddTab(101, u"Partner", false, false, "sp-move", "s1", "", "");

    // Destination host is p2, currently showing p2, with surviving p1 member!
    MockWindow dst_host(&p2, "w-dst");
    dst_host.sidebar->active_space_id_ = "dst-space";
    dst_host.AddTab(200, u"P2 Tab");
    TabStripModel p1_member_model;
    auto mwc = std::make_unique<content::WebContents>();
    mwc->id = 201;
    mwc->title = u"P1 Existing";
    p1_member_model.tabs.push_back(
        TabStripModel::Entry{std::move(mwc), false, ""});
    BrowserWindowInterface p1_member;
    p1_member.profile = &p1;
    p1_member.model = &p1_member_model;
    p1_member.is_member = true;
    zan::ZanWindowGroup grp;
    grp.host_ = dst_host.browser.get();
    grp.active_profile_ = &p2;
    grp.members_[&p1] = &p1_member;
    zan::ZanWindowGroupManager::GetInstance()->groups[dst_host.browser.get()] =
        &grp;

    // P1-2: member closing / delete_scheduled -> filtered from otherWindows and
    // rejected by moveTabToWindow!
    p1_member.closing = true;
    Check(src.sidebar->BuildOtherWindowsList().empty(),
          "P1-2: closing Route D member filtered from otherWindows");
    base::DictValue move_req;
    move_req.Set("id", 100);
    move_req.Set("targetWindowId", "w-dst");
    src.sidebar->Dispatch(src.model.get(), "moveTabToWindow", move_req);
    Check(!src.sidebar->last_ok &&
              *src.sidebar->last_val.GetIfDict()->FindString("reason") ==
                  "target_window_closing",
          "P1-2: closing member rejected by moveTabToWindow");
    p1_member.closing = false;
    p1_member.delete_scheduled = true;
    Check(src.sidebar->BuildOtherWindowsList().empty(),
          "P1-2: delete_scheduled Route D member filtered from otherWindows");
    src.sidebar->Dispatch(src.model.get(), "moveTabToWindow", move_req);
    Check(!src.sidebar->last_ok &&
              *src.sidebar->last_val.GetIfDict()->FindString("reason") ==
                  "target_window_closing",
          "P1-2: delete_scheduled member rejected by moveTabToWindow");
    p1_member.delete_scheduled = false;

    // P1-3: ShowProfile failure -> target_window_unavailable AND source split
    // sp-move remains 100% intact!
    grp.on_show_profile = [](Profile*) { return false; };
    src.sidebar->Dispatch(src.model.get(), "moveTabToWindow", move_req);
    Check(!src.sidebar->last_ok &&
              *src.sidebar->last_val.GetIfDict()->FindString("reason") ==
                  "target_window_unavailable",
          "ShowProfile failure returns target_window_unavailable");
    Check(src.model->removed_splits.empty() &&
              src.model->tabs[0].split == "sp-move" &&
              src.model->tabs[1].split == "sp-move",
          "P1-3: failed ShowProfile leaves source split intact");

    // ShowProfile succeeds -> switches group to p1, pre-breaks sp-move, moves tab 100!
    grp.on_show_profile = nullptr;
    src.sidebar->Dispatch(src.model.get(), "moveTabToWindow", move_req);
    Check(src.sidebar->last_ok &&
              *src.sidebar->last_val.GetIfDict()->FindInt("movedCount") == 1 &&
              *src.sidebar->last_val.GetIfDict()->FindString("targetWindowId") ==
                  "w-dst",
          "moveTabToWindow into ZanWindowGroup member succeeds");
    Check(grp.active_profile() == &p1, "target group switched to p1");
    Check((src.model->removed_splits == std::vector<std::string>{"sp-move"}),
          "partial split broken after ShowProfile succeeded");
    Check(p1_member_model.count() == 2 &&
              p1_member_model.GetWebContentsAt(1)->id == 100,
          "tab 100 landed in p1 member TabStripModel");
    Check(dst_host.browser->window.activates == 1 &&
              p1_member.window.shows >= 1,
          "target host activated and member shown");
    std::string hs, hf;
    Check(zan::GlobalTabPlacementHandoff().Take("Default", 100, &hs, &hf) &&
              hs == "dst-space" && hf.empty(),
          "moved tab adopts destination active space with empty folder_id");

    // Moving the last remaining real tab (101) to existing window is allowed!
    base::DictValue move_last;
    move_last.Set("id", 101);
    move_last.Set("targetWindowId", "w-dst");
    src.sidebar->Dispatch(src.model.get(), "moveTabToWindow", move_last);
    Check(src.sidebar->last_ok && src.model->empty(),
          "source strip allowed to move last real tab");
  }

  // 4. Lifecycle notification safety & re-entrant destruction under ASan/UBSan.
  {
    ResetGlobals();
    Profile p1{"Default", false, false, true};
    MockWindow w1(&p1, "w1");
    MockWindow w2(&p1, "w2");
    base::SequencedTaskRunner::GetCurrentDefault()->Drain();
    w1.sidebar->coalesced_schedules = 0;

    // Destroy w3 -> queues notification for w1, does NOT re-enter w3.
    {
      MockWindow w3(&p1, "w3");
    }
    base::SequencedTaskRunner::GetCurrentDefault()->Drain();
    Check(w1.sidebar->coalesced_schedules >= 1,
          "ctor/dtor of w3 notifies surviving same-profile sidebar w1");

    // P2-1: shutdown suppresses broadcast tasks.
    w1.sidebar->coalesced_schedules = 0;
    g_mock_browser_process.shutting_down = true;
    {
      MockWindow w4(&p1, "w4");
    }
    base::SequencedTaskRunner::GetCurrentDefault()->Drain();
    Check(w1.sidebar->coalesced_schedules == 0,
          "P2-1: IsShuttingDown suppresses window-list broadcast");
    g_mock_browser_process.shutting_down = false;

    // P1-1: re-entrant destruction of source sidebar inside CreateBrowserWindow
    // closes the newly created 0-tab zombie window cleanly under ASan/UBSan.
    {
      MockWindow w_src(&p1, "w-src-reent");
      w_src.AddTab(11, u"A");
      w_src.AddTab(12, u"B");
      std::unique_ptr<MockWindow> orphan_win;
      g_create_browser_window = [&](BrowserWindowCreateParams params) {
        orphan_win = std::make_unique<MockWindow>(params.profile, "w-orphan");
        w_src.sidebar.reset();  // destroy source sidebar inside CreateBrowserWindow!
        return orphan_win->browser.get();
      };
      base::DictValue dreq;
      dreq.Set("id", 11);
      w_src.sidebar->Dispatch(w_src.model.get(), "detachTabToNewWindow", dreq);
      Check(!w_src.sidebar && orphan_win &&
                orphan_win->browser->window.closes == 1,
            "P1-1: !weak after CreateBrowserWindow closes empty target window");
    }

    // Re-entrant destruction of source sidebar inside MoveTabsToExistingWindow.
    w1.AddTab(1, u"One");
    chrome::g_on_move_tabs = [&](BrowserWindowInterface*, BrowserWindowInterface*,
                                 const std::vector<int>&) {
      w1.sidebar.reset();  // destroy source sidebar mid-move!
    };
    base::DictValue req;
    req.Set("id", 1);
    req.Set("targetWindowId", "w2");
    w1.sidebar->Dispatch(w1.model.get(), "moveTabToWindow", req);
    Check(!w1.sidebar, "re-entrant destroy inside MoveTabsToExistingWindow exited cleanly");
  }

  std::cout << "TAB_TEAROFF_HOST_TEST_OK: " << g_checks << " checks passed\n";
  return 0;
}
"""
)


def main() -> int:
    cxx = os.environ.get("CXX", "clang++")
    san = (
        ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if platform.system() in ("Darwin", "Linux")
        else []
    )
    with tempfile.TemporaryDirectory(prefix="zan_tab_tearoff_host_") as tmp:
        src = Path(tmp) / "tab_tearoff_host_test.cc"
        exe = Path(tmp) / "tab_tearoff_host_test"
        src.write_text(HARNESS, encoding="utf-8")
        cmd = [
            cxx,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wunsafe-buffer-usage",
            *san,
            f"-I{ROOT / 'engine/overlay'}",
            str(ROOT / "engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc"),
            str(src),
            "-o",
            str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
