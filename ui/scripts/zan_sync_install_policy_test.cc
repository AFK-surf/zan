#include "chrome/browser/ui/zan/zan_sync_install_policy.h"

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

bool HasArg(const std::vector<std::string>& argv, std::string_view flag) {
  return std::find(argv.begin(), argv.end(), flag) != argv.end();
}

bool HasArgPair(const std::vector<std::string>& argv,
                std::string_view flag,
                std::string_view value) {
  for (size_t i = 0; i + 1 < argv.size(); ++i) {
    if (argv[i] == flag && argv[i + 1] == value) return true;
  }
  return false;
}

zan::SyncHelperCommandInput MakeCmdInput(std::string_view subcommand,
                                         std::string_view udd,
                                         std::string_view profile_slug,
                                         std::string_view install_dir,
                                         std::string_view bucket_id,
                                         std::string_view scopes = "") {
  zan::SyncHelperCommandInput in;
  in.subcommand = subcommand;
  in.user_data_dir = udd;
  in.profile_slug = profile_slug;
  in.scopes_csv = scopes;
  in.install_args.install_dir = std::string(install_dir);
  in.install_args.bucket_id = std::string(bucket_id);
  return in;
}

// 1. CLI contract: empty install_args keeps v0.6.9 argv untouched; non-empty
//    install_args passes `--install-dir` and passes `--bucket` ONLY for `sync`.
void TestCliContractAndReservedBucketRejection() {
  for (std::string_view sub :
       {"sync", "login", "logout", "status", "delete-remote"}) {
    const auto argv = zan::BuildSyncHelperArgv(
        MakeCmdInput(sub, "/data/zan-udd", "default", "", "", "tabs,spaces"));
    CHECK(!argv.empty());
    CHECK(HasArgPair(argv, "--data-dir", "/data/zan-udd"));
    CHECK(HasArgPair(argv, "--profile", "default"));
    CHECK(!HasArg(argv, "--install-dir"));
    CHECK(!HasArg(argv, "--bucket"));
    CHECK(!HasArg(argv, "--confirm"));
  }

  const auto argv_sync = zan::BuildSyncHelperArgv(MakeCmdInput(
      "sync", "/data/zan-udd", "profile-1", "/data/zan-udd", "primary", "tabs"));
  CHECK(HasArgPair(argv_sync, "--install-dir", "/data/zan-udd"));
  CHECK(HasArgPair(argv_sync, "--bucket", "primary"));
  CHECK(!HasArg(argv_sync, "--confirm"));

  const auto argv_sec_sync = zan::BuildSyncHelperArgv(MakeCmdInput(
      "sync", "/data/zan-udd", "profile-2", "/data/zan-udd",
      "p_0123456789abcdef", "tabs"));
  CHECK(HasArgPair(argv_sec_sync, "--install-dir", "/data/zan-udd"));
  CHECK(HasArgPair(argv_sec_sync, "--bucket", "p_0123456789abcdef"));

  for (std::string_view sub : {"login", "logout", "status", "delete-remote"}) {
    const auto argv_non_sync = zan::BuildSyncHelperArgv(MakeCmdInput(
        sub, "/data/zan-udd", "default", "/data/zan-udd", "primary"));
    CHECK(HasArgPair(argv_non_sync, "--install-dir", "/data/zan-udd"));
    CHECK(!HasArg(argv_non_sync, "--bucket"));
    CHECK(!HasArg(argv_non_sync, "--confirm"));
  }

  // Reserved `"default"` bucket is never emitted on `--bucket`.
  const auto argv_reserved = zan::BuildSyncHelperArgv(MakeCmdInput(
      "sync", "/data/zan-udd", "default", "/data/zan-udd", "default"));
  CHECK(!HasArg(argv_reserved, "--bucket"));
}

