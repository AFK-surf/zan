#include "chrome/browser/ui/zan/zan_updater_bridge.h"

#include <optional>
#include <string>

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/process/process_handle.h"
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/common/chrome_paths.h"

namespace zan {

namespace {

constexpr size_t kMaxUpdaterJsonBytes = 64 * 1024;
// Exceeds Go zan-updater's own 15-minute context timeout so Go cancels cleanly
// and persists status.json instead of being forcibly terminated mid-download.
constexpr base::TimeDelta kUpdateCheckTimeout = base::Minutes(16);

bool IsMacPlatform() {
#if BUILDFLAG(IS_MAC)
  return true;
#else
  return false;
#endif
}

std::optional<base::DictValue> ReadJsonDictFile(const base::FilePath& path) {
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, kMaxUpdaterJsonBytes)) {
    return std::nullopt;
  }
  std::optional<base::Value> parsed =
      base::JSONReader::Read(raw, base::JSON_PARSE_RFC);
  if (!parsed || !parsed->is_dict()) {
    return std::nullopt;
  }
  return std::move(parsed->GetDict());
}

std::string ReadStringField(const base::DictValue& dict,
                            std::string_view key) {
  const std::string* val = dict.FindString(key);
  return val ? *val : std::string();
}

int64_t ReadInt64Field(const base::DictValue& dict, std::string_view key) {
  if (std::optional<double> d = dict.FindDouble(key); d && *d > 0.0) {
    return static_cast<int64_t>(*d);
  }
  return 0;
}

}  // namespace

base::FilePath GetZanUserDataDir() {
  base::FilePath dir;
  if (base::PathService::Get(chrome::DIR_USER_DATA, &dir)) {
    return dir;
  }
  return base::FilePath();
}

base::FilePath GetZanExecutableDir() {
  base::FilePath exe_dir;
  if (base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return exe_dir;
  }
  return base::FilePath();
}

UpdateStatusInfo ReadUpdateStatusBlocking(const base::FilePath& user_data_dir,
                                          const base::FilePath& exe_dir) {
  UpdateStatusInfo info;
  const ResolvedUpdaterPaths paths =
      ResolveUpdaterPaths(exe_dir.AsUTF8Unsafe(), IsMacPlatform());

  std::string bundle_version;
  const base::FilePath version_path =
      base::FilePath::FromUTF8Unsafe(paths.version_file);
  if (!paths.version_file.empty()) {
    if (auto ver_dict = ReadJsonDictFile(version_path)) {
      bundle_version = ReadStringField(*ver_dict, "version");
      info.current_version = bundle_version;
    }
  }

  if (user_data_dir.empty()) {
    return info;
  }
  const base::FilePath updates_dir = user_data_dir.AppendASCII("updates");
  const base::FilePath status_path = updates_dir.AppendASCII("status.json");
  const bool has_pending_file =
      base::PathExists(updates_dir.AppendASCII("pending.json"));
  if (auto st = ReadJsonDictFile(status_path)) {
    info.state = NormalizeUpdateState(ReadStringField(*st, "state"));
    const std::string st_cur = ReadStringField(*st, "currentVersion");
    if (info.current_version.empty() && !st_cur.empty()) {
      info.current_version = st_cur;
    }
    info.available_version = ReadStringField(*st, "availableVersion");
    info.layer = NormalizeUpdateLayer(ReadStringField(*st, "layer"));
    info.downloaded_bytes = ReadInt64Field(*st, "downloadedBytes");
    info.full_archive_bytes = ReadInt64Field(*st, "fullArchiveBytes");
    info.checked_at = ReadStringField(*st, "checkedAt");
    info.message = ReadStringField(*st, "message");
  }
  return ReconcileUpdateStatus(bundle_version, std::move(info),
                               has_pending_file);
}

