#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"
#include "chrome/browser/ui/zan/zan_sync_scheduler.h"

#include <cstdlib>
#include <deque>
#include <iostream>
#include <string>
#include <utility>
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

struct AsyncGlobalWriter {
  struct InFlight {
    zan::InstallSyncConfig candidate;
    zan::InstallSyncControllerCore::PersistDoneCallback done;
  };
  std::deque<InFlight> pending;
  std::vector<zan::InstallSyncConfig> committed_log;
  size_t max_concurrent_observed = 0;

  zan::InstallSyncControllerCore::PersistFn MakePersistFn() {
    return [this](const zan::InstallSyncConfig& cand,
                  zan::InstallSyncControllerCore::PersistDoneCallback done) {
      pending.push_back(InFlight{cand, std::move(done)});
      if (pending.size() > max_concurrent_observed) {
        max_concurrent_observed = pending.size();
      }
    };
  }

  void CompleteNext(bool ok, std::string err = {}) {
    CHECK(!pending.empty());
    if (pending.empty()) return;
    InFlight cur = std::move(pending.front());
    pending.pop_front();
    if (ok) committed_log.push_back(cur.candidate);
    if (cur.done) cur.done(ok, std::move(err));
  }

  void DrainAllOk() {
    while (!pending.empty()) CompleteNext(true);
  }
};

// 1. Strict single-writer FIFO queue + failure isolation.
void TestSingleWriterFifoQueueAndFailureIsolation() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.primary_profile_slug = "default";
  CHECK(ctrl.HydrateFromGlobal(init, true).kind ==
        zan::InstallDecisionKind::kAccept);

  zan::InstallSyncConfig bogus;
  bogus.auth_generation = 999;
  CHECK(ctrl.HydrateFromGlobal(bogus, true).reason == "already_hydrated");
  CHECK(ctrl.config().auth_generation == 0);

  std::vector<std::string> completion_order;
  ctrl.EnqueueConfigCommit(
      [](zan::InstallSyncConfig& c) {
        c.account_email = "alice@example.com";
        c.auth_generation = 1;
        return true;
      },
      [&](bool ok, std::string) {
        CHECK(ok);
        completion_order.push_back("w1_account");
      });
  ctrl.EnqueueConfigCommit(
      [](zan::InstallSyncConfig& c) {
        return zan::ResolveOrAssignSyncBucket(c, "Default").has_value();
      },
      [&](bool ok, std::string) {
        CHECK(ok);
        completion_order.push_back("w2_default_bucket");
      });
  ctrl.EnqueueConfigCommit(
      [](zan::InstallSyncConfig& c) {
        c.tabs = c.spaces = true;
        c.has_explicit_scopes = true;
        return true;
      },
      [&](bool ok, std::string) {
        CHECK(ok);
        completion_order.push_back("w3_scopes");
      });

  CHECK(ctrl.write_in_flight());
  CHECK(writer.pending.size() == 1);
  CHECK(ctrl.pending_write_count() == 2);

  writer.DrainAllOk();
  CHECK(writer.max_concurrent_observed == 1);
  CHECK(completion_order.size() == 3);
  CHECK(completion_order[0] == "w1_account");
  CHECK(completion_order[1] == "w2_default_bucket");
  CHECK(completion_order[2] == "w3_scopes");
  CHECK(ctrl.config().account_email == "alice@example.com");
  CHECK(zan::FindBucketIdForLocalProfile(ctrl.config(), "Default") ==
        "primary");
  CHECK(ctrl.config().tabs && ctrl.config().spaces);
  CHECK(ctrl.persisted_write_count() == 3);

  bool fail_seen = false, next_ok = false;
  ctrl.EnqueueConfigCommit(
      [](zan::InstallSyncConfig& c) {
        c.account_email = "corrupt@example.com";
        return true;
      },
      [&](bool ok, std::string err) { fail_seen = !ok && err == "disk_full"; });
  ctrl.EnqueueConfigCommit(
      [](zan::InstallSyncConfig& c) {
        return zan::ResolveOrAssignSyncBucket(c, "Profile 1",
                                              "p_1111222233334444")
            .has_value();
      },
      [&](bool ok, std::string) { next_ok = ok; });
  writer.CompleteNext(false, "disk_full");
  CHECK(fail_seen);
  CHECK(ctrl.config().account_email == "alice@example.com");
  writer.CompleteNext(true);
  CHECK(next_ok);
  CHECK(ctrl.config().account_email == "alice@example.com");
  CHECK(zan::FindBucketIdForLocalProfile(ctrl.config(), "Profile 1") ==
        "p_1111222233334444");
}

// 2. Complete scan BEFORE bucketing (`Default` arrives late).
void TestCompleteScanBeforeBucketingDefaultArrivesLate() {
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    (void)ctrl.HydrateFromGlobal(init, true);

    const auto scan_id = ctrl.BeginProfileScan({"Default", "Profile 1"});
    const uint64_t scan_gen = ctrl.effective_auth_generation();
    CHECK(scan_id.has_value());
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kInProgress);

    const auto r1 = ctrl.ReportProfileScanObservation(
        *scan_id, scan_gen,
        zan::ProfileScanObservation{"Profile 1", "alice@example.com", false});
    CHECK(r1.kind == zan::InstallDecisionKind::kDeferScanIncomplete);
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kInProgress);

    const auto b_early = ctrl.ResolveOrAssignBucketForProfile(
        "Profile 1", "p_aaaa1111bbbb2222");
    CHECK(b_early.kind == zan::InstallDecisionKind::kDeferScanIncomplete);
    CHECK(!b_early.state_mutated && !b_early.allow_upload);
    CHECK(ctrl.persisted_write_count() == 0);
    CHECK(ctrl.ShouldBlockUpload("Profile 1"));

    const auto r2 = ctrl.ReportProfileScanObservation(
        *scan_id, scan_gen,
        zan::ProfileScanObservation{"Default", "alice@example.com", true});
    CHECK(r2.kind == zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);
    CHECK(ctrl.config().primary_profile_slug == "default");

    const auto b_p1 = ctrl.ResolveOrAssignBucketForProfile(
        "Profile 1", "p_aaaa1111bbbb2222");
    CHECK(b_p1.kind == zan::InstallDecisionKind::kAccept);
    CHECK(b_p1.bucket_id == "p_aaaa1111bbbb2222");
    CHECK(b_p1.allow_upload);

    const auto b_def =
        ctrl.ResolveOrAssignBucketForProfile("Default", "p_ignored00000000");
    CHECK(b_def.kind == zan::InstallDecisionKind::kAccept);
    CHECK(b_def.bucket_id == "primary");
    CHECK(b_def.allow_upload);

    // Idempotent re-scan after explicit BeginProfileScan preserves state.
    const auto sid2 = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid2.has_value());
    const uint64_t g2 = ctrl.effective_auth_generation();
    const auto rescan = ctrl.CompleteProfileScan(
        *sid2, g2,
        {zan::ProfileScanObservation{"Profile 1", "alice@example.com", false},
         zan::ProfileScanObservation{"Default", "alice@example.com", true}});
    CHECK(rescan.kind == zan::InstallDecisionKind::kAccept);
    CHECK(!rescan.state_mutated);
    CHECK(ctrl.config().primary_profile_slug == "default");
  }

  // Competing legacy roots: Profile 1 arrives before Default -> Default wins.
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    (void)ctrl.HydrateFromGlobal(init, true);

    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    const uint64_t gen = ctrl.effective_auth_generation();
    CHECK(ctrl.ReportProfileScanObservation(
                  *sid, gen, zan::ProfileScanObservation{"Profile 1", "", true})
              .kind == zan::InstallDecisionKind::kDeferScanIncomplete);
    CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 1",
                                               "p_1234567890abcdef")
              .kind == zan::InstallDecisionKind::kDeferScanIncomplete);

    CHECK(ctrl.ReportProfileScanObservation(
                  *sid, gen, zan::ProfileScanObservation{"Default", "", true})
              .kind == zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.config().primary_profile_slug == "default");

    const auto b_p1 = ctrl.ResolveOrAssignBucketForProfile(
        "Profile 1", "p_1234567890abcdef");
    CHECK(b_p1.kind == zan::InstallDecisionKind::kPauseLegacyConflict);
    CHECK(!b_p1.allow_upload);
    CHECK(ctrl.ShouldBlockUpload("Profile 1"));

    const auto b_def = ctrl.ResolveOrAssignBucketForProfile("Default", "");
    CHECK(b_def.kind == zan::InstallDecisionKind::kAccept);
    CHECK(b_def.bucket_id == "primary");
  }
}

// 3. Generation gate BEFORE everything (`gen9 -> bind -> gen7`).
void TestGenerationGateBeforeEverything() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  (void)ctrl.HydrateFromGlobal(init, true);

  zan::HelperInstallStateSnapshot gen9;
  gen9.valid = true;
  gen9.auth_generation = 9;
  gen9.account_email = "alice@example.com";
  gen9.device_id = "dev-9";
  gen9.primary_root_slug = "default";
  gen9.paused_foreign_dirs = {"profile-1"};
  CHECK(ctrl.ApplyHelperSnapshot(gen9).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.write_in_flight());

  zan::HelperInstallStateSnapshot stale7;
  stale7.valid = true;
  stale7.auth_generation = 7;
  stale7.account_email = "stale7@example.com";
  stale7.device_id = "dev-7";
  stale7.primary_root_slug = "profile-1";
  stale7.signed_out = true;
  const auto d7_inflight = ctrl.ApplyHelperSnapshot(stale7);
  CHECK(d7_inflight.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(!d7_inflight.state_mutated && !d7_inflight.should_persist);

  writer.DrainAllOk();
  CHECK(ctrl.config().auth_generation == 9);
  CHECK(ctrl.config().primary_profile_slug == "default");
  CHECK(ctrl.config().account_email == "alice@example.com");

  const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  CHECK(sg == 9);
  CHECK(ctrl.CompleteProfileScan(
                *sid, sg,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             true},
                 zan::ProfileScanObservation{"Profile 1", "", false}})
            .kind == zan::InstallDecisionKind::kAccept);
  writer.DrainAllOk();

  // Async persist-before-deliver: first call defers until persisted.
  const auto b_def_pending = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(b_def_pending.kind == zan::InstallDecisionKind::kDeferWritePending);
  CHECK(!b_def_pending.allow_upload && b_def_pending.bucket_id.empty());
  writer.DrainAllOk();

  const auto b_def = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(b_def.kind == zan::InstallDecisionKind::kAccept);
  CHECK(b_def.bucket_id == "primary" && b_def.allow_upload);

  const uint64_t writes_before_stale = ctrl.persisted_write_count();
  const auto d7_after = ctrl.ApplyHelperSnapshot(stale7);
  CHECK(d7_after.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.persisted_write_count() == writes_before_stale);
  CHECK(ctrl.config().auth_generation == 9);

  const auto b_p1 = ctrl.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_5555666677778888");
  CHECK(b_p1.kind == zan::InstallDecisionKind::kPauseForeignAccount);
  CHECK(!b_p1.allow_upload);

  const auto s7 = ctrl.CompleteProfileScan(
      *sid, 7, {zan::ProfileScanObservation{"Profile 1", "", true}});
  CHECK(s7.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.persisted_write_count() == writes_before_stale);
}

// 4. Foreign account forced pause + Cancel zero upload.
void TestForeignAccountForcedPauseAndCancelZeroUpload() {
  zan::InstallSyncControllerCore ctrl;
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 4;
  (void)ctrl.HydrateFromGlobal(init, true);

  const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  CHECK(ctrl.CompleteProfileScan(
                *sid, sg,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             true},
                 zan::ProfileScanObservation{"Profile 1", "bob@example.com",
                                             false}})
            .kind == zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.config().primary_profile_slug == "default");

  const auto b_def = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(b_def.kind == zan::InstallDecisionKind::kAccept);
  CHECK(b_def.bucket_id == "primary" && b_def.allow_upload);

  const uint64_t writes_before_p1 = ctrl.persisted_write_count();
  const auto b_p1 = ctrl.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_fedcba9876543210", "bob@example.com");
  CHECK(b_p1.kind == zan::InstallDecisionKind::kPauseForeignAccount);
  CHECK(b_p1.reason == "paused_mismatch");
  CHECK(!b_p1.state_mutated && !b_p1.allow_upload);
  CHECK(ctrl.persisted_write_count() == writes_before_p1);
  CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 1") == nullptr);
  CHECK(ctrl.ShouldBlockUpload("Profile 1", "bob@example.com"));

  const auto cancel = ctrl.CancelForeignAccount("Profile 1");
  CHECK(cancel.kind == zan::InstallDecisionKind::kCancelZeroUpload);
  CHECK(!cancel.state_mutated && !cancel.should_persist && !cancel.allow_upload);
  CHECK(ctrl.persisted_write_count() == writes_before_p1);
  CHECK(ctrl.ShouldBlockUpload("Profile 1", "bob@example.com"));

  CHECK(ctrl.ConfirmForeignAccount("Profile 1", 3).kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.ConfirmForeignAccount("Profile 1", 4).kind ==
        zan::InstallDecisionKind::kAccept);

  const auto b_p1_after = ctrl.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_fedcba9876543210", "alice@example.com");
  CHECK(b_p1_after.kind == zan::InstallDecisionKind::kAccept);
  CHECK(b_p1_after.bucket_id == "p_fedcba9876543210" && b_p1_after.allow_upload);
}

// 5. Browser-wide sign-out + remote delete unlink.
void TestBrowserWideSignOutAndRemoteDeleteUnlink() {
  zan::InstallSyncControllerCore ctrl;
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  init.primary_profile_slug = "default";
  (void)ctrl.HydrateFromGlobal(init, true);
  const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  CHECK(ctrl.CompleteProfileScan(
                *sid, sg,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false},
                 zan::ProfileScanObservation{"Profile 1",
                                             "alice@example.com", false}})
            .kind == zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.ResolveOrAssignBucketForProfile("Default", "").kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 1", "p_9999888877776666")
            .kind == zan::InstallDecisionKind::kAccept);

  CHECK(ctrl.UnlinkRemoteDeletedBucket("p_9999888877776666", 4).kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.UnlinkRemoteDeletedBucket("p_9999888877776666", 5).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.ShouldBlockUpload("Profile 1"));
  CHECK(!ctrl.ShouldBlockUpload("Default"));

  const auto plan = ctrl.SignOutBrowserWide();
  CHECK(plan.new_auth_generation == 6);
  CHECK(ctrl.config().auth_generation == 6);
  CHECK(ctrl.config().account_email.empty());
  CHECK(ctrl.ShouldBlockUpload("Default"));

  zan::HelperInstallStateSnapshot stale5;
  stale5.valid = true;
  stale5.auth_generation = 5;
  stale5.account_email = "alice@example.com";
  CHECK(ctrl.ApplyHelperSnapshot(stale5).kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);
}

// 6. R2 P1 #1a: Write failure NEVER rolls back high-water generation, and
//    SignOut locks target_generation = 10 even if earlier gen9 write fails.
void TestHighWaterGenerationNoRollbackAndLockedSignOutTarget() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  init.primary_profile_slug = "default";
  (void)ctrl.HydrateFromGlobal(init, true);
  const auto sid = ctrl.BeginProfileScan({"Default"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  CHECK(ctrl.CompleteProfileScan(
                *sid, sg,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false}})
            .kind == zan::InstallDecisionKind::kAccept);

  // gen9 snapshot in flight.
  zan::HelperInstallStateSnapshot gen9;
  gen9.valid = true;
  gen9.auth_generation = 9;
  gen9.account_email = "bob@example.com";
  CHECK(ctrl.ApplyHelperSnapshot(gen9).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.write_in_flight());

  // SignOut queued behind gen9 -> locks target_generation = 10.
  const auto plan = ctrl.SignOutBrowserWide();
  CHECK(plan.new_auth_generation == 10);
  CHECK(ctrl.effective_auth_generation() == 10);

  // First write (gen9) FAILS -> high-water generation MUST stay 10!
  writer.CompleteNext(false, "io_err");
  CHECK(ctrl.effective_auth_generation() == 10);
  CHECK(ctrl.config().auth_generation == 5);

  // Late scan7 & helper7 MUST be rejected while SignOut (gen10) is in flight.
  zan::HelperInstallStateSnapshot snap7;
  snap7.valid = true;
  snap7.auth_generation = 7;
  snap7.account_email = "alice@example.com";
  CHECK(ctrl.ApplyHelperSnapshot(snap7).kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.CompleteProfileScan(
                *sid, 7,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false}})
            .kind == zan::InstallDecisionKind::kRejectStaleGeneration);

  // SignOut commits at exact locked target gen10 (NOT 5+1=6!).
  writer.CompleteNext(true);
  CHECK(ctrl.config().auth_generation == 10);
  CHECK(ctrl.config().account_email.empty());
  CHECK(!ctrl.config().enabled);

  // After queue drains, gen7 / old email MUST still be rejected.
  CHECK(ctrl.ApplyHelperSnapshot(snap7).kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.ShouldBlockUpload("Default", "alice@example.com"));
}

// 7. R2 P1 #1b: gen5 two binding writes + gen9 queued -> first write fails ->
//    during second write, Report7 / Complete7 / Apply7 / Confirm5 all rejected.
void TestQueuedGen9SurvivesFirstBindingFailure() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  init.primary_profile_slug = "default";
  (void)ctrl.HydrateFromGlobal(init, true);
  const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  CHECK(ctrl.CompleteProfileScan(
                *sid, sg,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false},
                 zan::ProfileScanObservation{"Profile 1",
                                             "alice@example.com", false}})
            .kind == zan::InstallDecisionKind::kAccept);

  // Two binding writes queued at gen5.
  CHECK(ctrl.ResolveOrAssignBucketForProfile("Default", "").kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 1", "p_1111aaaa2222bbbb")
            .kind == zan::InstallDecisionKind::kDeferWritePending);

  // gen9 snapshot queued behind them.
  zan::HelperInstallStateSnapshot gen9;
  gen9.valid = true;
  gen9.auth_generation = 9;
  gen9.account_email = "bob@example.com";
  CHECK(ctrl.ApplyHelperSnapshot(gen9).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.effective_auth_generation() == 9);

  // First binding write FAILS; second binding write is now in flight.
  writer.CompleteNext(false, "transient_io");
  CHECK(ctrl.write_in_flight());
  CHECK(ctrl.effective_auth_generation() == 9);

  // During second write: Report7, Complete7, Apply7, Confirm5 MUST ALL reject.
  zan::HelperInstallStateSnapshot snap7;
  snap7.valid = true;
  snap7.auth_generation = 7;
  snap7.account_email = "stale@example.com";
  CHECK(ctrl.ReportProfileScanObservation(
                *sid, 7, zan::ProfileScanObservation{"Default", "", false})
            .kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.CompleteProfileScan(
                *sid, 7, {zan::ProfileScanObservation{"Default", "", false}})
            .kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.ApplyHelperSnapshot(snap7).kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(ctrl.ConfirmForeignAccount("Profile 1", 5).kind ==
        zan::InstallDecisionKind::kRejectStaleGeneration);

  writer.DrainAllOk();
  CHECK(ctrl.config().auth_generation == 9);
  CHECK(ctrl.config().account_email == "bob@example.com");
}

// 8. R2 P1 #2: Existing primary/binding still requires complete scan; no
//    Report/Complete without BeginProfileScan; dynamic conflict blocks existing
//    bindings after scan.
void TestScanGateForExistingBindingsAndStrictBeginInvariant() {
  zan::InstallSyncControllerCore ctrl;
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.primary_profile_slug = "default";
  init.bucket_bindings.push_back(
      {"Default", "primary", "", true, false, false, false});
  init.bucket_bindings.push_back(
      {"Profile 1", "p_1234abcd5678ef00", "", false, false, false, false});
  (void)ctrl.HydrateFromGlobal(init, true);

  // Even with existing primary & binding, scan_state != kComplete MUST defer.
  const auto pre_def = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(pre_def.kind == zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(!pre_def.allow_upload);
  CHECK(ctrl.ShouldBlockUpload("Default"));

  // Report/Complete without BeginProfileScan MUST be rejected.
  CHECK(ctrl.ReportProfileScanObservation(
                1, 0, zan::ProfileScanObservation{"Profile 1", "", true})
            .kind == zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(ctrl.CompleteProfileScan(
                1, 0, {zan::ProfileScanObservation{"Profile 1", "", true}})
            .kind == zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);

  // BeginProfileScan with empty expected list MUST be rejected (stays kNotStarted).
  CHECK(!ctrl.BeginProfileScan({}).has_value());
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);
  CHECK(ctrl.ReportProfileScanObservation(
                1, 0, zan::ProfileScanObservation{"Profile 1", "", true})
            .kind == zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);

  // Valid BeginProfileScan with both profiles; missing Default in batch Complete
  // MUST be rejected (P1 #3).
  const auto sid_both = ctrl.BeginProfileScan({"Default", "Profile 1"});
  CHECK(sid_both.has_value());
  const uint64_t g_both = ctrl.effective_auth_generation();
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kInProgress);
  CHECK(ctrl.CompleteProfileScan(*sid_both, g_both, {}).kind ==
        zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(ctrl.CompleteProfileScan(
                *sid_both, g_both,
                {zan::ProfileScanObservation{"Profile 1", "", true}})
            .kind == zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kInProgress);

  // Complete scan with all expected profiles (normalized slug match) discovers
  // legacy root conflict on existing Profile 1 binding.
  CHECK(ctrl.CompleteProfileScan(
                *sid_both, g_both,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             true},
                 zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                             true}})
            .kind == zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);

  // Existing Profile 1 binding MUST now be blocked by legacy_root_conflict.
  const auto p1_after = ctrl.ResolveOrAssignBucketForProfile("Profile 1", "");
  CHECK(p1_after.kind == zan::InstallDecisionKind::kPauseLegacyConflict);
  CHECK(!p1_after.allow_upload);
  CHECK(ctrl.ShouldBlockUpload("Profile 1"));

  const auto def_after = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(def_after.kind == zan::InstallDecisionKind::kAccept);
  CHECK(def_after.bucket_id == "primary" && def_after.allow_upload);
}

