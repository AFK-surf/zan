// Strict C++20 unit tests for cross-bucket Space move:
// Ownership-aware `other_prof_space_ids` acceptance, `CollectAuthoritativelyOwnedSpaces`,
// `move-space` helper argv/exit-code mapping, and async half-completed replay.

#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"
#include "chrome/browser/ui/zan/zan_sync_install_policy.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"
#include "zan_sync_async_race_harness_test.h"

namespace {

int g_failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    ++g_failures;
    std::cerr << "FAIL: " << msg << "\n";
  }
}

using zan::InboxProfileEntry;
using zan::InboxProfileIndexDoc;
using zan::InboxSpaceOwnerEntry;
using zan::InstallSyncConfig;
using zan::ProfileBucketBinding;
using zan::SyncHelperCommandInput;
using zan::test_support::SyncAsyncRaceHarness;

void TestShouldAcceptIncomingSpaceAcrossProfiles() {
  using zan::ShouldAcceptIncomingSpaceAcrossProfiles;
  // 1. Live in another profile ALWAYS blocks (zero duplicates).
  Expect(!ShouldAcceptIncomingSpaceAcrossProfiles(true, std::nullopt, false, false, 500, 200),
         "live in other profile blocks even with authoritative owner");
  Expect(!ShouldAcceptIncomingSpaceAcrossProfiles(true, 100, true, true, 500, 200),
         "live in other profile blocks tombstone too");

  // 2. Not in other profile at all -> allowed.
  Expect(ShouldAcceptIncomingSpaceAcrossProfiles(false, std::nullopt, false, false, 100, std::nullopt),
         "no conflict in other profile allows unowned live");

  // 3. Tombstone in other profile, NOT live in this profile:
  //    - Unowned -> blocked (fail-closed cross-profile conflict protection).
  Expect(!ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, false, false, 250, std::nullopt),
         "other profile tombstone blocks unowned incoming space");
  //    - Owner ts <= 0 -> blocked.
  Expect(!ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, false, false, 250, 0),
         "zero owner_ts fails closed");
  //    - Incoming tombstone -> blocked (no need to mirror another profile's tombstone).
  Expect(!ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, false, true, 250, 200),
         "incoming tombstone rejected when not live in this profile");
  //    - Stale incoming ts < owner_ts or < other_tomb_ts -> blocked.
  Expect(!ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, false, false, 199, 200),
         "stale incoming ts < owner_ts rejected");
  Expect(!ShouldAcceptIncomingSpaceAcrossProfiles(false, 250, false, false, 220, 200),
         "stale incoming ts < other_prof_tomb_ts rejected");
  //    - Authoritative owner & incoming_ts >= max(owner_ts, other_tomb_ts) -> ACCEPTED!
  Expect(ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, false, false, 200, 200),
         "exact Step 1/3 timestamp match accepted with authoritative owner");
  Expect(ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, false, false, 300, 200),
         "newer live space accepted with authoritative owner");

  // 4. Already live in this profile -> updates AND subsequent deletion tombstones allowed
  //    even while old source profile tombstone remains for 30 days.
  Expect(ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, true, true, 300, 200),
         "subsequent deletion in target profile allowed despite old source tombstone");
  Expect(ShouldAcceptIncomingSpaceAcrossProfiles(false, 200, true, false, 250, std::nullopt),
         "subsequent update in target profile allowed");
}

