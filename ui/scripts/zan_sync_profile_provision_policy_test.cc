// Strict C++20 unit tests for Wave E Part 2B-1b:
//   - Async missing local Chromium Profile provisioning (same-name separate IDs,
//     single-flight dedup across create & queued bind, zero orphan dir reuse on
//     transient bind failure, bounded failure backoff & recovery, primary unaffected)
//   - Race/cancellation boundaries (sign-out, account switch, remote delete,
//     shutdown during in-flight provisioning -> zero dirty bindings, zero local delete)
//   - `space_owners` isolation gate (literal "primary" never mistaken for real
//     `primary_profile_id`, holds uncreated/unbound/other/unlinked spaces & child
//     items from leaking into Default; releases once provisioned & bound)
//   - Interop with Part 2B-1a remote-delete unlink.

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "zan_sync_async_race_harness_test.h"

namespace {

int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::cerr << "FAIL line " << __LINE__ << ": " << #cond << "\n";        \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

zan::InboxProfileIndexDoc MustParseIndex(std::string_view raw) {
  const auto parsed = zan::ParseInboxProfileIndexDoc(raw);
  CHECK(parsed.has_value());
  return parsed ? *parsed : zan::InboxProfileIndexDoc{};
}

zan::InstallSyncConfig MakeSignedInInstallConfig(const std::string& email, uint64_t gen) {
  zan::InstallSyncConfig cfg;
  cfg.migrated = true;
  cfg.feature_enabled = true;
  cfg.enabled = true;
  cfg.has_explicit_scopes = true;
  cfg.tabs = cfg.history = cfg.spaces = cfg.bookmarks = true;
  cfg.account_email = email;
  cfg.last_synced_email = email;
  cfg.primary_profile_slug = "default";
  cfg.auth_generation = gen;
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Default", "primary", "", true, false, false, false});
  return cfg;
}

// (a) + (b) Same-name different IDs ("Work" x2) provision 2 separate local profiles,
//     and repeated ObserveProfileIndex deduplicates across both in-flight create and queued bind.
void TestSameNameSeparateIdsAndSingleFlightDedup() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 1000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100, "order": 0},
      {"id": "p_work_b", "name": "Work", "updated_at_ms": 200, "order": 2},
      {"id": "p_work_a", "name": "Work", "updated_at_ms": 200, "order": 1}
    ],
    "space_owners": []
  })");

  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(h.profile_provision_attempts() == 2);
  CHECK(h.PendingProfileProvisions() == 2);
  // Deterministic order by (order, id): p_work_a then p_work_b, both named "Work".
  CHECK(h.provision_ops()[0].item.bucket_id == "p_work_a" && h.provision_ops()[0].item.display_name == "Work");
  CHECK(h.provision_ops()[1].item.bucket_id == "p_work_b" && h.provision_ops()[1].item.display_name == "Work");

  // Repeated ObserveProfileIndex while both creates are in flight -> 0 duplicate creates!
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(h.profile_provision_attempts() == 2);

  // Complete both creations; while kBindBucket for Profile 2 is still queued in
  // write_queue_, re-observing idx MUST still produce 0 duplicate creates!
  CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
  CHECK(h.FinishNextProfileProvision(true, "Profile 2").has_value());
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(h.profile_provision_attempts() == 2);
  h.DrainAllOk();

  CHECK(h.bound_profiles().size() == 2);
  const auto* b1 = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  const auto* b2 = zan::FindProfileBucketBinding(h.disk_global(), "Profile 2");
  CHECK(b1 != nullptr && b1->bucket_id == "p_work_a" && !b1->is_primary);
  CHECK(b2 != nullptr && b2->bucket_id == "p_work_b" && !b2->is_primary);

  // Subsequent index observation sees both bound -> 0 additional creates.
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(h.profile_provision_attempts() == 2);
}

