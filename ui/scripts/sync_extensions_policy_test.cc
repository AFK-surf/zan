// Offline pure C++20 unit test for Zan Extension list sync policy
// (`zan_sync_extensions_policy.h`): CRX ID & Chrome Web Store admission gates,
// P0 non-user disable reason protection, Apply-vs-Export baseline consistency,
// persisted merge with in-flight local events, external pending protection,
// late CrxInstaller tombstone guard, dropped-install retry, and 513+ success
// backoff release.

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_extensions_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "SYNC_EXTENSIONS_POLICY_FAIL: " << what << "\n";
    std::exit(1);
  }
}

constexpr const char* kExtA = "cjpalhdlnbpafiamejdnhcphjbkeiagm";  // uBlock
constexpr const char* kExtB = "nngceckbapebfimnlniiiahkandclblb";  // Bitwarden
constexpr const char* kExtC = "eimadpbcbfnmbkopoojfekhnkhdbieeh";  // DarkReader
constexpr const char* kExtD = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

std::string MakeValidCrxId(size_t index) {
  std::string id(32, 'a');
  size_t n = index;
  for (size_t i = 0; i < 16 && n > 0; ++i) {
    id[31 - i] = static_cast<char>('a' + (n & 0xFu));
    n >>= 4;
  }
  return id;
}

void TestEligibilityAndCrxIdGates() {
  Check(zan::IsValidCrxExtensionId(kExtA), "valid 32-char a-p CRX ID accepted");
  Check(!zan::IsValidCrxExtensionId(""), "empty ID rejected");
  Check(!zan::IsValidCrxExtensionId("cjpalhdlnbpafiamejdnhcphjbkeiag"),
        "31-char ID rejected");
  Check(!zan::IsValidCrxExtensionId("CJPALHDLNBPafiamejdnhcphjbkeiagm"),
        "uppercase ID rejected");
  Check(!zan::IsValidCrxExtensionId("qjpalhdlnbpafiamejdnhcphjbkeiagm"),
        "char 'q' outside a-p rejected");

  zan::ExtensionSyncEligibilityInput good;
  good.id = kExtA;
  good.is_regular_extension = true;
  good.from_webstore = true;
  good.user_may_modify = true;
  good.chromium_sync_util_allows = true;
  Check(zan::IsUserWebstoreExtensionSyncable(good),
        "regular user Chrome Web Store extension is syncable");

  for (auto mut : {
           +[](zan::ExtensionSyncEligibilityInput& x) { x.from_webstore = false; },
           +[](zan::ExtensionSyncEligibilityInput& x) { x.is_component = true; },
           +[](zan::ExtensionSyncEligibilityInput& x) { x.is_unpacked_or_command_line = true; },
           +[](zan::ExtensionSyncEligibilityInput& x) { x.is_policy_managed = true; },
           +[](zan::ExtensionSyncEligibilityInput& x) { x.is_external = true; },
           +[](zan::ExtensionSyncEligibilityInput& x) { x.is_regular_extension = false; },
           +[](zan::ExtensionSyncEligibilityInput& x) { x.user_may_modify = false; },
           +[](zan::ExtensionSyncEligibilityInput& x) { x.chromium_sync_util_allows = false; },
       }) {
    auto bad = good;
    mut(bad);
    Check(!zan::IsUserWebstoreExtensionSyncable(bad),
          "disallowed extension attribute rejected");
  }
}

void TestP0NonUserDisableReasonProtection() {
  Check(zan::PlanRemoteEnableAction(true, false, false) ==
            zan::RemoteEnableAction::kEnableExtension,
        "user-only disabled extension can be enabled");
  Check(zan::PlanRemoteEnableAction(true, true, false) ==
            zan::RemoteEnableAction::kRemoveUserDisableReasonOnly,
        "permissions-increase + user-disabled only removes user disable reason");
  Check(zan::PlanRemoteEnableAction(false, true, false) ==
            zan::RemoteEnableAction::kNoOp,
        "permissions-increase-only disabled extension is never force-enabled");
  Check(zan::PlanRemoteEnableAction(false, false, true) ==
            zan::RemoteEnableAction::kNoOp,
        "already enabled extension is a no-op");
}

