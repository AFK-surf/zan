#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"
#include "chrome/browser/ui/zan/zan_sync_install_policy.h"
#include "zan_sync_async_race_harness_test.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void Check(bool cond, const char* expr, int line) {
  if (!cond) {
    std::cerr << "FAIL line " << line << ": " << expr << "\n";
    ++g_failures;
  }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

zan::InstallSyncConfig MakeSignedInInstallConfig(
    std::string_view email = "alice@example.com",
    uint64_t auth_gen = 2) {
  zan::InstallSyncConfig cfg;
  cfg.migrated = true;
  cfg.feature_enabled = true;
  cfg.enabled = true;
  cfg.has_explicit_scopes = true;
  cfg.tabs = cfg.spaces = cfg.bookmarks = cfg.history = true;
  cfg.account_email = std::string(email);
  cfg.last_synced_email = std::string(email);
  cfg.primary_profile_slug = "default";
  cfg.auth_generation = auth_gen;
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Default", "primary", "", true, false, false, false});
  return cfg;
}

zan::InboxProfileIndexDoc MustParseIndex(std::string_view raw) {
  const auto parsed = zan::ParseInboxProfileIndexDoc(raw);
  CHECK(parsed.has_value());
  return parsed ? *parsed : zan::InboxProfileIndexDoc{};
}

// 1. Strict ParseInboxProfileIndexDoc parity with schema.pion:375-415 & profiles.pion:39-57,150-158.
void TestParseInboxProfileIndexStrictValidation() {
  const auto valid = zan::ParseInboxProfileIndexDoc(R"({
    "schema_version": 1,
    "updated_at_ms": 1700000000000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "order": 0, "updated_at_ms": 100},
      {"id": "p_work", "name": "Work", "order": null, "updated_at_ms": 200, "deleted_at_ms": null},
      {"id": "p_gone", "updated_at_ms": 300, "deleted_at_ms": 300}
    ],
    "space_owners": [
      {"id": "sp_1", "profile_id": "p_main", "order": 1, "updated_at_ms": 150},
      {"id": "sp_del", "updated_at_ms": 250, "deleted_at_ms": 250}
    ],
    "future_ext": {"nested": [1, true, "ok"]}
  })");
  CHECK(valid.has_value());
  if (valid) {
    CHECK(valid->primary_profile_id == "p_main");
    CHECK(valid->updated_at_ms == 1700000000000LL);
    CHECK(valid->profiles.size() == 3);
    CHECK(!zan::IsProfileIdTombstonedInIndex(*valid, "p_main"));
    CHECK(!zan::IsProfileIdTombstonedInIndex(*valid, "p_work"));
    CHECK(zan::IsProfileIdTombstonedInIndex(*valid, "p_gone"));
  }

  // Reject empty primary_profile_id.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"","profiles":[],"space_owners":[]})")
             .has_value());
  // Reject missing updated_at_ms.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"primary_profile_id":"p_main","profiles":[],"space_owners":[]})")
             .has_value());
  // Reject non-integer order.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[{"id":"p_main","name":"M","order":"bad","updated_at_ms":10}],"space_owners":[]})")
             .has_value());
  // Reject deleted_at_ms <= 0.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[{"id":"p_work","updated_at_ms":10,"deleted_at_ms":0}],"space_owners":[]})")
             .has_value());
  // Reject live profile missing name.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[{"id":"p_work","updated_at_ms":10}],"space_owners":[]})")
             .has_value());
  // Reject case-colliding profile IDs.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[{"id":"Work","name":"A","updated_at_ms":10},{"id":"work","name":"B","updated_at_ms":20}],"space_owners":[]})")
             .has_value());
  // Reject case-colliding space_owners IDs.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[],"space_owners":[{"id":"SpaceA","profile_id":"p_main","updated_at_ms":10},{"id":"spacea","profile_id":"p_main","updated_at_ms":20}]})")
             .has_value());
  // Reject invalid space_id (path traversal / Windows reserved name).
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[],"space_owners":[{"id":"../escape","profile_id":"p_main","updated_at_ms":10}]})")
             .has_value());
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[],"space_owners":[{"id":"CON","profile_id":"p_main","updated_at_ms":10}]})")
             .has_value());
  // Reject secret keys.
  CHECK(!zan::ParseInboxProfileIndexDoc(
             R"({"schema_version":1,"updated_at_ms":10,"primary_profile_id":"p_main","profiles":[],"space_owners":[],"access_token":"secret"})")
             .has_value());
}

// 2. Primary-bucket alias hard isolation: primary_profile_id="p_main" +
//    another entry id="primary" tombstoned MUST NOT unlink Default.
void TestPrimaryAliasHardIsolation() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_work"}},
      {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h.CompleteInitialScan({"Default", "Profile 1"},
                        {{"Default", "alice@example.com", false},
                         {"Profile 1", "alice@example.com", false}});

  const auto idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 500,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "primary", "updated_at_ms": 400, "deleted_at_ms": 400},
      {"id": "p_work", "name": "Work", "updated_at_ms": 200}
    ],
    "space_owners": []
  })");

  const auto dec = h.ctrl().ObserveProfileIndex(idx, 2, "alice@example.com");
  CHECK(dec.kind == zan::InstallDecisionKind::kAccept);
  CHECK(!dec.state_mutated);
  CHECK(h.helper_unlink_attempts() == 0);
  CHECK(!h.ctrl().ShouldBlockUpload("Default"));
  CHECK(!h.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(h.ctrl().CanApplySyncInboxResult("Default", 2, &idx));
  const auto* def_b = zan::FindProfileBucketBinding(h.ctrl().config(), "Default");
  CHECK(def_b != nullptr && !def_b->unlinked_remote_delete);
}

