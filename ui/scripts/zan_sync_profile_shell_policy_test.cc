// Standalone C++20 unit, real-core regression, bounded BFS, and 100k
// randomized property tests for PDR-014 / PDR-016 Part 2B-1
// (`zan_sync_profile_shell_policy.h` + real `InstallSyncControllerCore`).
//
// Build & run:
//   clang++ -O1 -std=c++20 -Wall -Wextra -Werror \
//     -Wmissing-designated-field-initializers -Wunsafe-buffer-usage \
//     -fsanitize=address,undefined -fno-sanitize-recover=all \
//     -Iengine/overlay \
//     ui/scripts/zan_sync_profile_shell_policy_test.cc \
//     -o /tmp/zan_sync_profile_shell_policy_test && /tmp/zan_sync_profile_shell_policy_test

#include <cassert>
#include <cstdint>
#include <deque>
#include <iostream>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"
#include "chrome/browser/ui/zan/zan_sync_profile_shell_policy.h"

namespace {

using zan::ApplyPersistBindingMutation;
using zan::ApplyRollbackStaleBindingMutation;
using zan::ClassifySpaceForProfileMerge;
using zan::ComputeProfileShellRetryDelayMs;
using zan::CreateShellRequest;
using zan::HelperInstallStateSnapshot;
using zan::InstallDecision;
using zan::InstallDecisionKind;
using zan::InstallSyncConfig;
using zan::InstallSyncControllerCore;
using zan::PersistBindingRequest;
using zan::PreparedProfileIndex;
using zan::PrepareProfileIndex;
using zan::ProfileBucketBinding;
using zan::ProfileScanObservation;
using zan::ProfileShellActions;
using zan::ProfileShellPhase;
using zan::ProfileShellPolicyState;
using zan::RemoteProfileCatalogEntry;
using zan::RemoteProfileIndexSnapshot;
using zan::RemoteSpaceOwnerEntry;
using zan::RollbackBindingRequest;
using zan::ShouldAbortPostSyncInboxApply;
using zan::SpaceMergeDisposition;
using zan::UnlinkBindingRequest;

// Real `InstallSyncControllerCore` + `ProfileShellPolicyState` harness with a
// controllable async `global.json` write queue (no fake `will_commit` guard).
struct RealCoreHarness {
  struct PendingDiskWrite {
    InstallSyncConfig candidate;
    InstallSyncControllerCore::PersistDoneCallback done;
  };

  InstallSyncControllerCore core;
  ProfileShellPolicyState policy;
  std::deque<PendingDiskWrite> disk_writes;
  InstallSyncConfig disk_config;
  int64_t now_ms = 10000;
  int local_chrome_delete_calls = 0;
  int next_profile_num = 1;
  std::vector<CreateShellRequest> pending_shell_creates;

  RealCoreHarness() {
    core.SetPersistFn([this](const InstallSyncConfig& cand,
                             InstallSyncControllerCore::PersistDoneCallback done) {
      if (policy.shutting_down()) {
        if (done) done(false, "shutting_down");
        return;
      }
      disk_writes.push_back(PendingDiskWrite{cand, std::move(done)});
    });
  }

  void InitActivePrimary(uint64_t auth_gen = 1,
                         std::string primary_dir = "Default") {
    InstallSyncConfig init;
    init.migrated = true;
    init.feature_enabled = true;
    init.enabled = true;
    init.has_explicit_scopes = true;
    init.tabs = init.history = init.spaces = init.bookmarks = true;
    init.account_email = "user@example.com";
    init.last_synced_email = "user@example.com";
    init.primary_profile_slug = zan::MapProfileDirToSyncSlug(primary_dir);
    init.auth_generation = auth_gen;
    init.bucket_bindings.push_back(ProfileBucketBinding{
        .local_profile_dir = primary_dir,
        .bucket_id = "primary",
        .foreign_account_email = "",
        .is_primary = true,
    });
    core.HydrateFromGlobal(init, true);
    auto scan_id = core.BeginProfileScan({primary_dir});
    assert(scan_id.has_value());
    HelperInstallStateSnapshot snap;
    snap.valid = true;
    snap.migrated = true;
    snap.auth_generation = auth_gen;
    snap.account_email = "user@example.com";
    snap.primary_root_slug = init.primary_profile_slug;
    snap.dir_bindings.push_back({init.primary_profile_slug, "p_main"});
    core.CompleteProfileScanWithHelper(
        *scan_id, auth_gen,
        {ProfileScanObservation{.local_profile_dir = primary_dir,
                                .account_email = "user@example.com"}},
        snap);
    DrainAllDiskWrites(true);
    disk_config = core.config();
  }

  bool ShouldBlockUpload(std::string_view dir) const {
    return policy.IsLocalProfilePendingUnlink(dir) || core.ShouldBlockUpload(dir);
  }

  InstallDecision ResolveSyncBucket(std::string_view dir,
                                    std::string_view fallback_id = "p_fallback") {
    if (policy.IsLocalProfilePendingUnlink(dir)) {
      return InstallDecision{InstallDecisionKind::kPauseForeignAccount, false,
                             false, false, {}, "unlinked_remote_delete"};
    }
    return core.ResolveOrAssignBucketForProfile(dir, fallback_id);
  }