void TestCollectAuthoritativelyOwnedSpacesAndMoveHelperArgv() {
  InstallSyncConfig cfg;
  cfg.feature_enabled = true;
  cfg.enabled = true;
  cfg.account_email = "alice@example.com";
  cfg.primary_profile_slug = "Default";
  cfg.bucket_bindings = {
      ProfileBucketBinding{"Default", "primary", {}, true, false, false, false},
      ProfileBucketBinding{"Profile 1", "p_work", {}, false, false, false, false},
      ProfileBucketBinding{"Profile 2", "p_paused", {}, false, true, false, false},
  };
  InboxProfileIndexDoc idx;
  idx.primary_profile_id = "p_main";
  idx.updated_at_ms = 500;
  idx.profiles = {
      InboxProfileEntry{"p_main", "Main", 100, 0, 0},
      InboxProfileEntry{"p_work", "Work", 100, 0, 1},
      InboxProfileEntry{"p_paused", "Paused", 100, 0, 2},
      InboxProfileEntry{"p_dead", "Dead", 100, 200, 3},
  };
  idx.space_owners = {
      InboxSpaceOwnerEntry{"sp-main", "p_main", 200, 0},
      InboxSpaceOwnerEntry{"sp-moved", "p_work", 300, 0},
      InboxSpaceOwnerEntry{"sp-tomb", "p_work", 300, 350},
      InboxSpaceOwnerEntry{"sp-paused", "p_paused", 300, 0},
      InboxSpaceOwnerEntry{"sp-dead", "p_dead", 300, 0},
  };
  const auto p_main_owned = zan::CollectAuthoritativelyOwnedSpacesForProfile(cfg, "Default", idx);
  const auto p_work_owned = zan::CollectAuthoritativelyOwnedSpacesForProfile(cfg, "Profile 1", idx);
  const auto p_paused_owned = zan::CollectAuthoritativelyOwnedSpacesForProfile(cfg, "Profile 2", idx);
  Expect(p_main_owned.size() == 1 && p_main_owned.at("sp-main") == 200,
         "Default owns only sp-main (200)");
  Expect(p_work_owned.size() == 1 && p_work_owned.at("sp-moved") == 300,
         "Profile 1 owns only live sp-moved (300), excludes tombstoned sp-tomb");
  Expect(p_paused_owned.empty(),
         "paused foreign profile collects 0 authoritatively owned spaces");

  // Helper argv + result mapper for `move-space`.
  Expect(zan::IsAllowedSyncSubcommand("move-space"), "move-space allowed");
  Expect(zan::TimeoutSecondsForSyncCommand("move-space") == 60, "move-space timeout is 60s");
  SyncHelperCommandInput in;
  in.subcommand = "move-space";
  in.user_data_dir = "/tmp/udd";
  in.profile_slug = "default";
  in.expected_email = "alice@example.com";
  in.install_args.install_dir = "/tmp/udd";
  in.move_space_id = "sp-moved";
  in.move_from_bucket = "primary";
  in.move_to_bucket = "p_work";
  const auto argv = zan::BuildSyncHelperArgv(in);
  auto has_pair = [&](std::string_view k, std::string_view v) {
    for (size_t i = 0; i + 1 < argv.size(); ++i) {
      if (argv[i] == k && argv[i + 1] == v) return true;
    }
    return false;
  };
  Expect(!argv.empty() && argv[0] == "move-space" &&
             has_pair("--space-id", "sp-moved") &&
             has_pair("--from-bucket", "primary") &&
             has_pair("--to-bucket", "p_work") &&
             has_pair("--expected-email", "alice@example.com"),
         "BuildSyncHelperArgv emits exact move-space flags");
  // Owner pointing to a profile MISSING from index.profiles must be held (aligned with TargetProfileUnavailable).
  InboxProfileIndexDoc missing_owner_idx = idx;
  missing_owner_idx.space_owners = {InboxSpaceOwnerEntry{"sp-orphan", "p_missing", 500, 0}};
  InstallSyncConfig cfg_orphan = cfg;
  cfg_orphan.bucket_bindings.push_back(ProfileBucketBinding{"Profile 2", "p_missing", {}, false, false, false, false});
  Expect(zan::ShouldHoldRemoteSpaceForOwnerIsolation(cfg_orphan, "Profile 2", missing_owner_idx, "sp-orphan"),
         "owner missing from index.profiles is held (TargetProfileUnavailable)");
  Expect(zan::CollectAuthoritativelyOwnedSpacesForProfile(cfg_orphan, "Profile 2", missing_owner_idx).empty(),
         "owner missing from index.profiles cannot be collected as authoritative");

  // SyncMoveSpaceArgs forwarding into SyncHelperCommandInput -> BuildSyncHelperArgv.
  zan::SyncMoveSpaceArgs move_args{"sp-move", "primary", "p_work"};
  SyncHelperCommandInput fwd_in;
  fwd_in.subcommand = "move-space";
  fwd_in.user_data_dir = "/tmp/udd";
  fwd_in.profile_slug = "default";
  fwd_in.expected_email = "alice@example.com";
  fwd_in.install_args.install_dir = "/tmp/udd";
  fwd_in.move_space_id = move_args.space_id;
  fwd_in.move_from_bucket = move_args.from_bucket;
  fwd_in.move_to_bucket = move_args.to_bucket;
  const auto fwd_argv = zan::BuildSyncHelperArgv(fwd_in);
  Expect(std::find(fwd_argv.begin(), fwd_argv.end(), "--space-id") != fwd_argv.end() &&
             std::find(fwd_argv.begin(), fwd_argv.end(), "sp-move") != fwd_argv.end() &&
             std::find(fwd_argv.begin(), fwd_argv.end(), "--from-bucket") != fwd_argv.end() &&
             std::find(fwd_argv.begin(), fwd_argv.end(), "--to-bucket") != fwd_argv.end() &&
             std::find(fwd_argv.begin(), fwd_argv.end(), "p_work") != fwd_argv.end(),
         "SyncMoveSpaceArgs forwards space_id/from_bucket/to_bucket to argv");

  Expect(zan::ResolveMoveSpaceCommandResult(0, false, false, {}, R"({"moved":true})").state == "ok", "exit 0 -> ok");
  Expect(zan::ResolveMoveSpaceCommandResult(1, false, false).message == "move_space_failed", "exit 1 -> failed");
  Expect(zan::ResolveMoveSpaceCommandResult(0, true, false).message == "move_space_timeout", "timeout -> timeout");
  Expect(zan::ResolveMoveSpaceCommandResult(0, false, true).message == "move_space_cancelled", "cancel -> cancelled");
}

