#include "chrome/browser/ui/zan/zan_sync_bridge.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "base/posix/eintr_wrapper.h"
#endif

#include "base/base64.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/feature_list.h"
#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_sync_boost_policy.h"
#include "chrome/browser/ui/zan/zan_sync_process_io.h"
#include "chrome/common/chrome_paths_internal.h"
#include "chrome/common/chrome_switches.h"

namespace zan {

BASE_FEATURE(kZanMultiProfileSync,
             "ZanMultiProfileSync",
             base::FEATURE_DISABLED_BY_DEFAULT);

bool IsMultiProfileSyncEnabled() {
  return base::FeatureList::IsEnabled(kZanMultiProfileSync);
}

namespace {

constexpr size_t kMaxSyncVersionJsonBytes = 64 * 1024;
constexpr size_t kMaxSyncStatusJsonBytes = 64 * 1024;
constexpr size_t kMaxSyncOutboxJsonBytes = 8 * 1024 * 1024;

bool IsMacPlatform() {
#if BUILDFLAG(IS_MAC)
  return true;
#else
  return false;
#endif
}

// Resolves `<UserData>/sync/profiles/<mapped_slug>`. Maps Chromium profile dir
// names (e.g. `"Default"` -> `"default"`, `"Profile 1"` -> `"profile-1"`) via
// `MapProfileDirToSyncSlug` and fails closed on empty/traversal inputs.
base::FilePath GetProfileSyncDir(const base::FilePath& user_data_dir,
                                 std::string_view profile_id) {
  if (user_data_dir.empty()) {
    return base::FilePath();
  }
  const std::string valid_profile = MapProfileDirToSyncSlug(profile_id);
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

bool CreateStdoutPipe(base::File* read_end, base::File* write_end) {
#if BUILDFLAG(IS_WIN)
  HANDLE r = nullptr;
  HANDLE w = nullptr;
  // Create both ends non-inheritable to avoid a race where `r` or `w` leaks
  // into concurrent child processes; `base::LaunchProcess` marks `w`
  // inheritable via `opts.handles_to_inherit` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`.
  if (!::CreatePipe(&r, &w, nullptr, 0)) return false;
  *read_end = base::File(r);
  *write_end = base::File(w);
  return true;
#else
  int fds[2] = {-1, -1};
  if (::pipe(fds) != 0) return false;
  if (::fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 ||
      ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
    ::close(fds[0]);
    ::close(fds[1]);
    return false;
  }
  const int flags = ::fcntl(fds[0], F_GETFL, 0);
  if (flags < 0 || ::fcntl(fds[0], F_SETFL, flags | O_NONBLOCK) != 0) {
    ::close(fds[0]);
    ::close(fds[1]);
    return false;
  }
  *read_end = base::File(fds[0]);
  *write_end = base::File(fds[1]);
  return true;
#endif
}

size_t ReadPipeChunkBounded(
    base::File& read_file,
    uint8_t* buf,
    size_t buf_size,
    const std::atomic<bool>& stop_flag,
    std::chrono::steady_clock::time_point deadline) {
#if BUILDFLAG(IS_WIN)
  return ReadPipeChunkBoundedWin(read_file.GetPlatformFile(), buf, buf_size,
                                 stop_flag, deadline);
#else
  return ReadPipeChunkBoundedPosix(read_file.GetPlatformFile(), buf, buf_size,
                                   stop_flag, deadline);
#endif
}

bool TerminateProcessBounded(
    base::Process& proc,
    std::chrono::steady_clock::time_point cleanup_deadline,
    int* exit_code) {
  if (!proc.IsValid()) return true;
  if (proc.WaitForExitWithTimeout(base::TimeDelta(), exit_code)) {
    return true;
  }
#if BUILDFLAG(IS_WIN)
  return TerminateProcessBoundedWin(proc.Handle(), cleanup_deadline, exit_code);
#else
  return TerminateProcessBoundedPosix(proc.Pid(), cleanup_deadline, exit_code);
#endif
}

// Best-effort non-PII diagnostic append to `<profile_sync_dir>/sync.log`.
// Enforces regular-file, 0600-mode (POSIX), and 256 KiB cap matching
// `sync/pion/src/diag_log.pion` without ever blocking or failing sync.
void AppendSyncDiagLogBestEffort(const base::FilePath& log_path,
                                 std::string_view line) {
  if (log_path.empty() || line.empty()) return;
  constexpr int64_t kSyncLogMaxBytes = 262144;
#if BUILDFLAG(IS_WIN)
  base::File log_file(
      log_path, base::File::FLAG_OPEN_ALWAYS | base::File::FLAG_APPEND);
  if (!log_file.IsValid()) return;
  const int64_t len = log_file.GetLength();
  if (len >= 0 &&
      len + static_cast<int64_t>(line.size()) <= kSyncLogMaxBytes) {
    (void)log_file.WriteAtCurrentPosAndCheck(base::as_byte_span(line));
  }
#else
  const int fd = ::open(log_path.value().c_str(),
                        O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW |
                            O_NONBLOCK | O_CLOEXEC,
                        S_IRUSR | S_IWUSR);
  if (fd < 0) return;
  struct stat st {};
  if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
      (st.st_mode & 0077) == 0 && st.st_size >= 0 &&
      st.st_size + static_cast<int64_t>(line.size()) <= kSyncLogMaxBytes) {
    (void)::write(fd, line.data(), line.size());
  }
  ::close(fd);
#endif
}

// Reads `<sync_dir>/avatar.img` on a background I/O thread without following
// symlinks/reparse points, enforcing regular-file, `kMaxSyncAvatarInlineBytes`
// (64 KiB), magic header, and SHA-256 integrity checks. On Windows, opens with
// `FILE_SHARE_DELETE` so concurrent `zan-sync` logout/account-switch cleanup
// never hits a sharing violation. Returns empty string silently on any error.
std::string ReadSyncAvatarBase64Blocking(const base::FilePath& sync_dir,
                                         std::string_view expected_sha256) {
  if (sync_dir.empty() || !IsValidSyncAvatarSha256(expected_sha256)) {
    return std::string();
  }
  const base::FilePath avatar_path = sync_dir.AppendASCII(kSyncAvatarFileName);
#if BUILDFLAG(IS_WIN)
  const HANDLE handle = ::CreateFileW(
      avatar_path.value().c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return std::string();
  }
  base::File file(handle);
  BY_HANDLE_FILE_INFORMATION fi{};
  if (::GetFileType(file.GetPlatformFile()) != FILE_TYPE_DISK ||
      !::GetFileInformationByHandle(file.GetPlatformFile(), &fi) ||
      (fi.dwFileAttributes &
       (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
    return std::string();
  }
#else
  const int fd = HANDLE_EINTR(
      ::open(avatar_path.value().c_str(),
             O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
  if (fd < 0) {
    return std::string();
  }
  base::File file(fd);
  struct stat st {};
  if (::fstat(file.GetPlatformFile(), &st) != 0 || !S_ISREG(st.st_mode)) {
    return std::string();
  }
#endif
  const int64_t length = file.GetLength();
  if (length <= 0 ||
      length > static_cast<int64_t>(kMaxSyncAvatarInlineBytes)) {
    return std::string();
  }
  std::string raw(static_cast<size_t>(length), '\0');
  if (!file.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(raw))) {
    return std::string();
  }
  if (!IsValidSyncAvatarBytes(raw) || Sha256Hex(raw) != expected_sha256) {
    return std::string();
  }
  std::string encoded;
  base::Base64EncodeAppend(base::as_byte_span(raw), &encoded);
  return encoded;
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

SyncInboxSpacesReadResult::SyncInboxSpacesReadResult() = default;
SyncInboxSpacesReadResult::SyncInboxSpacesReadResult(
    SyncInboxSpacesReadResult&&) = default;
SyncInboxSpacesReadResult& SyncInboxSpacesReadResult::operator=(
    SyncInboxSpacesReadResult&&) = default;
SyncInboxSpacesReadResult::~SyncInboxSpacesReadResult() = default;

SyncInboxSpacesReadResult ReadSyncInboxSpacesBlocking(
    const base::FilePath& user_data_dir,
    std::string_view profile_id) {
  SyncInboxSpacesReadResult res;
  res.ok = false;
  const base::FilePath sync_dir = GetProfileSyncDir(user_data_dir, profile_id);
  if (sync_dir.empty()) {
    res.error = "invalid_profile";
    return res;
  }
  const base::FilePath inbox_path = sync_dir.AppendASCII("inbox.json");
  base::File file(inbox_path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid()) {
    if (file.error_details() == base::File::FILE_ERROR_NOT_FOUND) {
      res.ok = true;
      res.has_spaces = false;
      return res;
    }
    res.error = "inbox_unreadable";
    return res;
  }
  // Read directly from the already-opened `base::File` (bounded by
  // `IsValidSyncInboxByteLength`) to avoid a close-then-reopen TOCTOU window.
  const int64_t length = file.GetLength();
  if (!IsValidSyncInboxByteLength(length)) {
    res.error = "inbox_read_failed";
    return res;
  }
  if (length == 0) {
    res.ok = true;
    res.has_spaces = false;
    return res;
  }
  std::string raw(static_cast<size_t>(length), '\0');
  if (!file.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(raw))) {
    res.error = "inbox_read_failed";
    return res;
  }
  if (!IsSafeSyncJsonPayload(raw)) {
    res.error = "inbox_unsafe_payload";
    return res;
  }
  std::optional<base::DictValue> root =
      base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!root) {
    res.error = "inbox_invalid_json";
    return res;
  }
  const base::Value* spaces_val = root->Find("spaces");
  if (!spaces_val) {
    res.ok = true;
    res.has_spaces = false;
    return res;
  }
  const base::DictValue* spaces_dict = spaces_val->GetIfDict();
  if (!spaces_dict) {
    res.error = "inbox_invalid_spaces";
    return res;
  }
  res.ok = true;
  res.has_spaces = true;
  res.spaces = spaces_dict->Clone();
  return res;
}

SyncInboxInfo ReadSyncInboxBlocking(const base::FilePath& user_data_dir,
                                    std::string_view profile_id) {
  const base::FilePath sync_dir = GetProfileSyncDir(user_data_dir, profile_id);
  if (sync_dir.empty()) {
    return SyncInboxInfo{};
  }
  base::File file(sync_dir.AppendASCII("inbox.json"),
                  base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid()) {
    return SyncInboxInfo{};
  }
  const int64_t length = file.GetLength();
  if (!IsValidSyncInboxByteLength(length) || length == 0) {
    return SyncInboxInfo{};
  }
  std::string raw(static_cast<size_t>(length), '\0');
  if (!file.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(raw))) {
    return SyncInboxInfo{};
  }
  return ParseBoundedOtherDevicesFromInboxJson(raw);
}

SyncPrefs SyncPrefsFromProfileDict(const base::DictValue* profile_dict,
                                   const std::string& profile_id) {
  SyncPrefs p;
  p.profile_id = profile_id;
  if (!profile_dict) return p;
  const base::DictValue* sp = profile_dict->FindDict("syncPrefs");
  if (!sp) return p;
  p.feature_enabled = sp->FindBool("featureEnabled").value_or(false);
  p.enabled = sp->FindBool("enabled").value_or(false);
  p.tabs = sp->FindBool("tabs").value_or(false);
  p.history = sp->FindBool("history").value_or(false);
  p.spaces = sp->FindBool("spaces").value_or(false);
  p.bookmarks = sp->FindBool("bookmarks").value_or(false);
  p.extensions = sp->FindBool("extensions").value_or(false);
  return p;
}

base::DictValue SyncPrefsToDict(const SyncPrefs& prefs) {
  base::DictValue d;
  d.Set("featureEnabled", prefs.feature_enabled);
  d.Set("enabled", prefs.enabled);
  d.Set("tabs", prefs.tabs);
  d.Set("history", prefs.history);
  d.Set("spaces", prefs.spaces);
  d.Set("bookmarks", prefs.bookmarks);
  d.Set("extensions", prefs.extensions);
  return d;
}

SyncStatusInfo ReadSyncStatusBlocking(const base::FilePath& user_data_dir,
                                      const base::FilePath& exe_dir,
                                      std::string_view profile_id,
                                      bool enabled,
                                      bool allow_avatar_read) {
  const SyncOAuthConfig oauth = ReadSyncOAuthConfigBlocking(exe_dir);
  const std::string valid_profile = MapProfileDirToSyncSlug(profile_id);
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
  if (!sync_dir.empty() && ShouldReadSyncAvatar(info, allow_avatar_read)) {
    info.avatar_data_base64 =
        ReadSyncAvatarBase64Blocking(sync_dir, info.avatar_sha256);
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

bool ValidateLoopbackSyncOverrideForCurrentProcess(
    const base::FilePath& user_data_dir,
    std::string* resolved_loopback_base,
    std::string* error_message) {
  if (resolved_loopback_base) resolved_loopback_base->clear();
  if (error_message) error_message->clear();
  const auto* proc_cmd = base::CommandLine::ForCurrentProcess();
  if (!proc_cmd || !proc_cmd->HasSwitch(kZanSyncLoopbackBaseSwitch)) {
    return true;
  }
#if defined(OFFICIAL_BUILD)
  constexpr bool kIsOfficialBuild = true;
#else
  constexpr bool kIsOfficialBuild = false;
#endif
  const base::FilePath switch_udd =
      proc_cmd->GetSwitchValuePath(switches::kUserDataDir);
  base::FilePath default_udd;
  const bool has_default =
      chrome::GetDefaultUserDataDirectory(&default_udd) && !default_udd.empty();
  bool is_isolated = false;
  if (!switch_udd.empty() && !user_data_dir.empty() && has_default) {
    const ZanFileIdentity sw_id = GetZanFileIdentityOnIo(switch_udd);
    const ZanFileIdentity eff_id = GetZanFileIdentityOnIo(user_data_dir);
    const ZanFileIdentity def_id = GetZanFileIdentityOnIo(default_udd);
    is_isolated = IsIsolatedLoopbackDirIdentity(
        sw_id.status == ZanFileIdentity::Status::kFound,
        eff_id.status == ZanFileIdentity::Status::kFound, sw_id.SameAs(eff_id),
        def_id.status == ZanFileIdentity::Status::kFound,
        def_id.status == ZanFileIdentity::Status::kNotFound,
        def_id.SameAs(eff_id));
  }
  std::string resolved = ResolveLoopbackBaseUrlForBuild(
      proc_cmd->GetSwitchValueASCII(kZanSyncLoopbackBaseSwitch),
      kIsOfficialBuild, is_isolated);
  if (resolved.empty()) {
    LOG(WARNING) << "[zan-sync] rejecting --zan-sync-loopback-base"
                 << (kIsOfficialBuild
                         ? " in official build"
                         : (!is_isolated ? " (non-isolated user-data-dir)"
                                         : " (non-loopback)"));
    if (error_message) {
      *error_message =
          kIsOfficialBuild
              ? "Loopback sync override is disabled in official builds."
              : (!is_isolated
                     ? "Loopback sync override requires an isolated --user-data-dir."
                     : "Invalid loopback sync endpoint.");
    }
    return false;
  }
  if (resolved_loopback_base) *resolved_loopback_base = std::move(resolved);
  return true;
}

SyncStatusInfo RunSyncCommandBlocking(std::string_view subcommand,
                                      const base::FilePath& user_data_dir,
                                      const base::FilePath& exe_dir,
                                      std::string_view profile_id,
                                      std::string_view scopes_csv,
                                      bool confirm,
                                      base::TimeDelta timeout,
                                      bool enabled,
                                      std::string_view expected_email,
                                      std::shared_ptr<std::atomic<bool>> cancel_flag,
                                      OAuthLaunchCallback on_auth_url,
                                      bool allow_avatar_read,
                                      const SyncInstallArgs& install_args,
                                      const SyncMoveSpaceArgs& move_args,
                                      const SyncStagedSwitchArgs& staged_args) {
  const bool is_json_stdout_cmd =
      subcommand == "move-space" || subcommand == "probe-account" ||
      subcommand == "cancel-account-switch" || subcommand == "probe-profile" ||
      subcommand == "reconcile";
  const bool is_staged_cmd =
      is_json_stdout_cmd || subcommand == "confirm-account-switch" ||
      subcommand == "confirm-profile-combine";
  const bool can_read_avatar =
      allow_avatar_read && subcommand != "logout" &&
      subcommand != "delete-remote" && subcommand != "unlink-profile" &&
      !is_staged_cmd;
  const SyncOAuthConfig oauth = ReadSyncOAuthConfigBlocking(exe_dir);
  if (!IsAllowedSyncSubcommand(subcommand)) {
    SyncStatusInfo err;
    err.configured = oauth.IsConfigured();
    err.enabled = enabled;
    err.state = "error";
    err.message = "Sync command is not supported.";
    return err;
  }

  const std::string valid_profile = MapProfileDirToSyncSlug(profile_id);
  if (valid_profile.empty()) {
    SyncStatusInfo err;
    err.configured = oauth.IsConfigured();
    err.enabled = enabled;
    err.state = "error";
    err.message = "Sync profile is not valid.";
    return err;
  }

  std::string valid_expected_email;
  std::string valid_from_email;
  if (subcommand == "delete-remote") {
    valid_expected_email = ValidateExpectedSyncEmail(expected_email);
    if (!confirm || valid_expected_email.empty()) {
      SyncStatusInfo err = ReadSyncStatusBlocking(
          user_data_dir, exe_dir, valid_profile, enabled);
      err.state = "error";
      err.message = "Please confirm deleting cloud data again.";
      return err;
    }
  } else if (staged_args.stage_switch &&
             (subcommand != "login" || install_args.install_dir.empty())) {
    SyncStatusInfo err;
    err.state = "error";
    err.message = "staged_switch_invalid_args";
    err.staged_switch_error = "staged_switch_invalid_args";
    return err;
  } else if (subcommand == "reconcile" && install_args.install_dir.empty()) {
    SyncStatusInfo err;
    err.state = "error";
    err.message = "reconcile_invalid_args";
    return err;
  } else if (subcommand == "probe-profile" && !staged_args.profile_name.empty() &&
             ValidateSyncProfileNameArg(staged_args.profile_name).empty()) {
    SyncStatusInfo err;
    err.state = "error";
    err.message = "probe_profile_invalid_args";
    return err;
  } else if (subcommand == "confirm-account-switch") {
    valid_from_email = ValidateExpectedSyncEmail(staged_args.from_email);
    valid_expected_email = ValidateExpectedSyncEmail(expected_email);
    if (!confirm || valid_from_email.empty() || valid_expected_email.empty()) {
      SyncStatusInfo err;
      err.state = "error";
      err.message = "confirm_account_switch_invalid_args";
      return err;
    }
  } else if (subcommand == "confirm-profile-combine") {
    valid_expected_email = ValidateExpectedSyncEmail(expected_email);
    if (!confirm || valid_expected_email.empty()) {
      SyncStatusInfo err;
      err.state = "error";
      err.message = "confirm_profile_combine_invalid_args";
      return err;
    }
  } else if ((subcommand == "unlink-profile" || subcommand == "move-space") &&
             !expected_email.empty()) {
    valid_expected_email = ValidateExpectedSyncEmail(expected_email);
    if (valid_expected_email.empty()) {
      return subcommand == "move-space"
                 ? ResolveMoveSpaceCommandResult(1, false, false, "invalid_account_email")
                 : ResolveUnlinkProfileCommandResult(1, false, false, "invalid_account_email");
    }
  }

  if (ShouldSkipSyncCommand(subcommand, scopes_csv)) {
    return ReadSyncStatusBlocking(user_data_dir, exe_dir, valid_profile,
                                  enabled, can_read_avatar);
  }

  std::string loopback_base;
  std::string loopback_err;
  if (!ValidateLoopbackSyncOverrideForCurrentProcess(
          user_data_dir, &loopback_base, &loopback_err)) {
    // Read existing status without mutating sync/profiles/<slug> or writing
    // `signed_out` on disk.
    SyncStatusInfo rejected = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled, can_read_avatar);
    if (staged_args.stage_switch) {
      rejected.staged_switch_error =
          loopback_err.empty() ? "loopback_override_rejected" : loopback_err;
      return rejected;
    }
    rejected.state = "error";
    rejected.message = loopback_err;
    return rejected;
  }

  SyncOAuthConfig effective_oauth = oauth;
  if (!loopback_base.empty()) {
    effective_oauth.client_id = "loopback-test-client-id";
    effective_oauth.client_secret = "loopback-test-client-secret";
  }

  if (subcommand == "login" && !effective_oauth.IsConfigured()) {
    SyncStatusInfo unconfigured;
    unconfigured.configured = false;
    unconfigured.enabled = false;
    unconfigured.state = "signed_out";
    unconfigured.message = "Google sign-in is not configured in this build";
    if (staged_args.stage_switch) {
      unconfigured.staged_switch_error = "oauth_not_configured";
    }
    return unconfigured;
  }

  const std::string bin_str =
      ResolveSyncBinaryPath(exe_dir.AsUTF8Unsafe(), IsMacPlatform());
  const base::FilePath bin_path = base::FilePath::FromUTF8Unsafe(bin_str);
  if (bin_str.empty() || !base::PathExists(bin_path)) {
    SyncStatusInfo missing = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled, can_read_avatar);
    if (staged_args.stage_switch) {
      missing.staged_switch_error = "sync_binary_unavailable";
      return missing;
    }
    missing.state = "error";
    missing.message = "Sync is unavailable in this build.";
    return missing;
  }

  // Single production CLI argument builder aligned 100% with
  // `sync/pion/src/{main,util,install}.pion` (`--bucket` only on `sync`,
  // account-switch confirmation via `--confirm`).
  const bool intercept_login_url =
      (subcommand == "login") && !on_auth_url.is_null();
  SyncHelperCommandInput cmd_in;
  cmd_in.subcommand = subcommand;
  const std::string udd_utf8 = user_data_dir.AsUTF8Unsafe();
  cmd_in.user_data_dir = udd_utf8;
  cmd_in.profile_slug = valid_profile;
  cmd_in.scopes_csv = scopes_csv;
  cmd_in.confirm = confirm;
  cmd_in.stage_switch = staged_args.stage_switch;
  cmd_in.expected_email = valid_expected_email;
  cmd_in.from_email = valid_from_email;
  cmd_in.profile_name = staged_args.profile_name;
  cmd_in.no_browser = intercept_login_url;
  cmd_in.loopback_base = loopback_base;
  std::string loopback_keyring_utf8;
  if (!loopback_base.empty() && !user_data_dir.empty()) {
    const base::FilePath sync_dir = user_data_dir.AppendASCII("sync");
    bool install_exists = false;
    bool primary_exists = false;
    bool profile_exists = false;
    if (!install_args.install_dir.empty()) {
      install_exists = base::PathExists(
          sync_dir.AppendASCII("loopback-keyring-install.json"));
      if (!install_args.primary_profile_slug.empty()) {
        const std::string valid_primary =
            ValidateSyncProfileId(install_args.primary_profile_slug);
        if (!valid_primary.empty()) {
          primary_exists = base::PathExists(sync_dir.AppendASCII(
              "loopback-keyring-" + valid_primary + ".json"));
        }
      }
      profile_exists = base::PathExists(
          sync_dir.AppendASCII("loopback-keyring-" + valid_profile + ".json"));
    }
    const std::string keyring_name = ResolveLoopbackKeyringFileName(
        subcommand, valid_profile, install_args, install_exists, primary_exists,
        profile_exists);
    loopback_keyring_utf8 = sync_dir.AppendASCII(keyring_name).AsUTF8Unsafe();
    cmd_in.loopback_keyring_file = loopback_keyring_utf8;
  }
  cmd_in.install_args = install_args;
  cmd_in.move_space_id = move_args.space_id;
  cmd_in.move_from_bucket = move_args.from_bucket;
  cmd_in.move_to_bucket = move_args.to_bucket;

  base::CommandLine cmd(bin_path);
  const std::vector<std::string> argv = BuildSyncHelperArgv(cmd_in);
  if (argv.empty()) {
    SyncStatusInfo err = staged_args.stage_switch
                             ? ReadSyncStatusBlocking(user_data_dir, exe_dir,
                                                      valid_profile, enabled,
                                                      can_read_avatar)
                             : SyncStatusInfo{};
    if (staged_args.stage_switch) {
      err.staged_switch_error = "staged_switch_invalid_args";
    } else {
      err.state = "error";
      err.message = "sync_invalid_args";
    }
    return err;
  }
  for (size_t i = 0; i < argv.size(); ++i) {
    if (i > 0 && argv[i - 1] == "--data-dir") {
      cmd.AppendArgPath(user_data_dir);
    } else if (i > 0 && (argv[i - 1] == "--install-dir" ||
                         argv[i - 1] == "--keyring-file")) {
      cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(argv[i]));
    } else {
      cmd.AppendArg(argv[i]);
    }
  }

  base::LaunchOptions opts;
  base::File pipe_read;
  base::File pipe_write;
  const bool capture_login_staged =
      (subcommand == "login") && staged_args.stage_switch;
  const bool capture_stdout = is_json_stdout_cmd || capture_login_staged;
  if (intercept_login_url || capture_stdout) {
    if (!CreateStdoutPipe(&pipe_read, &pipe_write)) {
      LOG(WARNING) << "[zan-sync] failed to create stdout pipe for " << subcommand;
      if (subcommand == "move-space") {
        return ResolveMoveSpaceCommandResult(-1, false, false, "move_space_pipe_failed");
      }
      if (is_json_stdout_cmd) {
        SyncStatusInfo err;
        err.state = "error";
        err.message = "sync_pipe_failed";
        return err;
      }
      SyncStatusInfo failed = ReadSyncStatusBlocking(
          user_data_dir, exe_dir, valid_profile, enabled, can_read_avatar);
      if (capture_login_staged) {
        failed.staged_switch_error = "sync_pipe_failed";
        return failed;
      }
      failed.state = "error";
      failed.message = "Unable to start sync.";
      return failed;
    }
#if BUILDFLAG(IS_WIN)
    opts.stdout_handle = pipe_write.GetPlatformFile();
    opts.handles_to_inherit.push_back(pipe_write.GetPlatformFile());
#else
    opts.fds_to_remap.emplace_back(pipe_write.GetPlatformFile(), STDOUT_FILENO);
#endif
  }
#if BUILDFLAG(IS_WIN)
  opts.start_hidden = true;
  if (!effective_oauth.client_id.empty()) {
    opts.environment[L"ZAN_SYNC_GOOGLE_CLIENT_ID"] =
        base::UTF8ToWide(effective_oauth.client_id);
  }
  if (!effective_oauth.client_secret.empty()) {
    opts.environment[L"ZAN_SYNC_GOOGLE_CLIENT_SECRET"] =
        base::UTF8ToWide(effective_oauth.client_secret);
  }
#else
  if (!effective_oauth.client_id.empty()) {
    opts.environment["ZAN_SYNC_GOOGLE_CLIENT_ID"] = effective_oauth.client_id;
  }
  if (!effective_oauth.client_secret.empty()) {
    opts.environment["ZAN_SYNC_GOOGLE_CLIENT_SECRET"] =
        effective_oauth.client_secret;
  }
#endif

  if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
    pipe_write.Close();
    pipe_read.Close();
    if (subcommand == "move-space") {
      return ResolveMoveSpaceCommandResult(-1, false, true);
    }
    SyncStatusInfo cancelled = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled, can_read_avatar);
    if (capture_login_staged) {
      cancelled.staged_switch_error = "sync_command_cancelled";
      return cancelled;
    }
    cancelled.state = "error";
    cancelled.message = "Sync was cancelled.";
    return cancelled;
  }

