// Stateful Mock-host C++20 lifecycle & contract tests for Zan's empty-window
// placeholder policy (`zan_empty_tab_policy.h`).
// Evidence tier: Mock host (uses production-named state sources:
// `TabStripModel::closing_all_`, `UnloadController::is_attempting_to_close_browser()`,
// `ReentrancyCheck` held across `InsertDetachedTabAt::OnChange`, `TabHandle`
// same-model re-verification, `WillCloseAllTabs` recomputation, async
// `beforeunload` pending / Stay / Leave / partial-allow / window-close-while-pending,
// in-place placeholder promotion protection, and WeakPtr<Browser> delayed cleanup —
// NOT Real Chromium 160).

#include <cassert>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_empty_tab_policy.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"

namespace {

enum class CloseFlag {
  kNone,
  kCreateHistoricalTab,
};

struct MockWebContents {
  int id = 0;
  std::string url;
  bool is_placeholder = false;
  bool pinned = false;
  bool async_beforeunload_pending = false;
  bool destroyed = false;
};

struct MockHostLog {
  std::vector<std::string> events;
  std::vector<std::string> tab_restore_stack;
  int reentrancy_violations = 0;
  int window_close_calls = 0;
  int window_destroyed_calls = 0;
  int will_close_all_tabs_calls = 0;
  int snapshot_pushes = 0;
  // One entry per visible active-tab switch (TabStripModel::OnChange with
  // active_tab_changed): the newly active tab and how many real tabs were
  // still in the strip at that moment.
  struct ActiveSwitch {
    int new_active_id = 0;
    bool new_active_is_placeholder = false;
    int remaining_real_tabs = 0;
  };
  std::vector<ActiveSwitch> active_switches;
  std::set<int> ever_active_ids;
};

struct MockBrowser {
  bool shell_enabled = true;
  bool is_normal_type = true;
  bool is_incognito = false;
  bool is_member = false;

  // Production-named state sources (never manually forced by tests):
  enum class UnloadState { kIdle, kUnloadCompleted };
  UnloadState unload_state_ = UnloadState::kIdle;  // UnloadController::state_
  bool closing_all_ = false;                       // TabStripModel::closing_all_
  bool attempting_to_close_browser_ = false;       // UnloadController::is_attempting_to_close_browser()
  bool reentrancy_guard_ = false;                  // TabStripModel::reentrancy_guard_
  bool window_hidden_for_close_ = false;           // BrowserView::OnWindowClosing hide
  bool window_destroyed_ = false;

  // WeakPtr simulation for delayed cleanup bound to BrowserWindowInterface:
  std::shared_ptr<bool> browser_alive_token = std::make_shared<bool>(true);

  int next_tab_id = 1;
  int active_index = -1;

  std::vector<std::unique_ptr<MockWebContents>> tabs;
  std::vector<std::function<void()>> posted_tasks;
  // Optional synchronous observer hook fired INSIDE InsertDetachedTabAt's guard:
  std::function<void(MockBrowser&, MockWebContents*)> on_tab_inserted_observer;
  MockHostLog* log = nullptr;

  ~MockBrowser() { *browser_alive_token = false; }

  MockWebContents* ActiveWebContents() const {
    if (active_index < 0 || active_index >= static_cast<int>(tabs.size())) {
      return nullptr;
    }
    return tabs[static_cast<size_t>(active_index)].get();
  }

  int IndexOf(const MockWebContents* wc) const {
    for (int i = 0; i < static_cast<int>(tabs.size()); ++i) {
      if (tabs[static_cast<size_t>(i)].get() == wc) {
        return i;
      }
    }
    return -1;
  }

  // Simulates global tabs::TabHandle::Get() across all live windows, paired
  // with `GetIndexOfWebContents(t->GetContents()) != kNoTab` ownership check.
  MockWebContents* ResolveHandleInThisModel(
      MockWebContents* raw_live_handle) const {
    if (!raw_live_handle || raw_live_handle->destroyed) {
      return nullptr;
    }
    return IndexOf(raw_live_handle) >= 0 ? raw_live_handle : nullptr;
  }

  MockWebContents* ResolveHandle(int tab_id) const {
    for (const auto& t : tabs) {
      if (t->id == tab_id && !t->destroyed) {
        return t.get();
      }
    }
    return nullptr;
  }

  int RealTabCount() const {
    int count = 0;
    for (const auto& t : tabs) {
      if (!t->is_placeholder) {
        ++count;
      }
    }
    return count;
  }

  void SyncSnapshot() { ++log->snapshot_pushes; }

  // Mirrors TabStripModel::OnChange(selection.active_tab_changed()): one
  // notification per mutation batch, so intermediate selection-model churn
  // inside CloseWebContentses is never visible.
  void NotifyActiveIfChanged(const MockWebContents* before) {
    MockWebContents* after = ActiveWebContents();
    if (after && after != before) {
      log->active_switches.push_back({.new_active_id = after->id,
                                      .new_active_is_placeholder =
                                          after->is_placeholder,
                                      .remaining_real_tabs = RealTabCount()});
      log->ever_active_ids.insert(after->id);
    }
  }

  // Mirrors RemoveTabFromIndexImpl selection bookkeeping: removing a tab left
  // of the active one keeps the same active tab; removing the active one
  // selects its neighbour.
  void EraseTabAt(int idx) {
    tabs.erase(tabs.begin() + idx);
    if (tabs.empty()) {
      active_index = -1;
    } else if (idx < active_index) {
      --active_index;
    } else if (active_index >= static_cast<int>(tabs.size())) {
      active_index = static_cast<int>(tabs.size()) - 1;
    }
  }

  MockWebContents* AppendWebContents(const std::string& url,
                                     bool is_placeholder,
                                     bool pinned = false,
                                     bool async_beforeunload = false,
                                     bool foreground = true) {
    if (reentrancy_guard_) {
      ++log->reentrancy_violations;
    }
    // Mirrors M160 TabStripModel::InsertDetachedTabAt:570: ReentrancyCheck is
    // held across InsertTabAtIndexImpl -> OnChange(kInserted).
    reentrancy_guard_ = true;
    auto wc = std::make_unique<MockWebContents>();
    wc->id = next_tab_id++;
    wc->url = url;
    wc->is_placeholder = is_placeholder;
    wc->pinned = pinned;
    wc->async_beforeunload_pending = async_beforeunload;
    MockWebContents* raw = wc.get();
    MockWebContents* before = ActiveWebContents();
    tabs.push_back(std::move(wc));
    // Mirrors AppendWebContents(foreground): ADD_ACTIVE only when foreground;
    // the first tab of an empty strip is always active.
    if (foreground || active_index < 0) {
      active_index = static_cast<int>(tabs.size()) - 1;
    }
    NotifyActiveIfChanged(before);
    log->events.push_back(is_placeholder ? "insert_placeholder"
                                         : "insert_real:" + url);

    bool has_placeholder = false;
    for (const auto& t : tabs) {
      if (t->is_placeholder) {
        has_placeholder = true;
        break;
      }
    }
    if (zan::ShouldPrunePlaceholderOnInsert(is_placeholder, has_placeholder)) {
      std::weak_ptr<bool> weak_browser = browser_alive_token;
      posted_tasks.push_back([this, weak_browser]() {
        auto alive = weak_browser.lock();
        if (!alive || !*alive) {
          return;
        }
        if (RealTabCount() <= 0) {
          return;
        }
        for (int i = static_cast<int>(tabs.size()) - 1; i >= 0; --i) {
          if (tabs[static_cast<size_t>(i)]->is_placeholder) {
            CloseWebContentsAt(i, CloseFlag::kNone);
          }
        }
      });
    }
    SyncSnapshot();
    if (on_tab_inserted_observer) {
      auto cb = on_tab_inserted_observer;
      on_tab_inserted_observer = nullptr;
      cb(*this, raw);
    }
    reentrancy_guard_ = false;
    return raw;
  }