// 3. Queued & in-flight writes encountering remote-delete / sign-out / shutdown -> 0 dirty bindings.
void TestQueuedAndInFlightWriteRaces() {
  // 3a. In-flight bind encounters remote-delete between disk commit and UI reply.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.SeedDiskAndHydrate(
        MakeSignedInInstallConfig("alice@example.com", 2),
        {{"default", "p_main"}, {"profile-1", "p_work"}},
        {{"default", ""}, {"profile-1", "profiles/p_work/"}});
    h.CompleteInitialScan({"Default", "Profile 1"},
                          {{"Default", "alice@example.com", false},
                           {"Profile 1", "alice@example.com", false}});

    // Start async bind for Profile 1 -> p_work.
    const auto bind_dec = h.ctrl().ResolveOrAssignBucketForProfile(
        "Profile 1", "p_work", "alice@example.com");
    CHECK(bind_dec.kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(h.PendingGlobalWrites() == 1);

    // Phase 1: Disk commits the bind, UI reply NOT delivered yet.
    const auto bind_op = h.CommitNextGlobalDisk(true);
    CHECK(bind_op.has_value());

    // Remote-delete tombstone for p_work arrives in the gap before UI reply!
    const auto del_idx = MustParseIndex(R"({
      "schema_version": 1,
      "updated_at_ms": 900,
      "primary_profile_id": "p_main",
      "profiles": [
        {"id": "p_main", "name": "Main", "updated_at_ms": 100},
        {"id": "p_work", "updated_at_ms": 900, "deleted_at_ms": 900}
      ],
      "space_owners": []
    })");
    const auto obs_dec = h.ctrl().ObserveProfileIndex(del_idx, 2, "alice@example.com");
    CHECK(obs_dec.kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
    CHECK(!h.ctrl().CanApplySyncInboxResult("Profile 1", 2, &del_idx));

    // Phase 2: Deliver bind UI reply -> serial queue runs global.json (unlinked+pending),
    // then helper unlink, then clears helper_unlink_pending!
    CHECK(h.DeliverGlobalUiReply(*bind_op));
    const auto g_mark = h.CommitNextGlobalDisk(true);
    CHECK(g_mark.has_value());
    CHECK(h.DeliverGlobalUiReply(*g_mark));
    CHECK(h.PendingHelperUnlinks() == 1);
    const auto unlink_op = h.CommitNextHelperUnlinkDisk(true);
    CHECK(unlink_op.has_value());
    CHECK(h.DeliverHelperUnlinkUiReply(*unlink_op));
    const auto persist_clear_op = h.CommitNextGlobalDisk(true);
    CHECK(persist_clear_op.has_value());
    CHECK(h.DeliverGlobalUiReply(*persist_clear_op));

    // Verify converged disk + helper + zero local dir deletion.
    const auto* p1_b = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
    CHECK(p1_b != nullptr && p1_b->unlinked_remote_delete && !zan::IsHelperUnlinkPending(h.disk_global(), "p_work"));
    CHECK(h.helper_dir_bindings().count("profile-1") == 0);
    CHECK(h.helper_dir_bindings().count("default") == 1);
    CHECK(h.local_profile_dirs().at("profile-1") == true);
    CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
    CHECK(!h.ctrl().ShouldBlockUpload("Default"));
    CHECK(h.max_concurrent_global_writes() <= 1);
    CHECK(h.max_concurrent_helper_unlinks() <= 1);
  }

  // 3b. Queued bind rejected before disk write when remote-delete arrives while another write is in flight.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.SeedDiskAndHydrate(
        MakeSignedInInstallConfig("alice@example.com", 2),
        {{"default", "p_main"}},
        {{"default", ""}});
    h.CompleteInitialScan({"Default", "Profile 1"},
                          {{"Default", "alice@example.com", false},
                           {"Profile 1", "alice@example.com", false}});

    // Occupy the serial queue with a scope change.
    (void)h.ctrl().SetScope("extensions", true);
    CHECK(h.PendingGlobalWrites() == 1);

    // Queue a bind for Profile 1 -> p_dead.
    bool bind_cb_called = false;
    bool bind_cb_ok = true;
    std::string bind_cb_err;
    (void)h.ctrl().ResolveOrAssignBucketForProfile(
        "Profile 1", "p_dead", "alice@example.com",
        [&](bool ok, std::string err) {
          bind_cb_called = true;
          bind_cb_ok = ok;
          bind_cb_err = std::move(err);
        });

    // Remote-delete tombstone for p_dead arrives before the queued bind runs.
    const auto del_idx = MustParseIndex(R"({
      "schema_version": 1,
      "updated_at_ms": 950,
      "primary_profile_id": "p_main",
      "profiles": [
        {"id": "p_main", "name": "Main", "updated_at_ms": 100},
        {"id": "p_dead", "updated_at_ms": 950, "deleted_at_ms": 950}
      ],
      "space_owners": []
    })");
    (void)h.ctrl().ObserveProfileIndex(del_idx, 2, "alice@example.com");

    h.DrainAllOk();
    CHECK(bind_cb_called && !bind_cb_ok && bind_cb_err == "unlinked_remote_delete");
    CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") == nullptr);
  }

  // 3c. Queued & in-flight writes encountering SignOutBrowserWide or MarkShuttingDown -> 0 dirty bindings.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.SeedDiskAndHydrate(
        MakeSignedInInstallConfig("alice@example.com", 2),
        {{"default", "p_main"}},
        {{"default", ""}});
    h.CompleteInitialScan({"Default", "Profile 1"},
                          {{"Default", "alice@example.com", false},
                           {"Profile 1", "alice@example.com", false}});

    (void)h.ctrl().SetScope("extensions", true);
    bool bind_ok = true;
    (void)h.ctrl().ResolveOrAssignBucketForProfile(
        "Profile 1", "p_sec9", "alice@example.com",
        [&](bool ok, std::string) { bind_ok = ok; });
    (void)h.ctrl().SignOutBrowserWide();
    h.DrainAllOk();
    CHECK(!bind_ok);
    CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") == nullptr);
    CHECK(!h.disk_global().enabled);
  }

  // 3d. Shutdown between disk commit and UI reply drops queued writes with 0 post-shutdown disk commits.
  {
    zan::test_support::SyncAsyncRaceHarness h;
    h.SeedDiskAndHydrate(
        MakeSignedInInstallConfig("alice@example.com", 2),
        {{"default", "p_main"}},
        {{"default", ""}});
    h.CompleteInitialScan({"Default", "Profile 1"},
                          {{"Default", "alice@example.com", false},
                           {"Profile 1", "alice@example.com", false}});

    (void)h.ctrl().SetScope("extensions", true);
    bool queued_bind_ok = true;
    std::string queued_bind_err;
    (void)h.ctrl().ResolveOrAssignBucketForProfile(
        "Profile 1", "p_shut", "alice@example.com",
        [&](bool ok, std::string err) {
          queued_bind_ok = ok;
          queued_bind_err = std::move(err);
        });
    const auto op1 = h.CommitNextGlobalDisk(true);
    CHECK(op1.has_value());
    const uint64_t commits_before_shutdown = h.global_disk_commits();
    h.ctrl().MarkShuttingDown();
    CHECK(!queued_bind_ok && queued_bind_err == "shutting_down");
    CHECK(h.DeliverGlobalUiReply(*op1));
    CHECK(h.global_disk_commits() == commits_before_shutdown);
    CHECK(zan::FindProfileBucketBinding(h.disk_global(), "Profile 1") == nullptr);
  }
}