// 9. R2 P1 #3: Persist-before-deliver, per-profile coalescing, and adopting
//    existing helper `dir_bindings`.
void TestPersistBeforeDeliverCoalescingAndAdoptHelperBindings() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 2;
  (void)ctrl.HydrateFromGlobal(init, true);

  // Helper already bound profile-2 -> p_known12345678.
  zan::HelperInstallStateSnapshot snap;
  snap.valid = true;
  snap.auth_generation = 2;
  snap.account_email = "alice@example.com";
  snap.primary_root_slug = "default";
  snap.dir_bindings = {{"profile-2", "p_known12345678"}};
  CHECK(ctrl.ApplyHelperSnapshot(snap).kind ==
        zan::InstallDecisionKind::kAccept);
  writer.DrainAllOk();

  const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1", "Profile 2"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  CHECK(ctrl.CompleteProfileScan(
                *sid, sg,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false},
                 zan::ProfileScanObservation{"Profile 1",
                                             "alice@example.com", false},
                 zan::ProfileScanObservation{"Profile 2",
                                             "alice@example.com", false}})
            .kind == zan::InstallDecisionKind::kAccept);
  writer.DrainAllOk();

  // Two rapid calls for Profile 1 coalesce into ONE write (p_a) and NEVER hand
  // out p_a or p_b before disk commit succeeds.
  int cb1_called = 0, cb2_called = 0;
  const auto r1 = ctrl.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_aaaa1111aaaa1111", "",
      [&](bool ok, std::string) { cb1_called += ok ? 1 : -1; });
  const auto r2 = ctrl.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_bbbb2222bbbb2222", "",
      [&](bool ok, std::string) { cb2_called += ok ? 1 : -1; });
  CHECK(r1.kind == zan::InstallDecisionKind::kDeferWritePending);
  CHECK(r2.kind == zan::InstallDecisionKind::kDeferWritePending);
  CHECK(!r1.allow_upload && r1.bucket_id.empty());
  CHECK(!r2.allow_upload && r2.bucket_id.empty());
  CHECK(writer.pending.size() == 1);
  CHECK(ctrl.pending_write_count() == 0);

  // If first write FAILS, neither caller got a bucket; next retry persists.
  writer.CompleteNext(false, "disk_busy");
  CHECK(cb1_called == -1 && cb2_called == -1);
  CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 1") == nullptr);

  const auto r3 = ctrl.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_cccc3333cccc3333");
  CHECK(r3.kind == zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();

  const auto r4 = ctrl.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_dddd4444dddd4444");
  CHECK(r4.kind == zan::InstallDecisionKind::kAccept);
  CHECK(r4.bucket_id == "p_cccc3333cccc3333" && r4.allow_upload);

  // Profile 2 MUST adopt helper's existing `p_known12345678`, NOT random ID.
  CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 2", "p_random99999999")
            .kind == zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();
  const auto p2 = ctrl.ResolveOrAssignBucketForProfile("Profile 2",
                                                       "p_other88888888");
  CHECK(p2.kind == zan::InstallDecisionKind::kAccept);
  CHECK(p2.bucket_id == "p_known12345678" && p2.allow_upload);
}

// 10. R2 P1 #4: Projected-state dedup (same-gen pause->unpause), failed pause
//     leaves no ghost block, and in-flight auth/signout blocks all uploads.
void TestProjectedStateDedupFailureRollbackAndInFlightAuthBlock() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 4;
  init.primary_profile_slug = "default";
  init.bucket_bindings.push_back(
      {"Default", "primary", "", true, false, false, false});
  init.bucket_bindings.push_back(
      {"Profile 1", "p_4444555566667777", "", false, false, false, false});
  (void)ctrl.HydrateFromGlobal(init, true);
  const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  CHECK(ctrl.CompleteProfileScan(
                *sid, sg,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false},
                 zan::ProfileScanObservation{"Profile 1",
                                             "alice@example.com", false}})
            .kind == zan::InstallDecisionKind::kAccept);

  // 10a. Same-gen pause in flight, followed immediately by same-gen unpause:
  //      unpause MUST NOT be dropped against old committed_cfg.
  zan::HelperInstallStateSnapshot pause_snap;
  pause_snap.valid = true;
  pause_snap.auth_generation = 4;
  pause_snap.account_email = "alice@example.com";
  pause_snap.paused_foreign_dirs = {"profile-1"};
  CHECK(ctrl.ApplyHelperSnapshot(pause_snap).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.write_in_flight());

  zan::HelperInstallStateSnapshot unpause_snap = pause_snap;
  unpause_snap.paused_foreign_dirs.clear();
  const auto d_unpause = ctrl.ApplyHelperSnapshot(unpause_snap);
  CHECK(d_unpause.kind == zan::InstallDecisionKind::kAccept);
  CHECK(d_unpause.state_mutated && d_unpause.should_persist);
  CHECK(ctrl.pending_write_count() == 1);

  writer.DrainAllOk();
  CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
  const auto p1_ok = ctrl.ResolveOrAssignBucketForProfile("Profile 1", "");
  CHECK(p1_ok.kind == zan::InstallDecisionKind::kAccept && p1_ok.allow_upload);

  // 10b. Failed pause write MUST NOT leave a ghost memory block.
  CHECK(ctrl.ApplyHelperSnapshot(pause_snap).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.ShouldBlockUpload("Profile 1"));
  writer.CompleteNext(false, "write_failed");
  CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
  const auto p1_after_fail =
      ctrl.ResolveOrAssignBucketForProfile("Profile 1", "");
  CHECK(p1_after_fail.kind == zan::InstallDecisionKind::kAccept &&
        p1_after_fail.allow_upload);

  // 10c. In-flight gen9 account B switch blocks ALL profiles (even Default!).
  zan::HelperInstallStateSnapshot gen9_bob;
  gen9_bob.valid = true;
  gen9_bob.auth_generation = 9;
  gen9_bob.account_email = "bob@example.com";
  CHECK(ctrl.ApplyHelperSnapshot(gen9_bob).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.write_in_flight());
  CHECK(ctrl.ShouldBlockUpload("Default"));
  const auto def_during_switch =
      ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(def_during_switch.kind == zan::InstallDecisionKind::kDeferWritePending);
  CHECK(!def_during_switch.allow_upload);
  writer.DrainAllOk();

  // 10d. In-flight SignOut blocks ALL profiles before commit.
  (void)ctrl.SignOutBrowserWide();
  CHECK(ctrl.write_in_flight());
  CHECK(ctrl.ShouldBlockUpload("Default"));
  const auto def_during_signout =
      ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(!def_during_signout.allow_upload);
  writer.DrainAllOk();
  CHECK(ctrl.ShouldBlockUpload("Default"));
}

// 11. R3 P1 #2/#4: Dequeue-time evaluation against real committed_cfg_:
//     (a) gen5/A -> two gen9/B -> first fails -> second MUST persist gen9/B;
//     (b) A->B->A in-flight never hands out old bucket while writes pending;
//     (c) Profile 2 writing + same-gen pause Profile 1 + request Profile 1 ->
//         0 dirty binding written, cancel leaves 0 residue;
//     (d) ConfirmForeignAccount does NOT sticky-override later same-gen pause.
void TestDequeueTimeEvaluationAndNonStickyConfirm() {
  // 11a + 11b: Duplicate gen9/B survives first failure + A->B->A defer.
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Default", "primary", "", true, false, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    const uint64_t sg = ctrl.effective_auth_generation();
    CHECK(ctrl.CompleteProfileScan(
                  *sid, sg,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    zan::HelperInstallStateSnapshot gen9_b;
    gen9_b.valid = true;
    gen9_b.auth_generation = 9;
    gen9_b.account_email = "bob@example.com";
    CHECK(ctrl.ApplyHelperSnapshot(gen9_b).kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.ApplyHelperSnapshot(gen9_b).kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.write_in_flight() && ctrl.pending_write_count() == 1);

    // First gen9/B write fails -> second gen9/B MUST evaluate against real
    // committed gen5/A and genuinely persist gen9/B!
    writer.CompleteNext(false, "io_err");
    CHECK(ctrl.config().auth_generation == 5);
    CHECK(ctrl.write_in_flight());
    writer.CompleteNext(true);
    CHECK(ctrl.config().auth_generation == 9);
    CHECK(ctrl.config().account_email == "bob@example.com");

    // A->B->A in-flight: while gen10/A and gen11/B are pending, existing
    // Default binding MUST defer (kDeferWritePending, allow_upload=false).
    zan::HelperInstallStateSnapshot gen10_a = gen9_b;
    gen10_a.auth_generation = 10;
    gen10_a.account_email = "alice@example.com";
    zan::HelperInstallStateSnapshot gen11_b = gen9_b;
    gen11_b.auth_generation = 11;
    gen11_b.account_email = "bob@example.com";
    CHECK(ctrl.ApplyHelperSnapshot(gen10_a).kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.ApplyHelperSnapshot(gen11_b).kind ==
          zan::InstallDecisionKind::kAccept);
    const auto d_aba = ctrl.ResolveOrAssignBucketForProfile("Default", "");
    CHECK(d_aba.kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(!d_aba.allow_upload && d_aba.bucket_id.empty());
    writer.DrainAllOk();
  }

  // 11c: Profile 2 writing + same-gen pause Profile 1 + request Profile 1 ->
  //      BindBucket dequeues AFTER ApplyHelper pause and rejects with 0 dirty
  //      binding!
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 6;
    init.primary_profile_slug = "default";
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid =
        ctrl.BeginProfileScan({"Default", "Profile 1", "Profile 2"});
    CHECK(sid.has_value());
    const uint64_t sg = ctrl.effective_auth_generation();
    CHECK(ctrl.CompleteProfileScan(
                  *sid, sg,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 2", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    // Profile 2 starts writing.
    CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 2",
                                               "p_2222222222222222")
              .kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(ctrl.write_in_flight());

    // Same-gen helper pauses Profile 1.
    zan::HelperInstallStateSnapshot pause_p1;
    pause_p1.valid = true;
    pause_p1.auth_generation = 6;
    pause_p1.account_email = "alice@example.com";
    pause_p1.paused_foreign_dirs = {"profile-1"};
    CHECK(ctrl.ApplyHelperSnapshot(pause_p1).kind ==
          zan::InstallDecisionKind::kAccept);

    // Profile 1 requests binding while Profile 2 + pause_p1 are queued.
    bool p1_bind_rejected = false;
    const auto d_p1 = ctrl.ResolveOrAssignBucketForProfile(
        "Profile 1", "p_1111111111111111", "",
        [&](bool ok, std::string err) {
          p1_bind_rejected = !ok && err == "paused_mismatch";
        });
    CHECK(d_p1.kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(!d_p1.allow_upload && d_p1.bucket_id.empty());

    writer.DrainAllOk();
    CHECK(p1_bind_rejected);
    CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 2") != nullptr);
    CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 1") == nullptr);
    CHECK(ctrl.CancelForeignAccount("Profile 1").kind ==
          zan::InstallDecisionKind::kCancelZeroUpload);
    CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 1") == nullptr);

    // 11d: Confirm clears current pause, but a LATER same-gen snapshot listing
    //      profile-1 in paused_foreign_dirs MUST re-pause it (no sticky cache).
    CHECK(ctrl.ConfirmForeignAccount("Profile 1", 6).kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
    CHECK(ctrl.ApplyHelperSnapshot(pause_p1).kind ==
          zan::InstallDecisionKind::kAccept);
    writer.DrainAllOk();
    CHECK(ctrl.ShouldBlockUpload("Profile 1"));
    CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 1",
                                               "p_1111111111111111")
              .kind == zan::InstallDecisionKind::kPauseForeignAccount);
  }
}

// 12. R3 P1 #1: Main-bucket scan write failure (`disk_full`) reverts scan_state
//     to kNotStarted; neither Default nor Profile 1 can get a bucket until a
//     fresh scan succeeds.
void TestScanWriteFailureRevertsScanStateAndBlocksBucketing() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  (void)ctrl.HydrateFromGlobal(init, true);

  const auto sid = ctrl.BeginProfileScan({"Profile 1"});
  CHECK(sid.has_value());
  const uint64_t sg = ctrl.effective_auth_generation();
  const auto comp = ctrl.CompleteProfileScan(
      *sid, sg,
      {zan::ProfileScanObservation{"Profile 1", "alice@example.com", true}});
  CHECK(comp.kind == zan::InstallDecisionKind::kDeferWritePending);
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kInProgress);

  // Main-bucket persistence fails with disk_full.
  writer.CompleteNext(false, "disk_full");
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);
  CHECK(ctrl.config().primary_profile_slug.empty());

  // Both Default and Profile 1 MUST defer with allow_upload=false & empty bucket.
  const auto d_def = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  const auto d_p1 =
      ctrl.ResolveOrAssignBucketForProfile("Profile 1", "p_1111222233334444");
  CHECK(d_def.kind == zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(!d_def.allow_upload && d_def.bucket_id.empty());
  CHECK(d_p1.kind == zan::InstallDecisionKind::kDeferScanIncomplete);
  CHECK(!d_p1.allow_upload && d_p1.bucket_id.empty());

  // Fresh re-scan succeeds and commits profile-1 as primary.
  const auto sid2 = ctrl.BeginProfileScan({"Profile 1"});
  CHECK(sid2.has_value());
  const uint64_t sg2 = ctrl.effective_auth_generation();
  CHECK(ctrl.CompleteProfileScan(
                *sid2, sg2,
                {zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                             true}})
            .kind == zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);
  CHECK(ctrl.config().primary_profile_slug == "profile-1");
}

// 13. R3/R4 P1: Real SyncScheduler 0-spin on deferral, orthogonal
//     `install_paused_` recovery on controller change, and OAuth `paused_reauth`
//     isolation control group.
void TestRealSyncSchedulerZeroSpinAndOrthogonalInstallPauseRecovery() {
  // 13a. Transient deferral -> controlled backoff (next_due > now, 0ms spin = 0).
  {
    zan::SyncScheduler sched;
    int64_t now = 1000000;
    sched.OnSessionActivated(now, /*schedule_startup_pull=*/false);
    sched.MarkDirty(zan::SyncDirtyKind::kStructural, now);
    for (int i = 0; i < 100; ++i) {
      const auto next = sched.NextDueMs(now);
      CHECK(next.has_value());
      if (!next.has_value()) break;
      now = *next;
      CHECK(sched.PollDue(now).has_value());
      const uint64_t epoch = sched.OnSyncStarted();
      const zan::InstallDecision defer{
          zan::InstallDecisionKind::kDeferWritePending, false, false, false, {},
          "write_pending"};
      CHECK(zan::IsTransientInstallDeferral(defer));
      CHECK(sched.OnSyncFailure(epoch, now, /*auth_expired=*/false, false));
      const auto after = sched.NextDueMs(now);
      CHECK(after.has_value() && *after > now);
    }
  }

  // 13b. Orthogonal `install_paused_` recovery:
  //      bound P -> same-gen pause (dirty=1, 0 spin, !is_paused_reauth) ->
  //      subsequent unpause snapshot -> change notification clears
  //      install_paused_ -> NextDueMs recovers and OnSyncStarted() > 0!
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 4;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Profile 1", "p_1234567890abcdef", "", false, false, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    const uint64_t sg = ctrl.effective_auth_generation();
    CHECK(ctrl.CompleteProfileScan(
                  *sid, sg,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    zan::SyncScheduler sched;
    bool install_paused = false;
    int64_t now = 2000000;
    sched.OnSessionActivated(now, /*schedule_startup_pull=*/false);
    sched.MarkDirty(zan::SyncDirtyKind::kStructural, now);
    now = *sched.NextDueMs(now);
    CHECK(sched.PollDue(now).has_value());
    const uint64_t epoch1 = sched.OnSyncStarted();

    // Same-gen helper pauses Profile 1.
    zan::HelperInstallStateSnapshot pause_snap;
    pause_snap.valid = true;
    pause_snap.auth_generation = 4;
    pause_snap.account_email = "alice@example.com";
    pause_snap.paused_foreign_dirs = {"profile-1"};
    CHECK(ctrl.ApplyHelperSnapshot(pause_snap).kind ==
          zan::InstallDecisionKind::kAccept);

    const auto dec = ctrl.ResolveOrAssignBucketForProfile("Profile 1", "");
    CHECK(dec.kind == zan::InstallDecisionKind::kPauseForeignAccount);
    CHECK(!zan::IsTransientInstallDeferral(dec));
    install_paused = true;
    CHECK(sched.CancelInFlightSync(epoch1));
    CHECK(!sched.is_paused_reauth());  // Must NOT pollute OAuth paused_reauth!
    CHECK(sched.ShouldFlushOnShutdown());  // Dirty preserved!

    // Subsequent same-gen snapshot unpauses Profile 1 -> notification recovers.
    zan::HelperInstallStateSnapshot unpause_snap = pause_snap;
    unpause_snap.paused_foreign_dirs.clear();
    CHECK(ctrl.ApplyHelperSnapshot(unpause_snap).kind ==
          zan::InstallDecisionKind::kAccept);
    if (install_paused && !ctrl.ShouldBlockUpload("Profile 1")) {
      install_paused = false;
    }
    CHECK(!install_paused);
    const auto recovered_due = sched.NextDueMs(now);
    CHECK(recovered_due.has_value());
    CHECK(sched.PollDue(*recovered_due).has_value());
    CHECK(sched.OnSyncStarted() > 0);
  }

  // 13c. Control group: true OAuth `paused_reauth=true` MUST NOT be cleared by
  //      install controller recovery notification!
  {
    zan::SyncScheduler sched;
    bool install_paused = true;
    const int64_t now = 3000000;
    sched.OnSessionActivated(now, /*schedule_startup_pull=*/false);
    sched.MarkDirty(zan::SyncDirtyKind::kStructural, now);
    sched.OnAuthExpired();
    CHECK(sched.is_paused_reauth());
    // Install controller unpauses -> clears install_paused only, NEVER OAuth.
    install_paused = false;
    CHECK(!install_paused);
    CHECK(sched.is_paused_reauth());
    CHECK(!sched.NextDueMs(now).has_value());
  }
}

// 14. R4 Invariants 1 & 2:
//     (a) Atomic Scan + Helper failure leaves high_water=9 > committed=5 ->
//         old A gets allow=0 and cannot bind p_x/p_2;
//     (b) After failure, Confirm(P, 9) return value and callback agree on fail;
//     (c) Single-flight BeginProfileScan rejects concurrent Begin(Default)
//         while scan commit is in flight; original profile-1 still wins primary.
void TestAtomicScanHelperFailureHighWaterGateAndSingleFlightScan() {
  // 14a + 14b: gen5/A bound + atomic scan with gen9 signed_out/paused fails
  //            with disk_full -> high_water=9 > committed=5 blocks everything.
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Default", "primary", "", true, false, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);

    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    const uint64_t sg = ctrl.effective_auth_generation();
    CHECK(sg == 5);
    zan::HelperInstallStateSnapshot gen9_out;
    gen9_out.valid = true;
    gen9_out.auth_generation = 9;
    gen9_out.signed_out = true;
    gen9_out.paused_foreign_dirs = {"profile-1"};
    const auto comp = ctrl.CompleteProfileScanWithHelper(
        *sid, 9,
        {zan::ProfileScanObservation{"Default", "alice@example.com", true},
         zan::ProfileScanObservation{"Profile 1", "bob@example.com", false}},
        gen9_out);
    CHECK(comp.kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(writer.pending.size() == 1);  // Single atomic WriteGlobal!

    // Atomic write fails with disk_full -> scan rolls back, high_water stays 9!
    writer.CompleteNext(false, "disk_full");
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);
    CHECK(ctrl.config().auth_generation == 5);
    CHECK(ctrl.effective_auth_generation() == 9);
    CHECK(ctrl.has_uncommitted_high_water_generation());

    // Old account A MUST get allow_upload=0 and MUST NOT bind Profile 2.
    CHECK(ctrl.ShouldBlockUpload("Default"));
    const auto d_def = ctrl.ResolveOrAssignBucketForProfile("Default", "");
    CHECK(!d_def.allow_upload && d_def.bucket_id.empty());
    const auto d_p2 = ctrl.ResolveOrAssignBucketForProfile(
        "Profile 2", "p_2222333344445555");
    CHECK(!d_p2.allow_upload && d_p2.bucket_id.empty());
    CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 2") == nullptr);

    // Confirm(Profile 1, 9) return value AND callback MUST both fail!
    bool cb_called = false, cb_ok = true;
    std::string cb_err;
    const auto d_conf = ctrl.ConfirmForeignAccount(
        "Profile 1", 9, [&](bool ok, std::string err) {
          cb_called = true; cb_ok = ok; cb_err = std::move(err);
        });
    CHECK(d_conf.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
    CHECK(!d_conf.allow_upload);
    CHECK(cb_called && !cb_ok && cb_err == "generation_pending");
  }

  // 14c: Begin(Profile 1) -> helper write in flight -> scan commit queued ->
  //      concurrent Begin(Default) rejected & does NOT pollute original scan ->
  //      profile-1 still wins primary!
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 2;
    (void)ctrl.HydrateFromGlobal(init, true);

    const auto sid = ctrl.BeginProfileScan({"Profile 1"});
    CHECK(sid.has_value());
    const uint64_t sg = ctrl.effective_auth_generation();
    CHECK(sg == 2);

    // Helper write in flight.
    zan::HelperInstallStateSnapshot h2;
    h2.valid = true;
    h2.auth_generation = 2;
    h2.account_email = "alice@example.com";
    h2.device_id = "dev-2";
    CHECK(ctrl.ApplyHelperSnapshot(h2).kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.write_in_flight());

    // Queue scan completion behind helper write.
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 2,
                  {zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               true}})
              .kind == zan::InstallDecisionKind::kDeferWritePending);

    // Concurrent Begin(Default) while scan commit is pending MUST be rejected!
    CHECK(!ctrl.BeginProfileScan({"Default"}).has_value());
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kInProgress);

    // Stale/wrong scan_id MUST NOT cancel or complete active scan.
    ctrl.CancelProfileScan(*sid + 99);
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kInProgress);

    // Drain both writes -> original scan commits with profile-1 winning primary!
    writer.DrainAllOk();
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);
    CHECK(ctrl.config().primary_profile_slug == "profile-1");
  }
}