void TestApplyVsExportBaselineConsistencyAndInFlightMerge() {
  // R3-2: First-install baseline is consistent whether Export or Apply runs
  // first, and never uses now_ms (auto-update does not override tombstones).
  const std::vector<zan::LocalExtensionSnapshot> local = {
      {kExtA, true, true, /*first_install_ms=*/0},
      {kExtB, true, true, /*first_install_ms=*/1700000001000LL},
  };
  const std::vector<zan::SyncExtensionEntry> remote_tombs = {
      {kExtA, false, 1700000050000LL, 1700000050000LL},
      {kExtB, false, 1700000050000LL, 1700000050000LL},
  };

  // Path 1: Export first, then Apply.
  zan::SyncExtensionLocalTracker t_export_first;
  t_export_first.BuildExportDoc(local, 1700000099000LL);
  const auto p1 = zan::ComputeExtensionSyncPlan(local, t_export_first, remote_tombs);

  // Path 2: Apply first (after EnsureLocalBaselines).
  zan::SyncExtensionLocalTracker t_apply_first;
  Check(t_apply_first.EnsureLocalBaselines(local, 1700000099000LL),
        "EnsureLocalBaselines reports newly initialized baselines");
  Check(!t_apply_first.EnsureLocalBaselines(local, 1700000100000LL),
        "second EnsureLocalBaselines is idempotent");
  const auto p2 = zan::ComputeExtensionSyncPlan(local, t_apply_first, remote_tombs);
  Check(p1.to_uninstall.size() == 2 && p2.to_uninstall.size() == 2,
        "Export-first and Apply-first produce identical uninstall plans");

  // R3-1: Merging persisted disk state preserves newer in-flight local events.
  zan::SyncExtensionLocalTracker loading;
  loading.RecordInstalledOrStateChanged(kExtA, false, 1700000080000LL);
  loading.MergePersistedEntries(
      {{kExtA, true, 1700000010000LL, 0},
       {kExtC, false, 1700000020000LL, 1700000020000LL}},
      1700000090000LL);
  Check(!loading.live_entries[kExtA].enabled &&
            loading.live_entries[kExtA].updated_at_ms == 1700000080000LL,
        "in-flight local event beats older persisted disk state on merge");
  Check(loading.tombstones.contains(kExtC) &&
            loading.tombstones[kExtC].deleted_at_ms == 1700000020000LL,
        "persisted tombstone for other ID restored on merge");
}