// 4. Unlink write failure (helper OR global.json) NEVER resumes upload AND
//    does NOT resurrect across same-account sign-out + re-login.
void TestUnlinkWriteFailureNoResumeAndNoSameAccountResurrection() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_work"}},
      {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h.CompleteInitialScan({"Default", "Profile 1"},
                        {{"Default", "alice@example.com", false},
                         {"Profile 1", "alice@example.com", false}});

  const auto del_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 1000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "updated_at_ms": 1000, "deleted_at_ms": 1000}
    ],
    "space_owners": []
  })");

  // Attempt 1: global.json write itself fails -> upload STILL blocked by observed index!
  bool cb1_ok = true;
  (void)h.ctrl().ObserveProfileIndex(
      del_idx, 2, "alice@example.com", [&](bool ok, std::string) { cb1_ok = ok; });
  const auto g1 = h.CommitNextGlobalDisk(false, "io_error");
  CHECK(g1.has_value());
  CHECK(h.DeliverGlobalUiReply(*g1));
  CHECK(!cb1_ok);
  CHECK(h.PendingHelperUnlinks() == 0);
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(!h.ctrl().CanApplySyncInboxResult("Profile 1", 2, &del_idx));
  CHECK(h.ctrl().ResolveOrAssignBucketForProfile("Profile 1", "p_new", "alice@example.com").reason ==
        "unlinked_remote_delete");

  // Sign out browser-wide and re-login with the SAME account alice@example.com
  // while global.json STILL has unlinked_remote_delete=false!
  (void)h.ctrl().SignOutBrowserWide();
  h.DrainAllOk();
  CHECK(!h.ctrl().config().enabled);
  const uint64_t gen_after_signout = h.ctrl().effective_auth_generation();
  (void)h.ctrl().SetSyncEnabled(true, gen_after_signout, {}, "alice@example.com");
  h.DrainAllOk();
  CHECK(h.ctrl().config().enabled);

  // Critical invariant: Profile 1 STILL blocked (zero resurrection across same-account re-login),
  // while Default primary profile continues syncing normally!
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(!h.ctrl().CanApplySyncInboxResult("Profile 1", gen_after_signout, nullptr));
  CHECK(h.ctrl().ResolveOrAssignBucketForProfile("Profile 1", "p_new", "alice@example.com").reason ==
        "unlinked_remote_delete");
  CHECK(!h.ctrl().ShouldBlockUpload("Default"));
  CHECK(h.ctrl().CanApplySyncInboxResult("Default", gen_after_signout, nullptr));

  // Attempt 2: global.json persists unlinked_remote_delete=true + helper_unlink_pending=true,
  // then helper fails with lock_timeout -> disk has unlinked=true & pending=true, upload STILL blocked!
  bool cb2_ok = true;
  (void)h.ctrl().ObserveProfileIndex(
      del_idx, gen_after_signout, "alice@example.com", [&](bool ok, std::string) { cb2_ok = ok; });
  const auto g2 = h.CommitNextGlobalDisk(true);
  CHECK(g2.has_value());
  CHECK(h.DeliverGlobalUiReply(*g2));
  const auto h2 = h.CommitNextHelperUnlinkDisk(false, "lock_timeout");
  CHECK(h2.has_value());
  CHECK(h.DeliverHelperUnlinkUiReply(*h2));
  CHECK(!cb2_ok);
  const auto* p1_pending = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  CHECK(p1_pending != nullptr && p1_pending->unlinked_remote_delete && zan::IsHelperUnlinkPending(h.disk_global(), "p_work"));
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));

  // Attempt 3: retry succeeds -> helper removes binding and clears helper_unlink_pending.
  (void)h.ctrl().ObserveProfileIndex(del_idx, gen_after_signout, "alice@example.com");
  h.DrainAllOk();
  const auto* p1_b = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  CHECK(p1_b != nullptr && p1_b->unlinked_remote_delete && !zan::IsHelperUnlinkPending(h.disk_global(), "p_work"));
}

// 5. Routine needs_helper_verification allows 10/10 normal primary inbox merges.
void TestRoutineHelperVerificationAllowsPrimaryInboxMerge() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.SeedDiskAndHydrate(
      MakeSignedInInstallConfig("alice@example.com", 4),
      {{"default", "p_main"}},
      {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  CHECK(h.ctrl().BeginHelperRefresh(/*force_rerun=*/true));
  CHECK(h.ctrl().needs_helper_verification());
  const auto live_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 2000,
    "primary_profile_id": "p_main",
    "profiles": [{"id": "p_main", "name": "Main", "updated_at_ms": 2000}],
    "space_owners": []
  })");

  int allowed = 0;
  for (int i = 0; i < 10; ++i) {
    if (h.ctrl().CanApplySyncInboxResult("Default", 4, &live_idx)) ++allowed;
  }
  CHECK(allowed == 10);

  // Out-of-order / late helper refresh completion settles cleanly.
  zan::HelperInstallStateSnapshot snap;
  snap.valid = true;
  snap.migrated = true;
  snap.account_email = "alice@example.com";
  snap.auth_generation = 4;
  snap.primary_root_slug = "default";
  (void)h.ctrl().FinishHelperRefresh(snap);
  h.DrainAllOk();
  CHECK(!h.ctrl().needs_helper_verification());
  CHECK(h.ctrl().CanApplySyncInboxResult("Default", 4, &live_idx));
}

// 6. Cross-window sign-out uncommitted transition period aborts inbox apply.
void TestCrossWindowSignOutUncommittedTransitionAbortsApply() {
  zan::test_support::SyncAsyncRaceHarness h;
  h.SeedDiskAndHydrate(
      MakeSignedInInstallConfig("alice@example.com", 5),
      {{"default", "p_main"}},
      {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  const auto live_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 3000,
    "primary_profile_id": "p_main",
    "profiles": [{"id": "p_main", "name": "Main", "updated_at_ms": 3000}],
    "space_owners": []
  })");
  CHECK(h.ctrl().CanApplySyncInboxResult("Default", 5, &live_idx));

  // Window B initiates SignOutBrowserWide; write is NOT yet committed on disk!
  (void)h.ctrl().SignOutBrowserWide();
  CHECK(h.PendingGlobalWrites() == 1);
  CHECK(h.ctrl().config().enabled);  // Committed config still shows old enabled=true.
  CHECK(h.ctrl().has_uncommitted_high_water_generation());

  // Window A's in-flight sync from gen=5 MUST abort apply immediately!
  CHECK(!h.ctrl().CanApplySyncInboxResult("Default", 5, &live_idx));
  CHECK(h.ctrl().ObserveProfileIndex(live_idx, 5, "alice@example.com").kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);

  // Even after disk commits sign-out but BEFORE UI reply arrives: still aborted!
  const auto so_op = h.CommitNextGlobalDisk(true);
  CHECK(so_op.has_value());
  CHECK(!h.ctrl().CanApplySyncInboxResult("Default", 5, &live_idx));
  CHECK(h.DeliverGlobalUiReply(*so_op));
  CHECK(!h.ctrl().CanApplySyncInboxResult("Default", 5, &live_idx));
}