// 15. R5 P1 #1: When scan=kComplete and ApplyHelperSnapshot(9, A) fails with
//     disk_full, ResolveOrAssignBucketForProfile returns "generation_pending"
//     with idle write queue -> backoff retry triggers helper re-read/re-apply ->
//     commits gen9 and restores allow_upload=true.
void TestHighWaterFailureRecoveryWhenScanAlreadyComplete() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  init.primary_profile_slug = "default";
  init.bucket_bindings.push_back(
      {"Default", "primary", "", true, false, false, false});
  (void)ctrl.HydrateFromGlobal(init, true);

  const auto sid = ctrl.BeginProfileScan({"Default"});
  CHECK(sid.has_value());
  CHECK(ctrl.CompleteProfileScan(
                *sid, ctrl.effective_auth_generation(),
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false}})
            .kind == zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);

  zan::HelperInstallStateSnapshot gen9;
  gen9.valid = true;
  gen9.auth_generation = 9;
  gen9.account_email = "alice@example.com";
  gen9.primary_root_slug = "default";
  CHECK(ctrl.ApplyHelperSnapshot(gen9).kind ==
        zan::InstallDecisionKind::kAccept);
  writer.CompleteNext(false, "disk_full");

  // Still kComplete, write queue idle, high_water=9 > committed=5.
  CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);
  CHECK(!ctrl.has_pending_writes());
  CHECK(ctrl.has_uncommitted_high_water_generation());

  const auto blocked = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(blocked.kind == zan::InstallDecisionKind::kDeferWritePending);
  CHECK(blocked.reason == "generation_pending");
  CHECK(!blocked.allow_upload && blocked.bucket_id.empty());

  // Disk recovers; backoff retry triggers helper refresh & re-applies gen9.
  CHECK(ctrl.ApplyHelperSnapshot(gen9).kind ==
        zan::InstallDecisionKind::kAccept);
  writer.DrainAllOk();
  CHECK(!ctrl.has_uncommitted_high_water_generation());
  CHECK(ctrl.config().auth_generation == 9);

  const auto recovered = ctrl.ResolveOrAssignBucketForProfile("Default", "");
  CHECK(recovered.kind == zan::InstallDecisionKind::kAccept);
  CHECK(recovered.allow_upload && recovered.bucket_id == "primary");
}

// 16. R5 P1 #2 + scan_id mismatch: Queue drain fires notification even when the
//     last write FAILS (P unpause succeeds -> Q bind fails -> queue drains ->
//     broadcast clears install_paused_ and ArmTimer fires once, while true OAuth
//     paused_reauth stays blocked).
void TestQueueDrainBroadcastOnTrailingFailureAndScanIdValidation() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  init.primary_profile_slug = "default";
  init.bucket_bindings.push_back(
      {"Profile 1", "p_1111222233334444", "", false, true, false, false});
  (void)ctrl.HydrateFromGlobal(init, true);

  const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1", "Profile 2"});
  CHECK(sid.has_value());
  // Wrong scan_id MUST be rejected before touching scan state.
  const auto bad_scan = ctrl.CompleteProfileScan(
      *sid + 1, 5,
      {zan::ProfileScanObservation{"Default", "alice@example.com", false},
       zan::ProfileScanObservation{"Profile 1", "alice@example.com", false},
       zan::ProfileScanObservation{"Profile 2", "alice@example.com", false}});
  CHECK(bad_scan.kind == zan::InstallDecisionKind::kDeferScanIncomplete &&
        bad_scan.reason == "scan_not_in_progress");
  CHECK(ctrl.CompleteProfileScan(
                *sid, 5,
                {zan::ProfileScanObservation{"Default", "alice@example.com",
                                             false},
                 zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                             false},
                 zan::ProfileScanObservation{"Profile 2", "alice@example.com",
                                             false}})
            .kind == zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.ShouldBlockUpload("Profile 1"));

  zan::SyncScheduler sched_p;
  zan::SyncScheduler sched_oauth;
  bool install_paused_p = true;
  int arm_timer_count = 0;
  int drain_notify_count = 0;
  int64_t now = 5000000;
  sched_p.OnSessionActivated(now, /*schedule_startup_pull=*/false);
  sched_p.MarkDirty(zan::SyncDirtyKind::kStructural, now);
  sched_oauth.OnSessionActivated(now, /*schedule_startup_pull=*/false);
  sched_oauth.MarkDirty(zan::SyncDirtyKind::kStructural, now);
  sched_oauth.OnAuthExpired();

  ctrl.SetQueueDrainedCallback([&]() {
    ++drain_notify_count;
    if (install_paused_p && !ctrl.ShouldBlockUpload("Profile 1")) {
      install_paused_p = false;
      if (sched_p.NextDueMs(now).has_value()) ++arm_timer_count;
    }
  });

  // Unpause P in-flight, while Q requests binding right behind it.
  zan::HelperInstallStateSnapshot unpause_p;
  unpause_p.valid = true;
  unpause_p.auth_generation = 5;
  unpause_p.account_email = "alice@example.com";
  CHECK(ctrl.ApplyHelperSnapshot(unpause_p).kind ==
        zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 2", "p_2222333344445555")
            .kind == zan::InstallDecisionKind::kDeferWritePending);

  // P succeeds, Q fails -> queue drains -> broadcast MUST still fire!
  writer.CompleteNext(true);
  CHECK(drain_notify_count == 0);  // Q still in flight.
  writer.CompleteNext(false, "disk_full");
  CHECK(!ctrl.has_pending_writes());
  CHECK(drain_notify_count == 1);
  CHECK(!install_paused_p);
  CHECK(arm_timer_count == 1);
  CHECK(sched_oauth.is_paused_reauth());
  CHECK(!sched_oauth.NextDueMs(now).has_value());
}

// 17. R6 P1: Single-flight helper refresh coalescing (`force_rerun=true` vs
//     backoff `force_rerun=false`) + single-source NotifyChanged==1 + sync
//     PersistFn failure queue drain.
void TestSingleFlightRefreshCoalescingAndSingleSourceNotify() {
  // 17a: A/gen5 read in-flight -> another profile signs out writing gen6
  //      signed_out with force_rerun=true -> deliver gen5 -> auto 1 follow-up
  //      read commits gen6 -> 0/10 uploads allowed during & after!
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Default", "primary", "", true, false, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 5,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    int notify_count = 0;
    ctrl.SetQueueDrainedCallback([&]() { ++notify_count; });

    // Start initial read (e.g., backoff poll).
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    // Backoff poll while in-flight is deduplicated (does NOT set rerun).
    CHECK(!ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    CHECK(!ctrl.helper_refresh_rerun_needed());

    // Another profile finishes logout (gen6 signed_out) -> force_rerun=true!
    CHECK(!ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    CHECK(ctrl.helper_refresh_rerun_needed());

    int allowed_uploads = 0;
    // Check 5 attempts while first read is in flight.
    for (int i = 0; i < 5; ++i) {
      const auto d = ctrl.ResolveOrAssignBucketForProfile("Default", "");
      if (d.allow_upload) ++allowed_uploads;
      CHECK(d.kind == zan::InstallDecisionKind::kDeferWritePending);
      CHECK(d.reason == "refresh_pending");
    }

    // Deliver stale gen5 read -> MUST request 1 coalesced follow-up read and
    // NOT fire NotifyChanged yet!
    zan::HelperInstallStateSnapshot gen5;
    gen5.valid = true;
    gen5.auth_generation = 5;
    gen5.account_email = "alice@example.com";
    CHECK(ctrl.FinishHelperRefresh(gen5).action ==
          zan::HelperRefreshAction::kDispatchNow);
    CHECK(notify_count == 0);
    CHECK(ctrl.helper_refresh_in_flight());

    // Check 3 attempts while follow-up read is in flight -> STILL blocked!
    for (int i = 0; i < 3; ++i) {
      const auto d = ctrl.ResolveOrAssignBucketForProfile("Default", "");
      if (d.allow_upload) ++allowed_uploads;
      CHECK(d.kind == zan::InstallDecisionKind::kDeferWritePending);
    }

    // Deliver follow-up read (gen6 signed_out) -> commits gen6, notifies ONCE!
    zan::HelperInstallStateSnapshot gen6_out;
    gen6_out.valid = true;
    gen6_out.auth_generation = 6;
    gen6_out.signed_out = true;
    CHECK(ctrl.FinishHelperRefresh(gen6_out).action ==
          zan::HelperRefreshAction::kNone);
    writer.DrainAllOk();
    CHECK(notify_count == 1);
    CHECK(ctrl.config().auth_generation == 6);
    CHECK(!ctrl.config().enabled);

    // Check 2 attempts after gen6 signed_out -> STILL blocked! Total 0/10!
    for (int i = 0; i < 2; ++i) {
      if (ctrl.ResolveOrAssignBucketForProfile("Default", "").allow_upload) {
        ++allowed_uploads;
      }
    }
    CHECK(allowed_uploads == 0);
  }

  // 17b: Old gen5 paused read in-flight -> gen6 unpause triggers
  //      force_rerun=true -> 1 coalesced follow-up read -> install_paused_=0,
  //      ArmTimer=1, NotifyChanged==1!
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Profile 1", "p_1111222233334444", "", false, true, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 5,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    zan::SyncScheduler sched;
    int64_t now = 6000000;
    sched.OnSessionActivated(now, /*schedule_startup_pull=*/false);
    sched.MarkDirty(zan::SyncDirtyKind::kStructural, now);
    bool install_paused = true;
    int arm_timer_count = 0;
    int notify_count = 0;
    ctrl.SetQueueDrainedCallback([&]() {
      ++notify_count;
      if (install_paused && !ctrl.ShouldBlockUpload("Profile 1")) {
        install_paused = false;
        if (sched.NextDueMs(now).has_value()) ++arm_timer_count;
      }
    });

    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    CHECK(!ctrl.BeginHelperRefresh(/*force_rerun=*/true));

    zan::HelperInstallStateSnapshot gen5_paused;
    gen5_paused.valid = true;
    gen5_paused.auth_generation = 5;
    gen5_paused.account_email = "alice@example.com";
    gen5_paused.paused_foreign_dirs = {"profile-1"};
    CHECK(ctrl.FinishHelperRefresh(gen5_paused).action ==
          zan::HelperRefreshAction::kDispatchNow);
    CHECK(notify_count == 0 && install_paused);

    zan::HelperInstallStateSnapshot gen6_unpaused;
    gen6_unpaused.valid = true;
    gen6_unpaused.auth_generation = 6;
    gen6_unpaused.account_email = "alice@example.com";
    CHECK(ctrl.FinishHelperRefresh(gen6_unpaused).action ==
          zan::HelperRefreshAction::kNone);
    writer.DrainAllOk();
    CHECK(notify_count == 1);
    CHECK(!install_paused);
    CHECK(arm_timer_count == 1);

    // Unchanged valid helper snapshot fires NotifyChanged exactly ONCE.
    notify_count = 0;
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    CHECK(ctrl.FinishHelperRefresh(gen6_unpaused).action ==
          zan::HelperRefreshAction::kNone);
    CHECK(notify_count == 1);
  }

  // 17c: Synchronous failure in PersistFn (e.g. store_root_unavailable) MUST
  //      still fire on_queue_drained_ exactly once when queue drains!
  {
    int notify_count = 0;
    zan::InstallSyncControllerCore ctrl(
        [](const zan::InstallSyncConfig&,
           zan::InstallSyncControllerCore::PersistDoneCallback done) {
          done(false, "store_root_unavailable");
        });
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    (void)ctrl.HydrateFromGlobal(init, true);
    ctrl.SetQueueDrainedCallback([&]() { ++notify_count; });

    zan::HelperInstallStateSnapshot gen6;
    gen6.valid = true;
    gen6.auth_generation = 6;
    gen6.account_email = "bob@example.com";
    CHECK(ctrl.ApplyHelperSnapshot(gen6).kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(!ctrl.has_pending_writes());
    CHECK(notify_count == 1);
  }
}

// 18. R7 Orthogonal Refresh Verification Epoch Model:
//     (a) Idle first `force_rerun=true` immediately blocks before read returns
//         (ShouldBlockUpload=true, Resolve=0/10 "refresh_pending", Q cannot
//         bind, ConfirmForeignAccount rejected);
//     (b) Decisive 3-branch matrix: P/gen5 paused -> gen6 unpause in-flight ->
//         another profile signs out (force_rerun=true) -> gen6 commit does NOT
//         notify or unpause -> Branch A (valid gen7 signed_out) vs Branch B
//         (I/O fail snap.valid=false) vs Branch C (stale gen5): B/C stay
//         blocked (0/10 uploads, 0 notify, Q blocked, exponential backoff
//         kScheduleRetry) until valid retry recovers with NotifyChanged==1;
//     (c) All profiles paused + async kApplyHelper disk_full -> triggers
//         on_refresh_retry_needed_ backoff, 0 false wakeup, recovers on retry;
//     (d) 100 non-forced polls never block/rerun; 100 forced events coalesce
//         into exactly 1 follow-up read.
void TestOrthogonalRefreshVerificationEpochModel() {
  // 18a: Idle first force_rerun=true blocks immediately before read returns.
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Default", "primary", "", true, false, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 5,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    CHECK(!ctrl.helper_refresh_in_flight());
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    CHECK(ctrl.needs_helper_verification());
    CHECK(ctrl.ShouldBlockUpload("Default"));
    int allowed = 0;
    for (int i = 0; i < 10; ++i) {
      const auto d = ctrl.ResolveOrAssignBucketForProfile("Default", "");
      if (d.allow_upload) ++allowed;
      CHECK(d.kind == zan::InstallDecisionKind::kDeferWritePending &&
            d.reason == "refresh_pending");
    }
    CHECK(allowed == 0);
    // Q cannot bind & ConfirmForeignAccount rejected while unverified.
    CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 1", "p_1111222233334444")
              .reason == "refresh_pending");
    CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 1") == nullptr);
    CHECK(ctrl.ConfirmForeignAccount("Profile 1", 5).reason ==
          "refresh_pending");

    // 100 forced events while in-flight coalesce to exactly 1 follow-up read.
    for (int i = 0; i < 100; ++i) {
      CHECK(!ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    }
    zan::HelperInstallStateSnapshot gen5;
    gen5.valid = true;
    gen5.auth_generation = 5;
    gen5.account_email = "alice@example.com";
    CHECK(ctrl.FinishHelperRefresh(gen5).action ==
          zan::HelperRefreshAction::kDispatchNow);
    CHECK(ctrl.FinishHelperRefresh(gen5).action ==
          zan::HelperRefreshAction::kNone);
    CHECK(!ctrl.needs_helper_verification());
    CHECK(!ctrl.ShouldBlockUpload("Default"));

    // 100 non-forced polls never block and never schedule rerun.
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    for (int i = 0; i < 100; ++i) {
      CHECK(!ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    }
    CHECK(!ctrl.needs_helper_verification());
    CHECK(!ctrl.helper_refresh_rerun_needed());
    CHECK(!ctrl.ShouldBlockUpload("Default"));
    CHECK(ctrl.FinishHelperRefresh(gen5).action ==
          zan::HelperRefreshAction::kNone);
  }

  // 18b: Decisive 3-branch matrix (A=valid gen7 signed_out, B=I/O invalid,
  //      C=stale gen5).
  auto run_branch = [](int branch) {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Profile 1", "p_1111222233334444", "", false, true, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1", "Profile 2"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 5,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 2", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    int notify_count = 0;
    ctrl.SetQueueDrainedCallback([&]() { ++notify_count; });

    // Start gen6 unpause read + commit in flight, then another profile signs
    // out (force_rerun=true) while gen6 write is pending.
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    zan::HelperInstallStateSnapshot gen6_unpaused;
    gen6_unpaused.valid = true;
    gen6_unpaused.auth_generation = 6;
    gen6_unpaused.account_email = "alice@example.com";
    CHECK(ctrl.FinishHelperRefresh(gen6_unpaused).action ==
          zan::HelperRefreshAction::kNone);
    CHECK(ctrl.write_in_flight());

    // Another profile signs out -> force_rerun=true starts new read.
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    // gen6 unpause write completes -> MUST NOT broadcast or allow upload!
    writer.CompleteNext(true);
    CHECK(notify_count == 0);
    CHECK(ctrl.ShouldBlockUpload("Profile 1"));

    if (branch == 0) {
      // Branch A: valid gen7 signed_out commits and notifies once.
      zan::HelperInstallStateSnapshot gen7_out;
      gen7_out.valid = true;
      gen7_out.auth_generation = 7;
      gen7_out.signed_out = true;
      CHECK(ctrl.FinishHelperRefresh(gen7_out).action ==
            zan::HelperRefreshAction::kNone);
      writer.DrainAllOk();
      CHECK(notify_count == 1);
      CHECK(!ctrl.config().enabled && ctrl.ShouldBlockUpload("Profile 1"));
    } else {
      // Branch B (snap.valid=false) or Branch C (stale gen5):
      zan::HelperInstallStateSnapshot bad_snap;
      if (branch == 2) {
        bad_snap.valid = true;
        bad_snap.auth_generation = 5;
        bad_snap.account_email = "alice@example.com";
      }
      const auto step1 = ctrl.FinishHelperRefresh(bad_snap);
      CHECK(step1.action == zan::HelperRefreshAction::kScheduleRetry);
      CHECK(step1.retry_delay_ms == 500);
      CHECK(notify_count == 0);
      CHECK(ctrl.needs_helper_verification());
      CHECK(ctrl.ShouldBlockUpload("Profile 1"));
      int allowed = 0;
      for (int i = 0; i < 10; ++i) {
        if (ctrl.ResolveOrAssignBucketForProfile("Profile 1", "").allow_upload)
          ++allowed;
      }
      CHECK(allowed == 0);
      // New profile Q MUST NOT bind while unverified.
      CHECK(ctrl.ResolveOrAssignBucketForProfile("Profile 2",
                                                 "p_2222333344445555")
                .reason == "refresh_pending");
      CHECK(zan::FindProfileBucketBinding(ctrl.config(), "Profile 2") ==
            nullptr);

      // Second consecutive failure backs off to 1000ms.
      CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
      const auto step2 = ctrl.FinishHelperRefresh(bad_snap);
      CHECK(step2.action == zan::HelperRefreshAction::kScheduleRetry);
      CHECK(step2.retry_delay_ms == 1000);
      CHECK(notify_count == 0);

      // Third retry returns valid gen6 unpaused -> recovers & notifies ONCE!
      CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
      const auto step3 = ctrl.FinishHelperRefresh(gen6_unpaused);
      CHECK(step3.action == zan::HelperRefreshAction::kNone);
      CHECK(!ctrl.needs_helper_verification());
      CHECK(notify_count == 1);
      CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
    }
  };
  run_branch(0);
  run_branch(1);
  run_branch(2);

  // 18c: All profiles paused + async kApplyHelper disk_full -> triggers
  //      on_refresh_retry_needed_ backoff, 0 false wakeup, recovers on retry.
  {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Profile 1", "p_1111222233334444", "", false, true, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 5,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    int notify_count = 0;
    std::vector<int64_t> retry_delays;
    ctrl.SetQueueDrainedCallback([&]() { ++notify_count; });
    ctrl.SetRefreshRetryCallback([&](int64_t ms) { retry_delays.push_back(ms); });

    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    zan::HelperInstallStateSnapshot gen6;
    gen6.valid = true;
    gen6.auth_generation = 6;
    gen6.account_email = "alice@example.com";
    CHECK(ctrl.FinishHelperRefresh(gen6).action ==
          zan::HelperRefreshAction::kNone);
    CHECK(ctrl.write_in_flight());

    // Async disk_full -> MUST schedule backoff retry & MUST NOT wake up!
    writer.CompleteNext(false, "disk_full");
    CHECK(notify_count == 0);
    CHECK(ctrl.needs_helper_verification());
    CHECK(retry_delays.size() == 1 && retry_delays[0] == 500);

    // Timer fires retry -> disk recovered -> commits gen6 & notifies ONCE!
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    CHECK(ctrl.FinishHelperRefresh(gen6).action ==
          zan::HelperRefreshAction::kNone);
    writer.DrainAllOk();
    CHECK(!ctrl.needs_helper_verification());
    CHECK(!ctrl.has_uncommitted_high_water_generation());
    CHECK(notify_count == 1);
    CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
  }
}

// 19. R8 Unified Post-Drain Retry & Sync Persist Failure Dedup:
//     (a) Read fails FIRST (invalid or stale gen5) while gen6 write is in
//         flight, THEN gen6 write SUCCEEDS -> triggers exactly 1 500ms retry,
//         0 notify, 0/10 uploads; recovers on valid retry (both direct
//         force_rerun=true and in-flight coalesced refresh);
//     (b) Sync PersistFn failure emits exactly ONE 500ms retry (never double
//         500ms + 1000ms).
void TestReadFailBeforeWriteSuccessAndSyncPersistRetryDedup() {
  // 19a: Read fails first (invalid vs stale gen5) -> gen6 write succeeds.
  for (int mode = 0; mode < 4; ++mode) {
    // mode 0: direct force_rerun + invalid snap
    // mode 1: direct force_rerun + stale gen5 snap
    // mode 2: coalesced force_rerun + invalid snap
    // mode 3: coalesced force_rerun + stale gen5 snap
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Profile 1", "p_1111222233334444", "", false, true, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 5,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    int notify_count = 0;
    std::vector<int64_t> retries;
    ctrl.SetQueueDrainedCallback([&]() { ++notify_count; });
    ctrl.SetRefreshRetryCallback([&](int64_t ms) { retries.push_back(ms); });

    zan::HelperInstallStateSnapshot gen6_unpaused;
    gen6_unpaused.valid = true;
    gen6_unpaused.auth_generation = 6;
    gen6_unpaused.account_email = "alice@example.com";

    // Put gen6 unpause write in flight (for mode < 2) or verify will_rerun
    // discards stale snapshot before writing (for mode >= 2).
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    if (mode >= 2) {
      // Coalesced force_rerun arrives while initial read is in flight:
      // will_rerun must return kDispatchNow BEFORE applying the stale snapshot.
      CHECK(!ctrl.BeginHelperRefresh(/*force_rerun=*/true));
      CHECK(ctrl.FinishHelperRefresh(gen6_unpaused).action ==
            zan::HelperRefreshAction::kDispatchNow);
      CHECK(!ctrl.write_in_flight());
      zan::HelperInstallStateSnapshot bad_snap;
      if (mode % 2 == 1) {
        bad_snap.valid = true;
        bad_snap.auth_generation = 4;
        bad_snap.account_email = "alice@example.com";
      }
      const auto bad_step = ctrl.FinishHelperRefresh(bad_snap);
      CHECK(bad_step.action == zan::HelperRefreshAction::kScheduleRetry &&
            bad_step.retry_delay_ms == 500);
      CHECK(!ctrl.helper_refresh_in_flight());
      CHECK(notify_count == 0 && ctrl.needs_helper_verification());
      CHECK(!ctrl.ResolveOrAssignBucketForProfile("Profile 1", "").allow_upload);
      // Retry timer fires -> valid gen6 read -> writes & recovers & notifies ONCE!
      CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
      CHECK(ctrl.FinishHelperRefresh(gen6_unpaused).action ==
            zan::HelperRefreshAction::kNone);
      CHECK(ctrl.write_in_flight());
      writer.CompleteNext(true);
      CHECK(!ctrl.needs_helper_verification());
      CHECK(notify_count == 1);
      CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
      continue;
    }
    CHECK(ctrl.FinishHelperRefresh(gen6_unpaused).action ==
          zan::HelperRefreshAction::kNone);
    CHECK(ctrl.write_in_flight());
    // Direct force_rerun starts follow-up read while gen6 write is in flight.
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));

    // Follow-up read FAILS BEFORE gen6 write completes!
    zan::HelperInstallStateSnapshot bad_snap;
    if (mode % 2 == 1) {
      bad_snap.valid = true;
      bad_snap.auth_generation = 5;
      bad_snap.account_email = "alice@example.com";
    }
    CHECK(ctrl.FinishHelperRefresh(bad_snap).action ==
          zan::HelperRefreshAction::kNone);
    CHECK(!ctrl.helper_refresh_in_flight());
    CHECK(retries.empty() && notify_count == 0);

    // NOW gen6 write SUCCEEDS (ok=true) -> queue drains -> MUST emit exactly
    // ONE 500ms retry, 0 notify, 0/10 uploads!
    writer.CompleteNext(true);
    CHECK(retries.size() == 1 && retries[0] == 500);
    CHECK(notify_count == 0);
    CHECK(ctrl.needs_helper_verification());
    int allowed = 0;
    for (int i = 0; i < 10; ++i) {
      if (ctrl.ResolveOrAssignBucketForProfile("Profile 1", "").allow_upload)
        ++allowed;
    }
    CHECK(allowed == 0);

    // Retry timer fires -> valid gen6 read -> recovers & notifies ONCE!
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/false));
    CHECK(ctrl.FinishHelperRefresh(gen6_unpaused).action ==
          zan::HelperRefreshAction::kNone);
    CHECK(!ctrl.needs_helper_verification());
    CHECK(notify_count == 1);
    CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
  }

  // 19b: Sync PersistFn failure inside FinishHelperRefresh MUST emit only ONE
  //      500ms retry (never double 500ms + 1000ms).
  {
    std::vector<int64_t> retries;
    zan::InstallSyncControllerCore ctrl(
        [](const zan::InstallSyncConfig&,
           zan::InstallSyncControllerCore::PersistDoneCallback done) {
          done(false, "store_root_unavailable");
        });
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    (void)ctrl.HydrateFromGlobal(init, true);
    ctrl.SetRefreshRetryCallback([&](int64_t ms) { retries.push_back(ms); });

    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    zan::HelperInstallStateSnapshot gen6;
    gen6.valid = true;
    gen6.auth_generation = 6;
    gen6.account_email = "alice@example.com";
    const auto step = ctrl.FinishHelperRefresh(gen6);
    CHECK(step.action == zan::HelperRefreshAction::kNone);
    CHECK(retries.size() == 1 && retries[0] == 500);
  }
}

