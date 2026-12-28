#!/usr/bin/env python3
"""Production C++20 ASan+UBSan lifecycle test for PR #360 Zen action toasts.

Extracts REAL production methods from `zan_invar_sidebar.cc` (`PendingArchiveObserver`,
`ActiveZoomObserver`, `CancelPendingArchive`, `CommitPendingArchive`,
`OnClearTodayTabSettled`, `RebindActiveZoomObserver`, `OnActiveTabZoomChanged`,
`MarkExplicitSidebarToggle`, `OnSidebarCollapseChanged`, `ShowToastIfActive`,
`OnTabStripModelDestroyed`, `archiveTab`, `clearToday`, `toggleSplit`) and verifies:
  1. All 27 close/cancel/transfer combinations for `clearToday` batch settlement.
  2. [R1 P2 #1] Re-entrant `archiveTab` on a tab already pending in `clearToday`
     replies `"tab_archive_pending"` without overwriting `clear_today_batch_id` or
     leaking the batch.
  3. [R1 P2 #2] Delayed close across Profile A -> B switch settles via
     `PendingArchiveObserver::WebContentsDestroyed()`, writes archive, clears
     `pending_archives_` and `clear_today_batches_`, and NEVER shows Profile A's
     toast on Profile B (while A -> B -> A switch-back DOES show it on Profile A).
  4. [R1 P2 #2] `OnTabStripModelDestroyed` removes pending archives and batches
     scoped to the destroyed `source_model` without leaking or touching other models.
  5. What Clear Today's Undo button brings back: every tab that went, each out of
     the archive again, and no button when one of them cannot be told.
  6. Zoom observer rebind/destroy/suppression, drag-narrow collapse, and split-limit
     toast contracts.
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice as take
import chromium_test_stubs as stubs

SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")


HARNESS_CODE = (
    r"""
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"

""" + stubs.STD_INCLUDES + r"""#include <cmath>

#define BUILDFLAG(x) 0

using std::string;

namespace {
""" + stubs.checker("TOAST_SIDEBAR_LIFECYCLE_FAIL") + r"""}  // namespace

struct GURL {
  string url = "https://example.org";
  const string& spec() const { return url; }
  bool is_valid() const { return !url.empty(); }
  bool IsAboutBlank() const { return url == "about:blank"; }
  static const GURL& EmptyGURL() {
    static const GURL g{""};
    return g;
  }
};

namespace zoom {
struct ZoomController;
}

namespace content {
class WebContentsObserver;
struct WebContents {
  int id = 0;
  bool pinned = false;
  bool placeholder = false;
  bool split = false;
  GURL url;
  string mime = "text/html";
  zoom::ZoomController* z = nullptr;
  std::vector<WebContentsObserver*> observers;
  const GURL& GetVisibleURL() const { return url; }
  const GURL& GetLastCommittedURL() const { return url; }
  string GetTitle() const { return "example"; }
  string GetContentsMimeType() const { return mime; }
  void NotifyDestroyed();
};

class WebContentsObserver {
 public:
  explicit WebContentsObserver(WebContents* wc) { Observe(wc); }
  virtual ~WebContentsObserver() { Observe(nullptr); }
  virtual void BeforeUnloadFired(bool) {}
  virtual void BeforeUnloadDialogCancelled() {}
  virtual void WebContentsDestroyed() {}
  WebContents* web_contents() const { return wc_; }
  void Observe(WebContents* wc) {
    if (wc_) {
      auto& v = wc_->observers;
      v.erase(std::remove(v.begin(), v.end(), this), v.end());
    }
    wc_ = wc;
    if (wc_) {
      wc_->observers.push_back(this);
    }
  }

 private:
  WebContents* wc_ = nullptr;
};

void WebContents::NotifyDestroyed() {
  auto copy = observers;
  for (auto* obs : copy) {
    obs->WebContentsDestroyed();
  }
}
}  // namespace content

using W = content::WebContents;

namespace sessions {
struct SessionTabHelper {
  int n;
  int id() const { return n; }
  static SessionTabHelper IdForTab(W* w) { return {w ? w->id : -1}; }
};
}  // namespace sessions