// 7. BuildSyncHelperArgv supports unlink-profile with --install-dir, --bucket, --expected-email.
void TestUnlinkProfileCliArgvBuilder() {
  CHECK(zan::IsAllowedSyncSubcommand("unlink-profile"));
  zan::SyncHelperCommandInput in;
  in.subcommand = "unlink-profile";
  in.user_data_dir = "/data/zan-udd";
  in.profile_slug = "profile-1";
  in.expected_email = "alice@example.com";
  in.install_args = {"/data/zan-udd", "p_work", "default", ""};
  const auto argv = zan::BuildSyncHelperArgv(in);
  auto has_pair = [&](std::string_view k, std::string_view v) {
    for (size_t i = 0; i + 1 < argv.size(); ++i)
      if (argv[i] == k && argv[i + 1] == v) return true;
    return false;
  };
  CHECK(!argv.empty() && argv[0] == "unlink-profile");
  CHECK(has_pair("--data-dir", "/data/zan-udd"));
  CHECK(has_pair("--install-dir", "/data/zan-udd"));
  CHECK(has_pair("--profile", "profile-1"));
  CHECK(has_pair("--bucket", "p_work"));
  CHECK(has_pair("--expected-email", "alice@example.com"));
}

// 8. P1-1 regression: stale updated_at_ms index containing tombstone is rejected
//    with "stale_profile_index" and triggers 0 unlinks.
void TestStaleProfileIndexRejectedZeroUnlink() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_work"}},
      {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h.CompleteInitialScan({"Default", "Profile 1"},
                        {{"Default", "alice@example.com", false},
                         {"Profile 1", "alice@example.com", false}});

  const auto newer_live = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 2000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "name": "Work", "updated_at_ms": 2000}
    ],
    "space_owners": []
  })");
  CHECK(h.ctrl().ObserveProfileIndex(newer_live, 2, "alice@example.com").kind ==
        zan::InstallDecisionKind::kAccept);

  // Out-of-order older index (updated_at_ms=1000 < 2000) with tombstone for p_work.
  const auto older_tomb = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 1000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "updated_at_ms": 1000, "deleted_at_ms": 1000}
    ],
    "space_owners": []
  })");
  bool stale_cb_called = false;
  bool stale_cb_ok = true;
  std::string stale_cb_err;
  const auto dec = h.ctrl().ObserveProfileIndex(
      older_tomb, 2, "alice@example.com", [&](bool ok, std::string err) {
        stale_cb_called = true;
        stale_cb_ok = ok;
        stale_cb_err = std::move(err);
      });
  CHECK(dec.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(dec.reason == "stale_profile_index");
  CHECK(stale_cb_called && !stale_cb_ok && stale_cb_err == "stale_profile_index");
  CHECK(h.PendingHelperUnlinks() == 0 && h.helper_unlink_attempts() == 0);
  CHECK(!h.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(h.ctrl().CanApplySyncInboxResult("Profile 1", 2, &newer_live));
  const auto* p1_b = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  CHECK(p1_b != nullptr && !p1_b->unlinked_remote_delete);
}

// 9. P1-2 regression: helper bucket_mismatch error prevents Host from advancing
//    unlinked_remote_delete, preserving retry/recheck.
void TestBucketMismatchHelperFailureDoesNotAdvanceHostState() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_work"}},
      {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h.CompleteInitialScan({"Default", "Profile 1"},
                        {{"Default", "alice@example.com", false},
                         {"Profile 1", "alice@example.com", false}});

  const auto del_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 3000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "updated_at_ms": 3000, "deleted_at_ms": 3000}
    ],
    "space_owners": []
  })");
  bool cb_ok = true;
  std::string cb_err;
  (void)h.ctrl().ObserveProfileIndex(
      del_idx, 2, "alice@example.com", [&](bool ok, std::string err) {
        cb_ok = ok;
        cb_err = std::move(err);
      });
  const auto g1 = h.CommitNextGlobalDisk(true);
  CHECK(g1.has_value());
  CHECK(h.DeliverGlobalUiReply(*g1));
  const auto hop = h.CommitNextHelperUnlinkDisk(
      false, "unlink-profile rejected: bucket_mismatch");
  CHECK(hop.has_value());
  CHECK(h.DeliverHelperUnlinkUiReply(*hop));
  // Clearing helper_unlink_pending so we stop retrying against the newer disk bucket.
  const auto g2 = h.CommitNextGlobalDisk(true);
  CHECK(g2.has_value());
  CHECK(h.DeliverGlobalUiReply(*g2));
  CHECK(!cb_ok && cb_err == "unlink-profile rejected: bucket_mismatch");
  CHECK(h.helper_dir_bindings().at("profile-1") == "p_work");  // Helper disk untouched.
  const auto* p1_b = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  CHECK(p1_b != nullptr && p1_b->unlinked_remote_delete && !zan::IsHelperUnlinkPending(h.disk_global(), "p_work"));
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
}

// 10. P2 regression: NotInCloudCatalog (absent without tombstone, per profiles.pion:635-647)
//     never triggers unlink and never blocks primary catalog pulls.
void TestNotInCloudCatalogNeverUnlinksOrBlocksPrimary() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_work"}},
      {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h.CompleteInitialScan({"Default", "Profile 1"},
                        {{"Default", "alice@example.com", false},
                         {"Profile 1", "alice@example.com", false}});

  const auto missing_sec = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 4000,
    "primary_profile_id": "p_main",
    "profiles": [{"id": "p_main", "name": "Main", "updated_at_ms": 100}],
    "space_owners": []
  })");
  const auto dec = h.ctrl().ObserveProfileIndex(missing_sec, 2, "alice@example.com");
  CHECK(dec.kind == zan::InstallDecisionKind::kAccept && !dec.state_mutated);
  CHECK(h.helper_unlink_attempts() == 0);
  CHECK(!h.ctrl().ShouldBlockUpload("Default"));
  CHECK(h.ctrl().CanApplySyncInboxResult("Default", 2, &missing_sec));
  CHECK(!h.ctrl().ShouldBlockUpload("Profile 1"));
  const auto* p1_b = zan::FindProfileBucketBinding(h.disk_global(), "Profile 1");
  CHECK(p1_b != nullptr && !p1_b->unlinked_remote_delete);
}