  // Mirrors all 3 synchronous cleanup sites in tab_strip_model.cc:
  // re-checks `IsEmptyPlaceholderTab(GetWebContentsAt(ph_idx))` so a
  // placeholder promoted in-place to a real page is never discarded.
  void CleanupPlaceholderIfRealTabsRemain(MockWebContents* placeholder) {
    if (!placeholder) {
      return;
    }
    if (zan::ShouldCleanupPlaceholderAfterClose(true, RealTabCount())) {
      const int idx = IndexOf(placeholder);
      if (idx >= 0 && tabs[static_cast<size_t>(idx)]->is_placeholder) {
        CloseWebContentsAt(idx, CloseFlag::kNone);
      }
    }
  }

  // Mirrors M160 TabStripModel::CloseAllTabs() called by UnloadController::OnWindowClosing.
  void CloseAllTabs() {
    if (reentrancy_guard_) {
      ++log->reentrancy_violations;
    }
    reentrancy_guard_ = true;
    closing_all_ = true;
    std::vector<MockWebContents*> all;
    for (int i = static_cast<int>(tabs.size()) - 1; i >= 0; --i) {
      all.push_back(tabs[static_cast<size_t>(i)].get());
    }
    CloseTabs(all, CloseFlag::kCreateHistoricalTab);
    reentrancy_guard_ = false;
  }

  // Mirrors M160 TabStripModel::ExecuteCloseTabs (prepares placeholder OUTSIDE
  // reentrancy_guard_, re-verifies TabHandles belong to `this` model).
  void ExecuteCloseTabs(const std::vector<MockWebContents*>& tab_handles,
                        CloseFlag flag) {
    if (reentrancy_guard_) {
      ++log->reentrancy_violations;
    }
    MockWebContents* placeholder = nullptr;
    {
      int closable = 0;
      bool has_real = false;
      for (MockWebContents* h : tab_handles) {
        if (MockWebContents* wc = ResolveHandleInThisModel(h)) {
          ++closable;
          if (!wc->is_placeholder) {
            has_real = true;
          }
        }
      }
      zan::EmptyLastTabCloseInput in{
          .shell_enabled = shell_enabled,
          .is_normal_type = is_normal_type,
          .closing_all_tabs_for_window_close = closing_all_,
          .attempting_to_close_browser = attempting_to_close_browser_,
          .closing_whole_strip = (closable == static_cast<int>(tabs.size())),
          .has_non_placeholder_target = has_real,
      };
      if (zan::ShouldInsertPlaceholderBeforeClose(in)) {
        // Mirrors production: the placeholder is appended in the BACKGROUND so
        // the closing tab stays active (no hide/show round trip) until it is
        // actually removed.
        placeholder = AppendWebContents("about:blank", /*is_placeholder=*/true,
                                        /*pinned=*/false,
                                        /*async_beforeunload=*/false,
                                        /*foreground=*/false);
      }
    }
    reentrancy_guard_ = true;
    std::vector<MockWebContents*> targets;
    for (MockWebContents* h : tab_handles) {
      if (MockWebContents* wc = ResolveHandleInThisModel(h);
          wc && wc != placeholder) {
        targets.push_back(wc);
      }
    }
    if (!targets.empty()) {
      CloseTabs(targets, flag);
    }
    reentrancy_guard_ = false;
    CleanupPlaceholderIfRealTabsRemain(placeholder);
  }

  void CloseWebContentsAt(int idx, CloseFlag flag) {
    assert(idx >= 0 && idx < static_cast<int>(tabs.size()));
    CloseTabs({tabs[static_cast<size_t>(idx)].get()}, flag);
  }

  // Mirrors M160 TabStripModel::CloseTabs (single-tab path prepares placeholder
  // OUTSIDE guard; async beforeunload returns while real tabs remain in strip).
  void CloseTabs(std::vector<MockWebContents*> items, CloseFlag flag) {
    if (items.empty()) {
      return;
    }
    MockWebContents* placeholder = nullptr;
    if (!reentrancy_guard_ && !closing_all_) {
      bool has_real = false;
      for (MockWebContents* c : items) {
        if (ResolveHandleInThisModel(c) && !c->is_placeholder) {
          has_real = true;
          break;
        }
      }
      zan::EmptyLastTabCloseInput in{
          .shell_enabled = shell_enabled,
          .is_normal_type = is_normal_type,
          .closing_all_tabs_for_window_close = closing_all_,
          .attempting_to_close_browser = attempting_to_close_browser_,
          .closing_whole_strip = (static_cast<int>(items.size()) ==
                                  static_cast<int>(tabs.size())),
          .has_non_placeholder_target = has_real,
      };
      if (zan::ShouldInsertPlaceholderBeforeClose(in)) {
        std::vector<MockWebContents*> handles = items;
        // Mirrors production: the placeholder is appended in the BACKGROUND so
        // the closing tab stays active (no hide/show round trip) until it is
        // actually removed.
        placeholder = AppendWebContents("about:blank", /*is_placeholder=*/true,
                                        /*pinned=*/false,
                                        /*async_beforeunload=*/false,
                                        /*foreground=*/false);
        items.clear();
        for (MockWebContents* h : handles) {
          if (MockWebContents* wc = ResolveHandleInThisModel(h);
              wc && wc != placeholder) {
            items.push_back(wc);
          }
        }
        if (items.empty()) {
          CleanupPlaceholderIfRealTabsRemain(placeholder);
          return;
        }
      }
    }

    // Recompute closing_all AFTER placeholder pre-insertion!
    const bool closing_all =
        static_cast<int>(items.size()) == static_cast<int>(tabs.size());
    if (closing_all) {
      ++log->will_close_all_tabs_calls;
      log->events.push_back("WillCloseAllTabs");
    }

    MockWebContents* active_before_batch = ActiveWebContents();
    // Close each target unless its renderer has an async beforeunload pending.
    // Note: in M160, tabs awaiting async beforeunload remain in the strip when
    // CloseTabs returns, and renderer reply arrives later via ResolveAsyncBeforeUnload.
    for (MockWebContents* target : items) {
      const int idx = IndexOf(target);
      if (idx < 0) {
        continue;
      }
      if (target->async_beforeunload_pending) {
        log->events.push_back("beforeunload_pending:" + target->url);
        continue;
      }
      if (flag == CloseFlag::kCreateHistoricalTab && !target->is_placeholder) {
        log->tab_restore_stack.push_back(target->url);
      }
      log->events.push_back(target->is_placeholder
                                ? "close_placeholder"
                                : "close_real:" + target->url);
      target->destroyed = true;
      EraseTabAt(idx);
    }

    if (tabs.empty()) {
      // M160 UnloadController::TabStripEmpty() + Browser::TabStripEmpty()
      unload_state_ = UnloadState::kUnloadCompleted;
      log->events.push_back("TabStripEmpty->DestroyWindow");
      ++log->window_destroyed_calls;
      window_destroyed_ = true;
      *browser_alive_token = false;
      return;
    }

    NotifyActiveIfChanged(active_before_batch);
    SyncSnapshot();
    CleanupPlaceholderIfRealTabsRemain(placeholder);
  }