namespace base {
struct FilePath {
  string p;
  FilePath() = default;
  explicit FilePath(string s) : p(std::move(s)) {}
};
struct Value {
  int i = 0;
  string s;
  bool is_str = false;
  explicit Value(int n) : i(n) {}
  explicit Value(bool b) : i(b ? 1 : 0) {}
  explicit Value(const char* str) : s(str), is_str(true) {}
  explicit Value(string str) : s(std::move(str)), is_str(true) {}
  bool is_int() const { return !is_str; }
  int GetInt() const { return i; }
};
struct DictValue {
  string id, removed;
  void Set(const char* key, const string& value) {
    if (string(key) == "id") id = value;
  }
  void Set(const char*, double) {}
};
using ListValue = std::vector<Value>;
struct Time {
  static Time Now() { return {}; }
  double InMillisecondsFSinceUnixEpoch() const { return 1000.0; }
};
struct Uuid {
  static Uuid GenerateRandomV4() { return {}; }
  string AsLowercaseString() const {
    static int n = 0;
    return "uuid-" + std::to_string(++n);
  }
};
string UTF16ToUTF8(const string& s) { return s; }
template <class T>
using WeakPtr = T*;
template <class T>
struct raw_ptr {
  T* p = nullptr;
  raw_ptr() = default;
  raw_ptr(T* x) : p(x) {}
  T* get() const { return p; }
  T* operator->() const { return p; }
  operator T*() const { return p; }
};
template <class T, class V>
struct ScopedObservation {
  V* v;
  T* t = nullptr;
  explicit ScopedObservation(V* obs) : v(obs) {}
  void Observe(T* p) {
    t = p;
    t->AddObserver(v);
  }
  void Reset() {
    if (t) {
      t->RemoveObserver(v);
      t = nullptr;
    }
  }
  ~ScopedObservation() { Reset(); }
};
using OnceClosure = std::function<void()>;
struct DoNothing {
  template <class... A>
  void operator()(A&&...) const {}
};
template <class C, class... P, class... Args>
OnceClosure BindOnce(void (C::*fn)(P...), C* self, Args... args) {
  return [=] { (self->*fn)(args...); };
}
template <class Fn, class... Args>
auto BindOnce(Fn&& fn, Args&&... args) {
  return [f = std::forward<Fn>(fn),
          tup = std::make_tuple(std::forward<Args>(args)...)](
             bool ok, uint64_t ver, string err, DictValue applied) mutable {
    std::apply(
        [&](auto&&... a) {
          f(std::forward<decltype(a)>(a)..., ok, ver, std::move(err),
            std::move(applied));
        },
        tup);
  };
}
}  // namespace base

using base::raw_ptr;

struct Params {
  base::ListValue ids;
  std::optional<int> FindInt(const char*) const {
    return ids.empty() ? std::nullopt : std::optional<int>(ids[0].i);
  }
  const base::ListValue* FindList(const char*) const { return &ids; }
};

struct Profile {
  string path;
  base::FilePath GetPath() const { return base::FilePath(path); }
};
struct ProfileManager {
  Profile* GetProfileByPath(const base::FilePath&) { return nullptr; }
};
struct BrowserProcess {
  ProfileManager* profile_manager() { return nullptr; }
};
BrowserProcess* g_browser_process = nullptr;

enum TabCloseTypes {
  CLOSE_USER_GESTURE = 1,
  CLOSE_CREATE_HISTORICAL_TAB = 2,
};
struct SessionID {
  int n;
  int id() const { return n; }
  bool is_valid() const { return n > 0; }
};
enum class TabRemovedReason { kDeleted, kInsertedIntoOtherTabStrip };

struct TabStripSelectionChange {};
struct TabStripModelChange {
  enum Type { kRemoved };
  struct RemovedTab {
    W* contents = nullptr;
    TabRemovedReason remove_reason = TabRemovedReason::kDeleted;
    std::optional<SessionID> session_id = std::nullopt;
  };
  struct Remove {
    std::vector<RemovedTab> contents;
  };
  Remove remove_data;
  Type type() const { return kRemoved; }
  const Remove* GetRemove() const { return &remove_data; }
};

struct TabStripModel;
// Like Chromium's, an observer stops observing every model it was added to
// when it is destroyed.
class TabStripModelObserver {
 public:
  virtual ~TabStripModelObserver();
  virtual void OnTabStripModelChanged(TabStripModel*,
                                      const TabStripModelChange&,
                                      const TabStripSelectionChange&) {}
  virtual void OnTabStripModelDestroyed(TabStripModel*) {}
  std::vector<TabStripModel*> observed_models_;
};

namespace split_tabs {
struct SplitTabVisualData {};
enum class SplitTabCreatedSource { kToolbarButton };
}  // namespace split_tabs

namespace blink {
double ZoomLevelToZoomFactor(double d) { return std::pow(1.2, d); }
}  // namespace blink