void TestExternalPendingProtectionLateInstallAndDroppedRetry() {
  // R3-3a: External/policy pending install NOT owned by this adapter must NOT
  // be cancelled when a remote tombstone arrives.
  zan::SyncExtensionLocalTracker tracker;
  const zan::SyncExtensionEntry remote_tomb{kExtD, false, 4000, 4000};
  const auto ext_plan = zan::ComputeExtensionSyncPlan(
      {}, tracker, {remote_tomb}, /*already_pending_ids=*/{kExtD});
  Check(ext_plan.to_cancel_pending_install.empty(),
        "external/policy pending install is never cancelled by sync");

  // Owned pending install IS cancelled by a strictly newer remote tombstone.
  tracker.RecordPendingInstallQueued({kExtD, true, 2000, 0});
  const auto owned_plan = zan::ComputeExtensionSyncPlan(
      {}, tracker, {remote_tomb}, /*already_pending_ids=*/{kExtD});
  Check(owned_plan.to_cancel_pending_install.size() == 1 &&
            owned_plan.to_cancel_pending_install[0].id == kExtD,
        "adapter-owned pending install is cancelled by newer tombstone");

  // R3-3b: Keeping tombstone intent in `pending_remote_intents` catches a late
  // CrxInstaller completion even after PendingExtensionManager::Remove().
  tracker.RecordPendingInstallCancelled(remote_tomb, 10000);
  tracker.ReconcileDroppedPendingInstalls({}, {});
  Check(tracker.HasPendingRemoteIntent(kExtD),
        "deleted tombstone intent retained after Remove() for late CrxInstaller");
  const auto late_plan = tracker.PlanPendingInstallCompletion(kExtD);
  Check(late_plan.action == zan::PendingInstallCompletionAction::kUninstallSync,
        "late CrxInstaller completion triggers sync uninstall");

  // R3-4: Disabled pending intent stays kDisableUserAction across both
  // OnExtensionLoaded and OnExtensionInstalled (never re-enabled as kKeepEnabled).
  zan::SyncExtensionLocalTracker dis_tracker;
  dis_tracker.RecordPendingInstallQueued({kExtC, true, 2000, 0});
  dis_tracker.UpdatePendingRemoteIntent({kExtC, false, 2500, 0});
  Check(dis_tracker.PlanPendingInstallCompletion(kExtC).action ==
            zan::PendingInstallCompletionAction::kDisableUserAction,
        "disabled pending intent stays kDisableUserAction across Loaded+Installed");

  // R3-3c: Dropped live pending install (Chromium rejected without callback)
  // is cleared on next sync so a newer remote version can retry.
  zan::SyncExtensionLocalTracker retry_tracker;
  retry_tracker.RecordPendingInstallQueued({kExtB, true, 2000, 0});
  retry_tracker.ReconcileDroppedPendingInstalls(/*installed_ids=*/{},
                                                /*pending_ids=*/{});
  Check(!retry_tracker.HasPendingRemoteIntent(kExtB),
        "dropped live pending intent cleared when absent from registry & pending");
  Check(zan::ComputeExtensionSyncPlan({}, retry_tracker, {{kExtB, true, 2000, 0}})
            .to_install_from_webstore.empty(),
        "same failed version still backed off");
  Check(zan::ComputeExtensionSyncPlan({}, retry_tracker, {{kExtB, true, 2500, 0}})
            .to_install_from_webstore.size() == 1,
        "newer remote version retries after dropped install cleanup");

  // R3-3d: 513+ successful installs release their backoff slots and never
  // exhaust the 512 failure-backoff table.
  zan::SyncExtensionLocalTracker success_tracker;
  for (size_t i = 0; i < 520; ++i) {
    const std::string id = MakeValidCrxId(i);
    const zan::SyncExtensionEntry e{id, true, 3000, 0};
    success_tracker.RecordPendingInstallQueued(e);
    success_tracker.RecordRemoteApplied(e, 3100);
    success_tracker.ClearPendingRemoteIntent(id);
  }
  Check(success_tracker.attempted_install_ts.empty(),
        "520 successful installs free all failure-backoff slots");
  Check(!success_tracker.ShouldSkipInstallAttempt(MakeValidCrxId(521), 3000),
        "521st install is not blocked after 520 successes");
}

void TestTombstoneBoundsAndFailureCapOver512() {
  zan::SyncExtensionLocalTracker tracker;
  const int64_t t0 = 1700000000000LL;
  for (size_t i = 0; i < 520; ++i) {
    tracker.RecordUninstalled(MakeValidCrxId(i), t0 + static_cast<int64_t>(i));
  }
  Check(tracker.tombstones.size() == zan::kSyncMaxTombstonesPerCollection,
        "tombstones bounded at 500");
  tracker.PruneTombstones(t0 + zan::kSyncTombstoneRetentionMs + 100000LL);
  Check(tracker.tombstones.empty(), "expired tombstones (>30d) pruned");

  zan::SyncExtensionLocalTracker fail_tracker;
  for (size_t i = 0; i < 520; ++i) {
    const std::string id = MakeValidCrxId(i);
    fail_tracker.RecordPendingInstallQueued({id, true, 3000, 0});
    fail_tracker.ClearPendingRemoteIntent(id);
  }
  Check(fail_tracker.attempted_install_ts.size() ==
            zan::kSyncMaxAttemptedExtensionInstalls,
        "failing installs hard-capped at 512 without FIFO eviction");
  Check(fail_tracker.ShouldSkipInstallAttempt(MakeValidCrxId(0), 3000) &&
            fail_tracker.ShouldSkipInstallAttempt(MakeValidCrxId(519), 3000),
        "both oldest and >512th failing IDs stay backed off (zero loop)");
}