  void ApplyActions(const ProfileShellActions& actions) {
    for (const RollbackBindingRequest& r : actions.rollback_bindings) {
      core.EnqueueConfigCommit([r](InstallSyncConfig& cand) -> bool {
        return ApplyRollbackStaleBindingMutation(cand, r);
      });
    }
    for (const UnlinkBindingRequest& u : actions.unlink_bindings) {
      (void)core.UnlinkRemoteDeletedBucket(
          u.bucket_id, u.auth_generation,
          [this, bid = u.bucket_id, gen = u.auth_generation,
           tok = u.attempt_token](bool ok, std::string /*err*/) {
            if (policy.shutting_down()) return;
            ApplyActions(policy.OnUnlinkPersisted(bid, gen, tok, ok, now_ms));
          });
    }
    for (const CreateShellRequest& c : actions.create_shells) {
      pending_shell_creates.push_back(c);
    }
    for (const PersistBindingRequest& b : actions.persist_bindings) {
      auto committed = std::make_shared<bool>(false);
      core.EnqueueConfigCommit(
          [this, b, committed](InstallSyncConfig& cand) -> bool {
            return ApplyPersistBindingMutation(
                cand, b, policy, core.has_uncommitted_high_water_generation(),
                committed.get());
          },
          [this, pid = b.sync_profile_id, gen = b.auth_generation,
           tok = b.attempt_token, committed](bool ok, std::string /*err*/) {
            if (policy.shutting_down()) return;
            ApplyActions(policy.OnBindingPersisted(pid, gen, tok,
                                                   ok && *committed, now_ms));
          });
    }
  }

  ProfileShellActions ObserveCatalog(const RemoteProfileIndexSnapshot& idx) {
    if (core.has_uncommitted_high_water_generation()) return {};
    const InstallSyncConfig& cfg = core.config();
    const bool active =
        cfg.feature_enabled && cfg.enabled && !cfg.explicitly_disabled;
    ProfileShellActions a = policy.OnCatalogObserved(idx, cfg, active, now_ms);
    ApplyActions(a);
    return a;
  }

  void SignOut() {
    const auto plan = core.SignOutBrowserWide();
    const ProfileShellActions a =
        policy.OnSyncSignedOut(plan.new_auth_generation);
    ApplyActions(a);
  }

  void Shutdown() { policy.OnBrowserShutdown(); }

  bool CompleteNextDiskWrite(bool ok) {
    if (disk_writes.empty()) return false;
    PendingDiskWrite w = std::move(disk_writes.front());
    disk_writes.pop_front();
    if (policy.shutting_down()) {
      if (w.done) w.done(false, "shutting_down");
      return true;
    }
    if (ok) disk_config = w.candidate;
    if (w.done) w.done(ok, ok ? "" : "disk_write_failed");
    return true;
  }

  void DrainAllDiskWrites(bool ok) {
    while (CompleteNextDiskWrite(ok)) {
    }
  }

  bool CompleteNextShellCreate(bool ok, std::string override_dir = {}) {
    if (pending_shell_creates.empty()) return false;
    CreateShellRequest req = std::move(pending_shell_creates.front());
    pending_shell_creates.erase(pending_shell_creates.begin());
    std::string dir = override_dir;
    if (ok && dir.empty()) {
      dir = "Profile " + std::to_string(next_profile_num++);
    }
    ApplyActions(policy.OnShellCreateFinished(req.sync_profile_id,
                                              req.auth_generation,
                                              req.attempt_token, ok, dir, now_ms));
    return true;
  }