namespace zoom {
struct ZoomObserver;
struct ZoomController {
  ZoomObserver* o = nullptr;
  W* w;
  explicit ZoomController(W* t) : w(t) { w->z = this; }
  struct ZoomChangedEventData {
    W* web_contents;
    double old_zoom_level;
    double new_zoom_level;
    bool can_show_bubble;
  };
  static ZoomController* FromWebContents(W* w) { return w ? w->z : nullptr; }
  void AddObserver(ZoomObserver* obs) {
    assert(!o);
    o = obs;
  }
  void RemoveObserver(ZoomObserver* obs) {
    assert(o == obs);
    o = nullptr;
  }
  ~ZoomController();
};
struct ZoomObserver {
  virtual void OnZoomControllerDestroyed(ZoomController*) = 0;
  virtual void OnZoomChanged(const ZoomController::ZoomChangedEventData&) = 0;
  virtual ~ZoomObserver() = default;
};
ZoomController::~ZoomController() {
  w->z = nullptr;
  if (o) o->OnZoomControllerDestroyed(this);
  assert(!o);
}
}  // namespace zoom

struct TabStripModel {
  std::vector<W> v = std::vector<W>(5);
  int a = 0;
  bool bound = true;
  std::vector<TabStripModelObserver*> observers;
  std::vector<int> requested;
  int exits = 0;
  int added = 0;
  explicit TabStripModel(int base_id = 1) {
    for (int i = 0; i < 5; ++i) v[i].id = base_id + i;
    v[1].pinned = true;
  }
  W* GetWebContentsAt(int i) { return &v.at(i); }
  W* GetActiveWebContents() { return a < 0 ? nullptr : &v.at(a); }
  int active_index() const { return a; }
  int count() const { return static_cast<int>(v.size()); }
  bool IsTabPinned(int i) const { return v.at(i).pinned; }
  void CloseWebContentsAt(int i, int flags) {
    assert(flags == 3);
    requested.push_back(v.at(i).id);
  }
  void AddObserver(TabStripModelObserver* obs) {
    if (obs && std::find(observers.begin(), observers.end(), obs) ==
                   observers.end()) {
      observers.push_back(obs);
      obs->observed_models_.push_back(this);
    }
    bound = !observers.empty();
  }
  void RemoveObserver(TabStripModelObserver* obs) {
    observers.erase(std::remove(observers.begin(), observers.end(), obs),
                    observers.end());
    if (obs) {
      auto& models = obs->observed_models_;
      models.erase(std::remove(models.begin(), models.end(), this), models.end());
    }
    bound = !observers.empty();
  }
  void NotifyRemoved(int tid, bool transferred) {
    W* target = nullptr;
    for (auto& w : v) {
      if (w.id == tid) {
        target = &w;
        break;
      }
    }
    if (!target) return;
    TabStripModelChange change;
    change.remove_data.contents.push_back(
        {target, transferred ? TabRemovedReason::kInsertedIntoOtherTabStrip
                             : TabRemovedReason::kDeleted,
         SessionID{tid + 1000}});
    TabStripSelectionChange sel;
    auto copy = observers;
    for (auto* obs : copy) {
      if (std::find(observers.begin(), observers.end(), obs) !=
          observers.end()) {
        obs->OnTabStripModelChanged(this, change, sel);
      }
    }
  }
  void NotifyDestroyed() {
    auto copy = observers;
    for (auto* obs : copy) {
      if (std::find(observers.begin(), observers.end(), obs) !=
          observers.end()) {
        obs->OnTabStripModelDestroyed(this);
      }
    }
  }
  static constexpr int kNoTab = -1;
  std::optional<int> GetSplitForTab(int i) const {
    return v.at(i).split ? std::optional<int>(1) : std::nullopt;
  }
  void RemoveSplit(int) { ++exits; }
  void AddToNewSplit(std::vector<int>,
                     split_tabs::SplitTabVisualData,
                     split_tabs::SplitTabCreatedSource) {
    ++added;
  }
};
inline TabStripModelObserver::~TabStripModelObserver() {
  const std::vector<TabStripModel*> models = observed_models_;
  for (TabStripModel* model : models) {
    model->RemoveObserver(this);
  }
}

struct BrowserWindowInterface {
  TabStripModel* m;
  TabStripModel* GetTabStripModel() { return m; }
};

