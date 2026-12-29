#include "chrome/browser/ui/zan/zan_updater_bridge.h"

#include <optional>
#include <string>

#include "base/command_line.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/process/process_handle.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/lock.h"
#include "base/time/time.h"
#include "build/build_config.h"
#if defined(_WIN32)
#include <windows.h>

#include <knownfolders.h>
#include <objbase.h>
#include <shlobj.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#if BUILDFLAG(IS_MAC)
#include <CoreFoundation/CoreFoundation.h>
#include <climits>
#include <cstdlib>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <sys/wait.h>
#endif
#endif
#include "chrome/browser/ui/zan/zan_crash_config.h"
#include "chrome/common/chrome_paths.h"
#include "components/version_info/version_info.h"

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

std::string CanonicalizeMacPath(std::string_view raw) {
  const std::string_view trimmed = TrimTrailingSeparators(raw);
  if (trimmed.empty()) {
    return std::string();
  }
#if BUILDFLAG(IS_MAC)
  const std::string copy(trimmed);
  char canonical[PATH_MAX];
  if (::realpath(copy.c_str(), canonical)) {
    return std::string(TrimTrailingSeparators(canonical));
  }
#endif
  return std::string(trimmed);
}

std::string ResolveMacOriginalAppBundle(const base::FilePath& exe_dir) {
#if BUILDFLAG(IS_MAC)
  const std::string exe_dir_str = exe_dir.AsUTF8Unsafe();
  const std::string_view contents_dir = PathParent(exe_dir_str);
  const std::string_view app_bundle = PathParent(contents_dir);
  if (app_bundle.empty() || PathBasename(contents_dir) != "Contents" ||
      app_bundle.find("/AppTranslocation/") == std::string_view::npos) {
    return std::string();
  }

  using CFURLCreateFromFSFn = CFURLRef (*)(
      CFAllocatorRef, const UInt8*, CFIndex, Boolean);
  using CFURLGetFSFn = Boolean (*)(CFURLRef, Boolean, UInt8*, CFIndex);
  using CFReleaseFn = void (*)(CFTypeRef);
  using SecIsTranslocatedFn = Boolean (*)(CFURLRef, bool*, CFErrorRef*);
  using SecCreateOriginalFn = CFURLRef (*)(CFURLRef, CFErrorRef*);

  void* cf_handle = ::dlopen(
      "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
      RTLD_LAZY | RTLD_LOCAL);
  if (!cf_handle) {
    return std::string();
  }
  void* sec_handle = ::dlopen(
      "/System/Library/Frameworks/Security.framework/Security",
      RTLD_LAZY | RTLD_LOCAL);
  if (!sec_handle) {
    ::dlclose(cf_handle);
    return std::string();
  }

  auto cf_create = reinterpret_cast<CFURLCreateFromFSFn>(
      ::dlsym(cf_handle, "CFURLCreateFromFileSystemRepresentation"));
  auto cf_get_fs = reinterpret_cast<CFURLGetFSFn>(
      ::dlsym(cf_handle, "CFURLGetFileSystemRepresentation"));
  auto cf_release = reinterpret_cast<CFReleaseFn>(
      ::dlsym(cf_handle, "CFRelease"));
  auto sec_is_trans = reinterpret_cast<SecIsTranslocatedFn>(
      ::dlsym(sec_handle, "SecTranslocateIsTranslocatedURL"));
  auto sec_create_orig = reinterpret_cast<SecCreateOriginalFn>(
      ::dlsym(sec_handle, "SecTranslocateCreateOriginalPathForURL"));

  std::string raw_orig;
  if (cf_create && cf_get_fs && cf_release && sec_is_trans && sec_create_orig) {
    CFURLRef trans_url = cf_create(
        nullptr, reinterpret_cast<const UInt8*>(app_bundle.data()),
        static_cast<CFIndex>(app_bundle.size()), true);
    if (trans_url) {
      bool is_translocated = false;
      if (sec_is_trans(trans_url, &is_translocated, nullptr) &&
          is_translocated) {
        CFURLRef orig_url = sec_create_orig(trans_url, nullptr);
        if (orig_url) {
          char buf[PATH_MAX];
          if (cf_get_fs(orig_url, true, reinterpret_cast<UInt8*>(buf),
                        static_cast<CFIndex>(sizeof(buf))) &&
              buf[0] == '/') {
            raw_orig.assign(buf);
          }
          cf_release(orig_url);
        }
      }
      cf_release(trans_url);
    }
  }
  ::dlclose(sec_handle);
  ::dlclose(cf_handle);
  if (raw_orig.empty()) {
    return std::string();
  }

  char canonical[PATH_MAX];
  if (!::realpath(raw_orig.c_str(), canonical)) {
    return std::string();
  }
  const std::string resolved(TrimTrailingSeparators(canonical));
  if (!IsUsableMacOriginalBundle(resolved)) {
    return std::string();
  }
  const base::FilePath orig_fp = base::FilePath::FromUTF8Unsafe(resolved);
  if (!base::DirectoryExists(orig_fp)) {
    return std::string();
  }
  const std::string parent(PathParent(resolved));
  if (parent.empty() || ::access(parent.c_str(), W_OK | X_OK) != 0) {
    return std::string();
  }
  return resolved;
#else
  (void)exe_dir;
  return std::string();
#endif
}

