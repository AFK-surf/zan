#include "chrome/browser/ui/zan/zan_sidebar_snapshot_policy.h"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>

#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

// Deterministic simulation harness wiring SidebarSnapshotCoalescePolicy with
// ZanSnapshotGate, SnapshotBatch, and a virtual 16 ms one-shot timer.
struct FakeSidebarSnapshotDriver {
  zan::SidebarSnapshotCoalescePolicy policy;
  zan::ZanSnapshotGate gate;
  zan::SnapshotBatch batch;
  zan::SnapshotCounters counters;

  bool timer_running = false;
  int64_t timer_fire_ms = 0;
  int64_t now_ms = 0;

  int tab_count = 1;
  int active_tab_id = 1;
  int last_pushed_tab_count = 0;
  int last_pushed_active_tab_id = 0;

  void PushSnapshot() {
    timer_running = false;
    gate.ClearPending();
    if (batch.Hold()) {
      ++counters.held;
      return;
    }
    ++counters.builds;
    ++counters.push_builds;
    std::string payload = "tabs=" + std::to_string(tab_count) +
                          ";active=" + std::to_string(active_tab_id);
    ++counters.encodes;
    if (!gate.ShouldPush(payload)) {
      return;
    }
    policy.RecordPush(now_ms);
    ++counters.pushes;
    last_pushed_tab_count = tab_count;
    last_pushed_active_tab_id = active_tab_id;
  }

  // Models a direct full-snapshot bypass (e.g. PopupClosed) that pushes
  // outside ZanSnapshotGate::ShouldPush().
  void DirectBypassPushSnapshot() {
    ++counters.builds;
    ++counters.encodes;
    gate.InvalidateLastPushed();
    ++counters.direct_pushes;
    last_pushed_tab_count = tab_count;
    last_pushed_active_tab_id = active_tab_id;
  }

  void ScheduleCoalescedSnapshot() {
    if (gate.RequestCoalesced()) {
      timer_running = true;
      timer_fire_ms = now_ms + zan::kSidebarSnapshotCoalesceWindowMs;
    }
  }

  void AdvanceTo(int64_t target_ms) {
    assert(target_ms >= now_ms);
    while (timer_running && timer_fire_ms <= target_ms) {
      now_ms = timer_fire_ms;
      PushSnapshot();
    }
    now_ms = target_ms;
  }

  void OnTabStripChanged(zan::SidebarTabStripChangeKind kind,
                         bool active_changed,
                         bool closing_all = false) {
    const auto action = policy.DecideTabStripChange({
        .change_kind = kind,
        .active_tab_changed = active_changed,
        .closing_all = closing_all,
        .remaining_tab_count = tab_count,
        .inside_batch = batch.depth > 0,
        .now_ms = now_ms,
    });
    if (action == zan::SidebarSnapshotPushAction::kScheduleCoalesced) {
      ScheduleCoalescedSnapshot();
    } else {
      PushSnapshot();
    }
  }

  void DetachOrDestroy() {
    timer_running = false;
    gate.Reset();
    policy.Reset();
  }
};

void TestSingleInteractiveOperationsAreImmediate() {
  FakeSidebarSnapshotDriver d;
  d.AdvanceTo(100);

  // Single Cmd+T after idle pushes immediately at 0 ms.
  d.tab_count = 2;
  d.active_tab_id = 2;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted,
                      /*active_changed=*/true);
  assert(d.counters.pushes == 1);
  assert(!d.timer_running);
  assert(d.last_pushed_tab_count == 2);
  assert(d.last_pushed_active_tab_id == 2);

  // Another single Cmd+T after >= 16 ms idle also pushes immediately at 0 ms.
  d.AdvanceTo(116);
  d.tab_count = 3;
  d.active_tab_id = 3;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted,
                      /*active_changed=*/true);
  assert(d.counters.pushes == 2);
  assert(!d.timer_running);
  assert(d.last_pushed_tab_count == 3);

  // Interactive tab switch 2 ms later (even inside cooldown) stays 0 ms.
  d.AdvanceTo(118);
  d.active_tab_id = 1;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly,
                      /*active_changed=*/true);
  assert(d.counters.pushes == 3);
  assert(!d.timer_running);
  assert(d.last_pushed_active_tab_id == 1);

  // Drag reorder (kMoved) and WebContents replace (kReplaced) stay 0 ms.
  d.AdvanceTo(120);
  d.active_tab_id = 2;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kMoved,
                      /*active_changed=*/false);
  assert(d.counters.pushes == 4);
  assert(!d.timer_running);

  d.AdvanceTo(121);
  d.active_tab_id = 3;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kReplaced,
                      /*active_changed=*/false);
  assert(d.counters.pushes == 5);
  assert(!d.timer_running);
}

