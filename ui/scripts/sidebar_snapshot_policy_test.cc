#include "chrome/browser/ui/zan/zan_sidebar_snapshot_policy.h"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>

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
  int active_title_rev = 0;
  int bg_title_rev = 0;
  int last_pushed_tab_count = 0;
  int last_pushed_active_tab_id = 0;
  int last_pushed_active_title_rev = 0;
  int last_pushed_bg_title_rev = 0;

  void PushSnapshot(bool from_selection_only = false) {
    timer_running = false;
    gate.ClearPending();
    policy.ClearPending();
    if (batch.Hold()) {
      ++counters.held;
      return;
    }
    ++counters.builds;
    ++counters.push_builds;
    std::string payload = "tabs=" + std::to_string(tab_count) +
                          ";active=" + std::to_string(active_tab_id) +
                          ";atitle=" + std::to_string(active_title_rev) +
                          ";bgtitle=" + std::to_string(bg_title_rev);
    ++counters.encodes;
    if (!gate.ShouldPush(payload)) {
      return;
    }
    policy.RecordPush(now_ms, from_selection_only);
    ++counters.pushes;
    last_pushed_tab_count = tab_count;
    last_pushed_active_tab_id = active_tab_id;
    last_pushed_active_title_rev = active_title_rev;
    last_pushed_bg_title_rev = bg_title_rev;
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
    last_pushed_active_title_rev = active_title_rev;
    last_pushed_bg_title_rev = bg_title_rev;
  }

  void ScheduleCoalescedSnapshot(
      zan::SidebarSnapshotCoalesceTier tier =
          zan::SidebarSnapshotCoalesceTier::kFast,
      bool from_selection_only = false) {
    const auto action =
        policy.RequestSchedule(tier, now_ms, from_selection_only);
    if (action == zan::SidebarSnapshotScheduleAction::kNoOp) {
      return;
    }
    gate.pending_coalesced = true;
    timer_running = true;
    const int64_t delay_ms =
        action == zan::SidebarSnapshotScheduleAction::kArmBackground
            ? zan::kSidebarBackgroundTabCoalesceWindowMs
            : zan::kSidebarSnapshotCoalesceWindowMs;
    timer_fire_ms = now_ms + delay_ms;
  }

  void OnTabChangedAt(bool is_active_or_visible_split,
                      bool audio_state_changed = false) {
    ScheduleCoalescedSnapshot(zan::ClassifyTabChangeCoalesceTier(
        is_active_or_visible_split, audio_state_changed, batch.depth > 0));
  }

  void AdvanceTo(int64_t target_ms) {
    assert(target_ms >= now_ms);
    while (timer_running && timer_fire_ms <= target_ms) {
      now_ms = timer_fire_ms;
      PushSnapshot(policy.pending_from_selection_only);
    }
    now_ms = target_ms;
  }

  void OnTabStripChanged(zan::SidebarTabStripChangeKind kind,
                         bool active_changed,
                         bool closing_all = false) {
    const bool from_selection_only =
        kind == zan::SidebarTabStripChangeKind::kSelectionOnly;
    const auto action = policy.DecideTabStripChange({
        .change_kind = kind,
        .active_tab_changed = active_changed,
        .closing_all = closing_all,
        .remaining_tab_count = tab_count,
        .inside_batch = batch.depth > 0,
        .now_ms = now_ms,
    });
    if (action == zan::SidebarSnapshotPushAction::kScheduleCoalesced) {
      ScheduleCoalescedSnapshot(zan::SidebarSnapshotCoalesceTier::kFast,
                                from_selection_only);
    } else {
      PushSnapshot(from_selection_only);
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

void TestDualTierTransitionsAndPreemption() {
  using Tier = zan::SidebarSnapshotCoalesceTier;
  using Act = zan::SidebarSnapshotScheduleAction;

  static_assert(zan::kSidebarSnapshotCoalesceWindowMs == 16);
  static_assert(zan::kSidebarBackgroundTabCoalesceWindowMs == 200);
  static_assert(zan::SidebarSnapshotCoalesceDelayMs(Tier::kFast) == 16);
  static_assert(zan::SidebarSnapshotCoalesceDelayMs(Tier::kBackground) == 200);
  static_assert(zan::ClassifyTabChangeCoalesceTier(false, false, false) ==
                Tier::kBackground);
  static_assert(zan::ClassifyTabChangeCoalesceTier(true, false, false) ==
                Tier::kFast);
  static_assert(zan::ClassifyTabChangeCoalesceTier(false, true, false) ==
                Tier::kFast);
  static_assert(zan::ClassifyTabChangeCoalesceTier(false, false, true) ==
                Tier::kFast);
  static_assert(zan::ClassifyTabChangeCoalesceTier(true, true, true) ==
                Tier::kFast);

  // M159 background mute/audible state tracking + visible split peer routing.
  {
    uint8_t bits = 0;
    // Initial silent+unmuted title churn does not trigger audio_changed.
    assert(!zan::UpdateTabAudioBits(bits, /*audible=*/false, /*muted=*/false));
    assert(zan::ClassifyTabChangeCoalesceTier(false, false, false) ==
           Tier::kBackground);
    // Background tab starts playing audio -> audio_changed == true -> kFast.
    assert(zan::UpdateTabAudioBits(bits, /*audible=*/true, /*muted=*/false));
    assert(zan::ClassifyTabChangeCoalesceTier(false, true, false) ==
           Tier::kFast);
    // Subsequent title churn while still audible -> audio_changed == false -> kBackground.
    assert(!zan::UpdateTabAudioBits(bits, /*audible=*/true, /*muted=*/false));
    assert(zan::ClassifyTabChangeCoalesceTier(false, false, false) ==
           Tier::kBackground);
    // Background tab muted -> audio_changed == true -> kFast.
    assert(zan::UpdateTabAudioBits(bits, /*audible=*/true, /*muted=*/true));
    // First-seen already-audible tab -> audio_changed == true -> kFast.
    uint8_t unseen_bits = 0;
    assert(zan::UpdateTabAudioBits(unseen_bits, /*audible=*/true, false));

    // Visible split peer and M159 background audio transition preempt 200ms timer.
    FakeSidebarSnapshotDriver d;
    d.AdvanceTo(1000);
    d.bg_title_rev = 1;
    d.OnTabChangedAt(/*is_active_or_visible_split=*/false,
                     /*audio_state_changed=*/false);
    assert(d.policy.pending_tier == Tier::kBackground && d.timer_fire_ms == 1200);

    d.AdvanceTo(1010);
    d.OnTabChangedAt(/*is_active_or_visible_split=*/false,
                     /*audio_state_changed=*/true);  // M159 bg audio/mute
    assert(d.policy.pending_tier == Tier::kFast && d.timer_fire_ms == 1026);
    d.AdvanceTo(1026);
    assert(d.counters.pushes == 1);

    // Visible split peer (not active, but paired in active split) also preempts.
    d.AdvanceTo(2000);
    d.bg_title_rev = 2;
    d.OnTabChangedAt(/*is_active_or_visible_split=*/false, false);
    assert(d.policy.pending_tier == Tier::kBackground && d.timer_fire_ms == 2200);
    d.AdvanceTo(2005);
    d.active_title_rev = 2;
    d.OnTabChangedAt(/*is_active_or_visible_split=*/true, false);
    assert(d.policy.pending_tier == Tier::kFast && d.timer_fire_ms == 2021);
    d.AdvanceTo(2021);
    assert(d.counters.pushes == 2);

    // Snapshot baseline sync after surface reset/reattach and model rebind:
    // published muted (bits=2) -> unmuted (bits=0) and audible (bits=1) ->
    // silent (bits=0) MUST hit 16ms kFast on the very first OnTabChangedAt,
    // and stale keys from an old TabStripModel MUST be pruned on rebuild.
    std::unordered_map<uintptr_t, uint8_t> audio_bits;
    audio_bits[0xDEAD] = zan::PackTabAudioBits(true, false);  // stale old-model key
    // Simulate ResetSnapshotGate() clearing cache, then a sidebar-published
    // PushSnapshot() rebuilding live baseline for tab A (muted=2) and tab B
    // (audible=1).
    audio_bits.clear();
    auto build_snapshot = [](const std::vector<std::pair<uintptr_t, uint8_t>>& live_tabs,
                             std::vector<std::pair<uintptr_t, uint8_t>>* out_audio_bits) {
      if (out_audio_bits) {
        *out_audio_bits = live_tabs;
      }
    };
    std::vector<std::pair<uintptr_t, uint8_t>> live;
    build_snapshot(
        {{0x1001, zan::PackTabAudioBits(/*audible=*/false, /*muted=*/true)},
         {0x1002, zan::PackTabAudioBits(/*audible=*/true, /*muted=*/false)}},
        &live);
    zan::ReplaceTabAudioBaseline(audio_bits, live);
    assert(!audio_bits.contains(0xDEAD));
    assert(audio_bits.size() == 2);

    // Non-sidebar BuildSnapshot(nullptr) (e.g. NTP/overlay omnibox) between
    // the last sidebar publish (A=2, B=1) and the delayed M159 kAll callback
    // sees A=0, B=0 live, but MUST NOT overwrite the sidebar's audio baseline.
    build_snapshot(
        {{0x1001, zan::PackTabAudioBits(false, false)},
         {0x1002, zan::PackTabAudioBits(false, false)}},
        /*out_audio_bits=*/nullptr);
    assert(audio_bits[0x1001] == zan::PackTabAudioBits(false, true));
    assert(audio_bits[0x1002] == zan::PackTabAudioBits(true, false));

    // Tab A unmutes (2 -> 0) on first callback -> kFast (16ms), NOT 200ms!
    d.AdvanceTo(3000);
    const bool a_changed =
        zan::UpdateTabAudioBits(audio_bits[0x1001], false, false);
    assert(a_changed);
    d.OnTabChangedAt(/*is_active_or_visible_split=*/false, a_changed);
    assert(d.policy.pending_tier == Tier::kFast && d.timer_fire_ms == 3016);
    d.AdvanceTo(3016);
    assert(d.counters.pushes == 2 || d.counters.pushes == 3);

    // Tab B stops playing (1 -> 0) on first callback -> kFast (16ms), NOT 200ms!
    d.AdvanceTo(4000);
    const bool b_changed =
        zan::UpdateTabAudioBits(audio_bits[0x1002], false, false);
    assert(b_changed);
    d.bg_title_rev = 3;
    d.OnTabChangedAt(/*is_active_or_visible_split=*/false, b_changed);
    assert(d.policy.pending_tier == Tier::kFast && d.timer_fire_ms == 4016);
    d.AdvanceTo(4016);

    // Model rebind to a new model with only tab C (silent): old keys 0x1001/0x1002 pruned.
    std::vector<std::pair<uintptr_t, uint8_t>> new_model_live;
    build_snapshot({{0x2001, zan::PackTabAudioBits(false, false)}},
                   &new_model_live);
    zan::ReplaceTabAudioBaseline(audio_bits, new_model_live);
    assert(audio_bits.size() == 1 && !audio_bits.contains(0x1001) &&
           !audio_bits.contains(0x1002) && audio_bits.contains(0x2001));
  }

  // 1. Idle -> Background(200ms) -> Fast(16ms) preempts and shortens timer.
  {
    FakeSidebarSnapshotDriver d;
    d.AdvanceTo(1000);
    d.bg_title_rev = 1;
    d.OnTabChangedAt(/*is_active_tab=*/false);
    assert(d.timer_running);
    assert(d.policy.pending_tier == Tier::kBackground);
    assert(d.timer_fire_ms == 1200);
    assert(d.counters.pushes == 0);

    d.AdvanceTo(1010);
    d.active_title_rev = 1;
    d.OnTabChangedAt(/*is_active_tab=*/true);
    assert(d.timer_running);
    assert(d.policy.pending_tier == Tier::kFast);
    assert(d.timer_fire_ms == 1026);  // Shortened from 1200 to 1010 + 16.

    d.AdvanceTo(1026);
    assert(!d.timer_running);
    assert(d.policy.pending_tier == Tier::kNone);
    assert(d.counters.pushes == 1);
    assert(d.last_pushed_active_title_rev == 1);
    assert(d.last_pushed_bg_title_rev == 1);
  }

  // 2. Idle -> Fast(16ms) -> Background(200ms) never lengthens or resets 16ms.
  {
    FakeSidebarSnapshotDriver d;
    d.AdvanceTo(1000);
    d.active_title_rev = 1;
    d.OnTabChangedAt(/*is_active_tab=*/true);
    assert(d.timer_fire_ms == 1016);

    d.AdvanceTo(1005);
    d.bg_title_rev = 1;
    d.OnTabChangedAt(/*is_active_tab=*/false);
    assert(d.policy.pending_tier == Tier::kFast);
    assert(d.timer_fire_ms == 1016);  // Unchanged!

    d.AdvanceTo(1016);
    assert(!d.timer_running);
    assert(d.counters.pushes == 1);
    assert(d.last_pushed_active_title_rev == 1);
    assert(d.last_pushed_bg_title_rev == 1);
  }

  // 3. Background -> Background x 100 never resets/starves the 200ms deadline.
  {
    FakeSidebarSnapshotDriver d;
    d.AdvanceTo(0);
    for (int i = 1; i <= 100; ++i) {
      d.AdvanceTo(i * 2 - 2);  // t = 0, 2, 4, ..., 198 ms
      d.bg_title_rev = i;
      d.OnTabChangedAt(/*is_active_tab=*/false);
      assert(d.timer_running);
      assert(d.policy.pending_tier == Tier::kBackground);
      assert(d.timer_fire_ms == 200);
    }
    assert(d.counters.pushes == 0);
    d.AdvanceTo(200);
    assert(!d.timer_running);
    assert(d.counters.pushes == 1);
    assert(d.last_pushed_bg_title_rev == 100);
  }

  // 4. PushNow cancels in-flight Background timer immediately at 0ms.
  {
    FakeSidebarSnapshotDriver d;
    d.AdvanceTo(500);
    d.bg_title_rev = 7;
    d.OnTabChangedAt(/*is_active_tab=*/false);
    assert(d.timer_running && d.policy.pending_tier == Tier::kBackground);

    d.AdvanceTo(505);
    d.active_tab_id = 2;
    d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly, true);
    assert(!d.timer_running);
    assert(d.policy.pending_tier == Tier::kNone);
    assert(d.counters.pushes == 1);
    assert(d.last_pushed_active_tab_id == 2);
    assert(d.last_pushed_bg_title_rev == 7);

    // No stray timer fires at 700ms.
    d.AdvanceTo(800);
    assert(d.counters.pushes == 1);
  }

  // 5. Boundary & overdue preemption WITHOUT draining timer first:
  //    bg@0 (deadline=200) -> fast@183 shortens to 199; fast@184/199/200/201
  //    keep existing timer at 200 (never postpone overdue timer to 217!).
  {
    struct Case {
      int64_t fast_at;
      Act expect_action;
      int64_t expect_deadline;
    };
    const Case cases[] = {
        {183, Act::kArmFast, 199},
        {184, Act::kNoOp, 200},
        {199, Act::kNoOp, 200},
        {200, Act::kNoOp, 200},
        {201, Act::kNoOp, 200},
    };
    for (const auto& c : cases) {
      zan::SidebarSnapshotCoalescePolicy p;
      assert(p.RequestSchedule(Tier::kBackground, 0) == Act::kArmBackground);
      assert(p.pending_deadline_ms == 200);
      assert(p.RequestSchedule(Tier::kFast, c.fast_at) == c.expect_action);
      assert(p.pending_tier == Tier::kFast);
      assert(p.pending_deadline_ms == c.expect_deadline);
    }
  }

  // 6. Extreme int64_t timestamps (INT64_MAX / INT64_MIN) have 0 signed
  //    overflow under UBSan in both RequestSchedule and DecideTabStripChange.
  {
    constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
    constexpr int64_t kMin = std::numeric_limits<int64_t>::min();

    zan::SidebarSnapshotCoalescePolicy p;
    assert(p.RequestSchedule(Tier::kBackground, kMax - 100) ==
           Act::kArmBackground);
    assert(p.pending_deadline_ms == kMax);
    assert(p.RequestSchedule(Tier::kFast, kMax - 100) == Act::kArmFast);
    assert(p.pending_deadline_ms == kMax - 84);

    p.Reset();
    assert(p.RequestSchedule(Tier::kBackground, kMin) == Act::kArmBackground);
    assert(p.pending_deadline_ms == kMin + 200);
    assert(p.RequestSchedule(Tier::kFast, kMin + 10) == Act::kArmFast);
    assert(p.pending_deadline_ms == kMin + 26);

    p.Reset();
    assert(p.RequestSchedule(Tier::kBackground, kMax) == Act::kArmBackground);
    assert(p.RequestSchedule(Tier::kFast, kMin) == Act::kArmFast);
    assert(p.pending_deadline_ms == kMin + 16);

    p.Reset();
    p.RecordPush(kMin);
    assert(p.DecideTabStripChange({
               .change_kind = zan::SidebarTabStripChangeKind::kInserted,
               .remaining_tab_count = 5,
               .now_ms = 100,
           }) == zan::SidebarSnapshotPushAction::kPushNow);
    p.RecordPush(kMax - 5);
    assert(p.DecideTabStripChange({
               .change_kind = zan::SidebarTabStripChangeKind::kInserted,
               .remaining_tab_count = 5,
               .now_ms = kMax,
           }) == zan::SidebarSnapshotPushAction::kScheduleCoalesced);
  }

  // 7. Invalid kNone request fails open to kFast; PopupClosed bypass while
  //    Background timer is pending preserves timer and flushes without dedup.
  {
    zan::SidebarSnapshotCoalescePolicy p;
    assert(p.RequestSchedule(Tier::kNone, 100) == Act::kArmFast);
    assert(p.pending_tier == Tier::kFast);

    FakeSidebarSnapshotDriver d;
    d.AdvanceTo(0);
    d.bg_title_rev = 1;
    d.PushSnapshot();
    assert(d.counters.pushes == 1);

    d.AdvanceTo(10);
    d.bg_title_rev = 2;
    d.OnTabChangedAt(/*is_active_tab=*/false);
    assert(d.timer_running && d.timer_fire_ms == 210);

    d.AdvanceTo(20);
    d.DirectBypassPushSnapshot();
    assert(d.timer_running && d.gate.pending_coalesced && d.policy.HasPending());

    // Revert back to rev=1 before timer fires; must still push (not falsely
    // deduped against pre-bypass rev=1).
    d.AdvanceTo(30);
    d.bg_title_rev = 1;
    d.OnTabChangedAt(/*is_active_tab=*/false);
    d.AdvanceTo(210);
    assert(!d.timer_running);
    assert(d.counters.pushes == 2);
    assert(d.last_pushed_bg_title_rev == 1);
  }
}

void Test50BackgroundTabTitleSoakReducesRateToAtMost5Hz() {
  FakeSidebarSnapshotDriver d;
  d.tab_count = 51;
  d.active_tab_id = 1;
  d.AdvanceTo(0);
  d.PushSnapshot();  // Baseline snapshot before soak.
  const uint64_t baseline_pushes = d.counters.pushes;

  // 50 background tabs each mutate document.title every 500 ms over 10 seconds
  // (staggered every 10 ms => 100 notifications/sec => 1000 events total).
  constexpr int64_t kSoakMs = 10000;
  for (int64_t t = 10; t <= kSoakMs; t += 10) {
    d.AdvanceTo(t);
    ++d.bg_title_rev;
    d.OnTabChangedAt(/*is_active_tab=*/false);
  }
  d.AdvanceTo(kSoakMs + 250);

  const uint64_t soak_pushes = d.counters.pushes - baseline_pushes;
  // 10s at <= 5 Hz => <= 51 pushes (vs ~600 pushes at 60 Hz in S1).
  assert(soak_pushes >= 45 && soak_pushes <= 51);
  assert(!d.timer_running);
  assert(d.last_pushed_bg_title_rev == d.bg_title_rev);
}

void Test10000StepRandomizedInterleavedInvariants() {
  FakeSidebarSnapshotDriver d;
  d.tab_count = 20;
  d.active_tab_id = 1;
  d.AdvanceTo(0);
  d.PushSnapshot();

  std::mt19937_64 rng(0x1822'52'00ULL);
  std::optional<int64_t> dirty_bg_since_ms;
  std::optional<int64_t> dirty_fast_since_ms;
  uint8_t bg_audio_bits = 0;

  auto check_invariants = [&]() {
    assert(d.policy.HasPending() == d.timer_running);
    assert(d.gate.pending_coalesced == d.timer_running);
    if (d.last_pushed_tab_count == d.tab_count &&
        d.last_pushed_active_tab_id == d.active_tab_id &&
        d.last_pushed_active_title_rev == d.active_title_rev &&
        d.last_pushed_bg_title_rev == d.bg_title_rev) {
      dirty_bg_since_ms.reset();
      dirty_fast_since_ms.reset();
    }
    if (dirty_fast_since_ms.has_value()) {
      assert(d.now_ms - *dirty_fast_since_ms <=
             zan::kSidebarSnapshotCoalesceWindowMs);
      assert(d.timer_running);
      assert(d.policy.pending_tier == zan::SidebarSnapshotCoalesceTier::kFast);
    }
    if (dirty_bg_since_ms.has_value()) {
      assert(d.now_ms - *dirty_bg_since_ms <=
             zan::kSidebarBackgroundTabCoalesceWindowMs);
      assert(d.timer_running);
    }
  };

  for (int step = 0; step < 10000; ++step) {
    // Advance clock 1..40 ms, firing timers along the way.
    const int64_t dt = static_cast<int64_t>((rng() % 40) + 1);
    const int64_t target = d.now_ms + dt;
    while (d.timer_running && d.timer_fire_ms <= target) {
      d.AdvanceTo(d.timer_fire_ms);
      check_invariants();
    }
    d.AdvanceTo(target);
    check_invariants();

    const uint64_t op = rng() % 100;
    if (op < 55) {
      // Background tab title change with unchanged audio -> Classify -> kBackground.
      ++d.bg_title_rev;
      if (!dirty_bg_since_ms.has_value()) {
        dirty_bg_since_ms = d.now_ms;
      }
      const bool audio_changed = zan::UpdateTabAudioBits(
          bg_audio_bits, (bg_audio_bits & 1u) != 0, (bg_audio_bits & 2u) != 0);
      assert(!audio_changed);
      d.OnTabChangedAt(/*is_active_or_visible_split=*/false, audio_changed);
    } else if (op < 72) {
      // Active tab or visible split peer change -> Classify -> kFast.
      ++d.active_title_rev;
      if (!dirty_fast_since_ms.has_value()) {
        dirty_fast_since_ms = d.now_ms;
      }
      d.OnTabChangedAt(/*is_active_or_visible_split=*/true, false);
    } else if (op < 82) {
      // M159 background audio/mute transition -> UpdateTabAudioBits + Classify -> kFast.
      ++d.bg_title_rev;
      const bool next_audible =
          (rng() % 2 == 0) ? ((bg_audio_bits & 1u) == 0) : ((bg_audio_bits & 1u) != 0);
      const bool next_muted =
          (next_audible == ((bg_audio_bits & 1u) != 0))
              ? ((bg_audio_bits & 2u) == 0)
              : ((bg_audio_bits & 2u) != 0);
      const bool audio_changed =
          zan::UpdateTabAudioBits(bg_audio_bits, next_audible, next_muted);
      assert(audio_changed);
      if (!dirty_fast_since_ms.has_value()) {
        dirty_fast_since_ms = d.now_ms;
      }
      d.OnTabChangedAt(/*is_active_or_visible_split=*/false, audio_changed);
    } else if (op < 90) {
      // Tab insert or remove (leading edge 0ms, burst 16ms).
      const bool insert = (rng() % 2 == 0) || d.tab_count <= 2;
      d.tab_count += insert ? 1 : -1;
      d.OnTabStripChanged(
          insert ? zan::SidebarTabStripChangeKind::kInserted
                 : zan::SidebarTabStripChangeKind::kRemoved,
          /*active_changed=*/false);
      if (d.last_pushed_tab_count != d.tab_count &&
          !dirty_fast_since_ms.has_value()) {
        dirty_fast_since_ms = d.now_ms;
      }
    } else if (op < 97) {
      // Interactive tab switch (leading edge 0ms, rapid burst 16ms).
      d.active_tab_id = (d.active_tab_id % d.tab_count) + 1;
      d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly, true);
      if (d.last_pushed_active_tab_id != d.active_tab_id &&
          !dirty_fast_since_ms.has_value()) {
        dirty_fast_since_ms = d.now_ms;
      }
    } else {
      // Direct bypass (PopupClosed).
      d.DirectBypassPushSnapshot();
    }
    check_invariants();
  }

  // Drain any pending timer and assert full convergence with zero lost updates.
  d.AdvanceTo(d.now_ms + zan::kSidebarBackgroundTabCoalesceWindowMs + 10);
  check_invariants();
  assert(!d.timer_running);
  assert(d.last_pushed_tab_count == d.tab_count);
  assert(d.last_pushed_active_tab_id == d.active_tab_id);
  assert(d.last_pushed_active_title_rev == d.active_title_rev);
  assert(d.last_pushed_bg_title_rev == d.bg_title_rev);
}

