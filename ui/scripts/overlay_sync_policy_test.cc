// Pure C++20 ASan+UBSan unit tests for warm overlay base-snapshot sync and
// omnibox PostTask generation fencing (`zan_omnibox_policy.h`).

#include <cassert>
#include <cstdint>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_omnibox_policy.h"

namespace {

using zan::OverlayOpenPushMode;
using zan::OverlaySnapshotUpdateKind;
using zan::OverlaySyncState;
using zan::ShouldDeliverOmniboxPostTask;
using zan::ShouldInvalidateOverlayBase;

void TestOmniboxCloseLateCallbackDoesNotDirtyBase() {
  OverlaySyncState sync;
  // Cold open syncs full base snapshot.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kFullSnapshot);
  sync.MarkBaseSynced();

  // While visible, omnibox results forward to the overlay without dirtying base.
  assert(sync.OnSnapshotUpdated(/*overlay_showing=*/true,
                                OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(sync.base_synced);

  // User closes Omnibox (Escape). A late pure-omnibox callback arriving while
  // hidden MUST be ignored and MUST NOT invalidate `base_synced`.
  assert(!ShouldInvalidateOverlayBase(/*overlay_showing=*/false,
                                      OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                 OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(sync.base_synced);

  // Next 10 hot Ctrl+L reopens stay on the ~100 B OverlayDelta fast path.
  for (int i = 0; i < 10; ++i) {
    assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                             /*has_overlay_delta_cap=*/true) ==
           OverlayOpenPushMode::kDeltaOnly);
    // Visible omnibox update while open, then hide + late hidden omnibox update.
    assert(sync.OnSnapshotUpdated(/*overlay_showing=*/true,
                                  OverlaySnapshotUpdateKind::kOmniboxOnly));
    assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                   OverlaySnapshotUpdateKind::kOmniboxOnly));
    assert(sync.base_synced);
  }
}

void TestRealBaseMutationInvalidatesHiddenOverlay() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();

  // Real tab/space/favorite/site-controls mutation while hidden MUST dirty base.
  assert(ShouldInvalidateOverlayBase(/*overlay_showing=*/false,
                                     OverlaySnapshotUpdateKind::kBaseState));
  assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                 OverlaySnapshotUpdateKind::kBaseState));
  assert(!sync.base_synced);

  // A subsequent pure-omnibox update while still hidden MUST NOT re-sync base.
  assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                 OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(!sync.base_synced);

  // Next open MUST push a full snapshot so the overlay never shows stale tabs.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kFullSnapshot);
  sync.MarkBaseSynced();

  // Once resynced, subsequent reopens return to Delta.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kDeltaOnly);
}

void TestPendingSidebarSnapshotForcesFullPush() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/true,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kFullSnapshot);
  // Once flushed, Delta resumes.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kDeltaOnly);
}

void TestCommandBarAndOmniboxInterleavingStaysDelta() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();

  // Command Bar (Ctrl+K) open -> close -> Omnibox (Ctrl+L) open -> omnibox
  // update -> close -> Command Bar (Ctrl+K) open -> Omnibox (Ctrl+L) open:
  // every single warm transition stays Delta when base state did not change.
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
  assert(sync.OnSnapshotUpdated(true, OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(!sync.OnSnapshotUpdated(false, OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
}

void TestLegacyHostWithoutDeltaCapabilityFallsBackToFull() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/false) ==
         OverlayOpenPushMode::kFullSnapshot);
}

void TestVisibleBaseUpdateForwardsAndPreservesSync() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  assert(!ShouldInvalidateOverlayBase(/*overlay_showing=*/true,
                                      OverlaySnapshotUpdateKind::kBaseState));
  assert(sync.OnSnapshotUpdated(/*overlay_showing=*/true,
                                OverlaySnapshotUpdateKind::kBaseState));
  assert(sync.base_synced);
}

void TestResetForcesFullSnapshotOnRecreate() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  sync.Reset();
  assert(!sync.base_synced);
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kFullSnapshot);
}

void TestOmniboxPostTaskGenerationFence() {
  // Active session with matching generation & seq while overlay is visible.
  assert(ShouldDeliverOmniboxPostTask(/*current_generation=*/2,
                                      /*expected_generation=*/2,
                                      /*current_seq=*/5,
                                      /*expected_seq=*/5,
                                      /*overlay_showing=*/true));

  // StopOmniboxSession() bumped generation; even if a subsequent session reuses
  // the same seq=5, the stale PostTask from generation 2 MUST be dropped.
  assert(!ShouldDeliverOmniboxPostTask(/*current_generation=*/3,
                                       /*expected_generation=*/2,
                                       /*current_seq=*/5,
                                       /*expected_seq=*/5,
                                       /*overlay_showing=*/true));

  // Newer query superseded seq within the same generation.
  assert(!ShouldDeliverOmniboxPostTask(/*current_generation=*/2,
                                       /*expected_generation=*/2,
                                       /*current_seq=*/6,
                                       /*expected_seq=*/5,
                                       /*overlay_showing=*/true));

  // Overlay is already hidden (e.g. NTP query or close race): drop before
  // building a snapshot.
  assert(!ShouldDeliverOmniboxPostTask(/*current_generation=*/2,
                                       /*expected_generation=*/2,
                                       /*current_seq=*/5,
                                       /*expected_seq=*/5,
                                       /*overlay_showing=*/false));

  // Zero generation or zero seq is never deliverable.
  assert(!ShouldDeliverOmniboxPostTask(0, 0, 5, 5, true));
  assert(!ShouldDeliverOmniboxPostTask(2, 2, 0, 0, true));
}

void TestWarmHiddenOverlayReclaimDelayBounds() {
  static_assert(zan::kZanHiddenOverlayReclaimDelaySeconds == 120);
  static_assert(zan::kZanHiddenOverlayReclaimDelaySeconds > 30);
  static_assert(zan::kZanHiddenOverlayReclaimDelaySeconds <= 300);
}

}  // namespace

int main() {
  TestOmniboxCloseLateCallbackDoesNotDirtyBase();
  TestRealBaseMutationInvalidatesHiddenOverlay();
  TestPendingSidebarSnapshotForcesFullPush();
  TestCommandBarAndOmniboxInterleavingStaysDelta();
  TestLegacyHostWithoutDeltaCapabilityFallsBackToFull();
  TestVisibleBaseUpdateForwardsAndPreservesSync();
  TestResetForcesFullSnapshotOnRecreate();
  TestOmniboxPostTaskGenerationFence();
  TestWarmHiddenOverlayReclaimDelayBounds();
  std::printf("OVERLAY_SYNC_POLICY_TEST_PASS\n");
  return 0;
}