void Test250TabInsertFloodCoalescesToO1Pushes() {
  FakeSidebarSnapshotDriver d;
  d.tab_count = 1;
  d.active_tab_id = 1;

  // Simulate 250 foreground Target.createTarget inserts over 50 ms (every 0.2 ms
  // -> 5 inserts per millisecond, matching rapid burst/restore).
  for (int i = 1; i <= 250; ++i) {
    d.AdvanceTo(i / 5);
    d.tab_count = 1 + i;
    d.active_tab_id = 1 + i;
    d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted,
                        /*active_changed=*/true);
  }

  // Before the trailing timer fires, pushes are strictly O(elapsed / 16ms).
  assert(d.counters.pushes <= 5);
  assert(d.timer_running);

  // Advance past the 16 ms trailing edge so the final snapshot flushes.
  d.AdvanceTo(d.now_ms + 20);
  assert(!d.timer_running);
  assert(d.counters.pushes >= 2 && d.counters.pushes <= 6);
  assert(d.last_pushed_tab_count == 251);
  assert(d.last_pushed_active_tab_id == 251);
}

void TestBackground250TabInsertFloodAlsoCoalesces() {
  FakeSidebarSnapshotDriver d;
  d.tab_count = 1;
  d.active_tab_id = 1;

  // 250 background inserts arriving at t = 0..10 ms.
  for (int i = 1; i <= 250; ++i) {
    d.AdvanceTo(i / 25);
    d.tab_count = 1 + i;
    d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted,
                        /*active_changed=*/false);
  }

  assert(d.counters.pushes == 1);
  assert(d.timer_running);

  d.AdvanceTo(30);
  assert(!d.timer_running);
  assert(d.counters.pushes == 2);
  assert(d.last_pushed_tab_count == 251);
  assert(d.last_pushed_active_tab_id == 1);
}

void TestInteractiveSwitchDuringInsertBurstFlushesFinalState() {
  FakeSidebarSnapshotDriver d;
  d.AdvanceTo(0);

  // Leading-edge insert at t=0 -> immediate push.
  d.tab_count = 2;
  d.active_tab_id = 2;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted, true);
  assert(d.counters.pushes == 1);

  // Burst inserts at t=2, 4, 6 -> coalesced on timer.
  for (int i = 3; i <= 5; ++i) {
    d.AdvanceTo((i - 2) * 2);
    d.tab_count = i;
    d.active_tab_id = i;
    d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted, true);
  }
  assert(d.counters.pushes == 1);
  assert(d.timer_running);

  // User clicks tab 1 at t=8 -> immediate flush cancels timer and delivers both
  // the 5 tabs and active_tab_id == 1 without losing state.
  d.AdvanceTo(8);
  d.active_tab_id = 1;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly, true);
  assert(d.counters.pushes == 2);
  assert(!d.timer_running);
  assert(d.last_pushed_tab_count == 5);
  assert(d.last_pushed_active_tab_id == 1);

  // No stray timer fires later.
  d.AdvanceTo(50);
  assert(d.counters.pushes == 2);
}

void TestRemoveFloodAndSynchronousLastTabBoundary() {
  FakeSidebarSnapshotDriver d;
  d.tab_count = 50;
  d.active_tab_id = 50;
  d.AdvanceTo(0);

  // Rapidly close tabs 50 -> 2 within 10 ms: leading edge pushes once, middle
  // closes coalesce, closing down to remaining_tab_count == 1 flushes at 0 ms.
  for (int remaining = 49; remaining >= 2; --remaining) {
    d.tab_count = remaining;
    d.active_tab_id = remaining;
    d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kRemoved, true);
  }
  assert(d.counters.pushes == 1);
  assert(d.timer_running);

  // Closing down to the last tab (remaining == 1) is a synchronous boundary.
  d.AdvanceTo(5);
  d.tab_count = 1;
  d.active_tab_id = 1;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kRemoved, true);
  assert(d.counters.pushes == 2);
  assert(!d.timer_running);
  assert(d.last_pushed_tab_count == 1);

  // closing_all == true is always synchronous even inside cooldown with >1 tab.
  d.tab_count = 10;
  d.active_tab_id = 10;
  d.AdvanceTo(6);
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kRemoved,
                      /*active_changed=*/true, /*closing_all=*/true);
  assert(d.counters.pushes == 3);
  assert(!d.timer_running);
}

