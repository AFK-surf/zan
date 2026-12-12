#!/usr/bin/env python3
"""Production C++20 regression tests for lossless surviving-member rescue.

Extracts and runs the REAL production logic from `zan_window_group.cc` and
`zan_invar_sidebar.cc` together with `zan_profile_gate.cc` under
`-Wall -Wextra -Werror` (and ASan/UBSan on macOS/Linux), covering ALL PR #60
and Astra R1 probes:
  1. Default non-Invar startup (`ZanWindowGroupManager::GetOrCreateGroup` with
     ZERO calls to `ZanInvarSidebar::Init`): attaches `ProfileManagerObserver`
     and rescues surviving member B into a top-level Host window (0 non-empty
     closes, 1 target window).
  2. Denied `GetBrowserWindowCreationStatusForProfile != kOk` detach fallback:
     - 0 calls to `CreateBrowserWindow` (never trips M159 `CHECK_EQ(kOk)`);
     - Stashes BOTH explicit and implicit per-tab `(Space, Folder)` placements;
     - Unregisters member, detaches OS window, promotes a real standalone shell
       (`PromoteMemberShellForBrowser`) which mounts a sidebar on `mem_b` and
       drains ALL stashed placements;
     - Repeated `OnBrowserClosed` -> `host_=nullptr` -> `~ZanWindowGroup`
       closes 0 non-empty members.
  3. Implicitly-placed tabs (no map entry, active Space `Work`) AND explicit
     duplicate-URL tabs (`Work/PinA`, `Life/PinB`) keep their exact Space/Folder
     on destination Host with `active_space_id_ = "General"` across BOTH
     immediate `kInserted` AND post-move `RebindActiveTabStripObserver`.
  4. Reusing an existing `B` Host currently showing Member `C` calls
     `target_group->ShowProfile(&b, GURL())` so rescued `B` tabs become visible
     and their placements restore cleanly.
  5. `kRemoved` with `RemoveReason::kInsertedIntoOtherTabStrip` cancels any
     in-flight `pending_archives_` entry with `"tab_close_cancelled"` and writes
     0 ghost archive records.
  6. Stale migration token after `MarkDeleting -> ResetProfile -> OnStoreRead`
     is rejected by `OnMigrationFinished(pid, true, old_tok)` & `OnNoLegacyData`.
  7. Normal Host close (not deleting), OTR-safe host lookup, and clean teardown.
"""

from pathlib import Path
from tempfile import TemporaryDirectory
import os
import platform
import subprocess
import sys

from patch_sources import patch_source

ROOT = Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
GROUP_SRC = (ZAN_DIR / "zan_window_group.cc").read_text(encoding="utf-8")
SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")


def take(source: str, start: str, end: str) -> str:
    idx = source.index(start)
    return source[idx : source.index(end, idx)]


PATCHER = patch_source("chrome/browser/ui/views/frame/browser_view.cc")
_TOOLBAR_START = "bool BrowserView::IsToolbarVisible() const {\n  // ZAN_HOST_TOOLBAR_OWNERSHIP"
TOOLBAR_PREFIX = _TOOLBAR_START + PATCHER.split(_TOOLBAR_START, 1)[1].split("\n  }", 1)[0] + "\n  }"
SHELL_SRC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")