  base::Process proc = base::LaunchProcess(cmd, opts);
  // Close parent's write end immediately so EOF is observed on child exit.
  pipe_write.Close();
  if (!proc.IsValid()) {
    pipe_read.Close();
    LOG(WARNING) << "[zan-sync] failed to launch zan-sync helper";
    SyncStatusInfo failed = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled, can_read_avatar);
    if (capture_login_staged) {
      failed.staged_switch_error = "sync_launch_failed";
      return failed;
    }
    failed.state = "error";
    failed.message = "Unable to start sync.";
    return failed;
  }

  const base::TimeDelta effective_timeout =
      timeout.is_positive()
          ? timeout
          : base::Seconds(TimeoutSecondsForSyncCommand(subcommand));
  const base::TimeTicks deadline = base::TimeTicks::Now() + effective_timeout;
  const auto reader_deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(effective_timeout.InMilliseconds() +
                                kSyncTerminateCleanupMs);

  auto invalid_auth_url = std::make_shared<std::atomic<bool>>(false);
  auto open_state = std::make_shared<std::atomic<int>>(kAuthUrlOpenPending);
  auto stop_reader = std::make_shared<std::atomic<bool>>(false);
  std::string captured_stdout;
  bool captured_stdout_truncated = false;
  std::thread reader_thread;
  if (capture_stdout && !intercept_login_url) {
    reader_thread = std::thread(
        [&captured_stdout, &captured_stdout_truncated](
            base::File read_file,
            std::shared_ptr<std::atomic<bool>> stop_flag,
            std::chrono::steady_clock::time_point read_deadline) {
          uint8_t chunk[256];
          constexpr size_t kMaxCaptured = kMaxStopDrainBytes;
          while (true) {
            const size_t n = ReadPipeChunkBounded(
                read_file, chunk, sizeof(chunk), *stop_flag, read_deadline);
            if (n == 0) break;
            if (captured_stdout.size() + n > kMaxCaptured) {
              captured_stdout_truncated = true;
              break;
            }
            for (size_t i = 0; i < n; ++i) captured_stdout.push_back(static_cast<char>(chunk[i]));
          }
          read_file.Close();
        },
        std::move(pipe_read), stop_reader, reader_deadline);
  } else if (intercept_login_url) {
    reader_thread = std::thread(
        [&captured_stdout, &captured_stdout_truncated, capture_login_staged](
            base::File read_file, OAuthLaunchCallback launch_cb,
           std::shared_ptr<std::atomic<bool>> invalid_flag,
           std::shared_ptr<std::atomic<int>> open_st,
           std::shared_ptr<std::atomic<bool>> stop_flag,
           std::chrono::steady_clock::time_point read_deadline) {
          constexpr int kMaxLeadingNoiseLines = 16;
          std::string line_buf;
          int lines_seen = 0;
          bool handled = false;
          bool stop_seen = false;
          size_t stop_drain_remaining = kMaxStopDrainBytes;
          auto effective_deadline = read_deadline;
          uint8_t chunk[256];
          while (!handled || capture_login_staged) {
            if (!stop_seen && stop_flag->load(std::memory_order_acquire)) {
              stop_seen = true;
              const auto stop_deadline =
                  std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(kSyncTerminateCleanupMs);
              if (stop_deadline < effective_deadline) {
                effective_deadline = stop_deadline;
              }
            }
            size_t cap = sizeof(chunk);
            if (stop_seen) {
              if (stop_drain_remaining == 0) break;
              if (stop_drain_remaining < cap) cap = stop_drain_remaining;
            }
            const size_t n = ReadPipeChunkBounded(
                read_file, chunk, cap, *stop_flag, effective_deadline);
            if (n == 0) break;
            if (stop_seen) {
              stop_drain_remaining =
                  n >= stop_drain_remaining ? 0 : (stop_drain_remaining - n);
            }
            for (size_t i = 0; i < n; ++i) {
              const char ch = static_cast<char>(chunk[i]);
              if (handled) {
                if (captured_stdout.size() >= kMaxStopDrainBytes) {
                  captured_stdout_truncated = true;
                } else {
                  captured_stdout.push_back(ch);
                }
                continue;
              }
              if (ch == '\n') {
                ++lines_seen;
                const bool is_auth_line =
                    line_buf.size() >= 9 &&
                    line_buf.compare(0, 9, "AUTH_URL=") == 0;
                if (is_auth_line) {
                  std::optional<std::string> extracted =
                      ExtractAuthUrlLine(line_buf);
                  if (extracted && ValidateOAuthLaunchUrl(*extracted)) {
                    handled = true;
                    std::move(launch_cb).Run(std::move(*extracted), open_st);
                  } else {
                    handled = true;
                    invalid_flag->store(true, std::memory_order_release);
                    line_buf.clear();
                    break;
                  }
                  line_buf.clear();
                  if (!capture_login_staged) break;
                  continue;
                }
                line_buf.clear();
                if (lines_seen >= kMaxLeadingNoiseLines) {
                  handled = true;
                  invalid_flag->store(true, std::memory_order_release);
                  break;
                }
                continue;
              }
              if (line_buf.size() > kMaxAuthUrlLineBytes) {
                handled = true;
                invalid_flag->store(true, std::memory_order_release);
                line_buf.clear();
                break;
              }
              line_buf.push_back(ch);
            }
            if (handled && (!capture_login_staged || invalid_flag->load(std::memory_order_acquire))) {
              break;
            }
          }
          read_file.Close();
        },
        std::move(pipe_read), std::move(on_auth_url), invalid_auth_url,
        open_state, stop_reader, reader_deadline);
  }

  int exit_code = 0;
  bool exited = false;
  bool timed_out = false;
  bool aborted = false;
  bool user_cancelled = false;
  auto terminate_helper = [&](const char* reason) {
    const auto cleanup_deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(kSyncTerminateCleanupMs);
    stop_reader->store(true, std::memory_order_release);
    if (!TerminateProcessBounded(proc, cleanup_deadline, &exit_code)) {
      LOG(WARNING) << "[zan-sync] helper did not confirm exit within "
                   << kSyncTerminateCleanupMs << "ms (" << reason
                   << "); handing off background reap";
      if (proc.IsValid()) {
        base::ThreadPool::PostTask(
            FROM_HERE,
            {base::MayBlock(), base::WithBaseSyncPrimitives(),
             base::TaskPriority::BEST_EFFORT,
             base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
            base::BindOnce(
                [](base::Process p) {
                  int bg_code = 0;
                  (void)p.WaitForExitWithTimeout(base::Seconds(10), &bg_code);
                },
                std::move(proc)));
      }
    }
  };
  while (!exited) {
    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
      terminate_helper("cancelled");
      user_cancelled = true;
      break;
    }
    if (invalid_auth_url->load(std::memory_order_acquire)) {
      LOG(WARNING) << "[zan-sync] login rejected invalid AUTH_URL origin";
      terminate_helper("invalid_auth_url");
      aborted = true;
      break;
    }
    if (open_state->load(std::memory_order_acquire) == kAuthUrlOpenRejected) {
      LOG(WARNING) << "[zan-sync] login aborted: target profile window closed";
      terminate_helper("window_closed");
      aborted = true;
      break;
    }
    const base::TimeDelta rem = deadline - base::TimeTicks::Now();
    if (!rem.is_positive()) {
      terminate_helper("timeout");
      timed_out = true;
      break;
    }
    const base::TimeDelta slice =
        rem < base::Milliseconds(50) ? rem : base::Milliseconds(50);
    if (proc.WaitForExitWithTimeout(slice, &exit_code)) {
      exited = true;
    }
  }
  stop_reader->store(true, std::memory_order_release);
  if (reader_thread.joinable()) {
    reader_thread.join();
  }
  const auto allow_avatar_now = [&]() {
    return can_read_avatar &&
           !(cancel_flag && cancel_flag->load(std::memory_order_acquire));
  };
  if (subcommand == "unlink-profile") {
    return ResolveUnlinkProfileCommandResult(exit_code, timed_out,
                                             user_cancelled || aborted);
  }
  if (subcommand == "move-space") {
    return ResolveMoveSpaceCommandResult(exit_code, timed_out,
                                         user_cancelled || aborted, {},
                                         captured_stdout, captured_stdout_truncated);
  }
  if (subcommand == "probe-account" || subcommand == "probe-profile" ||
      subcommand == "cancel-account-switch" || subcommand == "reconcile") {
    SyncStatusInfo st;
    if (timed_out || user_cancelled || aborted || exit_code != 0 ||
        captured_stdout_truncated) {
      st.state = "error";
      st.message = timed_out
                       ? "sync_command_timeout"
                       : ((user_cancelled || aborted)
                              ? "sync_command_cancelled"
                              : (captured_stdout_truncated
                                     ? "sync_output_truncated"
                                     : "sync_command_failed"));
      return st;
    }
    if (subcommand == "reconcile") {
      if (auto r = ParseReconcileOutputJson(captured_stdout)) {
        st.state = "ok";
        st.staged_switch_active = r->committed;
        st.device_id = std::move(r->confirm_profile);
        st.account_email = std::move(r->account_email);
      } else {
        st.state = "error";
        st.message = "reconcile_invalid_output";
      }
      return st;
    }
    if (subcommand == "probe-account") {
      if (auto p = ParseProbeAccountJson(captured_stdout)) {
        st.state = "ok";
        st.probe_state = std::move(p->probe);
        st.staged_from_email = std::move(p->from_email);
        st.staged_to_email = std::move(p->to_email);
        st.probe_device_count = p->device_count;
        st.staged_expected_generation = p->expected_generation;
      } else {
        st.state = "error";
        st.message = "probe_account_invalid_output";
      }
      return st;
    }
    if (subcommand == "probe-profile") {
      if (auto p = ParseProbeProfileJson(captured_stdout);
          p && p->profile_id == valid_profile) {
        st.state = "ok";
        st.probe_state = std::move(p->probe);
        st.account_email = std::move(p->email);
        st.device_id = std::move(p->profile_id);
        st.probe_has_matching_profile = p->has_matching_profile;
        st.probe_device_count = p->device_count;
      } else {
        st.state = "error";
        st.message = "probe_profile_invalid_output";
      }
      return st;
    }
    if (ParseCancelAccountSwitchJson(captured_stdout)) {
      st.state = "ok";
    } else {
      st.state = "error";
      st.message = "cancel_account_switch_invalid_output";
    }
    return st;
  }
  if (subcommand == "confirm-account-switch" ||
      subcommand == "confirm-profile-combine") {
    SyncStatusInfo disk;
    if (!timed_out && !user_cancelled && !aborted && exit_code == 0) {
      disk = ReadSyncStatusBlocking(user_data_dir, exe_dir, valid_profile,
                                    /*enabled=*/true, allow_avatar_now());
    }
    return ResolveConfirmSwitchCommandResult(
        exit_code, timed_out, user_cancelled || aborted, disk, expected_email);
  }
  if (capture_login_staged) {
    SyncStatusInfo disk = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled,
        user_cancelled ? false : allow_avatar_now());
    return ResolveStagedLoginCommandResult(
        exit_code, timed_out, user_cancelled, aborted, disk, captured_stdout,
        captured_stdout_truncated);
  }
  if (timed_out) {
    SyncStatusInfo disk = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled, allow_avatar_now());
    const int timeout_secs = static_cast<int>(effective_timeout.InSeconds());
    SyncStatusInfo to = BuildSyncTimeoutStatus(disk, subcommand, timeout_secs);
    const base::FilePath sync_dir =
        GetProfileSyncDir(user_data_dir, valid_profile);
    if (!sync_dir.empty() && subcommand != "status" &&
        base::CreateDirectory(sync_dir)) {
      const std::string status_json = SerializeSyncStatusJson(to);
      if (IsSafeSyncJsonPayload(status_json)) {
        (void)base::ImportantFileWriter::WriteFileAtomically(
            sync_dir.AppendASCII("status.json"), status_json);
      }
      AppendSyncDiagLogBestEffort(
          sync_dir.AppendASCII("sync.log"),
          FormatSyncTimeoutLogLine(
              base::Time::Now().InMillisecondsSinceUnixEpoch(), subcommand,
              effective_timeout.InMilliseconds(), to.consecutive_failures));
    }
    return to;
  }
  if (user_cancelled) {
    return ReadSyncStatusBlocking(user_data_dir, exe_dir, valid_profile,
                                  enabled, /*allow_avatar_read=*/false);
  }
  if (aborted) {
    SyncStatusInfo disk = ReadSyncStatusBlocking(
        user_data_dir, exe_dir, valid_profile, enabled, allow_avatar_now());
    SyncStatusInfo ab = disk;
    ab.state = "error";
    ab.message = "Sign-in could not be completed.";
    return subcommand == "login"
               ? ResolvePostLoginFailureStatus(disk, std::move(ab))
               : ab;
  }

  const bool effective_enabled =
      (exit_code == 0 &&
       (subcommand == "logout" || subcommand == "delete-remote"))
          ? false
          : enabled;
  SyncStatusInfo updated = ReadSyncStatusBlocking(
      user_data_dir, exe_dir, valid_profile, effective_enabled,
      allow_avatar_now());
  if (exit_code != 0) {
    updated = NormalizeNonZeroExitStatus(subcommand, std::move(updated));
  }
  return updated;
}

