#include "chrome/browser/ui/zan/zan_sync_bridge.h"

#include <string>
#include <string_view>
#include <utility>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/logging.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "build/build_config.h"

namespace zan {

namespace {

constexpr size_t kMaxSyncVersionJsonBytes = 64 * 1024;
constexpr size_t kMaxSyncStatusJsonBytes = 64 * 1024;
constexpr size_t kMaxSyncInboxJsonBytes = 4 * 1024 * 1024;
constexpr size_t kMaxSyncOutboxJsonBytes = 8 * 1024 * 1024;

bool IsMacPlatform() {
#if BUILDFLAG(IS_MAC)
  return true;
#else
  return false;
#endif
}

// Resolves `<UserData>/sync/profiles/<validated_profile>`. Returns empty path
// if `user_data_dir` is empty or `profile_id` fails validation.
base::FilePath GetProfileSyncDir(const base::FilePath& user_data_dir,
                                 std::string_view profile_id) {
  if (user_data_dir.empty()) {
    return base::FilePath();
  }
  const std::string valid_profile = ValidateSyncProfileId(profile_id);
  if (valid_profile.empty()) {
    return base::FilePath();
  }
  return user_data_dir.AppendASCII("sync")
      .AppendASCII("profiles")
      .AppendASCII(valid_profile);
}

std::string SafeUtf8(const std::string& s) {
  return base::IsStringUTF8(s) ? s : std::string();
}

}  // namespace

SyncOAuthConfig ReadSyncOAuthConfigBlocking(const base::FilePath& exe_dir) {
  const std::string version_file =
      ResolveSyncVersionFilePath(exe_dir.AsUTF8Unsafe(), IsMacPlatform());
  if (version_file.empty()) {
    return SyncOAuthConfig{};
  }
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(
          base::FilePath::FromUTF8Unsafe(version_file), &raw,
          kMaxSyncVersionJsonBytes)) {
    return SyncOAuthConfig{};
  }
  return ParseSyncOAuthConfigFromVersionJson(raw);
}

SyncInboxInfo ReadSyncInboxBlocking(const base::FilePath& user_data_dir,
                                    std::string_view profile_id) {
  const base::FilePath sync_dir = GetProfileSyncDir(user_data_dir, profile_id);
  if (sync_dir.empty()) {
    return SyncInboxInfo{};
  }
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(sync_dir.AppendASCII("inbox.json"),
                                         &raw, kMaxSyncInboxJsonBytes)) {
    return SyncInboxInfo{};
  }
  return ParseOtherDevicesFromInboxJson(raw);
}

SyncStatusInfo ReadSyncStatusBlocking(const base::FilePath& user_data_dir,
                                      const base::FilePath& exe_dir,
                                      std::string_view profile_id,
                                      bool enabled) {
  const SyncOAuthConfig oauth = ReadSyncOAuthConfigBlocking(exe_dir);
  const std::string valid_profile = ValidateSyncProfileId(profile_id);
  if (valid_profile.empty()) {
    SyncStatusInfo err;
    err.configured = oauth.IsConfigured();
    err.enabled = enabled;
    err.state = "error";
    err.message = "Sync profile is not valid.";
    return err;
  }

  std::string raw_status;
  const base::FilePath sync_dir =
      GetProfileSyncDir(user_data_dir, valid_profile);
  if (!sync_dir.empty()) {
    (void)base::ReadFileToStringWithMaxSize(sync_dir.AppendASCII("status.json"),
                                            &raw_status,
                                            kMaxSyncStatusJsonBytes);
  }
  SyncStatusInfo info =
      ParseSyncStatusJson(raw_status, oauth.IsConfigured(), enabled);
  if (!sync_dir.empty() && info.synced_scopes.empty()) {
    SyncInboxInfo inbox = ReadSyncInboxBlocking(user_data_dir, valid_profile);
    if (!inbox.synced_scopes.empty()) {
      info.synced_scopes = std::move(inbox.synced_scopes);
    }
  }
  return info;
}