// 2. Real `v1/devices/<dev>/<rel>` legacy root recognition (`install.pion:731-738`),
//    unique non-Default legacy root retains `primary`, stale helper is ignored
//    by `ResolvePrimaryProfileSlug`, and `default` NEVER gets a secondary bucket.
void TestLegacyRootPathsPrimaryResolutionAndDefaultNeverSecondary() {
  // Real Drive paths from `install.pion:731-738`.
  CHECK(zan::IsLegacyRootDevicePath("v1/devices/d/tabs.json"));
  CHECK(zan::IsLegacyRootDevicePath("v1/devices/dev-1/spaces.json"));
  CHECK(!zan::IsLegacyRootDevicePath("v1/devices/d/meta.json"));
  CHECK(!zan::IsLegacyRootDevicePath("v1/devices/d/index.json"));
  CHECK(!zan::IsLegacyRootDevicePath("v1/devices/d/profiles/p_1234/tabs.json"));
  CHECK(!zan::IsLegacyRootDevicePath("devices/d/tabs.json"));
  CHECK(!zan::IsLegacyRootDevicePath("v1/devices//tabs.json"));
  CHECK(!zan::IsLegacyRootDevicePath("v1/devices/d/"));
  CHECK(!zan::IsLegacyRootDevicePath("other/file.json"));

  // Unique non-Default legacy root (`profile-1`) keeps `primary`.
  zan::InstallSyncConfig cfg;
  cfg.feature_enabled = cfg.enabled = true;
  zan::HelperInstallStateSnapshot no_helper;
  zan::LegacyRootScanResult scan;
  scan.scanned = true;
  scan.legacy_root_slugs = {"profile-1"};
  cfg.primary_profile_slug =
      zan::ResolvePrimaryProfileSlug(cfg, no_helper, scan);
  CHECK(cfg.primary_profile_slug == "profile-1");

  const auto b1 =
      zan::ResolveOrAssignSyncBucket(cfg, "Profile 1", "p_1122334455667788");
  CHECK(b1.has_value() && b1->is_primary && b1->bucket_id == "primary");
  CHECK(zan::FindBucketIdForLocalProfile(cfg, "Profile 1") == "primary");

  // `Default` MUST NEVER be assigned a secondary bucket (`install.pion:814-815`).
  CHECK(!zan::ResolveOrAssignSyncBucket(cfg, "Default", "p_aabbccddeeff0011")
             .has_value());
  CHECK(!zan::FindBucketIdForLocalProfile(cfg, "Default").has_value());
  CHECK(zan::ShouldBlockUploadForProfile(cfg, "Default"));

  // A non-default secondary (`Profile 2`) binds normally with CSPRNG ID.
  CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Profile 2", "p_aabbccddeeff0011")
            .has_value());
  CHECK(zan::FindBucketIdForLocalProfile(cfg, "Profile 2") ==
        "p_aabbccddeeff0011");

  // Fresh helper `primary_root_slug` takes priority over scan.
  zan::InstallSyncConfig helper_cfg;
  helper_cfg.auth_generation = 5;
  zan::HelperInstallStateSnapshot fresh_helper;
  fresh_helper.valid = true;
  fresh_helper.auth_generation = 5;
  fresh_helper.primary_root_slug = "profile-3";
  CHECK(zan::ResolvePrimaryProfileSlug(helper_cfg, fresh_helper, scan) ==
        "profile-3");

  // Stale helper (`gen 4 < cfg gen 5`) is ignored by `ResolvePrimaryProfileSlug`.
  zan::HelperInstallStateSnapshot stale_helper;
  stale_helper.valid = true;
  stale_helper.auth_generation = 4;
  stale_helper.primary_root_slug = "profile-2";
  zan::LegacyRootScanResult scan_def;
  scan_def.scanned = true;
  scan_def.legacy_root_slugs = {"default"};
  CHECK(zan::ResolvePrimaryProfileSlug(helper_cfg, stale_helper, scan_def) ==
        "default");
}

// 3. Separate `legacy_root_conflict_paused` vs `foreign_account_paused`:
//    helper's empty `paused_foreign_dirs` MUST NOT unpause a competing legacy root.
void TestDualPauseFieldsSeparated() {
  zan::InstallSyncConfig cfg;
  cfg.migrated = cfg.feature_enabled = cfg.enabled = true;
  cfg.primary_profile_slug = "profile-1";
  CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Profile 1").has_value());
  CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Profile 2", "p_2222333344445555")
            .has_value());
  cfg.bucket_bindings[1].legacy_root_conflict_paused = true;
  CHECK(zan::ShouldBlockUploadForProfile(cfg, "Profile 2"));

  // Helper snapshot arrives with empty `paused_foreign_dirs`: MUST NOT clear
  // `legacy_root_conflict_paused`!
  zan::HelperInstallStateSnapshot helper;
  helper.valid = true;
  helper.account_email = "alice@example.com";
  helper.device_id = "dev-p1";
  helper.auth_generation = 2;
  helper.paused_foreign_dirs = {};
  (void)zan::ApplyHelperInstallState(cfg, helper);
  const auto* b2 = zan::FindProfileBucketBinding(cfg, "Profile 2");
  CHECK(b2 != nullptr && b2->legacy_root_conflict_paused);
  CHECK(!b2->foreign_account_paused);
  CHECK(zan::ShouldBlockUploadForProfile(cfg, "Profile 2"));
}

