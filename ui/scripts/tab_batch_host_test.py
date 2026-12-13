#!/usr/bin/env python3
"""Production C++20 test of the sidebar's batch actions (`batchTabs`).

Extracts and runs the REAL `ZanInvarSidebar::PushSnapshot`, `CloseTabForUser`,
`PlaceTabInFolder`, `ProfileStoreWritable`, `EffectiveSpaceId`,
`BuildTabBatchView` and `HandleTabBatch` from `zan_invar_sidebar.cc` against a
fake strip whose observers push a snapshot per change as Chromium's do (a
close: kRemoved; a pin: the pin change and the move), under both of
PushSnapshot's branches (IS_WIN 0 and 1), with ASan/UBSan where available:
  a) counts: a batch builds, encodes and pushes once; the single calls build
     once per close or folder move and twice per pin (`--sizes 30,120,800`
     for more than the gate's 30; timings are the mock's, not a click's);
  b) the whole target is checked once: a tab gone, moved to another Space,
     closing into the archive, another window, Profile or Space, a folded
     tab, a folder not listed -> nothing done, no push;
  c) a close the page asks about (beforeunload) is `waiting`, not done; its
     removal, when the person agrees, pushes as usual;
  d) observers closing the next tab: it is skipped; one push;
  e) the sidebar destroyed by a step, by the batch's last push across the
     ABI, by the shell told of it (IS_WIN) or by the overlay told of it:
     nothing is touched after, no reply;
  f) the strip destroyed, or no longer the window's, or the window showing
     another Space mid-batch: the batch stops where it got, says so, pushes
     once;
  g) folder moves pass the Profile store's gate (off the record: refused);
     into a folder and out of folders, the tabs moved are the ones the single
     calls moved (the sidebar's shell_url_copyable and moveTabToFolder's own
     refusal), over sidebar_test.pion's URL set;
  h) two tabs side by side (V2): Chromium's AddToNewSplit semantics, the
     first in the strip the pivot in either order asked, focus as Zen; a tab
     in a split, pinned apart, folders apart or three tabs refused; the strip
     or sidebar gone or another Space shown while the split is made;
  i) another Space of this Profile (V2): placements only, the window follows
     the tab shown; half a split (its other half folded or not), no toSpace,
     this Space, another Profile's or none, off the record refused; blank,
     new-tab and pinned tabs go as any; stopped mid-batch: never follows;
  j) mute and unmute: one push at the batch's end, the coalesced one taken over.
Evidence tier: Mock host (production code over a fake TabStripModel).
"""

from pathlib import Path
from tempfile import TemporaryDirectory
import argparse
import os
import platform
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SIDEBAR_CC = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc").read_text(encoding="utf-8")


def take(src: str, start: str, end: str) -> str:
    i = src.index(start)
    j = src.index(end, i)
    return src[i:j]


PUSH = take(SIDEBAR_CC, "void ZanInvarSidebar::PushSnapshot()", "std::string ZanInvarSidebar::GetFaviconScopeKey")
WATCH = take(SIDEBAR_CC, "// Whether the strip a batch runs on still stands", "class ZanSnapshotBatchGuard")
BATCH = WATCH + take(SIDEBAR_CC, "void ZanInvarSidebar::CloseTabForUser", "// Tab Tear-off (`detachTabToNewWindow`")