bool WriteSyncOutboxBlocking(const base::FilePath& user_data_dir,
                             std::string_view profile_id,
                             std::string_view outbox_json) {
  if (outbox_json.empty() || outbox_json.size() > kMaxSyncOutboxJsonBytes) {
    return false;
  }
  const base::FilePath sync_dir = GetProfileSyncDir(user_data_dir, profile_id);
  if (sync_dir.empty()) {
    return false;
  }
  if (!IsSafeSyncJsonPayload(outbox_json)) {
    LOG(WARNING) << "[zan-sync] refused to write invalid or secret-bearing "
                    "outbox payload";
    return false;
  }
  if (!base::CreateDirectory(sync_dir)) {
    return false;
  }
  return base::ImportantFileWriter::WriteFileAtomically(
      sync_dir.AppendASCII("outbox.json"), std::string(outbox_json));
}

SyncStatusInfo RunSyncCommandBlocking(std::string_view subcommand,
                                      const base::FilePath& user_data_dir,
                                      const base::FilePath& exe_dir,
                                      std::string_view profile_id,
                                      std::string_view scopes_csv,
                                      bool confirm,
                                      base::TimeDelta timeout,
                                      bool enabled) {
  const SyncOAuthConfig oauth = ReadSyncOAuthConfigBlocking(exe_dir);
  if (!IsAllowedSyncSubcommand(subcommand)) {
    SyncStatusInfo err;
    err.configured = oauth.IsConfigured();
    err.enabled = enabled;
    err.state = "error";
    err.message = "Sync command is not supported.";
    return err;
  }

  const std::string valid_profile = ValidateSyncProfileId(profile_id);
  if (valid_profile.empty()) {
    SyncStatusInfo err;
    err.configured = oauth.IsConfigured();
    err.enabled = enabled;
    err.state = "error";
    err.message = "Sync profile is not valid.";
    return err;
  }

  if (ShouldSkipSyncCommand(subcommand, scopes_csv)) {
    return ReadSyncStatusBlocking(user_data_dir, exe_dir, valid_profile,
                                  enabled);
  }

  if (subcommand == "login" && !oauth.IsConfigured()) {
    SyncStatusInfo unconfigured;
    unconfigured.configured = false;
    unconfigured.enabled = false;
    unconfigured.state = "signed_out";
    unconfigured.message = "Google sign-in is not configured in this build";
    return unconfigured;
  }

  const std::string bin_str =
      ResolveSyncBinaryPath(exe_dir.AsUTF8Unsafe(), IsMacPlatform());
  const base::FilePath bin_path = base::FilePath::FromUTF8Unsafe(bin_str);
  if (bin_str.empty() || !base::PathExists(bin_path)) {
    SyncStatusInfo missing = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled);
    missing.state = "error";
    missing.message = "Sync is unavailable in this build.";
    return missing;
  }

  // CLI flags must match `sync/pion/src/util.pion` (`--data-dir`, `--profile`,
  // `--enabled-scopes`, `--confirm`).
  base::CommandLine cmd(bin_path);
  cmd.AppendArg(std::string(subcommand));
  if (!user_data_dir.empty()) {
    cmd.AppendArg("--data-dir");
    cmd.AppendArgPath(user_data_dir);
  }
  cmd.AppendArg("--profile");
  cmd.AppendArg(valid_profile);
  if (!scopes_csv.empty()) {
    cmd.AppendArg("--enabled-scopes");
    cmd.AppendArg(std::string(scopes_csv));
  }
  if (confirm) {
    cmd.AppendArg("--confirm");
  }

  base::LaunchOptions opts;
#if BUILDFLAG(IS_WIN)
  opts.start_hidden = true;
  if (!oauth.client_id.empty()) {
    opts.environment[L"ZAN_SYNC_GOOGLE_CLIENT_ID"] =
        base::UTF8ToWide(oauth.client_id);
  }
  if (!oauth.client_secret.empty()) {
    opts.environment[L"ZAN_SYNC_GOOGLE_CLIENT_SECRET"] =
        base::UTF8ToWide(oauth.client_secret);
  }