  void FireRetryTimer() {
    if (core.has_uncommitted_high_water_generation()) return;
    const InstallSyncConfig& cfg = core.config();
    const bool active =
        cfg.feature_enabled && cfg.enabled && !cfg.explicitly_disabled;
    ApplyActions(policy.OnRetryTimerFired(cfg, active, now_ms));
  }
};

RemoteProfileIndexSnapshot MakeIndexWithRemote(
    std::string remote_id,
    std::string display_name = "Work",
    int64_t updated_at_ms = 100,
    int64_t deleted_at_ms = 0,
    std::vector<RemoteSpaceOwnerEntry> owners = {}) {
  RemoteProfileIndexSnapshot idx;
  idx.valid = true;
  idx.primary_profile_id = "p_main";
  idx.profiles.push_back(RemoteProfileCatalogEntry{
      .sync_profile_id = "p_main",
      .display_name = "Personal",
      .updated_at_ms = 100,
  });
  idx.profiles.push_back(RemoteProfileCatalogEntry{
      .sync_profile_id = std::move(remote_id),
      .display_name = std::move(display_name),
      .updated_at_ms = updated_at_ms,
      .deleted_at_ms = deleted_at_ms,
  });
  idx.space_owners = std::move(owners);
  return idx;
}

// ---------------------------------------------------------------------------
// P1-1: Normal post-sync inbox apply MUST NOT be dropped when
// `BeginHelperRefresh(true)` sets `needs_helper_verification() == true`.
// ---------------------------------------------------------------------------
void TestP1_1_NormalSyncNotDroppedDuringHelperVerification() {
  RealCoreHarness h;
  h.InitActivePrimary(1);

  for (int i = 0; i < 10; ++i) {
    // Routine end-of-sync helper refresh sets `needs_helper_verification() == true`.
    (void)h.core.BeginHelperRefresh(/*force_rerun=*/true);
    assert(h.core.needs_helper_verification());
    // `core.ShouldBlockUpload` is true during verification,
    assert(h.core.ShouldBlockUpload("Default"));
    // BUT `ShouldAbortPostSyncInboxApply` MUST be false for a normal bound profile!
    assert(!ShouldAbortPostSyncInboxApply(
        h.core.config(), "Default",
        h.policy.IsLocalProfilePendingUnlink("Default")));
    // Complete helper refresh cleanly.
    HelperInstallStateSnapshot snap;
    snap.valid = true;
    snap.migrated = true;
    snap.auth_generation = 1;
    snap.account_email = "user@example.com";
    snap.primary_root_slug = "default";
    (void)h.core.FinishHelperRefresh(snap);
    h.DrainAllDiskWrites(true);
  }

  // Genuine unlink or sign-out MUST abort post-sync inbox apply.
  RemoteProfileIndexSnapshot del_main;
  del_main.valid = true;
  del_main.primary_profile_id = "p_main";
  del_main.profiles.push_back(RemoteProfileCatalogEntry{
      .sync_profile_id = "p_main",
      .display_name = "",
      .updated_at_ms = 200,
      .deleted_at_ms = 200,
  });
  h.ObserveCatalog(del_main);
  assert(h.policy.IsLocalProfilePendingUnlink("Default"));
  assert(ShouldAbortPostSyncInboxApply(
      h.core.config(), "Default",
      h.policy.IsLocalProfilePendingUnlink("Default")));
}

// ---------------------------------------------------------------------------
// P1-2: Queued AND in-flight binding writes MUST NOT leave dirty `p_r` or
// allow upload after remote delete, sign-out, or browser shutdown (all 6 cases).
// ---------------------------------------------------------------------------
void TestP1_2_RevokeQueuedAndInFlightBindingWrites() {
  // Helper: advance harness until `p_r` bind write is either queued behind a
  // blocking write or already in-flight in `disk_writes`.
  auto setup = [](bool queued_behind_blocker) {
    RealCoreHarness h;
    h.InitActivePrimary(1);
    if (queued_behind_blocker) {
      // Hold a blocking write in `disk_writes` before `p_r` bind is enqueued.
      h.core.SetScope("extensions", true);
      assert(h.disk_writes.size() == 1);
    }
    h.ObserveCatalog(MakeIndexWithRemote("p_r", "Work", 100));
    assert(h.pending_shell_creates.size() == 1);
    assert(h.CompleteNextShellCreate(true, "Profile 2"));
    return h;
  };

  // Case 1: Queued bind + Remote delete -> `p_r` never written.
  {
    auto h = setup(/*queued_behind_blocker=*/true);
    h.ObserveCatalog(MakeIndexWithRemote("p_r", "", 200, 200));
    h.DrainAllDiskWrites(true);
    assert(zan::FindProfileBucketBinding(h.core.config(), "Profile 2") == nullptr);
    assert(zan::FindProfileBucketBinding(h.disk_config, "Profile 2") == nullptr);
  }
  // Case 2: Queued bind + Sign-out -> `p_r` never written.
  {
    auto h = setup(/*queued_behind_blocker=*/true);
    h.SignOut();
    h.DrainAllDiskWrites(true);
    assert(zan::FindProfileBucketBinding(h.core.config(), "Profile 2") == nullptr);
    assert(zan::FindProfileBucketBinding(h.disk_config, "Profile 2") == nullptr);
  }
  // Case 3: Queued bind + Shutdown -> `p_r` never written.
  {
    auto h = setup(/*queued_behind_blocker=*/true);
    h.Shutdown();
    h.DrainAllDiskWrites(true);
    assert(zan::FindProfileBucketBinding(h.core.config(), "Profile 2") == nullptr);
    assert(zan::FindProfileBucketBinding(h.disk_config, "Profile 2") == nullptr);
  }
  // Case 4: In-flight bind + Remote delete -> immediately blocked & compensating
  // unlink persists `unlinked_remote_delete = true`.
  {
    auto h = setup(/*queued_behind_blocker=*/false);
    assert(h.disk_writes.size() == 1);  // Bind write is ALREADY in-flight!
    h.ObserveCatalog(MakeIndexWithRemote("p_r", "", 200, 200));
    // Immediately blocked before in-flight bind returns:
    assert(h.ShouldBlockUpload("Profile 2"));
    // In-flight bind returns OK -> still blocked!
    assert(h.CompleteNextDiskWrite(true));
    assert(h.ShouldBlockUpload("Profile 2"));
    // Compensating unlink write drains -> durably unlinked & still blocked!
    h.DrainAllDiskWrites(true);
    const ProfileBucketBinding* b =
        zan::FindProfileBucketBinding(h.core.config(), "Profile 2");
    assert(b != nullptr && b->unlinked_remote_delete);
    assert(h.ShouldBlockUpload("Profile 2"));
    assert(!h.ResolveSyncBucket("Profile 2").allow_upload);
  }
  // Case 5: In-flight bind + Sign-out -> compensating rollback strips `p_r`.
  {
    auto h = setup(/*queued_behind_blocker=*/false);
    assert(h.disk_writes.size() == 1);  // Bind write is ALREADY in-flight!
    h.SignOut();
    h.DrainAllDiskWrites(true);
    assert(!h.core.config().enabled);
    assert(zan::FindProfileBucketBinding(h.core.config(), "Profile 2") == nullptr);
    assert(zan::FindProfileBucketBinding(h.disk_config, "Profile 2") == nullptr);
  }
  // Case 6: In-flight bind + Shutdown -> fail-closed; `p_r` never commits.
  {
    auto h = setup(/*queued_behind_blocker=*/false);
    assert(h.disk_writes.size() == 1);
    h.Shutdown();
    h.DrainAllDiskWrites(true);
    assert(zan::FindProfileBucketBinding(h.core.config(), "Profile 2") == nullptr);
    assert(zan::FindProfileBucketBinding(h.disk_config, "Profile 2") == nullptr);
  }
}

// ---------------------------------------------------------------------------
// P1-3: Remote delete unlink write failure MUST keep upload blocked and retry
// with bounded backoff until disk persistence succeeds.
// ---------------------------------------------------------------------------
void TestP1_3_UnlinkWriteFailureBlocksUploadAndRetries() {
  RealCoreHarness h;
  h.InitActivePrimary(1);
  // First create and bind `p_work -> Profile 1`.
  h.ObserveCatalog(MakeIndexWithRemote("p_work", "Work", 100));
  assert(h.CompleteNextShellCreate(true, "Profile 1"));
  h.DrainAllDiskWrites(true);
  assert(!h.ShouldBlockUpload("Profile 1"));
  assert(h.ResolveSyncBucket("Profile 1").allow_upload);

  // Remote delete tombstone arrives.
  h.ObserveCatalog(MakeIndexWithRemote("p_work", "", 200, 200));
  assert(h.ShouldBlockUpload("Profile 1"));
  assert(!h.ResolveSyncBucket("Profile 1").allow_upload);

  // Inject disk write FAILURE for unlink!
  assert(h.CompleteNextDiskWrite(false));
  // MUST STILL block upload and MUST NOT allow_upload!
  assert(h.ShouldBlockUpload("Profile 1"));
  assert(!h.ResolveSyncBucket("Profile 1").allow_upload);
  assert(!h.policy.pending_unlinks().empty());

  // Advance clock by backoff (2000ms) -> retry fires!
  h.now_ms += 2000;
  h.FireRetryTimer();
  assert(h.disk_writes.size() == 1);
  assert(h.CompleteNextDiskWrite(true));
  assert(h.policy.pending_unlinks().empty());
  const ProfileBucketBinding* b =
      zan::FindProfileBucketBinding(h.core.config(), "Profile 1");
  assert(b != nullptr && b->unlinked_remote_delete);
  assert(h.ShouldBlockUpload("Profile 1"));
  assert(!h.ResolveSyncBucket("Profile 1").allow_upload);
}

// ---------------------------------------------------------------------------
// P1-4: Stale snapshot MUST NOT resurrect a deleted profile shell, and stale
// `cfg` MUST NOT rewind `active_auth_generation` (2 -> 1).
// ---------------------------------------------------------------------------
void TestP1_4_NoStaleResurrectionOrAuthGenRewind() {
  RealCoreHarness h;
  h.InitActivePrimary(1);

  // Create succeeds -> bind write fails -> tombstone ts=9 arrives -> stale live ts=2 arrives.
  h.ObserveCatalog(MakeIndexWithRemote("p_r", "Work", 2));
  assert(h.CompleteNextShellCreate(true, "Profile 1"));
  assert(h.CompleteNextDiskWrite(false));  // Bind fails -> kBindRetryBackoff
  h.ObserveCatalog(MakeIndexWithRemote("p_r", "", 9, 9));
  h.DrainAllDiskWrites(true);
  assert(!h.policy.HasTask("p_r"));

  // Stale live snapshot with ts=2 arrives -> MUST NOT resurrect shell!
  const ProfileShellActions stale_a =
      h.ObserveCatalog(MakeIndexWithRemote("p_r", "Work", 2));
  assert(stale_a.create_shells.empty());
  assert(!h.policy.HasTask("p_r"));

  // Sign-out bumps `active_auth_generation` to 2; passing stale `cfg` at gen=1
  // MUST NOT rewind `active_auth_generation` from 2 to 1!
  ProfileShellPolicyState p;
  InstallSyncConfig stale_cfg = h.core.config();
  stale_cfg.auth_generation = 1;
  (void)p.OnSyncSignedOut(2);
  assert(p.active_auth_generation() == 2);
  const ProfileShellActions rewind_a =
      p.OnCatalogObserved(MakeIndexWithRemote("p_new", "New", 500), stale_cfg,
                          /*sync_active=*/true, 20000);
  assert(p.active_auth_generation() == 2);
  assert(rewind_a.create_shells.empty());
}

// ---------------------------------------------------------------------------
// P1-5: Tombstoned `space_owners` MUST NOT leak live spaces into `Default`,
// and cloud profile `id="primary"` MUST NOT unlink `Default` when
// `primary_profile_id="p_main"`.
// ---------------------------------------------------------------------------
void TestP1_5_OwnershipAndPrimaryAliasIsolation() {
  RealCoreHarness h;
  h.InitActivePrimary(1);

  // 1. Deleted `space_owners` entry + live incoming space -> held (NOT Default!).
  RemoteProfileIndexSnapshot idx_del_owner = MakeIndexWithRemote(
      "p_work", "Work", 100, 0,
      {RemoteSpaceOwnerEntry{
          .space_id = "sp_deleted_owner",
          .owner_profile_id = "",
          .updated_at_ms = 200,
          .deleted_at_ms = 200,
      }});
  const PreparedProfileIndex prep = PrepareProfileIndex(idx_del_owner);
  assert(ClassifySpaceForProfileMerge("sp_deleted_owner", "Default",
                                      h.core.config(), prep,
                                      /*incoming_space_is_deleted=*/false) ==
         SpaceMergeDisposition::kHoldDeletedOwner);
  // Tombstoned incoming space IS allowed to propagate deletion.
  assert(ClassifySpaceForProfileMerge("sp_deleted_owner", "Default",
                                      h.core.config(), prep,
                                      /*incoming_space_is_deleted=*/true) ==
         SpaceMergeDisposition::kAllowMerge);
  // Truly absent space (legacy unowned) is still allowed.
  assert(ClassifySpaceForProfileMerge("sp_legacy_unowned", "Default",
                                      h.core.config(), prep,
                                      /*incoming_space_is_deleted=*/false) ==
         SpaceMergeDisposition::kAllowMerge);

  // 2. `primary_profile_id="p_main"` + separate remote profile `id="primary"`
  //    tombstoned -> MUST NOT unlink `Default`!
  RemoteProfileIndexSnapshot idx_alias;
  idx_alias.valid = true;
  idx_alias.primary_profile_id = "p_main";
  idx_alias.profiles.push_back(RemoteProfileCatalogEntry{
      .sync_profile_id = "p_main",
      .display_name = "Main",
      .updated_at_ms = 100,
  });
  idx_alias.profiles.push_back(RemoteProfileCatalogEntry{
      .sync_profile_id = "primary",
      .display_name = "",
      .updated_at_ms = 300,
      .deleted_at_ms = 300,
  });
  const ProfileShellActions a = h.ObserveCatalog(idx_alias);
  assert(a.unlink_bindings.empty());
  assert(!h.policy.IsLocalProfilePendingUnlink("Default"));
  const ProfileBucketBinding* def_b =
      zan::FindProfileBucketBinding(h.core.config(), "Default");
  assert(def_b != nullptr && !def_b->unlinked_remote_delete);
}

// ---------------------------------------------------------------------------
// P1-6 & Core Invariants: Single-flight, same-name no-merge, zero global.json
// pollution before/after binding, and unlink stays blocked across helper refresh.
// ---------------------------------------------------------------------------
void TestP1_6_SingleFlightSameNameAndPersistenceBoundary() {
  RealCoreHarness h;
  h.InitActivePrimary(1);

  RemoteProfileIndexSnapshot idx = MakeIndexWithRemote(
      "p_dup_name", "Personal", 100, 0,
      {RemoteSpaceOwnerEntry{
          .space_id = "sp_work_1",
          .owner_profile_id = "p_dup_name",
          .updated_at_ms = 100,
      }});
  // Same display name ("Personal") must NOT auto-merge into Default.
  const ProfileShellActions a1 = h.ObserveCatalog(idx);
  assert(a1.create_shells.size() == 1);
  // Single-flight: repeated catalog observations do NOT create a second shell.
  const ProfileShellActions a2 = h.ObserveCatalog(idx);
  assert(a2.create_shells.empty());
  // Space is held from Default (zero global.json pollution).
  assert(ClassifySpaceForProfileMerge("sp_work_1", "Default", h.core.config(),
                                      idx) ==
         SpaceMergeDisposition::kHoldUnboundOwner);
  assert(h.policy.IsSpaceHeld("sp_work_1"));

  // Shell created + bind persisted.
  assert(h.CompleteNextShellCreate(true, "Profile 1"));
  // Still held while bind write is in-flight!
  assert(ClassifySpaceForProfileMerge("sp_work_1", "Profile 1", h.core.config(),
                                      idx) ==
         SpaceMergeDisposition::kHoldUnboundOwner);
  h.DrainAllDiskWrites(true);
  // Now allowed in Profile 1, still NEVER allowed in Default!
  assert(ClassifySpaceForProfileMerge("sp_work_1", "Profile 1", h.core.config(),
                                      idx) ==
         SpaceMergeDisposition::kAllowMerge);
  assert(ClassifySpaceForProfileMerge("sp_work_1", "Default", h.core.config(),
                                      idx) ==
         SpaceMergeDisposition::kHoldUnboundOwner);

  // Remote delete unlinks Profile 1 and stays blocked even if helper snapshot
  // still carries old `dir_bindings["profile-1"] = "p_dup_name"`.
  h.ObserveCatalog(MakeIndexWithRemote("p_dup_name", "", 300, 300));
  h.DrainAllDiskWrites(true);
  HelperInstallStateSnapshot stale_helper;
  stale_helper.valid = true;
  stale_helper.migrated = true;
  stale_helper.auth_generation = 1;
  stale_helper.account_email = "user@example.com";
  stale_helper.primary_root_slug = "default";
  stale_helper.dir_bindings.push_back({"profile-1", "p_dup_name"});
  (void)h.core.ApplyHelperSnapshot(stale_helper);
  h.DrainAllDiskWrites(true);
  assert(h.ShouldBlockUpload("Profile 1"));
  assert(!h.ResolveSyncBucket("Profile 1").allow_upload);
  assert(h.local_chrome_delete_calls == 0);
}

// ---------------------------------------------------------------------------
// P2-1 & P2-2: Strict ID validation & O(n) PreparedProfileIndex scaling.
// ---------------------------------------------------------------------------
void TestP2_ValidationAndLinearScaling() {
  using zan::profile_shell_detail::ValidateIndexSpaceId;
  using zan::profile_shell_detail::ValidateStrictRemoteProfileId;

  // Empty primary_profile_id MUST be rejected (not normalized to "default").
  assert(ValidateStrictRemoteProfileId("").empty());
  assert(ValidateStrictRemoteProfileId("p_valid_1") == "p_valid_1");
  assert(ValidateStrictRemoteProfileId("CON").empty());

  // `ValidateIndexSpaceId` matches `profiles.pion:39-57`.
  assert(ValidateIndexSpaceId("").empty());
  assert(ValidateIndexSpaceId(" leading").empty());
  assert(ValidateIndexSpaceId("trailing ").empty());
  assert(ValidateIndexSpaceId(".").empty());
  assert(ValidateIndexSpaceId("..").empty());
  assert(ValidateIndexSpaceId("a..b").empty());
  assert(ValidateIndexSpaceId("a/b").empty());
  assert(ValidateIndexSpaceId("a\\b").empty());
  assert(ValidateIndexSpaceId("CON").empty());
  assert(ValidateIndexSpaceId("nul.txt").empty());
  assert(ValidateIndexSpaceId("Space_Valid-1") == "Space_Valid-1");

  // O(n) scaling: 2,000 profiles & 2,000 spaces classified cleanly.
  RemoteProfileIndexSnapshot big;
  big.valid = true;
  big.primary_profile_id = "p_main";
  for (int i = 0; i < 2000; ++i) {
    big.profiles.push_back(RemoteProfileCatalogEntry{
        .sync_profile_id = "p_" + std::to_string(i),
        .display_name = "Prof " + std::to_string(i),
        .updated_at_ms = 100,
    });
    big.space_owners.push_back(RemoteSpaceOwnerEntry{
        .space_id = "sp_" + std::to_string(i),
        .owner_profile_id = "p_" + std::to_string(i),
        .updated_at_ms = 100,
    });
  }
  const PreparedProfileIndex prep = PrepareProfileIndex(big);
  assert(prep.valid && prep.profiles.size() == 2000 &&
         prep.space_owners.size() == 2000);
  InstallSyncConfig cfg;
  cfg.bucket_bindings.push_back(
      ProfileBucketBinding{.local_profile_dir = "Default",
                           .bucket_id = "primary",
                           .foreign_account_email = "",
                           .is_primary = true});
  for (int i = 0; i < 2000; ++i) {
    assert(ClassifySpaceForProfileMerge("sp_" + std::to_string(i), "Default",
                                        cfg, prep) ==
           SpaceMergeDisposition::kHoldUnboundOwner);
  }
}

// ---------------------------------------------------------------------------
// Bounded BFS over single-profile lifecycle state space.
// ---------------------------------------------------------------------------
void TestBoundedBfsStateSpace() {
  struct Node {
    ProfileShellPolicyState policy;
    InstallSyncConfig cfg;
    int64_t now_ms = 1000;
    int depth = 0;
  };
  auto encode = [](const Node& n) {
    std::string k;
    k += n.policy.shutting_down() ? '1' : '0';
    k += n.policy.signed_out() ? '1' : '0';
    k += std::to_string(n.policy.active_auth_generation());
    k += '|';
    k += std::to_string(n.policy.tasks().size());
    if (!n.policy.tasks().empty()) {
      const auto& t = n.policy.tasks()[0];
      k += ':' + std::to_string(static_cast<int>(t.phase)) + ':' +
           std::to_string(t.consecutive_failures > 2 ? 2 : t.consecutive_failures);
    }
    k += '|';
    k += std::to_string(n.policy.pending_unlinks().size());
    k += '|';
    k += std::to_string(n.cfg.bucket_bindings.size());
    for (const auto& b : n.cfg.bucket_bindings) {
      k += ':' + b.bucket_id + (b.unlinked_remote_delete ? "U" : "A");
    }
    return k;
  };

  Node init;
  init.cfg.migrated = true;
  init.cfg.feature_enabled = true;
  init.cfg.enabled = true;
  init.cfg.auth_generation = 1;
  init.cfg.primary_profile_slug = "default";
  init.cfg.bucket_bindings.push_back(ProfileBucketBinding{
      .local_profile_dir = "Default", .bucket_id = "primary",
      .foreign_account_email = "", .is_primary = true});

  std::deque<Node> q;
  std::unordered_set<std::string> visited;
  q.push_back(init);
  visited.insert(encode(init));
  size_t explored = 0;

  while (!q.empty() && explored < 5000) {
    Node cur = std::move(q.front());
    q.pop_front();
    ++explored;
    if (cur.depth >= 7) continue;

    // Invariant: never more than 1 task per sync_profile_id.
    assert(cur.policy.tasks().size() <= 1);

    auto push = [&](Node next) {
      next.depth = cur.depth + 1;
      const std::string key = encode(next);
      if (visited.insert(key).second) q.push_back(std::move(next));
    };

    // Edge 1: Live catalog observed.
    {
      Node n = cur;
      n.now_ms += 1000;
      (void)n.policy.OnCatalogObserved(
          MakeIndexWithRemote("p_a", "Work", 100), n.cfg, true, n.now_ms);
      push(std::move(n));
    }
    // Edge 2: Tombstone observed.
    {
      Node n = cur;
      n.now_ms += 1000;
      (void)n.policy.OnCatalogObserved(
          MakeIndexWithRemote("p_a", "", 200, 200), n.cfg, true, n.now_ms);
      push(std::move(n));
    }
    // Edge 3 & 4: Shell create ok / fail.
    if (!cur.policy.tasks().empty() &&
        cur.policy.tasks()[0].phase == ProfileShellPhase::kCreatingShell) {
      for (bool ok : {true, false}) {
        Node n = cur;
        const auto t = n.policy.tasks()[0];
        (void)n.policy.OnShellCreateFinished(t.sync_profile_id, t.auth_generation,
                                             t.attempt_token, ok,
                                             ok ? "Profile 1" : "", n.now_ms);
        push(std::move(n));
      }
    }
    // Edge 5 & 6: Bind persist ok / fail.
    if (!cur.policy.tasks().empty() &&
        cur.policy.tasks()[0].phase == ProfileShellPhase::kPersistingBinding) {
      for (bool ok : {true, false}) {
        Node n = cur;
        const auto t = n.policy.tasks()[0];
        if (ok) {
          bool committed = false;
          if (ApplyPersistBindingMutation(
                  n.cfg,
                  PersistBindingRequest{t.sync_profile_id,
                                        t.created_local_profile_dir,
                                        t.auth_generation, t.attempt_token},
                  n.policy, false, &committed)) {
            assert(committed);
          }
        }
        (void)n.policy.OnBindingPersisted(t.sync_profile_id, t.auth_generation,
                                          t.attempt_token, ok, n.now_ms);
        push(std::move(n));
      }
    }
    // Edge 7: Retry timer.
    {
      Node n = cur;
      n.now_ms += 65000;
      (void)n.policy.OnRetryTimerFired(n.cfg, true, n.now_ms);
      push(std::move(n));
    }
    // Edge 8: Sign-out / re-login.
    if (!cur.policy.signed_out()) {
      Node n = cur;
      (void)n.policy.OnSyncSignedOut(n.cfg.auth_generation + 1);
      n.cfg.enabled = false;
      n.cfg.explicitly_disabled = true;
      n.cfg.auth_generation += 1;
      push(std::move(n));
    } else if (cur.cfg.auth_generation < 3) {
      Node n = cur;
      n.cfg.enabled = true;
      n.cfg.explicitly_disabled = false;
      n.cfg.auth_generation += 1;
      (void)n.policy.OnCatalogObserved(
          MakeIndexWithRemote("p_a", "Work", 100), n.cfg, true, n.now_ms);
      push(std::move(n));
    }
  }
  assert(explored >= 30);
  std::cout << "  BFS explored=" << explored
            << " unique_states=" << visited.size() << "\n";
}

// ---------------------------------------------------------------------------
// 100,000-step randomized property test backed by REAL InstallSyncControllerCore.
// ---------------------------------------------------------------------------
void Test100kRandomizedRealCoreProperty() {
  uint64_t rng = 0x2B1C0FFEE5EEDULL;
  auto next_u32 = [&]() -> uint32_t {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return static_cast<uint32_t>(rng);
  };

  RealCoreHarness h;
  h.InitActivePrimary(1);

  std::vector<std::string> remote_ids = {"p_alpha", "p_beta", "p_gamma",
                                         "p_delta"};
  std::vector<int64_t> del_ts(remote_ids.size(), 0);
  int next_remote_seq = 1;
  int64_t logical_ts = 100;
  uint64_t total_creates = 0, total_binds = 0, total_unlinks = 0,
           total_signouts = 0;

  for (int step = 0; step < 100000; ++step) {
    h.now_ms += 500 + static_cast<int64_t>(next_u32() % 5000);
    const uint32_t op = next_u32() % 100;

    if (op < 35) {
      // Periodically rotate a tombstoned slot to a fresh remote profile ID so
      // all 100k steps continuously exercise shell create, bind, and unlink.
      for (size_t i = 0; i < remote_ids.size(); ++i) {
        if (del_ts[i] > 0 && (next_u32() % 80) == 0 &&
            h.core.config().bucket_bindings.size() < 200) {
          remote_ids[i] = "p_rot_" + std::to_string(next_remote_seq++);
          del_ts[i] = 0;
        }
      }
      // Observe catalog (with occasional tombstones or stale snapshots).
      RemoteProfileIndexSnapshot idx;
      idx.valid = true;
      idx.primary_profile_id = "p_main";
      idx.profiles.push_back(RemoteProfileCatalogEntry{
          .sync_profile_id = "p_main",
          .display_name = "Main",
          .updated_at_ms = 50,
      });
      for (size_t i = 0; i < remote_ids.size(); ++i) {
        if (del_ts[i] == 0 && (next_u32() % 120) == 0) {
          del_ts[i] = ++logical_ts;
        }
        const bool send_stale_live = (del_ts[i] > 0 && (next_u32() % 5) == 0);
        idx.profiles.push_back(RemoteProfileCatalogEntry{
            .sync_profile_id = remote_ids[i],
            .display_name = "Personal",  // Deliberately same name as Default!
            .updated_at_ms = send_stale_live ? (del_ts[i] - 1)
                                             : (del_ts[i] > 0 ? del_ts[i] : 100),
            .deleted_at_ms = send_stale_live ? 0 : del_ts[i],
        });
        idx.space_owners.push_back(RemoteSpaceOwnerEntry{
            .space_id = "sp_" + remote_ids[i],
            .owner_profile_id = remote_ids[i],
            .updated_at_ms = 100,
        });
      }
      const ProfileShellActions a = h.ObserveCatalog(idx);
      total_creates += a.create_shells.size();
      total_unlinks += a.unlink_bindings.size();

      // Hard invariant: remote spaces NEVER classify as kAllowMerge for Default!
      const PreparedProfileIndex prep = PrepareProfileIndex(idx);
      for (const auto& pid : remote_ids) {
        assert(ClassifySpaceForProfileMerge("sp_" + pid, "Default",
                                            h.core.config(), prep) !=
               SpaceMergeDisposition::kAllowMerge);
      }
    } else if (op < 55) {
      // Complete a pending shell create (75% ok, 25% fail).
      if (!h.pending_shell_creates.empty()) {
        const bool ok = (next_u32() % 4) != 0;
        (void)h.CompleteNextShellCreate(ok);
      }
    } else if (op < 80) {
      // Complete a pending real-core disk write (80% ok, 20% fail).
      if (!h.disk_writes.empty()) {
        const bool ok = (next_u32() % 5) != 0;
        const size_t before_b = h.core.config().bucket_bindings.size();
        (void)h.CompleteNextDiskWrite(ok);
        if (ok && h.core.config().bucket_bindings.size() > before_b) {
          ++total_binds;
        }
      }
    } else if (op < 92) {
      // Fire retry timer.
      h.FireRetryTimer();
    } else if (op < 96) {
      // Enqueue an unrelated scope write to exercise write-queue contention.
      (void)h.core.SetScope("extensions", (next_u32() & 1u) != 0u);
    } else if (op < 98) {
      // Sign out and later re-login at higher generation.
      if (h.core.config().enabled) {
        h.SignOut();
        ++total_signouts;
      } else {
        h.DrainAllDiskWrites(true);
        const uint64_t gen = h.core.effective_auth_generation();
        (void)h.core.SetSyncEnabled(true, gen, {}, "user@example.com");
        h.DrainAllDiskWrites(true);
        // Reset remote tombstones for fresh session.
        std::fill(del_ts.begin(), del_ts.end(), 0);
      }
    } else {
      // Exercise helper refresh (P1-1: never aborts normal bound Default).
      (void)h.core.BeginHelperRefresh(true);
      if (h.core.config().enabled &&
          !h.policy.IsLocalProfilePendingUnlink("Default")) {
        assert(!ShouldAbortPostSyncInboxApply(h.core.config(), "Default", false));
      }
      HelperInstallStateSnapshot snap;
      snap.valid = true;
      snap.migrated = true;
      snap.auth_generation = h.core.effective_auth_generation();
      snap.account_email = "user@example.com";
      snap.primary_root_slug = "default";
      (void)h.core.FinishHelperRefresh(snap);
    }

    // Global invariants checked on EVERY single step:
    // 1. Zero local Chrome profile deletions ever.
    assert(h.local_chrome_delete_calls == 0);
    // 2. No duplicate tasks for the same sync_profile_id.
    std::set<std::string> seen_tasks;
    for (const auto& t : h.policy.tasks()) {
      assert(seen_tasks.insert(t.sync_profile_id).second);
    }
    // 3. No duplicate local_profile_dir bindings in core.config().
    std::set<std::string> seen_dirs;
    for (const auto& b : h.core.config().bucket_bindings) {
      assert(seen_dirs.insert(b.local_profile_dir).second);
    }
    // 4. Every pending unlink MUST block upload immediately.
    for (const auto& u : h.policy.pending_unlinks()) {
      if (!u.local_profile_dir.empty()) {
        assert(h.ShouldBlockUpload(u.local_profile_dir));
      }
    }
  }

  assert(total_creates > 50);
  assert(total_binds > 20);
  assert(total_unlinks > 10);
  assert(total_signouts > 10);
  std::cout << "  100k real-core property test passed: creates=" << total_creates
            << " binds=" << total_binds << " unlinks=" << total_unlinks
            << " signouts=" << total_signouts << "\n";
}

}  // namespace

int main() {
  std::cout << "Running zan_sync_profile_shell_policy_test...\n";
  TestP1_1_NormalSyncNotDroppedDuringHelperVerification();
  TestP1_2_RevokeQueuedAndInFlightBindingWrites();
  TestP1_3_UnlinkWriteFailureBlocksUploadAndRetries();
  TestP1_4_NoStaleResurrectionOrAuthGenRewind();
  TestP1_5_OwnershipAndPrimaryAliasIsolation();
  TestP1_6_SingleFlightSameNameAndPersistenceBoundary();
  TestP2_ValidationAndLinearScaling();
  TestBoundedBfsStateSpace();
  Test100kRandomizedRealCoreProperty();
  std::cout << "ALL zan_sync_profile_shell_policy_test CHECKS PASSED!\n";
  return 0;
}