UpdateStatusInfo RunCheckForUpdatesBlocking(const base::FilePath& user_data_dir,
                                            const base::FilePath& exe_dir) {
  UpdateStatusInfo fallback = ReadUpdateStatusBlocking(user_data_dir, exe_dir);
  const ResolvedUpdaterPaths paths =
      ResolveUpdaterPaths(exe_dir.AsUTF8Unsafe(), IsMacPlatform());
  const base::FilePath updater_path =
      base::FilePath::FromUTF8Unsafe(paths.updater_exe);
  if (paths.updater_exe.empty() || !base::PathExists(updater_path)) {
    fallback.state = "unsupported";
    fallback.message =
        "Automatic updates are available in packaged Zan builds.";
    return fallback;
  }

  base::CommandLine cmd(updater_path);
  cmd.AppendArg("check");
  cmd.AppendArg("--force");
  if (!user_data_dir.empty()) {
    cmd.AppendArg("--user-data-dir");
    cmd.AppendArgPath(user_data_dir);
  }
  if (!paths.bundle_dir.empty()) {
    cmd.AppendArg("--bundle-dir");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.bundle_dir));
  }
  if (!paths.install_root.empty()) {
    cmd.AppendArg("--install-root");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.install_root));
  }
  if (!paths.version_file.empty()) {
    cmd.AppendArg("--version-file");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.version_file));
  }

  base::LaunchOptions opts;
#if BUILDFLAG(IS_WIN)
  opts.start_hidden = true;
#endif
  base::Process proc = base::LaunchProcess(cmd, opts);
  if (!proc.IsValid()) {
    fallback.state = "error";
    fallback.message = "Unable to launch zan-updater.";
    return fallback;
  }
  int exit_code = 0;
  if (!proc.WaitForExitWithTimeout(kUpdateCheckTimeout, &exit_code)) {
    proc.Terminate(1, false);
    fallback.state = "error";
    fallback.message = "Update check timed out.";
    return fallback;
  }

  UpdateStatusInfo updated = ReadUpdateStatusBlocking(user_data_dir, exe_dir);
  if (exit_code != 0 && updated.state != "ready" && updated.state != "error") {
    updated.state = "error";
    if (updated.message.empty()) {
      updated.message = "Update check failed.";
    }
  }
  return updated;
}

bool LaunchUpdaterRelaunch(const base::FilePath& user_data_dir,
                           const base::FilePath& exe_dir) {
  const ResolvedUpdaterPaths paths =
      ResolveUpdaterPaths(exe_dir.AsUTF8Unsafe(), IsMacPlatform());
  const base::FilePath updater_path =
      base::FilePath::FromUTF8Unsafe(paths.updater_exe);
  const base::FilePath target_path =
      base::FilePath::FromUTF8Unsafe(paths.relaunch_target);
  if (paths.updater_exe.empty() || paths.relaunch_target.empty() ||
      !base::PathExists(updater_path) || !base::PathExists(target_path)) {
    return false;
  }

  base::CommandLine cmd(updater_path);
  cmd.AppendArg("relaunch");
  cmd.AppendArg("--wait-pid");
  cmd.AppendArg(base::NumberToString(base::GetCurrentProcId()));
  if (!user_data_dir.empty()) {
    cmd.AppendArg("--user-data-dir");
    cmd.AppendArgPath(user_data_dir);
  }
  cmd.AppendArg("--target");
  cmd.AppendArgPath(target_path);

  base::LaunchOptions opts;
#if BUILDFLAG(IS_WIN)
  opts.start_hidden = true;
#endif
  base::Process proc = base::LaunchProcess(cmd, opts);
  if (!proc.IsValid()) {
    LOG(WARNING) << "[zan-updater] failed to spawn relaunch helper";
    return false;
  }
  return true;
}

base::DictValue UpdateStatusToDict(const UpdateStatusInfo& info) {
  base::DictValue d;
  d.Set("state", info.state);
  d.Set("currentVersion", info.current_version);
  d.Set("availableVersion", info.available_version);
  d.Set("layer", info.layer);
  d.Set("downloadedBytes", static_cast<double>(info.downloaded_bytes));
  d.Set("fullArchiveBytes", static_cast<double>(info.full_archive_bytes));
  d.Set("savingsPercent",
        ComputeUpdateSavingsPercent(info.downloaded_bytes,
                                    info.full_archive_bytes));
  d.Set("checkedAt", info.checked_at);
  d.Set("message", info.message);
  return d;
}

}  // namespace zan