// (c) Race boundaries: sign-out, account switch, remote delete, and shutdown
//     during in-flight CreateMultiProfileAsync produce 0 dirty bindings and 0 local deletes.
void TestInFlightProvisionRacesZeroDirtyBinding() {
  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 2000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_sec1", "name": "Side", "updated_at_ms": 2000}
    ],
    "space_owners": []
  })");

  // 1. Sign-out while provisioning is in flight.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.EnableLocalProfileProvisioning();
    h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                         {{"default", "p_main"}}, {{"default", ""}});
    h.CompleteInitialScan({"Default"}, {{"Default", "", false}});
    (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
    CHECK(h.PendingProfileProvisions() == 1);

    (void)h.ctrl().SignOutBrowserWide();
    h.DrainAllOk();
    CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
    h.DrainAllOk();
    CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") == nullptr);
    CHECK(h.local_profile_dirs().count("profile-1") == 1);  // zero local dir delete
  }

  // 2. Account switch (A -> B) while provisioning for A is in flight.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.EnableLocalProfileProvisioning();
    h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                         {{"default", "p_main"}}, {{"default", ""}});
    h.CompleteInitialScan({"Default"}, {{"Default", "", false}});
    (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
    CHECK(h.PendingProfileProvisions() == 1);

    (void)h.ctrl().SignOutBrowserWide(); h.DrainAllOk();
    const uint64_t g_b = h.ctrl().effective_auth_generation();
    (void)h.ctrl().SetSyncEnabled(true, g_b, {}, "bob@example.com"); h.DrainAllOk();

    CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
    h.DrainAllOk();
    CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") == nullptr);
    CHECK(h.bound_profiles().empty());
  }

  // 3. Remote-deleted tombstone arrives while provisioning is in flight.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.EnableLocalProfileProvisioning();
    h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                         {{"default", "p_main"}}, {{"default", ""}});
    h.CompleteInitialScan({"Default"}, {{"Default", "", false}});
    (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
    CHECK(h.PendingProfileProvisions() == 1);

    const auto del_idx = MustParseIndex(R"({
      "schema_version": 1,
      "updated_at_ms": 3000,
      "primary_profile_id": "p_main",
      "profiles": [
        {"id": "p_main", "name": "Main", "updated_at_ms": 100},
        {"id": "p_sec1", "updated_at_ms": 3000, "deleted_at_ms": 3000}
      ],
      "space_owners": []
    })");
    (void)h.ctrl().ObserveProfileIndex(del_idx, 2, "alice@example.com");
    h.DrainAllOk();

    CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
    h.DrainAllOk();
    CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") == nullptr);
  }

  // 4. Browser shutdown while provisioning is in flight.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.EnableLocalProfileProvisioning();
    h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                         {{"default", "p_main"}}, {{"default", ""}});
    h.CompleteInitialScan({"Default"}, {{"Default", "", false}});
    (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
    CHECK(h.PendingProfileProvisions() == 1);

    h.ctrl().MarkShuttingDown();
    CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
    CHECK(h.PendingGlobalWrites() == 0);
    CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") == nullptr);
  }
}