std::string ConfirmedWindowsMachineRoot() {
#if defined(_WIN32)
  PWSTR pf64 = nullptr;
  if (FAILED(::SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, 0, nullptr,
                                    &pf64)) ||
      !pf64) {
    return std::string();
  }
  const base::FilePath root = base::FilePath(pf64).AppendASCII("Zan");
  ::CoTaskMemFree(pf64);
  for (const char* name : {".zan-installed", ".zan-staging"}) {
    std::string marker;
    if (base::ReadFileToStringWithMaxSize(root.AppendASCII(name), &marker,
                                          4096) &&
        HasMachineLayoutMarker(marker)) {
      return root.AsUTF8Unsafe();
    }
  }
  return std::string();
#else
  return std::string();
#endif
}

bool IsHexSHA256(std::string_view s) {
  if (s.size() != 64) {
    return false;
  }
  for (char c : s) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool IsCheckLockHeld(const base::FilePath& lock_path) {
#if defined(_WIN32)
  const std::wstring wpath = lock_path.value();
  HANDLE h = ::CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD err = ::GetLastError();
    return err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION;
  }
  OVERLAPPED ov{};
  if (::LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1,
                   0, &ov)) {
    ::UnlockFileEx(h, 0, 1, 0, &ov);
    ::CloseHandle(h);
    return false;
  }
  const DWORD err = ::GetLastError();
  ::CloseHandle(h);
  return err == ERROR_LOCK_VIOLATION;
#else
  const std::string p = lock_path.AsUTF8Unsafe();
  const int fd = ::open(p.c_str(), O_RDONLY);
  if (fd < 0) {
    return false;
  }
  if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
    ::flock(fd, LOCK_UN);
    ::close(fd);
    return false;
  }
  const bool held = (errno == EWOULDBLOCK || errno == EAGAIN);
  ::close(fd);
  return held;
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

bool IsRegularNonDirFile(const base::FilePath& path) {
  return base::PathExists(path) && !base::DirectoryExists(path);
}

bool HasRequiredMachineFiles(const base::FilePath& install_root_path,
                             const base::FilePath& app_exe) {
  return IsRegularNonDirFile(app_exe) &&
         IsRegularNonDirFile(install_root_path.AppendASCII("ZanLauncher.exe")) &&
         IsRegularNonDirFile(install_root_path.AppendASCII("zan-updater.exe")) &&
         IsRegularNonDirFile(install_root_path.AppendASCII("Uninstall.exe"));
}