void TestAsyncProvisionAndCrossBucketMoveReplay() {
  SyncAsyncRaceHarness h;
  h.EnableLocalProfileProvisioning();
  InstallSyncConfig init;
  init.migrated = true;
  init.feature_enabled = true;
  init.enabled = true;
  init.has_explicit_scopes = true;
  init.tabs = init.history = init.spaces = init.bookmarks = true;
  init.account_email = "alice@example.com";
  init.last_synced_email = "alice@example.com";
  init.primary_profile_slug = "default";
  init.auth_generation = 1;
  init.bucket_bindings = {ProfileBucketBinding{"Default", "primary", {}, true, false, false, false}};
  h.SeedDiskAndHydrate(init, {{"default", "p_main"}}, {{"default", ""}});
  h.CompleteInitialScan({"Default"}, {{"Default", "alice@example.com", false}});

  // Remote index announces p_work and sp-move owned by p_work at ts=400.
  InboxProfileIndexDoc idx;
  idx.primary_profile_id = "p_main";
  idx.updated_at_ms = 400;
  idx.profiles = {
      InboxProfileEntry{"p_main", "Main", 100, 0, 0},
      InboxProfileEntry{"p_work", "Work", 200, 0, 1},
  };
  idx.space_owners = {InboxSpaceOwnerEntry{"sp-move", "p_work", 400, 0}};
  h.ctrl().ObserveProfileIndex(idx, 1, "alice@example.com");

  // Before Profile 1 finishes async provisioning & binding:
  // - Default holds live sp-move, allows Step 3 tombstone, collects empty owned map for sp-move.
  Expect(h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp-move", false),
         "Default holds live sp-move");
  Expect(!h.ctrl().ShouldFilterRemoteSpacePatchEntry("Default", "sp-move", true),
         "Default allows Step 3 tombstone for sp-move");
  Expect(!h.ctrl().CollectAuthoritativelyOwnedSpaces("Default").contains("sp-move"),
         "Default does not own sp-move");
  Expect(h.ctrl().CollectAuthoritativelyOwnedSpaces("Profile 1").empty(),
         "unbound Profile 1 does not own sp-move yet");

  // Complete async profile provisioning + persist bind.
  Expect(h.FinishNextProfileProvision(true, "Profile 1").has_value(), "async provision Profile 1");
  h.DrainAllOk();
  const auto owned = h.ctrl().CollectAuthoritativelyOwnedSpaces("Profile 1");
  Expect(owned.size() == 1 && owned.at("sp-move") == 400,
         "bound Profile 1 collects authoritative sp-move=400");

  // Stale older observed_index (ts=300 where sp-move was still in p_main) cannot downgrade
  // in-memory monotonic observed_profile_index_ (ts=400).
  InboxProfileIndexDoc stale_idx = idx;
  stale_idx.updated_at_ms = 300;
  stale_idx.space_owners = {InboxSpaceOwnerEntry{"sp-move", "p_main", 300, 0}};
  const auto owned_stale = h.ctrl().CollectAuthoritativelyOwnedSpaces("Profile 1", &stale_idx);
  Expect(owned_stale.size() == 1 && owned_stale.at("sp-move") == 400,
         "stale observed_index cannot roll back CollectAuthoritativelyOwnedSpaces");
}