namespace zan {

struct FakeStore {
  int write_count = 0;
  std::vector<string> written_profiles;
  std::vector<string> upserted, removed;  // Archive records by id.
  static FakeStore* GetInstance() {
    static FakeStore s;
    return &s;
  }
  template <class Cb>
  void WriteProfile(const string& pid,
                    base::DictValue patch,
                    uintptr_t,
                    Cb cb) {
    if (!patch.removed.empty()) {
      removed.push_back(patch.removed);
      return;
    }
    upserted.push_back(patch.id);
    ++write_count;
    written_profiles.push_back(pid);
    cb(true, 1, "", base::DictValue{});
  }
};
using ZanSharedStore = FakeStore;

base::DictValue MakeCollectionUpsertPatch(const char*, base::DictValue item) {
  return item;
}
base::DictValue MakeCollectionRemovePatch(const char*, const string& id) {
  base::DictValue patch;
  patch.removed = id;
  return patch;
}
std::pair<W*, BrowserWindowInterface*> ReopenUrlInProfile(Profile*,
                                                          const string&,
                                                          bool) {
  return {nullptr, nullptr};
}
std::optional<int> FindTabIndexById(TabStripModel* m, int id) {
  for (int i = 0; i < m->count(); ++i) {
    if (m->v[i].id == id) return i;
  }
  return std::nullopt;
}
bool IsEmptyPlaceholderTab(W* w) { return w && w->placeholder; }
bool IsProfileDeletionCommitted(const string&, const base::FilePath&) {
  return false;
}
bool IsBlankOrInternalNewTab(const string& u) {
  return IsAboutBlankSpec(u) || IsInternalNewTabUrlSpec(u);
}

struct Shell {
  bool popup = false;
  Shell* overlay() { return this; }
  void DismissPopup() { popup = false; }
  bool fullscreen = false;
  std::vector<string> shown;
  Shell* GetWidget() { return this; }
  bool IsFullscreen() const { return fullscreen; }
  std::function<void()> undo;  // The toast up now's, none for a plain one.
  void ShowToast(const string& m) {
    shown.push_back(m);
    undo = nullptr;
  }
  void ShowActionToast(const string& m, const string& kind, int, std::function<void()> action) {
    Check(kind == "undo", "the toast's action is an undo");
    shown.push_back(m);
    undo = std::move(action);
  }
  bool HandleBrowserShortcut(const string&) { return true; }
  bool IsCollapsed() const { return false; }
};

struct ZanInvarSidebar : public TabStripModelObserver {
  class PendingArchiveObserver;
  class PendingModelObserver;
  class ActiveZoomObserver;

  struct PendingArchive {
    int tab_id = -1;
    string profile_id;
    base::FilePath profile_path;
    string url;
    string title;
    string space_id;
    int32_t reply_surface_id = -1;
    uint64_t mount_gen = 0;
    uint64_t req_id = 0;
    uint64_t clear_today_batch_id = 0;
    string archive_id;
    raw_ptr<TabStripModel> source_model = nullptr;
    std::unique_ptr<PendingArchiveObserver> observer;
  };
  struct ClearTodayBatch {
    int remaining = 0;
    int closed = 0;
    raw_ptr<TabStripModel> source_model = nullptr;
    string profile_id;
    std::vector<zan::ClosedTabRecord> tabs = {};
    std::vector<string> archive_ids = {};
  };
  struct Placement {
    string space_id;
  };

  std::map<string, std::map<int, Placement>> tab_placements_by_profile_;
  std::map<int, PendingArchive> pending_archives_;
  std::map<int, zan::ClosedTabRecord> pending_close_undo_by_tid_;
  zan::TabUndoStack tab_undo_stack_;
  int suppress_close_tab_undo_depth_ = 0;
  struct CloseBatch {
    std::vector<zan::ClosedTabRecord> tabs;
  };
  std::optional<CloseBatch> active_close_tab_undo_batch_;
  std::vector<int> reopened;  // By their entry in the restore service.
  bool can_reopen = true;
  bool UndoCloseTab(const string&, zan::CloseTabUndoRecord record) {
    if (!can_reopen) return false;
    for (const auto& tab : record.tabs) reopened.push_back(tab.restore_entry_id);
    return true;
  }
  void UndoClearToday(const string&, zan::CloseTabUndoRecord, const std::vector<string>&);
  void RecordRemovedTabsForUndo(const std::vector<TabStripModelChange::RemovedTab>&,
                                const string&, bool);
  std::map<TabStripModel*, std::unique_ptr<PendingModelObserver>>
      pending_model_observers_;
  std::map<uint64_t, ClearTodayBatch> clear_today_batches_;
  uint64_t next_clear_today_batch_id_ = 1;
  string active_space_id_ = "home";
  string active_profile_id_ = "ProfileA";
  struct Factory {
    ZanInvarSidebar* p;
    ZanInvarSidebar* GetWeakPtr() { return p; }
  } weak_factory_{this};

  TabStripModel first{1};
  TabStripModel second{101};
  BrowserWindowInterface browser{&first};
  BrowserWindowInterface* GetActiveBrowser() { return &browser; }
  string GetActiveProfileId() const { return active_profile_id_; }
  TabStripModel* observed_model_ = &first;