void Test200SelectionBurstCoalescesTo60HzAndConverges() {
  FakeSidebarSnapshotDriver d;
  d.tab_count = 200;
  d.active_tab_id = 1;
  d.AdvanceTo(0);

  // 200 continuous kSelectionOnly switches at 2 ms intervals (total 400 ms).
  for (int i = 1; i <= 200; ++i) {
    d.AdvanceTo(static_cast<int64_t>(i - 1) * 2);
    d.active_tab_id = i;
    d.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly,
                        /*active_changed=*/true);
  }
  d.AdvanceTo(420);
  assert(!d.timer_running);
  assert(d.counters.pushes <= 30);
  assert(d.last_pushed_active_tab_id == 200);

  // Trailing timer flush preserves selection cooldown: a switch 2 ms after a
  // trailing selection flush must coalesce instead of leaking a 0 ms push.
  FakeSidebarSnapshotDriver d2;
  d2.tab_count = 10;
  d2.active_tab_id = 1;
  d2.AdvanceTo(0);
  d2.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly, true);
  assert(d2.counters.pushes == 1);
  d2.AdvanceTo(2);
  d2.active_tab_id = 2;
  d2.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly, true);
  assert(d2.counters.pushes == 1 && d2.timer_running &&
         d2.policy.pending_from_selection_only);
  d2.AdvanceTo(18);
  assert(d2.counters.pushes == 2 && !d2.timer_running);
  d2.AdvanceTo(20);
  d2.active_tab_id = 3;
  d2.OnTabStripChanged(zan::SidebarTabStripChangeKind::kSelectionOnly, true);
  assert(d2.counters.pushes == 2 && d2.timer_running);
  d2.AdvanceTo(36);
  assert(d2.counters.pushes == 3 && d2.last_pushed_active_tab_id == 3);
}

