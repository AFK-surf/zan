// Stateful Mock-host C++20 lifecycle & contract tests for Zan's empty-window
// placeholder policy (`zan_empty_tab_policy.h`).
// Evidence tier: Mock host (uses production-named state sources:
// `TabStripModel::closing_all_`, `UnloadController::is_attempting_to_close_browser()`,
// `ReentrancyCheck`, `TabHandle` re-verification, `WillCloseAllTabs` recomputation,
// `beforeunload` single & multi-tab cancellation, synchronous observer mutation,
// Route D hidden Host ContentsWebView, and PR-A crash/session restore —
// NOT Real Chromium 160).

#include <cassert>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_empty_tab_policy.h"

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
  bool cancel_beforeunload = false;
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
};

struct MockBrowser {
  bool shell_enabled = true;
  bool is_normal_type = true;
  bool is_incognito = false;
  bool is_member = false;

  // Production-named state sources (never manually forced by tests):
  enum class UnloadState { kIdle, kUnloadCompleted };
  UnloadState unload_state_ = UnloadState::kIdle;  // UnloadController::state_
  bool closing_all_ = false;                  // TabStripModel::closing_all_
  bool attempting_to_close_browser_ = false;  // UnloadController::is_attempting_to_close_browser()
  bool reentrancy_guard_ = false;             // TabStripModel::reentrancy_guard_
  bool window_hidden_for_close_ = false;      // BrowserView::OnWindowClosing hide
  bool window_destroyed_ = false;

  // ContentsWebView visibility + empty-gate tracking (ZanMcvState):
  bool contents_view_visible_ = true;
  bool contents_hidden_by_empty_gate_ = false;

  int next_tab_id = 1;
  int active_index = -1;

  std::vector<std::unique_ptr<MockWebContents>> tabs;
  std::vector<std::function<void()>> posted_tasks;
  // Optional synchronous observer hook fired during AppendWebContents(kInserted):
  std::function<void(MockBrowser&, MockWebContents*)> on_tab_inserted_observer;
  MockHostLog* log = nullptr;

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

  void SyncVisualsAndSnapshot() {
    MockWebContents* active = ActiveWebContents();
    const auto op = zan::DecideEmptyContentsVisibilityOp(
        shell_enabled, is_normal_type, active && active->is_placeholder,
        contents_view_visible_, contents_hidden_by_empty_gate_);
    if (op == zan::EmptyContentsVisibilityOp::kHideAndTrack) {
      contents_view_visible_ = false;
      contents_hidden_by_empty_gate_ = true;
    } else if (op == zan::EmptyContentsVisibilityOp::kRestoreTracked) {
      contents_hidden_by_empty_gate_ = false;
      contents_view_visible_ = true;
    }
    ++log->snapshot_pushes;
  }