  // Mirrors M160 UnloadController::CancelWindowClose() called when user picks
  // Stay on a beforeunload dialog during window close.
  void CancelWindowClose() {
    attempting_to_close_browser_ = false;
    closing_all_ = false;
    window_hidden_for_close_ = false;
    unload_state_ = UnloadState::kIdle;
    log->events.push_back("CancelWindowClose");
  }

  // Simulates renderer replying asynchronously to a pending beforeunload prompt.
  void ResolveAsyncBeforeUnload(MockWebContents* target, bool allow_close) {
    assert(target && target->async_beforeunload_pending);
    target->async_beforeunload_pending = false;
    if (!allow_close) {
      log->events.push_back("beforeunload_stay:" + target->url);
      if (attempting_to_close_browser_ || closing_all_) {
        CancelWindowClose();
      }
      return;
    }
    log->events.push_back("beforeunload_leave:" + target->url);
    const int idx = IndexOf(target);
    if (idx < 0) {
      return;
    }
    if (attempting_to_close_browser_ || closing_all_) {
      // Window close in progress: close remaining tabs without placeholder.
      CloseAllTabs();
    } else {
      // Native UnloadController re-enters CloseWebContentsAt on Leave.
      CloseWebContentsAt(idx, CloseFlag::kCreateHistoricalTab);
    }
  }

  // Mirrors M160 BrowserView::OnWindowClosing -> UnloadController::OnWindowClosing -> CloseAllTabs.
  void OnWindowClosing() {
    ++log->window_close_calls;
    log->events.push_back("OnWindowClosing");
    attempting_to_close_browser_ = true;
    window_hidden_for_close_ = true;
    CloseAllTabs();
  }

  // Mirrors M160 chrome::MoveTabsToExistingWindow (detach without CloseTabs).
  std::unique_ptr<MockWebContents> DetachAt(int idx) {
    assert(idx >= 0 && idx < static_cast<int>(tabs.size()));
    auto wc = std::move(tabs[static_cast<size_t>(idx)]);
    MockWebContents* before = ActiveWebContents();
    EraseTabAt(idx);
    if (tabs.empty()) {
      unload_state_ = UnloadState::kUnloadCompleted;
      log->events.push_back("DetachLast->TabStripEmpty->DestroyWindow");
      ++log->window_destroyed_calls;
      window_destroyed_ = true;
      *browser_alive_token = false;
    } else {
      NotifyActiveIfChanged(before);
    }
    return wc;
  }

  void ExecuteCommand(std::string_view action) {
    const bool on_empty =
        ActiveWebContents() && ActiveWebContents()->is_placeholder;
    const auto decision =
        zan::DecideCommandOnEmptyPlaceholder(action, on_empty);
    if (decision == zan::EmptyTabCommandAction::kCloseWindow) {
      OnWindowClosing();
    } else if (decision == zan::EmptyTabCommandAction::kSuppress) {
      log->events.push_back(std::string("suppress:") + std::string(action));
    } else {
      log->events.push_back(std::string("pass:") + std::string(action));
      if (action == "new_tab") {
        AppendWebContents("chrome://newtab/", /*is_placeholder=*/false);
      } else if (action == "restore_tab" && !log->tab_restore_stack.empty()) {
        std::string url = log->tab_restore_stack.back();
        log->tab_restore_stack.pop_back();
        AppendWebContents(url, /*is_placeholder=*/false);
      } else if (action == "close_tab" && active_index >= 0) {
        CloseWebContentsAt(active_index, CloseFlag::kCreateHistoricalTab);
      }
    }
  }

  void DrainTasks() {
    auto tasks = std::move(posted_tasks);
    posted_tasks.clear();
    for (auto& fn : tasks) {
      fn();
    }
  }
};

// 1. Last real tab close keeps window open, UnloadController stays kIdle,
//    Ctrl+Shift+T restores real tab, and WeakPtr<Browser> delayed cleanup is safe.
void TestNonEmptyWindowCloseAndWeakPtrCleanup() {
  MockHostLog log;
  auto win = std::make_unique<MockBrowser>();
  win->log = &log;
  win->AppendWebContents("https://example.com/one", /*is_placeholder=*/false);

  // Close last real tab via CloseWebContentsAt (Cmd+W / ✕ / window.close).
  win->ExecuteCommand("close_tab");
  assert(!win->window_destroyed_);
  assert(win->unload_state_ == MockBrowser::UnloadState::kIdle);
  assert(log.will_close_all_tabs_calls == 0);
  assert(log.reentrancy_violations == 0);
  assert(win->tabs.size() == 1);
  assert(win->RealTabCount() == 0);
  assert(win->ActiveWebContents()->is_placeholder);
  assert(log.tab_restore_stack.size() == 1);
  assert(log.tab_restore_stack[0] == "https://example.com/one");

  // Page actions suppressed on empty placeholder.
  for (const char* act : {"reload", "stop", "back", "forward", "duplicate_tab",
                          "pin_tab", "copy_url", "find", "mute_site",
                          "split_tab"}) {
    assert(zan::DecideCommandOnEmptyPlaceholder(act, true) ==
           zan::EmptyTabCommandAction::kSuppress);
  }
  assert(zan::DecideCommandOnEmptyPlaceholder("new_tab", true) ==
         zan::EmptyTabCommandAction::kPassThrough);
  assert(zan::DecideCommandOnEmptyPlaceholder("restore_tab", true) ==
         zan::EmptyTabCommandAction::kPassThrough);
  for (const char* command : {"newWindow", "newIncognitoWindow"}) {
    for (bool has_other_real_tabs : {false, true}) {
      assert(zan::DecideCommandOnEmptyPlaceholder(
                 command, true, /*close_window_with_empty=*/true,
                 has_other_real_tabs) == zan::EmptyTabCommandAction::kPassThrough);
    }
  }

  // Ctrl+Shift+T restores the closed real tab and prunes placeholder with CLOSE_NONE.
  win->ExecuteCommand("restore_tab");
  win->DrainTasks();
  assert(win->tabs.size() == 1);
  assert(win->RealTabCount() == 1);
  assert(!win->ActiveWebContents()->is_placeholder);
  assert(win->ActiveWebContents()->url == "https://example.com/one");
  assert(win->unload_state_ == MockBrowser::UnloadState::kIdle);
  assert(log.tab_restore_stack.empty());  // placeholder never entered TabRestore

  // Second round: close last tab again -> open real tab -> destroy member Browser
  // BEFORE delayed cleanup task runs -> WeakPtr<Browser> prevents dangling deref.
  win->ExecuteCommand("close_tab");
  win->ExecuteCommand("new_tab");
  auto pending_tasks = std::move(win->posted_tasks);
  win->posted_tasks.clear();
  assert(!pending_tasks.empty());
  win.reset();  // Destroys MockBrowser before delayed task fires!
  for (auto& fn : pending_tasks) {
    fn();  // Must safely no-op without touching destroyed MockBrowser!
  }
}

// 2. Explicit window close, second Cmd+W, non-normal window, cross-window detach,
//    and foreign-window live TabHandle rejection.
void TestExplicitWindowCloseAndForeignHandleRejection() {
  // 2a. Second Cmd+W on empty window closes window via native OnWindowClosing.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://a.test", false);
    win.ExecuteCommand("close_tab");
    assert(!win.window_destroyed_);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);

