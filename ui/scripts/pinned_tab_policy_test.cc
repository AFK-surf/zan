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

  std::printf("PINNED_TAB_POLICY_TEST_OK\n");
  return 0;
}