// (d) P1-1 regression: transient kBindBucket failure reuses the ALREADY-CREATED
//     local profile directory on retry (zero orphan dirs, create_calls == 1),
//     while create failures use bounded backoff (cap = 5) and primary stays unblocked.
void TestBindRetryReusesCreatedDirNoOrphansAndBoundedBackoff() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 4000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_reuse", "name": "Reuse", "updated_at_ms": 4000}
    ],
    "space_owners": []
  })");

  // Create succeeds ("Profile 1"), then initial kBindBucket disk write fails ("disk_full").
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(h.profile_provision_attempts() == 1);
  CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
  const auto gw_fail = h.CommitNextGlobalDisk(false, "disk_full");
  CHECK(gw_fail.has_value());
  CHECK(h.DeliverGlobalUiReply(*gw_fail));
  CHECK(h.provision_retry_delays().size() == 1);
  CHECK(!h.ctrl().ShouldBlockUpload("Default"));
  CHECK(h.ctrl().CanApplySyncInboxResult("Default", 2, &idx));

  // Pump before backoff expires -> 0 retries.
  h.ctrl().PumpMissingLocalProfiles();
  CHECK(h.profile_provision_attempts() == 1);
  CHECK(h.PendingGlobalWrites() == 0);

  // Advance clock past backoff -> MUST reuse "Profile 1" directly for kBindBucket,
  // with ZERO second CreateMultiProfileAsync call (create_calls stays 1)!
  h.AdvanceClockMs(h.provision_retry_delays().back() + 1);
  h.ctrl().PumpMissingLocalProfiles();
  CHECK(h.profile_provision_attempts() == 1);
  CHECK(h.PendingGlobalWrites() == 1);
  h.DrainAllOk();
  const auto* b = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  CHECK(b != nullptr && b->bucket_id == "p_reuse");
  CHECK(!h.ctrl().ShouldBlockUpload("Default"));

  // Bounded cap test: consecutive create failures stop at kMaxProfileProvisionFailures (5).
  const auto idx_dead = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 5000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_reuse", "name": "Reuse", "updated_at_ms": 4000},
      {"id": "p_dead", "name": "Dead", "updated_at_ms": 5000}
    ],
    "space_owners": []
  })");
  const uint64_t before_dead = h.profile_provision_attempts();
  (void)h.ctrl().ObserveProfileIndex(idx_dead, 2, "alice@example.com");
  for (uint32_t i = 0; i < zan::InstallSyncControllerCore::kMaxProfileProvisionFailures; ++i) {
    CHECK(h.FinishNextProfileProvision(false, "", "create_profile_failed").has_value());
    h.AdvanceClockMs(600000);
    h.ctrl().PumpMissingLocalProfiles();
  }
  CHECK(h.profile_provision_attempts() ==
        before_dead + zan::InstallSyncControllerCore::kMaxProfileProvisionFailures);
  CHECK(h.PendingProfileProvisions() == 0);
}

// (e) + (f) + P1-2: `space_owners` isolation gate:
//     - Literal "primary" owner is NOT mistaken for real `primary_profile_id="p_main"` (held on Default!)
//     - Uncreated/unbound/other/unlinked spaces & their child items (favorites/folders/pinnedTabs/archivedTabs)
//       are held from leaking into Default and released once provisioned & bound
//     - Part 2B-1a remote-delete unlink interop re-holds the space and spawns 0 new provisions.
void TestSpaceOwnersIsolationPrimaryAliasAndRemoteDeleteInterop() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 6000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "name": "Work", "updated_at_ms": 6000}
    ],
    "space_owners": [
      {"id": "sp_main", "profile_id": "p_main", "updated_at_ms": 6000},
      {"id": "sp_work", "profile_id": "p_work", "updated_at_ms": 6000},
      {"id": "sp_alias", "profile_id": "primary", "updated_at_ms": 6000}
    ]
  })");

  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  // P1-2: literal "primary" owner when primary_profile_id="p_main" MUST be held on Default!
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Default", "sp_alias", &idx));
  // Unprovisioned secondary space held on Default, main & legacy spaces allowed.
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Default", "sp_work", &idx));
  CHECK(!h.ctrl().ShouldHoldRemoteSpace("Default", "sp_main", &idx));
  CHECK(!h.ctrl().ShouldHoldRemoteSpace("Default", "sp_legacy", &idx));
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Profile 1", "sp_work", &idx));  // unbound dir

  // Simulate normalized inbox_spaces_patch filtering (matching ZanSyncCoordinator::OnOperationFinished):
  // spaces use "id", child collections (favorites/folders/pinnedTabs/archivedTabs) use "spaceId".
  struct PatchItem { std::string collection, id, space_id; };
  std::vector<PatchItem> patch_items = {
      {"spaces", "sp_main", ""},
      {"spaces", "sp_work", ""},
      {"spaces", "sp_alias", ""},
      {"favorites", "fav1", "sp_work"},
      {"folders", "fld1", "sp_work"},
      {"pinnedTabs", "pt1", "sp_work"},
      {"archivedTabs", "at1", "sp_main"},
  };
  std::vector<std::string> kept_on_default;
  for (const auto& it : patch_items) {
    const std::string& sid = (it.collection == "spaces") ? it.id : it.space_id;
    if (!h.ctrl().ShouldHoldRemoteSpace("Default", sid, &idx)) kept_on_default.push_back(it.id);
  }
  CHECK(kept_on_default.size() == 2 && kept_on_default[0] == "sp_main" && kept_on_default[1] == "at1");

  // Complete provisioning & bind for p_work -> Profile 1:
  CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
  h.DrainAllOk();

  // After bind: sp_work is released ONLY on Profile 1, STILL held on Default!
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Default", "sp_work", &idx));
  CHECK(!h.ctrl().ShouldHoldRemoteSpace("Profile 1", "sp_work", &idx));
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Profile 1", "sp_main", &idx));

  // Part 2B-1a interop: remote delete p_work -> unlinks Profile 1 -> sp_work is held again
  // and no new local profile is provisioned for tombstoned p_work!
  const uint64_t creates_before_del = h.profile_provision_attempts();
  const auto del_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 7000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "updated_at_ms": 7000, "deleted_at_ms": 7000}
    ],
    "space_owners": [
      {"id": "sp_main", "profile_id": "p_main", "updated_at_ms": 6000},
      {"id": "sp_work", "profile_id": "p_work", "updated_at_ms": 6000}
    ]
  })");
  (void)h.ctrl().ObserveProfileIndex(del_idx, 2, "alice@example.com");
  h.DrainAllOk();
  CHECK(h.profile_provision_attempts() == creates_before_del);
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Profile 1", "sp_work", &del_idx));
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Default", "sp_work", &del_idx));
}