    win.ExecuteCommand("close_tab");  // second Cmd+W on empty placeholder
    assert(win.window_destroyed_);
    assert(log.window_close_calls == 1);
    assert(log.window_destroyed_calls == 1);
    assert(win.closing_all_);
    assert(win.attempting_to_close_browser_);
    assert(win.unload_state_ == MockBrowser::UnloadState::kUnloadCompleted);
  }

  // 2b. Explicit window X / Cmd+Q on non-empty window closes cleanly;
  //     direct CloseAllTabs (closing_all_=true even before attempting_to_close_browser_)
  //     must never insert a placeholder.
  {
    assert(!zan::ShouldInsertPlaceholderBeforeClose(zan::EmptyLastTabCloseInput{
        .shell_enabled = true,
        .is_normal_type = true,
        .closing_all_tabs_for_window_close = true,
        .attempting_to_close_browser = false,
        .closing_whole_strip = true,
        .has_non_placeholder_target = true,
    }));
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://b.test", false);
    win.OnWindowClosing();
    assert(win.window_destroyed_);
    assert(log.window_destroyed_calls == 1);
    assert(log.reentrancy_violations == 0);
  }

  // 2c. Non-normal (popup) window closes normally on last tab close.
  {
    MockHostLog log;
    MockBrowser popup;
    popup.log = &log;
    popup.is_normal_type = false;
    popup.AppendWebContents("https://popup.test", false);
    popup.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(popup.window_destroyed_);
  }

  // 2d. Cross-window drag / tabs.move detaches without CloseTabs -> source closes.
  {
    MockHostLog log;
    MockBrowser src;
    src.log = &log;
    src.AppendWebContents("https://drag.test", false);
    auto moved = src.DetachAt(0);
    assert(moved != nullptr);
    assert(src.window_destroyed_);
  }

  // 2e. Foreign-window live TabHandle passed into ExecuteCloseTabs / CloseTabs
  //     must be rejected by GetIndexOfWebContents ownership check!
  {
    MockHostLog log;
    MockBrowser win_a, win_b;
    win_a.log = &log;
    win_b.log = &log;
    MockWebContents* a_tab = win_a.AppendWebContents("https://a.test", false);
    MockWebContents* b_tab = win_b.AppendWebContents("https://b.test", false);

    // Passing win_b's live tab handle to win_a's ExecuteCloseTabs must NOT close b_tab.
    win_a.ExecuteCloseTabs({a_tab, b_tab}, CloseFlag::kCreateHistoricalTab);
    assert(win_a.RealTabCount() == 0);
    assert(win_a.ActiveWebContents()->is_placeholder);
    assert(win_b.RealTabCount() == 1);
    assert(!b_tab->destroyed);
    assert(win_b.ActiveWebContents() == b_tab);
  }
}

// 3. True async beforeunload: pending reply, Stay, Leave, multi-tab partial allow,
//    and explicit window close while pending.
void TestAsyncBeforeUnloadFlows() {
  // 3a. Single tab with async beforeunload -> pending cleans temp placeholder -> Stay.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* dirty =
        win.AppendWebContents("https://dirty.test", false, false,
                              /*async_beforeunload=*/true);
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    // CloseTabs returned while renderer reply is still pending:
    // temporary placeholder must already be cleaned up, real tab still active, kIdle.
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1);
    assert(win.RealTabCount() == 1);
    assert(win.ActiveWebContents() == dirty);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);

    // User clicks Stay (reject):
    win.ResolveAsyncBeforeUnload(dirty, /*allow_close=*/false);
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1);
    assert(win.RealTabCount() == 1);
    assert(win.ActiveWebContents() == dirty);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);
  }

  // 3b. Single tab with async beforeunload -> Leave re-enters CloseTabs -> empty window!
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* dirty =
        win.AppendWebContents("https://dirty-leave.test", false, false,
                              /*async_beforeunload=*/true);
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(win.tabs.size() == 1 && win.ActiveWebContents() == dirty);

    // User clicks Leave (allow): native callback re-enters CloseWebContentsAt.
    win.ResolveAsyncBeforeUnload(dirty, /*allow_close=*/true);
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1);
    assert(win.RealTabCount() == 0);
    assert(win.ActiveWebContents()->is_placeholder);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);
    assert(log.tab_restore_stack.size() == 1);
    assert(log.tab_restore_stack[0] == "https://dirty-leave.test");
  }

  // 3c. Multi-tab close-all with async beforeunload: Tab A allows, Tab B rejects.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* t1 =
        win.AppendWebContents("https://t1.test", false, false,
                              /*async_beforeunload=*/true);
    MockWebContents* t2 =
        win.AppendWebContents("https://t2.test", false, false,
                              /*async_beforeunload=*/true);
    win.ExecuteCloseTabs({t1, t2}, CloseFlag::kCreateHistoricalTab);
    // Both pending -> temp placeholder cleaned immediately.
    assert(win.tabs.size() == 2);
    assert(win.RealTabCount() == 2);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);

    // Tab 1 allows, Tab 2 stays:
    win.ResolveAsyncBeforeUnload(t1, /*allow_close=*/true);
    win.ResolveAsyncBeforeUnload(t2, /*allow_close=*/false);
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1);
    assert(win.RealTabCount() == 1);
    assert(win.ActiveWebContents() == t2);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);
  }

  // 3d. Explicit OnWindowClosing while beforeunload is pending -> closes cleanly.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* dirty =
        win.AppendWebContents("https://pending-x.test", false, false,
                              /*async_beforeunload=*/true);
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(win.tabs.size() == 1 && win.ActiveWebContents() == dirty);

    // User clicks window X while dialog is pending, then confirms Leave:
    win.OnWindowClosing();
    assert(!win.window_destroyed_);  // still waiting for renderer reply
    assert(win.attempting_to_close_browser_);
    win.ResolveAsyncBeforeUnload(dirty, /*allow_close=*/true);
    assert(win.window_destroyed_);
    assert(win.unload_state_ == MockBrowser::UnloadState::kUnloadCompleted);
    assert(log.window_destroyed_calls == 1);
  }

  // 3e. Explicit OnWindowClosing while beforeunload is pending -> user clicks
  //     Stay -> M160 CancelWindowClose() resets hidden/attempting/closing_all_
  //     to kIdle, and a subsequent normal last-tab close still keeps empty window.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* dirty =
        win.AppendWebContents("https://pending-x-stay.test", false, false,
                              /*async_beforeunload=*/true);
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(win.tabs.size() == 1 && win.ActiveWebContents() == dirty);

    win.OnWindowClosing();
    assert(!win.window_destroyed_);
    assert(win.attempting_to_close_browser_);
    assert(win.window_hidden_for_close_);

    // User clicks Stay -> CancelWindowClose resets state back to kIdle:
    win.ResolveAsyncBeforeUnload(dirty, /*allow_close=*/false);
    assert(!win.window_destroyed_);
    assert(!win.attempting_to_close_browser_);
    assert(!win.closing_all_);
    assert(!win.window_hidden_for_close_);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);
    assert(win.tabs.size() == 1 && win.ActiveWebContents() == dirty);

    // Subsequent normal close of that last real tab must STILL keep window open!
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1);
    assert(win.RealTabCount() == 0);
    assert(win.ActiveWebContents()->is_placeholder);
    assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);
  }
}