// 11. P1-3 regression: empty-email ObserveProfileIndex rejected fail-closed and
//     account-scoped index never leaks across different accounts.
void TestEmptyEmailObserveRejectedAndCrossAccountIndexIsolated() {
  zan::test_support::SyncAsyncRaceHarness h;
  zan::InstallSyncConfig signed_out;
  signed_out.migrated = true;
  signed_out.feature_enabled = true;
  signed_out.enabled = false;
  signed_out.primary_profile_slug = "default";
  signed_out.auth_generation = 1;
  signed_out.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Default", "primary", "", true, false, false, false});
  signed_out.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h.SeedDiskAndHydrate(signed_out, {{"default", "p_main"}, {"profile-1", "p_work"}},
                       {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h.CompleteInitialScan({"Default", "Profile 1"},
                        {{"Default", "", false}, {"Profile 1", "", false}});

  const auto del_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 5000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "updated_at_ms": 5000, "deleted_at_ms": 5000}
    ],
    "space_owners": []
  })");
  const auto empty_dec = h.ctrl().ObserveProfileIndex(del_idx, 1, "");
  CHECK(empty_dec.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(empty_dec.reason == "missing_account_email");

  // Sign in as alice@example.com, observe tombstone (fail write), switch to bob@example.com:
  // Alice's observed index must NOT block Bob's account.
  (void)h.ctrl().SetSyncEnabled(true, 1, {}, "alice@example.com");
  h.DrainAllOk();
  // Explicit mismatched email in ObserveProfileIndex must be rejected immediately.
  const auto mismatch_dec = h.ctrl().ObserveProfileIndex(del_idx, 1, "bob@example.com");
  CHECK(mismatch_dec.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(mismatch_dec.reason == "account_mismatch");
  CHECK(h.PendingGlobalWrites() == 0 && h.helper_unlink_attempts() == 0);

  (void)h.ctrl().ObserveProfileIndex(del_idx, 1, "alice@example.com");
  h.DrainAllOk();
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));

  (void)h.ctrl().SignOutBrowserWide();
  h.DrainAllOk();
  const uint64_t g2 = h.ctrl().effective_auth_generation();
  (void)h.ctrl().SetSyncEnabled(true, g2, {}, "bob@example.com");
  h.DrainAllOk();
  CHECK(!h.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(h.ctrl().CanApplySyncInboxResult("Profile 1", g2, nullptr));
}

// 12. P1-1 regression: unlink-profile exit code judgement never reads stale status.json.
void TestUnlinkProfileExitCodeResultIgnoresStaleStatus() {
  // exit 1 (e.g. bucket_mismatch) MUST return error regardless of old paused_reauth status.json.
  const auto err_res = zan::ResolveUnlinkProfileCommandResult(1, false, false, "bucket_mismatch");
  CHECK(err_res.state == "error" && err_res.message == "bucket_mismatch");
  // exit 0 MUST return ok regardless of old error status.json.
  const auto ok_res = zan::ResolveUnlinkProfileCommandResult(0, false, false);
  CHECK(ok_res.state == "ok");
  CHECK(zan::ResolveUnlinkProfileCommandResult(0, true, false).state == "error");
  CHECK(zan::ResolveUnlinkProfileCommandResult(0, false, true).state == "error");
}