void TestMoveSpaceOutcomeAndLoginHint() {
  const zan::SyncStatusInfo ok_st = zan::ResolveMoveSpaceCommandResult(
      0, false, false, {},
      R"({"moved":true,"owner_updated_at_ms":1700000123456,"resumed_step3":true,"steps_written":1})");
  Expect(ok_st.state == "ok", "move-space ok state");
  Expect(ok_st.move_owner_updated_at_ms == 1700000123456LL, "move-space parses owner_updated_at_ms");
  Expect(ok_st.move_resumed_step3, "move-space parses resumed_step3");

  // String values matching key names must never confuse strict JSON parsing.
  const zan::SyncStatusInfo trick1 = zan::ResolveMoveSpaceCommandResult(
      0, false, false, {},
      R"({"moved":true,"space_id":"owner_updated_at_ms","owner_updated_at_ms":42,"resumed_step3":false})");
  Expect(trick1.state == "ok" && trick1.move_owner_updated_at_ms == 42 && !trick1.move_resumed_step3,
         "space_id == owner_updated_at_ms parsed accurately");

  const zan::SyncStatusInfo trick2 = zan::ResolveMoveSpaceCommandResult(
      0, false, false, {},
      R"({"moved":true,"space_id":"resumed_step3","owner_updated_at_ms":99,"resumed_step3":true})");
  Expect(trick2.state == "ok" && trick2.move_owner_updated_at_ms == 99 && trick2.move_resumed_step3,
         "space_id == resumed_step3 parsed accurately");

  // Truncated, malformed, trailing-garbage, moved=false, or truncated-flag outputs MUST fail closed.
  for (std::string_view bad_json : {
           std::string_view(""),
           std::string_view(R"({"moved":true,"owner_updated_at_ms":42)"),
           std::string_view(R"({"moved":true,"owner_updated_at_ms":42} trailing)"),
           std::string_view(R"({"moved":false,"owner_updated_at_ms":42})"),
       }) {
    const zan::SyncStatusInfo bad = zan::ResolveMoveSpaceCommandResult(0, false, false, {}, bad_json);
    Expect(bad.state == "error" && bad.message == "move_space_invalid_output" &&
               bad.move_owner_updated_at_ms == 0 && !bad.move_resumed_step3,
           "invalid move-space stdout fails closed");
  }
  const zan::SyncStatusInfo trunc = zan::ResolveMoveSpaceCommandResult(
      0, false, false, {}, R"({"moved":true,"owner_updated_at_ms":42})", /*stdout_truncated=*/true);
  Expect(trunc.state == "error" && trunc.message == "move_space_invalid_output" &&
             trunc.move_owner_updated_at_ms == 0,
         "truncated move-space stdout fails closed");

  const zan::SyncStatusInfo err_st = zan::ResolveMoveSpaceCommandResult(
      1, false, false, {}, R"({"moved":true,"owner_updated_at_ms":999,"resumed_step3":true})");
  Expect(err_st.state == "error", "move-space error state");
  Expect(err_st.move_owner_updated_at_ms == 0, "move-space error clears owner_updated_at_ms");
  Expect(!err_st.move_resumed_step3, "move-space error clears resumed_step3");

  SyncHelperCommandInput login_in;
  login_in.subcommand = "login";
  login_in.user_data_dir = "/tmp/ud";
  login_in.profile_slug = "default";
  login_in.install_args.install_dir = "/tmp/ud";
  login_in.install_args.login_hint = "lin@example.com";
  const auto login_argv = BuildSyncHelperArgv(login_in);
  bool found_hint = false;
  for (size_t i = 0; i + 1 < login_argv.size(); ++i) {
    if (login_argv[i] == "--login-hint" && login_argv[i + 1] == "lin@example.com") found_hint = true;
  }
  Expect(found_hint, "login argv emits --login-hint for valid email");

  login_in.install_args.login_hint = "not-an-email";
  for (const auto& a : BuildSyncHelperArgv(login_in)) {
    Expect(a != "--login-hint", "invalid login_hint rejected");
  }
  login_in.subcommand = "sync";
  login_in.install_args.login_hint = "lin@example.com";
  for (const auto& a : BuildSyncHelperArgv(login_in)) {
    Expect(a != "--login-hint", "non-login subcommand omits --login-hint");
  }
}

}  // namespace

int main() {
  TestShouldAcceptIncomingSpaceAcrossProfiles();
  TestCollectAuthoritativelyOwnedSpacesAndMoveHelperArgv();
  TestAsyncProvisionAndCrossBucketMoveReplay();
  TestMoveSpaceOutcomeAndLoginHint();
  if (g_failures != 0) {
    std::cerr << "zan_sync_cross_bucket_move_test: " << g_failures << " FAILURE(S)\n";
    return 1;
  }
  std::cout << "zan_sync_cross_bucket_move_test: ALL PASSED\n";
  return 0;
}