// 4. M160 InsertDetachedTabAt guard boundary & in-place placeholder promotion.
void TestGuardBoundaryAndInPlacePromotion() {
  // 4a. Legal observer action inside InsertDetachedTabAt guard: promotes
  //     placeholder in-place (clears is_placeholder, no strip mutation).
  //     Captured-pointer cleanup MUST re-check IsEmptyPlaceholderTab and NOT
  //     discard the newly promoted real page!
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://old.test", false);
    win.on_tab_inserted_observer = [](MockBrowser&, MockWebContents* ph) {
      ph->url = "https://example.org/promoted";
      ph->is_placeholder = false;
    };
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    win.DrainTasks();
    assert(log.reentrancy_violations == 0);
    assert(!win.window_destroyed_);
    assert(win.RealTabCount() == 1);
    assert(win.tabs.size() == 1);
    assert(!win.ActiveWebContents()->is_placeholder);
    assert(win.ActiveWebContents()->url == "https://example.org/promoted");
  }

  // 4b. Verify Mock faithfully mirrors M160 InsertDetachedTabAt:570 guard:
  //     attempting a synchronous strip mutation inside on_tab_inserted_observer
  //     MUST be detected by reentrancy_guard_ (reentrancy_violations > 0).
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.on_tab_inserted_observer = [](MockBrowser& b, MockWebContents*) {
      b.AppendWebContents("https://illegal-reentrant.test", false);
    };
    win.AppendWebContents("https://trigger.test", false);
    assert(log.reentrancy_violations == 1);
  }
}

// 5. Multi-window, Incognito, pinned/essential tabs, Route D member window.
void TestWindowVariantsAndPinnedTabs() {
  // 5a. Two independent normal windows: closing last tab in W1 leaves W1 empty
  //     without affecting W2.
  {
    MockHostLog log;
    MockBrowser w1, w2;
    w1.log = &log;
    w2.log = &log;
    w1.AppendWebContents("https://w1.test", false);
    w2.AppendWebContents("https://w2.test", false);
    w1.ExecuteCommand("close_tab");
    assert(!w1.window_destroyed_ && w1.RealTabCount() == 0);
    assert(!w2.window_destroyed_ && w2.RealTabCount() == 1);
  }

  // 5b. Incognito and Route D member normal windows keep open on last tab close.
  {
    MockHostLog log;
    MockBrowser incog;
    incog.log = &log;
    incog.is_incognito = true;
    incog.AppendWebContents("https://private.test", false);
    incog.ExecuteCommand("close_tab");
    assert(!incog.window_destroyed_ && incog.RealTabCount() == 0);

    MockBrowser member;
    member.log = &log;
    member.is_member = true;
    member.AppendWebContents("https://member.test", false);
    member.ExecuteCommand("close_tab");
    assert(!member.window_destroyed_ && member.RealTabCount() == 0);
  }

  // 5c. Pinned tab + regular tab: closing last regular tab selects pinned tab
  //     (no placeholder); closing pinned tab then enters empty state.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://pinned.test", false, /*pinned=*/true);
    win.AppendWebContents("https://regular.test", false, /*pinned=*/false);
    win.CloseWebContentsAt(1, CloseFlag::kCreateHistoricalTab);
    assert(win.tabs.size() == 1 && win.RealTabCount() == 1);
    assert(win.ActiveWebContents()->pinned);

    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(!win.window_destroyed_ && win.RealTabCount() == 0);
    assert(win.ActiveWebContents()->is_placeholder);
  }
}

// 6. Route D single-source-of-truth Host visibility ownership (forward order,
//    reverse order with background real tab / in-place navigation, switch-back
//    to empty Host skipping placeholder, and subsequent real-tab restore).
void TestRouteDHostVisibilityOwnership() {
  bool host_visible = true;
  bool route_d_hidden = false;
  auto sync_host = [&](bool has_wc, bool is_placeholder) {
    const auto op = zan::DecideEmptyContentsVisibilityOp(
        /*shell_enabled=*/true, /*is_normal_type=*/true, has_wc,
        is_placeholder, host_visible, route_d_hidden);
    if (op == zan::EmptyContentsVisibilityOp::kHide) {
      host_visible = false;
    } else if (op == zan::EmptyContentsVisibilityOp::kShow) {
      host_visible = true;
    }
  };
  auto set_host_content_visible = [&](bool visible, bool has_wc,
                                      bool active_is_placeholder) {
    route_d_hidden = !visible;
    if (!visible) {
      host_visible = false;
    } else if (zan::ShouldShowHostWebViewOnRouteDRestore(
                   has_wc, active_is_placeholder)) {
      host_visible = true;
    }
  };

  // 6a. Forward order: Route D hides Host first -> Host becomes empty -> gets real tab.
  set_host_content_visible(/*visible=*/false, /*has_wc=*/true,
                           /*active_is_placeholder=*/false);
  assert(!host_visible && route_d_hidden);
  sync_host(/*has_wc=*/true, /*is_placeholder=*/true);
  assert(!host_visible);
  sync_host(/*has_wc=*/true, /*is_placeholder=*/false);
  assert(!host_visible);  // Member still active -> MUST stay hidden!

  // 6b. Reverse order (R2 counterexample): Host hidden by empty gate FIRST ->
  //     switch to Member -> Host receives background real tab / in-place promotion
  //     while Member is still active -> Host MUST remain hidden!
  set_host_content_visible(/*visible=*/true, /*has_wc=*/true,
                           /*active_is_placeholder=*/false);
  assert(host_visible && !route_d_hidden);
  sync_host(/*has_wc=*/true, /*is_placeholder=*/true);
  assert(!host_visible);
  set_host_content_visible(/*visible=*/false, /*has_wc=*/true,
                           /*active_is_placeholder=*/true);
  assert(!host_visible && route_d_hidden);
  sync_host(/*has_wc=*/true, /*is_placeholder=*/false);
  assert(!host_visible);  // Member still active -> MUST stay hidden!

  // 6c. Switch back to Host while Host is STILL empty -> SetHostContentVisible(true)
  //     skips placeholder -> subsequent real tab restores visibility immediately.
  set_host_content_visible(/*visible=*/true, /*has_wc=*/true,
                           /*active_is_placeholder=*/true);
  assert(!route_d_hidden && !host_visible);
  sync_host(/*has_wc=*/true, /*is_placeholder=*/true);
  assert(!host_visible);
  sync_host(/*has_wc=*/true, /*is_placeholder=*/false);
  assert(host_visible);

  // 6d. Split-view second pane appearing while Member is active MUST be hidden,
  //     and unbound null-WebContents slot MUST NOT be shown on restore.
  route_d_hidden = true;
  bool split_pane_visible = true;  // default views::View visible_=true
  assert(zan::DecideEmptyContentsVisibilityOp(
             /*shell_enabled=*/true, /*is_normal_type=*/true, /*has_wc=*/true,
             /*active_is_placeholder=*/false, split_pane_visible,
             route_d_hidden) == zan::EmptyContentsVisibilityOp::kHide);
  assert(!zan::ShouldShowHostWebViewOnRouteDRestore(
      /*has_web_contents=*/false, /*web_view_is_placeholder=*/false));
}