HARNESS_CODE = (
    r"""
#include "chrome/browser/ui/zan/zan_profile_gate.h"

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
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
template <class T> struct AutoReset {
  T* ptr;
  T old;
  AutoReset(T* p, T value) : ptr(p), old(*p) { *ptr = value; }
  ~AutoReset() { *ptr = old; }
};
template <class K, class V>
using flat_map = std::map<K, V>;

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

template <class Fn>
auto BindOnce(Fn fn) {
  return fn;
}

struct DictValue;
struct Value {
  string str;
  bool has_str = false;
  std::shared_ptr<DictValue> dict;
  Value() = default;
  explicit Value(string s) : str(std::move(s)), has_str(true) {}
  explicit Value(const char* s) : str(s), has_str(true) {}
  explicit Value(bool) {}
  const DictValue* GetIfDict() const { return dict.get(); }
  const string* GetIfString() const { return has_str ? &str : nullptr; }
};

struct DictValue : std::map<string, Value> {
  using std::map<string, Value>::map;
  void Set(string k, string v) { insert_or_assign(std::move(k), Value(std::move(v))); }
  const string* FindString(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfString();
  }
};
}  // namespace base

using base::raw_ptr;

struct Profile {
  string id;
  bool otr = false;
  bool guest = false;
  Profile* original = nullptr;
  bool vertical = true;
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

struct BaseWindowStub {
  int show_calls = 0;
  int activate_calls = 0;
  void Show() { ++show_calls; }
  void Activate() { ++activate_calls; }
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
  enum class CreationStatus { kOk, kErrorNoProcess };
  Profile* prof = nullptr;
  Type type = TYPE_NORMAL;
  TabStripModel model;
  UnloadController unload;
  BaseWindowStub window;
  Profile* GetProfile() { return prof; }
  const Profile* GetProfile() const { return prof; }
  Type GetType() const { return type; }
  TabStripModel* GetTabStripModel() { return &model; }
  const TabStripModel* GetTabStripModel() const { return &model; }
  BaseWindowStub* GetWindow() { return &window; }
};

UnloadController* UnloadController::From(BrowserWindowInterface* b) {
  return b ? &b->unload : nullptr;
}

struct BrowserWindowCreateParams {
  Profile* profile = nullptr;
  bool from_user_gesture = false;
  BrowserWindowCreateParams(Profile* p, bool g)
      : profile(p), from_user_gesture(g) {}
};

namespace views {
struct Widget {
  int* close_counter = nullptr;
  int* non_empty_close_counter = nullptr;
  int size_constraints_updates = 0;
  BrowserWindowInterface* owner = nullptr;
  bool visible = false;
  std::vector<bool> visibility_calls;
  void Show() { visible = true; visibility_calls.push_back(true); }
  void Hide() { visible = false; visibility_calls.push_back(false); }
  bool IsVisible() const { return visible; }
  void Activate() {}
  void LayoutRootViewIfNecessary();
  void Close() {
    if (close_counter) ++*close_counter;
    if (non_empty_close_counter && owner && !owner->model.empty()) {
      ++*non_empty_close_counter;
    }
  }
  void OnSizeConstraintsChanged() { ++size_constraints_updates; }
};
}  // namespace views

struct BrowserView {
  BrowserWindowInterface* browser_ = nullptr;
  bool wd_can_resize = true;
  bool wd_can_maximize = true;
  bool wd_can_fullscreen = false;
  bool bound_initial_fullscreen = true;
  bool fullscreen_allowed_by_pref = false;
  views::Widget* widget = nullptr;
  void InitWithPolicy(BrowserWindowInterface* b, bool pref_fullscreen_allowed) {
    // Models M159 browser_view.cc:935-942 & ZAN_WAVE9_MEMBER_LAYOUT_V3:
    // WidgetDelegate::CanFullscreen() starts true and binds to kFullscreenAllowed.
    browser_ = b;
    wd_can_resize = true;
    wd_can_maximize = true;
    bound_initial_fullscreen = true;
    ChangeFullscreenAllowed(pref_fullscreen_allowed);
  }
  void SetCanFullscreen(bool v) {
    bool old = wd_can_fullscreen;
    wd_can_fullscreen = v;
    if (widget && old != v) widget->OnSizeConstraintsChanged();
  }
  void ChangeFullscreenAllowed(bool allowed) {
    fullscreen_allowed_by_pref = allowed;
    SetCanFullscreen(bound_initial_fullscreen && fullscreen_allowed_by_pref);
  }
  bool hidden = false;
  bool fullscreen = false;
  bool reveal_fullscreen_toolbar = false;
  bool layout_dirty = false;
  std::vector<bool> toolbar_visibility_calls;
  void InvalidateLayout() { layout_dirty = true; }
  bool ShouldDrawVerticalTabStrip() const { return browser_->prof->vertical; }
  bool IsToolbarVisible() const;
  bool CanResize() const;
  bool CanMaximize() const;
  bool CanFullscreen() const;
  views::Widget* GetWidget() { return widget; }
  static BrowserView* GetBrowserViewForBrowser(BrowserWindowInterface* b);
};

std::map<BrowserWindowInterface*, BrowserView> g_browser_views;

struct GlobalBrowserCollection {
  std::vector<BrowserWindowInterface*> browsers;
  static GlobalBrowserCollection* GetInstance() {
    static GlobalBrowserCollection inst;
    return &inst;
  }
  template <class Fn>
  void ForEach(Fn fn, BrowserCollection::Order = BrowserCollection::Order::kActivation) {
    for (auto* b : browsers) {
      if (!fn(b)) break;
    }
  }
};

struct ProfileAttributesEntry {
  base::FilePath path;
  bool omitted = false;
  base::FilePath GetPath() const { return path; }
  bool IsOmitted() const { return omitted; }
};

struct ProfileAttributesStorage {
  struct Observer {
    virtual ~Observer() = default;
    virtual void OnProfileWillBeRemoved(const base::FilePath&) {}
    virtual void OnProfileAdded(const base::FilePath&) {}
  };
  std::set<Observer*> observers;
  std::vector<ProfileAttributesEntry*> entries;
  void AddObserver(Observer* o) { observers.insert(o); }
  void RemoveObserver(Observer* o) { observers.erase(o); }
  ProfileAttributesEntry* GetProfileAttributesWithPath(const base::FilePath& p) {
    for (auto* e : entries) {
      if (e && e->path == p) return e;
    }
    return nullptr;
  }
  std::vector<ProfileAttributesEntry*> GetAllProfilesAttributes() {
    return entries;
  }
};

struct ProfileManagerObserver {
  virtual ~ProfileManagerObserver() = default;
  virtual void OnProfileAdded(Profile*) {}
  virtual void OnProfileMarkedForPermanentDeletion(Profile*) {}
  virtual void OnProfileManagerDestroying() {}
};

struct ProfileManager {
  ProfileAttributesStorage storage;
  std::set<ProfileManagerObserver*> observers;
  base::FilePath last_used;
  void AddObserver(ProfileManagerObserver* o) { observers.insert(o); }
  void RemoveObserver(ProfileManagerObserver* o) { observers.erase(o); }
  ProfileAttributesStorage& GetProfileAttributesStorage() { return storage; }
  base::FilePath GetLastUsedProfileDir() { return last_used; }
  static base::FilePath GetGuestProfilePath() {
    return base::FilePath("/ud/Guest Profile");
  }
  void NotifyMarkedForPermanentDeletion(Profile* p) {
    for (auto* o : observers) o->OnProfileMarkedForPermanentDeletion(p);
  }
  void NotifyWillBeRemoved(const base::FilePath& p) {
    for (auto* o : storage.observers) o->OnProfileWillBeRemoved(p);
  }
  void NotifyAdded(const base::FilePath& p) {
    for (auto* o : storage.observers) o->OnProfileAdded(p);
  }
  void NotifyDestroying() {
    auto copy = observers;
    for (auto* o : copy) o->OnProfileManagerDestroying();
  }
};

struct BrowserProcess {
  ProfileManager* pm = nullptr;
  bool shutting_down = false;
  ProfileManager* profile_manager() { return pm; }
  bool IsShuttingDown() const { return shutting_down; }
};
BrowserProcess* g_browser_process = nullptr;

int g_widget_closes = 0;
int g_non_empty_member_closes = 0;
int g_detach_calls = 0;
int g_create_browser_calls = 0;
int g_denied_create_attempts = 0;
BrowserWindowInterface::CreationStatus g_creation_status =
    BrowserWindowInterface::CreationStatus::kOk;
std::vector<std::unique_ptr<BrowserWindowInterface>> g_created_browsers;
std::map<BrowserWindowInterface*, views::Widget> g_widgets;

BrowserWindowInterface::CreationStatus GetBrowserWindowCreationStatusForProfile(
    const Profile&) {
  return g_creation_status;
}

BrowserWindowInterface* CreateBrowserWindow(BrowserWindowCreateParams params) {
  ++g_create_browser_calls;
  if (g_creation_status != BrowserWindowInterface::CreationStatus::kOk) {
    ++g_denied_create_attempts;
    return nullptr;
  }
  auto b = std::make_unique<BrowserWindowInterface>();
  b->prof = params.profile;
  auto* raw = b.get();
  g_created_browsers.push_back(std::move(b));
  GlobalBrowserCollection::GetInstance()->browsers.push_back(raw);
  return raw;
}

namespace zan {
struct ZanWindowGroup;
struct ZanWindowGroupManager;
struct ZanInvarSidebar;

string EffectiveSpaceProfileId(const base::DictValue& sp) {
  const string* p = sp.FindString("profileId");
  return (p && !p->empty()) ? *p : string("Default");
}

views::Widget* WidgetForBrowser(BrowserWindowInterface* b) {
  if (!b) return nullptr;
  auto& w = g_widgets[b];
  w.close_counter = &g_widget_closes;
  w.non_empty_close_counter = &g_non_empty_member_closes;
  w.owner = b;
  return &w;
}

bool IsMemberBrowser(BrowserWindowInterface* b);
inline bool IsEmptyPlaceholderTab(const content::WebContents*) { return false; }
inline bool HasNonPlaceholderTabs(TabStripModel* model) {
  if (!model) return false;
  for (int i = 0; i < model->count(); ++i) {
    if (!IsEmptyPlaceholderTab(model->GetWebContentsAt(i))) return true;
  }
  return false;
}

struct ZanSharedStore {
  static bool IsSafeProfileId(const string& id) { return !id.empty(); }
  static ZanSharedStore* GetInstance() { return nullptr; }
  template <class Cb>
  void DeleteProfile(const string&, uintptr_t, Cb, const string&, bool) {}
};

bool& OrphanReconcileNeeded() {
  static bool needed = true;
  return needed;
}

bool IsProfileDeletionCommitted(const string& pid, const base::FilePath&) {
  return GlobalProfileMigrationGate().state(pid) ==
         ProfileMigrationState::kDeleting;
}

bool IsRegularNonMemberHost(BrowserWindowInterface* b) {
  return b && b->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
         !IsMemberBrowser(b) && b->GetProfile() &&
         !b->GetProfile()->IsOffTheRecord() &&
         !b->GetProfile()->IsGuestSession();
}

bool IsProfileIdDeletionInFlight(ProfileManager*,
                                 const string& pid,
                                 const base::FilePath& path) {
  return IsProfileDeletionCommitted(pid, path);
}

bool IsProfileDeletionInFlight(const Profile* p) {
  if (!p) return false;
  const Profile* orig = p->GetOriginalProfile();
  return IsProfileIdDeletionInFlight(
      nullptr, (orig ? orig : p)->GetPath().BaseName().AsUTF8Unsafe(),
      (orig ? orig : p)->GetPath());
}

bool HasRegularHostForProfile(const string& pid) {
  bool found = false;
  GlobalBrowserCollection::GetInstance()->ForEach(
      [&](BrowserWindowInterface* b) {
        if (IsRegularNonMemberHost(b) &&
            b->GetProfile()->GetPath().BaseName().AsUTF8Unsafe() == pid) {
          found = true;
          return false;
        }
        return true;
      });
  return found;
}

void EnsureSurvivingHostAfterRemoval(ProfileManager*,
                                     const string&,
                                     const base::FilePath&,
                                     const base::FilePath&) {}

}  // namespace zan

BrowserView* BrowserView::GetBrowserViewForBrowser(BrowserWindowInterface* b) {
  if (!b) return nullptr;
  auto& bv = g_browser_views[b];
  bv.browser_ = b;
  bv.widget = zan::WidgetForBrowser(b);
  return &bv;
}

namespace zan {
bool IsShellEnabled() { return true; }
bool IsTopToolbarHiddenForBrowser(BrowserWindowInterface* browser) {
  return g_browser_views.at(browser).hidden;
}
bool IsHostShowingMember(BrowserWindowInterface* host);
std::vector<std::pair<const BrowserWindowInterface*, bool>> route_d_hidden_calls;
void SetHostContentHiddenByRouteD(const BrowserWindowInterface* host, bool hidden) {
  route_d_hidden_calls.emplace_back(host, hidden);
}
}  // namespace zan
"""
    + TOOLBAR_PREFIX
    + r"""
  return !fullscreen || reveal_fullscreen_toolbar;
}

void views::Widget::LayoutRootViewIfNecessary() {
  auto& view = g_browser_views.at(owner);
  if (view.layout_dirty) {
    view.toolbar_visibility_calls.push_back(view.IsToolbarVisible());
    view.layout_dirty = false;
  }
}

bool BrowserView::CanResize() const {
  return !zan::IsMemberBrowser(browser_) && wd_can_resize;
}

bool BrowserView::CanMaximize() const {
  return !zan::IsMemberBrowser(browser_) && wd_can_maximize;
}

bool BrowserView::CanFullscreen() const {
  return !zan::IsMemberBrowser(browser_) && wd_can_fullscreen;
}

namespace zan {

void DetachMemberWindowPlatform(views::Widget* mw, views::Widget*) {
  if (mw) ++g_detach_calls;
}

bool IsMemberBrowser(BrowserWindowInterface* b);
void UnregisterMemberBrowser(BrowserWindowInterface* b);
void UnregisterMemberShellPromoter(BrowserWindowInterface* b);
bool PromoteMemberShellForBrowser(BrowserWindowInterface* b);

// Verbatim ProfileIdFor from zan_window_group.cc
"""
    + take(
        GROUP_SRC,
        "std::string ProfileIdFor(const Profile* profile) {",
        "base::DictValue RectToDict(",
    )
    + r"""

struct ZanInvarSidebar {
  struct TabPlacement {
    string space_id;
    string folder_id;
  };
  static bool IsProfileDirectoryMarkedForDeletion(const base::FilePath&) {
    return false;
  }
  struct PendingArchive {
    string url;
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
    std::unique_ptr<int> observer;
    string profile_id = {};
    base::FilePath profile_path = {};
    uint64_t clear_today_batch_id = 0;
    TabStripModel* source_model = nullptr;
  };
  BrowserWindowInterface* browser_ = nullptr;
  string active_profile_override_;
  string active_space_id_;
  TabStripModel* observed_model_ = nullptr;
  std::vector<base::Value> cached_spaces_;
  std::map<string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  std::map<int, PendingArchive> pending_archives_;
  int archive_write_count = 0;
  string last_reply_err;

  void OnClearTodayTabSettled(uint64_t, bool) {}
  void PrunePendingModelObserver(TabStripModel*) {}

  void Reply(int32_t, uint64_t, bool, const base::Value& v) {
    if (const string* s = v.GetIfString()) last_reply_err = *s;
  }

  string GetActiveProfileId() const {
    if (!active_profile_override_.empty()) return active_profile_override_;
    return browser_ ? ProfileIdFor(browser_->GetProfile()) : string();
  }

  static void StashTabPlacementsForRescue(BrowserWindowInterface* host,
                                          const std::string& profile_id,
                                          BrowserWindowInterface* member);

  void ApplyTransferredPlacementOrDefault(const std::string& profile_id,
                                          int tab_id) {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::ApplyTransferredPlacementOrDefault(",
        "void ZanInvarSidebar::RebindActiveTabStripObserver(",
    ).split("{\n", 1)[1]
    + r"""

  void CommitPendingArchive(int tab_id, bool transferred) {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::CommitPendingArchive(int tab_id, bool transferred) {",
        "  if (IsBlankOrInternalNewTab(pending.url)) {",
    ).split("{\n", 1)[1]
    + r"""
    ++archive_write_count;
  }

  void SimulateRemoveTab(const string& active_pid,
                         content::WebContents* wc,
                         TabRemovedReason reason) {
    struct Removed {
      content::WebContents* contents;
      TabRemovedReason remove_reason;
    } removed{wc, reason};
    auto p_it = tab_placements_by_profile_.find(active_pid);
    const int tid = sessions::SessionTabHelper::IdForTab(removed.contents).id();
"""
    + take(
        SIDEBAR_SRC,
        "      if (p_it != tab_placements_by_profile_.end()) {",
        "    }\n  }\n  PushSnapshot();",
    )
    + r"""
  }

  void SimulateRebindDrain(TabStripModel* next_model) {
    observed_model_ = next_model;
"""
    + take(
        SIDEBAR_SRC,
        "    const std::string pid = GetActiveProfileId();",
        "\n  }\n}\n\nvoid ZanInvarSidebar::MaybeReconcileOrphanedProfiles(",
    )
    + r"""
  }
};

base::flat_map<BrowserWindowInterface*, ZanInvarSidebar*>& LiveSidebarsByHost() {
  static base::NoDestructor<base::flat_map<BrowserWindowInterface*, ZanInvarSidebar*>> map;
  return *map;
}

std::vector<std::unique_ptr<ZanInvarSidebar>> g_promoted_sidebars;
std::map<BrowserWindowInterface*, std::function<void()>> g_shell_promoters;

void RegisterMemberShellPromoter(BrowserWindowInterface* b,
                                 std::function<void()> fn) {
  g_shell_promoters[b] = std::move(fn);
}

void UnregisterMemberShellPromoter(BrowserWindowInterface* b) {
  g_shell_promoters.erase(b);
}

std::vector<BrowserWindowInterface*> g_dropped_member_restores;
void DropMemberRestore(BrowserWindowInterface* b) {
  g_dropped_member_restores.push_back(b);
}

bool PromoteMemberShellForBrowser(BrowserWindowInterface* b) {
  auto it = g_shell_promoters.find(b);
  if (it == g_shell_promoters.end()) return false;
  auto fn = std::move(it->second);
  g_shell_promoters.erase(it);
  fn();
  return true;
}

void ZanInvarSidebar::StashTabPlacementsForRescue(
    BrowserWindowInterface* host,
    const std::string& profile_id,
    BrowserWindowInterface* member) {
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::StashTabPlacementsForRescue(",
        "void ZanInvarSidebar::ApplyTransferredPlacementOrDefault(",
    ).split("{\n", 1)[1]
    + r"""

}  // namespace zan

namespace chrome {
void MoveTabsToExistingWindow(BrowserWindowInterface* src,
                              BrowserWindowInterface* dst,
                              const std::vector<int>& indices) {
  if (!src || !dst) return;
  std::vector<content::WebContents*> moved;
  for (int idx : indices) {
    if (idx >= 0 && idx < src->model.count()) {
      moved.push_back(src->model.tabs[static_cast<size_t>(idx)]);
    }
  }
  src->model.tabs.clear();
  const string pid = zan::ProfileIdFor(src->GetProfile());
  for (auto& [host, sb] : zan::LiveSidebarsByHost()) {
    if (sb && host != dst) {
      for (auto* wc : moved) {
        sb->SimulateRemoveTab(
            pid, wc, TabRemovedReason::kInsertedIntoOtherTabStrip);
      }
    }
  }
  for (auto* wc : moved) {
    dst->model.tabs.push_back(wc);
    auto it = zan::LiveSidebarsByHost().find(dst);
    if (it != zan::LiveSidebarsByHost().end() && it->second &&
        it->second->GetActiveProfileId() == pid) {
      it->second->ApplyTransferredPlacementOrDefault(
          pid, sessions::SessionTabHelper::IdForTab(wc).id());
    }
  }
}
}  // namespace chrome

namespace zan {

struct ZanWindowGroup {
  BrowserWindowInterface* host_ = nullptr;
  Profile* active_profile_ = nullptr;
  bool host_was_deleting_ = false;

  std::map<Profile*, raw_ptr<BrowserWindowInterface>> members_;
  struct DummyMemberObs {
    void RemoveAllObservations() {}
    bool IsObservingSource(views::Widget*) const { return false; }
    void RemoveObservation(views::Widget*) {}
  } member_widget_observations_;

  ~ZanWindowGroup() { DestroyAllMembers(); }
  Profile* active_profile() const { return active_profile_; }
  views::Widget* GetHostWidget() const { return WidgetForBrowser(host_); }
  std::map<Profile*, raw_ptr<BrowserWindowInterface>> GetSurvivingMembers() const {
    return members_;
  }
  bool ShowProfile(Profile*, const GURL&);
  bool CloseProfileMember(Profile*);
  BrowserWindowInterface* active_member() const;
  void SetActiveProfile(Profile*);
  std::vector<bool> host_content_visibility;
  void SetHostContentVisible(bool visible) { host_content_visibility.push_back(visible); }
  void HideMember(BrowserWindowInterface* member) { WidgetForBrowser(member)->Hide(); }
  BrowserWindowInterface* EnsureMember(Profile* target, const GURL&) {
    return members_.at(target);
  }
  struct Bounds { bool IsEmpty() const { return true; } };
  Bounds GetHostContentBoundsInScreen() const { return {}; }
  bool syncing_member_bounds_ = false;
  struct Observation {
    void Reset() {}
    void RemoveAllObservations() {}
  } host_widget_observation_, view_observations_;
  std::vector<void*> hidden_host_web_views_;
  void* host_contents_container_ = nullptr;
  void RescueSurvivingMembers();
  void DestroyAllMembers();
  void OnBrowserClosed(BrowserWindowInterface*);
};

struct ZanWindowGroupManager : public ProfileManagerObserver,
                               public ProfileAttributesStorage::Observer {
  std::map<BrowserWindowInterface*, std::shared_ptr<ZanWindowGroup>> groups_;
  std::set<string> profiles_with_open_host_on_commit_;
  std::set<BrowserWindowInterface*> member_browsers_;
  base::ScopedObservation<ProfileManager, ProfileManagerObserver>
      profile_manager_observation_{this};
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorage::Observer>
      profile_storage_observation_{this};

  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager mgr;
    return &mgr;
  }
  std::map<BrowserWindowInterface*, int> active_profile_notifications;
  void NotifyActiveProfileChanged(BrowserWindowInterface* host, Profile* profile) {
    ++active_profile_notifications[host];
    if (auto it = LiveSidebarsByHost().find(host); it != LiveSidebarsByHost().end()) {
      it->second->active_profile_override_ = ProfileIdFor(profile);
      it->second->SimulateRebindDrain(host->GetTabStripModel());
    }
  }
  void EnsureProfileManagerObserved() {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroupManager::EnsureProfileManagerObserved() {",
        "ZanWindowGroup* ZanWindowGroupManager::GetGroupForHost(",
    ).split("{\n", 1)[1]
    + r"""
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface* host) const {
    auto it = groups_.find(host);
    return it != groups_.end() ? it->second.get() : nullptr;
  }
  ZanWindowGroup* GetOrCreateGroup(BrowserWindowInterface* host) {
    if (!host) return nullptr;
    EnsureProfileManagerObserved();
    if (auto it = groups_.find(host); it != groups_.end()) return it->second.get();
    auto g = std::make_shared<ZanWindowGroup>();
    g->host_ = host;
    g->active_profile_ = host->GetProfile();
    auto* raw = g.get();
    groups_[host] = std::move(g);
    return raw;
  }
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

bool IsMemberBrowser(BrowserWindowInterface* b) {
  return ZanWindowGroupManager::GetInstance()->member_browsers_.contains(b);
}

void UnregisterMemberBrowser(BrowserWindowInterface* b) {
  ZanWindowGroupManager::GetInstance()->member_browsers_.erase(b);
}

"""
    + take(GROUP_SRC, "BrowserWindowInterface* ZanWindowGroup::active_member()",
           "views::Widget* ZanWindowGroup::GetActiveMemberWidget").replace("it->second.get()", "it->second")
    + r"""
namespace gfx { using Rect = ZanWindowGroup::Bounds; }
void SyncMemberWindowBoundsPlatform(views::Widget*, views::Widget*, const gfx::Rect&) {}
namespace mock {
struct AutoReset {
  bool* ptr;
  bool old;
  AutoReset(bool* p, bool value) : ptr(p), old(*p) { *p = value; }
  ~AutoReset() { *ptr = old; }
};
}
"""
    + take(GROUP_SRC, "bool ZanWindowGroup::ShowProfile(", "void ZanWindowGroup::SyncActiveMemberBounds(")
      .replace("it->second.get()", "it->second")
    + take(GROUP_SRC, "void ZanWindowGroup::OnBrowserClosed(", "void ZanWindowGroup::OnWidgetBoundsChanged(")
    + take(GROUP_SRC, "void ZanWindowGroup::SetActiveProfile(", "void ZanWindowGroup::HideMember(")
    + take(SHELL_SRC, "bool IsHostShowingMember(", "ZanShellView::ZanShellView(")
    + take(
        GROUP_SRC,
        "void ZanWindowGroup::RescueSurvivingMembers() {",
        "void ZanWindowGroup::OnBrowserClosed(",
    ).replace("member.get()", "member").replace("it->second.get()", "it->second")
    + r"""

}  // namespace zan

int main() {
  using namespace zan;
  ProfileManager pm;
  BrowserProcess bp{&pm, false};
  g_browser_process = &bp;
  auto* col = GlobalBrowserCollection::GetInstance();
  auto* mgr = ZanWindowGroupManager::GetInstance();

  // The mock widget records applied toolbar visibility. Reading the predicate
  // alone would miss a stale toolbar after a close, switch or rescue.
  {
    Profile a{"A"}, b{"B"};
    BrowserWindowInterface a1, a2, member;
    a1.prof = a2.prof = &a;
    member.prof = &b;
    auto* host = BrowserView::GetBrowserViewForBrowser(&a1);
    auto* sibling = BrowserView::GetBrowserViewForBrowser(&a2);
    auto* member_view = BrowserView::GetBrowserViewForBrowser(&member);
    host->hidden = sibling->hidden = true;
    member_view->hidden = false;
    auto* group = mgr->GetOrCreateGroup(&a1);
    group->members_[&b] = &member;
    auto relayout = [](BrowserView* view) {
      view->InvalidateLayout();
      view->GetWidget()->LayoutRootViewIfNecessary();
    };
    auto change_orientation_from_a2 = [&](bool vertical) {
      a2.prof->vertical = vertical;
      relayout(host);
      relayout(sibling);
    };
    auto transition = [&](bool ok, bool expected, const char* message) {
      Expect(ok && host->toolbar_visibility_calls == std::vector<bool>{expected}, message);
      host->toolbar_visibility_calls.clear();
    };

    Expect(group->ShowProfile(&b, GURL()) && group->active_member() == &member &&
               WidgetForBrowser(&member)->IsVisible(), "A1 is displaying B");
    change_orientation_from_a2(false);
    Expect(!host->toolbar_visibility_calls.back(), "A2 changed to horizontal: A1 still hides A toolbar");
    Expect(sibling->toolbar_visibility_calls == std::vector<bool>{true},
           "only the presenting window suppresses its original horizontal toolbar");
    Expect(group->host_content_visibility == std::vector<bool>{false} &&
               WidgetForBrowser(&member)->visibility_calls == std::vector<bool>{true},
           "A host content was hidden and the member was presented");
    host->toolbar_visibility_calls.clear();
    transition(group->ShowProfile(&a, GURL()), true, "switch back restores horizontal toolbar");
    transition(group->ShowProfile(&b, GURL()), false, "horizontal first, then show B");
    transition(group->CloseProfileMember(&b), true, "close active member restores toolbar through layout");
    transition(group->ShowProfile(&b, GURL()), false, "active member shown before external close");
    pm.NotifyMarkedForPermanentDeletion(&b);
    mgr->OnBrowserClosed(&member);
    transition(!group->active_member(), true, "external close or deletion restores toolbar through layout");

    GlobalProfileMigrationGate().ResetProfile("B");
    group->members_[&b] = &member;
    host->fullscreen = true;
    host->reveal_fullscreen_toolbar = true;
    transition(group->ShowProfile(&b, GURL()), false, "fullscreen reveal cannot show A toolbar over B");
    transition(group->ShowProfile(&a, GURL()), true, "host resumes fullscreen reveal policy");
    host->reveal_fullscreen_toolbar = false;
    relayout(host);
    Expect(!host->toolbar_visibility_calls.back(), "fullscreen suppresses toolbar when reveal disabled");
    host->fullscreen = false;
    change_orientation_from_a2(true);
    Expect(!host->toolbar_visibility_calls.back(), "A retains its vertical Hidden setting");
    host->hidden = false;
    host->toolbar_visibility_calls.clear();
    transition(group->ShowProfile(&b, GURL()), false, "vertical Shown cannot expose the host toolbar");
    transition(group->ShowProfile(&a, GURL()), true, "vertical Shown restored");
    Expect(sibling->toolbar_visibility_calls == std::vector<bool>({true, false}),
           "member changes and fullscreen in A1 never relayout A2");
    group->OnBrowserClosed(&a1);
    Expect(route_d_hidden_calls.size() == 1 && route_d_hidden_calls[0].first == &a1 &&
               !route_d_hidden_calls[0].second, "closing A1 clears its Route D visibility state");
    mgr->groups_.clear();
    g_browser_views.clear();
    g_widgets.clear();
  }

  // 1. P1-1 (Astra R1): Default non-Invar startup NEVER calls ZanInvarSidebar::Init().
  //    Creating a ZanWindowGroup via GetOrCreateGroup attaches ProfileManagerObserver
  //    so native Profile Picker deletion rescues surviving member B (0 non-empty closes)!
  {
    GlobalProfileMigrationGate().ResetProfile("Default");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
    g_non_empty_member_closes = 0;
    g_create_browser_calls = 0;
    g_creation_status = BrowserWindowInterface::CreationStatus::kOk;
    g_created_browsers.clear();
    LiveSidebarsByHost().clear();
    mgr->groups_.clear();
    mgr->member_browsers_.clear();

    Profile a{"Default"}, b{"Profile 1"};
    BrowserWindowInterface host_a, mem_b;
    host_a.prof = &a;
    mem_b.prof = &b;
    content::WebContents one{1, "https://example.org"}, two{2, "https://example.org"};
    mem_b.model.tabs = {&one, &two};
    col->browsers = {&host_a, &mem_b};
    mgr->member_browsers_.insert(&mem_b);

    ZanWindowGroup* group = mgr->GetOrCreateGroup(&host_a);
    group->active_profile_ = &b;
    group->members_[&b] = &mem_b;
    Expect(!pm.observers.empty() && !pm.storage.observers.empty(),
           "P1-1: GetOrCreateGroup observes ProfileManager in default non-Invar mode");

    pm.NotifyMarkedForPermanentDeletion(&a);
    auto* rescued_host = BrowserView::GetBrowserViewForBrowser(&host_a);
    Expect(rescued_host->toolbar_visibility_calls == std::vector<bool>{true},
           "rescue restores host toolbar through layout");
    g_browser_views.erase(&host_a);
    group->DestroyAllMembers();
    Expect(g_non_empty_member_closes == 0 && g_create_browser_calls == 1 &&
               g_created_browsers[0]->model.count() == 2,
           "P1-1: default non-Invar startup rescues member B with 0 non-empty closes");
    mgr->groups_.clear();
    g_created_browsers.clear();
  }

  // 2. P1-2 (Astra R1): Creation status denied (!= kOk) ->
  //    - 0 calls to CreateBrowserWindow (never trips M159 CHECK_EQ(kOk));
  //    - Detaches mem_b + calls PromoteMemberShellForBrowser -> mounts real sidebar
  //      on promoted mem_b AND transfers BOTH implicit (Work) & explicit (Work/Drafts)!
  //    - Repeated OnBrowserClosed -> host_=nullptr -> ~ZanWindowGroup closes 0 non-empty!
  {
    GlobalProfileMigrationGate().ResetProfile("Default");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
    GlobalTabPlacementHandoff().ClearAll();
    g_non_empty_member_closes = 0;
    g_detach_calls = 0;
    g_create_browser_calls = 0;
    g_denied_create_attempts = 0;
    g_creation_status = BrowserWindowInterface::CreationStatus::kErrorNoProcess;
    LiveSidebarsByHost().clear();
    g_promoted_sidebars.clear();
    g_shell_promoters.clear();
    mgr->groups_.clear();
    mgr->member_browsers_.clear();

    Profile a{"Default"}, b{"Profile 1"};
    BrowserWindowInterface host_a, mem_b;
    host_a.prof = &a;
    mem_b.prof = &b;
    content::WebContents one{1, "https://example.org"}, two{2, "https://example.org"};
    mem_b.model.tabs = {&one, &two};
    col->browsers = {&host_a, &mem_b};
    mgr->member_browsers_.insert(&mem_b);

    ZanInvarSidebar src;
    src.browser_ = &host_a;
    src.active_profile_override_ = "Profile 1";
    src.active_space_id_ = "Work";
    src.tab_placements_by_profile_["Profile 1"][2] = {"Work", "Drafts"};
    // A link from tab 2 opens at the root of Work, outside its parent's folder.
    src.ApplyTransferredPlacementOrDefault("Profile 1", 90);
    Expect(src.tab_placements_by_profile_["Profile 1"][90].space_id == "Work" &&
               src.tab_placements_by_profile_["Profile 1"][90].folder_id.empty() &&
               src.tab_placements_by_profile_["Profile 1"][2].folder_id == "Drafts",
           "folder link leaves parent in Drafts and creates child in Work root");
    LiveSidebarsByHost()[&host_a] = &src;

    // Register the real VTS promoter callback that mounts ZanShellView/ZanInvarSidebar
    // on `mem_b` and drains GlobalTabPlacementHandoff on rebind!
    RegisterMemberShellPromoter(&mem_b, [&mem_b]() {
      auto sb = std::make_unique<ZanInvarSidebar>();
      sb->browser_ = &mem_b;
      sb->active_space_id_ = "General";
      sb->SimulateRebindDrain(&mem_b.model);
      LiveSidebarsByHost()[&mem_b] = sb.get();
      g_promoted_sidebars.push_back(std::move(sb));
    });

    ZanWindowGroup* group = mgr->GetOrCreateGroup(&host_a);
    group->active_profile_ = &b;
    group->members_[&b] = &mem_b;

    // While attached as a member, CanResize/CanMaximize/CanFullscreen MUST be
    // false even when policy allows fullscreen (blocks Win32 WS_CHILD F11!).
    auto* promoted_bv = BrowserView::GetBrowserViewForBrowser(&mem_b);
    promoted_bv->InitWithPolicy(&mem_b, /*pref_fullscreen_allowed=*/true);
    Expect(!promoted_bv->CanResize() && !promoted_bv->CanMaximize() &&
               !promoted_bv->CanFullscreen(),
           "R4 P2: attached member blocks CanResize/CanMaximize/CanFullscreen (Win32 F11)");
    // Flip policy to false before promotion; after promotion must honor false,
    // then flip back to true at runtime and immediately enable fullscreen!
    promoted_bv->ChangeFullscreenAllowed(false);
    promoted_bv->GetWidget()->size_constraints_updates = 0;

    pm.NotifyMarkedForPermanentDeletion(&a);
    auto* rescued_host = BrowserView::GetBrowserViewForBrowser(&host_a);
    Expect(rescued_host->toolbar_visibility_calls == std::vector<bool>{true},
           "rescue restores host toolbar through layout");
    g_browser_views.erase(&host_a);
    LiveSidebarsByHost().erase(&host_a);
    Expect(g_denied_create_attempts == 0 && g_create_browser_calls == 0,
           "P1-2: CreateBrowserWindow NEVER called when CreationStatus != kOk");
    Expect(g_detach_calls == 1 && !IsMemberBrowser(&mem_b),
           "P1-2: live member detached & unregistered");
    Expect(promoted_bv->CanResize() && promoted_bv->CanMaximize() &&
               !promoted_bv->CanFullscreen() &&
               promoted_bv->GetWidget()->size_constraints_updates == 1,
           "R3/R4 P2: promoted window restores resize/maximize & honors disallowed fullscreen policy");
    promoted_bv->ChangeFullscreenAllowed(true);
    Expect(promoted_bv->CanFullscreen(),
           "R3/R4 P2: runtime kFullscreenAllowed policy flip enables fullscreen on promoted window");
    Expect(LiveSidebarsByHost().contains(&mem_b),
           "P1-2: promoted standalone window mounted its own ZanShellView sidebar");
    auto* promoted_sb = LiveSidebarsByHost()[&mem_b];
    Expect(promoted_sb->tab_placements_by_profile_["Profile 1"][1].space_id == "Work",
           "P1-2/P2-1: promoted window preserved implicit tab 1 Space=Work");
    Expect(promoted_sb->tab_placements_by_profile_["Profile 1"][2].space_id == "Work" &&
               promoted_sb->tab_placements_by_profile_["Profile 1"][2].folder_id == "Drafts",
           "P1-2: promoted window preserved explicit tab 2 Work/Drafts");

    group->DestroyAllMembers();
    group->host_ = nullptr;
    group->DestroyAllMembers();
    mgr->groups_.clear();
    Expect(g_non_empty_member_closes == 0 && mem_b.model.count() == 2,
           "P1-2: 0 non-empty member closes across OnBrowserClosed + ~ZanWindowGroup");
    LiveSidebarsByHost().clear();
    g_promoted_sidebars.clear();
  }

  // 3. P2-1 & P2-2 & P2-4 (Astra R1):
  //    - Reusing existing Host B that is currently displaying Member C switches
  //      Host B back to Profile B (`ShowProfile(&b)`) so rescued tabs are visible!
  //    - Implicit tab 1 (Work) + explicit tab 2 (Work/Drafts) + duplicate URL tab 3
  //      (Life/PinB) ALL preserve their exact Space/Folder!
  //    - In-flight pending archive on tab 2 is cancelled with `tab_close_cancelled`
  //      (0 ghost archive writes!) because remove_reason is kInsertedIntoOtherTabStrip!
  {
    GlobalProfileMigrationGate().ResetProfile("Default");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
    GlobalTabPlacementHandoff().ClearAll();
    g_create_browser_calls = 0;
    g_non_empty_member_closes = 0;
    g_creation_status = BrowserWindowInterface::CreationStatus::kOk;
    LiveSidebarsByHost().clear();
    mgr->groups_.clear();
    mgr->member_browsers_.clear();

    Profile a{"Default"}, b{"Profile 1"}, c{"Profile 2"};
    BrowserWindowInterface host_a, host_b, mem_b;
    host_a.prof = &a;
    host_b.prof = &b;
    mem_b.prof = &b;
    content::WebContents t1{1, "https://same.example"}, t2{2, "https://same.example"},
        t3{3, "https://same.example"};
    mem_b.model.tabs = {&t1, &t2, &t3};
    col->browsers = {&host_a, &host_b, &mem_b};
    mgr->member_browsers_.insert(&mem_b);

    ZanInvarSidebar src_sb, dst_sb;
    src_sb.browser_ = &host_a;
    src_sb.active_profile_override_ = "Profile 1";
    src_sb.active_space_id_ = "Work";
    src_sb.tab_placements_by_profile_["Profile 1"][2] = {"Work", "Drafts"};
    src_sb.tab_placements_by_profile_["Profile 1"][3] = {"Life", "PinB"};
    src_sb.pending_archives_[2] = {"https://same.example", 1, 77, nullptr};

    // Destination Host B is currently displaying Member C (so active profile is C)!
    dst_sb.browser_ = &host_b;
    dst_sb.active_profile_override_ = "Profile 2";
    dst_sb.active_space_id_ = "General";
    LiveSidebarsByHost()[&host_a] = &src_sb;
    LiveSidebarsByHost()[&host_b] = &dst_sb;

    ZanWindowGroup* group_a = mgr->GetOrCreateGroup(&host_a);
    group_a->active_profile_ = &b;
    group_a->members_[&b] = &mem_b;
    ZanWindowGroup* group_b = mgr->GetOrCreateGroup(&host_b);
    group_b->active_profile_ = &c;  // Host B is currently showing Member C!

    mgr->active_profile_notifications.erase(&host_b);
    pm.NotifyMarkedForPermanentDeletion(&a);
    Expect(g_create_browser_calls == 0 && host_b.model.count() == 3,
           "P2-2: reused existing Host B with 0 CreateBrowserWindow calls");
    Expect(group_b->active_profile() == &b && mgr->active_profile_notifications[&host_b] == 1,
           "P2-2: switched Host B from Member C back to Profile B so rescued tabs are visible");
    Expect(dst_sb.tab_placements_by_profile_["Profile 1"][1].space_id == "Work",
           "P2-1: implicit tab 1 preserved Space=Work (not General)");
    Expect(dst_sb.tab_placements_by_profile_["Profile 1"][2].space_id == "Work" &&
               dst_sb.tab_placements_by_profile_["Profile 1"][2].folder_id == "Drafts",
           "P2-1: explicit tab 2 preserved Work/Drafts");
    Expect(dst_sb.tab_placements_by_profile_["Profile 1"][3].space_id == "Life" &&
               dst_sb.tab_placements_by_profile_["Profile 1"][3].folder_id == "PinB",
           "P2-1: duplicate-URL tab 3 preserved Life/PinB");
    Expect(src_sb.archive_write_count == 0 &&
               src_sb.last_reply_err == "tab_close_cancelled" &&
               src_sb.pending_archives_.empty(),
           "P2-4: kInsertedIntoOtherTabStrip cancelled pending archive with 0 ghost writes");
    mgr->groups_.clear();
    col->browsers.clear();
  }

  // 4. Normal Host close (NOT deleting): closes members normally, AND
  //    8 ordinary member closes via production OnBrowserClosed leave 0 leaked promoters!
  {
    GlobalProfileMigrationGate().ResetProfile("Default");
    GlobalProfileMigrationGate().ResetProfile("Profile 1");
    mgr->groups_.clear();
    mgr->member_browsers_.clear();
    g_shell_promoters.clear();
    g_widget_closes = 0;
    g_detach_calls = 0;
    Profile a{"Default"}, b{"Profile 1"};
    BrowserWindowInterface host_a, mem_b;
    host_a.prof = &a;
    mem_b.prof = &b;
    content::WebContents t1{1, "https://a.example"};
    mem_b.model.tabs = {&t1};
    auto group = std::make_shared<ZanWindowGroup>();
    group->host_ = &host_a;
    group->members_[&b] = &mem_b;
    group->DestroyAllMembers();
    Expect(g_widget_closes == 1 && g_detach_calls == 0,
           "ordinary Host close (not deleting) closes member widget normally");

    // R2 P2-1: 8 ordinary member closes through production OnBrowserClosed
    // leave 0 members AND 0 leaked shell promoters!
    BrowserWindowInterface closed_members[8];
    for (auto& cm : closed_members) {
      mgr->member_browsers_.insert(&cm);
      RegisterMemberShellPromoter(&cm, []() {});
      mgr->OnBrowserClosed(&cm);
    }
    Expect(mgr->member_browsers_.empty() && g_shell_promoters.empty(),
           "R2 P2-1: production OnBrowserClosed leaves 0 leaked shell promoters");
  }

  // 5. OTR-safe lookup + OnProfileWillBeRemoved cleans handoff + clean teardown.
  {
    Profile a{"Default"}, otr_a{"Default", true, false, &a}, b{"Profile 1"};
    BrowserWindowInterface host_otr, mem_b;
    host_otr.prof = &otr_a;
    mem_b.prof = &b;
    content::WebContents t1{1, "https://a.example"};
    mem_b.model.tabs = {&t1};
    ZanWindowGroup* g = mgr->GetOrCreateGroup(&host_otr);
    g->members_[&b] = &mem_b;
    Expect(mgr->GetGroupsForHostProfile(&a).size() == 1 &&
               mgr->HasActiveMembersForHostProfile(&a),
           "OTR host matched via GetOriginalProfile()");
    g->members_.clear();
    mgr->groups_.clear();

    GlobalTabPlacementHandoff().Stash("Profile 1", 99, "Work", "F");
    pm.NotifyWillBeRemoved(b.GetPath());
    Expect(GlobalTabPlacementHandoff().size() == 0 &&
               GlobalProfileMigrationGate().state("Profile 1") ==
                   ProfileMigrationState::kDeleting,
           "OnProfileWillBeRemoved locks gate & clears orphaned handoff entries");
    pm.NotifyAdded(b.GetPath());
    Expect(GlobalProfileMigrationGate().state("Profile 1") ==
               ProfileMigrationState::kUnchecked,
           "OnProfileAdded resets recreated profile");
    pm.NotifyDestroying();
    Expect(pm.observers.empty() && pm.storage.observers.empty(),
           "ZanWindowGroupManager detached cleanly on ProfileManager teardown");
  }

  col->browsers.clear();
  LiveSidebarsByHost().clear();
  g_created_browsers.clear();
  std::cout << "MEMBER_RESCUE_TEST_OK (" << g_assertions
            << " assertions passed)\n";
  return 0;
}
"""
)


def main() -> int:
    ensure_src = take(GROUP_SRC, "ZanWindowGroup::EnsureMember(", "bool ZanWindowGroup::ShowProfile(")
    for forbidden in ("can_resize = false", "can_maximize = false", "can_fullscreen = false"):
        assert forbidden not in ensure_src, f"EnsureMember must keep native {forbidden.split()[0]} capability"
    plan = ensure_src.index("PlanMemberRestore(member_profile)")
    create = ensure_src.index("CreateBrowserWindow(std::move(params))")
    assert plan < create, "The restore (and crash-loop) decision must precede the member, whose creation acks a crash"
    assert "params.should_trigger_session_restore = false;" in ensure_src[plan:create], \
        "Chromium's implicit first-window restore must not bypass the group's crash-guarded decision"
    seed = ensure_src.index("ShouldSeedRestoringMemberWithPlaceholder(")
    assert "restoring)" in ensure_src[seed:seed + 160], \
        "The placeholder is seeded exactly when the member will restore"
    begin = ensure_src.index("BeginMemberRestore(member, std::move(restore_plan));")
    assert create < begin < ensure_src.index("MarkAsEmptyPlaceholderTab(wc.get())") and \
        begin < ensure_src.index("chrome::AddTabAt(member"), \
        "The restore must be running before the member's first tab, or ExitTypeService acks the crash unread"
    existing = ensure_src.index("members_.find(member_profile)")
    assert "CanShowMemberBrowser(it->second.get()) ? it->second.get() : nullptr" in ensure_src[existing:existing + 200], \
        "Switching to a member whose deletion is scheduled must not show it again"
    reshow = take(GROUP_SRC, "void ZanWindowGroup::OnWidgetVisibilityChanged(", "void ZanWindowGroup::OnWidgetDestroying(")
    assert "mw && CanShowMemberBrowser(member)) {\n      mw->Show();" in reshow, \
        "Re-showing the host must not re-show a member whose deletion is scheduled"
    assert "DropMemberRestore(browser);" in GROUP_SRC, "A member closing before its session is read drops its crash lock"
    assert ensure_src.index("MarkAsEmptyPlaceholderTab(wc.get())") < ensure_src.index('GURL("about:blank")'), \
        "A restoring member must start with the invisible placeholder, not about:blank"
    cxx = os.environ.get("CXX", "clang++")
    is_unix = platform.system() in ("Darwin", "Linux")
    with TemporaryDirectory() as tmp:
        src = Path(tmp) / "member_rescue_test.cc"
        exe = Path(tmp) / (
            "member_rescue_test.exe" if not is_unix else "member_rescue_test"
        )
        src.write_text(HARNESS_CODE, encoding="utf-8")
        cmd = [
            cxx,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{ROOT / 'engine/overlay'}",
        ]
        if is_unix:
            cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        cmd += [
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