void TestR4MonotonicMergeTakeoverBoundedCancelAndStaleTombstone() {
  // R4-1: Clock rollback during async disk load still monotonically bumps
  // in-memory local events above the persisted disk timestamp.
  zan::SyncExtensionLocalTracker load_tracker;
  load_tracker.RecordInstalledOrStateChanged(kExtA, false, 1500);
  load_tracker.MergePersistedEntries({{kExtA, true, 5000, 0}}, 6000);
  Check(load_tracker.live_entries.contains(kExtA) &&
            !load_tracker.live_entries[kExtA].enabled &&
            load_tracker.live_entries[kExtA].updated_at_ms == 5001,
        "in-memory local toggle during load bumps monotonically above disk ts");

  // R4-2: Pending install taken over by policy/external is not owned by sync.
  Check(zan::IsPendingInstallOwnedBySync(true, true),
        "sync + kInternal pending install is owned by sync");
  Check(!zan::IsPendingInstallOwnedBySync(false, true) &&
            !zan::IsPendingInstallOwnedBySync(true, false),
        "policy/external takeover pending install is never owned by sync");

  // R4-3a: Cancel guard expires after bounded 15s window so later user manual
  // reinstall is NOT mistakenly uninstalled.
  zan::SyncExtensionLocalTracker cancel_tracker;
  cancel_tracker.RecordPendingInstallCancelled({kExtD, false, 4000, 4000}, 10000);
  Check(cancel_tracker.HasActiveCancelGuard(kExtD, 10000 + 5000),
        "cancel guard active within 15s window");
  cancel_tracker.PruneExpiredCancelGuards(10000 + zan::kSyncCancelGuardWindowMs);
  Check(!cancel_tracker.HasPendingRemoteIntent(kExtD),
        "cancel guard cleared after 15s window so later user install survives");

  // R4-3b: Newer live entry after cancel guard immediately schedules install
  // on the very first Apply (does not wait for a second Apply).
  zan::SyncExtensionLocalTracker requeue_tracker;
  requeue_tracker.RecordPendingInstallCancelled({kExtD, false, 4000, 4000}, 10000);
  const auto req_plan = zan::ComputeExtensionSyncPlan(
      {}, requeue_tracker, {{kExtD, true, 5000, 0}});
  Check(req_plan.to_install_from_webstore.size() == 1 &&
            req_plan.to_install_from_webstore[0].id == kExtD,
        "newer live entry after cancel guard schedules install on first Apply");

  // R4-3c: Stale remote tombstone @200 against in-flight live @400 neither
  // cancels nor commits stale tombstone into already_converged_entries.
  zan::SyncExtensionLocalTracker inflight_tracker;
  inflight_tracker.RecordPendingInstallQueued({kExtC, true, 400, 0});
  const auto stale_plan = zan::ComputeExtensionSyncPlan(
      {}, inflight_tracker, {{kExtC, false, 200, 200}}, {kExtC});
  Check(stale_plan.to_cancel_pending_install.empty() &&
            stale_plan.already_converged_entries.empty(),
        "stale tombstone @200 vs in-flight live @400 is completely ignored");
}

void TestR5EqualTsCancelLwwDisableAndAsyncGeneration() {
  // R5-2: Equal-timestamp live@100 vs tomb@100 enters to_cancel_pending_install
  // (tombstone wins LWW tie) and never leaves a deadline==0 permanent entry.
  zan::SyncExtensionLocalTracker tie_tracker;
  tie_tracker.RecordPendingInstallQueued({kExtA, true, 100, 0});
  const zan::SyncExtensionEntry tie_tomb{kExtA, false, 100, 100};
  const auto tie_plan = zan::ComputeExtensionSyncPlan({}, tie_tracker, {tie_tomb}, {kExtA});
  Check(tie_plan.to_cancel_pending_install.size() == 1 &&
            tie_plan.to_cancel_pending_install[0].id == kExtA,
        "equal-timestamp tomb@100 cancels live@100 pending install");
  Check(!tie_tracker.UpdatePendingRemoteIntent(tie_tomb),
        "UpdatePendingRemoteIntent never inserts unbounded deleted tombstone");
  tie_tracker.RecordPendingInstallCancelled(tie_tomb, 5000);
  tie_tracker.PruneExpiredCancelGuards(5000 + zan::kSyncCancelGuardWindowMs);
  Check(!tie_tracker.HasPendingRemoteIntent(kExtA),
        "equal-ts cancel guard expires cleanly after 15s window");

  // R5-3: LWW loser false@150 does not update live@300 pending intent;
  // ReconcileDroppedPendingInstalls returns dropped IDs for pre-disable rollback.
  zan::SyncExtensionLocalTracker lww_tracker;
  lww_tracker.RecordPendingInstallQueued({kExtB, true, 300, 0});
  Check(!lww_tracker.UpdatePendingRemoteIntent({kExtB, false, 150, 0}),
        "LWW loser false@150 does not update live@300 pending intent");
  Check(lww_tracker.UpdatePendingRemoteIntent({kExtB, false, 350, 0}),
        "LWW winner false@350 updates live@300 pending intent");
  const auto dropped = lww_tracker.ReconcileDroppedPendingInstalls({}, {});
  Check(dropped.size() == 1 && dropped[0] == kExtB,
        "ReconcileDroppedPendingInstalls reports dropped ID for rollback");

  // R5-4: Async disable @150 is rejected once tracker has newer @400 record.
  zan::SyncExtensionLocalTracker gen_tracker;
  gen_tracker.RecordRemoteApplied({kExtC, true, 400, 0}, 500);
  Check(gen_tracker.HasNewerRecordedEntry(kExtC, 150),
        "stale async disable @150 detected against newer @400 entry");
  Check(!gen_tracker.HasNewerRecordedEntry(kExtC, 400),
        "current @400 generation allowed");
}