#if BUILDFLAG(IS_MAC)
void OnMacChildProcessExited(void* context) {
  auto* source = static_cast<dispatch_source_t>(context);
  const pid_t pid = static_cast<pid_t>(dispatch_source_get_handle(source));
  int status = 0;
  // XNU posts NOTE_EXIT before transitioning the child to SZOMB, so a
  // non-blocking waitpid can transiently return 0. Block on the utility queue
  // until the exiting child is actually reaped (or ECHILD).
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  dispatch_source_cancel(source);
}

void OnMacChildProcessReaperCancelled(void* context) {
  dispatch_release(static_cast<dispatch_source_t>(context));
}

void ReapMacChildProcessBlocking(void* context) {
  const pid_t pid = static_cast<pid_t>(reinterpret_cast<intptr_t>(context));
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
}
#endif

void ReapChildProcessAsync(base::Process proc) {
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_CHROMEOS)
  base::EnsureProcessGetsReaped(std::move(proc));
#elif BUILDFLAG(IS_MAC)
  const pid_t pid = proc.Pid();
  if (pid <= 0) {
    return;
  }
  dispatch_queue_t queue = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
  dispatch_source_t source = dispatch_source_create(
      DISPATCH_SOURCE_TYPE_PROC, static_cast<uintptr_t>(pid),
      DISPATCH_PROC_EXIT, queue);
  if (!source) {
    dispatch_async_f(queue,
                     reinterpret_cast<void*>(static_cast<intptr_t>(pid)),
                     &ReapMacChildProcessBlocking);
    return;
  }
  dispatch_set_context(source, source);
  dispatch_source_set_event_handler_f(source, &OnMacChildProcessExited);
  dispatch_source_set_cancel_handler_f(source,
                                       &OnMacChildProcessReaperCancelled);
  dispatch_resume(source);
#else
  (void)proc;
#endif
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

const std::string& GetBundledZanVersion() {
  static const base::NoDestructor<std::string> kBundledVersion(
      ReadZanVersionMeta().version);
  return *kBundledVersion;
}

