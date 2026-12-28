#include "chrome/browser/ui/zan/zan_arc_import_open_tabs.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/thread_pool.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"
#include "chrome/browser/ui/zan/zan_arc_import_open_tabs_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace zan {

struct ZanArcImport::OpenTabsReadData {
  arc::OpenTabsStatus status = arc::OpenTabsStatus::kMissing;
  std::vector<arc::OpenTab> tabs;
  bool source_running = false;
};

namespace {

// Existence-only check for any `Session_<digits>` regular file in `dir` (never follows symlinks).
// Returns: 1 found, 0 missing/empty, -1 access denied, -2 other error.
int ProbeSessionDir(const base::FilePath& dir, std::vector<std::string>* names_out = nullptr) {
  if (dir.empty() || base::IsLink(dir)) return 0;
  if (!base::DirectoryExists(dir)) {
    base::File probe(dir, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (!probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) return -1;
    return 0;
  }
  base::FileEnumerator it(dir, /*recursive=*/false, base::FileEnumerator::FILES,
                          base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                          base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  bool found = false;
  for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
    if (base::IsLink(p)) continue;
    const std::string name = p.BaseName().AsUTF8Unsafe();
    uint64_t ts = 0;
    if (arc::IsSessionFileName(name, ts)) {
      found = true;
      if (names_out) {
        names_out->push_back(name);
      } else {
        return 1;
      }
    }
  }
  const base::File::Error err = it.GetError();
  if (!found && err == base::File::FILE_ERROR_ACCESS_DENIED) return -1;
  if (!found && err != base::File::FILE_OK && err != base::File::FILE_ERROR_NOT_FOUND) return -2;
  return found ? 1 : 0;
}

// Existence-only check for a single regular file (no symlink).
// Returns: 1 exists, 0 missing, -1 access denied, -2 other error.
int ProbeRegularFile(const base::FilePath& path) {
  if (path.empty() || base::IsLink(path)) return 0;
  base::File probe(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid()) {
    const base::File::Error err = probe.error_details();
    if (err == base::File::FILE_ERROR_NOT_FOUND) return 0;
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) return -1;
    return -2;
  }
  base::File::Info info;
  if (!probe.GetInfo(&info) || info.is_directory) return -2;
  return 1;
}

bool HasChromiumLockFile(const base::FilePath& user_data) {
#if BUILDFLAG(IS_WIN)
  return base::PathExists(user_data.Append(FILE_PATH_LITERAL("lockfile")));
#else
  // On POSIX Chromium creates `SingletonLock` as a symlink whose target encodes `host-pid`.
  const base::FilePath lock = user_data.Append(FILE_PATH_LITERAL("SingletonLock"));
  return base::IsLink(lock) || base::PathExists(lock);
#endif
}

bool HasFirefoxLockFile(const base::FilePath& profile_path) {
#if BUILDFLAG(IS_WIN)
  return base::PathExists(profile_path.Append(FILE_PATH_LITERAL("parent.lock")));
#else
  return base::PathExists(profile_path.Append(FILE_PATH_LITERAL(".parentlock"))) ||
         base::IsLink(profile_path.Append(FILE_PATH_LITERAL("lock")));
#endif
}

// Reads a single regular file (no symlink) up to `max_bytes`.
arc::OpenTabsStatus ReadCappedFile(const base::FilePath& path,
                                   size_t max_bytes,
                                   bool running_hint,
                                   std::string& out) {
  out.clear();
  if (path.empty() || base::IsLink(path)) return arc::OpenTabsStatus::kMissing;
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) {
    const base::File::Error err = f.error_details();
    if (err == base::File::FILE_ERROR_NOT_FOUND) return arc::OpenTabsStatus::kMissing;
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) return arc::OpenTabsStatus::kPermissionDenied;
    return running_hint ? arc::OpenTabsStatus::kRunningIncomplete : arc::OpenTabsStatus::kReadFailed;
  }
  base::File::Info info;
  if (!f.GetInfo(&info) || info.is_directory || info.size < 0) {
    return running_hint ? arc::OpenTabsStatus::kRunningIncomplete : arc::OpenTabsStatus::kReadFailed;
  }
  if (static_cast<size_t>(info.size) > max_bytes) {
    return arc::OpenTabsStatus::kReadFailed;
  }
  f.Close();
  if (!base::ReadFileToStringWithMaxSize(path, &out, max_bytes)) {
    return running_hint ? arc::OpenTabsStatus::kRunningIncomplete : arc::OpenTabsStatus::kReadFailed;
  }
  return arc::OpenTabsStatus::kOk;
}