// 4. Strict monotonic `auth_generation` in `ApplyHelperInstallState`:
//    `gen9` rejects `gen7` in full; `gen8` sign-out rejects stale `gen7` recovery;
//    newer `gen9` login after `gen8` sign-out succeeds cleanly.
void TestStrictMonotonicAuthGeneration() {
  zan::InstallSyncConfig cfg;
  cfg.migrated = cfg.feature_enabled = cfg.enabled = true;
  CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Default").has_value());
  CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Profile 1", "p_0123456789abcdef")
            .has_value());

  // Advance to gen 9 via helper SSOT (pausing `profile-1`).
  zan::HelperInstallStateSnapshot gen9;
  gen9.valid = true;
  gen9.account_email = "ssot9@example.com";
  gen9.device_id = "dev-9";
  gen9.auth_generation = 9;
  gen9.paused_foreign_dirs = {"profile-1"};
  CHECK(zan::ApplyHelperInstallState(cfg, gen9));
  CHECK(cfg.auth_generation == 9);
  CHECK(cfg.account_email == "ssot9@example.com");
  CHECK(cfg.device_id == "dev-9");
  CHECK(!zan::ShouldBlockUploadForProfile(cfg, "Default"));
  CHECK(zan::ShouldBlockUploadForProfile(cfg, "Profile 1"));

  // Stale gen 7 snapshot MUST be rejected in full.
  zan::HelperInstallStateSnapshot stale7;
  stale7.valid = true;
  stale7.account_email = "old7@example.com";
  stale7.device_id = "dev-7";
  stale7.auth_generation = 7;
  stale7.signed_out = true;
  stale7.paused_foreign_dirs = {};
  CHECK(!zan::ApplyHelperInstallState(cfg, stale7));
  CHECK(cfg.auth_generation == 9);
  CHECK(cfg.account_email == "ssot9@example.com");
  CHECK(cfg.device_id == "dev-9");
  CHECK(!cfg.explicitly_disabled);
  CHECK(zan::ShouldBlockUploadForProfile(cfg, "Profile 1"));

  // Sign-out at gen 8 (from gen 7) MUST reject stale gen 7 recovery.
  zan::InstallSyncConfig so_cfg;
  so_cfg.migrated = so_cfg.feature_enabled = so_cfg.enabled = true;
  so_cfg.account_email = "alice@example.com";
  so_cfg.auth_generation = 7;
  CHECK(zan::ResolveOrAssignSyncBucket(so_cfg, "Default").has_value());
  const auto plan = zan::ApplyBrowserWideAccountSignOut(so_cfg);
  CHECK(plan.new_auth_generation == 8);
  CHECK(so_cfg.auth_generation == 8);
  CHECK(so_cfg.explicitly_disabled);
  CHECK(!so_cfg.enabled);
  CHECK(so_cfg.account_email.empty());

  zan::HelperInstallStateSnapshot stale_login7;
  stale_login7.valid = true;
  stale_login7.signed_out = false;
  stale_login7.account_email = "alice@example.com";
  stale_login7.device_id = "dev-7";
  stale_login7.auth_generation = 7;
  CHECK(!zan::ApplyHelperInstallState(so_cfg, stale_login7));
  CHECK(so_cfg.auth_generation == 8);
  CHECK(so_cfg.explicitly_disabled);
  CHECK(!so_cfg.enabled);
  CHECK(so_cfg.account_email.empty());

  // Newer gen 9 login after gen 8 sign-out clears `explicitly_disabled`.
  zan::HelperInstallStateSnapshot login9;
  login9.valid = true;
  login9.signed_out = false;
  login9.account_email = "bob@example.com";
  login9.device_id = "dev-9";
  login9.auth_generation = 9;
  CHECK(zan::ApplyHelperInstallState(so_cfg, login9));
  CHECK(so_cfg.auth_generation == 9);
  CHECK(so_cfg.account_email == "bob@example.com");
  CHECK(!so_cfg.explicitly_disabled);
}

// 5. Explicit all-5-scopes-OFF choice (`has_explicit_scopes == true`) is
//    preserved; brand-new users (`has_explicit_scopes == false`) receive the 4
//    default scopes; fail-closed secondary ID validation & remote unlink.
void TestExplicitAllOffScopesAndValidation() {
  zan::InstallSyncConfig cfg_off;
  cfg_off.feature_enabled = cfg_off.enabled = true;
  cfg_off.has_explicit_scopes = true;
  zan::ApplyDefaultScopesIfUnset(cfg_off);
  CHECK(!cfg_off.tabs && !cfg_off.history && !cfg_off.spaces &&
        !cfg_off.bookmarks && !cfg_off.extensions);
  CHECK(zan::ScopesCsvFromEffectiveMask(
            zan::PackEffectiveSyncScopesMask(cfg_off))
            .empty());

  zan::InstallSyncConfig cfg_new;
  cfg_new.feature_enabled = cfg_new.enabled = true;
  zan::ApplyDefaultScopesIfUnset(cfg_new);
  CHECK(cfg_new.has_explicit_scopes);
  CHECK(cfg_new.tabs && cfg_new.history && cfg_new.spaces &&
        cfg_new.bookmarks && !cfg_new.extensions);
  CHECK(zan::ScopesCsvFromEffectiveMask(
            zan::PackEffectiveSyncScopesMask(cfg_new)) ==
        "tabs,history,spaces,bookmarks");

  CHECK(zan::ResolveOrAssignSyncBucket(cfg_new, "Default").has_value());
  CHECK(!zan::ResolveOrAssignSyncBucket(cfg_new, "Profile 1", "").has_value());
  CHECK(!zan::ResolveOrAssignSyncBucket(cfg_new, "Profile 1", "primary")
             .has_value());
  CHECK(!zan::ResolveOrAssignSyncBucket(cfg_new, "Profile 1", "default")
             .has_value());
  CHECK(zan::ResolveOrAssignSyncBucket(cfg_new, "Profile 1",
                                       "p_1111222233334444")
            .has_value());
  CHECK(!zan::ResolveOrAssignSyncBucket(cfg_new, "Profile 2",
                                        "p_1111222233334444")
             .has_value());
  CHECK(zan::ValidateSecondaryBucketId("con").empty());
  CHECK(zan::UnlinkRemoteDeletedProfile(cfg_new, "primary"));
  CHECK(zan::ShouldBlockUploadForProfile(cfg_new, "Default"));
}