// 7. Startup & OpenEmptyWindow empty-placeholder eligibility:
//    suppresses synthetic default NTP at source (DetermineStartupTabs /
//    RestoreOrCreateBrowser) while preserving user-configured startup prefs
//    (including explicit chrome://newtab/), pinned tabs, plain `--headless`,
//    non-normal (app/PWA/DevTools) windows, and active-tab overwrites.
void TestStartupAndNewWindowEmptyPlaceholderPolicy() {
  // Source-level suppression of synthetic NTP:
  assert(zan::ShouldSuppressSyntheticStartupNtp(/*shell_enabled=*/true,
                                                /*is_headless=*/false));
  assert(!zan::ShouldSuppressSyntheticStartupNtp(/*shell_enabled=*/false,
                                                 /*is_headless=*/false));
  // Plain `--headless` mode MUST NOT suppress synthetic NTP.
  assert(!zan::ShouldSuppressSyntheticStartupNtp(/*shell_enabled=*/true,
                                                 /*is_headless=*/true));

  // Replay DetermineStartupTabs + OpenTabsInBrowser for two key cases:
  auto simulate_startup = [](bool shell_enabled, bool is_normal,
                             bool is_headless, bool overwrite,
                             const std::vector<std::string>& prefs_urls,
                             const std::vector<std::string>& pinned_urls) {
    std::vector<std::string> tabs = prefs_urls;
    const bool prefs_originally_empty = prefs_urls.empty();
    if (prefs_originally_empty &&
        !zan::ShouldSuppressSyntheticStartupNtp(shell_enabled, is_headless)) {
      tabs.push_back("chrome://newtab/");
    }
    for (const auto& p : pinned_urls) {
      tabs.push_back(p);
    }
    if (tabs.empty()) {
      tabs.push_back(
          zan::ShouldSuppressSyntheticStartupNtp(shell_enabled, is_headless)
              ? ""
              : "chrome://newtab/");
    }
    std::vector<std::string> opened;
    for (const auto& u : tabs) {
      if (zan::ShouldSkipSyntheticStartupSentinel(shell_enabled, is_normal,
                                                  is_headless, overwrite,
                                                  u.empty())) {
        continue;
      }
      opened.push_back(u);
    }
    if (opened.empty()) {
      opened.push_back(zan::ShouldUseEmptyPlaceholderForEmptyBrowser(
                           shell_enabled, is_normal, is_headless)
                           ? "<placeholder>"
                           : "chrome://newtab/");
    }
    return opened;
  };

  // 7a. Default startup, no pinned tabs -> sole invisible placeholder.
  {
    const auto opened = simulate_startup(true, true, false, false, {}, {});
    assert(opened.size() == 1 && opened[0] == "<placeholder>");
  }
  // 7b. Default startup + 1 pinned tab -> pinned tab ONLY, zero Google NTP.
  {
    const auto opened = simulate_startup(true, true, false, false, {},
                                         {"https://pinned.example/"});
    assert(opened.size() == 1 && opened[0] == "https://pinned.example/");
  }
  // 7c. User manually configured `[https://example.org/, chrome://newtab/]` ->
  //     BOTH user-configured tabs preserved (zero dropped tabs!).
  {
    const auto opened = simulate_startup(
        true, true, false, false,
        {"https://example.org/", "chrome://newtab/"}, {});
    assert(opened.size() == 2 && opened[0] == "https://example.org/" &&
           opened[1] == "chrome://newtab/");
  }
  // 7d. Plain `--headless` -> keeps standard chrome://newtab/.
  {
    const auto opened = simulate_startup(true, true, true, false, {}, {});
    assert(opened.size() == 1 && opened[0] == "chrome://newtab/");
  }
  // 7e. Non-normal (App/PWA/DevTools) window -> keeps standard fallback.
  {
    const auto opened = simulate_startup(true, false, false, false, {}, {});
    assert(opened.size() == 1 && opened[0] == "");
  }
  // 7f. Empty browser fallback (`OpenEmptyWindow` / `count() == 0`):
  assert(zan::ShouldUseEmptyPlaceholderForEmptyBrowser(true, true, false));
  assert(!zan::ShouldUseEmptyPlaceholderForEmptyBrowser(false, true, false));
  assert(!zan::ShouldUseEmptyPlaceholderForEmptyBrowser(true, false, false));
  assert(!zan::ShouldUseEmptyPlaceholderForEmptyBrowser(true, true, true));
  // 7f'. A Route D member whose first window restores the profile's last
  //      session seeds the placeholder; an explicit URL or no restore keeps the
  //      navigable first tab.
  static_assert(zan::ShouldSeedRestoringMemberWithPlaceholder(false, true));
  static_assert(!zan::ShouldSeedRestoringMemberWithPlaceholder(true, true));
  static_assert(!zan::ShouldSeedRestoringMemberWithPlaceholder(false, false));
  static_assert(!zan::ShouldSeedRestoringMemberWithPlaceholder(true, false));
  // 7f'''. Member restore decision: configured after a clean exit; after a
  //        crash only the crash-loop guard decides (B crashing twice in a row
  //        safe-starts even with "Continue where you left off").
  static_assert(zan::ShouldRestoreMemberSession(true, false, false));
  static_assert(!zan::ShouldRestoreMemberSession(false, false, false));
  static_assert(zan::ShouldRestoreMemberSession(true, true, true));
  static_assert(!zan::ShouldRestoreMemberSession(true, true, false));
  static_assert(zan::ShouldRestoreMemberSession(false, true, true));
  // 7f''. A restore that finishes after the user switched away still fills
  //       the hidden member; only a closing (or non-member) browser is
  //       treated as about to be deleted, as Chromium does.
  // A member waiting on a (cancellable) beforeunload prompt stays showable so
  // the prompt can be answered; one whose deletion is scheduled never is.
  static_assert(zan::CanShowMember(false));
  static_assert(!zan::CanShowMember(true));
  static_assert(zan::IsLiveMember(true, false));
  static_assert(!zan::IsLiveMember(true, true));  // visible, waiting on beforeunload
  static_assert(!zan::IsLiveMember(false, false));
  static_assert(zan::IsHiddenLiveMember(true, false, false));
  static_assert(!zan::IsHiddenLiveMember(true, true, false));
  static_assert(!zan::IsHiddenLiveMember(true, false, true));
  static_assert(!zan::IsHiddenLiveMember(false, false, false));

  // 7g. SessionRestoreImpl::FinishedTabCreation(false, false, ...) replay when
  //     always_create_tabbed_browser_ == true (Continue where you left off with
  //     no restorable normal windows, returning a non-null browser to
  //     RestoreOrCreateBrowser):
  auto simulate_empty_session_restore =
      [](bool shell_enabled, bool is_normal, bool is_headless,
         bool whats_new_enabled, std::vector<std::string> startup_tabs) {
        const std::string kWhatsNew = "chrome://whats-new/";
        if (startup_tabs.empty() ||
            (startup_tabs.size() == 1 && whats_new_enabled &&
             startup_tabs[0] == kWhatsNew)) {
          if (!zan::ShouldSuppressSyntheticStartupNtp(shell_enabled,
                                                      is_headless)) {
            startup_tabs.push_back("chrome://newtab/");
          }
        }
        std::vector<std::string> tabs;
        for (const auto& url : startup_tabs) {
          if (url == kWhatsNew) {
            // StartWhatsNewFetch(browser); continue; (no synchronous tab)
            continue;
          }
          tabs.push_back(url);
        }
        if (tabs.empty() && zan::ShouldUseEmptyPlaceholderForEmptyBrowser(
                                shell_enabled, is_normal, is_headless)) {
          tabs.push_back("<placeholder>");
        }
        return tabs;
      };

  // Empty restore on normal desktop Zan -> non-null window with sole placeholder, zero NTP.
  {
    const auto tabs = simulate_empty_session_restore(true, true, false, true, {});
    assert(tabs.size() == 1 && tabs[0] == "<placeholder>");
  }
  // Empty restore with What's New only -> zero synchronous NTP, placeholder seeded before Show().
  {
    const auto tabs = simulate_empty_session_restore(
        true, true, false, true, {"chrome://whats-new/"});
    assert(tabs.size() == 1 && tabs[0] == "<placeholder>");
  }
  // Empty restore with CLI/user URL -> opens real URL, no placeholder.
  {
    const auto tabs = simulate_empty_session_restore(
        true, true, false, true, {"https://example.org/"});
    assert(tabs.size() == 1 && tabs[0] == "https://example.org/");
  }
  // Empty restore under plain `--headless` -> keeps upstream chrome://newtab/.
  {
    const auto tabs = simulate_empty_session_restore(true, true, true, true, {});
    assert(tabs.size() == 1 && tabs[0] == "chrome://newtab/");
  }
}