// P1-1 regression: stale observed_index must NEVER override newer in-memory
// observed_profile_index_ space_owners; and same_acct merge keeps newer space_owners monotonically.
void TestStaleObservedIndexNeverOverridesNewerSpaceOwners() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto newer_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 2000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "name": "Work", "updated_at_ms": 2000}
    ],
    "space_owners": [
      {"id": "space_work", "profile_id": "p_work", "updated_at_ms": 2000}
    ]
  })");
  (void)h.ctrl().ObserveProfileIndex(newer_idx, 2, "alice@example.com");

  // Stale out-of-order snapshot (updated_at_ms=1000, empty space_owners):
  // MUST NOT allow space_work into Default!
  const auto stale_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 1000,
    "primary_profile_id": "p_main",
    "profiles": [{"id": "p_main", "name": "Main", "updated_at_ms": 100}],
    "space_owners": []
  })");
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Default", "space_work", &stale_idx));

  // Newer top-level doc (updated_at_ms=3000) carrying an OLDER space_owners entry
  // for space_work (updated_at_ms=1500 -> p_main): monotonic LWW merge keeps p_work (2000)!
  const auto regressed_owner_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 3000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "name": "Work", "updated_at_ms": 2000}
    ],
    "space_owners": [
      {"id": "space_work", "profile_id": "p_main", "updated_at_ms": 1500}
    ]
  })");
  (void)h.ctrl().ObserveProfileIndex(regressed_owner_idx, 2, "alice@example.com");
  CHECK(h.ctrl().ShouldHoldRemoteSpace("Default", "space_work", &regressed_owner_idx));
}

// P1-2 regression: staggered failures across two missing profiles A & B must re-arm
// the single retry timer for B when A's earlier timer fires, so B is never starved.
void TestStaggeredMultiProfileRetryNeverStarvesLaterProfile() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 8000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_a", "name": "A", "updated_at_ms": 8000, "order": 1},
      {"id": "p_b", "name": "B", "updated_at_ms": 8000, "order": 2}
    ],
    "space_owners": []
  })");

  // Both A and B start at t=1000.
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(h.profile_provision_attempts() == 2);

  // A fails at t=1000 -> backoff delay d1 (e.g. next_retry = 1000 + d1).
  CHECK(h.FinishNextProfileProvision(false, "", "fail_a").has_value());
  CHECK(h.provision_retry_delays().size() == 1);
  const int64_t d1 = h.provision_retry_delays().back();

  // Clock advances 200ms (t=1200), then B fails -> next_retry = 1200 + d1 (200ms after A!).
  h.AdvanceClockMs(200);
  CHECK(h.FinishNextProfileProvision(false, "", "fail_b").has_value());
  CHECK(h.provision_retry_delays().size() == 2);

  // Advance to A's expiry (t = 1000 + d1; delta = d1 - 200):
  // Pump retries A AND MUST re-arm retry callback for B with remaining 200ms!
  h.AdvanceClockMs(d1 - 200);
  const size_t delays_before_pump = h.provision_retry_delays().size();
  h.ctrl().PumpMissingLocalProfiles();
  CHECK(h.profile_provision_attempts() == 3);  // A retried, B still waiting
  CHECK(h.provision_retry_delays().size() == delays_before_pump + 1);
  CHECK(h.provision_retry_delays().back() == 200);

  // A succeeds and binds.
  CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
  h.DrainAllOk();
  CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") != nullptr);

  // Advance 200ms to B's expiry -> Pump retries B -> B succeeds and binds!
  h.AdvanceClockMs(200);
  h.ctrl().PumpMissingLocalProfiles();
  CHECK(h.profile_provision_attempts() == 4);
  CHECK(h.FinishNextProfileProvision(true, "Profile 2").has_value());
  h.DrainAllOk();
  const auto* ba = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  const auto* bb = zan::FindProfileBucketBinding(h.disk_global(), "Profile 2");
  CHECK(ba != nullptr && ba->bucket_id == "p_a");
  CHECK(bb != nullptr && bb->bucket_id == "p_b");
}