void TestLoopbackKeyringPathResolution() {
  // 1. Legacy single-profile mode (install_dir empty): ALWAYS per-profile file.
  {
    zan::SyncInstallArgs single{};
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "login", "default", single, /*install_exists=*/true,
              /*primary_exists=*/true, /*profile_exists=*/true) ==
          "loopback-keyring-default.json");
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "sync", "profile-1", single, /*install_exists=*/true,
              /*primary_exists=*/true, /*profile_exists=*/false) ==
          "loopback-keyring-profile-1.json");
  }

  // 2. Multi-profile mode (install_dir non-empty): shared install keyring.
  {
    zan::SyncInstallArgs mp{"/tmp/udd", "p_1111222233334444", "default", ""};
    // login always uses install keyring even when legacy keyring exists.
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "login", "default", mp, /*install_exists=*/false,
              /*primary_exists=*/true, /*profile_exists=*/true) ==
          "loopback-keyring-install.json");
    // sync uses install keyring if it exists.
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "sync", "profile-1", mp, /*install_exists=*/true,
              /*primary_exists=*/true, /*profile_exists=*/true) ==
          "loopback-keyring-install.json");
    // legacy migration fallback: reuse primary profile keyring for both Default
    // and Profile 1 when install keyring does not exist yet.
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "sync", "profile-1", mp, /*install_exists=*/false,
              /*primary_exists=*/true, /*profile_exists=*/false) ==
          "loopback-keyring-default.json");
    // Fallback to own profile keyring when neither install nor primary exists.
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "sync", "profile-1", mp, /*install_exists=*/false,
              /*primary_exists=*/false, /*profile_exists=*/true) ==
          "loopback-keyring-profile-1.json");
    // None exist -> default to install keyring.
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "sync", "profile-1", mp, /*install_exists=*/false,
              /*primary_exists=*/false, /*profile_exists=*/false) ==
          "loopback-keyring-install.json");
    // Invalid primary_profile_slug (path traversal) is ignored safely.
    zan::SyncInstallArgs bad_primary{"/tmp/udd", "p_1111222233334444",
                                     "../evil", ""};
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "sync", "profile-1", bad_primary, /*install_exists=*/false,
              /*primary_exists=*/true, /*profile_exists=*/false) ==
          "loopback-keyring-install.json");
    // Empty primary_profile_slug must NOT default to "default" via
    // ValidateSyncProfileId("").
    zan::SyncInstallArgs empty_primary{"/tmp/udd", "p_1111222233334444", "", ""};
    CHECK(zan::ResolveLoopbackKeyringFileName(
              "sync", "profile-1", empty_primary, /*install_exists=*/false,
              /*primary_exists=*/true, /*profile_exists=*/false) ==
          "loopback-keyring-install.json");
  }
}