  bool active = true;
  Shell shell;
  Shell* shell_view_ = &shell;
  Shell* state_controller_ = &shell;
  SidebarCollapseToastState collapse_toast_state_;
  bool IsActiveHostWindow() const { return active; }

  uint64_t mount_gen_ = 0;
  bool last_reply_ok = true;
  string last_reply_err;
  void Reply(int32_t sid, uint64_t rid, bool ok, const base::Value& v) {
    if (rid == 0 || sid <= 0) return;
    last_reply_ok = ok;
    last_reply_err = v.is_str ? v.s : (ok ? "ok" : "err");
  }
  void ReplyForMount(int32_t sid, uint64_t gen, uint64_t rid, bool ok,
                     const base::Value& v) {
    if (gen != mount_gen_) return;
    Reply(sid, rid, ok, v);
  }
  void ScheduleCoalescedSnapshot() {}
  void PushSnapshot() {}
  void HideDownloadDock() {}
  void RebindActiveSecurityObserver() {}
  void RebindActiveContentSettingsObserver() {}

  std::unique_ptr<ActiveZoomObserver> active_zoom_observer_;
  std::unique_ptr<int> active_content_settings_observer_;
  std::unique_ptr<int> active_security_observer_;

  ZanInvarSidebar() { first.AddObserver(this); }

  ~ZanInvarSidebar() override {
    active_zoom_observer_.reset();
    active_content_settings_observer_.reset();
    active_security_observer_.reset();
    pending_model_observers_.clear();
    pending_archives_.clear();
    clear_today_batches_.clear();
    if (observed_model_) {
      observed_model_->RemoveObserver(this);
      observed_model_ = nullptr;
    }
  }

  void BindDrmTabStripCallbacks(TabStripModel*) {}
  void ClearDrmTabStripCallbacks(TabStripModel*) {}
  void ForwardDrmTabZoomChanged(W*, double) {}
  void RebindActiveZoomObserver();
  void RebindActiveTabStripObserver();
  void OnActiveTabZoomChanged(W*, double, double, bool);
  void MarkExplicitSidebarToggle(bool);
  void OnSidebarCollapseChanged(bool);
  void ShowToastIfActive(const string&, base::OnceClosure undo = {});
  void OnTabStripModelChanged(TabStripModel* /*tab_strip_model*/,
                              const TabStripModelChange& change,
                              const TabStripSelectionChange&) override {
    if (change.type() != TabStripModelChange::kRemoved) return;
    RecordRemovedTabsForUndo(change.GetRemove()->contents, active_profile_id_, false);
    for (const auto& removed : change.GetRemove()->contents) {
      if (!removed.contents) continue;
      const int tid = sessions::SessionTabHelper::IdForTab(removed.contents).id();
      CommitPendingArchive(
          tid, removed.remove_reason ==
                   TabRemovedReason::kInsertedIntoOtherTabStrip);
    }
  }
  void OnTabStripModelDestroyed(TabStripModel*) override;
  void CancelPendingArchive(int);
  void EnsurePendingModelObserved(TabStripModel*);
  void PrunePendingModelObserver(TabStripModel*);
  void ClearPendingArchivesForModel(TabStripModel*);
  void CommitPendingArchive(int, bool);
  void OnClearTodayTabSettled(uint64_t, bool);

  void invoke(const string& method, const base::ListValue& ids) {
    Params params{ids};
    TabStripModel* model = observed_model_;
    Profile pr{active_profile_id_};
    Profile* prof = &pr;
    string pid = active_profile_id_;
    int32_t reply_surface_id = 3;
    uint64_t req_id = 1;
"""
    + take(
        SIDEBAR_SRC,
        '    if (method == "archiveTab") {',
        '    if (method == "restoreArchivedTab") {',
    )
    + take(
        SIDEBAR_SRC,
        '  if (method == "toggleSplit") {',
        '  if (method == "swapSplitPanes") {',
    )
    + r"""
  }

  void remove_on_observed(TabStripModel* model, int tid, bool transferred = false) {
    pending_close_undo_by_tid_[tid].url = "https://example.org";  // (OnTabWillBeRemoved's)
    model->NotifyRemoved(tid, transferred);
  }
};

"""
    + take(
        SIDEBAR_SRC,
        "class ZanInvarSidebar::PendingArchiveObserver",
        "class ZanInvarSidebar::ActiveSecurityObserver",
    )
    + take(
        SIDEBAR_SRC,
        "class ZanInvarSidebar::ActiveZoomObserver",
        "ZanInvarSidebar::PendingArchive::PendingArchive()",
    )
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::RebindActiveTabStripObserver() {",
        "    const std::string pid = GetActiveProfileId();",
    )
    + r"""
  }
}
"""
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::CancelPendingArchive(int tab_id) {",
        "void ZanInvarSidebar::ReconcileActiveSpaceId() {",
    )
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::RebindActiveZoomObserver() {",
        "void ZanInvarSidebar::ScheduleCoalescedSnapshot() {",
    )
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::OnTabStripModelDestroyed(TabStripModel* tab_strip_model) {",
        "void ZanInvarSidebar::OnProfileManagerDestroying() {",
    )
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::RecordRemovedTabsForUndo(",
        "void ZanInvarSidebar::BeginCloseTabUndoBatch(",
    )
    + take(
        SIDEBAR_SRC,
        "void ZanInvarSidebar::UndoClearToday(",
        "bool ZanInvarSidebar::RedoCloseTab(",
    )
    + r"""
}  // namespace zan