namespace {

struct ReadUpdateStatusResult {
  UpdateStatusInfo info;
  bool check_lock_held = false;
  int64_t status_age_seconds = -1;
};

ReadUpdateStatusResult ReadUpdateStatusWithMeta(
    const base::FilePath& user_data_dir,
    const base::FilePath& exe_dir,
    bool updater_known_running) {
  ReadUpdateStatusResult result;
  UpdateStatusInfo& info = result.info;
  const ResolvedUpdaterPaths paths = ResolveUpdaterPaths(
      exe_dir.AsUTF8Unsafe(), IsMacPlatform(), ConfirmedWindowsMachineRoot(),
      ResolveMacOriginalAppBundle(exe_dir));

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
    return result;
  }
  const base::FilePath updates_dir = user_data_dir.AppendASCII("updates");
  const base::FilePath status_path = updates_dir.AppendASCII("status.json");
  const bool check_running =
      updater_known_running ||
      IsCheckLockHeld(updates_dir.AppendASCII("check.lock"));
  result.check_lock_held = check_running;
  StagedAppTarget staged;
  if (IsMacPlatform()) {
    if (auto pend = ReadJsonDictFile(updates_dir.AppendASCII("pending.json"))) {
      staged.version = ReadStringField(*pend, "version");
      staged.method = ReadStringField(*pend, "method");
      staged.downloaded_bytes = ReadInt64Field(*pend, "downloadedBytes");
      staged.full_archive_bytes = ReadInt64Field(*pend, "fullArchiveBytes");
      const std::string staged_path = ReadStringField(*pend, "stagedPath");
      const std::string pending_install_path =
          ReadStringField(*pend, "installPath");
      const bool install_matches = MacPendingMatchesInstallRoot(
          CanonicalizeMacPath(pending_install_path),
          CanonicalizeMacPath(paths.install_root));
      const bool staged_present =
          !staged_path.empty() &&
          base::PathExists(base::FilePath::FromUTF8Unsafe(staged_path));
      staged.valid =
          !staged.version.empty() && staged_present && install_matches;
    }
  } else if (paths.is_machine_install) {
    StagedAppTarget pending_target;
    if (auto pend = ReadJsonDictFile(updates_dir.AppendASCII("pending.json"))) {
      pending_target.version = ReadStringField(*pend, "version");
      pending_target.method = ReadStringField(*pend, "method");
      pending_target.downloaded_bytes =
          ReadInt64Field(*pend, "downloadedBytes");
      pending_target.full_archive_bytes =
          ReadInt64Field(*pend, "fullArchiveBytes");
      const std::string staged_str = ReadStringField(*pend, "stagedPath");
      const std::string env_str = ReadStringField(*pend, "envelopePath");
      const std::string sha = ReadStringField(*pend, "installerSha256");
      const base::FilePath staged_dir = updates_dir.AppendASCII("staged");
      const base::FilePath staged_file =
          base::FilePath::FromUTF8Unsafe(staged_str);
      const base::FilePath env_file = base::FilePath::FromUTF8Unsafe(env_str);
      const bool paths_ok = !staged_str.empty() && !env_str.empty() &&
                            staged_dir.IsParent(staged_file) &&
                            staged_dir.IsParent(env_file) &&
                            base::PathExists(staged_file) &&
                            base::PathExists(env_file);
      pending_target.valid = !pending_target.version.empty() &&
                             pending_target.method == "installer" &&
                             pending_target.downloaded_bytes > 0 &&
                             IsHexSHA256(sha) && paths_ok;
      pending_target.resume = pend->FindBool("resume").value_or(false);
    }
    if (IsApplicableMachinePendingTarget(bundle_version, pending_target)) {
      staged = std::move(pending_target);
    } else if (!paths.install_root.empty()) {
      const base::FilePath install_root_path =
          base::FilePath::FromUTF8Unsafe(paths.install_root);
      const base::FilePath staging_marker =
          install_root_path.AppendASCII(".zan-staging");
      const bool staging_before = base::PathExists(staging_marker);
      MachineInstalledMarker marker;
      std::string app_ver;
      bool app_complete = false;
      std::string cur_ver;
      std::string cur_app_dir;
      bool cur_complete = false;
      if (!staging_before) {
        std::string marker_raw;
        if (base::ReadFileToStringWithMaxSize(
                install_root_path.AppendASCII(".zan-installed"), &marker_raw,
                4096)) {
          marker = ParseMachineInstalledMarker(marker_raw);
        }
        if (marker.layout == MachineInstallLayout::kApplicationV1) {
          const base::FilePath app_dir_path =
              install_root_path.AppendASCII("Application");
          if (auto app_ver_dict = ReadJsonDictFile(
                  app_dir_path.AppendASCII("zan-version.json"))) {
            app_ver = ReadStringField(*app_ver_dict, "version");
            app_complete = HasRequiredMachineFiles(
                install_root_path, app_dir_path.AppendASCII("chrome.exe"));
          }
        } else {
          if (auto cur = ReadJsonDictFile(
                  install_root_path.AppendASCII("current.json"))) {
            cur_ver = ReadStringField(*cur, "version");
            cur_app_dir = ReadStringField(*cur, "appDir");
            const bool safe_cur_dir =
                !cur_app_dir.empty() && cur_app_dir.starts_with("app-") &&
                cur_app_dir.find('/') == std::string::npos &&
                cur_app_dir.find('\\') == std::string::npos &&
                cur_app_dir.find("..") == std::string::npos;
            if (safe_cur_dir) {
              cur_complete = HasRequiredMachineFiles(
                  install_root_path,
                  install_root_path.AppendASCII(cur_app_dir)
                      .AppendASCII("chrome.exe"));
            }
          }
        }
      }
      const bool staging_exists =
          staging_before || base::PathExists(staging_marker);
      staged = SelectMachineStagedTarget(
          bundle_version, pending_target, staging_exists, marker, app_ver,
          app_complete, cur_ver, cur_app_dir, cur_complete);
    }
  } else if (!paths.install_root.empty()) {
    const base::FilePath install_root_path =
        base::FilePath::FromUTF8Unsafe(paths.install_root);
    const base::FilePath current_ptr =
        install_root_path.AppendASCII("current.json");
    if (auto cur = ReadJsonDictFile(current_ptr)) {
      staged.version = ReadStringField(*cur, "version");
      std::string app_dir = ReadStringField(*cur, "appDir");
      if (app_dir.empty() && !staged.version.empty()) {
        app_dir = "app-" + staged.version;
      }
      const bool safe_dir = !app_dir.empty() && app_dir.starts_with("app-") &&
                            app_dir.find('/') == std::string::npos &&
                            app_dir.find('\\') == std::string::npos &&
                            app_dir.find("..") == std::string::npos;
      const base::FilePath target_exe =
          safe_dir
              ? install_root_path.AppendASCII(app_dir).AppendASCII("chrome.exe")
              : base::FilePath();
      staged.valid = !staged.version.empty() && safe_dir &&
                     IsRegularNonDirFile(target_exe);
    }
  }
  int64_t status_age_seconds = -1;
  if (auto st = ReadJsonDictFile(status_path)) {
    base::File::Info status_file;
    if (base::GetFileInfo(status_path, &status_file)) {
      const base::TimeDelta age =
          base::Time::Now() - status_file.last_modified;
      status_age_seconds = age.is_negative() ? 0 : age.InSeconds();
    }
    info.state = NormalizeUpdateState(ReadStringField(*st, "state"));
    const std::string st_cur = ReadStringField(*st, "currentVersion");
    if (info.current_version.empty() && !st_cur.empty()) {
      info.current_version = st_cur;
    }
    info.available_version = ReadStringField(*st, "availableVersion");
    info.layer = NormalizeUpdateLayer(ReadStringField(*st, "layer"));
    info.downloaded_bytes = ReadInt64Field(*st, "downloadedBytes");
    info.full_archive_bytes = ReadInt64Field(*st, "fullArchiveBytes");
    info.total_bytes = ReadInt64Field(*st, "totalBytes");
    info.checked_at = ReadStringField(*st, "checkedAt");
    info.message = ReadStringField(*st, "message");
    info.source = ReadStringField(*st, "source");
  }
  result.status_age_seconds = status_age_seconds;
  UpdateStatusInfo reconciled = ReconcileUpdateStatus(
      bundle_version, std::move(info), staged, IsMacPlatform(), check_running);
  if (check_running) {
    // A running updater's progress is never aged out: a download may pause for
    // minutes and go on, an install may take long on a slow disk.
    ApplyUpdateCheckLockHeld(reconciled);
  } else {
    SettleStaleUpdateProgress(reconciled, status_age_seconds);
  }
  result.info = std::move(reconciled);
  return result;
}

