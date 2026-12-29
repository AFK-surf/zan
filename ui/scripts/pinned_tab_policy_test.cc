#include <cassert>
#include <cstdio>
#include <map>
#include <set>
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

  // 5. Tuple-atomic (spaceId, folderId) merge (`MergePinLocation`).
  {
    auto m1 = MergePinLocation(true, "S", "F", "T", "", "S", "F");
    assert(m1.space_id == "T" && m1.folder_id.empty() && m1.write_space &&
           m1.write_folder);
    auto m2 = MergePinLocation(true, "S", "F", "S", "F2", "T", "");
    assert(m2.space_id == "S" && m2.folder_id == "F2" && m2.write_space &&
           m2.write_folder);
    auto m3 = MergePinLocation(true, "S", "F", "S", "F", "T", "");
    assert(m3.space_id == "T" && m3.folder_id.empty() && !m3.write_space &&
           !m3.write_folder);
    auto m4 = MergePinLocation(false, "", "", "S", "F", "T", "F2");
    assert(m4.space_id == "T" && m4.folder_id == "F2" && !m4.write_space &&
           !m4.write_folder);
  }

  // 6. Profile-level PinTxnState: strict single-flight create + independent
  //    waiters + FakeGuardedPinStore FIFO simulation + reject_reason distinction.
  {
    struct FakeGuardedPinStore {
      std::set<std::string> live;
      std::set<std::string> tombstoned;
      std::pair<bool, PinCreateRejectReason> Insert(const std::string& id) {
        if (live.contains(id)) return {false, PinCreateRejectReason::kNone};
        if (tombstoned.contains(id))
          return {false, PinCreateRejectReason::kTombstoned};
        live.insert(id);
        return {true, PinCreateRejectReason::kNone};
      }
      bool Remove(const std::string& id, bool fail = false) {
        if (fail) return false;
        live.erase(id);
        tombstoned.insert(id);
        return true;
      }
    };

    // 6a-1. FakeGuardedPinStore: gen=10 (bind=1) cancelled -> B (bind=2) queued
    //       -> gen=10 inserts K, deferred remove tombstones K -> B wakes, tries
    //       K, gets kTombstoned -> mint_fresh_id -> inserts K' -> live={K'},
    //       tombstoned={K}.
    {
      FakeGuardedPinStore store;
      PinTxnState txn_k, txn_k2;
      assert(txn_k.BeginCreate(/*gen=*/10, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      assert(!txn_k.BeginCreate(/*gen=*/11, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      assert(txn_k.queued_waiter_bind_gens.contains(2));
      // Only CancelBinding(1) — MUST NOT clear waiter bind=2!
      assert(txn_k.CancelBinding(1));
      assert(txn_k.queued_waiter_bind_gens.contains(2));
      // Stale gen=9 ignored.
      const auto stale = txn_k.DecideCreateFinish(
          {.gen = 9, .ok = true, .inserted = true, .initial_title = "Doc"});
      assert(!stale.send_deferred_remove && txn_k.IsBusy());
      // gen=10 lands on disk (even if Window A destroyed) -> deferred remove.
      const auto [ins10, rej10] = store.Insert("K");
      const auto fin10 = txn_k.DecideCreateFinish({
          .gen = 10,
          .ok = true,
          .inserted = ins10,
          .initial_title = "Doc",
          .reject_reason = rej10,
      });
      assert(fin10.send_deferred_remove && fin10.remove_cached_pin &&
             !fin10.schedule_resync && txn_k.deferred_remove_in_flight);
      assert(!txn_k.BeginCreate(/*gen=*/11, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      // Deferred remove succeeds -> K becomes tombstoned; wakes waiter B once.
      assert(store.Remove("K"));
      assert(txn_k.OnDeferredRemoveFinished());
      assert(!txn_k.IsBusy() && txn_k.queued_waiter_bind_gens.empty());
      // B tries K -> store returns kTombstoned -> policy emits mint_fresh_id.
      assert(txn_k.BeginCreate(/*gen=*/11, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      const auto [ins11, rej11] = store.Insert("K");
      const auto fin11 = txn_k.DecideCreateFinish({
          .gen = 11,
          .ok = true,
          .inserted = ins11,
          .initial_title = "Doc",
          .reject_reason = rej11,
          .has_user_intent = true,
          .current_bind_gen = 2,
          .current_loc_edit_gen = 1,
          .current_location_valid = true,
      });
      assert(fin11.mint_fresh_id && fin11.schedule_resync &&
             !fin11.retry_with_new_location);
      // B mints fresh key K' -> inserts cleanly.
      assert(txn_k2.BeginCreate(/*gen=*/12, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      const auto [ins12, rej12] = store.Insert("K'");
      const auto fin12 = txn_k2.DecideCreateFinish({
          .gen = 12,
          .ok = true,
          .inserted = ins12,
          .initial_title = "Doc",
          .reject_reason = rej12,
      });
      assert(!fin12.send_deferred_remove && !fin12.schedule_resync);
      assert(store.live.size() == 1 && store.live.contains("K'") &&
             store.tombstoned.contains("K"));
    }

    // 6a-2. CancelBinding(1) + CancelBinding(2) -> both cancelled -> deferred
    //       remove succeeds, OnDeferredRemoveFinished()==false -> live=0.
    {
      FakeGuardedPinStore store;
      PinTxnState txn;
      assert(txn.BeginCreate(/*gen=*/20, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      assert(!txn.BeginCreate(/*gen=*/21, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      assert(txn.CancelBinding(1));
      assert(!txn.CancelBinding(2) && txn.queued_waiter_bind_gens.empty());
      const auto [ins20, rej20] = store.Insert("K");
      const auto fin20 = txn.DecideCreateFinish({
          .gen = 20,
          .ok = true,
          .inserted = ins20,
          .initial_title = "Doc",
          .reject_reason = rej20,
      });
      assert(fin20.send_deferred_remove && store.Remove("K"));
      assert(!txn.OnDeferredRemoveFinished());
      assert(!txn.IsBusy() && store.live.empty() && store.tombstoned.contains("K"));
    }

    // 6a-3. Cancelled gen=10 inserts K, deferred remove FAILS (K stays live) ->
    //       rescan on K sees inserted=false, kNone -> NO second remove, live={K}.
    {
      FakeGuardedPinStore store;
      PinTxnState txn;
      assert(txn.BeginCreate(/*gen=*/30, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      assert(txn.CancelBinding(1));
      const auto [ins30, rej30] = store.Insert("K");
      const auto fin30 = txn.DecideCreateFinish({
          .gen = 30,
          .ok = true,
          .inserted = ins30,
          .initial_title = "Doc",
          .reject_reason = rej30,
      });
      assert(fin30.send_deferred_remove);
      assert(!store.Remove("K", /*fail=*/true));
      assert(!txn.OnDeferredRemoveFinished());
      assert(txn.BeginCreate(/*gen=*/31, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      const auto [ins31, rej31] = store.Insert("K");
      const auto fin31 = txn.DecideCreateFinish({
          .gen = 31,
          .ok = true,
          .inserted = ins31,
          .initial_title = "Doc",
          .reject_reason = rej31,
      });
      assert(!fin31.send_deferred_remove && fin31.reconcile_existing &&
             store.live.size() == 1 && store.live.contains("K"));
    }

    // 6a-4. Peer window inserts K first -> cancelled gen=10 sees inserted=false,
    //       kNone -> MUST NOT send deferred remove, live={K}.
    {
      FakeGuardedPinStore store;
      assert(store.Insert("K").first);
      PinTxnState txn;
      assert(txn.BeginCreate(/*gen=*/40, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      assert(txn.CancelBinding(1));
      const auto [ins40, rej40] = store.Insert("K");
      const auto fin40 = txn.DecideCreateFinish({
          .gen = 40,
          .ok = true,
          .inserted = ins40,
          .initial_title = "Doc",
          .existing_matches_initial = true,
          .reject_reason = rej40,
      });
      assert(!fin40.send_deferred_remove && !fin40.remove_cached_pin &&
             !txn.IsBusy() && store.live.size() == 1 && store.live.contains("K"));
    }

    // 6b. Independent waiter wakeup (`wake_waiters`) separated from initiator
    //     `schedule_resync`, so persistent write failures terminate A->B->C.
    {
      // 6b-1: gen=10 (bind=1, uncancelled) + waiter bind=2 -> !ok -> wakes B
      //       via wake_waiters=true without rescheduling A (schedule_resync=false).
      PinTxnState t1;
      assert(t1.BeginCreate(/*gen=*/10, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      assert(!t1.BeginCreate(/*gen=*/11, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      const auto f1 = t1.DecideCreateFinish(
          {.gen = 10, .ok = false, .inserted = false, .initial_title = "Doc"});
      assert(f1.remove_cached_pin && !f1.schedule_resync && f1.wake_waiters &&
             t1.queued_waiter_bind_gens.empty());

      // 6b-2: gen=10 (bind=1, uncancelled) + waiter bind=2 -> kInvalidLocation
      //       (A did not move) -> wakes B via wake_waiters=true, schedule_resync=false.
      PinTxnState t2;
      assert(t2.BeginCreate(/*gen=*/10, /*bind_gen=*/1, /*loc_edit_gen=*/5));
      assert(!t2.BeginCreate(/*gen=*/11, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      const auto f2 = t2.DecideCreateFinish({
          .gen = 10,
          .ok = true,
          .inserted = false,
          .initial_title = "Doc",
          .reject_reason = PinCreateRejectReason::kInvalidLocation,
          .current_bind_gen = 1,
          .current_loc_edit_gen = 5,
          .current_location_valid = true,
      });
      assert(f2.remove_cached_pin && !f2.retry_with_new_location &&
             !f2.schedule_resync && f2.wake_waiters &&
             t2.queued_waiter_bind_gens.empty());

      // 6b-3: gen=10 (bind=1) with NO waiter -> !ok -> both false.
      PinTxnState t3;
      assert(t3.BeginCreate(/*gen=*/10, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      const auto f3 = t3.DecideCreateFinish(
          {.gen = 10, .ok = false, .inserted = false, .initial_title = "Doc"});
      assert(f3.remove_cached_pin && !f3.schedule_resync && !f3.wake_waiters);

      // 6b-4: 3-window persistent failure (A, B, C) with B closing mid-flight:
      //       A fails -> wakes C (B closed) -> C fails -> queue empty & stops.
      PinTxnState t4;
      assert(t4.BeginCreate(/*gen=*/20, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      assert(!t4.BeginCreate(/*gen=*/21, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      assert(!t4.BeginCreate(/*gen=*/22, /*bind_gen=*/3, /*loc_edit_gen=*/1));
      assert(!t4.CancelBinding(/*bind_gen=*/2));  // B closes while waiting.
      assert(t4.queued_waiter_bind_gens == std::set<uint64_t>{3});
      const auto fa = t4.DecideCreateFinish(
          {.gen = 20, .ok = false, .inserted = false, .initial_title = "Doc"});
      assert(fa.remove_cached_pin && !fa.schedule_resync && fa.wake_waiters &&
             t4.queued_waiter_bind_gens.empty());
      assert(t4.BeginCreate(/*gen=*/23, /*bind_gen=*/3, /*loc_edit_gen=*/1));
      const auto fc = t4.DecideCreateFinish(
          {.gen = 23, .ok = false, .inserted = false, .initial_title = "Doc"});
      assert(fc.remove_cached_pin && !fc.schedule_resync && !fc.wake_waiters &&
             !t4.IsBusy() && t4.queued_waiter_bind_gens.empty());

      // 6b-5: 3-window persistent failure with A, B, C all alive:
      //       A fails -> B tries & C re-queues -> B fails -> C tries -> C fails & stops.
      PinTxnState t5;
      assert(t5.BeginCreate(/*gen=*/30, /*bind_gen=*/1, /*loc_edit_gen=*/1));
      assert(!t5.BeginCreate(/*gen=*/31, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      assert(!t5.BeginCreate(/*gen=*/32, /*bind_gen=*/3, /*loc_edit_gen=*/1));
      const auto f5a = t5.DecideCreateFinish(
          {.gen = 30, .ok = false, .inserted = false, .initial_title = "Doc"});
      assert(f5a.remove_cached_pin && !f5a.schedule_resync && f5a.wake_waiters &&
             t5.queued_waiter_bind_gens.empty());
      assert(t5.BeginCreate(/*gen=*/33, /*bind_gen=*/2, /*loc_edit_gen=*/1));
      assert(!t5.BeginCreate(/*gen=*/34, /*bind_gen=*/3, /*loc_edit_gen=*/1));
      const auto f5b = t5.DecideCreateFinish(
          {.gen = 33, .ok = false, .inserted = false, .initial_title = "Doc"});
      assert(f5b.remove_cached_pin && !f5b.schedule_resync && f5b.wake_waiters &&
             t5.queued_waiter_bind_gens.empty());
      assert(t5.BeginCreate(/*gen=*/35, /*bind_gen=*/3, /*loc_edit_gen=*/1));
      const auto f5c = t5.DecideCreateFinish(
          {.gen = 35, .ok = false, .inserted = false, .initial_title = "Doc"});
      assert(f5c.remove_cached_pin && !f5c.schedule_resync && !f5c.wake_waiters &&
             !t5.IsBusy() && t5.queued_waiter_bind_gens.empty());

      // 6b-6: DecideAutoTitleAttempt suppresses retries at the same or older
      //       store_ver and allows writing once the title changes or ver advances.
      assert(!DecideAutoTitleAttempt({
          .stored_title = "Old",
          .candidate_title = "New",
          .last_failed_title = "New",
          .last_failed_store_ver = 7,
          .current_store_ver = 7,
          .from_new_page_event = false,
      }));
      assert(!DecideAutoTitleAttempt({
          .stored_title = "Old",
          .candidate_title = "New",
          .last_failed_title = "New",
          .last_failed_store_ver = 8,
          .current_store_ver = 7,
          .from_new_page_event = false,
      }));
      assert(DecideAutoTitleAttempt({
          .stored_title = "Old",
          .candidate_title = "Newer",
          .last_failed_title = "New",
          .last_failed_store_ver = 7,
          .current_store_ver = 7,
          .from_new_page_event = false,
      }));
      assert(DecideAutoTitleAttempt({
          .stored_title = "Old",
          .candidate_title = "New",
          .last_failed_title = "New",
          .last_failed_store_ver = 7,
          .current_store_ver = 8,
          .from_new_page_event = false,
      }));
    }

    // 6c. Distinguish reject_reason: kInvalidLocation (F1->F2 move) retries F2,
    //     while kTombstoned NEVER retries same ID (mints fresh only on user
    //     intent AND valid current location).
    PinTxnState txn;
    assert(txn.BeginCreate(/*gen=*/13, /*bind_gen=*/3, /*loc_edit_gen=*/5));
    const auto moved_f2 = txn.DecideCreateFinish({
        .gen = 13,
        .ok = true,
        .inserted = false,
        .initial_title = "Doc",
        .reject_reason = PinCreateRejectReason::kInvalidLocation,
        .current_bind_gen = 3,
        .current_loc_edit_gen = 6,
        .current_location_valid = true,
    });
    assert(moved_f2.remove_cached_pin && moved_f2.retry_with_new_location &&
           !moved_f2.mint_fresh_id && moved_f2.schedule_resync &&
           !moved_f2.send_deferred_remove);

    assert(txn.BeginCreate(/*gen=*/14, /*bind_gen=*/3, /*loc_edit_gen=*/5));
    const auto tomb_intent = txn.DecideCreateFinish({
        .gen = 14,
        .ok = true,
        .inserted = false,
        .initial_title = "Doc",
        .reject_reason = PinCreateRejectReason::kTombstoned,
        .has_user_intent = true,
        .current_bind_gen = 3,
        .current_loc_edit_gen = 6,
        .current_location_valid = true,
    });
    assert(tomb_intent.remove_cached_pin && !tomb_intent.retry_with_new_location &&
           tomb_intent.mint_fresh_id && tomb_intent.schedule_resync);

    // 6d. Invalid new location (both kInvalidLocation and kTombstoned),
    //     unchanged loc_edit_gen, or rebound bind_gen -> NO retry / NO mint.
    assert(txn.BeginCreate(/*gen=*/15, /*bind_gen=*/3, /*loc_edit_gen=*/5));
    const auto bad_new_loc = txn.DecideCreateFinish({
        .gen = 15,
        .ok = true,
        .inserted = false,
        .initial_title = "Doc",
        .reject_reason = PinCreateRejectReason::kInvalidLocation,
        .current_bind_gen = 3,
        .current_loc_edit_gen = 6,
        .current_location_valid = false,
    });
    assert(bad_new_loc.remove_cached_pin && !bad_new_loc.retry_with_new_location &&
           !bad_new_loc.mint_fresh_id && !bad_new_loc.schedule_resync);

    assert(txn.BeginCreate(/*gen=*/18, /*bind_gen=*/3, /*loc_edit_gen=*/5));
    const auto tomb_bad_loc = txn.DecideCreateFinish({
        .gen = 18,
        .ok = true,
        .inserted = false,
        .initial_title = "Doc",
        .reject_reason = PinCreateRejectReason::kTombstoned,
        .has_user_intent = true,
        .current_bind_gen = 3,
        .current_loc_edit_gen = 5,
        .current_location_valid = false,
    });
    assert(tomb_bad_loc.remove_cached_pin && !tomb_bad_loc.mint_fresh_id &&
           !tomb_bad_loc.schedule_resync && !tomb_bad_loc.retry_with_new_location);

    assert(txn.BeginCreate(/*gen=*/16, /*bind_gen=*/3, /*loc_edit_gen=*/5));
    const auto no_move = txn.DecideCreateFinish({
        .gen = 16,
        .ok = true,
        .inserted = false,
        .initial_title = "Doc",
        .reject_reason = PinCreateRejectReason::kInvalidLocation,
        .current_bind_gen = 3,
        .current_loc_edit_gen = 5,
        .current_location_valid = true,
    });
    assert(no_move.remove_cached_pin && !no_move.retry_with_new_location &&
           !no_move.mint_fresh_id);

    assert(txn.BeginCreate(/*gen=*/17, /*bind_gen=*/3, /*loc_edit_gen=*/5));
    const auto rebound = txn.DecideCreateFinish({
        .gen = 17,
        .ok = true,
        .inserted = false,
        .initial_title = "Doc",
        .reject_reason = PinCreateRejectReason::kTombstoned,
        .has_user_intent = true,
        .current_bind_gen = 4,
        .current_loc_edit_gen = 6,
        .current_location_valid = true,
    });
    assert(rebound.remove_cached_pin && !rebound.retry_with_new_location &&
           !rebound.mint_fresh_id);
  }

  // 7. ApplyRemoveFinish / DecideRemoveFinish & IsPinSuppressedAtVersion.
  {
    PinRemoveState st{.remove_gen = 7, .min_store_ver = 0};
    assert(IsPinSuppressedAtVersion(st, 0));
    assert(IsPinSuppressedAtVersion(st, 999));
    // Stale gen=6 ignored; gen=7 stays in flight and keeps suppressing reads.
    const auto stale = ApplyRemoveFinish(st, /*expected=*/6, true, 12);
    assert(stale.outcome == PinRemoveOutcome::kIgnoredStale &&
           !stale.prune_stale_window_caches &&
           !stale.refresh_affected_windows &&
           IsPinSuppressedAtVersion(st, 999));
    // gen=7 succeeds -> kCommitted, advances min_store_ver=12.
    const auto ok_rm = ApplyRemoveFinish(st, /*expected=*/7, true, 12);
    assert(ok_rm.outcome == PinRemoveOutcome::kCommitted &&
           ok_rm.new_min_store_ver == 12 && ok_rm.prune_stale_window_caches &&
           !ok_rm.refresh_affected_windows && ok_rm.schedule_resync);
    assert(IsPinSuppressedAtVersion(st, 11));
    assert(!IsPinSuppressedAtVersion(st, 12));
    assert(!IsPinSuppressedAtVersion(st, 13));
    // Failure clears state and refreshes all affected windows.
    PinRemoveState st_fail{.remove_gen = 8, .min_store_ver = 0};
    const auto fail_rm = ApplyRemoveFinish(st_fail, /*expected=*/8, false, 0);
    assert(fail_rm.outcome == PinRemoveOutcome::kFailed &&
           fail_rm.refresh_affected_windows && fail_rm.schedule_resync &&
           !IsPinSuppressedAtVersion(st_fail, 0));
  }

  // 8. Per-window PinTitleTracker: failure loop suppression + 2-window convergence.
  {
    PinTitleTracker w1, w2;
    // Two windows with distinct stable live titles A and B must converge without
    // ping-ponging across consecutive store readbacks.
    w1.BeginTitleWrite(/*gen=*/1, "A");
    assert(w1.FinishTitleWrite(1, true, true, true, "A", 10).adopt_title_in_cache);
    w2.BeginTitleWrite(/*gen=*/1, "B");
    assert(w2.FinishTitleWrite(1, true, true, true, "B", 11).adopt_title_in_cache);
    // W1 observes stored="B" while its own live title is still "A" -> no write!
    assert(!w1.ShouldAttemptAutoTitle("B", "A", /*current_store_ver=*/11, false));
    // W2 observes stored="A" while its own live title is still "B" -> no write!
    assert(!w2.ShouldAttemptAutoTitle("A", "B", /*current_store_ver=*/12, false));

    // Auto-title write failure loop suppression:
    PinTitleTracker tf;
    tf.BeginTitleWrite(/*gen=*/1, "YouTube");
    const auto fail = tf.FinishTitleWrite(
        /*gen=*/1, /*ok=*/false, /*title_landed=*/false, /*same_url_now=*/true,
        "YouTube", /*store_ver=*/42);
    assert(!fail.adopt_title_in_cache && tf.pending_title.empty() &&
           tf.failed_auto_title == "YouTube" &&
           tf.failed_auto_title_store_ver == 42);
    assert(!tf.ShouldAttemptAutoTitle("youtube.com", "YouTube", 42, false));
    assert(tf.ShouldAttemptAutoTitle("youtube.com", "(1) YouTube", 42, false));
    assert(tf.ShouldAttemptAutoTitle("youtube.com", "YouTube", 42, true));
    assert(tf.ShouldAttemptAutoTitle("youtube.com", "YouTube", 43, false));

    // Self-referencing heap string aliasing under ASan (80-char string):
    const std::string long_title(80, 'T');
    PinTitleTracker ta;
    ta.BeginCreateTitle(/*gen=*/1, long_title);
    ta.FinishCreateTitle(/*gen=*/1, /*ok=*/true, /*inserted=*/true,
                         ta.pending_title, false, false);
    assert(ta.confirmed_title == long_title && ta.pending_title.empty());
    ta.BeginReplace(/*gen=*/2, ta.confirmed_title);
    assert(ta.pending_title == long_title && ta.confirmed_title.empty());
  }

  // 9. DecidePinOnStoreRead & DecideImportedPin (delete_in_flight, space_deleted,
  //    cold-start missing S).
  {
    auto d1 = DecidePinOnStoreRead({.has_pin_id = true,
                                    .has_live_pin = true,
                                    .live_pin_space_valid = true,
                                    .pin_synced = true,
                                    .space_matches_pin = true,
                                    .folder_matches_pin = true,
                                    .current_space_valid = true});
    assert(d1.action == PinReadAction::kAdoptLive && d1.clear_user_intent);
    // Two-step readback with user_intent + delete_in_flight:
    // Read 1 waits (kKeep, keeps intent) on both has_pin_id and has_pinned_url.
    auto w_id = DecidePinOnStoreRead({.has_pin_id = true,
                                      .pin_tombstoned = true,
                                      .has_user_intent = true,
                                      .delete_in_flight = true});
    assert(w_id.action == PinReadAction::kKeep && !w_id.clear_user_intent);
    auto w_url = DecidePinOnStoreRead({.has_pinned_url = true,
                                       .has_user_intent = true,
                                       .legacy_key_tombstoned = true,
                                       .delete_in_flight = true});
    assert(w_url.action == PinReadAction::kKeep && !w_url.clear_user_intent);
    // Read 2 after delete settles -> kMintFresh.
    auto d2 = DecidePinOnStoreRead({.has_pin_id = true,
                                    .pin_tombstoned = true,
                                    .has_user_intent = true,
                                    .delete_in_flight = false});
    assert(d2.action == PinReadAction::kMintFresh && d2.clear_user_intent);
    // Unified space_deleted + has_user_intent on BOTH branches -> kUnpinAndClear.
    auto sd_id = DecidePinOnStoreRead({.has_pin_id = true,
                                       .space_deleted = true,
                                       .has_user_intent = true});
    assert(sd_id.action == PinReadAction::kUnpinAndClear &&
           sd_id.clear_user_intent && sd_id.clear_folder_on_unpin);
    auto sd_url = DecidePinOnStoreRead({.has_pinned_url = true,
                                        .space_deleted = true,
                                        .has_user_intent = true});
    assert(sd_url.action == PinReadAction::kUnpinAndClear &&
           sd_url.clear_user_intent && sd_url.clear_folder_on_unpin);
    // Cold-start missing parent space S:
    auto d3 = DecidePinOnStoreRead(
        {.has_pin_id = true, .current_space_missing = true});
    assert(d3.action == PinReadAction::kUnpinAndClear &&
           d3.clear_folder_on_unpin);
    auto d4 = DecidePinOnStoreRead(
        {.has_pinned_url = true, .current_space_missing = true});
    assert(d4.action == PinReadAction::kUnpinAndClear &&
           d4.clear_folder_on_unpin);
    auto d5 = DecidePinOnStoreRead({.has_pin_id = true,
                                    .has_user_intent = true,
                                    .current_space_missing = true});
    assert(d5.action == PinReadAction::kKeep);
    assert(DecideImportedPin(false, false, true, false, false, false,
                             /*current_space_invalid=*/true, false, false) ==
           PinImportAction::kUnpinAndClear);
    assert(DecideImportedPin(false, true, true, true, false, false, false,
                             /*is_user_undo_restore=*/true, false) ==
           PinImportAction::kKeep);
  }

  // 10. ResolvePersistSpaceId (display vs persisted space).
  {
    auto p0 = ResolvePersistSpaceId(false, false, "default", false, "");
    assert(p0.status == PersistSpaceStatus::kPending && p0.space_id.empty());
    // Profile with no named spaces persists "" (never "default" or foreign space).
    auto p1 = ResolvePersistSpaceId(true, false, "default", false, "foreign-1");
    assert(p1.status == PersistSpaceStatus::kResolved && p1.space_id.empty());
    auto p2 = ResolvePersistSpaceId(true, true, "sp-2", true, "sp-1");
    assert(p2.status == PersistSpaceStatus::kResolved && p2.space_id == "sp-2");
    auto p3 = ResolvePersistSpaceId(true, true, "sp-gone", false, "sp-1");
    assert(p3.status == PersistSpaceStatus::kResolved && p3.space_id == "sp-1");
  }

  // 11. DecideExplicitRestore (live pin protection, original vs fallback vs explicit).
  {
    assert(DecideExplicitRestore({.source = RestoreSource::kColdStartOrSession,
                                  .profile_pins_ready = true,
                                  .has_forgotten_snapshot = true,
                                  .original_space_valid = true}) ==
           ExplicitRestoreAction::kIgnorePassive);
    assert(DecideExplicitRestore({.source = RestoreSource::kNativeRestoreTab,
                                  .profile_pins_ready = false,
                                  .has_forgotten_snapshot = true}) ==
           ExplicitRestoreAction::kDeferUntilProfileReady);
    // Existing live pin is ALWAYS protected first (never revived over or unpinned).
    assert(DecideExplicitRestore({.source = RestoreSource::kNativeRestoreTab,
                                  .profile_pins_ready = true,
                                  .has_live_pin = true,
                                  .has_forgotten_snapshot = true,
                                  .original_space_deleted = true}) ==
           ExplicitRestoreAction::kKeepLive);
    assert(DecideExplicitRestore({.source = RestoreSource::kNativeRestoreTab,
                                  .profile_pins_ready = true,
                                  .has_forgotten_snapshot = true,
                                  .original_space_valid = true}) ==
           ExplicitRestoreAction::kReviveSnapshot);
    // Deleted original space S: display fallback T does NOT allow auto-revive.
    assert(DecideExplicitRestore({.source = RestoreSource::kUndoCloseTab,
                                  .profile_pins_ready = true,
                                  .has_forgotten_snapshot = true,
                                  .original_space_deleted = true,
                                  .fallback_space_valid = true}) ==
           ExplicitRestoreAction::kUnpinDeletedSpace);
    // Deleted original space S with explicit user-chosen target space -> revive.
    assert(DecideExplicitRestore({.source = RestoreSource::kUndoCloseTab,
                                  .profile_pins_ready = true,
                                  .has_forgotten_snapshot = true,
                                  .original_space_deleted = true,
                                  .explicit_target_space_valid = true}) ==
           ExplicitRestoreAction::kReviveSnapshot);
    assert(DecideExplicitRestore({.source = RestoreSource::kUndoCloseTab,
                                  .profile_pins_ready = true,
                                  .has_live_pin = false,
                                  .has_forgotten_snapshot = false,
                                  .original_space_valid = true}) ==
           ExplicitRestoreAction::kMintWithUserIntent);
  }

  // 12. Bounded forgotten-pin undo snapshots (fixed cap = 32, ASan aliasing).
  {
    assert(kMaxForgottenPinSnapshotsPerProfile == 32);
    // Aliasing self-reference (80-char heap string): must not UAF under ASan.
    const std::string long_id(80, 'x');
    std::deque<std::string> single{long_id};
    assert(RecordBoundedPinSnapshot(single, single.front()).empty());
    assert(single.size() == 1 && single.front() == long_id);

    std::deque<std::string> order;
    for (int i = 0; i < 32; ++i) {
      assert(RecordBoundedPinSnapshot(order, "p-" + std::to_string(i)).empty());
    }
    assert(order.size() == 32);
    assert(RecordBoundedPinSnapshot(order, order.front()).empty());
    auto ev = RecordBoundedPinSnapshot(order, "p-32");
    assert(ev.size() == 1 && ev[0] == "p-1" && order.size() == 32 &&
           order.front() == "p-2" && order.back() == "p-32");
  }

  // 13. Remote pin removal action: asleep placeholder vs live browsed tab.
  {
    assert(DecideRemotePinRemovalAction(/*is_asleep_placeholder=*/true,
                                        /*has_user_navigation_away=*/false) ==
           RemotePinRemovalAction::kCloseAsleepSuppressUndo);
    assert(DecideRemotePinRemovalAction(/*is_asleep_placeholder=*/true,
                                        /*has_user_navigation_away=*/true) ==
           RemotePinRemovalAction::kUnpinKeepTab);
    assert(DecideRemotePinRemovalAction(/*is_asleep_placeholder=*/false,
                                        /*has_user_navigation_away=*/false) ==
           RemotePinRemovalAction::kUnpinKeepTab);
  }

  // 14. ShouldPromoteExplicitUndoIntent: 1 allow path + 11 single-flag denies.
  {
    const ExplicitUndoIntentInput allow{
        .rec_pinned = true,
        .has_pin_id = true,
        .space_strictly_owned = true,
        .txn_busy = false,
        .cache_ready = true,
        .has_forgotten_snap = false,
        .pending_removed = false,
        .verify_pending = false,
        .has_live_pin = false,
        .pin_removed = false,
        .retired = false,
    };
    assert(ShouldPromoteExplicitUndoIntent(allow));

    auto deny = [&](auto mutate) {
      ExplicitUndoIntentInput in = allow;
      mutate(in);
      assert(!ShouldPromoteExplicitUndoIntent(in));
    };
    deny([](auto& in) { in.rec_pinned = false; });
    deny([](auto& in) { in.has_pin_id = false; });
    deny([](auto& in) { in.space_strictly_owned = false; });
    deny([](auto& in) { in.txn_busy = true; });
    deny([](auto& in) { in.cache_ready = false; });
    deny([](auto& in) { in.has_forgotten_snap = true; });
    deny([](auto& in) { in.pending_removed = true; });
    deny([](auto& in) { in.verify_pending = true; });
    deny([](auto& in) { in.has_live_pin = true; });
    deny([](auto& in) { in.pin_removed = true; });
    deny([](auto& in) { in.retired = true; });
  }

  // 15. Per-sidebar coalesced profile read & unbound-create readback barrier:
  //     follows the real transition sequence: single fail_epoch advance across
  //     two loaded windows -> both windows settle pins_pending_verify_ ->
  //     in-flight read colliding with barrier advance triggers 1 follow-up read
  //     and converges -> failed read with queued==0 never spins.
  {
    assert(!ShouldBlockUnboundCreate(/*cached_read_epoch=*/0,
                                     /*barrier_epoch=*/0));

    // Two windows A and B both loaded at epoch 400 (no in-flight read).
    // A single remove failure advances the shared barrier ONCE to 500 before
    // dispatching to both windows.
    uint64_t win_a_cached = 400;
    uint64_t win_b_cached = 400;
    const uint64_t fail_barrier = 500;
    assert(ShouldBlockUnboundCreate(win_a_cached, fail_barrier));
    assert(ShouldBlockUnboundCreate(win_b_cached, fail_barrier));

    // Window A starts read at 501, Window B starts read at 502; both >= 500,
    // so both settle pins_pending_verify_ and need no extra reread.
    win_a_cached = 501;
    win_b_cached = 502;
    assert(!ShouldBlockUnboundCreate(win_a_cached, fail_barrier));
    assert(!ShouldBlockUnboundCreate(win_b_cached, fail_barrier));
    assert(!DecideProfileReadFollowup(/*folders_loaded=*/true,
                                      /*queued_reread_epoch=*/0, win_a_cached,
                                      fail_barrier)
                .trigger_followup_read);
    assert(!DecideProfileReadFollowup(/*folders_loaded=*/true,
                                      /*queued_reread_epoch=*/0, win_b_cached,
                                      fail_barrier)
                .trigger_followup_read);

    // In-flight read started at 450 lands after shared barrier advanced to 600
    // even when queued_reread_epoch == 0 -> barrier stays active and triggers
    // 1 follow-up read; follow-up read at 601 lifts barrier and converges.
    uint64_t cached_epoch = 450;
    const uint64_t later_barrier = 600;
    assert(ShouldBlockUnboundCreate(cached_epoch, later_barrier));
    assert(DecideProfileReadFollowup(/*folders_loaded=*/true,
                                     /*queued_reread_epoch=*/0, cached_epoch,
                                     later_barrier)
               .trigger_followup_read);
    cached_epoch = 601;
    assert(!ShouldBlockUnboundCreate(cached_epoch, later_barrier));
    assert(!DecideProfileReadFollowup(/*folders_loaded=*/true,
                                      /*queued_reread_epoch=*/0, cached_epoch,
                                      later_barrier)
                .trigger_followup_read);

    // Failed read with queued invalidation triggers exactly one tail follow-up;
    // failed read with no queued invalidation (0) never spins even if behind
    // barrier.
    assert(DecideProfileReadFollowup(/*folders_loaded=*/false,
                                     /*queued_reread_epoch=*/610, 450,
                                     later_barrier)
               .trigger_followup_read);
    assert(!DecideProfileReadFollowup(/*folders_loaded=*/false,
                                      /*queued_reread_epoch=*/0, 450,
                                      later_barrier)
                .trigger_followup_read);

    // Initial same-profile read (cached_epoch=400 < queued 450) preserves
    // queued reread and schedules one tail follow-up.
    assert(DecideProfileReadFollowup(/*folders_loaded=*/true,
                                     /*queued_reread_epoch=*/450,
                                     /*cached_read_epoch=*/400,
                                     /*barrier_epoch=*/0)
               .trigger_followup_read);
  }

  // 2c: Cold-start deferred undo, unspaced "" preservation, URL-fallback
  //     binding recovery, last_unsynced_move vs edited_after_undo split,
  //     folder space compatibility, and deferred explicit unpin policy.
  {
    assert(DecideExplicitUndoPinAction(/*cancel_create_pending=*/true,
                                       /*has_inflight_remove=*/false,
                                       /*cache_not_ready=*/true,
                                       /*has_forgotten_snap=*/false,
                                       /*rec_pinned=*/true) ==
           ExplicitUndoPinAction::kAwaitDeferredRemove);
    assert(DecideExplicitUndoPinAction(false, true, false, false, true) ==
           ExplicitUndoPinAction::kDeferRevive);
    assert(DecideExplicitUndoPinAction(false, false, true, true, true) ==
           ExplicitUndoPinAction::kDeferRevive);
    assert(DecideExplicitUndoPinAction(false, false, true, false, true) ==
           ExplicitUndoPinAction::kDeferPromoteIntent);
    assert(DecideExplicitUndoPinAction(false, false, true, false, false) ==
           ExplicitUndoPinAction::kEvaluatePromoteNow);
    assert(DecideExplicitUndoPinAction(false, false, false, false, true) ==
           ExplicitUndoPinAction::kEvaluatePromoteNow);

    // Unspaced profile & pre-load (!spaces_loaded) preserve legal empty ""
    // space instead of polluting persisted placement with display fallback.
    assert(ResolveUndoTargetSpaceId("", /*space_in_profile=*/false,
                                    /*unspaced_profile_confirmed=*/true,
                                    /*spaces_loaded=*/true, "default")
               .empty());
    assert(ResolveUndoTargetSpaceId("", /*space_in_profile=*/false,
                                    /*unspaced_profile_confirmed=*/false,
                                    /*spaces_loaded=*/false, "default")
               .empty());
    assert(ResolveUndoTargetSpaceId("", false, true, true, "foreign-space")
               .empty());
    assert(ResolveUndoTargetSpaceId("deleted-s", false, true, true, "default") ==
           "default");
    assert(ResolveUndoTargetSpaceId("space-a", true, false, true, "default") ==
           "space-a");

    // Owned space + valid folder -> promote & restore.
    ExplicitUndoIntentInput ready_owned;
    ready_owned.rec_pinned = true;
    ready_owned.has_pin_id = true;
    ready_owned.space_strictly_owned = true;
    ready_owned.cache_ready = true;
    const DeferredUndoRestoreResult ok_res = DecideDeferredUndoRestore(
        ready_owned, /*edited_after_undo=*/false,
        /*last_unsynced_move=*/false, /*has_named_original_space=*/true,
        /*has_expected_folder=*/true, /*current_folder_empty=*/true,
        /*folder_valid_in_space=*/true);
    assert(ok_res.promote_intent && ok_res.restore_space &&
           ok_res.restore_folder && !ok_res.unpin_deleted_space &&
           !ok_res.seed_user_move_baseline);

    // Split `last_unsynced_move` (from pre-close) vs `edited_after_undo`
    // (real edit after this undo):
    // 1) Auto-fallback after pre-close move to T (`last_unsynced_move=true`,
    //    `edited_after_undo=false`, T moved out -> `space_strictly_owned=false`,
    //    `has_live_pin=false`): still validates and rejects moved-out T.
    ExplicitUndoIntentInput moved_out_t = ready_owned;
    moved_out_t.space_strictly_owned = false;
    moved_out_t.has_live_pin = false;
    const DeferredUndoRestoreResult reject_moved_t = DecideDeferredUndoRestore(
        moved_out_t, /*edited_after_undo=*/false, /*last_unsynced_move=*/true,
        /*has_named_original_space=*/true, /*has_expected_folder=*/false,
        /*current_folder_empty=*/true, /*folder_valid_in_space=*/false);
    assert(reject_moved_t.unpin_deleted_space && !reject_moved_t.promote_intent &&
           !reject_moved_t.seed_user_move_baseline);

    // 2) Pre-close move to owned T with live disk pin at (S, F) and
    //    `!pin_synced`: seeds merge baseline and restores T so MergePinLocation
    //    writes T instead of snapping back to (S, F).
    ExplicitUndoIntentInput owned_t_live = ready_owned;
    owned_t_live.has_live_pin = true;
    const DeferredUndoRestoreResult seed_pre_close = DecideDeferredUndoRestore(
        owned_t_live, /*edited_after_undo=*/false, /*last_unsynced_move=*/true,
        /*has_named_original_space=*/true, /*has_expected_folder=*/false,
        /*current_folder_empty=*/true, /*folder_valid_in_space=*/false,
        /*delete_in_flight=*/false, /*has_live_revive_holder=*/false,
        /*pin_already_synced=*/false);
    assert(seed_pre_close.seed_user_move_baseline &&
           seed_pre_close.restore_space && !seed_pre_close.unpin_deleted_space);
    const PinLocationMerge merged_after_seed = MergePinLocation(
        /*synced=*/true, /*base_space=*/"space-s", /*base_folder=*/"fld-f",
        /*tab_space=*/"space-t", /*tab_folder=*/"",
        /*rec_space=*/"space-s", /*rec_folder=*/"fld-f");
    assert(merged_after_seed.space_id == "space-t" &&
           merged_after_seed.folder_id.empty() &&
           merged_after_seed.write_space && merged_after_seed.write_folder);

    // 3) Real edit after undo (`edited_after_undo=true`) never unpins or
    //    overwrites, and seeds baseline only when live pin & !pin_synced.
    const DeferredUndoRestoreResult edited_live = DecideDeferredUndoRestore(
        owned_t_live, /*edited_after_undo=*/true, /*last_unsynced_move=*/false,
        true, true, true, true, false, false, /*pin_already_synced=*/false);
    assert(edited_live.seed_user_move_baseline && !edited_live.restore_space &&
           !edited_live.unpin_deleted_space);
    const DeferredUndoRestoreResult edited_synced = DecideDeferredUndoRestore(
        owned_t_live, /*edited_after_undo=*/true, /*last_unsynced_move=*/false,
        true, true, true, true, false, false, /*pin_already_synced=*/true);
    assert(!edited_synced.seed_user_move_baseline);

    // Close-location protection preserves original space (including "") when
    // `!edited_after_undo`, even when `last_unsynced_move` is true, and carries
    // `last_unsynced_move` across re-close.
    assert(ShouldPreserveDeferredUndoCloseLocation(10, 10, 3, 3));
    assert(!ShouldPreserveDeferredUndoCloseLocation(10, 10, 3, 4));
    assert(!ShouldPreserveDeferredUndoCloseLocation(10, 11, 3, 3));
    assert(ShouldCarryUnsyncedUserMoveOnClose(10, 10, 3, 3, true, false, true));
    assert(ShouldCarryUnsyncedUserMoveOnClose(10, 10, 3, 4, false, false, true));
    assert(!ShouldCarryUnsyncedUserMoveOnClose(10, 10, 3, 4, false, true, true));
    assert(!ShouldCarryUnsyncedUserMoveOnClose(10, 10, 3, 4, false, false, false));

    // Shared folder-to-space check: wildcard "" or exact match only.
    assert(IsFolderSpaceCompatible("space-a", "space-a"));
    assert(IsFolderSpaceCompatible("", "space-a"));
    assert(IsFolderSpaceCompatible("", ""));
    assert(!IsFolderSpaceCompatible("space-a", ""));
    assert(!IsFolderSpaceCompatible("space-b", "space-a"));

    // URL-fallback undo binding recovery policy.
    assert(ShouldRestoreUrlFallbackPinId(true, true, false, false, false, false,
                                         false));
    assert(ShouldRestoreUrlFallbackPinId(true, true, false, true, true, false,
                                         false));
    assert(ShouldRestoreUrlFallbackPinId(true, true, false, true, false, true,
                                         true));
    assert(!ShouldRestoreUrlFallbackPinId(true, true, true, false, true, true,
                                          false));
    assert(!ShouldRestoreUrlFallbackPinId(true, true, false, true, false, false,
                                          false));
    assert(!ShouldRestoreUrlFallbackPinId(true, true, false, true, true, false,
                                          true));

    // Cold-start explicit unpin & folder restore gates.
    assert(ShouldDeferExplicitUnpinBeforeReadback(false, true));
    assert(!ShouldDeferExplicitUnpinBeforeReadback(true, true));
    assert(!ShouldDeferExplicitUnpinBeforeReadback(false, false));
    assert(ShouldEmitDeferredExplicitUnpinOnReadback(true, false, false));
    assert(!ShouldEmitDeferredExplicitUnpinOnReadback(false, false, false));
    assert(!ShouldEmitDeferredExplicitUnpinOnReadback(true, true, false));
    assert(!ShouldEmitDeferredExplicitUnpinOnReadback(true, false, true));
    assert(!ShouldRestoreUndoTargetFolder(false, true, true));
    assert(ShouldRestoreUndoTargetFolder(true, true, true));
    assert(!ShouldRestoreUndoTargetFolder(true, true, false));
    assert(ShouldProtectDeferredUndoTab("pin-1", "pin-1", 10, 10, true));
    assert(!ShouldProtectDeferredUndoTab("pin-1", "pin-1", 10, 10, false));
    assert(ShouldAdvanceDeferredUndoLocGenOnAutoFallback(10, 10, "S", "S", 3, 3));
    assert(!ShouldAdvanceDeferredUndoLocGenOnAutoFallback(10, 10, "S", "T", 3, 3));
  }

  std::printf("PINNED_TAB_POLICY_TEST_OK\n");
  return 0;
}