// 13. P1-2 regression: (i) lock_timeout + newer primary-only index still blocks secondary;
//     (ii) lock_timeout + restart rehydrate stays blocked and auto-retries unlink-profile.
void TestLockTimeoutPartialIndexAndRestartRehydrateAutoRetry() {
  zan::test_support::SyncAsyncRaceHarness h1;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h1.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_work"}},
      {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h1.CompleteInitialScan({"Default", "Profile 1"},
                         {{"Default", "alice@example.com", false},
                          {"Profile 1", "alice@example.com", false}});

  const auto del_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 6000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "updated_at_ms": 6000, "deleted_at_ms": 6000}
    ],
    "space_owners": []
  })");
  (void)h1.ctrl().ObserveProfileIndex(del_idx, 2, "alice@example.com");
  const auto g1 = h1.CommitNextGlobalDisk(true);
  CHECK(g1.has_value());
  CHECK(h1.DeliverGlobalUiReply(*g1));
  const auto hop1 = h1.CommitNextHelperUnlinkDisk(false, "lock_timeout");
  CHECK(hop1.has_value());
  CHECK(h1.DeliverHelperUnlinkUiReply(*hop1));
  CHECK(h1.ctrl().ShouldBlockUpload("Profile 1"));

  // (i) Newer primary-only index (omitting p_work) MUST NOT clear the observed tombstone!
  const auto primary_only = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 7000,
    "primary_profile_id": "p_main",
    "profiles": [{"id": "p_main", "name": "Main", "updated_at_ms": 7000}],
    "space_owners": []
  })");
  (void)h1.ctrl().ObserveProfileIndex(primary_only, 2, "alice@example.com");
  // Fail helper retry again to simulate ongoing lock contention.
  if (const auto hop2 = h1.CommitNextHelperUnlinkDisk(false, "lock_timeout")) {
    CHECK(h1.DeliverHelperUnlinkUiReply(*hop2));
  }
  CHECK(h1.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(!h1.ctrl().CanApplySyncInboxResult("Profile 1", 2, &primary_only));
  CHECK(!h1.ctrl().ShouldBlockUpload("Default"));
  CHECK(h1.ctrl().CanApplySyncInboxResult("Default", 2, &primary_only));

  // (ii) Simulate browser restart: new harness rehydrates from disk_global().
  zan::test_support::SyncAsyncRaceHarness h2;
  h2.SeedDiskAndHydrate(h1.disk_global(), h1.helper_dir_bindings(), h1.helper_dir_prefixes());
  // Auto-dispatched helper unlink retry on hydrate!
  CHECK(h2.PendingHelperUnlinks() == 1);
  CHECK(h2.ctrl().ShouldBlockUpload("Profile 1"));
  h2.DrainAllOk();
  CHECK(h2.helper_dir_bindings().count("profile-1") == 0);
  const auto* p1_after = zan::FindProfileBucketBinding(h2.disk_global(), "Profile 1");
  CHECK(p1_after != nullptr && p1_after->unlinked_remote_delete && !zan::IsHelperUnlinkPending(h2.disk_global(), "p_work"));
  h2.CompleteInitialScan({"Default", "Profile 1"},
                         {{"Default", "alice@example.com", false},
                          {"Profile 1", "alice@example.com", false}});
  CHECK(h2.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(!h2.ctrl().ShouldBlockUpload("Default"));
}

// 14. P2-2 regression: duplicate ObserveProfileIndex coalesces callback (never fires early)
//     and multi-target unlink barrier fires once after all targets finish, propagating failure.
void TestDuplicateObserveCoalescingAndMultiTargetBarrier() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_w1", "", false, false, false, false});
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 2", "p_w2", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_w1"}, {"profile-2", "p_w2"}},
      {{"default", ""}, {"profile-1", "profiles/p_w1/"}, {"profile-2", "profiles/p_w2/"}});
  h.CompleteInitialScan({"Default", "Profile 1", "Profile 2"},
                        {{"Default", "alice@example.com", false},
                         {"Profile 1", "alice@example.com", false},
                         {"Profile 2", "alice@example.com", false}});

  const auto two_del = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 8000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_w1", "updated_at_ms": 8000, "deleted_at_ms": 8000},
      {"id": "p_w2", "updated_at_ms": 8000, "deleted_at_ms": 8000}
    ],
    "space_owners": []
  })");

  int cb1_calls = 0, cb2_calls = 0;
  bool cb1_ok = true, cb2_ok = true;
  (void)h.ctrl().ObserveProfileIndex(two_del, 2, "alice@example.com", [&](bool ok, std::string) {
    ++cb1_calls; cb1_ok = ok;
  });
  // Duplicate observation while writes are in flight: must NOT fire early!
  (void)h.ctrl().ObserveProfileIndex(two_del, 2, "alice@example.com", [&](bool ok, std::string) {
    ++cb2_calls; cb2_ok = ok;
  });
  CHECK(cb1_calls == 0 && cb2_calls == 0);

  // Single batch global.json write commits BOTH p_w1 and p_w2 atomically!
  const auto g_batch = h.CommitNextGlobalDisk(true); CHECK(g_batch.has_value()); CHECK(h.DeliverGlobalUiReply(*g_batch));
  // Target 1 helper succeeds + clears pending.
  const auto h1 = h.CommitNextHelperUnlinkDisk(true); CHECK(h1.has_value()); CHECK(h.DeliverHelperUnlinkUiReply(*h1));
  const auto g1c = h.CommitNextGlobalDisk(true); CHECK(g1c.has_value()); CHECK(h.DeliverGlobalUiReply(*g1c));
  // Still 0 callbacks because target 2 has not settled yet!
  CHECK(cb1_calls == 0 && cb2_calls == 0);

  // Target 2 fails at helper step -> BOTH callbacks fire ONCE with ok=false!
  const auto h2 = h.CommitNextHelperUnlinkDisk(false, "lock_timeout"); CHECK(h2.has_value()); CHECK(h.DeliverHelperUnlinkUiReply(*h2));
  CHECK(cb1_calls == 1 && !cb1_ok);
  CHECK(cb2_calls == 1 && !cb2_ok);
}

// 15. R4 P1-1: Dual-target delete persists BOTH targets in one batch global.json write before
//     any helper runs, so crash/restart mid-way keeps BOTH blocked and auto-flushes both.
void TestDualTargetMidFlightRestartBlocksBoth() {
  zan::test_support::SyncAsyncRaceHarness h1;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_w1", "", false, false, false, false});
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 2", "p_w2", "", false, false, false, false});
  h1.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_w1"}, {"profile-2", "p_w2"}},
      {{"default", ""}, {"profile-1", "profiles/p_w1/"}, {"profile-2", "profiles/p_w2/"}});
  h1.CompleteInitialScan({"Default", "Profile 1", "Profile 2"},
                         {{"Default", "alice@example.com", false},
                          {"Profile 1", "alice@example.com", false},
                          {"Profile 2", "alice@example.com", false}});

  const auto two_del = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 9000,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_w1", "updated_at_ms": 9000, "deleted_at_ms": 9000},
      {"id": "p_w2", "updated_at_ms": 9000, "deleted_at_ms": 9000}
    ],
    "space_owners": []
  })");
  (void)h1.ctrl().ObserveProfileIndex(two_del, 2, "alice@example.com");
  const auto g_batch = h1.CommitNextGlobalDisk(true);
  CHECK(g_batch.has_value());
  CHECK(h1.DeliverGlobalUiReply(*g_batch));
  // Crash/restart right after batch global write while helper #1 is still in flight!
  CHECK(h1.PendingHelperUnlinks() == 1);

  zan::test_support::SyncAsyncRaceHarness h2;
  h2.SeedDiskAndHydrate(h1.disk_global(), h1.helper_dir_bindings(), h1.helper_dir_prefixes());
  h2.CompleteInitialScan({"Default", "Profile 1", "Profile 2"},
                         {{"Default", "alice@example.com", false},
                          {"Profile 1", "alice@example.com", false},
                          {"Profile 2", "alice@example.com", false}});
  CHECK(h2.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(h2.ctrl().ShouldBlockUpload("Profile 2"));
  CHECK(!h2.ctrl().ShouldBlockUpload("Default"));
  h2.DrainAllOk();
  CHECK(h2.helper_dir_bindings().count("profile-1") == 0);
  CHECK(h2.helper_dir_bindings().count("profile-2") == 0);
}