// 8. The placeholder owns a backdrop, only web pages own card decorations.
void TestEmptyCanvasPolicy() {
  // 8a. Visibility gate matrix
  zan::EmptyCanvasCardInput base{
      .shell_enabled = true,
      .is_normal_type = true,
      .is_fullscreen = false,
      .is_in_split = false,
      .host_hidden_by_route_d = false,
      .active_is_placeholder = true,
  };
  assert(zan::ShouldShowEmptyCanvasCard(base));

  auto with = [&](auto mutate) {
    auto copy = base;
    mutate(copy);
    return zan::ShouldShowEmptyCanvasCard(copy);
  };
  // Invariant 1: Route D member active over Host MUST hide empty canvas card.
  assert(!with([](auto& x) { x.host_hidden_by_route_d = true; }));
  // Invariant 2: Opening any real tab MUST hide empty canvas card.
  assert(!with([](auto& x) { x.active_is_placeholder = false; }));
  // Non-inset / non-normal / split / disabled shell MUST hide empty canvas card.
  assert(!with([](auto& x) { x.is_fullscreen = true; }));
  assert(!with([](auto& x) { x.is_in_split = true; }));
  assert(!with([](auto& x) { x.is_normal_type = false; }));
  assert(!with([](auto& x) { x.shell_enabled = false; }));

  // A translucent empty window has no canvas. Route D hides the NTP too.
  using zan::ShouldInsetCornerMasksPaintCard;
  assert(ShouldInsetCornerMasksPaintCard(true, false, false));
  assert(ShouldInsetCornerMasksPaintCard(false, true, false));
  assert(ShouldInsetCornerMasksPaintCard(false, false,
                                         zan::ShouldShowEmptyNtpSurface(base)));
  assert(ShouldInsetCornerMasksPaintCard(false, true, true));
  assert(ShouldInsetCornerMasksPaintCard(true, true, false));
  assert(ShouldInsetCornerMasksPaintCard(true, false, true));
  assert(ShouldInsetCornerMasksPaintCard(true, true, true));
  base.host_hidden_by_route_d = true;
  assert(!ShouldInsetCornerMasksPaintCard(false, zan::ShouldShowEmptyCanvasCard(base),
                                          zan::ShouldShowEmptyNtpSurface(base)));

  // Unloaded-pinned-tab placeholder invariant: when any real tab remains in
  // the strip (e.g. discarded pinned tab or live tab in another Space),
  // Ctrl/Cmd+W on the active placeholder must suppress instead of closing the
  // window, and background inserts while the placeholder stays active must not
  // prune it prematurely.
  assert(zan::DecideCommandOnEmptyPlaceholder("close_tab", true, true, false) ==
         zan::EmptyTabCommandAction::kCloseWindow);
  assert(zan::DecideCommandOnEmptyPlaceholder("close_tab", true, true, true) ==
         zan::EmptyTabCommandAction::kSuppress);
  assert(zan::DecideCommandOnEmptyPlaceholder("closeTab", true, true, true) ==
         zan::EmptyTabCommandAction::kSuppress);
  assert(zan::ShouldPrunePlaceholderOnInsert(false, true, false));
  assert(!zan::ShouldPrunePlaceholderOnInsert(false, true, true));
}