using S = zan::ZanInvarSidebar;

int main() {
  auto* store = zan::FakeStore::GetInstance();

  // 1. All 27 close / cancel / transfer combinations for clearToday.
  for (int seq = 0; seq < 27; ++seq) {
    store->write_count = 0;
    store->written_profiles.clear();
    S x;
    x.invoke("clearToday", {base::Value(0), base::Value(1), base::Value(2),
                            base::Value(3), base::Value(4), base::Value(4),
                            base::Value(5), base::Value(9)});
    // Duplicate clearToday while pending must not re-request any tab.
    x.invoke("clearToday", {base::Value(3), base::Value(4), base::Value(5)});
    Check(x.first.requested == std::vector<int>({3, 4, 5}),
          "clearToday skips active/pinned/dup/unknown and ignores re-entry");
    int closed = 0;
    int n = seq;
    for (int tid : {5, 3, 4}) {
      Check(x.shell.shown.empty(), "toast does not fire before batch settles");
      if (n % 3 == 0) {
        x.CancelPendingArchive(tid);
        x.CancelPendingArchive(tid);
      } else {
        x.remove_on_observed(&x.first, tid, n % 3 == 1);
        closed += (n % 3 == 2) ? 1 : 0;
      }
      n /= 3;
    }
    Check(x.pending_archives_.empty() && x.clear_today_batches_.empty() &&
              store->write_count == closed &&
              x.shell.shown.size() == static_cast<size_t>(closed > 0),
          "all 27 settle paths leave zero pending/batches and exact toast count");
  }

  // 2. [P2 #1] Re-entrant archiveTab while clearToday is pending on tab 4
  //    MUST reject with tab_archive_pending and preserve clear_today_batch_id!
  {
    store->write_count = 0;
    S x;
    x.invoke("clearToday", {base::Value(3), base::Value(4)});
    x.remove_on_observed(&x.first, 3);
    x.invoke("archiveTab", {base::Value(4)});
    Check(!x.last_reply_ok && x.last_reply_err == "tab_archive_pending",
          "P2#1: re-entrant archiveTab rejects with tab_archive_pending");
    Check(x.pending_archives_.size() == 1 &&
              x.pending_archives_[4].clear_today_batch_id != 0,
          "P2#1: clear_today_batch_id preserved after re-entrant archiveTab");
    x.remove_on_observed(&x.first, 4);
    Check(x.pending_archives_.empty() && x.clear_today_batches_.empty() &&
              store->write_count == 2 && x.shell.shown.size() == 1,
          "P2#1: batch settles cleanly with 2 archives and 1 toast");
  }

  // 3. [P2 #2a] Delayed close across Profile A -> B switch:
  //    When tab 4 finishes destroying while Profile B is active,
  //    PendingArchiveObserver::WebContentsDestroyed() commits archive & settles
  //    batch without leaking AND suppresses Profile A's toast on Profile B!
  {
    store->write_count = 0;
    store->written_profiles.clear();
    S x;
    x.active_profile_id_ = "ProfileA";
    x.invoke("clearToday", {base::Value(3), base::Value(4)});
    x.remove_on_observed(&x.first, 3);
    // Switch to Profile B (unbinds ZanInvarSidebar from ProfileA, while
    // PendingModelObserver stays attached until ProfileA's pending tab settles).
    x.active_profile_id_ = "ProfileB";
    x.browser.m = &x.second;
    x.RebindActiveTabStripObserver();
    Check(x.observed_model_ == &x.second &&
              x.pending_model_observers_.contains(&x.first),
          "rebind keeps PendingModelObserver on ProfileA while pending");
    // Tab 4's delayed beforeunload close completes -> WebContentsDestroyed().
    x.first.v[3].NotifyDestroyed();
    Check(x.pending_archives_.empty() && x.clear_today_batches_.empty() &&
              x.pending_model_observers_.empty() && store->write_count == 2 &&
              store->written_profiles ==
                  std::vector<string>({"ProfileA", "ProfileA"}),
          "P2#2a: delayed close settles via WebContentsDestroyed into ProfileA");
    Check(x.shell.shown.empty(),
          "P2#2a: ProfileA clearToday toast MUST NOT appear while on ProfileB");
  }

  // 3b. [R2 P2] Switched away from Profile A to Profile B, then tab 4 is
  //     transferred live (`kInsertedIntoOtherTabStrip`) to another window and
  //     later destroyed in the destination window:
  //     PendingModelObserver MUST receive kRemoved(kInsertedIntoOtherTabStrip),
  //     settle batch with transferred=true, write 0 archives, detach
  //     WebContentsObserver + PendingModelObserver, and NEVER write a ghost
  //     archive or toast when the destination window later destroys tab 4!
  {
    store->write_count = 0;
    store->written_profiles.clear();
    S x;
    x.active_profile_id_ = "ProfileA";
    x.invoke("clearToday", {base::Value(4)});
    x.active_profile_id_ = "ProfileB";
    x.browser.m = &x.second;
    x.RebindActiveTabStripObserver();
    x.first.NotifyRemoved(4, /*transferred=*/true);
    Check(x.pending_archives_.empty() && x.clear_today_batches_.empty() &&
              x.pending_model_observers_.empty() && store->write_count == 0 &&
              x.shell.shown.empty(),
          "R2 P2: transfer while switched away clears pending/batches/observers with 0 writes");
    x.first.NotifyDestroyed();
    x.active_profile_id_ = "ProfileA";
    x.first.v[3].NotifyDestroyed();
    Check(store->write_count == 0 && x.shell.shown.empty(),
          "R2 P2: later destruction in destination window never writes ghost archive or toast");
  }

  // 4. [P2 #2b] Delayed close across Profile A -> B -> A switch-back:
  //    Switching back to Profile A before tab 4 finishes destroying DOES show
  //    Profile A's toast (and double-notification kRemoved + WebContentsDestroyed
  //    never double-archives or double-toasts).
  {
    store->write_count = 0;
    S x;
    x.active_profile_id_ = "ProfileA";
    x.invoke("clearToday", {base::Value(3), base::Value(4)});
    x.remove_on_observed(&x.first, 3);
    x.active_profile_id_ = "ProfileB";
    x.browser.m = &x.second;
    x.RebindActiveTabStripObserver();
    x.active_profile_id_ = "ProfileA";
    x.browser.m = &x.first;
    x.RebindActiveTabStripObserver();
    x.remove_on_observed(&x.first, 4);
    x.first.v[3].NotifyDestroyed();  // Idempotent after kRemoved!
    Check(x.pending_archives_.empty() && x.clear_today_batches_.empty() &&
              store->write_count == 2 && x.shell.shown.size() == 1,
          "P2#2b: switch-back settles once and shows 1 toast on ProfileA");
  }

  // 5. [P2 #2c] OnTabStripModelDestroyed cleans up pending archives & batches
  //    owned by that model without leaving dangling entries or touching another
  //    model's pending batch.
  {
    S x;
    x.active_profile_id_ = "ProfileA";
    x.invoke("clearToday", {base::Value(3), base::Value(4)});
    x.remove_on_observed(&x.first, 3);
    x.active_profile_id_ = "ProfileB";
    x.browser.m = &x.second;
    x.RebindActiveTabStripObserver();
    x.invoke("clearToday", {base::Value(103), base::Value(104)});
    // Destroy ProfileA's model via real TabStripModelObserver dispatch while
    // ProfileB is active -> PendingModelObserver clears ONLY ProfileA!
    x.first.NotifyDestroyed();
    Check(!x.pending_archives_.contains(4) && x.pending_archives_.size() == 2 &&
              x.clear_today_batches_.size() == 1 &&
              !x.pending_model_observers_.contains(&x.first) &&
              x.pending_model_observers_.contains(&x.second),
          "P2#2c: real first.NotifyDestroyed clears only ProfileA's pending/batches/observer");
    // Now destroy active second model via real dispatch -> everything cleared!
    x.second.NotifyDestroyed();
    Check(x.pending_archives_.empty() && x.clear_today_batches_.empty() &&
              x.pending_model_observers_.empty() && x.shell.shown.empty(),
          "P2#2c: real second.NotifyDestroyed leaves zero pending/batches/observers and no toast");
  }

  // 5b. Clear Today's Undo button.
  {
    store->write_count = 0;
    store->removed.clear();
    S x;
    x.invoke("clearToday", {base::Value(3), base::Value(4), base::Value(5)});
    x.remove_on_observed(&x.first, 3);
    x.CancelPendingArchive(4);  // (its page asked to stay)
    x.remove_on_observed(&x.first, 5);
    Check(x.shell.shown.size() == 1 && x.shell.undo && x.tab_undo_stack_.Empty("ProfileA") &&
              store->write_count == 2, "two of three closed: archived, said once, with an Undo button");
    const std::vector<string> archived = store->upserted;
    x.shell.undo();
    Check(x.reopened == std::vector<int>({1003, 1005}), "Undo opens the two that went");
    Check(archived.size() >= 2 &&
              std::find(store->removed.begin(), store->removed.end(), archived[archived.size() - 1]) !=
                  store->removed.end() &&
              std::find(store->removed.begin(), store->removed.end(), archived[archived.size() - 2]) !=
                  store->removed.end(), "and takes both out of the archive");
    // Nothing opened: the archive keeps them. Nor in another Profile.
    x.invoke("clearToday", {base::Value(4)});
    x.remove_on_observed(&x.first, 4);
    store->removed.clear();
    x.reopened.clear();
    x.can_reopen = false;
    x.shell.undo();
    x.can_reopen = true;
    x.active_profile_id_ = "ProfileB";
    x.shell.undo();
    Check(store->removed.empty() && x.reopened.empty(), "not opened: still in the archive");
  }
  {
    S x;
    x.invoke("clearToday", {base::Value(3), base::Value(4)});
    x.remove_on_observed(&x.first, 3);
    x.first.NotifyRemoved(4, false);  // (nothing known of it as it went)
    Check(x.shell.shown.size() == 1 && !x.shell.undo, "a tab that cannot come back: no Undo button");
  }

  // 6. Zoom observer rebind/destroy/suppression + collapse + split limit.
  {
    S x;
    auto& a = x.first.v[0];
    auto& b = x.first.v[1];
    zoom::ZoomController ca(&a), cb(&b);
    x.RebindActiveZoomObserver();
    Check(ca.o && !cb.o, "zoom observer binds active tab A");
    x.first.a = 1;
    x.RebindActiveZoomObserver();
    Check(!ca.o && cb.o, "zoom observer rebinds to tab B");
    auto zoom_b = [&]() { cb.o->OnZoomChanged({&b, 0, 1, true}); };
    cb.o->OnZoomChanged({&b, 0, 1, false});
    cb.o->OnZoomChanged({&b, 1, 1, true});
    cb.o->OnZoomChanged({&a, 0, 1, true});
    x.active = false;
    zoom_b();
    x.active = true;
    b.placeholder = true;
    zoom_b();
    b.placeholder = false;
    b.mime = " Application/PdF ; charset=utf-8";
    zoom_b();
    b.mime = "text/html";
    zoom_b();
    Check(x.shell.shown == std::vector<string>({"120%"}),
          "zoom fires 120% only on valid active non-PDF user zoom");
  }
  {
    S x;
    x.shell.popup = true;
    x.OnSidebarCollapseChanged(false);
    Check(x.shell.popup, "expanded sidebar keeps the popup");
    x.MarkExplicitSidebarToggle(true);
    x.OnSidebarCollapseChanged(true);
    Check(!x.shell.popup, "collapse must dismiss the sidebar popup");
    x.OnSidebarCollapseChanged(true);
    x.OnSidebarCollapseChanged(false);
    x.shell.fullscreen = true;
    x.OnSidebarCollapseChanged(true);
    x.OnSidebarCollapseChanged(false);
    x.shell.fullscreen = false;
    Check(x.shell.shown.empty(), "explicit toggle and fullscreen suppressed");
    x.OnSidebarCollapseChanged(true);
    x.OnSidebarCollapseChanged(true);
    Check(x.shell.shown.size() == 1, "drag-narrow collapse fires once");
  }
  {
    S x;
    x.first.v[0].split = true;
    x.first.v[2].placeholder = true;
    x.invoke("toggleSplit", {base::Value(3)});
    Check(x.shell.shown.empty(), "placeholder split suppressed");
    x.first.v[2].placeholder = false;
    x.invoke("toggleSplit", {base::Value(3)});
    Check(x.shell.shown.size() == 1, "split limit fires once");
    x.first.v[2].split = true;
    x.invoke("toggleSplit", {base::Value(3)});
    Check(x.first.exits == 1 && x.shell.shown.size() == 1,
          "removing existing split does not fire limit toast");
  }

  std::printf("TOAST_SIDEBAR_LIFECYCLE_TEST_OK: %d checks passed\n", g_checks);
  return 0;
}
"""
)


def main() -> int:
    compile_and_run(
        HARNESS_CODE,
        "toast_sidebar_lifecycle_test",
        prefix="zan_toast_sidebar_lifecycle_",
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