// 16. R4 P1-2: Composite (account_email, bucket_id) key prevents A->B->A overwrite.
void TestCompositeAccountBucketKeySurvivesABASwitch() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_shared", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_shared"}},
      {{"default", ""}, {"profile-1", "profiles/p_shared/"}});
  h.CompleteInitialScan({"Default", "Profile 1"},
                        {{"Default", "", false},
                         {"Profile 1", "", false}});

  const auto del_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 9100,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_shared", "updated_at_ms": 9100, "deleted_at_ms": 9100}
    ],
    "space_owners": []
  })");
  // Account A deletes p_shared.
  (void)h.ctrl().ObserveProfileIndex(del_idx, 2, "alice@example.com");
  h.DrainAllOk();
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));

  // Switch to Account B: not blocked yet; then Account B also deletes p_shared.
  (void)h.ctrl().SignOutBrowserWide(); h.DrainAllOk();
  const uint64_t g_b = h.ctrl().effective_auth_generation();
  (void)h.ctrl().SetSyncEnabled(true, g_b, {}, "bob@example.com"); h.DrainAllOk();
  CHECK(!h.ctrl().ShouldBlockUpload("Profile 1"));
  (void)h.ctrl().ObserveProfileIndex(del_idx, g_b, "bob@example.com"); h.DrainAllOk();
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));

  // Switch back to Account A: A's composite record MUST still be intact -> blocked!
  (void)h.ctrl().SignOutBrowserWide(); h.DrainAllOk();
  const uint64_t g_a2 = h.ctrl().effective_auth_generation();
  (void)h.ctrl().SetSyncEnabled(true, g_a2, {}, "alice@example.com"); h.DrainAllOk();
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
  const auto* p1_a = zan::FindProfileBucketBinding(h.ctrl().config(), "Profile 1");
  CHECK(p1_a != nullptr && zan::IsUnlinkedRemoteDeleteActiveForAccount(h.ctrl().config(), *p1_a));

  // Switch to Account C: unaffected -> unlinkedRemoteDelete UI flag & upload check both false.
  (void)h.ctrl().SignOutBrowserWide(); h.DrainAllOk();
  const uint64_t g_c = h.ctrl().effective_auth_generation();
  (void)h.ctrl().SetSyncEnabled(true, g_c, {}, "carol@example.com"); h.DrainAllOk();
  CHECK(!h.ctrl().ShouldBlockUpload("Profile 1"));
  const auto* p1_c = zan::FindProfileBucketBinding(h.ctrl().config(), "Profile 1");
  CHECK(p1_c != nullptr && !zan::IsUnlinkedRemoteDeleteActiveForAccount(h.ctrl().config(), *p1_c));
}

// 17. R4 P1-3: 3-arg bridge path exit_code=3 -> "bucket_mismatch" -> clears pending,
//     restart schedules 0 retries while keeping upload blocked.
void TestBridgeExitCode3BucketMismatchClearsPendingAndStopsRestartRetry() {
  const auto st = zan::ResolveUnlinkProfileCommandResult(3, false, false);
  CHECK(st.state == "error" && st.message == "bucket_mismatch");

  zan::test_support::SyncAsyncRaceHarness h1;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_work", "", false, false, false, false});
  h1.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_work"}},
      {{"default", ""}, {"profile-1", "profiles/p_work/"}});
  h1.CompleteInitialScan({"Default", "Profile 1"},
                         {{"Default", "alice@example.com", false},
                          {"Profile 1", "alice@example.com", false}});

  const auto del_idx = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 9200,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_work", "updated_at_ms": 9200, "deleted_at_ms": 9200}
    ],
    "space_owners": []
  })");
  (void)h1.ctrl().ObserveProfileIndex(del_idx, 2, "alice@example.com");
  const auto g1 = h1.CommitNextGlobalDisk(true); CHECK(g1.has_value()); CHECK(h1.DeliverGlobalUiReply(*g1));
  const auto hop = h1.CommitNextHelperUnlinkDisk(false, st.message);
  CHECK(hop.has_value()); CHECK(h1.DeliverHelperUnlinkUiReply(*hop));
  const auto g2 = h1.CommitNextGlobalDisk(true); CHECK(g2.has_value()); CHECK(h1.DeliverGlobalUiReply(*g2));
  CHECK(!zan::IsHelperUnlinkPending(h1.disk_global(), "p_work", "alice@example.com"));

  zan::test_support::SyncAsyncRaceHarness h2;
  h2.SeedDiskAndHydrate(h1.disk_global(), h1.helper_dir_bindings(), h1.helper_dir_prefixes());
  CHECK(h2.PendingHelperUnlinks() == 0);
  CHECK(h2.ctrl().ShouldBlockUpload("Profile 1"));
}

// 18. R4 P1-4 + P2-1 + P2-2: Primary remote delete by real primary_profile_id pauses host
//     with 0 helper calls; literal "primary" tombstone does NOT pause primary; empty email
//     while signed in is rejected; equal-timestamp replays stay deduplicated.
void TestPrimaryRealTombstoneEmptyEmailRejectAndDedupReplay() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  h.SeedDiskAndHydrate(cfg, {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  // (b) Literal "primary" tombstoned while real primary_profile_id="p_main" is alive -> NOT blocked.
  const auto alias_del = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 9300,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "primary", "updated_at_ms": 9300, "deleted_at_ms": 9300}
    ],
    "space_owners": []
  })");
  // P2-1: empty account_email while signed in MUST be rejected!
  const auto rej = h.ctrl().ObserveProfileIndex(alias_del, 2, "");
  CHECK(rej.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(rej.reason == "missing_account_email");

  // Valid email with literal "primary" tombstone -> primary stays active.
  (void)h.ctrl().ObserveProfileIndex(alias_del, 2, "alice@example.com");
  h.DrainAllOk();
  CHECK(!h.ctrl().ShouldBlockUpload("Default"));
  CHECK(h.ctrl().CanApplySyncInboxResult("Default", 2, &alias_del));

  // (a) Real primary_profile_id="p_main" tombstoned -> primary blocked, canApply=0, helper_calls=0.
  const auto main_del = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 9400,
    "primary_profile_id": "p_main",
    "profiles": [{"id": "p_main", "updated_at_ms": 9400, "deleted_at_ms": 9400}],
    "space_owners": []
  })");
  (void)h.ctrl().ObserveProfileIndex(main_del, 2, "alice@example.com");
  h.DrainAllOk();
  // P2-2: equal-timestamp replay stays idempotent and deduplicated.
  (void)h.ctrl().ObserveProfileIndex(main_del, 2, "alice@example.com");
  h.DrainAllOk();
  CHECK(h.ctrl().ShouldBlockUpload("Default"));
  CHECK(!h.ctrl().CanApplySyncInboxResult("Default", 2, &main_del));
  CHECK(h.helper_unlink_attempts() == 0);
  CHECK(!zan::IsHelperUnlinkPending(h.disk_global(), "primary", "alice@example.com"));
}