// 20. R9 P2: 100 forced refresh events during an in-flight read returning
//     unchanged gen5 MUST NOT fire a premature retry timer; total_reads==2,
//     notify==1, retry_starts==0; if follow-up read fails/stale, first retry
//     delay is strictly 500ms (NOT 1000ms).
void TestForcedBurstCoalescingZeroSpuriousRetryTimer() {
  for (int scenario = 0; scenario < 4; ++scenario) {
    // 0: normal initial + 100 forced -> follow-up valid unchanged gen5
    // 1: forced initial + 100 forced -> follow-up valid gen7 signed_out
    // 2: normal initial + 100 forced -> follow-up invalid snap -> first retry 500ms
    // 3: forced initial + 100 forced -> follow-up stale gen4 -> first retry 500ms
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back(
        {"Default", "primary", "", true, false, false, false});
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 5,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kAccept);

    int notify_count = 0;
    int total_reads = 0;
    std::vector<int64_t> timer_starts;
    ctrl.SetQueueDrainedCallback([&]() { ++notify_count; });
    ctrl.SetRefreshRetryCallback([&](int64_t ms) { timer_starts.push_back(ms); });

    const bool initial_forced = (scenario == 1 || scenario == 3);
    if (ctrl.BeginHelperRefresh(initial_forced)) ++total_reads;
    CHECK(total_reads == 1);

    for (int i = 0; i < 100; ++i) {
      CHECK(!ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    }

    zan::HelperInstallStateSnapshot gen5;
    gen5.valid = true;
    gen5.auth_generation = 5;
    gen5.account_email = "alice@example.com";

    // First read returns unchanged valid gen5 -> MUST dispatch 1 follow-up
    // read immediately with ZERO retry timer starts and ZERO notifies!
    const auto step1 = ctrl.FinishHelperRefresh(gen5);
    CHECK(step1.action == zan::HelperRefreshAction::kDispatchNow);
    ++total_reads;
    CHECK(timer_starts.empty());
    CHECK(notify_count == 0);

    if (scenario == 0) {
      const auto step2 = ctrl.FinishHelperRefresh(gen5);
      CHECK(step2.action == zan::HelperRefreshAction::kNone);
      CHECK(total_reads == 2);
      CHECK(notify_count == 1);
      CHECK(timer_starts.empty());
    } else if (scenario == 1) {
      zan::HelperInstallStateSnapshot gen7_out;
      gen7_out.valid = true;
      gen7_out.auth_generation = 7;
      gen7_out.signed_out = true;
      const auto step2 = ctrl.FinishHelperRefresh(gen7_out);
      CHECK(step2.action == zan::HelperRefreshAction::kNone);
      writer.DrainAllOk();
      CHECK(total_reads == 2);
      CHECK(notify_count == 1);
      CHECK(timer_starts.empty());
      CHECK(!ctrl.config().enabled);
    } else {
      zan::HelperInstallStateSnapshot bad;
      if (scenario == 3) {
        bad.valid = true;
        bad.auth_generation = 4;
        bad.account_email = "stale@example.com";
      }
      const auto step2 = ctrl.FinishHelperRefresh(bad);
      CHECK(step2.action == zan::HelperRefreshAction::kScheduleRetry);
      CHECK(step2.retry_delay_ms == 500);
      CHECK(timer_starts.empty());  // Scheduled via returned step only, once!
      CHECK(notify_count == 0);
    }
  }
}

// 21. Part 2A: Legacy single-profile syncPrefs one-time migration (Default on,
//     secondary-only on, all off, multi-secondary ambiguous, explicitly_disabled
//     guardrail, migrated idempotency) + 16 MiB inbox SSOT boundary.
void TestLegacySyncPrefsOneTimeMigrationAndInboxCap() {
  // 21a. Default enabled -> migrates scopes + last_synced_email, sets migrated=true.
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    CHECK(ctrl.HydrateFromGlobal(init, true).kind ==
          zan::InstallDecisionKind::kAccept);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    zan::SyncPrefs def_lp;
    def_lp.feature_enabled = true;
    def_lp.enabled = true;
    def_lp.tabs = true;
    def_lp.spaces = true;
    def_lp.bookmarks = false;
    def_lp.history = true;
    def_lp.extensions = true;
    zan::SyncPrefs p1_lp;
    p1_lp.feature_enabled = true;
    p1_lp.enabled = true;
    p1_lp.tabs = false;
    p1_lp.bookmarks = true;
    const auto d = ctrl.CompleteProfileScan(
        *sid, 0,
        {zan::ProfileScanObservation{"Default", "alice@example.com", true,
                                     true, def_lp},
         zan::ProfileScanObservation{"Profile 1", "bob@example.com", false,
                                     true, p1_lp}});
    CHECK(d.kind == zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.config().migrated);
    CHECK(ctrl.config().feature_enabled && ctrl.config().enabled);
    CHECK(ctrl.config().has_explicit_scopes);
    CHECK(ctrl.config().tabs && ctrl.config().history && ctrl.config().spaces &&
          !ctrl.config().bookmarks && ctrl.config().extensions);
    CHECK(ctrl.config().last_synced_email == "alice@example.com");
    CHECK(ctrl.config().primary_profile_slug == "default");

    // Subsequent scan with different legacy prefs MUST NOT overwrite migrated state!
    const auto sid2 = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid2.has_value());
    zan::SyncPrefs altered;
    altered.feature_enabled = true;
    altered.enabled = true;
    altered.tabs = false;
    altered.bookmarks = true;
    const auto d2 = ctrl.CompleteProfileScan(
        *sid2, 0,
        {zan::ProfileScanObservation{"Default", "other@example.com", true,
                                     true, altered},
         zan::ProfileScanObservation{"Profile 1", "", false, false, {}}});
    CHECK(d2.kind == zan::InstallDecisionKind::kAccept);
    CHECK(!d2.state_mutated);
    CHECK(ctrl.config().tabs && !ctrl.config().bookmarks);
    CHECK(ctrl.config().last_synced_email == "alice@example.com");
  }

  // 21b. Default off, ONLY Profile 1 enabled -> Profile 1 becomes primary & migrates.
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    zan::SyncPrefs off_lp;
    zan::SyncPrefs p1_lp;
    p1_lp.feature_enabled = true;
    p1_lp.enabled = true;
    p1_lp.spaces = true;
    p1_lp.bookmarks = true;
    const auto d = ctrl.CompleteProfileScan(
        *sid, 0,
        {zan::ProfileScanObservation{"Default", "", false, true, off_lp},
         zan::ProfileScanObservation{"Profile 1", "p1@example.com", false,
                                     true, p1_lp}});
    CHECK(d.kind == zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.config().migrated);
    CHECK(ctrl.config().feature_enabled && ctrl.config().enabled);
    CHECK(ctrl.config().primary_profile_slug == "profile-1");
    CHECK(!ctrl.config().tabs && ctrl.config().spaces &&
          ctrl.config().bookmarks);
    CHECK(ctrl.config().last_synced_email == "p1@example.com");
  }

  // 21c. All profiles off -> MUST stay feature_enabled=false, enabled=false!
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    zan::SyncPrefs off_lp;
    const auto d = ctrl.CompleteProfileScan(
        *sid, 0,
        {zan::ProfileScanObservation{"Default", "", false, true, off_lp},
         zan::ProfileScanObservation{"Profile 1", "", false, true, off_lp}});
    CHECK(d.kind == zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.config().migrated);
    CHECK(!ctrl.config().feature_enabled && !ctrl.config().enabled);
  }

  // 21d. explicitly_disabled=true -> MUST NOT migrate or re-enable!
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    init.explicitly_disabled = true;
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    zan::SyncPrefs on_lp;
    on_lp.feature_enabled = true;
    on_lp.enabled = true;
    on_lp.tabs = true;
    const auto d = ctrl.CompleteProfileScan(
        *sid, 0,
        {zan::ProfileScanObservation{"Default", "alice@example.com", true,
                                     true, on_lp}});
    CHECK(d.kind == zan::InstallDecisionKind::kAccept);
    CHECK(!ctrl.config().feature_enabled && !ctrl.config().enabled);
    CHECK(!ctrl.config().tabs);
  }

  // 21e. 16 MiB inbox.json SSOT boundary checks.
  CHECK(zan::kMaxSyncInboxJsonBytes == 16u * 1024u * 1024u);
  CHECK(zan::IsValidSyncInboxByteLength(0));
  CHECK(zan::IsValidSyncInboxByteLength(
      static_cast<int64_t>(zan::kMaxSyncInboxJsonBytes)));
  CHECK(!zan::IsValidSyncInboxByteLength(
      static_cast<int64_t>(zan::kMaxSyncInboxJsonBytes) + 1));
  CHECK(!zan::IsValidSyncInboxByteLength(-1));
}