  MockWebContents* AppendWebContents(const std::string& url,
                                     bool is_placeholder,
                                     bool pinned = false,
                                     bool cancel_beforeunload = false) {
    if (reentrancy_guard_) {
      ++log->reentrancy_violations;
    }
    reentrancy_guard_ = true;
    auto wc = std::make_unique<MockWebContents>();
    wc->id = next_tab_id++;
    wc->url = url;
    wc->is_placeholder = is_placeholder;
    wc->pinned = pinned;
    wc->cancel_beforeunload = cancel_beforeunload;
    MockWebContents* raw = wc.get();
    tabs.push_back(std::move(wc));
    active_index = static_cast<int>(tabs.size()) - 1;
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
      posted_tasks.push_back([this]() {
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
    SyncVisualsAndSnapshot();
    reentrancy_guard_ = false;
    if (on_tab_inserted_observer) {
      auto cb = on_tab_inserted_observer;
      on_tab_inserted_observer = nullptr;
      cb(*this, raw);
    }
    return raw;
  }

  void CleanupPlaceholderIfRealTabsRemain(MockWebContents* placeholder) {
    if (!placeholder) {
      return;
    }
    if (zan::ShouldCleanupPlaceholderAfterClose(true, RealTabCount())) {
      const int idx = IndexOf(placeholder);
      if (idx >= 0) {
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

  // Mirrors M160 TabStripModel::ExecuteCloseTabs (prepares placeholder OUTSIDE reentrancy_guard_).
  void ExecuteCloseTabs(const std::vector<int>& tab_handles, CloseFlag flag) {
    if (reentrancy_guard_) {
      ++log->reentrancy_violations;
    }
    MockWebContents* placeholder = nullptr;
    {
      int closable = 0;
      bool has_real = false;
      for (int h : tab_handles) {
        if (MockWebContents* wc = ResolveHandle(h)) {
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
        placeholder = AppendWebContents("about:blank", /*is_placeholder=*/true);
      }
    }
    reentrancy_guard_ = true;
    std::vector<MockWebContents*> targets;
    for (int h : tab_handles) {
      if (MockWebContents* wc = ResolveHandle(h); wc && wc != placeholder) {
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

  // Mirrors M160 TabStripModel::CloseTabs (single-tab path prepares placeholder OUTSIDE guard).
  void CloseTabs(std::vector<MockWebContents*> items, CloseFlag flag) {
    if (items.empty()) {
      return;
    }
    MockWebContents* placeholder = nullptr;
    if (!reentrancy_guard_ && !closing_all_) {
      bool has_real = false;
      for (MockWebContents* c : items) {
        if (!c->is_placeholder) {
          has_real = true;
          break;
        }
      }
      zan::EmptyLastTabCloseInput in{
          .shell_enabled = shell_enabled,
          .is_normal_type = is_normal_type,
          .closing_all_tabs_for_window_close = closing_all_,
          .attempting_to_close_browser = attempting_to_close_browser_,
          .closing_whole_strip =
              (static_cast<int>(items.size()) == static_cast<int>(tabs.size())),
          .has_non_placeholder_target = has_real,
      };
      if (zan::ShouldInsertPlaceholderBeforeClose(in)) {
        std::vector<int> handles;
        for (MockWebContents* c : items) {
          handles.push_back(c->id);
        }
        placeholder = AppendWebContents("about:blank", /*is_placeholder=*/true);
        items.clear();
        for (int h : handles) {
          if (MockWebContents* wc = ResolveHandle(h); wc && wc != placeholder) {
            items.push_back(wc);
          }
        }
        if (items.empty()) {
          CleanupPlaceholderIfRealTabsRemain(placeholder);
          return;
        }
      }
    }

    const bool closing_all =
        static_cast<int>(items.size()) == static_cast<int>(tabs.size());
    if (closing_all) {
      ++log->will_close_all_tabs_calls;
    }

    for (MockWebContents* target : items) {
      const int idx = IndexOf(target);
      if (idx < 0) {
        continue;
      }
      if (target->cancel_beforeunload && !closing_all_) {
        log->events.push_back("beforeunload_cancelled:" + target->url);
        continue;
      }
      std::unique_ptr<MockWebContents> removed =
          std::move(tabs[static_cast<size_t>(idx)]);
      tabs.erase(tabs.begin() + idx);
      removed->destroyed = true;
      if (flag == CloseFlag::kCreateHistoricalTab && !removed->is_placeholder) {
        log->tab_restore_stack.push_back(removed->url);
      }
      log->events.push_back(removed->is_placeholder
                                ? "close_placeholder"
                                : "close_real:" + removed->url);
    }

    if (tabs.empty()) {
      active_index = -1;
    } else if (active_index >= static_cast<int>(tabs.size())) {
      active_index = static_cast<int>(tabs.size()) - 1;
    }
    SyncVisualsAndSnapshot();

    // Upstream TabStripEmpty() is 100% untouched: if empty, call window_->Close().
    if (tabs.empty()) {
      TabStripEmpty();
    }

    CleanupPlaceholderIfRealTabsRemain(placeholder);
  }

  // Mirrors M160 BrowserView::OnWindowClosing (browser_view.cc:4505-4519) +
  // UnloadController::OnWindowClosing (unload_controller.cc:213-220):
  // First call on non-empty window hides window, sets attempting_to_close_browser_,
  // calls CloseAllTabs(), and relies on TabStripEmpty() -> CloseWindow() to destroy!
  void RequestWindowClose() {
    ++log->window_close_calls;
    attempting_to_close_browser_ = true;
    if (!tabs.empty()) {
      window_hidden_for_close_ = true;
      CloseAllTabs();
      return;
    }
    window_destroyed_ = true;
    ++log->window_destroyed_calls;
  }

  // Upstream Browser::TabStripEmpty() + UnloadController::TabStripEmpty() — untouched!
  void TabStripEmpty() {
    unload_state_ = UnloadState::kUnloadCompleted;
    log->events.push_back("tab_strip_empty_close_window");
    RequestWindowClose();
  }

  // Simulates in-place navigation (e.g. chrome.tabs.update) on placeholder:
  // ZanEmptyTabMarker::DidStartNavigation clears the placeholder marker immediately.
  void NavigateWebContentsInPlace(MockWebContents* wc, const std::string& url) {
    wc->url = url;
    if (wc->is_placeholder && !url.empty() && url != "about:blank") {
      wc->is_placeholder = false;
      log->events.push_back("clear_placeholder_on_navigation:" + url);
    }
    SyncVisualsAndSnapshot();
  }

  // Mirrors MoveTabsToExistingWindow (detaches without CloseTabs -> TabStripEmpty).
  void MoveLastTabOut() {
    assert(tabs.size() == 1);
    tabs.clear();
    active_index = -1;
    TabStripEmpty();
  }

  void DrainTasks() {
    while (!posted_tasks.empty()) {
      auto batch = std::move(posted_tasks);
      posted_tasks.clear();
      for (auto& fn : batch) {
        fn();
      }
    }
  }

  bool ExecuteShortcut(const std::string& action) {
    MockWebContents* active = ActiveWebContents();
    const auto decision = zan::DecideCommandOnEmptyPlaceholder(
        action, active && active->is_placeholder);
    if (decision == zan::EmptyTabCommandAction::kCloseWindow) {
      log->events.push_back("shortcut_close_window:" + action);
      RequestWindowClose();
      return true;
    }
    if (decision == zan::EmptyTabCommandAction::kSuppress) {
      log->events.push_back("shortcut_suppress:" + action);
      return true;
    }
    if (action == "close_tab" && active_index >= 0) {
      ExecuteCloseTabs({ActiveWebContents()->id}, CloseFlag::kCreateHistoricalTab);
      return true;
    }
    if (action == "restore_tab" && !log->tab_restore_stack.empty()) {
      std::string url = log->tab_restore_stack.back();
      log->tab_restore_stack.pop_back();
      AppendWebContents(url, /*is_placeholder=*/false);
      return true;
    }
    return false;
  }
};

// P1 #2 regression: clicking X on a non-empty window runs M160's two-phase
// BrowserView::OnWindowClosing (hide + CloseAllTabs -> TabStripEmpty -> destroy)
// and MUST destroy the Browser with ZERO hidden zombie window!
void TestNonEmptyWindowCloseDestroysBrowserNoZombie() {
  MockHostLog log;
  MockBrowser win;
  win.log = &log;

  win.AppendWebContents("https://example.com", false);
  win.RequestWindowClose();
  win.DrainTasks();

  assert(win.window_destroyed_);
  assert(log.window_destroyed_calls == 1);
  assert(win.tabs.empty());
  assert(log.reentrancy_violations == 0);

  // Independently verify each window-close guard in ShouldInsertPlaceholderBeforeClose:
  assert(!zan::ShouldInsertPlaceholderBeforeClose(zan::EmptyLastTabCloseInput{
      .shell_enabled = true,
      .is_normal_type = true,
      .closing_all_tabs_for_window_close = true,
      .attempting_to_close_browser = false,
      .closing_whole_strip = true,
      .has_non_placeholder_target = true,
  }));
  assert(!zan::ShouldInsertPlaceholderBeforeClose(zan::EmptyLastTabCloseInput{
      .shell_enabled = true,
      .is_normal_type = true,
      .closing_all_tabs_for_window_close = false,
      .attempting_to_close_browser = true,
      .closing_whole_strip = true,
      .has_non_placeholder_target = true,
  }));
}

void TestLastTabCloseKeepsWindowRestoreAndSecondCmdWCloses() {
  MockHostLog log;
  MockBrowser win;
  win.log = &log;

  win.AppendWebContents("https://example.com/docs", false);
  assert(win.contents_view_visible_);

  // Single-tab close (X / window.close / chrome.tabs.remove).
  win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
  win.DrainTasks();

  assert(!win.window_destroyed_);
  assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);  // Never enters kUnloadCompleted!
  assert(log.window_close_calls == 0);
  assert(log.will_close_all_tabs_calls == 0);  // WillCloseAllTabs recomputed false!
  assert(win.tabs.size() == 1 && win.ActiveWebContents()->is_placeholder);
  assert(!win.contents_view_visible_);
  assert(log.reentrancy_violations == 0);
  assert(log.tab_restore_stack.size() == 1);
  assert(log.tab_restore_stack.back() == "https://example.com/docs");

  // P2 regression: in-place navigation (e.g. chrome.tabs.update) clears marker,
  // restores ContentsWebView visibility, and is NOT pruned when another tab opens.
  win.NavigateWebContentsInPlace(win.ActiveWebContents(), "https://ext-updated.example");
  assert(win.RealTabCount() == 1);
  assert(win.contents_view_visible_);
  win.AppendWebContents("https://second.example", false);
  win.DrainTasks();
  assert(win.tabs.size() == 2);
  win.CloseWebContentsAt(1, CloseFlag::kNone);
  win.CloseWebContentsAt(0, CloseFlag::kNone);
  assert(win.tabs.size() == 1 && win.ActiveWebContents()->is_placeholder);
  assert(win.unload_state_ == MockBrowser::UnloadState::kIdle);

  // Ctrl+Shift+T restores real tab and prunes placeholder with CLOSE_NONE.
  assert(win.ExecuteShortcut("restore_tab"));
  win.DrainTasks();
  assert(win.tabs.size() == 1 && !win.ActiveWebContents()->is_placeholder);
  assert(win.contents_view_visible_);
  assert(log.tab_restore_stack.empty());

  // Close via Cmd+W (ExecuteCloseTabs), then second Cmd+W closes & destroys window.
  assert(win.ExecuteShortcut("close_tab"));
  assert(!win.window_destroyed_);
  assert(win.ActiveWebContents()->is_placeholder);
  assert(win.ExecuteShortcut("close_tab"));
  assert(win.window_destroyed_);
  assert(log.window_destroyed_calls == 1);
  assert(log.reentrancy_violations == 0);
}

// Required replay: beforeunload cancel (single tab AND multi-tab close-all with
// 1 tab cancelled) MUST clean up the pre-inserted placeholder cleanly.
void TestBeforeUnloadCancelSingleAndMultiTabCleansUpPlaceholder() {
  // Single tab beforeunload cancelled:
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://dirty-form.example", false, false,
                          /*cancel_beforeunload=*/true);
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    win.DrainTasks();
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1);
    assert(!win.ActiveWebContents()->is_placeholder);
    assert(win.RealTabCount() == 1);
    assert(win.contents_view_visible_);
    assert(log.reentrancy_violations == 0);
  }

  // Multi-tab close-all (3 tabs selected, 1 cancels beforeunload -> 1 real tab
  // remains -> placeholder MUST be removed with CLOSE_NONE):
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    auto* t1 = win.AppendWebContents("https://a.example", false);
    auto* t2 = win.AppendWebContents("https://dirty.example", false, false,
                                     /*cancel_beforeunload=*/true);
    auto* t3 = win.AppendWebContents("https://c.example", false);
    win.ExecuteCloseTabs({t1->id, t2->id, t3->id}, CloseFlag::kCreateHistoricalTab);
    win.DrainTasks();
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1);
    assert(!win.ActiveWebContents()->is_placeholder);
    assert(win.ActiveWebContents()->url == "https://dirty.example");
    assert(win.contents_view_visible_);
    assert(log.tab_restore_stack.size() == 2);
    assert(log.reentrancy_violations == 0);
  }
}

// Required replay: synchronous observer mutates tabs during placeholder
// OnTabStripModelChanged(kInserted) (closes target OR opens new real tab).
void TestSynchronousObserverMutationDuringPlaceholderInsert() {
  // Case A: observer closes the original target tab during placeholder insert.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    auto* target = win.AppendWebContents("https://target.example", false);
    const int target_id = target->id;
    win.on_tab_inserted_observer = [target_id](MockBrowser& b, MockWebContents* ph) {
      assert(ph->is_placeholder);
      const int idx = b.IndexOf(b.ResolveHandle(target_id));
      if (idx >= 0) {
        b.CloseWebContentsAt(idx, CloseFlag::kNone);
      }
    };
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    win.DrainTasks();
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1 && win.ActiveWebContents()->is_placeholder);
    assert(log.reentrancy_violations == 0);
  }

  // Case B: observer opens a new real tab during placeholder insert -> placeholder cleaned up.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://orig.example", false);
    win.on_tab_inserted_observer = [](MockBrowser& b, MockWebContents* ph) {
      assert(ph->is_placeholder);
      b.AppendWebContents("https://spawned-by-observer.example", false);
    };
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    win.DrainTasks();
    assert(!win.window_destroyed_);
    assert(win.tabs.size() == 1 && !win.ActiveWebContents()->is_placeholder);
    assert(win.ActiveWebContents()->url == "https://spawned-by-observer.example");
    assert(log.reentrancy_violations == 0);
  }
}

