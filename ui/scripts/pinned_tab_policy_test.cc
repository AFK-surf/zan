#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"

int main() {
  using namespace zan;

  // 1. URL normalization and initial pinned URL capture (strict http/https only).
  assert(NormalizePinnedTabUrl("").empty());
  assert(NormalizePinnedTabUrl("   ").empty());
  assert(NormalizePinnedTabUrl("about:blank").empty());
  assert(NormalizePinnedTabUrl("chrome://newtab").empty());
  assert(NormalizePinnedTabUrl("chrome://newtab/").empty());
  assert(NormalizePinnedTabUrl("chrome://crash").empty());
  assert(NormalizePinnedTabUrl("javascript:alert(1)").empty());
  assert(NormalizePinnedTabUrl("JAVASCRIPT:alert(1)").empty());
  assert(NormalizePinnedTabUrl("data:text/html,<h1>x</h1>").empty());
  assert(NormalizePinnedTabUrl("file:///etc/passwd").empty());
  assert(NormalizePinnedTabUrl("http://").empty());
  assert(NormalizePinnedTabUrl("https://").empty());
  assert(NormalizePinnedTabUrl("  https://docs.example.com/a  ") ==
         "https://docs.example.com/a");
  assert(NormalizePinnedTabUrl("HTTP://example.com/path") ==
         "HTTP://example.com/path");
  assert(NormalizePinnedTabUrl("HTTPS://example.com/path") ==
         "HTTPS://example.com/path");
  assert(NormalizePinnedTabUrl(std::string(kMaxPinnedTabUrlBytes + 1, 'a'))
             .empty());

  assert(ResolvePinnedUrlOnPin("", "https://mail.example.com/inbox") ==
         "https://mail.example.com/inbox");
  assert(ResolvePinnedUrlOnPin("https://mail.example.com/inbox",
                               "https://mail.example.com/thread/42") ==
         "https://mail.example.com/inbox");
  assert(ResolvePinnedUrlOnPin("about:blank",
                               "https://mail.example.com/inbox") ==
         "https://mail.example.com/inbox");
  assert(ResolvePinnedUrlOnPin("", "chrome://newtab/").empty());

  // 2. Reset visibility and execution policy.
  assert(!ShouldShowResetPinnedTabAction(false, "https://a.test/",
                                         "https://a.test/sub"));
  assert(!ShouldShowResetPinnedTabAction(true, "", "https://a.test/sub"));
  assert(!ShouldShowResetPinnedTabAction(true, "https://a.test/",
                                         "https://a.test/"));
  assert(ShouldShowResetPinnedTabAction(true, "https://a.test/",
                                        "https://a.test/sub"));

  assert(!ShouldExecuteResetPinnedTab(false, "https://a.test/",
                                      "https://a.test/sub", false));
  assert(!ShouldExecuteResetPinnedTab(true, "", "https://a.test/sub", true));
  assert(!ShouldExecuteResetPinnedTab(true, "https://a.test/",
                                      "https://a.test/", false));
  assert(ShouldExecuteResetPinnedTab(true, "https://a.test/",
                                     "https://a.test/", true));
  assert(ShouldExecuteResetPinnedTab(true, "https://a.test/",
                                     "https://a.test/sub", false));

  // 3. Close decision matrix.
  assert(DecidePinnedTabClose(false, false, PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kCloseTab);
  assert(DecidePinnedTabClose(false, true, PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kCloseTab);
  assert(DecidePinnedTabClose(true, false, PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kUnloadAndSwitch);
  assert(DecidePinnedTabClose(true, true, PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kSwitchOrNoop);
  for (bool active : {false, true}) {
    for (bool away : {false, true}) {
      for (bool discarded : {false, true}) {
        const auto row = PinnedCloseTrigger::kSidebarRowClose;
        assert(DecidePinnedTabClose(true, discarded, row, active, away) ==
               (!discarded && (active || away)
                    ? PinnedTabCloseAction::kUnloadAndSwitch
                    : PinnedTabCloseAction::kCloseTab));
        assert(DecidePinnedTabClose(false, discarded, row, active, away) ==
               PinnedTabCloseAction::kCloseTab);
        assert(DecidePinnedTabClose(true, discarded,
                                    PinnedCloseTrigger::kShortcut, active, away) ==
               (discarded ? PinnedTabCloseAction::kSwitchOrNoop
                          : PinnedTabCloseAction::kUnloadAndSwitch));
      }
    }
  }
  assert(DecidePinnedTabClose(true, false,
                              PinnedCloseTrigger::kContextMenuClose) ==
         PinnedTabCloseAction::kCloseTab);
  assert(DecidePinnedTabClose(true, true,
                              PinnedCloseTrigger::kContextMenuClose) ==
         PinnedTabCloseAction::kCloseTab);
  assert(DecidePinnedTabClose(true, false, PinnedCloseTrigger::kBatchClose) ==
         PinnedTabCloseAction::kCloseTab);

  assert(ResetOnPinnedWake(PinnedCloseTrigger::kSidebarRowClose, false, true));
  assert(ResetOnPinnedWake(PinnedCloseTrigger::kShortcut, false, true));
  assert(!ResetOnPinnedWake(PinnedCloseTrigger::kShortcut, true, true));
  assert(!ResetOnPinnedWake(PinnedCloseTrigger::kShortcut, false, false));
  assert(!ResetOnPinnedWake(PinnedCloseTrigger::kBatchClose, false, true));

  // A pin's Space, held by a window's tab and by the Profile's record.
  {
    const auto merged = [](bool synced, std::string_view base,
                           std::string_view tab, std::string_view record) {
      const PinPlaceMerge m = MergePinPlace(synced, base, tab, record);
      return std::string(m.value) + (m.write ? "!" : "");
    };
    assert(merged(false, "", "a", "b") == "b");   // first seen: the record's
    assert(merged(true, "a", "a", "a") == "a");
    assert(merged(true, "a", "b", "a") == "b!");  // moved here: written
    assert(merged(true, "a", "a", "b") == "b");   // moved elsewhere: followed
    assert(merged(true, "a", "b", "b") == "b");
    assert(merged(true, "a", "", "a") == "!");    // out of its folder
  }

  // What the row is called: its name, the pin at home, the page away from it.
  assert(PinnedRowTitle("Mail", "Inbox", "Thread", false) == "Mail");
  assert(PinnedRowTitle("Mail", "Inbox", "Inbox", true) == "Mail");
  assert(PinnedRowTitle("", "Inbox", "(3) Inbox", true) == "Inbox");
  assert(PinnedRowTitle("", "Inbox", "Thread", false) == "Thread");
  assert(PinnedRowTitle("", "", "Loading", true) == "Loading");
  assert(!ResetOnPinnedWake(PinnedCloseTrigger::kSidebarRowClose, true, true));
  assert(!ResetOnPinnedWake(PinnedCloseTrigger::kSidebarRowClose, false, false));

  {
    const std::string child = "https://docs.example/thread";
    std::string from = child;
    assert(ConsumePinnedWakeReset(from, child));
    assert(from.empty());
    assert(!ConsumePinnedWakeReset(from, child));

    from = child;
    assert(!ConsumePinnedWakeReset(from, "https://docs.example/new"));
    assert(from.empty());
    assert(!ConsumePinnedWakeReset(from, child));

    from = child;
    assert(!ConsumePinnedWakeReset(from, ""));
    assert(from.empty());
  }

  // 4. Focus target selection after unloading a pinned tab.
  {
    const std::vector<PinnedUnloadCandidate> tabs = {
        {0, false, false, true, true, false},   // target pinned tab
        {1, false, false, true, true, false},   // other live pinned tab
        {2, false, false, true, false, true},   // discarded unpinned tab
        {3, false, false, true, false, false},  // live unpinned tab
    };
    // Prefers live unpinned tab over live pinned tab, skipping discarded.
    assert(SelectNextTabAfterPinnedUnload(tabs, 0) == 3);
  }
  {
    const std::vector<PinnedUnloadCandidate> tabs = {
        {0, false, false, true, true, false},   // target pinned tab
        {1, false, false, true, true, false},   // other live pinned tab
        {2, false, false, false, false, false}, // live unpinned in OTHER space
        {3, true, false, true, false, false},   // empty placeholder
    };
    // Falls back to live pinned tab in active space; ignores other space & placeholder.
    assert(SelectNextTabAfterPinnedUnload(tabs, 0) == 1);
  }
  {
    const std::vector<PinnedUnloadCandidate> tabs = {
        {0, false, false, true, true, false}, // target pinned tab
        {1, false, false, true, true, true},  // discarded pinned tab
        {2, false, true, true, false, false}, // being destroyed
    };
    // No live non-discarded tab available -> returns -1.
    assert(SelectNextTabAfterPinnedUnload(tabs, 0) == -1);
    assert(ShouldInsertEmptyPlaceholderForUnload(-1, true, true, true));
    assert(!ShouldInsertEmptyPlaceholderForUnload(-1, false, true, true));
    assert(!ShouldInsertEmptyPlaceholderForUnload(1, true, true, true));
    assert(!ShouldInsertEmptyPlaceholderForUnload(-1, true, false, true));
    assert(!ShouldInsertEmptyPlaceholderForUnload(-1, true, true, false));
  }

  {
    const std::vector<PinnedUnloadCandidate> tabs = {
        {0, false, false, true, true, false, false},  // target pinned tab
        {1, false, false, true, false, false, true},  // same-split partner (must skip!)
        {2, false, false, true, true, false, false},  // other live pinned tab
    };
    // Excludes same-split partner so unloading target won't keep target visible.
    assert(SelectNextTabAfterPinnedUnload(tabs, 0) == 2);
  }
  {
    const std::vector<PinnedUnloadCandidate> tabs = {
        {0, false, false, true, true, false, false},  // target pinned tab
        {1, false, false, true, false, false, true},  // only other tab is same-split partner
    };
    // Must fall back to -1 (empty placeholder) rather than focusing same-split partner.
    assert(SelectNextTabAfterPinnedUnload(tabs, 0) == -1);
  }
  {
    // Arc Case 5a/5b/9a: unloading active pinned tab prefers the 1-step previous
    // live tab (even if non-adjacent or pinned), while skipping discarded/split/other-space.
    const std::vector<PinnedUnloadCandidate> tabs = {
        {0, false, false, true, true, false, false},   // P1 (target)
        {1, false, false, true, true, true, false},    // P2 (discarded)
        {2, false, false, true, false, false, false},  // T1 (live unpinned)
        {3, false, false, true, false, false, false},  // T2 (previous live unpinned)
        {4, false, false, false, false, false, false}, // T3 (other space)
    };
    assert(SelectNextTabAfterPinnedUnload(tabs, 0, 3) == 3);
    assert(SelectNextTabAfterPinnedUnload(tabs, 0, 1) == 2);  // discarded -> fallback
    assert(SelectNextTabAfterPinnedUnload(tabs, 0, 4) == 2);  // other space -> fallback
    assert(SelectNextTabAfterPinnedUnload(tabs, 0, 0) == 2);  // self -> fallback
  }
  {
    // Collapsed or outside-focused-group tabs must be skipped both as
    // preferred_index and during fallback selection.
    const std::vector<PinnedUnloadCandidate> tabs = {
        {0, false, false, true, true, false, false, false, false},  // P1 (target)
        {1, false, false, true, false, false, false, true, false},  // collapsed T1
        {2, false, false, true, false, false, false, false, true},  // unfocused T2
        {3, false, false, true, false, false, false, false, false}, // live visible T3
    };
    assert(SelectNextTabAfterPinnedUnload(tabs, 0, 1) == 3);
    assert(SelectNextTabAfterPinnedUnload(tabs, 0, 2) == 3);
    assert(SelectNextTabAfterPinnedUnload(tabs, 0) == 3);

    const std::vector<PinnedUnloadCandidate> only_hidden = {
        {0, false, false, true, true, false, false, false, false},
        {1, false, false, true, false, false, false, true, false},
        {2, false, false, true, false, false, false, false, true},
    };
    assert(SelectNextTabAfterPinnedUnload(only_hidden, 0, 1) == -1);
    assert(SelectNextTabAfterPinnedUnload(only_hidden, 0, 2) == -1);
  }

  std::printf("PINNED_TAB_POLICY_TEST_OK\n");
  return 0;
}