void TestR6CancelGuardTombstoneRefreshAndNoDowngrade() {
  // live@100 -> tomb@200 cancel (deadline=25000) -> tomb@400 refreshes guard
  // without extending deadline -> live@300 stays blocked & keeps guard ->
  // late uninstall cannot downgrade recorded tomb@400 back to @200.
  zan::SyncExtensionLocalTracker t;
  t.RecordPendingInstallQueued({kExtA, true, 100, 0});
  const zan::SyncExtensionEntry tomb200{kExtA, false, 200, 200};
  const zan::SyncExtensionEntry tomb400{kExtA, false, 400, 400};
  t.RecordPendingInstallCancelled(tomb200, 10000);  // deadline = 25000
  t.RecordRemoteApplied(tomb200, 10000);
  Check(t.pending_cancel_deadline_ms[kExtA] == 25000,
        "initial cancel deadline is 25000");

  // Newer tomb@400 refreshes cancel guard timestamp to 400 without extending deadline.
  Check(!t.UpdatePendingRemoteIntent(tomb400),
        "UpdatePendingRemoteIntent refreshes deleted guard without toggle");
  t.RecordRemoteApplied(tomb400, 12000);
  Check(t.pending_remote_intents[kExtA].deleted_at_ms == 400 &&
            t.pending_cancel_deadline_ms[kExtA] == 25000,
        "cancel guard refreshed to @400 while preserving original deadline 25000");

  // Older live@300 is blocked and does NOT clear the @400 cancel guard.
  const zan::SyncExtensionEntry live300{kExtA, true, 300, 0};
  const auto plan300 = zan::ComputeExtensionSyncPlan({}, t, {live300});
  Check(plan300.to_install_from_webstore.empty(),
        "live@300 is blocked by @400 cancel guard");
  Check(!t.UpdatePendingRemoteIntent(live300) && t.HasActiveCancelGuard(kExtA, 15000),
        "live@300 does not clear @400 cancel guard");

  // Late uninstall with stale tomb@200 must never downgrade recorded tomb@400.
  t.RecordRemoteApplied(tomb200, 16000);
  Check(t.tombstones.at(kExtA).deleted_at_ms == 400,
        "RecordRemoteApplied refuses to downgrade tomb@400 back to @200");

  // Guard still expires at original deadline 25000 (not extended by tomb@400).
  t.PruneExpiredCancelGuards(25000);
  Check(!t.HasPendingRemoteIntent(kExtA),
        "cancel guard expires at original deadline 25000");
}

}  // namespace

int main() {
  TestEligibilityAndCrxIdGates();
  TestP0NonUserDisableReasonProtection();
  TestApplyVsExportBaselineConsistencyAndInFlightMerge();
  TestExternalPendingProtectionLateInstallAndDroppedRetry();
  TestTombstoneBoundsAndFailureCapOver512();
  TestR4MonotonicMergeTakeoverBoundedCancelAndStaleTombstone();
  TestR5EqualTsCancelLwwDisableAndAsyncGeneration();
  TestR6CancelGuardTombstoneRefreshAndNoDowngrade();
  std::cout << "SYNC_EXTENSIONS_POLICY_OK (" << g_checks << " checks)\n";
  return 0;
}