UpdateStatusInfo ReadUpdateStatus(const base::FilePath& user_data_dir,
                                  const base::FilePath& exe_dir,
                                  bool updater_known_running) {
  return ReadUpdateStatusWithMeta(user_data_dir, exe_dir, updater_known_running)
      .info;
}

}  // namespace

UpdateStatusInfo ReadUpdateStatusBlocking(const base::FilePath& user_data_dir,
                                          const base::FilePath& exe_dir) {
  return ReadUpdateStatus(user_data_dir, exe_dir,
                          /*updater_known_running=*/false);
}

UpdateStatusInfo ReadInFlightUpdateStatusBlocking(
    const base::FilePath& user_data_dir,
    const base::FilePath& exe_dir) {
  return ReadUpdateStatus(user_data_dir, exe_dir,
                          /*updater_known_running=*/true);
}

UpdateStatusInfo RunCheckForUpdatesBlocking(const base::FilePath& user_data_dir,
                                            const base::FilePath& exe_dir) {
  UpdateStatusInfo fallback = ReadUpdateStatusBlocking(user_data_dir, exe_dir);
  const ResolvedUpdaterPaths paths = ResolveUpdaterPaths(
      exe_dir.AsUTF8Unsafe(), IsMacPlatform(), ConfirmedWindowsMachineRoot(),
      ResolveMacOriginalAppBundle(exe_dir));
  const base::FilePath updater_path =
      base::FilePath::FromUTF8Unsafe(paths.updater_exe);
  if (paths.updater_exe.empty() || !base::PathExists(updater_path)) {
    fallback.state = "unsupported";
    fallback.message =
        "Automatic updates are available in packaged Zan builds.";
    fallback.source.clear();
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
  if (!paths.running_bundle_dir.empty()) {
    cmd.AppendArg("--running-bundle-dir");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.running_bundle_dir));
  }
  if (!paths.version_file.empty()) {
    cmd.AppendArg("--version-file");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.version_file));
  }

  base::LaunchOptions opts;