#else
  if (!oauth.client_id.empty()) {
    opts.environment["ZAN_SYNC_GOOGLE_CLIENT_ID"] = oauth.client_id;
  }
  if (!oauth.client_secret.empty()) {
    opts.environment["ZAN_SYNC_GOOGLE_CLIENT_SECRET"] = oauth.client_secret;
  }
#endif

  base::Process proc = base::LaunchProcess(cmd, opts);
  if (!proc.IsValid()) {
    LOG(WARNING) << "[zan-sync] failed to launch zan-sync helper";
    SyncStatusInfo failed = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled);
    failed.state = "error";
    failed.message = "Unable to start sync.";
    return failed;
  }

  const base::TimeDelta effective_timeout =
      timeout.is_positive()
          ? timeout
          : base::Seconds(TimeoutSecondsForSyncCommand(subcommand));
  int exit_code = 0;
  if (!proc.WaitForExitWithTimeout(effective_timeout, &exit_code)) {
    proc.Terminate(1, /*wait=*/true);
    SyncStatusInfo timed_out = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled);
    timed_out.state = "error";
    timed_out.message = "Sync timed out — will try again later.";
    return timed_out;
  }

  const bool effective_enabled =
      (exit_code == 0 &&
       (subcommand == "logout" || subcommand == "delete-remote"))
          ? false
          : enabled;
  SyncStatusInfo updated = ReadSyncStatusBlocking(
      user_data_dir, exe_dir, valid_profile, effective_enabled);
  if (exit_code != 0 && updated.state != "error" &&
      updated.state != "paused_reauth" && updated.state != "signed_out") {
    updated.state = "error";
    if (updated.message.empty()) {
      updated.message = "Sync could not finish — will try again later.";
    }
  }
  return updated;
}

base::DictValue SyncStatusToDict(const SyncStatusInfo& info) {
  base::DictValue d;
  d.Set("configured", info.configured);
  d.Set("enabled", info.enabled);
  d.Set("state", SafeUtf8(info.state));
  d.Set("message", SafeUtf8(info.message));
  d.Set("accountEmail", SafeUtf8(info.account_email));
  d.Set("lastSyncMs", static_cast<double>(info.last_sync_ms));
  d.Set("nextRetryMs", static_cast<double>(info.next_retry_ms));
  d.Set("deviceId", SafeUtf8(info.device_id));
  d.Set("pendingChanges", info.pending_changes);
  base::ListValue scopes;
  for (const std::string& scope : info.synced_scopes) {
    scopes.Append(SafeUtf8(scope));
  }
  d.Set("syncedScopes", std::move(scopes));
  return d;
}

base::ListValue OtherDevicesToList(
    const std::vector<OtherDeviceInfo>& devices) {
  base::ListValue out;
  for (const OtherDeviceInfo& dev : devices) {
    base::DictValue dd;
    dd.Set("deviceId", SafeUtf8(dev.device_id));
    dd.Set("deviceName", SafeUtf8(dev.device_name));
    dd.Set("platform", SafeUtf8(dev.platform));
    dd.Set("updatedAtMs", static_cast<double>(dev.updated_at_ms));
    base::ListValue tabs;
    for (const OtherDeviceTabInfo& tab : dev.tabs) {
      base::DictValue td;
      td.Set("title", SafeUtf8(tab.title));
      td.Set("url", SafeUtf8(tab.url));
      td.Set("spaceId", SafeUtf8(tab.space_id));
      td.Set("faviconUrl", SafeUtf8(tab.favicon_url));
      td.Set("updatedAtMs", static_cast<double>(tab.updated_at_ms));
      td.Set("pinned", tab.pinned);
      td.Set("lastActiveMs", static_cast<double>(tab.last_active_ms));
      tabs.Append(std::move(td));
    }
    dd.Set("tabs", std::move(tabs));
    out.Append(std::move(dd));
  }
  return out;
}

}  // namespace zan