// P1-1 + P2-4 regression: production `ShouldFilterRemoteSpacePatchEntry` holds live entries
// owned by unprovisioned/other buckets while ALWAYS allowing deletion tombstones through
// so moved spaces' stale copies in Default can be cleaned up; releases live entries once bound.
void TestPatchEntryFilterAllowsTombstonesAndHoldsLiveUntilBound() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 9000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "name": "Work", "updated_at_ms": 9000}
    ],
    "space_owners": [
      {"id": "sp_main", "profile_id": "p_main", "updated_at_ms": 9000},
      {"id": "sp_moved", "profile_id": "p_work", "updated_at_ms": 9000},
      {"id": "sp_tomb", "updated_at_ms": 9000, "deleted_at_ms": 9000}
    ]
  })");
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");

  // Live entries for sp_moved on Default MUST be filtered (spaces + child items).
  CHECK(h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp_moved", /*is_tombstone=*/false, &idx));
  CHECK(zan::ShouldFilterRemoteSpacePatchEntry(h.ctrl().config(), "Default", idx, "sp_moved", false));
  // Deletion tombstones for sp_moved on Default MUST be allowed through (returns false)!
  CHECK(!h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp_moved", /*is_tombstone=*/true, &idx));
  CHECK(!zan::ShouldFilterRemoteSpacePatchEntry(h.ctrl().config(), "Default", idx, "sp_moved", true));
  // Tombstoned space_owners entry (`kTombstoned`): live entry MUST be held (never resurrects),
  // while deletion tombstone is allowed through!
  CHECK(h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp_tomb", /*is_tombstone=*/false, &idx));
  CHECK(!h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp_tomb", /*is_tombstone=*/true, &idx));
  // Live main space on Default is allowed.
  CHECK(!h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp_main", /*is_tombstone=*/false, &idx));

  // Once p_work is provisioned & bound to Profile 1, live entries for sp_moved release on Profile 1!
  CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
  h.DrainAllOk();
  CHECK(!h.ctrl().ShouldFilterRemoteSpacePatchEntry("Profile 1", "sp_moved", /*is_tombstone=*/false, &idx));
  CHECK(h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp_moved", /*is_tombstone=*/false, &idx));
  CHECK(!h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp_moved", /*is_tombstone=*/true, &idx));
}

// P2-1 regression: after hitting kMaxProfileProvisionFailures (5), both (i) a newer
// ObserveProfileIndex (updated_at_ms > prev) and (ii) same-account sign-out + re-login
// reset the failure cap and recover cleanly.
void TestFailureCapResetsOnNewerIndexAndRelogin() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "", false}});

  const auto idx1 = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 10000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_rec1", "name": "Rec1", "updated_at_ms": 10000}
    ],
    "space_owners": []
  })");
  (void)h.ctrl().ObserveProfileIndex(idx1, 2, "alice@example.com");
  for (uint32_t i = 0; i < zan::InstallSyncControllerCore::kMaxProfileProvisionFailures; ++i) {
    CHECK(h.FinishNextProfileProvision(false, "", "fail").has_value());
    h.AdvanceClockMs(600000);
    h.ctrl().PumpMissingLocalProfiles();
  }
  const uint64_t capped_count = h.profile_provision_attempts();
  CHECK(h.PendingProfileProvisions() == 0);

  // (i) Newer ObserveProfileIndex resets failure cap -> retries and succeeds!
  const auto idx2 = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 11000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_rec1", "name": "Rec1", "updated_at_ms": 10000},
      {"id": "p_rec2", "name": "Rec2", "updated_at_ms": 11000}
    ],
    "space_owners": []
  })");
  (void)h.ctrl().ObserveProfileIndex(idx2, 2, "alice@example.com");
  CHECK(h.profile_provision_attempts() == capped_count + 2);
  CHECK(h.FinishNextProfileProvision(true, "Profile 1").has_value());
  h.DrainAllOk();
  CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") != nullptr);

  // Exhaust cap on p_rec2 (already 1st attempt in flight).
  for (uint32_t i = 0; i < zan::InstallSyncControllerCore::kMaxProfileProvisionFailures; ++i) {
    CHECK(h.FinishNextProfileProvision(false, "", "fail").has_value());
    h.AdvanceClockMs(600000);
    h.ctrl().PumpMissingLocalProfiles();
  }
  CHECK(h.PendingProfileProvisions() == 0);

  // (ii) Sign-out + re-login (new auth_generation) resets failure cap even with SAME updated_at_ms!
  (void)h.ctrl().SignOutBrowserWide(); h.DrainAllOk();
  const uint64_t g3 = h.ctrl().effective_auth_generation();
  (void)h.ctrl().SetSyncEnabled(true, g3, {}, "alice@example.com"); h.DrainAllOk();
  (void)h.ctrl().ObserveProfileIndex(idx2, g3, "alice@example.com");
  CHECK(h.PendingProfileProvisions() == 1);
  CHECK(h.FinishNextProfileProvision(true, "Profile 2").has_value());
  h.DrainAllOk();
  const auto* b2 = zan::FindProfileBucketBinding(h.disk_global(), "Profile 2");
  CHECK(b2 != nullptr && b2->bucket_id == "p_rec2");
}