#if BUILDFLAG(IS_WIN)
  opts.start_hidden = true;
  if (paths.is_machine_install && !paths.install_root.empty()) {
    opts.current_directory = base::FilePath::FromUTF8Unsafe(paths.install_root);
  }
#endif
  base::Process proc = base::LaunchProcess(cmd, opts);
  if (!proc.IsValid()) {
    if (fallback.state != "ready") {
      fallback.state = "error";
    }
    fallback.message = "Unable to launch zan-updater.";
    fallback.source.clear();
    return fallback;
  }
  int exit_code = 0;
  if (!proc.WaitForExitWithTimeout(kUpdateCheckTimeout, &exit_code)) {
    proc.Terminate(1, false);
    UpdateStatusInfo timed_out =
        ReadUpdateStatusBlocking(user_data_dir, exe_dir);
    if (timed_out.state != "ready") {
      timed_out.state = "error";
    }
    timed_out.message = "Update check timed out.";
    timed_out.source.clear();
    return timed_out;
  }

  UpdateStatusInfo updated = ReadUpdateStatusBlocking(user_data_dir, exe_dir);
  if (exit_code != 0 && updated.state != "ready" && updated.state != "error" &&
      updated.state != "checking") {
    updated.state = "error";
    if (updated.message.empty()) {
      updated.message = "Update check failed.";
    }
    updated.source.clear();
  }
  return updated;
}

bool LaunchBackgroundUpdateCheckIfDue(const base::FilePath& user_data_dir,
                                      const base::FilePath& exe_dir) {
  if (user_data_dir.empty()) {
    return false;
  }
  const ResolvedUpdaterPaths paths = ResolveUpdaterPaths(
      exe_dir.AsUTF8Unsafe(), IsMacPlatform(), ConfirmedWindowsMachineRoot(),
      ResolveMacOriginalAppBundle(exe_dir));
  const base::FilePath updater_path =
      base::FilePath::FromUTF8Unsafe(paths.updater_exe);
  if (paths.updater_exe.empty() || !base::PathExists(updater_path)) {
    return false;
  }

  const ReadUpdateStatusResult meta = ReadUpdateStatusWithMeta(
      user_data_dir, exe_dir, /*updater_known_running=*/false);
  const int64_t now_epoch_sec =
      (base::Time::Now() - base::Time::UnixEpoch()).InSeconds();

  {
    static base::NoDestructor<base::Lock> g_bg_check_lock;
    static int64_t g_last_spawn_mono_sec = -1;
    static int g_consecutive_error_spawns = 0;
    base::AutoLock lock(*g_bg_check_lock);
    g_consecutive_error_spawns = NextBackgroundErrorSpawns(
        meta.info.state, g_consecutive_error_spawns, /*spawned=*/false);
    const int64_t now_mono_sec =
        (base::TimeTicks::Now() - base::TimeTicks()).InSeconds();
    if (!ShouldTriggerBackgroundUpdateCheck(
            meta.info, meta.check_lock_held, now_epoch_sec,
            meta.status_age_seconds, g_last_spawn_mono_sec, now_mono_sec,
            g_consecutive_error_spawns)) {
      return false;
    }
    g_last_spawn_mono_sec = now_mono_sec;
    g_consecutive_error_spawns = NextBackgroundErrorSpawns(
        meta.info.state, g_consecutive_error_spawns, /*spawned=*/true);
  }

  base::CommandLine cmd(updater_path);
  cmd.AppendArg("check");
  cmd.AppendArg("--min-interval");
  cmd.AppendArg("4h");
  cmd.AppendArg("--user-data-dir");
  cmd.AppendArgPath(user_data_dir);
  if (!paths.bundle_dir.empty()) {
    cmd.AppendArg("--bundle-dir");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.bundle_dir));
  }
  if (!paths.install_root.empty()) {
    cmd.AppendArg("--install-root");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.install_root));
  }
  if (!paths.running_bundle_dir.empty()) {
    cmd.AppendArg("--running-bundle-dir");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.running_bundle_dir));
  }
  if (!paths.version_file.empty()) {
    cmd.AppendArg("--version-file");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.version_file));
  }
