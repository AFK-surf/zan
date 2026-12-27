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

  // 2. Reset execution policy.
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

  // What the row is called (Arc / Zen semantics):
  // 1. Custom `name` always wins (at home, wandered away, asleep/held back).
  // 2. Live titled page at pin shows live `page_title` (including unread counts
  //    and overriding stale URL-fallback records such as `youtube.com`).
  // 3. Asleep / held-back / waking-before-<title> at pin keeps `pinned_title`.
  // 4. Wandered away shows `page_title`.
  assert(PinnedRowTitle("Mail", "Inbox", "Thread", false, true) == "Mail");
  assert(PinnedRowTitle("Mail", "Inbox", "(3) Inbox", true, true) == "Mail");
  assert(PinnedRowTitle("Mail", "Inbox", "https://mail.test/", true, false) ==
         "Mail");
  assert(PinnedRowTitle("", "Inbox", "(3) Inbox", true, true) == "(3) Inbox");
  assert(PinnedRowTitle("", "youtube.com", "YouTube", true, true) == "YouTube");
  assert(PinnedRowTitle("", "Inbox", "mail.test", true, false) == "Inbox");
  assert(PinnedRowTitle("", "Inbox", "https://mail.test/", true) == "Inbox");
  assert(PinnedRowTitle("", "Inbox", "", true, true) == "Inbox");
  assert(PinnedRowTitle("", "Inbox", "Thread", false, true) == "Thread");
  assert(PinnedRowTitle("", "Inbox", "mail.test/thread", false, false) ==
         "mail.test/thread");
  assert(PinnedRowTitle("", "", "youtube.com", true, false) == "youtube.com");

  // Saved fallback title eligibility (`ResolvePinnedSavedTitle`):
  // rejects asleep, loading, error/non-normal, off-URL, and untitled pages.
  {
    const PinnedSavedTitleInput ok{
        .is_asleep = false,
        .is_loading = false,
        .is_normal_page = true,
        .pinned_url = "https://www.youtube.com/",
        .committed_url = "https://www.youtube.com/",
        .document_title = "  YouTube  ",
    };
    assert(ResolvePinnedSavedTitle(ok) == "YouTube");

    auto asleep = ok;
    asleep.is_asleep = true;
    assert(ResolvePinnedSavedTitle(asleep).empty());

    auto loading = ok;
    loading.is_loading = true;
    assert(ResolvePinnedSavedTitle(loading).empty());

    auto err_page = ok;
    err_page.is_normal_page = false;
    assert(ResolvePinnedSavedTitle(err_page).empty());

    auto away = ok;
    away.committed_url = "https://www.youtube.com/watch?v=1";
    assert(ResolvePinnedSavedTitle(away).empty());

    auto no_doc_title = ok;
    no_doc_title.document_title = "";
    assert(ResolvePinnedSavedTitle(no_doc_title).empty());

    auto blank_title = ok;
    blank_title.document_title = " \t\r\n ";
    assert(ResolvePinnedSavedTitle(blank_title).empty());
  }

  // Multi-window convergence, in-flight dedup, failure retry & legacy repair:
  {
    // Empty candidate, already matching stored record, or identical write in flight -> no write.
    assert(!ShouldWritePinnedSavedTitle("", "", "", ""));
    assert(!ShouldWritePinnedSavedTitle("", "", "YouTube", ""));
    assert(!ShouldWritePinnedSavedTitle("", "", "YouTube", "YouTube"));
    assert(!ShouldWritePinnedSavedTitle("Old", "", "YouTube", "YouTube"));
    assert(!ShouldWritePinnedSavedTitle("", "YouTube", "youtube.com", "YouTube"));

    // Missing stored title or stale legacy URL fallback (`youtube.com`) -> write.
    assert(ShouldWritePinnedSavedTitle("", "", "", "YouTube"));
    assert(ShouldWritePinnedSavedTitle("YouTube", "", "", "YouTube"));
    assert(ShouldWritePinnedSavedTitle("", "", "youtube.com", "YouTube"));
    assert(ShouldWritePinnedSavedTitle("", "", "x.com/home", "Home / X"));

    // Write failure recovery: once pending clears on `!ok`, `last_synced_title`
    // was never advanced, so a subsequent event retries healing `youtube.com`.
    assert(ShouldWritePinnedSavedTitle("", "", "youtube.com", "YouTube"));

    // Window's own title changed -> write (even if an older title is in flight).
    assert(ShouldWritePinnedSavedTitle("YouTube", "", "YouTube", "(1) YouTube"));
    assert(ShouldWritePinnedSavedTitle("YouTube", "(1) YouTube", "YouTube",
                                       "(2) YouTube"));
    assert(ShouldWritePinnedSavedTitle("Sign in", "", "Sign in", "Dashboard"));

    // Two-window convergence: W2 already confirmed "YouTube", W1 updates store to
    // "(1) YouTube". On W2's SharedStore re-sync, W2's candidate equals its own
    // last_synced_title -> W2 must NOT write back (zero ping-pong).
    assert(!ShouldWritePinnedSavedTitle("YouTube", "", "(1) YouTube", "YouTube"));
  }

  // Atomic SharedStore merge guard (`ShouldApplyPinnedTitlePatch`) and
  // `PinWriteTracker` state machine (keyed by stable `pin_id`):
  {
    assert(ShouldApplyPinnedTitlePatch("", "https://b.test/"));  // explicit Replace
    assert(ShouldApplyPinnedTitlePatch("https://a.test/", "https://a.test/"));
    assert(!ShouldApplyPinnedTitlePatch("https://a.test/", "https://b.test/"));
    assert(!ShouldApplyPinnedTitlePatch("https://a.test/", ""));

    // Replace while target page B is still loading ("Loading...") clears old
    // page A's title rather than persisting a transient loading title.
    assert(ResolvePinnedSavedTitle({
               .is_asleep = false,
               .is_loading = true,
               .is_normal_page = true,
               .pinned_url = "https://b.test/",
               .committed_url = "https://b.test/",
               .document_title = "Loading...",
           })
               .empty());

    // 1. Initial `insert` failure recovery (both titled and untitled):
    //    must signal cached phantom removal and clear `creating`/`pending`
    //    without triggering a tight retry loop on broken disk.
    {
      PinWriteTracker t;
      t.BeginCreate(/*gen=*/1, "");
      assert(t.creating && t.pending_title.empty());
      const PinCreateFinish fail_untitled =
          t.FinishCreate(/*gen=*/1, /*ok=*/false, /*inserted=*/false, "", false);
      assert(fail_untitled.remove_cached_pin && !fail_untitled.schedule_resync &&
             !t.creating && t.pending_title.empty());

      t.BeginCreate(/*gen=*/2, "YouTube");
      t.resync_after_create = true;
      const PinCreateFinish fail_titled = t.FinishCreate(
          /*gen=*/2, /*ok=*/false, /*inserted=*/false, "YouTube", false);
      assert(fail_titled.remove_cached_pin && !fail_titled.schedule_resync &&
             !t.creating && t.pending_title.empty() &&
             t.confirmed_title.empty());
      // Next real event retries cleanly.
      assert(ShouldWritePinnedSavedTitle(t.confirmed_title, t.pending_title, "",
                                         "YouTube"));

      // Successful insert after disk recovery with mid-flight resync request.
      t.BeginCreate(/*gen=*/3, "");
      t.resync_after_create = true;
      const PinCreateFinish ok_ins =
          t.FinishCreate(/*gen=*/3, /*ok=*/true, /*inserted=*/true, "", false);
      assert(!ok_ins.remove_cached_pin && !ok_ins.reconcile_existing &&
             ok_ins.schedule_resync && !t.creating);
    }

    // 2. Concurrent cross-window create collision (`insert` skipped on disk):
    //    reconciles local cache to disk's existing record and resyncs.
    {
      PinWriteTracker t;
      t.BeginCreate(/*gen=*/10, "A1");
      const PinCreateFinish skipped = t.FinishCreate(
          /*gen=*/10, /*ok=*/true, /*inserted=*/false, "A1",
          /*existing_matches_initial=*/false);
      assert(!skipped.remove_cached_pin && skipped.reconcile_existing &&
             skipped.schedule_resync && !t.creating &&
             t.confirmed_title.empty() && t.pending_title.empty());

      // When existing disk record already has identical url & title, confirm it.
      t.BeginCreate(/*gen=*/11, "A1");
      const PinCreateFinish skipped_same = t.FinishCreate(
          /*gen=*/11, /*ok=*/true, /*inserted=*/false, "A1",
          /*existing_matches_initial=*/true);
      assert(skipped_same.reconcile_existing && skipped_same.schedule_resync &&
             t.confirmed_title == "A1" && t.pending_title.empty());
    }

    // 3. Sequential overlapping auto-title writes (B then C) — all 4 outcomes:
    //    `cached_pins_` is only updated when `adopt_title_in_cache` is true, so
    //    consecutive failures never roll back to unconfirmed title B.
    {
      // 3a. B fails, C fails -> confirmed stays empty, B retries cleanly.
      PinWriteTracker t;
      t.BeginTitleWrite(/*gen=*/1, "B");
      t.BeginTitleWrite(/*gen=*/2, "C");
      const auto r1 = t.FinishTitleWrite(1, false, false, true, "B");
      assert(!r1.adopt_title_in_cache && !r1.reconcile_from_disk &&
             t.pending_title == "C" && t.confirmed_title.empty());
      const auto r2 = t.FinishTitleWrite(2, false, false, true, "C");
      assert(!r2.adopt_title_in_cache && !r2.reconcile_from_disk &&
             t.pending_title.empty() && t.confirmed_title.empty());
      assert(ShouldWritePinnedSavedTitle(t.confirmed_title, t.pending_title,
                                         "youtube.com", "B"));

      // 3b. B succeeds, C fails -> cache adopts B, confirmed becomes B, C retries.
      t.BeginTitleWrite(/*gen=*/3, "B");
      t.BeginTitleWrite(/*gen=*/4, "C");
      const auto r3 = t.FinishTitleWrite(3, true, true, true, "B");
      assert(r3.adopt_title_in_cache && t.confirmed_title == "B" &&
             t.pending_title == "C");
      const auto r4 = t.FinishTitleWrite(4, false, false, true, "C");
      assert(!r4.adopt_title_in_cache && t.confirmed_title == "B" &&
             t.pending_title.empty());
      assert(ShouldWritePinnedSavedTitle(t.confirmed_title, t.pending_title,
                                         "B", "C"));

      // 3c. B fails, C succeeds -> cache adopts C, confirmed becomes C.
      t.BeginTitleWrite(/*gen=*/5, "B");
      t.BeginTitleWrite(/*gen=*/6, "C");
      const auto r5 = t.FinishTitleWrite(5, false, false, true, "B");
      assert(!r5.adopt_title_in_cache && t.pending_title == "C");
      const auto r6 = t.FinishTitleWrite(6, true, true, true, "C");
      assert(r6.adopt_title_in_cache && t.confirmed_title == "C" &&
             t.pending_title.empty());
    }

    // 4. Replace races:
    //    4a. Pre-Replace auto-title (gen < reset_gen) is ignored even if the
    //        user replaced A -> X -> A before its callback arrived.
    //    4b. Cross-window Replace causes disk to drop stale title (`!title_landed`):
    //        signals `reconcile_from_disk` and clears pending.
    {
      PinWriteTracker t;
      t.BeginTitleWrite(/*gen=*/1, "A2");
      t.BeginReplace(/*gen=*/2, "B1");
      const auto stale = t.FinishTitleWrite(1, true, true, true, "A2");
      assert(!stale.adopt_title_in_cache && !stale.reconcile_from_disk &&
             t.pending_title == "B1" && t.confirmed_title.empty());
      t.FinishReplace(/*gen=*/2, /*ok=*/true, "B1");
      assert(t.confirmed_title == "B1" && t.pending_title.empty());

      PinWriteTracker peer;
      peer.BeginTitleWrite(/*gen=*/5, "A2");
      const auto dropped = peer.FinishTitleWrite(
          /*gen=*/5, /*ok=*/true, /*title_landed=*/false,
          /*same_url_now=*/true, "A2");
      assert(!dropped.adopt_title_in_cache && dropped.reconcile_from_disk &&
             peer.pending_title.empty() && peer.confirmed_title.empty());
    }
  }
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