HARNESS = r"""
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#define BUILDFLAG(X) ZAN_TEST_##X

struct NullLog {
  template <class T> NullLog& operator<<(const T&) { return *this; }
};
#define VLOG(n) NullLog()

namespace base {
struct Value;
using ListValue = std::vector<Value>;
struct DictValue {
  std::map<std::string, std::shared_ptr<Value>> m;
  const std::string* FindString(const std::string& k) const;
  const ListValue* FindList(const std::string& k) const;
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
  bool is_int() const { return std::holds_alternative<int>(v); }
  int GetInt() const { return std::get<int>(v); }
  const DictValue* GetIfDict() const { return std::get_if<DictValue>(&v); }
};
const std::string* DictValue::FindString(const std::string& k) const {
  auto it = m.find(k);
  return it == m.end() ? nullptr : std::get_if<std::string>(&it->second->v);
}
const ListValue* DictValue::FindList(const std::string& k) const {
  auto it = m.find(k);
  return it == m.end() ? nullptr : std::get_if<ListValue>(&it->second->v);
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
void DictValue::Set(const std::string& k, Value v) { m[k] = std::make_shared<Value>(std::move(v)); }
std::optional<std::string> WriteJson(const DictValue& d) {
  const std::string* s = d.FindString("_json");
  return s ? std::optional<std::string>(*s) : std::nullopt;
}
template <class T> struct WeakPtr {
  std::shared_ptr<bool> alive;
  explicit operator bool() const { return *alive; }
};
}  // namespace base

struct GURL { std::string s; std::string spec() const { return s; } };
namespace content {
struct WebContents {
  int id = 0;
  std::string url = "https://example.com/";
  bool muted = false;
  bool placeholder = false;
  bool asks_before_unload = false;
  bool IsAudioMuted() const { return muted; }
  GURL GetVisibleURL() const { return {url}; }
};
}  // namespace content
namespace sessions {
struct SessionId { int v; int id() const { return v; } };
struct SessionTabHelper { static SessionId IdForTab(const content::WebContents* wc) { return {wc->id}; } };
}
struct SplitId { std::string s; std::string ToString() const { return s; } };
namespace split_tabs {
struct SplitTabVisualData {};
enum class SplitTabCreatedSource { kToolbarButton, kTabContextMenu };
}
enum TabCloseTypes { CLOSE_NONE = 0, CLOSE_USER_GESTURE = 1, CLOSE_CREATE_HISTORICAL_TAB = 2 };

struct TabStripModel;
// As Chromium's: an observer and the models it observes forget each other, whichever goes first.
class TabStripModelObserver {
 public:
  virtual ~TabStripModelObserver();
  virtual void OnTabStripModelDestroyed(TabStripModel*) {}
  std::vector<TabStripModel*> observed_;
};

struct TabStripModel {
  struct Entry { std::unique_ptr<content::WebContents> wc; bool pinned = false; std::string split; };
  std::vector<Entry> tabs;
  int active = 0;
  std::vector<TabStripModelObserver*> observers;
  std::function<void()> on_change;              // the sidebar's observer (each change pushes)
  std::function<void(int)> on_close;            // what else a close does (reentrant)
  std::vector<int> unload_pending;              // pages asking before they are left
  std::function<void()> on_split;               // what else making a split does (reentrant)
  void AddObserver(TabStripModelObserver* o) { observers.push_back(o); o->observed_.push_back(this); }
  void RemoveObserver(TabStripModelObserver* o) { std::erase(observers, o); }
  ~TabStripModel() {
    for (auto* o : std::vector<TabStripModelObserver*>(observers)) {
      o->OnTabStripModelDestroyed(this);
      std::erase(o->observed_, this);
    }
  }
  int count() const { return static_cast<int>(tabs.size()); }
  int active_index() const { return active; }
  content::WebContents* GetWebContentsAt(int i) const { return tabs.at(static_cast<size_t>(i)).wc.get(); }
  std::optional<SplitId> GetSplitForTab(int i) const {
    const std::string& s = tabs.at(static_cast<size_t>(i)).split;
    if (s.empty()) return std::nullopt;
    return SplitId{s};
  }
  bool IsTabPinned(int i) const { return tabs.at(static_cast<size_t>(i)).pinned; }
  content::WebContents* GetActiveWebContents() const { return active >= 0 ? GetWebContentsAt(active) : nullptr; }
  void ActivateTabAt(int i) { active = i; if (on_change) on_change(); }
  // As Chromium's (tab_strip_model.cc @ 5a8465c2): the first index is the pivot; neither may be in a split (CHECK);
  // the tabs, in index order, move to the pivot's place and take its pinned state; the tab shown stays shown.
  int splits = 0;
  void AddToNewSplit(std::vector<int> indices, split_tabs::SplitTabVisualData, split_tabs::SplitTabCreatedSource) {
    assert(indices.size() == 2);
    const int pivot = indices[0];
    const bool pinned = IsTabPinned(pivot);
    const int shown = GetActiveWebContents()->id;
    std::sort(indices.begin(), indices.end());
    for (int i : indices) assert(tabs.at(static_cast<size_t>(i)).split.empty());
    int dest = pivot;
    for (int i : indices) if (i < pivot) --dest;
    std::vector<Entry> moved;
    for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
      moved.insert(moved.begin(), std::move(tabs.at(static_cast<size_t>(*it))));
      tabs.erase(tabs.begin() + *it);
    }
    const std::string id = "split-" + std::to_string(++splits);
    for (auto& e : moved) { e.pinned = pinned; e.split = id; }
    tabs.insert(tabs.begin() + dest, std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()));
    for (int i = 0; i < count(); ++i) if (GetWebContentsAt(i)->id == shown) active = i;
    if (on_change) on_change();  // OnSplitTabChanged
    // (a copy: what it does may destroy this strip, and its callback with it)
    if (auto split = on_split) split();
  }
  void Remove(int i) {
    const int id = tabs.at(static_cast<size_t>(i)).wc->id;
    tabs.erase(tabs.begin() + i);
    if (active >= count()) active = count() - 1;
    if (on_change) on_change();
    // (a copy: what the close does may destroy this strip, and its callback with it)
    if (auto close = on_close) close(id);
  }
  void CloseWebContentsAt(int i, int types) {
    assert(types == (CLOSE_USER_GESTURE | CLOSE_CREATE_HISTORICAL_TAB));
    if (tabs.at(static_cast<size_t>(i)).wc->asks_before_unload) {
      unload_pending.push_back(tabs.at(static_cast<size_t>(i)).wc->id);
      return;
    }
    Remove(i);
  }
  void SetTabPinned(int i, bool p) {
    tabs.at(static_cast<size_t>(i)).pinned = p;
    if (on_change) on_change();  // OnTabPinnedStateChanged
    if (on_change) on_change();  // OnTabStripModelChanged(kMoved)
  }
};
TabStripModelObserver::~TabStripModelObserver() {
  for (auto* m : observed_) m->RemoveObserver(this);
}
bool IsEmptyPlaceholderTab(const content::WebContents* wc) { return wc->placeholder; }
// (the host's own copy, zan_invar_sidebar.cc: what moveTabToFolder refuses)
bool IsBlankOrInternalNewTab(const std::string& url) {
  return url.empty() || url == "about:blank" || url == "chrome://newtab/" || url == "chrome://newtab";
}
// (a sound change: Chromium tells OnTabAudioChanged, which the sidebar coalesces on its 16 ms timer)
std::function<void()> g_on_audio;
bool SetTabMuted(content::WebContents* wc, bool muted) {
  wc->muted = muted;
  if (g_on_audio) g_on_audio();
  return true;
}

struct Profile {
  bool otr = false;
  bool IsOffTheRecord() const { return otr; }
  bool IsGuestSession() const { return false; }
};
std::string ProfileIdFor(Profile* p) { return p ? "Default" : ""; }
struct BrowserWindowInterface {
  Profile profile;
  std::unique_ptr<TabStripModel> owned = std::make_unique<TabStripModel>();
  TabStripModel& model = *owned;  // (only while `owned` stands)
  Profile* GetProfile() { return &profile; }
  TabStripModel* GetTabStripModel() { return owned.get(); }
};
namespace zan {
struct ZanSharedStore {
  static bool IsSafeProfileId(const std::string& pid) { return !pid.empty(); }
  static ZanSharedStore* GetInstance() { static ZanSharedStore s; return &s; }
};
struct MigrationGate { bool IsWritable(const std::string&) const { return true; } };
MigrationGate& GlobalProfileMigrationGate() { static MigrationGate g; return g; }
std::string EffectiveSpaceProfileId(const base::DictValue& sp) {
  const std::string* p = sp.FindString("profileId");
  return p ? *p : "";
}
struct ZanInvarLoader {
  int pushes = 0;
  std::function<void()> on_push;  // what taking a snapshot across the ABI can do
  static ZanInvarLoader* Get() { static ZanInvarLoader l; return &l; }
  bool is_loaded() { return true; }
  auto push_snapshot() {
    return [this](int, const char*, uint32_t) {
      ++pushes;
      if (on_push) std::exchange(on_push, nullptr)();
    };
  }
};
struct ZanWinVsyncPump {
  static ZanWinVsyncPump* Get() { static ZanWinVsyncPump p; return &p; }
  void Kick(uint64_t) {}
};
struct FakeTimer {
  bool running = false;
  void Stop() { running = false; }
  bool IsRunning() const { return running; }
};
std::string g_saved_space;
void SaveWindowSpace(BrowserWindowInterface*, const std::string& space) { g_saved_space = space; }
struct TabPlacement { std::string space_id; std::string folder_id; std::string essential_id = {}; };
int g_replies = 0;

class ZanInvarSidebar {
 public:
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  ~ZanInvarSidebar() { *alive = false; }
  struct WeakFactory {
    ZanInvarSidebar* s;
    base::WeakPtr<ZanInvarSidebar> GetWeakPtr() { return {s->alive}; }
  } weak_factory_{this};
  BrowserWindowInterface* browser = nullptr;
  BrowserWindowInterface* GetActiveBrowser() const { return browser; }
  std::string profile_id = "Default";
  std::string GetActiveProfileId() const { return profile_id; }
  std::string window_id_ = "A";
  std::string active_space_id_ = "w";
  std::vector<base::Value> cached_spaces_;
  std::string cached_favorites_profile_id_ = "Default";
  std::vector<base::Value> cached_folders_;
  std::map<std::string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  std::map<int, int> pending_archives_;
  int surface_id_ = 1;
  bool initial_snapshot_pushed_ = false;
  bool legacy_snapshot_dirty_ = false;
  FakeTimer snapshot_coalesce_timer_;
  ZanSnapshotGate snapshot_gate_;
  SnapshotBatch snapshot_batch_;
  mutable SnapshotCounters snapshot_counters_;
  struct Shell {
    bool texture = false;
    std::function<void()> on_encoded, on_overlay;  // what telling the shell or the overlay can do
    bool IsUsingTextureHost() const { return texture; }
    void OnSidebarSnapshotEncoded(const std::string&) { if (on_encoded) std::exchange(on_encoded, nullptr)(); }
    void NotifyOverlaySnapshotUpdated(const base::DictValue&) { if (on_overlay) std::exchange(on_overlay, nullptr)(); }
  };
  Shell shell;
  Shell* shell_view_ = &shell;
  std::vector<std::pair<bool, base::Value>> replies;
  int saved = 0;
  base::DictValue BuildSnapshot() const {
    ++snapshot_counters_.builds;
    // (one object a tab, as BuildSnapshot's tabs list: its size is the cost)
    std::string json = "{\"tabs\":[";
    for (const auto& t : browser->GetTabStripModel()->tabs) {
      json += "{\"id\":" + std::to_string(t.wc->id) + ",\"title\":\"A page with a title of some length\",\"url\":\"" +
              t.wc->url + "\",\"pinned\":" + (t.pinned ? "true" : "false") + "},";
    }
    base::DictValue d;
    d.Set("_json", base::Value(json + "]}"));
    return d;
  }
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    ++g_replies;
    replies.push_back({ok, v});
  }
  std::optional<int> FindTabIndexById(TabStripModel* model, int id) const {
    for (int i = 0; i < model->count(); ++i)
      if (model->GetWebContentsAt(i)->id == id) return i;
    return std::nullopt;
  }
  std::function<void()> on_save;  // what else a placement's write does (reentrant)
  void SaveSessionTab(content::WebContents*) {
    ++saved;
    if (auto f = on_save) f();
  }
  void PushSnapshot();
  void CloseTabForUser(TabStripModel* model, int index);
  void SyncPinnedUrlForTab(TabStripModel*, int) {}
  void PlaceTabInFolder(const std::string& pid, int tab_id, content::WebContents* wc,
                        const std::string& space_id, const std::string& folder_id);
  bool ProfileStoreWritable(Profile* prof, const std::string& pid, std::string* err) const;
  std::string EffectiveSpaceId(std::set<std::string>* profile_spaces) const;
  zan::TabBatchView BuildTabBatchView(TabStripModel* model) const;
  void HandleTabBatch(TabStripModel* model, const base::DictValue& params, int32_t reply_surface_id, uint64_t req_id);
};

""" + PUSH + "\n" + BATCH + r"""
}  // namespace zan

using zan::ZanInvarSidebar;

struct World {
  BrowserWindowInterface browser;
  BrowserWindowInterface other;
  std::unique_ptr<ZanInvarSidebar> sidebar = std::make_unique<ZanInvarSidebar>();
  explicit World(int n) {
    sidebar->browser = &browser;
    sidebar->shell.texture = ZAN_TEST_IS_WIN != 0;
    for (int i = 1; i <= n + 40; ++i) {
      auto wc = std::make_unique<content::WebContents>();
      wc->id = i;
      wc->url = "https://example.com/a/path/" + std::to_string(i);
      browser.model.tabs.push_back({std::move(wc), false, ""});
    }
    browser.model.active = 0;
    for (const char* id : {"w", "h"}) {
      base::DictValue sp;
      sp.Set("id", base::Value(id));
      sp.Set("profileId", base::Value("Default"));
      sidebar->cached_spaces_.push_back(base::Value(sp));
    }
    base::DictValue f;
    f.Set("id", base::Value("f"));
    f.Set("spaceId", base::Value("w"));
    f.Set("collapsed", base::Value(false));
    sidebar->cached_folders_.push_back(base::Value(f));
    browser.model.on_change = [this] { if (sidebar) sidebar->PushSnapshot(); };
    g_on_audio = [this] { if (sidebar) sidebar->snapshot_coalesce_timer_.running = true; };
  }
  ~World() { g_on_audio = nullptr; }
  zan::SnapshotCounters& c() { return sidebar->snapshot_counters_; }
  const base::DictValue& reply() { return *sidebar->replies.back().second.GetIfDict(); }
  std::string err() { return *std::get_if<std::string>(&sidebar->replies.back().second.v); }
  int r(const char* key) { return *reply().FindInt(key); }
  std::string stopped() { return *reply().FindString("stopped"); }
};

base::DictValue Params(const std::string& op, const std::vector<int>& ids, std::string window = "A",
                       std::string profile = "Default", std::string space = "w", const char* folder = nullptr) {
  base::DictValue p;
  p.Set("op", base::Value(op));
  base::ListValue l;
  for (int id : ids) l.push_back(base::Value(id));
  p.Set("ids", base::Value(l));
  p.Set("window", base::Value(window));
  p.Set("profile", base::Value(profile));
  p.Set("space", base::Value(space));
  if (folder) p.Set("folderId", base::Value(folder));
  return p;
}

std::vector<int> Ids(int from, int n) {
  std::vector<int> v;
  for (int i = 0; i < n; ++i) v.push_back(from + i);
  return v;
}

void Measure(int n) {
  for (const char* op : {"close", "pin", "folder"}) {
    for (int batched = 0; batched < 2; ++batched) {
      World w(n);
      const std::vector<int> ids = Ids(2, n);
      const int base_pushes = zan::ZanInvarLoader::Get()->pushes;
      const auto t0 = std::chrono::steady_clock::now();
      if (batched) {
        w.sidebar->HandleTabBatch(&w.browser.model, Params(op, ids, "A", "Default", "w", std::string(op) == "folder" ? "f" : nullptr), 1, 1);
        assert(w.sidebar->replies.size() == 1 && w.r("done") == n);
      } else {
        // (the single calls' own steps, one after the other, as an older host runs them)
        for (int id : ids) {
          TabStripModel* m = &w.browser.model;
          const int idx = *w.sidebar->FindTabIndexById(m, id);
          if (std::string(op) == "close") w.sidebar->CloseTabForUser(m, idx);
          else if (std::string(op) == "pin") m->SetTabPinned(idx, true);
          else w.sidebar->PlaceTabInFolder("Default", id, m->GetWebContentsAt(idx), "w", "f");
        }
      }
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      const auto& c = w.c();
      const int sent = zan::ZanInvarLoader::Get()->pushes - base_pushes;
      std::printf("TAB_BATCH_HOST win=%d n=%d op=%s mode=%s rpcs=%d builds=%llu encodes=%llu pushes=%llu held=%llu sent=%d ms=%.2f\n",
                  ZAN_TEST_IS_WIN, n, op, batched ? "batched" : "one-by-one", batched ? 1 : n,
                  (unsigned long long)c.builds, (unsigned long long)c.encodes, (unsigned long long)c.pushes,
                  (unsigned long long)c.held, sent, ms);
      if (batched) {
        assert(c.builds == 1 && c.encodes == 1 && c.pushes == 1);
      } else {
        // (each change builds and encodes the whole window; the gate drops a push only when its bytes repeat)
        assert(c.push_builds == static_cast<uint64_t>(std::string(op) == "pin" ? 2 * n : n));
      }
    }
  }
}

int main(int argc, char** argv) {
  std::vector<int> sizes;
  for (int i = 1; i < argc; ++i) sizes.push_back(std::atoi(argv[i]));
  for (int n : sizes) Measure(n);
  // b) the whole target, once: nothing done, nothing pushed
  {
    World w(4);
    w.browser.model.active = 4;  // tab 5 shown
    w.sidebar->tab_placements_by_profile_["Default"][3] = {"h", ""};
    w.sidebar->pending_archives_[6] = 1;
    struct Case { base::DictValue p; const char* why; };
    std::vector<Case> cases;
    cases.push_back({Params("close", {2, 99}), "batch_stale"});
    cases.push_back({Params("close", {2, 3}), "batch_stale"});  // 3 moved to Home
    cases.push_back({Params("close", {2, 6}), "tab_archive_pending"});
    cases.push_back({Params("close", {2, 4}, "B"), "batch_stale"});
    cases.push_back({Params("close", {2, 4}, "A", "Other"), "batch_stale"});
    cases.push_back({Params("close", {2, 4}, "A", "Default", "h"), "batch_stale"});
    cases.push_back({Params("close", {2}), "batch_invalid"});
    cases.push_back({Params("close", {2, 2}), "batch_invalid"});
    cases.push_back({Params("archive", {2, 4}), "batch_invalid"});
    cases.push_back({Params("folder", {2, 4}), "batch_invalid"});  // no folderId
    cases.push_back({Params("folder", {2, 4}, "A", "Default", "w", "gone"), "folder_not_found"});
    for (auto& c : cases) {
      const int before = w.browser.model.count();
      w.sidebar->HandleTabBatch(&w.browser.model, c.p, 1, 1);
      assert(!w.sidebar->replies.back().first && w.err() == c.why);
      assert(w.browser.model.count() == before && w.c().pushes == 0 && w.c().held == 0);
    }
    base::DictValue f;
    f.Set("id", base::Value("f"));
    f.Set("spaceId", base::Value("w"));
    f.Set("collapsed", base::Value(true));
    w.sidebar->cached_folders_[0] = base::Value(f);
    w.sidebar->tab_placements_by_profile_["Default"][7] = {"w", "f"};
    w.sidebar->HandleTabBatch(&w.browser.model, Params("close", {2, 7}), 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "batch_stale");
  }
  // c) beforeunload: waiting, not done; its own removal later pushes once more
  {
    World w(5);
    w.browser.model.GetWebContentsAt(2)->asks_before_unload = true;  // tab 3
    const int before = w.browser.model.count();
    w.sidebar->HandleTabBatch(&w.browser.model, Params("close", {2, 3, 4}), 1, 1);
    assert(w.r("total") == 3 && w.r("done") == 2 && w.r("waiting") == 1 && w.stopped().empty());
    assert(w.browser.model.count() == before - 2 && w.c().pushes == 1);
    assert(w.browser.model.unload_pending == std::vector<int>({3}));
    w.browser.model.Remove(*w.sidebar->FindTabIndexById(&w.browser.model, 3));  // the person leaves the page
    assert(w.c().pushes == 2);
  }
  // d) observers closing the next tab: skipped; one push
  {
    World w(5);
    w.browser.model.on_close = [&](int id) {
      if (id == 2) {
        if (auto i = w.sidebar->FindTabIndexById(&w.browser.model, 3)) w.browser.model.Remove(*i);
      }
    };
    w.sidebar->HandleTabBatch(&w.browser.model, Params("close", {2, 3, 4}), 1, 1);
    assert(w.r("done") == 2 && !w.sidebar->FindTabIndexById(&w.browser.model, 4) && w.c().pushes == 1);
  }
  // e) the sidebar destroyed: by a step, by the last push across the ABI, by the shell (IS_WIN) or the overlay told
  // (IS_WIN: 2 the texture host told, 4 the shell told after the ABI push; 1 the ABI push itself on either)
  for (int how = 0; how < 5; ++how) {
    if ((how == 2 || how == 4) && !ZAN_TEST_IS_WIN) continue;
    World w(5);
    w.sidebar->shell.texture = how == 2;
    const int replies = zan::g_replies;
    if (how == 0) {
      w.browser.model.on_close = [&](int id) { if (id == 3) w.sidebar.reset(); };
    } else {
      // (the steps' own pushes are held; the batch's one push at its end is the one that destroys)
      auto gone = [&] { w.sidebar.reset(); };
      if (how == 1) zan::ZanInvarLoader::Get()->on_push = gone;
      if (how == 2 || how == 4) w.sidebar->shell.on_encoded = gone;
      if (how == 3) w.sidebar->shell.on_overlay = gone;
    }
    w.sidebar->HandleTabBatch(&w.browser.model, Params("close", {2, 3, 4}), 1, 1);
    assert(!w.sidebar && zan::g_replies == replies);
    assert(w.browser.model.count() == (how == 0 ? 45 - 2 : 45 - 3));
  }
  // f) the strip destroyed, or no longer the window's, or another Space shown: stops where it got
  for (int how = 0; how < 3; ++how) {
    World w(5);
    w.browser.model.on_close = [&](int id) {
      if (id != 3) return;
      // (the window closes: its strip is freed, the window shown now is another)
      if (how == 0) {
        w.sidebar->browser = &w.other;
        w.browser.owned.reset();
      }
      if (how == 1) w.sidebar->browser = &w.other;
      if (how == 2) w.sidebar->active_space_id_ = "h";
    };
    w.sidebar->HandleTabBatch(&w.browser.model, Params("close", {2, 3, 4}), 1, 1);
    assert(w.sidebar->replies.back().first && w.r("total") == 3);
    // (3 closed before the strip went or changed: counted done; 4 never reached)
    assert(w.r("done") == 2 && w.stopped() == (how == 2 ? "space" : "strip"));
    assert((how == 0 || w.sidebar->FindTabIndexById(&w.browser.model, 4)) && w.c().pushes == 1);
  }
  // g) folders: the store's gate, and the tabs the single calls moved
  {
    World w(5);
    w.browser.profile.otr = true;
    w.sidebar->HandleTabBatch(&w.browser.model, Params("folder", {2, 3}, "A", "Default", "w", "f"), 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "profile_store_unavailable");
    assert(w.sidebar->tab_placements_by_profile_.empty() && w.c().pushes == 0);
    w.sidebar->HandleTabBatch(&w.browser.model, Params("close", {2, 3}), 1, 1);  // (closing is no store write)
    assert(w.sidebar->replies.back().first && w.c().pushes == 1);
  }
  {
    // sidebar_test.pion's URL set: the sidebar files none but the last; moveTabToFolder itself refuses only its four.
    const std::vector<std::string> urls = {
        "", "about:blank", "about:blank/", "about:blank?foo=1", "about:blank#frag", "chrome://newtab",
        "chrome://newtab/", "chrome://new-tab-page/", "chrome://new-tab-page?x=1",
        "chrome://new-tab-page-third-party/", "chrome-native://newtab", "https://example.org/?a=1"};
    for (const char* into : {"f", ""}) {
      const bool in = *into != 0;
      World w(int(urls.size()));
      std::vector<int> ids;
      for (size_t i = 0; i < urls.size(); ++i) {
        const int id = int(i) + 2;
        w.browser.model.GetWebContentsAt(id - 1)->url = urls[i];
        if (!in) w.sidebar->tab_placements_by_profile_["Default"][id] = {"w", "f"};
        ids.push_back(id);
      }
      // (the single calls: into, the sidebar sends the copyable ones and the host refuses its four; out, the sidebar
      // sends every tab in a folder and the host refuses its four)
      std::vector<int> want;
      for (size_t i = 0; i < urls.size(); ++i) {
        const bool sent = in ? zan::ShouldCopyTabUrl(urls[i]) : true;
        if (sent && !::IsBlankOrInternalNewTab(urls[i])) want.push_back(int(i) + 2);
      }
      w.sidebar->HandleTabBatch(&w.browser.model, Params("folder", ids, "A", "Default", "w", into), 1, 1);
      std::vector<int> moved;
      for (int id : ids) {
        const auto& pl = w.sidebar->tab_placements_by_profile_["Default"][id];
        if (in ? pl.folder_id == "f" : pl.folder_id.empty()) moved.push_back(id);
      }
      assert(moved == want && w.r("done") == int(want.size()));
      std::printf("TAB_BATCH_FOLDER %s: %zu of %zu moved, as the single calls\n", in ? "into" : "out of",
                  want.size(), urls.size());
    }
  }
  // j) mute and unmute: the sound changes coalesce on the 16 ms timer; the batch's end pushes them at once, once
  {
    World w(4);
    w.browser.model.GetWebContentsAt(2)->muted = true;  // tab 3
    w.sidebar->HandleTabBatch(&w.browser.model, Params("mute", {2, 3, 4}), 1, 1);
    assert(w.r("done") == 2 && w.browser.model.GetWebContentsAt(1)->muted && w.browser.model.GetWebContentsAt(3)->muted);
    assert(w.c().pushes == 1 && !w.sidebar->snapshot_coalesce_timer_.IsRunning());
    w.sidebar->HandleTabBatch(&w.browser.model, Params("unmute", {2, 3, 4}), 1, 1);
    assert(w.r("done") == 3 && !w.browser.model.GetWebContentsAt(2)->muted);
    assert(w.c().encodes == 2 && !w.sidebar->snapshot_coalesce_timer_.IsRunning());
    // (nothing to change: no push at all)
    w.sidebar->HandleTabBatch(&w.browser.model, Params("unmute", {2, 3}), 1, 1);
    assert(w.r("done") == 0 && w.c().encodes == 2);
  }
  // h) two side by side: pages and the others' order kept, the tab shown kept, one push
  {
    World w(4);  // tabs 1..44, 1 shown
    auto order = [&] { std::vector<int> v; for (auto& e : w.browser.model.tabs) v.push_back(e.wc->id); return v; };
    const std::vector<int> before = order();
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {3, 5}), 1, 1);
    assert(w.sidebar->replies.back().first && w.r("done") == 2 && w.c().pushes == 1);
    std::vector<int> after = order(), want;
    for (int id : before) if (id != 5) want.push_back(id);
    want.insert(std::find(want.begin(), want.end(), 3) + 1, 5);
    // (shown as Zen shows it: the tab shown, 1, was not one of the two, so the first, 3, is now)
    assert(after == want && w.browser.model.GetActiveWebContents()->id == 3);
    std::vector<int> a = after, b = before;
    std::sort(a.begin(), a.end()); std::sort(b.begin(), b.end());
    assert(a == b);  // (no page made or lost)
    const auto i3 = *w.sidebar->FindTabIndexById(&w.browser.model, 3);
    assert(w.browser.model.GetSplitForTab(i3) && w.browser.model.GetSplitForTab(i3 + 1)->s == w.browser.model.GetSplitForTab(i3)->s);
    // the tab shown one of the two: it keeps the focus
    w.browser.model.active = *w.sidebar->FindTabIndexById(&w.browser.model, 12);
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {11, 12}), 1, 1);
    assert(w.sidebar->replies.back().first && w.browser.model.GetActiveWebContents()->id == 12 && w.c().encodes == 2);  // (the fake's snapshot has no split field: the gate may drop the push)
    // refused: a tab already in a split, a pinned with an unpinned, three tabs
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {3, 7}), 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "cannot_split");
    w.browser.model.tabs[8].pinned = true;  // tab 9
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {8, 9}), 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "cannot_split");
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {10, 11, 12}), 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "cannot_split");
    assert(w.browser.model.splits == 2 && w.c().encodes == 2);
  }
  // i) another Space of this Profile: placements only, strip untouched; the window follows the tab shown
  for (int with_shown = 0; with_shown < 2; ++with_shown) {
    World w(4);
    auto order = [&] { std::vector<int> v; for (auto& e : w.browser.model.tabs) v.push_back(e.wc->id); return v; };
    const std::vector<int> before = order();
    w.sidebar->tab_placements_by_profile_["Default"][3] = {"w", "f"};
    zan::g_saved_space.clear();
    base::DictValue p = Params("space", with_shown ? std::vector<int>{1, 3} : std::vector<int>{2, 3});
    p.Set("toSpace", base::Value("h"));
    w.sidebar->HandleTabBatch(&w.browser.model, p, 1, 1);
    assert(w.sidebar->replies.back().first && w.r("done") == 2 && w.c().pushes == 1 && order() == before);
    const auto& pl = w.sidebar->tab_placements_by_profile_["Default"];
    assert(pl.at(3).space_id == "h" && pl.at(3).folder_id.empty());
    assert(w.sidebar->active_space_id_ == (with_shown ? "h" : "w") && zan::g_saved_space == (with_shown ? "h" : ""));
    assert(w.browser.model.GetActiveWebContents()->id == 1);
  }
  {
    World w(4);
    base::DictValue other;
    other.Set("id", base::Value("o"));
    other.Set("profileId", base::Value("P2"));
    w.sidebar->cached_spaces_.push_back(base::Value(other));
    w.browser.model.tabs[1].split = "s";  // tabs 2 and 3, a split
    w.browser.model.tabs[2].split = "s";
    {
      base::DictValue half = Params("space", {2, 4});
      half.Set("toSpace", base::Value("h"));
      w.sidebar->HandleTabBatch(&w.browser.model, half, 1, 1);
      assert(!w.sidebar->replies.back().first && w.err() == "split_apart");
      base::DictValue whole = Params("space", {2, 3});
      whole.Set("toSpace", base::Value("h"));
      w.sidebar->HandleTabBatch(&w.browser.model, whole, 1, 1);
      assert(w.sidebar->replies.back().first && w.r("done") == 2);
      w.sidebar->tab_placements_by_profile_.clear();
      w.c() = zan::SnapshotCounters();
    }
    for (const char* to : {"w", "o", "nowhere"}) {
      base::DictValue p = Params("space", {2, 3});
      p.Set("toSpace", base::Value(to));
      w.sidebar->HandleTabBatch(&w.browser.model, p, 1, 1);
      assert(!w.sidebar->replies.back().first && w.err() == "space_not_found");
    }
    w.browser.profile.otr = true;
    base::DictValue p = Params("space", {2, 3});
    p.Set("toSpace", base::Value("h"));
    w.sidebar->HandleTabBatch(&w.browser.model, p, 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "profile_store_unavailable");
    assert(w.sidebar->tab_placements_by_profile_.empty() && w.c().pushes == 0);
  }
  // h2) side by side, more: asked in either order; in one folder or both pinned; folders apart refused; and what
  // making the split sets off (the strip gone, the sidebar gone, another Space shown): nothing read after
  for (int reversed = 0; reversed < 2; ++reversed) {
    World w(4);
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", reversed ? std::vector<int>{5, 3} : std::vector<int>{3, 5}), 1, 1);
    const auto i3 = *w.sidebar->FindTabIndexById(&w.browser.model, 3);
    assert(w.sidebar->replies.back().first && i3 == 2 && w.browser.model.GetWebContentsAt(3)->id == 5);
    assert(w.browser.model.GetActiveWebContents()->id == 3);  // (the first in the strip, asked first or not)
  }
  {
    World w(4);
    w.sidebar->tab_placements_by_profile_["Default"][3] = {"w", "f"};
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {3, 5}), 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "cannot_split" && w.browser.model.splits == 0);
    w.sidebar->tab_placements_by_profile_["Default"][5] = {"w", "f"};
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {3, 5}), 1, 1);
    assert(w.sidebar->replies.back().first && w.r("done") == 2 && w.browser.model.splits == 1);
    w.browser.model.tabs[7].pinned = true;  // tabs 8 and 9
    w.browser.model.tabs[8].pinned = true;
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {8, 9}), 1, 1);
    const auto i8 = *w.sidebar->FindTabIndexById(&w.browser.model, 8);
    assert(w.sidebar->replies.back().first && w.browser.model.IsTabPinned(i8) && w.browser.model.IsTabPinned(i8 + 1));
    assert(w.browser.model.GetSplitForTab(i8) && w.browser.model.GetSplitForTab(i8 + 1)->s == w.browser.model.GetSplitForTab(i8)->s);
  }
  for (int how = 0; how < 3; ++how) {
    World w(4);  // 1 shown
    const int replies = zan::g_replies;
    w.browser.model.on_split = [&] {
      if (how == 0) {
        w.sidebar->browser = &w.other;
        w.browser.owned.reset();
      }
      if (how == 1) w.sidebar.reset();
      if (how == 2) w.sidebar->active_space_id_ = "h";
    };
    w.sidebar->HandleTabBatch(&w.browser.model, Params("split", {3, 5}), 1, 1);
    if (how == 1) {
      assert(!w.sidebar && zan::g_replies == replies && w.browser.model.GetActiveWebContents()->id == 1);
      continue;
    }
    assert(w.sidebar->replies.back().first && w.r("done") == 2 && w.stopped() == (how == 0 ? "strip" : "space"));
    // (another Space shown: its own tab shown is not taken from it)
    if (how == 2) assert(w.browser.model.GetActiveWebContents()->id == 1 && w.c().pushes == 1);
  }
  // i2) another Space, more: no toSpace; a split's other half in a folded folder; blank, new-tab and pinned tabs
  // go as any; the strip gone or switched, or another Space shown mid-batch: the window never follows
  {
    World w(4);
    w.browser.model.tabs[1].split = "s";  // tabs 2 and 3, a split; 3 in the folded folder f
    w.browser.model.tabs[2].split = "s";
    w.sidebar->tab_placements_by_profile_["Default"][3] = {"w", "f"};
    base::DictValue f;
    f.Set("id", base::Value("f"));
    f.Set("spaceId", base::Value("w"));
    f.Set("collapsed", base::Value(true));
    w.sidebar->cached_folders_[0] = base::Value(f);
    w.sidebar->HandleTabBatch(&w.browser.model, Params("space", {2, 4}), 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "batch_invalid");
    base::DictValue half = Params("space", {2, 4});
    half.Set("toSpace", base::Value("h"));
    w.sidebar->HandleTabBatch(&w.browser.model, half, 1, 1);
    assert(!w.sidebar->replies.back().first && w.err() == "split_apart");
    assert(w.sidebar->tab_placements_by_profile_["Default"].size() == 1 && w.c().pushes == 0);
  }
  {
    World w(4);
    w.browser.model.GetWebContentsAt(3)->url = "chrome://newtab/";  // tab 4
    w.browser.model.GetWebContentsAt(4)->url = "about:blank";       // tab 5
    w.browser.model.tabs[5].pinned = true;                          // tab 6
    base::DictValue p = Params("space", {4, 5, 6});
    p.Set("toSpace", base::Value("h"));
    w.sidebar->HandleTabBatch(&w.browser.model, p, 1, 1);
    assert(w.sidebar->replies.back().first && w.r("done") == 3 && w.c().pushes == 1);
    for (int id : {4, 5, 6}) assert(w.sidebar->tab_placements_by_profile_["Default"].at(id).space_id == "h");
    assert(w.browser.model.IsTabPinned(5) && w.sidebar->active_space_id_ == "w");
  }
  for (int how = 0; how < 3; ++how) {
    World w(4);  // 1 shown, asked with 3: 1 goes first, then the step's write sets this off
    base::DictValue t;
    t.Set("id", base::Value("t"));
    t.Set("profileId", base::Value("Default"));
    w.sidebar->cached_spaces_.push_back(base::Value(t));
    zan::g_saved_space.clear();
    w.sidebar->on_save = [&] {
      w.sidebar->on_save = nullptr;
      if (how == 0) {
        w.sidebar->browser = &w.other;
        w.browser.owned.reset();
      }
      if (how == 1) w.sidebar->browser = &w.other;
      if (how == 2) w.sidebar->active_space_id_ = "t";
    };
    base::DictValue p = Params("space", {1, 3});
    p.Set("toSpace", base::Value("h"));
    w.sidebar->HandleTabBatch(&w.browser.model, p, 1, 1);
    assert(w.sidebar->replies.back().first && w.r("done") == 1 && w.stopped() == (how == 2 ? "space" : "strip"));
    assert(w.sidebar->active_space_id_ == (how == 2 ? "t" : "w") && zan::g_saved_space.empty());
    assert(w.sidebar->tab_placements_by_profile_["Default"].at(1).space_id == "h");
    assert(!w.sidebar->tab_placements_by_profile_["Default"].contains(3));
  }
  std::printf("TAB_BATCH_HOST_TEST_OK (IS_WIN=%d; Mock host)\n", ZAN_TEST_IS_WIN);
  return 0;
}
"""


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--sizes", default="30", help="batch sizes to count, e.g. 30,120,800")
    args = parser.parse_args()
    cxx = os.environ.get("CXX", "clang++")
    is_unix = platform.system() in ("Darwin", "Linux")
    sizes = [s for s in args.sizes.split(",") if s]
    with TemporaryDirectory() as td:
        src = Path(td) / "tab_batch_host.cc"
        src.write_text(HARNESS, encoding="utf-8")
        for win in (0, 1):
            exe = Path(td) / f"tab_batch_host_{win}"
            cmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'engine/overlay'}", "-O1",
                   f"-DZAN_TEST_IS_WIN={win}"]
            if is_unix:
                cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
            subprocess.run(cmd + [str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe), *sizes], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