// 9. Last-tab close must never flash: the pre-inserted placeholder is appended
//    in the BACKGROUND, so the closing page stays active (zero hide/show round
//    trips) while beforeunload is pending or cancelled, and the strip switches
//    exactly once, straight to the placeholder, only after the last real tab
//    has left the model (no stale closing tab in the first empty-NTP snapshot).
void TestLastTabCloseNeverFlashesPlaceholder() {
  auto ids_of_placeholders_ever_active = [](const MockHostLog& log,
                                            const MockBrowser& win) {
    int n = 0;
    for (const auto& t : win.tabs) {
      if (t->is_placeholder && log.ever_active_ids.count(t->id) != 0) {
        ++n;
      }
    }
    return n;
  };

  // 9a. Async beforeunload, user allows: 0 switches while pending, exactly 1
  //     switch on BeforeUnloadACK(proceed=true), with 0 real tabs left.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* dirty =
        win.AppendWebContents("https://async-leave.test", false, false,
                              /*async_beforeunload=*/true);
    log.active_switches.clear();
    log.ever_active_ids.clear();

    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(log.active_switches.empty());
    assert(log.ever_active_ids.empty());
    assert(win.ActiveWebContents() == dirty);
    assert(win.tabs.size() == 1 && win.RealTabCount() == 1);

    win.ResolveAsyncBeforeUnload(dirty, /*allow_close=*/true);
    assert(log.active_switches.size() == 1);
    assert(log.active_switches[0].new_active_is_placeholder);
    assert(log.active_switches[0].remaining_real_tabs == 0);
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1 && win.ActiveWebContents()->is_placeholder);
  }

  // 9b. Async beforeunload, user cancels: 0 switches end to end.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* dirty =
        win.AppendWebContents("https://async-stay.test", false, false,
                              /*async_beforeunload=*/true);
    log.active_switches.clear();
    log.ever_active_ids.clear();

    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    win.ResolveAsyncBeforeUnload(dirty, /*allow_close=*/false);
    win.DrainTasks();
    assert(log.active_switches.empty());
    assert(log.ever_active_ids.empty());
    assert(win.tabs.size() == 1 && win.ActiveWebContents() == dirty);
  }

  // 9c. No beforeunload, synchronous close: exactly 1 switch, taken after the
  //     real tab has been removed.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://sync.test", false);
    log.active_switches.clear();
    log.ever_active_ids.clear();

    win.ExecuteCommand("close_tab");
    assert(log.active_switches.size() == 1);
    assert(log.active_switches[0].new_active_is_placeholder);
    assert(log.active_switches[0].remaining_real_tabs == 0);
    assert(win.tabs.size() == 1 && win.ActiveWebContents()->is_placeholder);
  }

  // 9d. Close the whole strip where one tab has a pending beforeunload: the
  //     placeholder is inserted and cleaned up in the background and is never
  //     the active tab; focus lands on the still-open dirty tab.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    MockWebContents* clean = win.AppendWebContents("https://clean.test", false);
    MockWebContents* dirty =
        win.AppendWebContents("https://dirty-batch.test", false, false,
                              /*async_beforeunload=*/true);
    win.active_index = win.IndexOf(clean);
    const int first_placeholder_id = win.next_tab_id;
    log.active_switches.clear();
    log.ever_active_ids.clear();

    win.ExecuteCloseTabs({clean, dirty}, CloseFlag::kCreateHistoricalTab);
    win.DrainTasks();
    assert(win.tabs.size() == 1 && win.ActiveWebContents() == dirty);
    assert(log.ever_active_ids.count(first_placeholder_id) == 0);
    for (const auto& sw : log.active_switches) {
      assert(!sw.new_active_is_placeholder);
    }
    assert(ids_of_placeholders_ever_active(log, win) == 0);

    win.ResolveAsyncBeforeUnload(dirty, /*allow_close=*/false);
    assert(log.ever_active_ids.count(first_placeholder_id) == 0);
    assert(win.tabs.size() == 1 && win.ActiveWebContents() == dirty);
  }
}

}  // namespace

// 10. The Zan Menu's Layer 2 commands (`executeCommand`) and Alt+F / F10
//     (`show_app_menu`) on the empty placeholder: zoom and print have no page
//     and are suppressed; full screen, clearing browsing data, the task
//     manager, exit and the menu pass through. A real page runs all of them.
//     Full screen alone runs on the Route D Host's own top-level window.
void TestAppMenuV2CommandsOnPlaceholder() {
  for (const char* command : {"zoomIn", "zoomOut", "zoomReset", "print"}) {
    for (bool has_other_real_tabs : {false, true}) {
      assert(zan::DecideCommandOnEmptyPlaceholder(
                 command, true, /*close_window_with_empty=*/true,
                 has_other_real_tabs) == zan::EmptyTabCommandAction::kSuppress);
    }
    assert(zan::DecideCommandOnEmptyPlaceholder(command, false) ==
           zan::EmptyTabCommandAction::kPassThrough);
  }
  for (const char* command : {"fullscreen", "clearBrowsingData", "taskManager",
                              "exit", "show_app_menu"}) {
    for (bool has_other_real_tabs : {false, true}) {
      assert(zan::DecideCommandOnEmptyPlaceholder(
                 command, true, /*close_window_with_empty=*/true,
                 has_other_real_tabs) ==
             zan::EmptyTabCommandAction::kPassThrough);
    }
    assert(zan::DecideCommandOnEmptyPlaceholder(command, false) ==
           zan::EmptyTabCommandAction::kPassThrough);
  }
  // (no near-miss spelling slips through the suppress list)
  assert(zan::DecideCommandOnEmptyPlaceholder("zoom", true) ==
         zan::EmptyTabCommandAction::kPassThrough);
  assert(zan::DecideCommandOnEmptyPlaceholder("printPreview", true) ==
         zan::EmptyTabCommandAction::kPassThrough);

  assert(zan::ExecutesOnHostWindow("fullscreen"));
  for (const char* command :
       {"zoomIn", "zoomOut", "zoomReset", "print", "clearBrowsingData",
        "taskManager", "exit", "find", "savePage", "toggleDevTools",
        "newWindow", "Fullscreen", ""}) {
    assert(!zan::ExecutesOnHostWindow(command));
  }
  static_assert(zan::ExecutesOnHostWindow("fullscreen"));
  static_assert(zan::DecideCommandOnEmptyPlaceholder("print", true) ==
                zan::EmptyTabCommandAction::kSuppress);
}

int main() {
  TestNonEmptyWindowCloseAndWeakPtrCleanup();
  TestExplicitWindowCloseAndForeignHandleRejection();
  TestAsyncBeforeUnloadFlows();
  TestGuardBoundaryAndInPlacePromotion();
  TestWindowVariantsAndPinnedTabs();
  TestRouteDHostVisibilityOwnership();
  TestStartupAndNewWindowEmptyPlaceholderPolicy();
  TestEmptyCanvasPolicy();
  TestLastTabCloseNeverFlashesPlaceholder();
  TestAppMenuV2CommandsOnPlaceholder();
  std::puts(
      "empty_tab_policy_test: PASS (10 contract suites, CloseTabs + "
      "OnWindowClosing + async beforeunload + M160 guard/promotion + foreign "
      "handle + WeakPtr<Browser> cleanup + Route D visibility ownership + "
      "startup/new-window placeholder + empty-state inset canvas card + "
      "background last-tab placeholder + Zan Menu Layer 2 commands)");
  return 0;
}