#if BUILDFLAG(IS_MAC)
  cmd.AppendArg("--watch-pid");
  cmd.AppendArg(base::NumberToString(base::GetCurrentProcId()));
#endif

  base::LaunchOptions opts;
#if BUILDFLAG(IS_MAC)
  opts.new_process_group = true;
#elif BUILDFLAG(IS_WIN)
  opts.start_hidden = true;
  if (paths.is_machine_install && !paths.install_root.empty()) {
    opts.current_directory = base::FilePath::FromUTF8Unsafe(paths.install_root);
  }
#endif
  base::Process proc = base::LaunchProcess(cmd, opts);
  if (!proc.IsValid()) {
    LOG(WARNING) << "[zan-updater] failed to spawn background update check";
    return false;
  }
  ReapChildProcessAsync(std::move(proc));
  return true;
}

bool LaunchUpdaterRelaunch(const base::FilePath& user_data_dir,
                           const base::FilePath& exe_dir) {
  const ResolvedUpdaterPaths paths = ResolveUpdaterPaths(
      exe_dir.AsUTF8Unsafe(), IsMacPlatform(), ConfirmedWindowsMachineRoot(),
      ResolveMacOriginalAppBundle(exe_dir));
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
  if (!paths.running_bundle_dir.empty()) {
    cmd.AppendArg("--running-bundle-dir");
    cmd.AppendArgPath(base::FilePath::FromUTF8Unsafe(paths.running_bundle_dir));
  }

  base::LaunchOptions opts;
#if BUILDFLAG(IS_MAC)
  opts.new_process_group = true;
#elif BUILDFLAG(IS_WIN)
  opts.start_hidden = true;
  if (paths.is_machine_install && !paths.install_root.empty()) {
    // Keep the low-privilege relaunch helper's CWD outside Application\ so it
    // never holds a directory lock while elevated Setup renames Application\.
    opts.current_directory = base::FilePath::FromUTF8Unsafe(paths.install_root);
  }
#endif
  base::Process proc = base::LaunchProcess(cmd, opts);
  if (!proc.IsValid()) {
    LOG(WARNING) << "[zan-updater] failed to spawn relaunch helper";
    return false;
  }
  ReapChildProcessAsync(std::move(proc));
  return true;
}

base::DictValue UpdateStatusToDict(const UpdateStatusInfo& info) {
  base::DictValue d;
  d.Set("state", info.state);
  d.Set("currentVersion", info.current_version);
  d.Set("chromiumVersion", std::string(version_info::GetVersionNumber()));
  d.Set("availableVersion", info.available_version);
  d.Set("layer", info.layer);
  d.Set("downloadedBytes", static_cast<double>(info.downloaded_bytes));
  d.Set("fullArchiveBytes", static_cast<double>(info.full_archive_bytes));
  d.Set("totalBytes", static_cast<double>(info.total_bytes));
  d.Set("savingsPercent",
        ComputeUpdateSavingsPercent(info.downloaded_bytes,
                                    info.full_archive_bytes));
  d.Set("checkedAt", info.checked_at);
  d.Set("message", info.message);
  d.Set("source", info.source);
  return d;
}

}  // namespace zan