// 22. Part 2A: Install-level SetFeatureEnabled / SetScope / SetSyncEnabled +
//     cross-profile EffectiveSyncPrefs projection & unhydrated fail-closed.
void TestInstallPrefsMutatorsAndCrossProfileProjection() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());

  // Unhydrated: EffectiveSyncPrefs MUST fail closed; mutators MUST reject.
  {
    const zan::SyncPrefs eff = ctrl.EffectiveSyncPrefs("Default");
    CHECK(!eff.feature_enabled && !eff.enabled && eff.profile_id == "Default");
    bool cb_ok = true;
    std::string cb_err;
    CHECK(ctrl.SetFeatureEnabled(true, [&](bool ok, std::string e) {
                cb_ok = ok;
                cb_err = std::move(e);
              }).kind == zan::InstallDecisionKind::kDeferScanIncomplete);
    CHECK(!cb_ok && cb_err == "not_hydrated");
    CHECK(ctrl.SetScope("tabs", true).kind ==
          zan::InstallDecisionKind::kDeferScanIncomplete);
    CHECK(ctrl.SetSyncEnabled(true, 0).kind ==
          zan::InstallDecisionKind::kDeferScanIncomplete);
  }

  zan::InstallSyncConfig init;
  init.auth_generation = 4;
  init.account_email = "alice@example.com";
  (void)ctrl.HydrateFromGlobal(init, true);

  // Feature disabled -> SetScope MUST reject with sync_feature_disabled.
  {
    bool cb_ok = true;
    std::string cb_err;
    CHECK(ctrl.SetScope("tabs", true, [&](bool ok, std::string e) {
                cb_ok = ok;
                cb_err = std::move(e);
              }).kind == zan::InstallDecisionKind::kRejectInvalidProfile);
    CHECK(!cb_ok && cb_err == "sync_feature_disabled");
    CHECK(ctrl.SetScope("bogus", true).reason == "invalid_scope");
  }

  // Serialized FIFO: SetFeatureEnabled(true) -> SetSyncEnabled(true, 4, alice) -> SetScope("extensions", true).
  CHECK(ctrl.SetFeatureEnabled(true).kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  CHECK(ctrl.SetSyncEnabled(true, 4, {}, "alice@example.com").kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  CHECK(ctrl.SetScope("extensions", true).kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();

  CHECK(ctrl.config().feature_enabled && ctrl.config().enabled);
  CHECK(ctrl.config().has_explicit_scopes);
  CHECK(ctrl.config().tabs && ctrl.config().history && ctrl.config().spaces &&
        ctrl.config().bookmarks && ctrl.config().extensions);
  CHECK(ctrl.config().auth_generation == 4);

  // Cross-profile projection: Default & Profile 1 see identical switches with own profile_id.
  const zan::SyncPrefs p_def = ctrl.EffectiveSyncPrefs("Default");
  const zan::SyncPrefs p_sec = ctrl.EffectiveSyncPrefs("Profile 1");
  CHECK(p_def.profile_id == "Default" && p_sec.profile_id == "Profile 1");
  CHECK(p_def.feature_enabled && p_def.enabled && p_def.extensions);
  CHECK(p_sec.feature_enabled && p_sec.enabled && p_sec.extensions);

  // SetFeatureEnabled(false) pauses sync (ShouldBlockUpload=true, explicitly_disabled=true)
  // without clearing `enabled`, `account_email`, or bumping auth_generation; turning it back
  // on immediately resumes sync, and a restart while OFF keeps feature_enabled=false && enabled=true.
  const auto scan_id = ctrl.BeginProfileScan({"Default"});
  CHECK(scan_id.has_value());
  CHECK(ctrl.CompleteProfileScan(*scan_id, 4, {{"Default", "alice@example.com", false}}).kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();
  CHECK(!ctrl.ShouldBlockUpload("Default", "alice@example.com"));

  CHECK(ctrl.SetFeatureEnabled(false).kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();
  CHECK(!ctrl.config().feature_enabled && ctrl.config().enabled &&
        ctrl.config().explicitly_disabled &&
        ctrl.config().account_email == "alice@example.com");
  CHECK(ctrl.config().auth_generation == 4);
  CHECK(!ctrl.EffectiveSyncPrefs("Profile 1").feature_enabled);
  CHECK(ctrl.EffectiveSyncPrefs("Profile 1").enabled);
  CHECK(ctrl.ShouldBlockUpload("Default", "alice@example.com"));

  // Simulated restart while OFF: UI still sees feature_enabled=false && enabled=true.
  {
    AsyncGlobalWriter restart_writer;
    zan::InstallSyncControllerCore restarted(restart_writer.MakePersistFn());
    CHECK(restarted.HydrateFromGlobal(ctrl.config(), true).kind ==
          zan::InstallDecisionKind::kAccept);
    const zan::SyncPrefs eff_off = restarted.EffectiveSyncPrefs("Default");
    CHECK(!eff_off.feature_enabled && eff_off.enabled);
    CHECK(restarted.config().account_email == "alice@example.com");
    CHECK(restarted.ShouldBlockUpload("Default", "alice@example.com"));
  }

  // Re-enabling feature switch immediately restores sync with preserved account & enabled.
  CHECK(ctrl.SetFeatureEnabled(true).kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();
  CHECK(ctrl.config().feature_enabled && ctrl.config().enabled &&
        !ctrl.config().explicitly_disabled &&
        ctrl.config().account_email == "alice@example.com");
  CHECK(ctrl.EffectiveSyncPrefs("Profile 1").feature_enabled);
  CHECK(ctrl.EffectiveSyncPrefs("Profile 1").enabled);
  CHECK(!ctrl.ShouldBlockUpload("Default", "alice@example.com"));

  // Migration preserves legacy feature_enabled=true when signed out (enabled=false).
  {
    AsyncGlobalWriter mig_writer;
    zan::InstallSyncControllerCore mig_ctrl(mig_writer.MakePersistFn());
    CHECK(mig_ctrl.HydrateFromGlobal(zan::InstallSyncConfig{}, true).kind ==
          zan::InstallDecisionKind::kAccept);
    const auto mig_scan = mig_ctrl.BeginProfileScan({"Default"});
    CHECK(mig_scan.has_value());
    zan::SyncPrefs legacy_feature_only;
    legacy_feature_only.profile_id = "Default";
    legacy_feature_only.feature_enabled = true;
    legacy_feature_only.enabled = false;
    zan::ProfileScanObservation obs{"Default", {}, false, true, legacy_feature_only};
    CHECK(mig_ctrl.CompleteProfileScan(*mig_scan, 0, {obs}).kind ==
          zan::InstallDecisionKind::kDeferWritePending);
    mig_writer.DrainAllOk();
    CHECK(mig_ctrl.config().migrated && mig_ctrl.config().feature_enabled &&
          !mig_ctrl.config().enabled);
  }
}

// 23. Review P1 #1: Single sign-out MUST NOT double-bump auth_generation (6->7)
//     regardless of whether helper refresh arrives before or after SignOutBrowserWide.
void TestSingleSignOutIdempotentGenerationBothTimings() {
  for (int refresh_first : {1, 0}) {
    AsyncGlobalWriter writer;
    zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = true;
    init.account_email = "alice@example.com";
    init.auth_generation = 5;
    init.primary_profile_slug = "default";
    (void)ctrl.HydrateFromGlobal(init, true);

    const uint64_t pre_signout_gen = ctrl.effective_auth_generation();
    CHECK(pre_signout_gen == 5);

    zan::HelperInstallStateSnapshot helper_out;
    helper_out.valid = true;
    helper_out.signed_out = true;
    helper_out.auth_generation = 6;
    helper_out.primary_root_slug = "default";

    if (refresh_first) {
      CHECK(ctrl.ApplyHelperSnapshot(helper_out).kind ==
            zan::InstallDecisionKind::kAccept);
      writer.DrainAllOk();
      CHECK(ctrl.config().auth_generation == 6);
      const auto plan =
          ctrl.SignOutBrowserWide({}, pre_signout_gen + 1);
      CHECK(plan.new_auth_generation == 6);
      writer.DrainAllOk();
    } else {
      const auto plan =
          ctrl.SignOutBrowserWide({}, pre_signout_gen + 1);
      CHECK(plan.new_auth_generation == 6);
      writer.DrainAllOk();
      CHECK(ctrl.ApplyHelperSnapshot(helper_out).kind ==
            zan::InstallDecisionKind::kAccept);
      writer.DrainAllOk();
    }

    CHECK(ctrl.config().auth_generation == 6);
    CHECK(ctrl.effective_auth_generation() == 6);
    CHECK(!ctrl.config().enabled && ctrl.config().account_email.empty());

    // Subsequent scan with real helper gen 6 MUST succeed ("ok"), never stale!
    const auto sid = ctrl.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    const auto d = ctrl.CompleteProfileScanWithHelper(
        *sid, 6,
        {zan::ProfileScanObservation{"Default", "", false}}, helper_out);
    writer.DrainAllOk();
    CHECK(d.kind == zan::InstallDecisionKind::kAccept ||
          d.kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);
    CHECK(ctrl.config().auth_generation == 6);
  }
}

// 24. Review P1 #2: explicitly_disabled=true, migrated=false with active helper
//     snapshot (gen >= 1) MUST preserve explicitly_disabled and skip migration.
void TestExplicitlyDisabledSurvivesActiveHelperSnapshotAndSkipsMigration() {
  zan::InstallSyncControllerCore ctrl;
  zan::InstallSyncConfig init;
  init.explicitly_disabled = true;
  init.migrated = false;
  init.feature_enabled = false;
  init.enabled = false;
  init.auth_generation = 0;
  (void)ctrl.HydrateFromGlobal(init, true);

  const auto sid = ctrl.BeginProfileScan({"Default"});
  CHECK(sid.has_value());
  zan::HelperInstallStateSnapshot active_snap;
  active_snap.valid = true;
  active_snap.auth_generation = 1;
  active_snap.account_email = "alice@example.com";
  active_snap.primary_root_slug = "default";
  zan::SyncPrefs legacy_on;
  legacy_on.feature_enabled = true;
  legacy_on.enabled = true;
  legacy_on.tabs = true;
  legacy_on.spaces = true;

  const auto d = ctrl.CompleteProfileScanWithHelper(
      *sid, 1,
      {zan::ProfileScanObservation{"Default", "alice@example.com", true, true,
                                   legacy_on}},
      active_snap);
  CHECK(d.kind == zan::InstallDecisionKind::kAccept);
  CHECK(ctrl.config().explicitly_disabled);
  CHECK(!ctrl.config().feature_enabled);
  CHECK(!ctrl.config().enabled);
  CHECK(!ctrl.config().tabs && !ctrl.config().spaces);
  CHECK(!ctrl.config().migrated);
}

// 25. Review P1 #3B + P2 #5: Stale SetSyncEnabled(true) after SignOutBrowserWide
//     is rejected and never creates enabled=1 with empty email; sync persist
//     failure returns non-kAccept consistent with callback.
void TestVersionedSetSyncEnabledRejectsAfterSignOutAndSyncFailConsistency() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  (void)ctrl.HydrateFromGlobal(init, true);

  (void)ctrl.SignOutBrowserWide();
  bool stale_ok = true;
  std::string stale_err;
  const auto stale_d = ctrl.SetSyncEnabled(
      true, /*expected_auth_gen=*/5,
      [&](bool ok, std::string err) {
        stale_ok = ok;
        stale_err = std::move(err);
      },
      "alice@example.com");
  CHECK(stale_d.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  CHECK(!stale_ok && stale_err == "stale_generation");
  writer.DrainAllOk();
  CHECK(ctrl.config().auth_generation == 6);
  CHECK(!ctrl.config().enabled && ctrl.config().account_email.empty());

  // Even at current gen 6, SetSyncEnabled(true) with empty email MUST reject!
  const auto empty_d = ctrl.SetSyncEnabled(true, 6);
  CHECK(empty_d.kind == zan::InstallDecisionKind::kDeferWritePending ||
        empty_d.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
  writer.DrainAllOk();
  CHECK(!ctrl.config().enabled && ctrl.config().account_email.empty());

  // Sync persist failure consistency: callback(false) matches non-kAccept return
  // AND preserves exact error reason ("disk_full"), never misclassifying as stale.
  zan::InstallSyncControllerCore fail_ctrl(
      [](const zan::InstallSyncConfig&,
         zan::InstallSyncControllerCore::PersistDoneCallback done) {
        if (done) done(false, "disk_full");
      });
  zan::InstallSyncConfig f_init;
  f_init.feature_enabled = true;
  f_init.account_email = "alice@example.com";
  f_init.auth_generation = 1;
  (void)fail_ctrl.HydrateFromGlobal(f_init, true);
  bool f_ok = true;
  std::string f_err;
  const auto fd1 = fail_ctrl.SetFeatureEnabled(
      false, [&](bool ok, std::string e) { f_ok = ok; f_err = std::move(e); });
  CHECK(!f_ok && f_err == "disk_full" &&
        fd1.kind != zan::InstallDecisionKind::kAccept &&
        fd1.reason == "disk_full");
  f_ok = true;
  f_err.clear();
  const auto fd2 = fail_ctrl.SetScope(
      "tabs", true,
      [&](bool ok, std::string e) { f_ok = ok; f_err = std::move(e); });
  CHECK(!f_ok && f_err == "disk_full" &&
        fd2.kind != zan::InstallDecisionKind::kAccept &&
        fd2.reason == "disk_full");
  f_ok = true;
  f_err.clear();
  const auto fd3 = fail_ctrl.SetSyncEnabled(
      true, 1, [&](bool ok, std::string e) { f_ok = ok; f_err = std::move(e); },
      "alice@example.com");
  CHECK(!f_ok && f_err == "disk_full" &&
        fd3.kind != zan::InstallDecisionKind::kAccept &&
        fd3.reason == "disk_full");
}

// 26. Review R2 P1 #1 & #2: First login with empty install email succeeds;
//     stale login A rejected against newer account B (gen 7) or sign-out (gen 6).
void TestLoginEmailBindingAndAccountMismatchRejection() {
  // 26a. First-time login with empty install account_email succeeds.
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto d = ctrl.SetSyncEnabled(true, 0, {}, "alice@example.com");
    CHECK(d.kind == zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.config().enabled);
    CHECK(ctrl.config().account_email == "alice@example.com");
  }

  // 26b. Account A completes when install already holds account B (gen 7) -> reject!
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = true;
    init.account_email = "bob@example.com";
    init.auth_generation = 7;
    (void)ctrl.HydrateFromGlobal(init, true);
    CHECK(ctrl.SetSyncEnabled(true, 7, {}, "alice@example.com").kind ==
          zan::InstallDecisionKind::kRejectStaleGeneration);
    CHECK(ctrl.SetSyncEnabled(true, 5, {}, "alice@example.com").kind ==
          zan::InstallDecisionKind::kRejectStaleGeneration);
    CHECK(ctrl.config().account_email == "bob@example.com");
    CHECK(ctrl.config().auth_generation == 7);
  }

  // 26c. Account A lags behind sign-out (gen 6) -> reject & keep enabled=false!
  {
    zan::InstallSyncControllerCore ctrl;
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = false;
    init.explicitly_disabled = true;
    init.auth_generation = 6;
    (void)ctrl.HydrateFromGlobal(init, true);
    CHECK(ctrl.SetSyncEnabled(true, 5, {}, "alice@example.com").kind ==
          zan::InstallDecisionKind::kRejectStaleGeneration);
    CHECK(!ctrl.config().enabled && ctrl.config().account_email.empty());
  }
}

// 27. Review R2 P1 #3: Late SignOutBrowserWide(6) after newer login B (gen 7)
//     MUST reject with stale_generation and preserve gen 7 / enabled=true / B!
void TestLateSignOutDoesNotWipeNewerLoginB() {
  AsyncGlobalWriter writer;
  zan::InstallSyncControllerCore ctrl(writer.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.account_email = "alice@example.com";
  init.auth_generation = 5;
  init.primary_profile_slug = "default";
  (void)ctrl.HydrateFromGlobal(init, true);

  // Logout A starts at gen 5 (target_gen = 6), helper writes logout gen 6.
  zan::HelperInstallStateSnapshot out6;
  out6.valid = true;
  out6.signed_out = true;
  out6.auth_generation = 6;
  out6.primary_root_slug = "default";
  CHECK(ctrl.ApplyHelperSnapshot(out6).kind ==
        zan::InstallDecisionKind::kAccept);
  writer.DrainAllOk();

  // Newer login B advances install to gen 7 (bob@example.com, enabled=true).
  zan::HelperInstallStateSnapshot login7;
  login7.valid = true;
  login7.signed_out = false;
  login7.auth_generation = 7;
  login7.account_email = "bob@example.com";
  login7.primary_root_slug = "default";
  CHECK(ctrl.ApplyHelperSnapshot(login7).kind ==
        zan::InstallDecisionKind::kAccept);
  writer.DrainAllOk();
  CHECK(ctrl.SetSyncEnabled(true, 7, {}, "bob@example.com").kind ==
        zan::InstallDecisionKind::kDeferWritePending);
  writer.DrainAllOk();
  CHECK(ctrl.config().auth_generation == 7 && ctrl.config().enabled &&
        ctrl.config().account_email == "bob@example.com");

  // Late async cleanup from logout A calls SignOutBrowserWide(done, target=6).
  bool late_ok = true;
  std::string late_err;
  const auto plan = ctrl.SignOutBrowserWide(
      [&](bool ok, std::string e) {
        late_ok = ok;
        late_err = std::move(e);
      },
      /*min_target_gen=*/6);
  CHECK(plan.new_auth_generation == 0);
  CHECK(!late_ok && late_err == "stale_generation");
  writer.DrainAllOk();
  CHECK(ctrl.config().auth_generation == 7);
  CHECK(ctrl.config().enabled);
  CHECK(ctrl.config().account_email == "bob@example.com");
}

// 28. Review R3 P1 #1/#2/#3: Full review_probe matrix (A0/A1/A2 refresh race,
//     B 4x signout+relogin timings, C restart-signed-out, D cancel+retry,
//     E migration zero-relogin with email present and absent, plus concurrent
//     signout / account-B rejection).
void TestMonotonicAuthGenerationLoginCommitAndMigrationMatrix() {
  auto make_snap = [](uint64_t gen, bool signed_out, const char* email) {
    zan::HelperInstallStateSnapshot s;
    s.valid = true;
    s.auth_generation = gen;
    s.signed_out = signed_out;
    s.account_email = email;
    s.primary_root_slug = "default";
    s.device_id = "dev";
    return s;
  };
  auto do_scan = [](zan::InstallSyncControllerCore& c, AsyncGlobalWriter& w,
                    const zan::HelperInstallStateSnapshot& snap) {
    const auto sid = c.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    const uint64_t sg = (std::max)(c.effective_auth_generation(),
                                   snap.valid ? snap.auth_generation : 0);
    (void)c.CompleteProfileScanWithHelper(
        *sid, sg, {zan::ProfileScanObservation{"Default", "", false}}, snap);
    w.DrainAllOk();
  };
  auto do_login = [&](zan::InstallSyncControllerCore& c, AsyncGlobalWriter& w,
                      const char* email, bool refresh_first) {
    const uint64_t pre_op = c.effective_auth_generation();
    const auto after = make_snap(pre_op + 1, false, email);
    bool ok = false;
    if (refresh_first) {
      (void)c.BeginHelperRefresh(true);
      (void)c.FinishHelperRefresh(after);
      w.DrainAllOk();
      (void)c.SetSyncEnabled(true, pre_op,
                             [&](bool o, std::string) { ok = o; }, email);
      w.DrainAllOk();
    } else {
      (void)c.BeginHelperRefresh(true);
      (void)c.SetSyncEnabled(true, pre_op,
                             [&](bool o, std::string) { ok = o; }, email);
      w.DrainAllOk();
      (void)c.FinishHelperRefresh(after);
      w.DrainAllOk();
    }
    return ok;
  };

  // A0 & A1: Fresh login at gen 5 with refresh after or before SetSyncEnabled.
  for (bool rf : {false, true}) {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig i;
    i.feature_enabled = i.migrated = true;
    i.auth_generation = 5;
    i.primary_profile_slug = "default";
    (void)c.HydrateFromGlobal(i, true);
    do_scan(c, w, {});
    CHECK(do_login(c, w, "alice@example.com", rf));
    CHECK(c.config().auth_generation == 6 && c.config().enabled &&
          c.config().account_email == "alice@example.com");
  }

  // A2: SetSyncEnabled queued behind peer write while own helper refresh lands.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig i;
    i.feature_enabled = i.migrated = true;
    i.auth_generation = 5;
    i.primary_profile_slug = "default";
    (void)c.HydrateFromGlobal(i, true);
    do_scan(c, w, {});
    (void)c.SetScope("history", true);
    bool ok = false;
    (void)c.BeginHelperRefresh(true);
    (void)c.SetSyncEnabled(true, 5, [&](bool o, std::string) { ok = o; },
                           "alice@example.com");
    (void)c.FinishHelperRefresh(make_snap(6, false, "alice@example.com"));
    w.DrainAllOk();
    CHECK(ok && c.config().auth_generation == 6 && c.config().enabled &&
          c.config().account_email == "alice@example.com");
  }

  // B: Sign out then sign back in across all 4 refresh timings -> 1st attempt succeeds.
  for (bool so_rf : {false, true}) {
    for (bool li_rf : {false, true}) {
      AsyncGlobalWriter w;
      zan::InstallSyncControllerCore c(w.MakePersistFn());
      zan::InstallSyncConfig i;
      i.feature_enabled = i.enabled = i.migrated = i.has_explicit_scopes = true;
      i.tabs = true;
      i.account_email = i.last_synced_email = "alice@example.com";
      i.auth_generation = 5;
      i.primary_profile_slug = "default";
      (void)c.HydrateFromGlobal(i, true);
      do_scan(c, w, make_snap(5, false, "alice@example.com"));

      const uint64_t pre_so = c.effective_auth_generation();
      const auto out = make_snap(pre_so + 1, true, "");
      (void)c.BeginHelperRefresh(true);
      if (so_rf) {
        (void)c.FinishHelperRefresh(out);
        w.DrainAllOk();
      }
      (void)c.SignOutBrowserWide({}, pre_so + 1);
      w.DrainAllOk();
      if (!so_rf) {
        (void)c.FinishHelperRefresh(out);
        w.DrainAllOk();
      }
      CHECK(c.config().auth_generation == 6 && !c.config().enabled &&
            c.config().explicitly_disabled);

      CHECK(do_login(c, w, "alice@example.com", li_rf));
      CHECK(c.config().auth_generation == 7 && c.config().enabled &&
            !c.config().explicitly_disabled &&
            c.config().account_email == "alice@example.com");
    }
  }

  // C: Restart while signed out at gen 6, startup scan reads signed_out snap, then sign in.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig i;
    i.feature_enabled = i.migrated = i.explicitly_disabled = true;
    i.has_explicit_scopes = i.tabs = true;
    i.last_synced_email = "alice@example.com";
    i.auth_generation = 6;
    i.primary_profile_slug = "default";
    (void)c.HydrateFromGlobal(i, true);
    do_scan(c, w, make_snap(6, true, ""));
    CHECK(do_login(c, w, "alice@example.com", false));
    CHECK(c.config().auth_generation == 7 && c.config().enabled &&
          !c.config().explicitly_disabled);
  }

  // D: Fresh install, first sign-in cancelled (writes gen 0 signed_out), then retried.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig i;
    (void)c.HydrateFromGlobal(i, true);
    do_scan(c, w, {});
    (void)c.SetFeatureEnabled(true);
    w.DrainAllOk();
    (void)c.BeginHelperRefresh(true);
    (void)c.FinishHelperRefresh(make_snap(0, true, ""));
    w.DrainAllOk();
    CHECK(do_login(c, w, "alice@example.com", false));
    CHECK(c.config().auth_generation == 1 && c.config().enabled &&
          c.config().account_email == "alice@example.com");
  }

  // E: Legacy migration populates account_email when available and never signs out.
  for (const char* email : {"alice@example.com", ""}) {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig i;
    (void)c.HydrateFromGlobal(i, true);
    zan::SyncPrefs lp;
    lp.feature_enabled = lp.enabled = lp.tabs = true;
    const auto sid = c.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    (void)c.CompleteProfileScan(
        *sid, 0,
        {zan::ProfileScanObservation{"Default", email, true, true, lp}});
    w.DrainAllOk();
    CHECK(c.config().migrated && c.config().feature_enabled &&
          c.config().enabled && !c.config().explicitly_disabled);
    if (std::string_view(email).empty()) {
      CHECK(c.config().account_email.empty());
    } else {
      CHECK(c.config().account_email == email &&
            c.config().last_synced_email == email);
    }
    const auto bd =
        c.ResolveOrAssignBucketForProfile("Default", "p_aaaabbbbccccdddd", email);
    CHECK(bd.kind == zan::InstallDecisionKind::kDeferWritePending);
    w.DrainAllOk();
    CHECK(c.config().enabled && !c.config().explicitly_disabled);
  }
}

void TestStaleLoginCommitRejectedAfterSameGenSignOut() {
  auto make_snap = [](uint64_t gen, bool signed_out, std::string email) {
    zan::HelperInstallStateSnapshot s;
    s.valid = true;
    s.auth_generation = gen;
    s.signed_out = signed_out;
    s.account_email = std::move(email);
    return s;
  };

  // N8a-1: SignOutBrowserWide lands (gen=1, enabled=false, email="") and
  // helper confirms signed_out=true at gen=1; stale SetSyncEnabled(true, 0)
  // MUST be rejected with stale_generation and zero disk writes.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.migrated = true;
    (void)c.HydrateFromGlobal(init, true);
    const auto sid = c.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    (void)c.CompleteProfileScan(
        *sid, 0, {zan::ProfileScanObservation{"Default", "", false}});
    w.DrainAllOk();
    (void)c.SignOutBrowserWide({});
    w.DrainAllOk();
    CHECK(c.config().auth_generation == 1 && !c.config().enabled &&
          c.config().account_email.empty());
    (void)c.ApplyHelperSnapshot(make_snap(1, true, ""));
    w.DrainAllOk();
    const uint64_t writes_before = c.persisted_write_count();
    bool done_ok = true;
    std::string done_err;
    const auto dec = c.SetSyncEnabled(
        true, 0,
        [&](bool ok, std::string err) {
          done_ok = ok;
          done_err = std::move(err);
        },
        "alice@example.com");
    CHECK(dec.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
    CHECK(dec.reason == "stale_generation");
    CHECK(!done_ok && done_err == "stale_generation");
    CHECK(!c.has_pending_writes() && c.persisted_write_count() == writes_before);
    CHECK(!c.config().enabled && c.config().account_email.empty());
  }

  // N8a-2 (enqueue guard): Real same-generation SignOutBrowserWide(min=1) lands
  // AFTER helper snapshot (gen=1, signed_out=false, email=alice) committed.
  // Stale SetSyncEnabled(true, 0, alice) MUST be rejected immediately at
  // enqueue with stale_generation (no pending write, enabled stays false).
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.migrated = true;
    (void)c.HydrateFromGlobal(init, true);
    const auto sid = c.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    (void)c.CompleteProfileScan(
        *sid, 0, {zan::ProfileScanObservation{"Default", "", false}});
    w.DrainAllOk();
    (void)c.ApplyHelperSnapshot(make_snap(1, false, "alice@example.com"));
    w.DrainAllOk();
    CHECK(c.config().auth_generation == 1 &&
          c.config().account_email == "alice@example.com");
    (void)c.SignOutBrowserWide({}, /*min_target_gen=*/1);
    w.DrainAllOk();
    CHECK(c.config().auth_generation == 1 && !c.config().enabled &&
          c.config().account_email.empty());
    const uint64_t writes_before = c.persisted_write_count();
    const auto dec = c.SetSyncEnabled(true, 0, {}, "alice@example.com");
    CHECK(dec.kind == zan::InstallDecisionKind::kRejectStaleGeneration);
    CHECK(dec.reason == "stale_generation");
    CHECK(!c.has_pending_writes() && c.persisted_write_count() == writes_before);
    CHECK(!c.config().enabled && c.config().account_email.empty());
  }

  // N8a-3 (dequeue guard): SetSyncEnabled(true, 0, alice) is enqueued while an
  // in-flight write clears account_email at gen=1 (leaving committed helper
  // snapshot at gen=1 active alice). On dequeue, `own_refresh_landed_ok` MUST
  // still reject with stale_generation and keep enabled=false.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.migrated = true;
    (void)c.HydrateFromGlobal(init, true);
    const auto sid = c.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    (void)c.CompleteProfileScan(
        *sid, 0, {zan::ProfileScanObservation{"Default", "", false}});
    w.DrainAllOk();
    (void)c.ApplyHelperSnapshot(make_snap(1, false, "alice@example.com"));
    w.DrainAllOk();
    // In-flight write clears account_email while keeping auth_generation==1.
    c.EnqueueConfigCommit([](zan::InstallSyncConfig& cfg) {
      cfg.account_email.clear();
      cfg.enabled = false;
      cfg.explicitly_disabled = true;
      return true;
    });
    CHECK(c.has_pending_writes());
    bool done_ok = true;
    std::string done_err;
    const auto dec = c.SetSyncEnabled(
        true, 0,
        [&](bool ok, std::string err) {
          done_ok = ok;
          done_err = std::move(err);
        },
        "alice@example.com");
    CHECK(dec.kind == zan::InstallDecisionKind::kDeferWritePending);
    w.DrainAllOk();
    CHECK(!done_ok && done_err == "stale_generation");
    CHECK(!c.config().enabled && c.config().account_email.empty());
  }

  // N8b: Normal login completion where helper refresh (gen=1, signed_out=false,
  // email=alice) landed before SetSyncEnabled(true, 0, alice) MUST succeed and
  // persist enabled=true, account_email=alice.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore c(w.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.migrated = true;
    (void)c.HydrateFromGlobal(init, true);
    const auto sid = c.BeginProfileScan({"Default"});
    CHECK(sid.has_value());
    (void)c.CompleteProfileScan(
        *sid, 0, {zan::ProfileScanObservation{"Default", "", false}});
    w.DrainAllOk();
    (void)c.ApplyHelperSnapshot(make_snap(1, false, "alice@example.com"));
    w.DrainAllOk();
    bool done_ok = false;
    const auto dec = c.SetSyncEnabled(
        true, 0, [&](bool ok, std::string) { done_ok = ok; },
        "alice@example.com");
    CHECK(dec.kind == zan::InstallDecisionKind::kDeferWritePending);
    w.DrainAllOk();
    CHECK(done_ok);
    CHECK(c.config().enabled && c.config().account_email == "alice@example.com");
  }
}