void TestSelectionClockRollbackFailsOpenAndFaviconDeferMatrix() {
  // Clock rollback on kSelectionOnly must fail open to kPushNow.
  zan::SidebarSnapshotCoalescePolicy p;
  p.RecordPush(1000, /*from_selection_only=*/true);
  assert(p.DecideTabStripChange({
             .change_kind = zan::SidebarTabStripChangeKind::kSelectionOnly,
             .active_tab_changed = true,
             .remaining_tab_count = 5,
             .now_ms = 1005,
         }) == zan::SidebarSnapshotPushAction::kScheduleCoalesced);
  assert(p.DecideTabStripChange({
             .change_kind = zan::SidebarTabStripChangeKind::kSelectionOnly,
             .active_tab_changed = true,
             .remaining_tab_count = 5,
             .now_ms = 999,
         }) == zan::SidebarSnapshotPushAction::kPushNow);

  // Exhaustive 2x2 matrix for immediate vs deferred favicon sync on OnTabChangedAt.
  using Kind = zan::SidebarTabChangeKind;
  static_assert(zan::ShouldSyncFaviconImmediatelyOnTabChange(Kind::kAll, true));
  static_assert(!zan::ShouldSyncFaviconImmediatelyOnTabChange(Kind::kAll, false));
  static_assert(!zan::ShouldSyncFaviconImmediatelyOnTabChange(Kind::kLoadingOnly, true));
  static_assert(!zan::ShouldSyncFaviconImmediatelyOnTabChange(Kind::kLoadingOnly, false));

  static_assert(!zan::ShouldDeferFaviconOnTabChange(Kind::kAll, true));
  static_assert(zan::ShouldDeferFaviconOnTabChange(Kind::kAll, false));
  static_assert(!zan::ShouldDeferFaviconOnTabChange(Kind::kLoadingOnly, true));
  static_assert(!zan::ShouldDeferFaviconOnTabChange(Kind::kLoadingOnly, false));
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
  TestDualTierTransitionsAndPreemption();
  Test50BackgroundTabTitleSoakReducesRateToAtMost5Hz();
  Test10000StepRandomizedInterleavedInvariants();
  Test200SelectionBurstCoalescesTo60HzAndConverges();
  TestSelectionClockRollbackFailsOpenAndFaviconDeferMatrix();
  std::cout << "sidebar_snapshot_policy_test: PASS\n";
  return 0;
}