// Required replay: Route D hidden Host ContentsWebView must NEVER be un-hidden
// by SyncZanInsetFrameVisuals when a Member Profile is active.
void TestRouteDHiddenHostContentsViewNeverUnhidden() {
  MockHostLog log;
  MockBrowser host;
  host.log = &log;
  host.AppendWebContents("https://host.example", false);
  assert(host.contents_view_visible_);

  // Route D hides Host ContentsWebView while Member Profile is shown:
  host.contents_view_visible_ = false;
  host.SyncVisualsAndSnapshot();
  assert(!host.contents_view_visible_);
  assert(!host.contents_hidden_by_empty_gate_);

  // Even if Host enters empty state and later exits it, Host stays hidden!
  host.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
  assert(!host.contents_view_visible_);
  assert(!host.contents_hidden_by_empty_gate_);
  host.AppendWebContents("https://host2.example", false);
  host.DrainTasks();
  assert(!host.contents_view_visible_);
}

void TestPinnedPopupMoveOutAndCrashRestore() {
  // Pinned tab survives when last unpinned closes; closing pinned enters empty.
  {
    MockHostLog log;
    MockBrowser win;
    win.log = &log;
    win.AppendWebContents("https://pinned.example", false, /*pinned=*/true);
    win.AppendWebContents("https://normal.example", false, /*pinned=*/false);
    win.CloseWebContentsAt(1, CloseFlag::kCreateHistoricalTab);
    assert(win.RealTabCount() == 1 && win.ActiveWebContents()->pinned);
    win.CloseWebContentsAt(0, CloseFlag::kCreateHistoricalTab);
    assert(win.RealTabCount() == 0 && win.ActiveWebContents()->is_placeholder);
  }

  // Popup (Little Arc) closes normally; MoveLastTabOut closes empty source window.
  {
    MockHostLog log;
    MockBrowser popup;
    popup.log = &log;
    popup.is_normal_type = false;
    popup.AppendWebContents("https://popup.example", false);
    popup.CloseWebContentsAt(0, CloseFlag::kNone);
    assert(popup.window_destroyed_);
  }
  {
    MockHostLog log;
    MockBrowser src;
    src.log = &log;
    src.AppendWebContents("https://move.example", false);
    src.MoveLastTabOut();
    assert(src.window_destroyed_);
  }

  // Restart & PR-A (#232) crash recovery policy:
  assert(zan::ShouldRestoreAsEmptyWindow(true, true, false, true, true));
  assert(!zan::ShouldRestoreAsEmptyWindow(true, true, true, true, true));
  assert(!zan::ShouldRestoreAsEmptyWindow(true, false, false, true, true));
  assert(!zan::ShouldRestoreAsEmptyWindow(true, true, false, false, true));
  assert(!zan::ShouldRestoreAsEmptyWindow(true, true, false, true, false));
}

}  // namespace

int main() {
  TestNonEmptyWindowCloseDestroysBrowserNoZombie();
  TestLastTabCloseKeepsWindowRestoreAndSecondCmdWCloses();
  TestBeforeUnloadCancelSingleAndMultiTabCleansUpPlaceholder();
  TestSynchronousObserverMutationDuringPlaceholderInsert();
  TestRouteDHiddenHostContentsViewNeverUnhidden();
  TestPinnedPopupMoveOutAndCrashRestore();
  std::printf("empty_tab_policy_test: PASS (6 contract suites, CloseTabs + OnWindowClosing + beforeunload + observer mutation + Route D visibility)\n");
  return 0;
}