void TestSecondaryProfileAccountInheritanceAndForeignBlock() {
  // S5 (real InstallSyncControllerCore::ShouldBlockUpload):
  // Signed-out profile with multi-profile enabled MUST resolve to kSignOut
  // (never kPauseBlocked / install_paused=true), even though ShouldBlockUpload
  // returns true while !cfg.enabled; after login completes with drain swallowed
  // during kLoginCommitting, re-evaluating ShouldBlockUpload yields unpaused
  // and scheduler arms promptly.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore ctrl(w.MakePersistFn());
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = false;
    init.migrated = true;
    (void)ctrl.HydrateFromGlobal(init, true);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    (void)ctrl.CompleteProfileScan(
        *sid, 0,
        {zan::ProfileScanObservation{"Default", "", false},
         zan::ProfileScanObservation{"Profile 1", "", false}});
    w.DrainAllOk();

    // Signed-out state: real ShouldBlockUpload() is true because !cfg.enabled.
    const bool real_block_before = ctrl.ShouldBlockUpload("Default", "");
    CHECK(real_block_before);
    const auto eff_before = ctrl.EffectiveSyncPrefs("Default");
    CHECK(!eff_before.enabled);
    const auto on_load_out = zan::ResolveLocalProfileAccountOnLoad(
        /*multi_profile_enabled=*/true, eff_before.enabled, ctrl.hydrated(),
        ctrl.config(), real_block_before, "", "signed_out");
    CHECK(on_load_out.action == zan::LocalProfileAccountAction::kSignOut);

    // Login completes -> SetSyncEnabled(true, 0, alice) commits; even if drain
    // notification was swallowed during kLoginCommitting, re-evaluating real
    // ShouldBlockUpload() yields false so install_paused_ is cleared and
    // scheduler arms immediately.
    (void)ctrl.SetSyncEnabled(true, 0, {}, "alice@example.com");
    w.DrainAllOk();
    const bool real_block_after =
        ctrl.ShouldBlockUpload("Default", "alice@example.com");
    CHECK(!real_block_after);

    // Secondary Profile 1 without status.json inherits alice@example.com.
    const auto eff_p1 = ctrl.EffectiveSyncPrefs("Profile 1");
    CHECK(eff_p1.enabled);
    const auto p1 = zan::ResolveLocalProfileAccountOnLoad(
        /*multi_profile_enabled=*/true, eff_p1.enabled, ctrl.hydrated(),
        ctrl.config(), ctrl.ShouldBlockUpload("Profile 1", ""), "",
        "signed_out");
    CHECK(p1.action == zan::LocalProfileAccountAction::kActivate);
    CHECK(p1.inherited_from_install);
    CHECK(p1.resolved_account_email == "alice@example.com");
    CHECK(p1.resolved_state == "synced");

    // Foreign Profile 2 (bob@example.com) is blocked by real ShouldBlockUpload
    // and NEVER inherits alice@example.com.
    const bool real_block_p2 =
        ctrl.ShouldBlockUpload("Profile 2", "bob@example.com");
    CHECK(real_block_p2);
    const auto p2 = zan::ResolveLocalProfileAccountOnLoad(
        /*multi_profile_enabled=*/true, eff_p1.enabled, ctrl.hydrated(),
        ctrl.config(), real_block_p2, "bob@example.com", "synced");
    CHECK(p2.action == zan::LocalProfileAccountAction::kPauseBlocked);
    CHECK(!p2.inherited_from_install);
    CHECK(p2.resolved_account_email == "bob@example.com");

    // Browser-wide sign-out -> Profile 1 resolves to kSignOut.
    (void)ctrl.SignOutBrowserWide({});
    w.DrainAllOk();
    const auto eff_out = ctrl.EffectiveSyncPrefs("Profile 1");
    CHECK(!eff_out.enabled);
    const auto p1_out = zan::ResolveLocalProfileAccountOnLoad(
        /*multi_profile_enabled=*/true, eff_out.enabled, ctrl.hydrated(),
        ctrl.config(), ctrl.ShouldBlockUpload("Profile 1", ""), "",
        "signed_out");
    CHECK(p1_out.action == zan::LocalProfileAccountAction::kSignOut);
    CHECK(p1_out.resolved_account_email.empty());
  }
}

void TestTransientInstallDeferralRecoveryAndZeroSpinGuard() {
  AsyncGlobalWriter w;
  zan::InstallSyncControllerCore c(w.MakePersistFn());
  zan::InstallSyncConfig init;
  init.feature_enabled = init.enabled = true;
  init.migrated = true;
  init.account_email = "alice@example.com";
  (void)c.HydrateFromGlobal(init, true);
  const auto sid = c.BeginProfileScan({"Default", "Profile 1"});
  CHECK(sid.has_value());
  (void)c.CompleteProfileScan(
      *sid, 0,
      {zan::ProfileScanObservation{"Default", "alice@example.com", false},
       zan::ProfileScanObservation{"Profile 1", "", false}});
  w.DrainAllOk();

  zan::SyncScheduler sched;
  int64_t now = 500000;
  sched.OnSessionActivated(now, /*schedule_startup_pull=*/false);
  // Steady-state foreground poll becomes due at +60s.
  now += zan::kSyncForegroundPollMs;
  CHECK(sched.PollDue(now) == zan::SyncTriggerReason::kForegroundPoll);
  const uint64_t ep1 = sched.OnSyncStarted();

  // First sync triggers async bucket bind -> kDeferWritePending.
  const auto d1 = c.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_1122334455667788", "alice@example.com");
  CHECK(d1.kind == zan::InstallDecisionKind::kDeferWritePending);
  CHECK(zan::IsTransientInstallDeferral(d1));
  int consecutive_deferrals = 1;
  const auto act1 = zan::DecideTransientInstallDeferralAction(
      consecutive_deferrals, c.has_pending_writes(),
      c.needs_helper_verification(), c.scan_state());
  CHECK(act1 ==
        zan::TransientInstallDeferralAction::kDeferUntilControllerChanged);
  CHECK(sched.CancelInFlightSync(ep1));
  CHECK(sched.consecutive_failures() == 0);
  CHECK(!sched.backoff_until_ms().has_value());
  bool defer_retry_pending = true;

  // ArmTimer guard: even though steady-state poll is still due at `now`
  // (delay=0), `defer_retry_pending` suppresses immediate 0ms re-entry so the
  // 3-retry budget is NOT burned before WriteGlobal finishes.
  CHECK(sched.NextDueMs(now).has_value() && *sched.NextDueMs(now) <= now);
  CHECK(!zan::ShouldResumeDeferredInstallSync(
      defer_retry_pending, c.has_pending_writes(),
      c.needs_helper_verification(), c.scan_state(), /*eff_enabled=*/true,
      /*can_export=*/true, sched.is_signed_in(), /*busy=*/false,
      /*install_paused=*/false));

  // WriteGlobal finishes 10ms later -> controller drains -> resume promptly!
  now += 10;
  w.DrainAllOk();
  CHECK(zan::ShouldResumeDeferredInstallSync(
      defer_retry_pending, c.has_pending_writes(),
      c.needs_helper_verification(), c.scan_state(), /*eff_enabled=*/true,
      /*can_export=*/true, sched.is_signed_in(), /*busy=*/false,
      /*install_paused=*/false));
  defer_retry_pending = false;
  sched.ScheduleImmediateRetry(now, zan::kInstallDeferralImmediateRetryDelayMs);
  const auto due2 = sched.NextDueEntry(now);
  CHECK(due2.has_value());
  CHECK(due2->due_ms <= now + zan::kInstallDeferralImmediateRetryDelayMs);
  CHECK(sched.consecutive_failures() == 0);

  // Within <=50ms sync fires and immediately resolves bound bucket.
  now += zan::kInstallDeferralImmediateRetryDelayMs;
  CHECK(sched.PollDue(now).has_value());
  const uint64_t ep2 = sched.OnSyncStarted();
  const auto d2 = c.ResolveOrAssignBucketForProfile(
      "Profile 1", "p_9999999999999999", "alice@example.com");
  CHECK(d2.kind == zan::InstallDecisionKind::kAccept && d2.allow_upload &&
        d2.bucket_id == "p_1122334455667788");
  CHECK(sched.OnSyncSuccess(ep2, now + 20));

  // Rare race: deferral returned when queue already drained & scan complete
  // -> kRetryImmediately (not stuck waiting for another change event).
  CHECK(zan::DecideTransientInstallDeferralAction(
            1, /*has_pending_writes=*/false,
            /*needs_helper_verification=*/false,
            zan::ScanCompleteness::kComplete) ==
        zan::TransientInstallDeferralAction::kRetryImmediately);

  // Defensive liveness: if no write, refresh, or scan is in progress
  // (`kNotStarted`), fall back to bounded backoff instead of hanging forever.
  CHECK(zan::DecideTransientInstallDeferralAction(
            1, /*has_pending_writes=*/false,
            /*needs_helper_verification=*/false,
            zan::ScanCompleteness::kNotStarted) ==
        zan::TransientInstallDeferralAction::kFallbackBackoff);

  // >3 consecutive deferrals without progress -> fall back to 30s backoff.
  CHECK(zan::DecideTransientInstallDeferralAction(
            4, /*has_pending_writes=*/true,
            /*needs_helper_verification=*/false,
            zan::ScanCompleteness::kComplete) ==
        zan::TransientInstallDeferralAction::kFallbackBackoff);
  const uint64_t ep3 = sched.OnSyncStarted();
  CHECK(sched.OnSyncFailure(ep3, now + 100, false, false));
  CHECK(sched.consecutive_failures() == 1);
  CHECK(sched.NextDueMs(now + 100) == now + 100 + zan::kSyncBackoffStep1Ms);
}

void TestCoordinatorPolicyDecisionsAndGateState() {
  // 1. ShouldPauseInstallSync (single source of truth for install_paused_).
  {
    CHECK(!zan::ShouldPauseInstallSync(false, true, true));
    CHECK(!zan::ShouldPauseInstallSync(false, true, false, /*force_pause=*/true));
    CHECK(!zan::ShouldPauseInstallSync(true, false, true));
    CHECK(!zan::ShouldPauseInstallSync(true, false, false, /*force_pause=*/true));
    CHECK(zan::ShouldPauseInstallSync(true, true, true));
    CHECK(!zan::ShouldPauseInstallSync(true, true, false));
    CHECK(zan::ShouldPauseInstallSync(true, true, false, /*force_pause=*/true));
  }

  // 2. Owner verified scheduler action.
  {
    CHECK(zan::EvaluateOwnerVerifiedAction("signed_out", false) ==
          zan::OwnerVerifiedSchedulerAction::kNone);
    CHECK(zan::EvaluateOwnerVerifiedAction("paused_reauth", false) ==
          zan::OwnerVerifiedSchedulerAction::kActivateAuthExpired);
    CHECK(zan::EvaluateOwnerVerifiedAction("synced", false) ==
          zan::OwnerVerifiedSchedulerAction::kActivateAndArm);
    CHECK(zan::EvaluateOwnerVerifiedAction("synced", true) ==
          zan::OwnerVerifiedSchedulerAction::kArmOnly);
  }

  // 3. Install controller change wake-up plan (all boundary & mutant guards).
  {
    // 3a. Feature disabled -> kDisableFeature + monotonic auth_gen.
    {
      zan::InstallControllerChangeInput in;
      in.feature_active = false;
      in.install_auth_gen = 3;
      in.last_observed_auth_gen = 1;
      const auto p = zan::EvaluateInstallControllerChange(in);
      CHECK(p.action == zan::InstallChangeAction::kDisableFeature);
      CHECK(p.next_observed_auth_gen == 3);

      // next_observed_auth_gen must be monotonic (never regress to lower gen).
      in.last_observed_auth_gen = 5;
      in.install_auth_gen = 2;
      const auto p_mono = zan::EvaluateInstallControllerChange(in);
      CHECK(p_mono.next_observed_auth_gen == 5);
    }

    // 3b. Login committing: matching email keeps committing, explicitly_disabled
    //     or signed-out breaks out into kSignOutOrRefresh even when local_signed_in=false.
    {
      zan::InstallControllerChangeInput in;
      in.feature_active = true;
      in.install_hydrated = true;
      in.install_enabled = true;
      in.effective_enabled = true;
      in.is_login_committing = true;
      in.install_account_email = "alice@example.com";
      in.in_flight_login_email = "ALICE@example.com";
      CHECK(zan::EvaluateInstallControllerChange(in).action ==
            zan::InstallChangeAction::kKeepLoginCommitting);

      // explicitly_disabled=true must NOT stay in kKeepLoginCommitting and
      // must trigger kSignOutOrRefresh even with local_signed_in=false.
      in.install_explicitly_disabled = true;
      in.install_enabled = false;
      const auto p_dis = zan::EvaluateInstallControllerChange(in);
      CHECK(p_dis.action == zan::InstallChangeAction::kSignOutOrRefresh);
      CHECK(p_dis.install_signed_out && !p_dis.should_refresh_local_state);
    }

    // 3c. install_signed_out requires install_hydrated=true; local_signed_in
    //     includes install_defer_retry_pending=true alone.
    {
      zan::InstallControllerChangeInput in;
      in.feature_active = true;
      in.install_hydrated = false;
      in.install_enabled = false;
      in.install_explicitly_disabled = true;
      in.scheduler_signed_in = true;
      CHECK(zan::EvaluateInstallControllerChange(in).action ==
            zan::InstallChangeAction::kReconcileAndWake);

      in.install_hydrated = true;
      in.scheduler_signed_in = false;
      in.install_defer_retry_pending = false;
      CHECK(zan::EvaluateInstallControllerChange(in).action ==
            zan::InstallChangeAction::kReconcileAndWake);

      in.install_defer_retry_pending = true;
      const auto p_defer = zan::EvaluateInstallControllerChange(in);
      CHECK(p_defer.action == zan::InstallChangeAction::kSignOutOrRefresh);
      CHECK(p_defer.install_signed_out);
    }

    // 3d. gen_advanced requires auth_gen_initialized=true; empty session email
    //     is NOT an account mismatch; session_busy suppresses refresh on
    //     kSignOutOrRefresh.
    {
      zan::InstallControllerChangeInput in;
      in.feature_active = true;
      in.install_hydrated = true;
      in.install_enabled = true;
      in.effective_enabled = true;
      in.auth_gen_initialized = false;
      in.last_observed_auth_gen = 2;
      in.install_auth_gen = 3;
      in.session_account_email = "bob@example.com";
      in.install_account_email = "alice@example.com";
      CHECK(zan::EvaluateInstallControllerChange(in).action ==
            zan::InstallChangeAction::kReconcileAndWake);

      in.auth_gen_initialized = true;
      const auto p_mm = zan::EvaluateInstallControllerChange(in);
      CHECK(p_mm.action == zan::InstallChangeAction::kSignOutOrRefresh);
      CHECK(!p_mm.install_signed_out && p_mm.should_refresh_local_state);

      in.session_busy = true;
      const auto p_mm_busy = zan::EvaluateInstallControllerChange(in);
      CHECK(p_mm_busy.action == zan::InstallChangeAction::kSignOutOrRefresh);
      CHECK(!p_mm_busy.should_refresh_local_state);

      // Empty session_account_email must NOT trigger account_mismatch sign-out.
      in.session_busy = false;
      in.session_account_email = "";
      CHECK(zan::EvaluateInstallControllerChange(in).action ==
            zan::InstallChangeAction::kReconcileAndWake);
    }

    // 3e. clear_runtime_enabled_halted requires non-empty install_account_email
    //     and downstream branches must use the post-clear effective_enabled.
    {
      zan::InstallControllerChangeInput in;
      in.feature_active = true;
      in.install_hydrated = true;
      in.install_enabled = true;
      in.effective_enabled = false;  // halted prior to clear
      in.local_state_loaded = true;
      in.scheduler_signed_in = false;
      in.should_block_upload = false;
      in.install_account_email = "";
      const auto p_no_email = zan::EvaluateInstallControllerChange(in);
      CHECK(p_no_email.action == zan::InstallChangeAction::kReconcileAndWake);
      CHECK(!p_no_email.clear_runtime_enabled_halted);
      CHECK(!p_no_email.should_refresh_local_state);

      in.install_account_email = "alice@example.com";
      const auto p_cleared = zan::EvaluateInstallControllerChange(in);
      CHECK(p_cleared.action == zan::InstallChangeAction::kReconcileAndWake);
      CHECK(p_cleared.clear_runtime_enabled_halted);
      CHECK(p_cleared.should_refresh_local_state);
    }

    // 3f. local_state_loaded=false vs true, session_busy guard on kReconcileAndWake,
    //     should_arm_timer requires scheduler_signed_in=true, and resume deferred sync.
    {
      zan::InstallControllerChangeInput in;
      in.feature_active = true;
      in.install_hydrated = true;
      in.install_enabled = false;
      in.effective_enabled = false;
      in.local_state_loaded = false;
      in.session_busy = false;
      CHECK(zan::EvaluateInstallControllerChange(in).should_refresh_local_state);

      in.session_busy = true;
      CHECK(!zan::EvaluateInstallControllerChange(in).should_refresh_local_state);

      in.session_busy = false;
      in.local_state_loaded = true;
      CHECK(!zan::EvaluateInstallControllerChange(in).should_refresh_local_state);

      // Unpause: should_arm_timer is false when scheduler_signed_in=false,
      // true when scheduler_signed_in=true.
      in.install_enabled = true;
      in.effective_enabled = true;
      in.install_account_email = "alice@example.com";
      in.install_paused = true;
      in.should_block_upload = false;
      in.can_export = true;
      in.scheduler_signed_in = false;
      in.install_defer_retry_pending = true;
      in.scan_state = zan::ScanCompleteness::kComplete;
      const auto p_not_signed = zan::EvaluateInstallControllerChange(in);
      CHECK(!p_not_signed.should_arm_timer);
      CHECK(!p_not_signed.should_resume_deferred_sync);

      in.scheduler_signed_in = true;
      const auto p_wake = zan::EvaluateInstallControllerChange(in);
      CHECK(p_wake.action == zan::InstallChangeAction::kReconcileAndWake);
      CHECK(p_wake.should_arm_timer && p_wake.should_resume_deferred_sync);
    }

    // 3g. Table-driven guard for EvaluateInstallControllerChange:
    //     each local_signed_in bit alone, empty install email, case-insensitive
    //     vs foreign email match, same-gen foreign guard, and cross-profile disconnect.
    {
      struct Case {
        const char* name;
        bool install_enabled;
        bool install_explicitly_disabled;
        bool auth_gen_initialized;
        uint64_t last_gen;
        uint64_t install_gen;
        bool is_login_committing;
        bool scheduler_signed_in;
        bool can_export;
        bool status_enabled;
        bool defer_retry;
        std::string_view install_email;
        std::string_view login_email;
        std::string_view session_email;
        zan::InstallChangeAction want_action;
        bool want_signed_out;
        bool want_refresh;
      };
      constexpr Case kCases[] = {
          // Each of the 4 local_signed_in flags alone triggers sign-out.
          {"local_scheduler_only",   false, false, false, 1, 1, false, true,  false, false, false, "", "", "", zan::InstallChangeAction::kSignOutOrRefresh, true,  false},
          {"local_can_export_only",  false, false, false, 1, 1, false, false, true,  false, false, "", "", "", zan::InstallChangeAction::kSignOutOrRefresh, true,  false},
          {"local_status_only",      false, false, false, 1, 1, false, false, false, true,  false, "", "", "", zan::InstallChangeAction::kSignOutOrRefresh, true,  false},
          {"local_defer_retry_only", false, false, false, 1, 1, false, false, false, false, true,  "", "", "", zan::InstallChangeAction::kSignOutOrRefresh, true,  false},
          // All 4 local flags false without gen advance stays kReconcileAndWake.
          {"local_none_same_gen",    false, false, false, 1, 1, false, false, false, false, false, "", "", "", zan::InstallChangeAction::kReconcileAndWake, false, false},
          // Explicitly disabled with install_enabled=true still forces disconnect.
          {"explicitly_disabled",    true,  true,  false, 1, 1, false, false, true,  false, false, "alice@example.com", "", "alice@example.com", zan::InstallChangeAction::kSignOutOrRefresh, true, false},
          // Other profile signs out / disables (gen_advanced + install_signed_out) disconnects even when local_signed_in=false.
          {"other_profile_signout",  false, true,  true,  1, 2, false, false, false, false, false, "", "", "", zan::InstallChangeAction::kSignOutOrRefresh, true,  false},
          // Empty install_account_email: no mismatch on gen_advanced; login keeps committing.
          {"empty_install_email_gen",   true, false, true,  1, 2, false, false, false, false, false, "", "", "alice@example.com", zan::InstallChangeAction::kReconcileAndWake, false, true},
          {"empty_install_email_login", true, false, false, 1, 1, true,  false, false, false, false, "", "bob@example.com", "", zan::InstallChangeAction::kKeepLoginCommitting, false, false},
          // Case-insensitive match vs foreign mismatch on gen_advanced, and same-gen foreign does not sign out.
          {"case_insensitive_match",    true, false, true,  1, 2, false, false, false, false, false, "alice@example.com", "", "Alice@Example.com", zan::InstallChangeAction::kReconcileAndWake, false, true},
          {"foreign_email_gen_adv",     true, false, true,  1, 2, false, false, false, false, false, "alice@example.com", "", "bob@example.com",   zan::InstallChangeAction::kSignOutOrRefresh, false, true},
          {"foreign_email_same_gen",    true, false, true,  2, 2, false, false, false, false, false, "alice@example.com", "", "bob@example.com",   zan::InstallChangeAction::kReconcileAndWake, false, true},
          {"foreign_email_stale_gen",   true, false, true,  2, 1, false, false, false, false, false, "alice@example.com", "", "bob@example.com",   zan::InstallChangeAction::kReconcileAndWake, false, true},
          // Login committing with foreign in-flight email does not stay committing.
          {"foreign_inflight_login",    true, false, true,  1, 2, true,  false, false, false, false, "alice@example.com", "bob@example.com", "bob@example.com", zan::InstallChangeAction::kSignOutOrRefresh, false, true},
      };
      size_t idx = 0;
      for (const auto& tc : kCases) {
        zan::InstallControllerChangeInput in;
        in.feature_active = true;
        in.install_hydrated = true;
        in.install_enabled = tc.install_enabled;
        in.install_explicitly_disabled = tc.install_explicitly_disabled;
        in.effective_enabled = tc.install_enabled && !tc.install_explicitly_disabled;
        in.auth_gen_initialized = tc.auth_gen_initialized;
        in.last_observed_auth_gen = tc.last_gen;
        in.install_auth_gen = tc.install_gen;
        in.is_login_committing = tc.is_login_committing;
        in.scheduler_signed_in = tc.scheduler_signed_in;
        in.can_export = tc.can_export;
        in.status_enabled = tc.status_enabled;
        in.install_defer_retry_pending = tc.defer_retry;
        in.local_state_loaded = true;
        in.install_account_email = tc.install_email;
        in.in_flight_login_email = tc.login_email;
        in.session_account_email = tc.session_email;
        const auto p = zan::EvaluateInstallControllerChange(in);
        const int before = g_failures;
        CHECK(p.action == tc.want_action);
        CHECK(p.install_signed_out == tc.want_signed_out);
        CHECK(p.should_refresh_local_state == tc.want_refresh);
        if (g_failures != before) {
          std::cerr << "  in EvaluateInstallControllerChange case[" << idx
                    << "] " << tc.name << "\n";
        }
        ++idx;
      }
    }
  }

  // 4. ArmTimer deferral guard.
  {
    CHECK(zan::ShouldArmSyncTimer(false, false, false, false, 0, true, true,
                                  true));
    CHECK(!zan::ShouldArmSyncTimer(true, false, false, false, 0, true, true,
                                   true));
    CHECK(!zan::ShouldArmSyncTimer(false, true, false, false, 0, true, true,
                                   true));
    CHECK(!zan::ShouldArmSyncTimer(false, false, true, false, 0, true, true,
                                   true));
    CHECK(!zan::ShouldArmSyncTimer(false, false, false, true, 0, true, true,
                                   true));
    CHECK(!zan::ShouldArmSyncTimer(false, false, false, false, 1, true, true,
                                   true));
    CHECK(!zan::ShouldArmSyncTimer(false, false, false, false, 0, false, true,
                                   true));
    CHECK(!zan::ShouldArmSyncTimer(false, false, false, false, 0, true, false,
                                   true));
    CHECK(!zan::ShouldArmSyncTimer(false, false, false, false, 0, true, true,
                                   false));
  }
}