void TestBatchEndAndDestroyLeaveNoDanglingTimer() {
  FakeSidebarSnapshotDriver d;
  d.AdvanceTo(0);
  d.PushSnapshot();
  assert(d.counters.pushes == 1);

  // Inside an explicit SnapshotBatch, all events are held until batch end.
  d.batch.Begin();
  for (int i = 2; i <= 20; ++i) {
    d.AdvanceTo(1);
    d.tab_count = i;
    d.active_tab_id = i;
    d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted, true);
  }
  assert(d.counters.pushes == 1);
  assert(d.counters.held == 19);
  assert(!d.timer_running);
  if (d.batch.End()) {
    d.PushSnapshot();
  }
  assert(d.counters.pushes == 2);
  assert(d.last_pushed_tab_count == 20);
  assert(!d.timer_running);

  // Arm a trailing timer, then detach/destroy: timer stops and Reset() allows
  // immediate leading-edge push on next attach.
  d.AdvanceTo(5);
  d.tab_count = 21;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted, false);
  assert(d.timer_running);
  d.DetachOrDestroy();
  assert(!d.timer_running);
  d.AdvanceTo(100);
  assert(d.counters.pushes == 2);

  // After reset, next insert at t=100 pushes immediately.
  d.tab_count = 22;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted, false);
  assert(d.counters.pushes == 3);
  assert(!d.timer_running);
}

void TestClockBackwardsFailsOpenToImmediate() {
  zan::SidebarSnapshotCoalescePolicy p;
  p.RecordPush(1000);
  assert(p.DecideTabStripChange({
             .change_kind = zan::SidebarTabStripChangeKind::kInserted,
             .remaining_tab_count = 5,
             .now_ms = 1005,
         }) == zan::SidebarSnapshotPushAction::kScheduleCoalesced);
  assert(p.DecideTabStripChange({
             .change_kind = zan::SidebarTabStripChangeKind::kInserted,
             .remaining_tab_count = 5,
             .now_ms = 999,
         }) == zan::SidebarSnapshotPushAction::kPushNow);
}

void TestDedupedPushDoesNotExtendCooldownWindow() {
  FakeSidebarSnapshotDriver d;
  d.AdvanceTo(0);
  d.tab_count = 2;
  d.active_tab_id = 2;
  d.PushSnapshot();
  assert(d.counters.pushes == 1);
  assert(d.policy.last_push_ms == 0);

  // At t=100 ms, an identical snapshot is deduplicated by ZanSnapshotGate and
  // must NOT bump last_push_ms or start a new 16 ms cooldown window.
  d.AdvanceTo(100);
  d.PushSnapshot();
  assert(d.counters.pushes == 1);
  assert(d.policy.last_push_ms == 0);

  // At t=101 ms, a single tab insert must push immediately (0 ms), not wait.
  d.AdvanceTo(101);
  d.tab_count = 3;
  d.active_tab_id = 3;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted, true);
  assert(d.counters.pushes == 2);
  assert(!d.timer_running);
  assert(d.last_pushed_tab_count == 3);
}