base::DictValue SyncStatusToDict(const SyncStatusInfo& info,
                                 const SyncPrefs& prefs) {
  base::DictValue d;
  d.Set("configured", info.configured);
  d.Set("featureEnabled", prefs.feature_enabled);
  d.Set("enabled", info.enabled);
  d.Set("state", SafeUtf8(info.state));
  d.Set("message", SafeUtf8(info.message));
  d.Set("accountEmail", SafeUtf8(info.account_email));
  d.Set("lastSyncMs", static_cast<double>(info.last_sync_ms));
  d.Set("nextRetryMs", static_cast<double>(info.next_retry_ms));
  d.Set("consecutiveFailures", info.consecutive_failures);
  d.Set("lastErrorOffline", info.last_error_offline);
  d.Set("deviceId", SafeUtf8(info.device_id));
  d.Set("pendingChanges", info.pending_changes);
  const bool expose_avatar = ShouldExposeSyncAvatar(info, prefs);
  d.Set("avatarSha256",
        expose_avatar ? SafeUtf8(info.avatar_sha256) : std::string());
  d.Set("avatarDataBase64",
        expose_avatar ? SafeUtf8(info.avatar_data_base64) : std::string());
  base::ListValue synced_scopes;
  for (const std::string& scope : info.synced_scopes) {
    synced_scopes.Append(SafeUtf8(scope));
  }
  d.Set("syncedScopes", std::move(synced_scopes));
  base::DictValue scopes;
  scopes.Set("tabs", prefs.tabs);
  scopes.Set("history", prefs.history);
  scopes.Set("spaces", prefs.spaces);
  scopes.Set("bookmarks", prefs.bookmarks);
  scopes.Set("extensions", prefs.extensions);
  d.Set("scopes", std::move(scopes));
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
      const std::string safe_url = SafeUtf8(tab.url);
      if (safe_url.empty() || !ShouldSyncUrl(safe_url)) {
        continue;
      }
      const std::string safe_fav = SafeUtf8(tab.favicon_url);
      base::DictValue td;
      td.Set("title", SafeUtf8(tab.title));
      td.Set("url", safe_url);
      td.Set("spaceId", SafeUtf8(tab.space_id));
      td.Set("faviconUrl",
             (!safe_fav.empty() && ShouldSyncUrl(safe_fav)) ? safe_fav
                                                            : std::string());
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