// 19. R5: Duplicate dual-target ObserveProfileIndex arriving AFTER batch global.json reply
//     while both kFlushHelperUnlink intents are in-flight/queued must coalesce with zero extra
//     global writes, zero extra helper calls, and must never re-enable helperUnlinkPending
//     after exit 3 (bucket_mismatch) + exit 0 settle.
void TestDuplicateDualTargetObserveDuringInFlightHelperFlushesCoalescesCleanly() {
  zan::test_support::SyncAsyncRaceHarness h;
  auto cfg = MakeSignedInInstallConfig("alice@example.com", 2);
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 1", "p_w1", "", false, false, false, false});
  cfg.bucket_bindings.push_back(
      zan::ProfileBucketBinding{"Profile 2", "p_w2", "", false, false, false, false});
  h.SeedDiskAndHydrate(
      cfg,
      {{"default", "p_main"}, {"profile-1", "p_w1"}, {"profile-2", "p_w2"}},
      {{"default", ""}, {"profile-1", "profiles/p_w1/"}, {"profile-2", "profiles/p_w2/"}});
  h.CompleteInitialScan({"Default", "Profile 1", "Profile 2"},
                        {{"Default", "alice@example.com", false},
                         {"Profile 1", "alice@example.com", false},
                         {"Profile 2", "alice@example.com", false}});

  const auto two_del = MustParseIndex(R"({
    "schema_version": 1,
    "updated_at_ms": 9500,
    "primary_profile_id": "p_main",
    "profiles": [
      {"id": "p_main", "name": "Main", "updated_at_ms": 100},
      {"id": "p_w1", "updated_at_ms": 9500, "deleted_at_ms": 9500},
      {"id": "p_w2", "updated_at_ms": 9500, "deleted_at_ms": 9500}
    ],
    "space_owners": []
  })");

  int cb1_calls = 0, cb2_calls = 0;
  bool cb1_ok = true, cb2_ok = true;
  (void)h.ctrl().ObserveProfileIndex(two_del, 2, "alice@example.com", [&](bool ok, std::string) {
    ++cb1_calls; cb1_ok = ok;
  });
  const auto g_batch = h.CommitNextGlobalDisk(true);
  CHECK(g_batch.has_value());
  CHECK(h.DeliverGlobalUiReply(*g_batch));
  const uint64_t writes_after_batch = h.ctrl().persisted_write_count();

  // Second dual-target ObserveProfileIndex arrives right after batch global reply while
  // helper 1 is in flight and helper 2 is queued!
  (void)h.ctrl().ObserveProfileIndex(two_del, 2, "alice@example.com", [&](bool ok, std::string) {
    ++cb2_calls; cb2_ok = ok;
  });
  CHECK(cb1_calls == 0 && cb2_calls == 0);
  CHECK(h.PendingGlobalWrites() == 0);

  // Helper 1 returns exit 3 (bucket_mismatch via 3-arg bridge mapper) -> clears pending1.
  const auto mm_st = zan::ResolveUnlinkProfileCommandResult(3, false, false);
  CHECK(mm_st.state == "error" && mm_st.message == "bucket_mismatch");
  const auto h1 = h.CommitNextHelperUnlinkDisk(false, mm_st.message);
  CHECK(h1.has_value()); CHECK(h.DeliverHelperUnlinkUiReply(*h1));
  const auto g1c = h.CommitNextGlobalDisk(true);
  CHECK(g1c.has_value()); CHECK(h.DeliverGlobalUiReply(*g1c));
  CHECK(cb1_calls == 0 && cb2_calls == 0);

  // Helper 2 returns exit 0 -> clears pending2, both callbacks fire once with ok=false.
  const auto h2 = h.CommitNextHelperUnlinkDisk(true);
  CHECK(h2.has_value()); CHECK(h.DeliverHelperUnlinkUiReply(*h2));
  const auto g2c = h.CommitNextGlobalDisk(true);
  CHECK(g2c.has_value()); CHECK(h.DeliverGlobalUiReply(*g2c));

  CHECK(cb1_calls == 1 && !cb1_ok);
  CHECK(cb2_calls == 1 && !cb2_ok);
  CHECK(h.helper_unlink_attempts() == 2);
  // Only the 2 clear-pending writes occurred after batch (0 extra kUnlinkRemote writes).
  CHECK(h.ctrl().persisted_write_count() == writes_after_batch + 2);
  CHECK(h.PendingGlobalWrites() == 0 && h.PendingHelperUnlinks() == 0);
  CHECK(!zan::IsHelperUnlinkPending(h.disk_global(), "p_w1", "alice@example.com"));
  CHECK(!zan::IsHelperUnlinkPending(h.disk_global(), "p_w2", "alice@example.com"));
  CHECK(h.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(h.ctrl().ShouldBlockUpload("Profile 2"));

  // Restart: 0 retry jobs, both remain blocked.
  zan::test_support::SyncAsyncRaceHarness h_restart;
  h_restart.SeedDiskAndHydrate(h.disk_global(), h.helper_dir_bindings(), h.helper_dir_prefixes());
  CHECK(h_restart.PendingHelperUnlinks() == 0);
  CHECK(h_restart.ctrl().ShouldBlockUpload("Profile 1"));
  CHECK(h_restart.ctrl().ShouldBlockUpload("Profile 2"));
}

}  // namespace

int main() {
  TestParseInboxProfileIndexStrictValidation();
  TestPrimaryAliasHardIsolation();
  TestQueuedAndInFlightWriteRaces();
  TestUnlinkWriteFailureNoResumeAndNoSameAccountResurrection();
  TestRoutineHelperVerificationAllowsPrimaryInboxMerge();
  TestCrossWindowSignOutUncommittedTransitionAbortsApply();
  TestUnlinkProfileCliArgvBuilder();
  TestStaleProfileIndexRejectedZeroUnlink();
  TestBucketMismatchHelperFailureDoesNotAdvanceHostState();
  TestNotInCloudCatalogNeverUnlinksOrBlocksPrimary();
  TestEmptyEmailObserveRejectedAndCrossAccountIndexIsolated();
  TestUnlinkProfileExitCodeResultIgnoresStaleStatus();
  TestLockTimeoutPartialIndexAndRestartRehydrateAutoRetry();
  TestDuplicateObserveCoalescingAndMultiTargetBarrier();
  TestDualTargetMidFlightRestartBlocksBoth();
  TestCompositeAccountBucketKeySurvivesABASwitch();
  TestBridgeExitCode3BucketMismatchClearsPendingAndStopsRestartRetry();
  TestPrimaryRealTombstoneEmptyEmailRejectAndDedupReplay();
  TestDuplicateDualTargetObserveDuringInFlightHelperFlushesCoalescesCleanly();
  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "zan_sync_remote_delete_policy_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