void TestBypassDirectPushInvalidatesDedupWithoutDroppingPendingTimer() {
  FakeSidebarSnapshotDriver d;
  d.AdvanceTo(0);
  d.tab_count = 2;
  d.active_tab_id = 2;
  d.PushSnapshot();  // Snapshot A (2 tabs)
  assert(d.counters.pushes == 1);
  assert(d.last_pushed_tab_count == 2);

  // t=1 ms: insert 3rd tab inside cooldown -> coalesced timer armed.
  d.AdvanceTo(1);
  d.tab_count = 3;
  d.active_tab_id = 3;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kInserted, true);
  assert(d.counters.pushes == 1);
  assert(d.timer_running);
  assert(d.gate.pending_coalesced);

  // t=2 ms: PopupClosed direct bypass pushes Snapshot B (3 tabs) and
  // invalidates last_pushed_json without clearing pending_coalesced/timer.
  d.AdvanceTo(2);
  d.DirectBypassPushSnapshot();
  assert(d.counters.direct_pushes == 1);
  assert(d.last_pushed_tab_count == 3);
  assert(d.timer_running);
  assert(d.gate.pending_coalesced);

  // t=3 ms: remove 3rd tab back to Snapshot A (2 tabs) inside cooldown.
  d.AdvanceTo(3);
  d.tab_count = 2;
  d.active_tab_id = 2;
  d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kRemoved, true);
  assert(d.counters.pushes == 1);
  assert(d.timer_running);

  // t=20 ms: trailing timer fires and MUST send Snapshot A instead of falsely
  // deduping against the pre-bypass Snapshot A (surface converges to 2 tabs).
  d.AdvanceTo(20);
  assert(!d.timer_running);
  assert(d.counters.pushes == 2);
  assert(d.last_pushed_tab_count == 2);
}

void TestOnTabChangedAtFaviconMediaShortCircuitAndPinPersistence() {
  static_assert(zan::ShouldSyncFaviconAndMediaOnTabChange(
      zan::SidebarTabChangeKind::kAll));
  static_assert(!zan::ShouldSyncFaviconAndMediaOnTabChange(
      zan::SidebarTabChangeKind::kLoadingOnly));

  int favicon_and_media_syncs = 0;
  int persisted_pin_title_writes = 0;
  std::string stored_title = "Old Title";
  std::string last_synced_title = "Old Title";

  auto on_tab_changed = [&](zan::SidebarTabChangeKind kind, bool is_loading) {
    if (zan::ShouldSyncFaviconAndMediaOnTabChange(kind)) {
      ++favicon_and_media_syncs;
    }
    // KeepPinCurrent() always runs on both kAll and kLoadingOnly so load
    // completion persists the document title once is_loading flips false.
    const std::string_view candidate = zan::ResolvePinnedSavedTitle({
        .is_asleep = false,
        .is_loading = is_loading,
        .is_normal_page = true,
        .pinned_url = "https://example.com/doc",
        .committed_url = "https://example.com/doc",
        .document_title = "Fresh Pinned Title",
    });
    if (zan::ShouldWritePinnedSavedTitle(last_synced_title, "", stored_title,
                                         candidate)) {
      stored_title = std::string(candidate);
      last_synced_title = stored_title;
      ++persisted_pin_title_writes;
    }
  };

  // Phase 1: kAll while still loading -> syncs favicon/media, defers pin write.
  on_tab_changed(zan::SidebarTabChangeKind::kAll, /*is_loading=*/true);
  assert(favicon_and_media_syncs == 1);
  assert(persisted_pin_title_writes == 0);

  // Phase 2: load finishes -> M159 emits only kLoadingOnly -> skips favicon &
  // media sync, but KeepPinCurrent() persists the new pinned title (0 -> 1).
  on_tab_changed(zan::SidebarTabChangeKind::kLoadingOnly, /*is_loading=*/false);
  assert(favicon_and_media_syncs == 1);
  assert(persisted_pin_title_writes == 1);
  assert(stored_title == "Fresh Pinned Title");
}

}  // namespace

int main() {
  TestSingleInteractiveOperationsAreImmediate();
  Test250TabInsertFloodCoalescesToO1Pushes();
  TestBackground250TabInsertFloodAlsoCoalesces();
  TestInteractiveSwitchDuringInsertBurstFlushesFinalState();
  TestRemoveFloodAndSynchronousLastTabBoundary();
  TestBatchEndAndDestroyLeaveNoDanglingTimer();
  TestClockBackwardsFailsOpenToImmediate();
  TestDedupedPushDoesNotExtendCooldownWindow();
  TestBypassDirectPushInvalidatesDedupWithoutDroppingPendingTimer();
  TestOnTabChangedAtFaviconMediaShortCircuitAndPinPersistence();
  std::cout << "sidebar_snapshot_policy_test: PASS\n";
  return 0;
}