void TestStartupScanIoFailureSelfHealsBothOrderings() {
  // P2-A regression counterexample: single startup disk scan IO failure
  // (`scan_ok=false`) MUST emit notification + schedule backoff retry, and
  // self-heal to automatic sync regardless of whether local state loaded
  // before or after the failed scan (2/2 orderings).
  for (const bool load_before_scan_fail : {false, true}) {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore ctrl(w.MakePersistFn());
    std::vector<int64_t> scan_retry_delays;
    int drained_notifications = 0;
    ctrl.SetScanRetryCallback(
        [&](int64_t delay_ms) { scan_retry_delays.push_back(delay_ms); });
    ctrl.SetQueueDrainedCallback([&]() { ++drained_notifications; });

    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = true;
    init.migrated = true;
    init.account_email = "alice@example.com";
    init.primary_profile_slug = "default";
    (void)ctrl.HydrateFromGlobal(init, true);

    bool install_paused = false;
    bool local_state_loaded = false;
    zan::SyncScheduler sched;
    int64_t now = 100000;

    auto run_local_state_load = [&]() {
      local_state_loaded = true;
      const auto eff = ctrl.EffectiveSyncPrefs("Default");
      const bool block = ctrl.ShouldBlockUpload("Default", "alice@example.com");
      const auto res = zan::ResolveLocalProfileAccountOnLoad(
          true, eff.enabled, ctrl.hydrated(), ctrl.config(), block,
          "alice@example.com", "synced");
      install_paused = zan::ShouldPauseInstallSync(true, eff.enabled, block);
      if (res.action == zan::LocalProfileAccountAction::kActivate) {
        const auto act = zan::EvaluateOwnerVerifiedAction(
            res.resolved_state, sched.is_signed_in());
        install_paused = zan::ShouldPauseInstallSync(true, eff.enabled, block);
        if (act == zan::OwnerVerifiedSchedulerAction::kActivateAndArm) {
          sched.OnSessionActivated(now, /*schedule_startup_pull=*/true);
        }
      } else {
        sched.SignOut();
      }
    };

    const auto sid1 = ctrl.BeginProfileScan({"Default"});
    CHECK(sid1.has_value());
    if (load_before_scan_fail) {
      run_local_state_load();
      CHECK(install_paused && !sched.is_signed_in());
    }

    // Startup scan fails once (`scan_ok=false`): cancel with schedule_retry=true.
    const int notif_before = drained_notifications;
    ctrl.CancelProfileScan(*sid1, /*schedule_retry=*/true);
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);
    CHECK(scan_retry_delays.size() == 1 && scan_retry_delays[0] == 500);
    CHECK(drained_notifications == notif_before + 1);

    if (!load_before_scan_fail) {
      run_local_state_load();
      CHECK(install_paused && !sched.is_signed_in());
    }

    // Backoff timer fires after 500ms -> retry scan succeeds!
    now += scan_retry_delays.back();
    const auto sid2 = ctrl.BeginProfileScan({"Default"});
    CHECK(sid2.has_value());
    const int notif_before_ok = drained_notifications;
    const auto d2 = ctrl.CompleteProfileScan(
        *sid2, ctrl.effective_auth_generation(),
        {zan::ProfileScanObservation{"Default", "alice@example.com", false}});
    CHECK(d2.kind == zan::InstallDecisionKind::kAccept);
    w.DrainAllOk();
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);
    CHECK(drained_notifications > notif_before_ok);

    // Controller change notification wakes paused coordinator!
    const auto eff = ctrl.EffectiveSyncPrefs("Default");
    const bool block_after =
        ctrl.ShouldBlockUpload("Default", "alice@example.com");
    const auto plan = zan::EvaluateInstallControllerChange({
        .feature_active = eff.feature_enabled,
        .install_hydrated = ctrl.hydrated(),
        .install_enabled = ctrl.config().enabled,
        .install_explicitly_disabled = ctrl.config().explicitly_disabled,
        .effective_enabled = eff.enabled,
        .install_auth_gen = ctrl.config().auth_generation,
        .auth_gen_initialized = true,
        .last_observed_auth_gen = ctrl.config().auth_generation,
        .scheduler_signed_in = sched.is_signed_in(),
        .status_enabled = eff.enabled,
        .local_state_loaded = local_state_loaded,
        .install_paused = install_paused,
        .should_block_upload = block_after,
        .has_pending_writes = ctrl.has_pending_writes(),
        .needs_helper_verification = ctrl.needs_helper_verification(),
        .scan_state = ctrl.scan_state(),
        .install_account_email = ctrl.config().account_email,
    });
    CHECK(plan.action == zan::InstallChangeAction::kReconcileAndWake);
    CHECK(plan.should_refresh_local_state);
    install_paused = zan::ShouldPauseInstallSync(true, eff.enabled, block_after);
    CHECK(!install_paused);

    // Coordinator reloads local state -> activates session -> arms timer -> syncs!
    run_local_state_load();
    CHECK(!install_paused && sched.is_signed_in());
    CHECK(zan::ShouldArmSyncTimer(false, false, install_paused, false, 0,
                                  eff.feature_enabled, eff.enabled, true));
    CHECK(sched.NextDueMs(now).has_value());
  }

  // Also verify async scan commit persist failure AND PumpWriteQueue dequeue
  // rejection both schedule escalating backoff retries, and success resets backoff.
  {
    AsyncGlobalWriter w;
    zan::InstallSyncControllerCore ctrl(w.MakePersistFn());
    std::vector<int64_t> scan_retry_delays;
    ctrl.SetScanRetryCallback(
        [&](int64_t delay_ms) { scan_retry_delays.push_back(delay_ms); });
    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = true;
    init.account_email = "alice@example.com";
    (void)ctrl.HydrateFromGlobal(init, true);

    const auto sid1 = ctrl.BeginProfileScan({"Default"});
    CHECK(sid1.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid1, 0,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kDeferWritePending);
    w.CompleteNext(false, "disk_io_err");
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);
    CHECK(scan_retry_delays.size() == 1 && scan_retry_delays[0] == 500);

    // Queued CompleteProfileScan rejected on dequeue in PumpWriteQueue
    // (queued commit bumps auth_generation to 5 before scan dequeues)
    // MUST revert scan_state to kNotStarted and emit scan retry (1000ms).
    const auto sid_dq = ctrl.BeginProfileScan({"Default"});
    CHECK(sid_dq.has_value());
    ctrl.EnqueueConfigCommit([](zan::InstallSyncConfig& cfg) {
      cfg.device_id = "dev-busy";
      return true;
    });
    ctrl.EnqueueConfigCommit([](zan::InstallSyncConfig& cfg) {
      cfg.auth_generation = 5;
      return true;
    });
    CHECK(ctrl.write_in_flight());
    bool dq_ok = true;
    std::string dq_err;
    CHECK(ctrl.CompleteProfileScan(
                  *sid_dq, 0,
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false}},
                  [&](bool ok, std::string err) {
                    dq_ok = ok;
                    dq_err = std::move(err);
                  })
              .kind == zan::InstallDecisionKind::kDeferWritePending);
    w.DrainAllOk();
    CHECK(!dq_ok && dq_err == "stale_generation");
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kNotStarted);
    CHECK(scan_retry_delays.size() == 2 && scan_retry_delays[1] == 1000);

    const auto sid3 = ctrl.BeginProfileScan({"Default"});
    CHECK(sid3.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid3, ctrl.effective_auth_generation(),
                  {zan::ProfileScanObservation{"Default", "alice@example.com",
                                               false}})
              .kind == zan::InstallDecisionKind::kDeferWritePending);
    w.DrainAllOk();
    CHECK(ctrl.scan_state() == zan::ScanCompleteness::kComplete);

    // Backoff counter reset after success: a future scan cancel starts at 500ms.
    const auto sid4 = ctrl.BeginProfileScan({"Default"});
    CHECK(sid4.has_value());
    ctrl.CancelProfileScan(*sid4, /*schedule_retry=*/true);
    CHECK(scan_retry_delays.size() == 3 && scan_retry_delays[2] == 500);
  }
}