std::unique_ptr<ZanArcImport::OpenTabsReadData> ReadFirefoxOpenTabs(const base::FilePath& root,
                                                                    const std::string& profile_dir,
                                                                    bool is_zen) {
  auto out = std::make_unique<ZanArcImport::OpenTabsReadData>();
  const base::FilePath profile_path = ResolveFirefoxProfileDir(root, profile_dir);
  if (profile_path.empty() || base::IsLink(profile_path)) return out;
  out->source_running = HasFirefoxLockFile(profile_path);

  const base::FilePath primary = profile_path.Append(FILE_PATH_LITERAL("sessionstore.jsonlz4"));
  const base::FilePath backups_dir = profile_path.Append(FILE_PATH_LITERAL("sessionstore-backups"));
  const base::FilePath fallback =
      base::IsLink(backups_dir) ? base::FilePath() : backups_dir.Append(FILE_PATH_LITERAL("recovery.jsonlz4"));
  const base::FilePath zen_file = is_zen ? profile_path.Append(FILE_PATH_LITERAL("zen-sessions.jsonlz4"))
                                         : base::FilePath();

  std::string raw;
  arc::OpenTabsStatus st = ReadCappedFile(primary, arc::kMaxSessionFileBytes, out->source_running, raw);
  if (st == arc::OpenTabsStatus::kMissing && !fallback.empty()) {
    st = ReadCappedFile(fallback, arc::kMaxSessionFileBytes, out->source_running, raw);
  }
  if (st == arc::OpenTabsStatus::kMissing && !zen_file.empty()) {
    st = ReadCappedFile(zen_file, arc::kMaxSessionFileBytes, out->source_running, raw);
  }
  if (st != arc::OpenTabsStatus::kOk) {
    out->status = st;
    return out;
  }
  std::string json_text;
  st = arc::DecompressOpenTabsMozLz4(raw, json_text, arc::kMaxMozLz4OutputBytes, out->source_running);
  if (st != arc::OpenTabsStatus::kOk) {
    out->status = st;
    return out;
  }
  const std::optional<arc::Json> parsed = DecodeArcJson(json_text);
  if (!parsed) {
    out->status = out->source_running ? arc::OpenTabsStatus::kRunningIncomplete : arc::OpenTabsStatus::kReadFailed;
    return out;
  }
  arc::OpenTabsParseResult res = arc::ParseFirefoxSessionJson(*parsed, is_zen);
  out->status = res.status;
  out->tabs = std::move(res.tabs);
  return out;
}

std::unique_ptr<ZanArcImport::OpenTabsReadData> ReadChromiumOpenTabs(const arc::BrowserSource& source,
                                                                     const base::FilePath& root,
                                                                     const std::string& profile_dir) {
  auto out = std::make_unique<ZanArcImport::OpenTabsReadData>();
  const base::FilePath user_data = SourceUserDataDir(source, root);
  const base::FilePath profile_path = SourceProfilePath(user_data, profile_dir);
  if (user_data.empty() || profile_path.empty() || base::IsLink(user_data) || base::IsLink(profile_path)) return out;
  out->source_running = HasChromiumLockFile(user_data);

  const base::FilePath sessions_dir = profile_path.Append(FILE_PATH_LITERAL("Sessions"));
  std::vector<std::string> names;
  const int probe = ProbeSessionDir(sessions_dir, &names);
  if (probe == -1) {
    out->status = arc::OpenTabsStatus::kPermissionDenied;
    return out;
  }
  const std::optional<std::string> latest = arc::PickLatestSessionFile(names);
  if (!latest) {
    const base::FilePath enc_dir = profile_path.Append(FILE_PATH_LITERAL("Sessions_Encrypted"));
    const int enc_probe = ProbeSessionDir(enc_dir);
    if (enc_probe == 1) {
      out->status = arc::OpenTabsStatus::kEncrypted;
    } else if (enc_probe == -1) {
      out->status = arc::OpenTabsStatus::kPermissionDenied;
    } else if (probe == -2) {
      out->status = out->source_running ? arc::OpenTabsStatus::kRunningIncomplete : arc::OpenTabsStatus::kReadFailed;
    } else {
      out->status = arc::OpenTabsStatus::kMissing;
    }
    return out;
  }

  std::string raw;
  const base::FilePath file = sessions_dir.AppendASCII(*latest);
  const arc::OpenTabsStatus st = ReadCappedFile(file, arc::kMaxSessionFileBytes, out->source_running, raw);
  if (st != arc::OpenTabsStatus::kOk) {
    out->status = st;
    return out;
  }
  arc::OpenTabsParseResult res = arc::ParseChromiumSession(raw, out->source_running);
  out->status = res.status;
  out->tabs = std::move(res.tabs);
  return out;
}

}  // namespace