void TestStagedSwitchArgvParsersAndProfileProjection() {
  // 1. BuildSyncHelperArgv for login --stage-switch and all 5 new subcommands.
  {
    auto in = MakeCmdInput("login", "/data/udd", "default", "/data/udd", "");
    in.no_browser = true;
    in.stage_switch = true;
    const auto argv = zan::BuildSyncHelperArgv(in);
    CHECK(HasArg(argv, "--no-browser"));
    CHECK(HasArg(argv, "--stage-switch"));
    CHECK(HasArgPair(argv, "--install-dir", "/data/udd"));

    // Without install_dir (or outside login), --stage-switch fails closed.
    in.install_args.install_dir.clear();
    CHECK(zan::BuildSyncHelperArgv(in).empty());
    auto non_login = MakeCmdInput("sync", "/data/udd", "default", "/data/udd", "");
    non_login.stage_switch = true;
    CHECK(zan::BuildSyncHelperArgv(non_login).empty());
  }
  {
    auto in = MakeCmdInput("probe-account", "/data/udd", "default", "/data/udd", "");
    const auto argv = zan::BuildSyncHelperArgv(in);
    CHECK(!argv.empty() && argv[0] == "probe-account");
    CHECK(HasArgPair(argv, "--install-dir", "/data/udd"));
    CHECK(HasArgPair(argv, "--data-dir", "/data/udd"));
  }
  {
    auto in = MakeCmdInput("cancel-account-switch", "/data/udd", "default", "/data/udd", "");
    const auto argv = zan::BuildSyncHelperArgv(in);
    CHECK(!argv.empty() && argv[0] == "cancel-account-switch");
    CHECK(HasArgPair(argv, "--install-dir", "/data/udd"));
  }
  {
    auto in = MakeCmdInput("confirm-account-switch", "/data/udd", "profile-1", "/data/udd", "");
    in.confirm = true;
    in.from_email = "alice@example.com";
    in.expected_email = "bob@example.com";
    const auto argv = zan::BuildSyncHelperArgv(in);
    CHECK(HasArg(argv, "--confirm"));
    CHECK(HasArgPair(argv, "--profile", "profile-1"));
    CHECK(HasArgPair(argv, "--from-email", "alice@example.com"));
    CHECK(HasArgPair(argv, "--expected-email", "bob@example.com"));
  }
  {
    auto in = MakeCmdInput("probe-profile", "/data/udd", "profile-1", "/data/udd", "");
    in.profile_name = "Work Profile";
    const auto argv = zan::BuildSyncHelperArgv(in);
    CHECK(HasArgPair(argv, "--profile", "profile-1"));
    CHECK(HasArg(argv, "--profile-name=Work Profile"));
    for (const char* tricky : {"- Work -", "/dev stuff", "-x --profile default"}) {
      in.profile_name = tricky;
      const auto argv_tricky = zan::BuildSyncHelperArgv(in);
      CHECK(HasArg(argv_tricky, std::string("--profile-name=") + tricky));
    }
    in.profile_name = "Bad\nName";
    CHECK(zan::BuildSyncHelperArgv(in).empty());
    in.profile_name = "   ";
    CHECK(zan::BuildSyncHelperArgv(in).empty());
  }
  {
    auto in = MakeCmdInput("confirm-profile-combine", "/data/udd", "profile-1", "/data/udd", "");
    in.confirm = true;
    in.expected_email = "bob@example.com";
    const auto argv = zan::BuildSyncHelperArgv(in);
    CHECK(HasArg(argv, "--confirm"));
    CHECK(HasArgPair(argv, "--profile", "profile-1"));
    CHECK(HasArgPair(argv, "--expected-email", "bob@example.com"));
  }

  // 2. Strict JSON parsers.
  {
    const auto ok = zan::ParseStagedSwitchLoginJson(
        R"({"state":"synced","stagedSwitch":{"fromEmail":"alice@example.com","toEmail":"bob@example.com","expectedGeneration":7}})");
    CHECK(ok.has_value() && ok->from_email == "alice@example.com" &&
          ok->to_email == "bob@example.com" && ok->expected_generation == 7);
    CHECK(!zan::ParseStagedSwitchLoginJson(R"({"state":"synced","stagedSwitch":null})").has_value());
    CHECK(!zan::ParseStagedSwitchLoginJson(R"({"state":"synced"})").has_value());
    CHECK(!zan::ParseStagedSwitchLoginJson(
               R"({"stagedSwitch":{"fromEmail":"a@example.com","toEmail":"a@example.com","expectedGeneration":1}})")
               .has_value());
    CHECK(!zan::ParseStagedSwitchLoginJson(
               R"({"stagedSwitch":{"fromEmail":"a@example.com","toEmail":"b@example.com","expectedGeneration":-1}})")
               .has_value());
    CHECK(!zan::ParseStagedSwitchLoginJson(
               R"({"access_token":"x","stagedSwitch":{"fromEmail":"a@example.com","toEmail":"b@example.com","expectedGeneration":1}})")
               .has_value());
  }
  {
    const auto ok = zan::ParseProbeAccountJson(
        R"({"probe":"has_data","fromEmail":"alice@example.com","toEmail":"bob@example.com","deviceCount":3,"expectedGeneration":7})");
    CHECK(ok.has_value() && ok->probe == "has_data" && ok->device_count == 3 &&
          ok->expected_generation == 7);
    const auto empty = zan::ParseProbeAccountJson(
        R"({"probe":"empty","fromEmail":"alice@example.com","toEmail":"bob@example.com","deviceCount":0,"expectedGeneration":7})");
    CHECK(empty.has_value() && empty->probe == "empty" && empty->device_count == 0);
    CHECK(!zan::ParseProbeAccountJson(
               R"({"probe":"checking","fromEmail":"a@example.com","toEmail":"b@example.com","deviceCount":0,"expectedGeneration":1})")
               .has_value());
    CHECK(!zan::ParseProbeAccountJson(
               R"({"probe":"has_data","fromEmail":"a@example.com","toEmail":"b@example.com","deviceCount":-1,"expectedGeneration":1})")
               .has_value());
    CHECK(!zan::ParseProbeAccountJson(
               R"({"probe":"has_data","fromEmail":"a@example.com","toEmail":"A@EXAMPLE.COM","deviceCount":1,"expectedGeneration":1})")
               .has_value());
    CHECK(!zan::ParseProbeAccountJson(
               R"({"refresh_token":"x","probe":"empty","fromEmail":"a@example.com","toEmail":"b@example.com","deviceCount":0,"expectedGeneration":1})")
               .has_value());
  }
  {
    const auto ok = zan::ParseProbeProfileJson(
        R"({"probe":"has_data","email":"bob@example.com","profileId":"profile-1","hasMatchingProfile":true,"deviceCount":2})");
    CHECK(ok.has_value() && ok->probe == "has_data" && ok->email == "bob@example.com" &&
          ok->profile_id == "profile-1" && ok->has_matching_profile && ok->device_count == 2);
    CHECK(!zan::ParseProbeProfileJson(
               R"({"probe":"empty","email":"bob@example.com","profileId":"","hasMatchingProfile":false,"deviceCount":0})")
               .has_value());
    CHECK(!zan::ParseProbeProfileJson(
               R"({"probe":"empty","email":"bob@example.com","profileId":"../bad","hasMatchingProfile":false,"deviceCount":0})")
               .has_value());
    CHECK(!zan::ParseProbeProfileJson(
               R"({"id_token":"x","probe":"empty","email":"bob@example.com","profileId":"profile-1","hasMatchingProfile":false,"deviceCount":0})")
               .has_value());
  }
  {
    CHECK(zan::ParseCancelAccountSwitchJson(R"({"cancelled":true})"));
    CHECK(!zan::ParseCancelAccountSwitchJson(R"({"cancelled":false})"));
    CHECK(!zan::ParseCancelAccountSwitchJson(R"({})"));
    CHECK(!zan::ParseCancelAccountSwitchJson(R"({"cancelled":true,"access_token":"x"})"));
  }

  // 2b. ResolveStagedLoginCommandResult preserves healthy account A on failure/timeout.
  {
    zan::SyncStatusInfo healthy_a;
    healthy_a.state = "synced";
    healthy_a.account_email = "alice@example.com";
    healthy_a.message = "";
    const auto r_to = zan::ResolveStagedLoginCommandResult(
        0, true, false, false, healthy_a, "", false);
    CHECK(r_to.state == "synced" && r_to.account_email == "alice@example.com" &&
          r_to.message.empty() && !r_to.staged_switch_active &&
          r_to.staged_switch_error == "sync_command_timeout");
    const auto r_nz = zan::ResolveStagedLoginCommandResult(
        1, false, false, false, healthy_a, "", false);
    CHECK(r_nz.state == "synced" && r_nz.account_email == "alice@example.com" &&
          r_nz.message.empty() && !r_nz.staged_switch_active &&
          r_nz.staged_switch_error == "sync_command_failed");
    const auto r_ca = zan::ResolveStagedLoginCommandResult(
        0, false, true, false, healthy_a, "", false);
    CHECK(r_ca.state == "synced" && r_ca.staged_switch_error == "sync_command_cancelled");
    const auto r_ab = zan::ResolveStagedLoginCommandResult(
        0, false, false, true, healthy_a, "", false);
    CHECK(r_ab.state == "synced" && r_ab.staged_switch_error == "sync_command_aborted");
    const auto r_tr = zan::ResolveStagedLoginCommandResult(
        0, false, false, false, healthy_a, "{}", true);
    CHECK(r_tr.state == "synced" && r_tr.staged_switch_error == "sync_output_truncated");
    const auto r_sw = zan::ResolveStagedLoginCommandResult(
        0, false, false, false, healthy_a,
        R"({"stagedSwitch":{"fromEmail":"alice@example.com","toEmail":"bob@example.com","expectedGeneration":4}})",
        false);
    CHECK(r_sw.state == "synced" && r_sw.staged_switch_active &&
          r_sw.staged_switch_error.empty() &&
          r_sw.staged_from_email == "alice@example.com" &&
          r_sw.staged_to_email == "bob@example.com" &&
          r_sw.staged_expected_generation == 4);
    const auto r_same = zan::ResolveStagedLoginCommandResult(
        0, false, false, false, healthy_a, R"({"state":"synced"})", false);
    CHECK(r_same.state == "synced" && !r_same.staged_switch_active &&
          r_same.staged_switch_error.empty());
    const auto r_bad_json = zan::ResolveStagedLoginCommandResult(
        0, false, false, false, healthy_a, "not-json", false);
    CHECK(r_bad_json.state == "synced" && !r_bad_json.staged_switch_active &&
          r_bad_json.staged_switch_error == "staged_switch_invalid_output");
    const auto r_bad_sw = zan::ResolveStagedLoginCommandResult(
        0, false, false, false, healthy_a,
        R"({"stagedSwitch":{"fromEmail":"alice@example.com","toEmail":"alice@example.com","expectedGeneration":4}})",
        false);
    CHECK(r_bad_sw.state == "synced" && !r_bad_sw.staged_switch_active &&
          r_bad_sw.staged_switch_error == "staged_switch_invalid_output");
    // `reconcile` argv & strict JSON parser
    auto rec_in = MakeCmdInput("reconcile", "/data/udd", "default", "/data/udd", "");
    CHECK(!zan::BuildSyncHelperArgv(rec_in).empty());
    rec_in.install_args.install_dir.clear();
    CHECK(zan::BuildSyncHelperArgv(rec_in).empty());
    CHECK(zan::ParseReconcileJson(R"({"reconciled":true})"));
    CHECK(!zan::ParseReconcileJson(R"({"reconciled":false})"));
    CHECK(!zan::ParseReconcileJson(R"({})"));
    {
      const auto r1 = zan::ParseReconcileOutputJson(
          R"({"reconciled":true,"committed":true,"confirmProfile":"default","accountEmail":"bob@example.com"})");
      CHECK(r1.has_value() && r1->committed && r1->confirm_profile == "default" &&
            r1->account_email == "bob@example.com");
      const auto r2 = zan::ParseReconcileOutputJson(R"({"reconciled":true,"committed":false})");
      CHECK(r2.has_value() && !r2->committed && r2->confirm_profile.empty() && r2->account_email.empty());
      CHECK(!zan::ParseReconcileOutputJson(R"({"reconciled":true,"committed":true,"confirmProfile":"default"})").has_value());
      CHECK(!zan::ParseReconcileOutputJson(R"({"reconciled":true,"committed":true,"confirmProfile":"../bad","accountEmail":"bob@example.com"})").has_value());
      // Dedicated reconcile fields in SyncStatusInfo (never borrow staged_switch_active/device_id/account_email).
      const auto rec_ok = zan::ResolveReconcileCommandResult(
          0, false, false,
          R"({"reconciled":true,"committed":true,"confirmProfile":"default","accountEmail":"bob@example.com"})",
          false);
      CHECK(rec_ok.state == "ok" && rec_ok.reconcile_committed &&
            rec_ok.reconcile_confirm_profile == "default" &&
            rec_ok.reconcile_account_email == "bob@example.com" &&
            !rec_ok.staged_switch_active && rec_ok.device_id.empty() &&
            rec_ok.account_email.empty());
      const auto rec_noop = zan::ResolveReconcileCommandResult(
          0, false, false, R"({"reconciled":true,"committed":false})", false);
      CHECK(rec_noop.state == "ok" && !rec_noop.reconcile_committed &&
            rec_noop.reconcile_confirm_profile.empty() &&
            rec_noop.reconcile_account_email.empty());
      const auto rec_to = zan::ResolveReconcileCommandResult(0, true, false, "", false);
      CHECK(rec_to.state == "error" && rec_to.message == "sync_command_timeout");
      const auto rec_ca = zan::ResolveReconcileCommandResult(0, false, true, "", false);
      CHECK(rec_ca.state == "error" && rec_ca.message == "sync_command_cancelled");
      const auto rec_tr = zan::ResolveReconcileCommandResult(0, false, false, "{}", true);
      CHECK(rec_tr.state == "error" && rec_tr.message == "sync_output_truncated");
      const auto rec_bad = zan::ResolveReconcileCommandResult(0, false, false, "bad", false);
      CHECK(rec_bad.state == "error" && rec_bad.message == "reconcile_invalid_output");
    }
  }

  // 2c. ResolveConfirmSwitchCommandResult strict exit/status adjudication.
  {
    zan::SyncStatusInfo stale_paused;
    stale_paused.state = "paused_reauth";
    stale_paused.account_email = "bob@example.com";
    // Non-zero exit with stale paused_reauth MUST return error (never ok/paused_reauth).
    const auto r_nz = zan::ResolveConfirmSwitchCommandResult(
        1, false, false, stale_paused, "bob@example.com");
    CHECK(r_nz.state == "error" && r_nz.message == "sync_command_failed");
    // Timeout MUST return error even if disk status looks synced.
    zan::SyncStatusInfo ok_disk;
    ok_disk.state = "synced";
    ok_disk.account_email = "bob@example.com";
    const auto r_to = zan::ResolveConfirmSwitchCommandResult(
        0, true, false, ok_disk, "bob@example.com");
    CHECK(r_to.state == "error" && r_to.message == "sync_command_timeout");
    // Cancelled MUST return error.
    const auto r_ca = zan::ResolveConfirmSwitchCommandResult(
        0, false, true, ok_disk, "bob@example.com");
    CHECK(r_ca.state == "error" && r_ca.message == "sync_command_cancelled");
    // Exit 0 with paused_reauth disk status MUST return error.
    const auto r_pr = zan::ResolveConfirmSwitchCommandResult(
        0, false, false, stale_paused, "bob@example.com");
    CHECK(r_pr.state == "error" && r_pr.message == "confirm_status_mismatch");
    // Exit 0 with wrong account email MUST return error.
    const auto r_em = zan::ResolveConfirmSwitchCommandResult(
        0, false, false, ok_disk, "alice@example.com");
    CHECK(r_em.state == "error" && r_em.message == "confirm_status_mismatch");
    // Exit 0 with valid synced status & matching email (case-insensitive) -> ok!
    const auto r_ok = zan::ResolveConfirmSwitchCommandResult(
        0, false, false, ok_disk, "BOB@EXAMPLE.COM");
    CHECK(r_ok.state == "ok" && r_ok.account_email == "bob@example.com");
  }

  // 3. ProjectSyncProfileItemState (all 6 states).
  {
    zan::InstallSyncConfig cfg;
    CHECK(zan::ProjectSyncProfileItemState(cfg, "Default", true, false, false).state == "local_only");
    cfg.feature_enabled = cfg.enabled = true;
    cfg.account_email = "bob@example.com";
    cfg.primary_profile_slug = "default";
    CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Default").has_value());
    CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Profile 1", "p_1111222233334444").has_value());
    CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Profile 2", "p_5555666677778888").has_value());
    CHECK(zan::ResolveOrAssignSyncBucket(cfg, "Profile 3", "p_9999aaaabbbbcccc").has_value());

    CHECK(zan::ProjectSyncProfileItemState(cfg, "Default", true, false, false).state == "synced");
    CHECK(zan::ProjectSyncProfileItemState(cfg, "Default", true, true, false).state == "syncing");
    CHECK(zan::ProjectSyncProfileItemState(cfg, "Default", false, false, false).state == "syncs_when_opened");

    cfg.bucket_bindings[1].foreign_account_paused = true;
    cfg.bucket_bindings[1].foreign_account_email = "alice@example.com";
    const auto p1 = zan::ProjectSyncProfileItemState(cfg, "Profile 1", true, false, false);
    CHECK(p1.state == "paused_mismatch" && p1.paused_email == "alice@example.com");

    const auto p_mem = zan::ProjectSyncProfileItemState(cfg, "Profile 4", false, false, true, "carol@example.com");
    CHECK(p_mem.state == "paused_mismatch" && p_mem.paused_email == "carol@example.com");

    CHECK(zan::UnlinkRemoteDeletedProfile(cfg, "p_5555666677778888"));
    CHECK(zan::ProjectSyncProfileItemState(cfg, "Profile 2", true, false, false).state == "deleted_remotely");

    cfg.bucket_bindings[3].legacy_root_conflict_paused = true;
    CHECK(zan::ProjectSyncProfileItemState(cfg, "Profile 3", true, false, false).state == "local_only");

    // Unbound Default profile when primary_profile_slug is non-default must stay local_only
    // (aligned with ShouldBlockUploadForProfile).
    zan::InstallSyncConfig non_default_primary;
    non_default_primary.feature_enabled = non_default_primary.enabled = true;
    non_default_primary.account_email = "bob@example.com";
    non_default_primary.primary_profile_slug = "profile-1";
    CHECK(zan::ProjectSyncProfileItemState(non_default_primary, "Default", true, false, false).state == "local_only");
    CHECK(zan::ProjectSyncProfileItemState(non_default_primary, "Default", false, false, false).state == "local_only");
    CHECK(zan::ProjectSyncProfileItemState(non_default_primary, "Default", true, true, false).state == "local_only");
  }
  // 4. ResolvePendingSwitchViewAction preserves same-gen staged account switch even when signed_out=true.
  {
    zan::HelperInstallStateSnapshot snap;
    snap.valid = true;
    snap.signed_out = true;
    snap.auth_generation = 4;
    snap.has_staged_switch = true;
    snap.staged_from_email = "alice@example.com";
    snap.staged_to_email = "bob@example.com";
    snap.staged_expected_generation = 4;
    CHECK(zan::ResolvePendingSwitchViewAction(true, false, 4, "", snap, "", "", "", 0) ==
          zan::PendingSwitchViewAction::kShowAccount);
    CHECK(zan::ResolvePendingSwitchViewAction(
              true, false, 4, "", snap, "account", "alice@example.com", "bob@example.com", 4) ==
          zan::PendingSwitchViewAction::kKeep);
    // Stale staged generation under signed_out=true must clear.
    snap.staged_expected_generation = 3;
    CHECK(zan::ResolvePendingSwitchViewAction(
              true, false, 4, "", snap, "account", "alice@example.com", "bob@example.com", 3) ==
          zan::PendingSwitchViewAction::kClear);
    // pending_auth always clears view until reconcile completes.
    snap.staged_expected_generation = 4;
    snap.has_pending_auth = true;
    CHECK(zan::ResolvePendingSwitchViewAction(
              true, false, 4, "", snap, "account", "alice@example.com", "bob@example.com", 4) ==
          zan::PendingSwitchViewAction::kClear);
  }
}

}  // namespace

int main() {
  TestCliContractAndReservedBucketRejection();
  TestLegacyRootPathsPrimaryResolutionAndDefaultNeverSecondary();
  TestDualPauseFieldsSeparated();
  TestStrictMonotonicAuthGeneration();
  TestExplicitAllOffScopesAndValidation();
  TestLoopbackKeyringPathResolution();
  TestStagedSwitchArgvParsersAndProfileProjection();
  if (g_failures != 0) {
    std::cerr << g_failures << " test(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "zan_sync_install_policy_test: ALL PASSED\n";
  return EXIT_SUCCESS;
}