// 34. Cross-bucket `move-space` state machine: no-op gates, triple-bucket upload barrier
//     (including follow-up target C), `spaces` scope gate, async disable + cancel_flag +
//     zero concurrent same-space helpers, scan/verify gate, idempotent retry on in-flight
//     ABA/ABC timeout, exit code 3 -> bucket_mismatch, and no-index local space_owners cache.
void TestCrossBucketSpaceMoveStateMachineAndRaceReplay() {
  struct PendingMoveCall {
    uint64_t move_id = 0;
    uint64_t auth_gen = 0;
    std::string profile_slug;
    zan::SyncMoveSpaceArgs args;
    std::string account_email;
    std::shared_ptr<std::atomic<bool>> cancel_flag;
    zan::InstallSyncControllerCore::MoveSpaceDoneCallback done;
  };

  auto make_ready_ctrl = [](int64_t* now_ms_ptr,
                            std::deque<PendingMoveCall>* calls,
                            std::vector<int64_t>* retry_delays,
                            std::vector<std::pair<std::string, std::string>>* completed,
                            int* state_changes,
                            int* clears,
                            zan::InstallSyncControllerCore::PersistFn persist_fn = {}) {
    zan::InstallSyncControllerCore ctrl(std::move(persist_fn));
    ctrl.SetNowMsFn([now_ms_ptr]() { return *now_ms_ptr; });
    ctrl.SetMoveSpaceHelperFn(
        [calls](uint64_t move_id, uint64_t auth_gen, const std::string& slug,
                const zan::SyncMoveSpaceArgs& args, const std::string& email,
                std::shared_ptr<std::atomic<bool>> cancel_flag,
                zan::InstallSyncControllerCore::MoveSpaceDoneCallback done) {
          calls->push_back(PendingMoveCall{move_id, auth_gen, slug, args, email,
                                           std::move(cancel_flag), std::move(done)});
        });
    ctrl.SetMoveSpaceRetryCallback(
        [retry_delays](int64_t d) { retry_delays->push_back(d); });
    ctrl.SetMoveSpaceCompletedCallback(
        [completed](const std::string& f, const std::string& t) {
          completed->emplace_back(f, t);
        });
    ctrl.SetMoveSpaceStateChangedCallback([state_changes]() { ++(*state_changes); });
    ctrl.SetMoveSpaceClearedCallback([clears]() { ++(*clears); });

    zan::InstallSyncConfig init;
    init.feature_enabled = true;
    init.enabled = true;
    init.spaces = true;
    init.has_explicit_scopes = true;
    init.account_email = "alice@example.com";
    init.primary_profile_slug = "default";
    init.auth_generation = 3;
    init.bucket_bindings.push_back(
        {"Default", "primary", "", true, false, false, false});
    init.bucket_bindings.push_back(
        {"Profile 1", "p_1111222233334444", "", false, false, false, false});
    init.bucket_bindings.push_back(
        {"Profile 2", "p_5555666677778888", "", false, false, false, false});
    init.bucket_bindings.push_back(
        {"Profile 3", "p_9999aaaabbbbcccc", "bob@example.com", false, true, false, false});
    CHECK(ctrl.HydrateFromGlobal(init, true).reason == "hydrated");
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1", "Profile 2", "Profile 3"});
    CHECK(sid.has_value());
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 3,
                  {zan::ProfileScanObservation{"Default", "alice@example.com", false},
                   zan::ProfileScanObservation{"Profile 1", "alice@example.com", false},
                   zan::ProfileScanObservation{"Profile 2", "alice@example.com", false},
                   zan::ProfileScanObservation{"Profile 3", "bob@example.com", false}})
              .kind == zan::InstallDecisionKind::kAccept);
    return ctrl;
  };

  // (a) Precondition no-op gates: invalid space_id, same dir, unowned, foreign, sync off, spaces scope off.
  {
    int64_t now = 1000;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    CHECK(!ctrl.QueueSpaceMove("", "Default", "Profile 1", now));
    CHECK(!ctrl.QueueSpaceMove("../escape", "Default", "Profile 1", now));
    CHECK(!ctrl.QueueSpaceMove("sp1", "Default", "Default", now));
    CHECK(!ctrl.QueueSpaceMove("sp1", "Default", "Profile 99", now));  // unowned
    CHECK(!ctrl.QueueSpaceMove("sp1", "Default", "Profile 3", now));   // foreign paused
    CHECK(!ctrl.QueueSpaceMove("sp1", "Profile 3", "Default", now));   // foreign paused src
    CHECK(calls.empty());
    CHECK(!ctrl.ShouldBlockUpload("Default"));
    CHECK(!ctrl.ShouldBlockUpload("Profile 1"));

    // P1-2: `SetScope("spaces", false)` blocks new moves and cancels in-flight/backoff moves.
    CHECK(ctrl.QueueSpaceMove("sp_sc", "Default", "Profile 1", now));
    CHECK(calls.size() == 1 && !calls.front().cancel_flag->load());
    auto sc_call = std::move(calls.front());
    calls.pop_front();
    CHECK(ctrl.SetScope("spaces", false).kind == zan::InstallDecisionKind::kAccept);
    CHECK(sc_call.cancel_flag->load());
    CHECK(ctrl.pending_space_move_count() == 0);
    CHECK(!ctrl.QueueSpaceMove("sp_sc2", "Default", "Profile 1", now));
    sc_call.done(false, "move_space_cancelled", 0);
    CHECK(ctrl.active_space_move_helper_count() == 0);
    CHECK(ctrl.SetScope("spaces", true).kind == zan::InstallDecisionKind::kAccept);

    // Sync disabled -> no-op.
    CHECK(ctrl.SetSyncEnabled(false, 3).kind == zan::InstallDecisionKind::kAccept);
    CHECK(!ctrl.QueueSpaceMove("sp1", "Default", "Profile 1", now));
    CHECK(calls.empty());
  }

  // (b) P1-1 + P2-2: Normal src->dst, follow-up target C included in upload barrier &
  //     ResolveOrAssignBucketForProfile(C).allow_upload == false, and local space_owners
  //     cache populated even before any remote profile_index arrives.
  {
    int64_t now = 2000;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    // No remote ObserveProfileIndex has arrived yet!
    CHECK(ctrl.QueueSpaceMove("sp1", "Default", "Profile 1", now));
    CHECK(calls.size() == 1);
    CHECK(calls.front().profile_slug == "default");
    CHECK(calls.front().args.space_id == "sp1");
    CHECK(calls.front().args.from_bucket == "primary");
    CHECK(calls.front().args.to_bucket == "p_1111222233334444");
    CHECK(calls.front().account_email == "alice@example.com");
    CHECK(ctrl.ShouldBlockUpload("Default"));
    CHECK(ctrl.ShouldBlockUpload("Profile 1"));
    CHECK(!ctrl.ShouldBlockUpload("Profile 2"));

    // Queue follow-up B -> C while A -> B is in-flight: C MUST ALSO be blocked!
    CHECK(ctrl.QueueSpaceMove("sp1", "Profile 1", "Profile 2", now));
    CHECK(calls.size() == 1);
    CHECK(ctrl.ShouldBlockUpload("Default"));
    CHECK(ctrl.ShouldBlockUpload("Profile 1"));
    CHECK(ctrl.ShouldBlockUpload("Profile 2"));
    CHECK(!ctrl.ResolveOrAssignBucketForProfile("Profile 2", "p_unused0000000000").allow_upload);

    auto c1 = std::move(calls.front());
    calls.pop_front();
    c1.done(true, "", 500);
    // A is unblocked, B and C are blocked during B -> C.
    CHECK(!ctrl.ShouldBlockUpload("Default"));
    CHECK(ctrl.ShouldBlockUpload("Profile 1"));
    CHECK(ctrl.ShouldBlockUpload("Profile 2"));
    CHECK(calls.size() == 1);
    CHECK(calls.front().args.from_bucket == "p_1111222233334444");
    CHECK(calls.front().args.to_bucket == "p_5555666677778888");
    // Local authoritative space_owners cache already works without prior ObserveProfileIndex.
    CHECK(ctrl.CollectAuthoritativelyOwnedSpaces("Profile 1").count("sp1") == 1);
    CHECK(ctrl.ShouldHoldRemoteSpace("Default", "sp1"));
    CHECK(!ctrl.ShouldHoldRemoteSpace("Profile 1", "sp1"));

    auto c2 = std::move(calls.front());
    calls.pop_front();
    c2.done(true, "", 600);
    CHECK(ctrl.pending_space_move_count() == 0);
    CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
    CHECK(!ctrl.ShouldBlockUpload("Profile 2"));
    CHECK(ctrl.CollectAuthoritativelyOwnedSpaces("Profile 2").count("sp1") == 1);
    CHECK(ctrl.ShouldHoldRemoteSpace("Profile 1", "sp1"));
    CHECK(!ctrl.ShouldHoldRemoteSpace("Profile 2", "sp1"));
    CHECK(done_pairs.size() == 2);

    // Subsequent real remote profile_index is still accepted (not rejected as stale_profile_index).
    zan::InboxProfileIndexDoc real_idx;
    real_idx.schema_version = 1;
    real_idx.updated_at_ms = 100;
    real_idx.primary_profile_id = "p_prim_uuid";
    real_idx.profiles.push_back({"p_prim_uuid", "Default", 100, 0, 0});
    real_idx.profiles.push_back({"p_5555666677778888", "P2", 100, 0, 1});
    CHECK(ctrl.ObserveProfileIndex(real_idx, 3, "alice@example.com").kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.CollectAuthoritativelyOwnedSpaces("Profile 2").count("sp1") == 1);
  }

  // (c) P1-4: Once A->B has been dispatched and times out, ABA and ABC MUST NOT cancel
  //     or collapse to A->C; head hop A->B retries idempotently first, then follow-up runs.
  {
    int64_t now = 3000;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    // ABA with in-flight timeout:
    CHECK(ctrl.QueueSpaceMove("sp_aba", "Default", "Profile 1", now));
    CHECK(calls.size() == 1);
    CHECK(ctrl.QueueSpaceMove("sp_aba", "Profile 1", "Default", now));
    auto c1 = std::move(calls.front());
    calls.pop_front();
    c1.done(false, "move_space_timeout", 0);
    // Must still have pending A->B in backoff (NOT cancelled!).
    CHECK(ctrl.pending_space_move_count() == 1);
    CHECK(!ctrl.ShouldBlockUpload("Default"));
    CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
    now += 5000;
    CHECK(ctrl.PumpSpaceMoves(now));
    CHECK(calls.size() == 1);
    CHECK(calls.front().args.from_bucket == "primary");
    CHECK(calls.front().args.to_bucket == "p_1111222233334444");
    auto c2 = std::move(calls.front());
    calls.pop_front();
    c2.done(true, "", 700);
    // Only AFTER A->B returns ok does B->A dispatch!
    CHECK(calls.size() == 1);
    CHECK(calls.front().args.from_bucket == "p_1111222233334444");
    CHECK(calls.front().args.to_bucket == "primary");
    auto c3 = std::move(calls.front());
    calls.pop_front();
    c3.done(true, "", 800);
    CHECK(ctrl.pending_space_move_count() == 0);

    // ABC with in-flight timeout:
    CHECK(ctrl.QueueSpaceMove("sp_abc", "Default", "Profile 1", now));
    CHECK(ctrl.QueueSpaceMove("sp_abc", "Profile 1", "Profile 2", now));
    auto d1 = std::move(calls.front());
    calls.pop_front();
    d1.done(false, "move_space_timeout", 0);
    now += 5000;
    CHECK(ctrl.PumpSpaceMoves(now));
    CHECK(calls.size() == 1);
    // Must retry A->B first, NOT collapse to A->C!
    CHECK(calls.front().args.from_bucket == "primary");
    CHECK(calls.front().args.to_bucket == "p_1111222233334444");
    auto d2 = std::move(calls.front());
    calls.pop_front();
    d2.done(true, "", 900);
    CHECK(calls.size() == 1);
    CHECK(calls.front().args.from_bucket == "p_1111222233334444");
    CHECK(calls.front().args.to_bucket == "p_5555666677778888");
    auto d3 = std::move(calls.front());
    calls.pop_front();
    d3.done(true, "", 950);
    CHECK(ctrl.pending_space_move_count() == 0);
  }

  // (d) P1-3: Async disable via AsyncGlobalWriter immediately sets cancel_flag & blocks
  //     new QueueSpaceMove; disable -> re-enable while old helper is still unreturned NEVER
  //     launches a 2nd concurrent helper for the same space_id; pure-memory ABA cancels before dispatch.
  {
    int64_t now = 4000;
    AsyncGlobalWriter writer;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears,
                                writer.MakePersistFn());
    writer.DrainAllOk();

    CHECK(ctrl.QueueSpaceMove("sp_race", "Default", "Profile 1", now));
    CHECK(calls.size() == 1 && ctrl.active_space_move_helper_count() == 1);
    auto old_call = std::move(calls.front());
    calls.pop_front();

    // Start async SetSyncEnabled(false) (NOT yet persisted by AsyncGlobalWriter!).
    CHECK(ctrl.SetSyncEnabled(false, 3).kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(old_call.cancel_flag->load());
    CHECK(ctrl.pending_space_move_count() == 0);
    // While disable is in-flight, QueueSpaceMove MUST immediately reject!
    CHECK(!ctrl.QueueSpaceMove("sp_race", "Default", "Profile 1", now));
    writer.DrainAllOk();

    // Re-enable sync while old_call has STILL not returned!
    CHECK(ctrl.SetSyncEnabled(true, 3, {}, "alice@example.com").kind ==
          zan::InstallDecisionKind::kDeferWritePending);
    writer.DrainAllOk();
    // Queue new move for same space_id: must wait behind old_call (0 concurrent second helper!).
    CHECK(ctrl.QueueSpaceMove("sp_race", "Default", "Profile 2", now));
    CHECK(calls.empty());
    CHECK(ctrl.active_space_move_helper_count() == 1);
    // Pure in-memory queued (never dispatched) ABA cancels cleanly before old_call returns!
    CHECK(ctrl.QueueSpaceMove("sp_race", "Profile 2", "Default", now));
    CHECK(ctrl.pending_space_move_count() == 0);

    // Queue again and let old_call return -> stale result dropped, new move dispatches right away!
    CHECK(ctrl.QueueSpaceMove("sp_race", "Default", "Profile 2", now));
    CHECK(calls.empty());
    old_call.done(true, "", 1234);
    CHECK(done_pairs.empty());  // stale result discarded!
    CHECK(calls.size() == 1);
    CHECK(calls.front().args.to_bucket == "p_5555666677778888");
    auto new_call = std::move(calls.front());
    calls.pop_front();
    new_call.done(true, "", 1300);
    CHECK(done_pairs.size() == 1 && ctrl.active_space_move_helper_count() == 0);
  }

  // (e) P1-3 + R4 P1-1: Scan incomplete or needs_helper_verification() defers dispatch
  //     (0 premature helper spawns) and drops queued move if scan discovers foreign profile.
  {
    int64_t now = 4500;
    std::deque<PendingMoveCall> calls;
    zan::InstallSyncControllerCore ctrl;
    ctrl.SetNowMsFn([&now]() { return now; });
    ctrl.SetMoveSpaceHelperFn(
        [&calls](uint64_t mid, uint64_t gen, const std::string& slug,
                 const zan::SyncMoveSpaceArgs& args, const std::string& email,
                 std::shared_ptr<std::atomic<bool>> cf,
                 zan::InstallSyncControllerCore::MoveSpaceDoneCallback done) {
          calls.push_back(PendingMoveCall{mid, gen, slug, args, email, std::move(cf), std::move(done)});
        });
    zan::InstallSyncConfig init;
    init.feature_enabled = init.enabled = init.spaces = init.has_explicit_scopes = true;
    init.account_email = "alice@example.com";
    init.primary_profile_slug = "default";
    init.bucket_bindings.push_back({"Default", "primary", "", true, false, false, false});
    init.bucket_bindings.push_back({"Profile 1", "p_1111222233334444", "", false, false, false, false});
    CHECK(ctrl.HydrateFromGlobal(init, true).reason == "hydrated");
    // Scan not started -> queued without dispatching!
    CHECK(ctrl.QueueSpaceMove("sp_scan", "Default", "Profile 1", now));
    CHECK(calls.empty() && ctrl.pending_space_move_count() == 1);
    const auto sid = ctrl.BeginProfileScan({"Default", "Profile 1"});
    CHECK(sid.has_value());
    CHECK(calls.empty());
    // Scan discovers Profile 1 is foreign -> queued move is dropped on re-validation, 0 dispatch!
    CHECK(ctrl.CompleteProfileScan(
                  *sid, 0,
                  {zan::ProfileScanObservation{"Default", "alice@example.com", false},
                   zan::ProfileScanObservation{"Profile 1", "bob@example.com", false}})
              .kind == zan::InstallDecisionKind::kAccept);
    CHECK(calls.empty() && ctrl.pending_space_move_count() == 0);
  }

  // (f) P2-1 + bounded backoff: exit code 3 -> bucket_mismatch (permanent drop),
  //     transient network auth error retries, and backoff does not starve normal sync.
  {
    const zan::SyncStatusInfo bm = zan::ResolveMoveSpaceCommandResult(3, false, false);
    CHECK(bm.state == "error" && bm.message == "bucket_mismatch");

    int64_t now = 5000;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    CHECK(ctrl.QueueSpaceMove("sp_retry", "Default", "Profile 1", now));
    const std::vector<int64_t> expected_delays = {5000, 15000, 45000, 135000};
    for (size_t i = 0; i < 4; ++i) {
      CHECK(ctrl.ShouldBlockUpload("Default"));
      retries.clear();
      auto c = std::move(calls.front());
      calls.pop_front();
      c.done(false, i == 0 ? "move-space rejected: token refresh failed" : "move_space_timeout", 0);
      CHECK(!ctrl.ShouldBlockUpload("Default"));
      CHECK(!ctrl.ShouldBlockUpload("Profile 1"));
      CHECK(retries.size() == 1 && retries[0] == expected_delays[i]);
      retries.clear();
      CHECK(!ctrl.PumpSpaceMoves(now + expected_delays[i] - 1));
      CHECK(calls.empty() && retries.size() == 1 && retries[0] == 1);
      now += expected_delays[i];
      retries.clear();
      CHECK(ctrl.PumpSpaceMoves(now));
      CHECK(calls.size() == 1 && retries.empty());
    }
    retries.clear();
    auto clast = std::move(calls.front());
    calls.pop_front();
    clast.done(false, "move_space_timeout", 0);
    CHECK(ctrl.pending_space_move_count() == 0 && retries.empty());

    // Permanent errors drop immediately without scheduling retry.
    for (const char* perm_err : {"bucket_mismatch", "invalid_account_email"}) {
      retries.clear();
      CHECK(ctrl.QueueSpaceMove("sp_perm", "Default", "Profile 1", now));
      auto cp = std::move(calls.front());
      calls.pop_front();
      cp.done(false, perm_err, 0);
      CHECK(ctrl.pending_space_move_count() == 0 && retries.empty());
      CHECK(ctrl.last_space_move_error() == perm_err);
    }

    // P2-1: exit code 0 + truncated/invalid stdout JSON (`move_space_invalid_output`)
    // has unknown remote outcome -> must retry A->B idempotently and preserve follow-up B->C!
    const zan::SyncStatusInfo trunc_st =
        zan::ResolveMoveSpaceCommandResult(0, false, false, {}, "{\"moved\":true", true);
    CHECK(trunc_st.state == "error" && trunc_st.message == "move_space_invalid_output");
    retries.clear();
    CHECK(ctrl.QueueSpaceMove("sp_trunc", "Default", "Profile 1", now));
    CHECK(ctrl.QueueSpaceMove("sp_trunc", "Profile 1", "Profile 2", now));
    auto ct1 = std::move(calls.front());
    calls.pop_front();
    ct1.done(false, trunc_st.message, 0);
    CHECK(ctrl.pending_space_move_count() == 1 && retries.size() == 1 && retries[0] == 5000);
    now += 5000;
    CHECK(ctrl.PumpSpaceMoves(now));
    CHECK(calls.size() == 1 && calls.front().args.from_bucket == "primary" &&
          calls.front().args.to_bucket == "p_1111222233334444");
    auto ct2 = std::move(calls.front());
    calls.pop_front();
    ct2.done(true, "", 1400);
    CHECK(calls.size() == 1 && calls.front().args.from_bucket == "p_1111222233334444" &&
          calls.front().args.to_bucket == "p_5555666677778888");
    auto ct3 = std::move(calls.front());
    calls.pop_front();
    ct3.done(true, "", 1500);
    CHECK(ctrl.pending_space_move_count() == 0);
  }

  // (h) P1-1: Helper verification (`BeginHelperRefresh(true)`) defers dispatch WITHOUT
  //     dropping queued/in-flight/backoff moves, settles callbacks cleanly, and resumes on FinishHelperRefresh.
  {
    int64_t now = 5500;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    zan::HelperInstallStateSnapshot valid_snap;
    valid_snap.valid = true;
    valid_snap.auth_generation = 3;
    valid_snap.account_email = "alice@example.com";

    // Case 1: In-flight A->B with follow-up B->C completes while BeginHelperRefresh(true) is active.
    CHECK(ctrl.QueueSpaceMove("sp_v1", "Default", "Profile 1", now));
    CHECK(ctrl.QueueSpaceMove("sp_v1", "Profile 1", "Profile 2", now));
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    CHECK(ctrl.needs_helper_verification());
    auto v1 = std::move(calls.front());
    calls.pop_front();
    v1.done(true, "", 1600);
    // Settled (in_flight == 0, owner updated), B->C deferred until verification finishes!
    CHECK(ctrl.in_flight_space_move_count() == 0);
    CHECK(ctrl.pending_space_move_count() == 1);
    CHECK(calls.empty());
    CHECK(ctrl.CollectAuthoritativelyOwnedSpaces("Profile 1").count("sp_v1") == 1);
    (void)ctrl.FinishHelperRefresh(valid_snap);
    // Automatically wakes B->C!
    CHECK(calls.size() == 1 && calls.front().args.from_bucket == "p_1111222233334444" &&
          calls.front().args.to_bucket == "p_5555666677778888");
    auto v2 = std::move(calls.front());
    calls.pop_front();
    v2.done(true, "", 1700);
    CHECK(ctrl.pending_space_move_count() == 0);

    // Case 2: In-flight timeout during BeginHelperRefresh(true) settles in_flight=0 & schedules backoff,
    //         and due backoff retry hitting BeginHelperRefresh(true) must NOT clear queue, resuming on FinishHelperRefresh!
    CHECK(ctrl.QueueSpaceMove("sp_v2", "Default", "Profile 1", now));
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    auto vb1 = std::move(calls.front());
    calls.pop_front();
    vb1.done(false, "move_space_timeout", 0);
    CHECK(ctrl.in_flight_space_move_count() == 0 && ctrl.pending_space_move_count() == 1);
    now += 5000;
    CHECK(!ctrl.PumpSpaceMoves(now));
    CHECK(ctrl.pending_space_move_count() == 1 && calls.empty());
    (void)ctrl.FinishHelperRefresh(valid_snap);
    CHECK(calls.size() == 1 && calls.front().args.space_id == "sp_v2");
    auto vb2 = std::move(calls.front());
    calls.pop_front();
    vb2.done(true, "", 1800);
    CHECK(ctrl.pending_space_move_count() == 0);

    // Case 3: Cancel -> re-enable -> queue new move -> old helper returns during verification ->
    //         FinishHelperRefresh resumes the new move!
    CHECK(ctrl.QueueSpaceMove("sp_v3", "Default", "Profile 1", now));
    auto old_v3 = std::move(calls.front());
    calls.pop_front();
    CHECK(ctrl.SetSyncEnabled(false, 3).kind == zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.SetSyncEnabled(true, 3, {}, "alice@example.com").kind ==
          zan::InstallDecisionKind::kAccept);
    CHECK(ctrl.QueueSpaceMove("sp_v3", "Default", "Profile 2", now));
    CHECK(calls.empty() && ctrl.pending_space_move_count() == 1);
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    old_v3.done(true, "", 1850);
    CHECK(calls.empty() && ctrl.active_space_move_helper_count() == 0 &&
          ctrl.pending_space_move_count() == 1);
    (void)ctrl.FinishHelperRefresh(valid_snap);
    CHECK(calls.size() == 1 && calls.front().args.to_bucket == "p_5555666677778888");
    auto new_v3 = std::move(calls.front());
    calls.pop_front();
    new_v3.done(true, "", 1900);
    CHECK(ctrl.pending_space_move_count() == 0);
  }

  // (i) P1-2: Pending async enable (`enabled=0` or `spaces=0` in committed config)
  //     MUST NOT allow QueueSpaceMove until persistence commits!
  {
    int64_t now = 5800;
    AsyncGlobalWriter writer;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears,
                                writer.MakePersistFn());
    writer.DrainAllOk();

    // Disable sync and commit.
    CHECK(ctrl.SetSyncEnabled(false, 3).kind == zan::InstallDecisionKind::kDeferWritePending);
    writer.DrainAllOk();
    // Queue async enable (NOT yet committed by writer!).
    CHECK(ctrl.SetSyncEnabled(true, 3, {}, "alice@example.com").kind ==
          zan::InstallDecisionKind::kDeferWritePending);
    CHECK(!ctrl.QueueSpaceMove("sp_en", "Default", "Profile 1", now));
    CHECK(calls.empty());
    writer.DrainAllOk();

    // Disable spaces scope and commit, then queue async re-enable (NOT yet committed!).
    CHECK(ctrl.SetScope("spaces", false).kind == zan::InstallDecisionKind::kDeferWritePending);
    writer.DrainAllOk();
    CHECK(ctrl.SetScope("spaces", true).kind == zan::InstallDecisionKind::kDeferWritePending);
    CHECK(!ctrl.QueueSpaceMove("sp_sp", "Default", "Profile 1", now));
    CHECK(calls.empty());
    writer.DrainAllOk();
    // After commit, QueueSpaceMove succeeds!
    CHECK(ctrl.QueueSpaceMove("sp_sp", "Default", "Profile 1", now));
    CHECK(calls.size() == 1);
    auto c = std::move(calls.front());
    calls.pop_front();
    c.done(true, "", 2000);
  }

  // (j) R4 P1-1: During BeginHelperRefresh(true), A->B completes with queued B->C, then
  //     local C->A arrives -> merges to B->A (NOT rejected!), and FinishHelperRefresh dispatches B->A!
  {
    int64_t now = 6100;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    CHECK(ctrl.QueueSpaceMove("sp_merge", "Default", "Profile 1", now));
    CHECK(ctrl.QueueSpaceMove("sp_merge", "Profile 1", "Profile 2", now));
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    auto m1 = std::move(calls.front());
    calls.pop_front();
    m1.done(true, "", 2100);
    CHECK(calls.empty() && ctrl.pending_space_move_count() == 1);
    // Local C->A during helper verification merges queued B->C into B->A!
    CHECK(ctrl.QueueSpaceMove("sp_merge", "Profile 2", "Default", now));
    CHECK(calls.empty() && ctrl.pending_space_move_count() == 1);

    zan::HelperInstallStateSnapshot same_snap;
    same_snap.valid = true;
    same_snap.auth_generation = 3;
    same_snap.account_email = "alice@example.com";
    (void)ctrl.FinishHelperRefresh(same_snap);
    CHECK(calls.size() == 1 && calls.front().args.from_bucket == "p_1111222233334444" &&
          calls.front().args.to_bucket == "primary");
    auto m2 = std::move(calls.front());
    calls.pop_front();
    m2.done(true, "", 2200);
    CHECK(ctrl.CollectAuthoritativelyOwnedSpaces("Default").count("sp_merge") == 1);
    CHECK(ctrl.CollectAuthoritativelyOwnedSpaces("Profile 2").count("sp_merge") == 0);
  }

  // (k) R4 P1-2: FinishHelperRefresh receiving signed_out / foreign-account snapshot (same-gen
  //     and gen 3->4) while persist is pending IMMEDIATELY cancels & clears without deadlock.
  {
    int64_t now = 6500;
    AsyncGlobalWriter writer;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears,
                                writer.MakePersistFn());
    writer.DrainAllOk();

    // Same-gen signed_out snapshot while persist is pending -> immediate cancel + clear;
    // old callback arrives before persist fails -> re-verify original account -> 0 deadlock, 0 blocked!
    CHECK(ctrl.QueueSpaceMove("sp_inv1", "Default", "Profile 1", now));
    CHECK(calls.size() == 1);
    auto h1 = std::move(calls.front());
    calls.pop_front();
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    zan::HelperInstallStateSnapshot so_same;
    so_same.valid = true;
    so_same.signed_out = true;
    so_same.auth_generation = 3;
    (void)ctrl.FinishHelperRefresh(so_same);
    CHECK(h1.cancel_flag->load());
    CHECK(ctrl.pending_space_move_count() == 0 && ctrl.in_flight_space_move_count() == 0 &&
          ctrl.active_space_move_helper_count() == 1);
    // Old callback arrives before persist finishes; persist then fails; re-verify original account.
    CHECK(!ctrl.OnMoveSpaceFinished(h1.move_id, h1.auth_gen, false, "move_space_cancelled", 0, now));
    CHECK(ctrl.active_space_move_helper_count() == 0);
    writer.CompleteNext(false, "disk_full");
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    zan::HelperInstallStateSnapshot orig_snap;
    orig_snap.valid = true;
    orig_snap.auth_generation = 3;
    orig_snap.account_email = "alice@example.com";
    (void)ctrl.FinishHelperRefresh(orig_snap);
    writer.DrainAllOk();
    now += 400000;
    CHECK(!ctrl.PumpSpaceMoves(now));
    CHECK(!ctrl.ShouldBlockUpload("Default") && !ctrl.ShouldBlockUpload("Profile 1") &&
          !ctrl.ShouldBlockUpload("Profile 2"));

    // Gen 3->4 foreign-account snapshot while persist is pending -> immediate cancel + clear!
    CHECK(ctrl.QueueSpaceMove("sp_inv2", "Default", "Profile 1", now));
    CHECK(calls.size() == 1);
    auto h2 = std::move(calls.front());
    calls.pop_front();
    CHECK(ctrl.BeginHelperRefresh(/*force_rerun=*/true));
    zan::HelperInstallStateSnapshot foreign_next;
    foreign_next.valid = true;
    foreign_next.auth_generation = 4;
    foreign_next.account_email = "bob@example.com";
    (void)ctrl.FinishHelperRefresh(foreign_next);
    CHECK(h2.cancel_flag->load());
    CHECK(ctrl.pending_space_move_count() == 0 && ctrl.in_flight_space_move_count() == 0 &&
          ctrl.active_space_move_helper_count() == 1);
    h2.done(false, "move_space_cancelled", 0);
    CHECK(ctrl.active_space_move_helper_count() == 0);
    writer.DrainAllOk();
  }

  // (g) auth_generation barrier: SignOutBrowserWide, SetFeatureEnabled(false), MarkShuttingDown.
  {
    int64_t now = 6000;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    CHECK(ctrl.QueueSpaceMove("sp_auth", "Default", "Profile 1", now));
    auto stale_call = std::move(calls.front());
    calls.pop_front();
    (void)ctrl.SignOutBrowserWide();
    CHECK(stale_call.cancel_flag->load() && ctrl.pending_space_move_count() == 0 && clears >= 1);
    CHECK(!ctrl.OnMoveSpaceFinished(stale_call.move_id, stale_call.auth_gen, true, "", 999, now));
    CHECK(done_pairs.empty() && retries.empty());
  }
  {
    int64_t now = 7000;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    CHECK(ctrl.QueueSpaceMove("sp_off", "Default", "Profile 1", now));
    auto stale_call = std::move(calls.front());
    calls.pop_front();
    CHECK(ctrl.SetFeatureEnabled(false).kind == zan::InstallDecisionKind::kAccept);
    CHECK(stale_call.cancel_flag->load() && ctrl.pending_space_move_count() == 0);
    CHECK(!ctrl.OnMoveSpaceFinished(stale_call.move_id, stale_call.auth_gen, true, "", 1000, now));
    CHECK(done_pairs.empty());
  }
  {
    int64_t now = 8000;
    std::deque<PendingMoveCall> calls;
    std::vector<int64_t> retries;
    std::vector<std::pair<std::string, std::string>> done_pairs;
    int changes = 0, clears = 0;
    auto ctrl = make_ready_ctrl(&now, &calls, &retries, &done_pairs, &changes, &clears);

    CHECK(ctrl.QueueSpaceMove("sp_sd", "Default", "Profile 1", now));
    auto stale_call = std::move(calls.front());
    calls.pop_front();
    ctrl.MarkShuttingDown();
    CHECK(stale_call.cancel_flag->load() && ctrl.pending_space_move_count() == 0);
    CHECK(!ctrl.OnMoveSpaceFinished(stale_call.move_id, stale_call.auth_gen, true, "", 1100, now));
    CHECK(done_pairs.empty());
  }
}

}  // namespace

int main() {
  TestSingleWriterFifoQueueAndFailureIsolation();
  TestCompleteScanBeforeBucketingDefaultArrivesLate();
  TestGenerationGateBeforeEverything();
  TestForeignAccountForcedPauseAndCancelZeroUpload();
  TestBrowserWideSignOutAndRemoteDeleteUnlink();
  TestHighWaterGenerationNoRollbackAndLockedSignOutTarget();
  TestQueuedGen9SurvivesFirstBindingFailure();
  TestScanGateForExistingBindingsAndStrictBeginInvariant();
  TestPersistBeforeDeliverCoalescingAndAdoptHelperBindings();
  TestProjectedStateDedupFailureRollbackAndInFlightAuthBlock();
  TestDequeueTimeEvaluationAndNonStickyConfirm();
  TestScanWriteFailureRevertsScanStateAndBlocksBucketing();
  TestRealSyncSchedulerZeroSpinAndOrthogonalInstallPauseRecovery();
  TestAtomicScanHelperFailureHighWaterGateAndSingleFlightScan();
  TestHighWaterFailureRecoveryWhenScanAlreadyComplete();
  TestQueueDrainBroadcastOnTrailingFailureAndScanIdValidation();
  TestSingleFlightRefreshCoalescingAndSingleSourceNotify();
  TestOrthogonalRefreshVerificationEpochModel();
  TestReadFailBeforeWriteSuccessAndSyncPersistRetryDedup();
  TestForcedBurstCoalescingZeroSpuriousRetryTimer();
  TestLegacySyncPrefsOneTimeMigrationAndInboxCap();
  TestInstallPrefsMutatorsAndCrossProfileProjection();
  TestSingleSignOutIdempotentGenerationBothTimings();
  TestExplicitlyDisabledSurvivesActiveHelperSnapshotAndSkipsMigration();
  TestVersionedSetSyncEnabledRejectsAfterSignOutAndSyncFailConsistency();
  TestLoginEmailBindingAndAccountMismatchRejection();
  TestLateSignOutDoesNotWipeNewerLoginB();
  TestMonotonicAuthGenerationLoginCommitAndMigrationMatrix();
  TestStaleLoginCommitRejectedAfterSameGenSignOut();
  TestSecondaryProfileAccountInheritanceAndForeignBlock();
  TestTransientInstallDeferralRecoveryAndZeroSpinGuard();
  TestCoordinatorPolicyDecisionsAndGateState();
  TestStartupScanIoFailureSelfHealsBothOrderings();
  TestCrossBucketSpaceMoveStateMachineAndRaceReplay();
  if (g_failures != 0) {
    std::cerr << g_failures << " test(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "zan_sync_install_controller_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