OpenTabsScanSummary ProbeOpenTabs(const arc::BrowserSource& source,
                                  const base::FilePath& root,
                                  const std::string& profile_dir) {
  OpenTabsScanSummary out;
  if (source.has_arc_proprietary || root.empty() || base::IsLink(root)) return out;
  if (arc::IsFirefoxFamily(source)) {
    const base::FilePath profile_path = ResolveFirefoxProfileDir(root, profile_dir);
    if (profile_path.empty() || base::IsLink(profile_path)) return out;
    const int p1 = ProbeRegularFile(profile_path.Append(FILE_PATH_LITERAL("sessionstore.jsonlz4")));
    if (p1 == 1) {
      out.available = true;
      return out;
    }
    const base::FilePath backups = profile_path.Append(FILE_PATH_LITERAL("sessionstore-backups"));
    const int p2 = base::IsLink(backups) ? 0 : ProbeRegularFile(backups.Append(FILE_PATH_LITERAL("recovery.jsonlz4")));
    if (p2 == 1) {
      out.available = true;
      return out;
    }
    const int p3 = source.id == "zen"
                       ? ProbeRegularFile(profile_path.Append(FILE_PATH_LITERAL("zen-sessions.jsonlz4")))
                       : 0;
    if (p3 == 1) {
      out.available = true;
      return out;
    }
    if (p1 == -1 || p2 == -1 || p3 == -1) out.error = "open_tabs_permission_denied";
    return out;
  }

  const base::FilePath user_data = SourceUserDataDir(source, root);
  const base::FilePath profile_path = SourceProfilePath(user_data, profile_dir);
  if (user_data.empty() || profile_path.empty() || base::IsLink(user_data) || base::IsLink(profile_path)) return out;
  const int p = ProbeSessionDir(profile_path.Append(FILE_PATH_LITERAL("Sessions")));
  if (p == 1) {
    out.available = true;
    return out;
  }
  if (p == -1) {
    out.error = "open_tabs_permission_denied";
    return out;
  }
  const int enc = ProbeSessionDir(profile_path.Append(FILE_PATH_LITERAL("Sessions_Encrypted")));
  if (enc == 1) {
    out.error = "open_tabs_encrypted";
  } else if (enc == -1) {
    out.error = "open_tabs_permission_denied";
  }
  return out;
}

std::unique_ptr<ZanArcImport::OpenTabsReadData> ReadOpenTabs(const arc::BrowserSource* source,
                                                             base::FilePath root,
                                                             std::string profile_dir) {
  if (!source || source->has_arc_proprietary || root.empty() || base::IsLink(root)) {
    return std::make_unique<ZanArcImport::OpenTabsReadData>();
  }
  if (arc::IsFirefoxFamily(*source)) return ReadFirefoxOpenTabs(root, profile_dir, source->id == "zen");
  return ReadChromiumOpenTabs(*source, root, profile_dir);
}

void ZanArcImport::OpenTabs() {
  if (!open_tabs_) return FinishRun();
  if (!core_error_.empty()) {
    open_tabs_result_.Set("openTabsError", core_error_);
    return OpenTabsDone("error", 0, core_error_);
  }
  if (!run_profile_ || run_profile_->ShutdownStarted() || run_profile_->IsOffTheRecord()) {
    open_tabs_result_.Set("openTabsError", "profile_not_ready");
    return OpenTabsDone("error", 0, "profile_not_ready");
  }
  if (!run_open_tabs_writer_) {
    open_tabs_result_.Set("openTabsError", "open_tabs_unavailable");
    return OpenTabsDone("error", 0, "open_tabs_unavailable");
  }
  SetProgress("openTabs", "running");
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&ReadOpenTabs, run_source_.get(), run_root_, run_profile_dir_),
          base::BindOnce(&ZanArcImport::OpenTabsRead, weak_factory_.GetWeakPtr()))) {
    open_tabs_result_.Set("openTabsError", "open_tabs_unavailable");
    OpenTabsDone("error", 0, "open_tabs_unavailable");
  }
}

void ZanArcImport::OpenTabsRead(std::unique_ptr<OpenTabsReadData> data) {
  if (!run_profile_ || run_profile_->ShutdownStarted() || run_profile_->IsOffTheRecord() || !run_open_tabs_writer_) {
    open_tabs_result_.Set("openTabsError", "profile_not_ready");
    return OpenTabsDone("error", 0, "profile_not_ready");
  }
  if (!data) {
    open_tabs_result_.Set("openTabsError", "open_tabs_read_failed");
    return OpenTabsDone("error", 0, "open_tabs_read_failed");
  }
  if (data->tabs.empty()) {
    const arc::OpenTabsSummary sum = arc::SummarizeOpenTabs(data->status, 0, 0);
    if (!sum.error.empty()) open_tabs_result_.Set("openTabsError", sum.error);
    return OpenTabsDone(sum.status, sum.count, sum.error);
  }
  const arc::OpenTabsWriteResult written = std::move(run_open_tabs_writer_).Run(data->tabs);
  if (!written.error.empty()) {
    open_tabs_result_.Set("openTabsError", written.error);
    return OpenTabsDone("error", 0, written.error);
  }
  open_tabs_result_.Set("openTabsPinned", written.pinned);
  open_tabs_result_.Set("openTabsSkipped", written.skipped_existing);
  open_tabs_result_.Set("openTabsTruncated", written.truncated);
  const arc::OpenTabsSummary sum = arc::SummarizeOpenTabs(data->status, written.opened, written.skipped_existing);
  if (!sum.error.empty()) open_tabs_result_.Set("openTabsError", sum.error);
  OpenTabsDone(sum.status, sum.count, sum.error);
}

void ZanArcImport::OpenTabsDone(std::string status, int count, std::string error) {
  run_open_tabs_writer_.Reset();
  SetProgress("openTabs", status.c_str(), count, error);
  FinishRun();
}

}  // namespace zan