// P2-2 regression: if another directory binds the bucket before the provisioned
// profile's kBindBucket runs (taking kNoOpOk), on_profile_bound_ MUST NOT fire for
// the unbound duplicate directory!
void TestPreemptedBucketBindNoOpDoesNotFireProfileBoundCallback() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  h.SeedDiskAndHydrate(MakeSignedInInstallConfig("alice@example.com", 2),
                       {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 12000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_race", "name": "Race", "updated_at_ms": 12000}
    ],
    "space_owners": []
  })");
  (void)h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(h.PendingProfileProvisions() == 1);

  // While provisioning Profile 2 for p_race is in flight, Profile 1 preemptively binds p_race!
  (void)h.ctrl().ResolveOrAssignBucketForProfile("Profile 1", "p_race", "alice@example.com");
  // Now provisioned Profile 2 finishes and enqueues kBindBucket behind Profile 1's write.
  CHECK(h.FinishNextProfileProvision(true, "Profile 2").has_value());
  h.DrainAllOk();

  const auto* b1 = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  CHECK(b1 != nullptr && b1->bucket_id == "p_race");
  CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 2") == nullptr);
  // on_profile_bound_ MUST NOT have fired for unbound Profile 2!
  CHECK(h.bound_profiles().empty());
}

}  // namespace

int main() {
  TestSameNameSeparateIdsAndSingleFlightDedup();
  TestInFlightProvisionRacesZeroDirtyBinding();
  TestBindRetryReusesCreatedDirNoOrphansAndBoundedBackoff();
  TestSpaceOwnersIsolationPrimaryAliasAndRemoteDeleteInterop();
  TestStaleObservedIndexNeverOverridesNewerSpaceOwners();
  TestStaggeredMultiProfileRetryNeverStarvesLaterProfile();
  TestPatchEntryFilterAllowsTombstonesAndHoldsLiveUntilBound();
  TestFailureCapResetsOnNewerIndexAndRelogin();
  TestPreemptedBucketBindNoOpDoesNotFireProfileBoundCallback();
  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "zan_sync_profile_provision_policy_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
