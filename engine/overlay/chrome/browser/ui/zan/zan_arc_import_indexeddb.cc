#include "chrome/browser/ui/zan/zan_arc_import_indexeddb.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/feature_list.h"
#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_indexeddb_policy.h"
#include "components/version_info/version_info.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/common/content_features.h"

namespace zan {

namespace {

// Same profile selection rule as Cookies and localStorage: Arc without explicit profile reads "Default" only.
std::string IndexedDbProfileDir(const arc::BrowserSource& source, const std::string& profile_dir) {
  if (!profile_dir.empty()) return profile_dir;
  if (source.has_arc_proprietary || !source.allow_root_profile) return "Default";
  return "";
}

base::FilePath IndexedDbDirPath(const base::FilePath& profile_path) {
  return profile_path.Append(FILE_PATH_LITERAL("IndexedDB"));
}

// Rejects any symlink in the directory chain up to user_data.
bool HasSymlinkAncestor(const base::FilePath& idb_dir) {
  for (const base::FilePath& p : {idb_dir, idb_dir.DirName(), idb_dir.DirName().DirName()}) {
    if (!p.empty() && base::IsLink(p)) return true;
  }
  return false;
}

arc::IndexedDbStatus ProbeIndexedDbDir(const base::FilePath& idb_dir, bool& has_entries) {
  has_entries = false;
  if (HasSymlinkAncestor(idb_dir)) return arc::IndexedDbStatus::kReadFailed;
  if (!base::DirectoryExists(idb_dir)) {
    base::File probe(idb_dir, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (!probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) {
      return arc::IndexedDbStatus::kPermissionDenied;
    }
    return base::PathExists(idb_dir) ? arc::IndexedDbStatus::kReadFailed : arc::IndexedDbStatus::kMissing;
  }
  base::FileEnumerator it(idb_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                          base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                          base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
    if (base::IsLink(p)) continue;
    const std::string name = p.BaseName().AsUTF8Unsafe();
    if (arc::IsIndexedDbTempName(name)) continue;
    has_entries = true;
    return arc::IndexedDbStatus::kOk;
  }
  const base::File::Error err = it.GetError();
  if (err == base::File::FILE_ERROR_ACCESS_DENIED) return arc::IndexedDbStatus::kPermissionDenied;
  if (err == base::File::FILE_ERROR_NOT_FOUND) return arc::IndexedDbStatus::kMissing;
  if (err != base::File::FILE_OK) return arc::IndexedDbStatus::kReadFailed;
  return arc::IndexedDbStatus::kMissing;
}

using TreeSnapshot = std::map<base::FilePath::StringType, std::pair<int64_t, base::Time>>;

// Recursively snapshots regular files under `root_dir`, rejecting symlinks and skipping `LOCK`.
TreeScanStatus SnapshotDirTree(const base::FilePath& root_dir,
                               TreeSnapshot& out,
                               size_t& total_bytes,
                               bool& has_sqlite_db_file,
                               size_t max_files,
                               size_t max_bytes) {
  out.clear();
  total_bytes = 0;
  has_sqlite_db_file = false;
  if (base::IsLink(root_dir) || !base::DirectoryExists(root_dir)) return TreeScanStatus::kError;

  base::FileEnumerator it(root_dir, /*recursive=*/true,
                          base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES,
                          base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                          base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
    if (base::IsLink(p)) return TreeScanStatus::kError;
    const base::FileEnumerator::FileInfo fi = it.GetInfo();
    if (fi.IsDirectory()) continue;
    const base::FilePath::StringType base_name = p.BaseName().value();
    if (base_name == FILE_PATH_LITERAL("LOCK")) continue;
    if (p.DirName() == root_dir && arc::IsSqliteIndexedDbFile(p.BaseName().AsUTF8Unsafe())) {
      has_sqlite_db_file = true;
    }
    const int64_t sz = fi.GetSize();
    if (sz < 0) return TreeScanStatus::kError;
    if (out.size() >= max_files || static_cast<size_t>(sz) > max_bytes - total_bytes) {
      return TreeScanStatus::kOverLimit;
    }
    base::FilePath rel;
    if (!root_dir.AppendRelativePath(p, &rel) || rel.IsAbsolute() || rel.ReferencesParent()) {
      return TreeScanStatus::kError;
    }
    total_bytes += static_cast<size_t>(sz);
    out.emplace(rel.value(), std::pair(sz, fi.GetLastModifiedTime()));
  }
  if (it.GetError() != base::File::FILE_OK) return TreeScanStatus::kError;
  return TreeScanStatus::kOk;
}

// Copies a single directory into `dst_dir` (same filesystem as target), verifying the source tree
// did not change during copy (source browser running). Returns kOk, kChanged, or kFailed.
DirCopyResult CopyTreeDir(const base::FilePath& src_dir,
                          const base::FilePath& dst_dir,
                          size_t max_files,
                          size_t max_bytes) {
  TreeSnapshot before;
  size_t total_bytes = 0;
  bool dummy_sq = false;
  if (SnapshotDirTree(src_dir, before, total_bytes, dummy_sq, max_files, max_bytes) != TreeScanStatus::kOk ||
      before.empty()) {
    return DirCopyResult::kFailed;
  }
  if (!base::CreateDirectory(dst_dir)) return DirCopyResult::kFailed;
#if BUILDFLAG(IS_POSIX)
  if (!base::SetPosixFilePermissions(dst_dir, 0700)) return DirCopyResult::kFailed;
#endif
  for (const auto& [rel_str, stamp] : before) {
    const base::FilePath src = src_dir.Append(rel_str);
    const base::FilePath dst = dst_dir.Append(rel_str);
    const base::FilePath parent = dst.DirName();
    if (parent != dst_dir && !base::CreateDirectory(parent)) return DirCopyResult::kFailed;
    if (!base::CopyFile(src, dst) || base::GetFileSize(dst) != stamp.first) return DirCopyResult::kFailed;
#if BUILDFLAG(IS_POSIX)
    if (!base::SetPosixFilePermissions(dst, 0600)) return DirCopyResult::kFailed;
#endif
  }
  TreeSnapshot after;
  size_t after_bytes = 0;
  if (SnapshotDirTree(src_dir, after, after_bytes, dummy_sq, max_files, max_bytes) != TreeScanStatus::kOk ||
      before != after) {
    return DirCopyResult::kChanged;
  }
  return DirCopyResult::kOk;
}

int CountNonDefaultIndexedDbBuckets(const base::FilePath& profile_path) {
  const base::FilePath web_storage = profile_path.Append(FILE_PATH_LITERAL("WebStorage"));
  if (base::IsLink(web_storage) || !base::DirectoryExists(web_storage)) return 0;
  int count = 0;
  base::FileEnumerator it(web_storage, /*recursive=*/false, base::FileEnumerator::DIRECTORIES);
  for (base::FilePath bucket_dir = it.Next(); !bucket_dir.empty(); bucket_dir = it.Next()) {
    if (base::IsLink(bucket_dir)) continue;
    const base::FilePath idb = bucket_dir.Append(FILE_PATH_LITERAL("IndexedDB"));
    if (!base::IsLink(idb) && base::DirectoryExists(idb)) ++count;
  }
  return count;
}

}  // namespace

TreeScanStatus ScanImportDirTree(const base::FilePath& root_dir,
                                 size_t max_files,
                                 size_t max_bytes,
                                 size_t& file_count_out,
                                 size_t& total_bytes_out,
                                 bool& has_sqlite_db_file_out) {
  TreeSnapshot snap;
  total_bytes_out = 0;
  has_sqlite_db_file_out = false;
  const TreeScanStatus st = SnapshotDirTree(root_dir, snap, total_bytes_out, has_sqlite_db_file_out,
                                            max_files, max_bytes);
  file_count_out = snap.size();
  return st;
}

DirCopyResult StageAndCommitDirCopies(const std::vector<DirCopyPair>& pairs, size_t max_files, size_t max_bytes) {
  std::vector<base::FilePath> staged_tmps;
  staged_tmps.reserve(pairs.size());
  for (const DirCopyPair& pair : pairs) {
    const base::FilePath parent = pair.tmp.DirName();
    if (base::IsLink(parent) || !base::CreateDirectory(parent)) {
      for (const base::FilePath& tmp : staged_tmps) base::DeletePathRecursively(tmp);
      return DirCopyResult::kFailed;
    }
    staged_tmps.push_back(pair.tmp);
    const DirCopyResult copy_res = CopyTreeDir(pair.src, pair.tmp, max_files, max_bytes);
    if (copy_res != DirCopyResult::kOk) {
      for (const base::FilePath& tmp : staged_tmps) base::DeletePathRecursively(tmp);
      return copy_res;
    }
  }
  std::vector<base::FilePath> committed;
  committed.reserve(pairs.size());
  for (const DirCopyPair& pair : pairs) {
    if (base::PathExists(pair.fin) || !base::Move(pair.tmp, pair.fin)) {
      for (const base::FilePath& fin : committed) base::DeletePathRecursively(fin);
      for (const base::FilePath& tmp : staged_tmps) base::DeletePathRecursively(tmp);
      return DirCopyResult::kFailed;
    }
    committed.push_back(pair.fin);
  }
  return DirCopyResult::kOk;
}

void CleanupStaleImportTempDirs(const base::FilePath& target_dir) {
  if (base::IsLink(target_dir) || !base::DirectoryExists(target_dir)) return;
  base::FileEnumerator it(target_dir, /*recursive=*/false,
                          base::FileEnumerator::DIRECTORIES | base::FileEnumerator::FILES);
  for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
    if (base::IsLink(p)) continue;
    if (arc::IsIndexedDbTempName(p.BaseName().AsUTF8Unsafe())) {
      base::DeletePathRecursively(p);
    }
  }
}

arc::IndexedDbTargetMode ActiveZanIndexedDbMode() {
  if (base::FeatureList::IsEnabled(features::kIdbSqliteBackingStore)) {
    return arc::IndexedDbTargetMode::kSqliteOnly;
  }
  return arc::IndexedDbTargetMode::kLevelDbPrefer;
}

arc::IndexedDbStatus ReadSourceIndexedDbVersionStatus(const arc::BrowserSource& source,
                                                      const base::FilePath& user_data,
                                                      const base::FilePath& profile_path,
                                                      int zan_chromium_major) {
  std::string version_text;
  std::optional<arc::Json> prefs_json;
  std::optional<std::string_view> version_opt;
  if (source.idb_version_source == arc::IndexedDbVersionSource::kLastVersion) {
    const base::FilePath lv_path = user_data.Append(FILE_PATH_LITERAL("Last Version"));
    if (!base::IsLink(lv_path) && base::ReadFileToStringWithMaxSize(lv_path, &version_text, 128)) {
      version_opt = version_text;
    }
  } else if (source.idb_version_source == arc::IndexedDbVersionSource::kPreferencesLastOperaVersion) {
    const base::FilePath pref_path = profile_path.Append(FILE_PATH_LITERAL("Preferences"));
    if (!base::IsLink(pref_path)) {
      prefs_json = ReadArcJson(pref_path);
      version_opt = arc::ExtractPreferencesChromiumVersion(prefs_json ? &*prefs_json : nullptr,
                                                           source.idb_version_source);
    }
  }
  return arc::CheckIndexedDbSourceVersion(source.idb_version_source, version_opt, zan_chromium_major);
}

IndexedDbScanSummary ProbeArcIndexedDb(const arc::BrowserSource& source,
                                       const base::FilePath& user_data,
                                       const std::string& profile_dir) {
  const base::FilePath profile_path = SourceProfilePath(user_data, IndexedDbProfileDir(source, profile_dir));
  bool has_entries = false;
  const arc::IndexedDbStatus st = ProbeIndexedDbDir(IndexedDbDirPath(profile_path), has_entries);
  const arc::IndexedDbScanDecision decision = arc::SummarizeIndexedDbScan(has_entries, st);
  return {decision.available, decision.error};
}

std::unique_ptr<ZanArcImport::IndexedDbRunData> CopyArcIndexedDb(const arc::BrowserSource* source,
                                                                 const base::FilePath& root,
                                                                 const std::string& profile_dir,
                                                                 const base::FilePath& target_idb_dir,
                                                                 arc::IndexedDbTargetMode target_mode,
                                                                 int zan_chromium_major) {
  auto out = std::make_unique<ZanArcImport::IndexedDbRunData>();
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  const base::FilePath profile_path = SourceProfilePath(user_data, IndexedDbProfileDir(*source, profile_dir));
  const base::FilePath src_idb_dir = IndexedDbDirPath(profile_path);

  CleanupStaleImportTempDirs(target_idb_dir);

  bool has_entries = false;
  const arc::IndexedDbStatus probe = ProbeIndexedDbDir(src_idb_dir, has_entries);
  if (!has_entries) {
    out->status = probe;
    return out;
  }

  // Conservative version gate: verify the source browser's Chromium major version before touching any IndexedDB dir.
  const arc::IndexedDbStatus ver_status =
      ReadSourceIndexedDbVersionStatus(*source, user_data, profile_path, zan_chromium_major);
  if (ver_status != arc::IndexedDbStatus::kOk) {
    out->status = ver_status;
    return out;
  }

  out->tally.non_default_buckets_skipped = CountNonDefaultIndexedDbBuckets(profile_path);

  // Enumerate source top-level IndexedDB directories and collect sizes/file counts.
  std::vector<arc::IndexedDbDirStats> src_stats;
  {
    base::FileEnumerator it(src_idb_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                            base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                            base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
    for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
      if (base::IsLink(p)) continue;
      const std::string name = p.BaseName().AsUTF8Unsafe();
      if (arc::IsIndexedDbTempName(name)) continue;
      arc::IndexedDbDirStats st;
      st.name = name;
      TreeSnapshot snap;
      size_t bytes = 0;
      bool has_sq = false;
      const TreeScanStatus scan =
          SnapshotDirTree(p, snap, bytes, has_sq, arc::kMaxIndexedDbSiteFiles, arc::kMaxIndexedDbSiteBytes);
      if (scan == TreeScanStatus::kOverLimit) {
        st.has_files = true;
        st.has_sqlite_db_file = true;
        st.file_count = arc::kMaxIndexedDbSiteFiles + 1;
        st.total_bytes = arc::kMaxIndexedDbSiteBytes + 1;
      } else if (scan == TreeScanStatus::kOk) {
        st.has_files = !snap.empty();
        st.has_sqlite_db_file = has_sq;
        st.file_count = snap.size();
        st.total_bytes = bytes;
      } else {
        continue;
      }
      src_stats.push_back(std::move(st));
    }
    const base::File::Error err = it.GetError();
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) {
      out->status = arc::IndexedDbStatus::kPermissionDenied;
      return out;
    }
    if (err != base::File::FILE_OK) {
      out->status = arc::IndexedDbStatus::kReadFailed;
      return out;
    }
  }

  // Enumerate existing target directories in Zan so we never merge or overwrite any existing origin.
  std::vector<std::string> target_existing;
  if (!base::IsLink(target_idb_dir) && base::DirectoryExists(target_idb_dir)) {
    base::FileEnumerator it(target_idb_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES);
    for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
      const std::string name = p.BaseName().AsUTF8Unsafe();
      if (!arc::IsIndexedDbTempName(name)) target_existing.push_back(name);
    }
  }

  const uint64_t run_tag = static_cast<uint64_t>(base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds());
  const std::vector<arc::IndexedDbSitePlan> plans =
      arc::PlanIndexedDbSites(src_stats, target_existing, target_mode, run_tag, out->tally);
  if (plans.empty()) return out;

  if (base::IsLink(target_idb_dir) || !base::CreateDirectory(target_idb_dir)) {
    out->status = arc::IndexedDbStatus::kCopyFailed;
    return out;
  }

  for (const arc::IndexedDbSitePlan& plan : plans) {
    std::vector<DirCopyPair> pairs;
    pairs.reserve(plan.dirs.size());
    for (const arc::IndexedDbDirCopy& d : plan.dirs) {
      pairs.push_back(DirCopyPair{
          src_idb_dir.Append(base::FilePath::FromUTF8Unsafe(d.src_name)),
          target_idb_dir.Append(base::FilePath::FromUTF8Unsafe(d.temp_name)),
          target_idb_dir.Append(base::FilePath::FromUTF8Unsafe(d.final_name)),
      });
    }
    const DirCopyResult res =
        StageAndCommitDirCopies(pairs, arc::kMaxIndexedDbSiteFiles, arc::kMaxIndexedDbSiteBytes);
    if (res == DirCopyResult::kChanged) {
      ++out->tally.sites_changed;
      continue;
    }
    if (res != DirCopyResult::kOk) {
      ++out->tally.sites_failed;
      continue;
    }
    ++out->tally.sites_imported;
    out->imported_origins.push_back(plan.origin_key);
  }

  return out;
}

void ZanArcImport::IndexedDb() {
  if (!indexed_db_) return SitePermissions();
  if (!core_error_.empty()) return IndexedDbDone("error", 0, core_error_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return IndexedDbDone("error", 0, "profile_not_ready");
  }
  auto* partition = profile->GetDefaultStoragePartition();
  if (!partition || partition->GetPath().empty()) {
    indexed_db_result_.Set("indexedDbError", "indexed_db_copy_failed");
    return IndexedDbDone("error", 0, "indexed_db_copy_failed");
  }
  const base::FilePath target_idb_dir = partition->GetPath().Append(FILE_PATH_LITERAL("IndexedDB"));
  const arc::IndexedDbTargetMode target_mode = ActiveZanIndexedDbMode();
  const int zan_major = version_info::GetMajorVersionNumberAsInt();
  SetProgress("indexedDb", "running");
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&CopyArcIndexedDb, run_source_.get(), run_root_, run_profile_dir_, target_idb_dir, target_mode,
                         zan_major),
          base::BindOnce(&ZanArcImport::IndexedDbCopied, weak_factory_.GetWeakPtr()))) {
    indexed_db_result_.Set("indexedDbError", "indexed_db_copy_failed");
    IndexedDbDone("error", 0, "indexed_db_copy_failed");
  }
}

void ZanArcImport::IndexedDbCopied(std::unique_ptr<IndexedDbRunData> data) {
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return IndexedDbDone("error", 0, "profile_not_ready");
  }
  if (!data) {
    indexed_db_result_.Set("indexedDbError", "indexed_db_copy_failed");
    return IndexedDbDone("error", 0, "indexed_db_copy_failed");
  }
  for (const std::string& origin : data->imported_origins) {
    imported_site_origins_.insert(origin);
  }
  indexed_db_result_.Set("indexedDbSites", data->tally.sites_imported);
  indexed_db_result_.Set("indexedDbExisting", data->tally.sites_existing);
  indexed_db_result_.Set("indexedDbSkipped", data->tally.SkippedSites());
  indexed_db_result_.Set("indexedDbFailed", data->tally.sites_failed);
  indexed_db_result_.Set("indexedDbNonDefaultSkipped", data->tally.non_default_buckets_skipped);
  indexed_db_result_.Set("indexedDbLimitReached", data->tally.limit_reached);
  const arc::IndexedDbResult res = arc::SummarizeIndexedDb(data->status, data->tally);
  if (!res.error.empty()) indexed_db_result_.Set("indexedDbError", res.error);
  IndexedDbDone(res.status, data->tally.sites_imported, res.error);
}

void ZanArcImport::IndexedDbDone(std::string status, int count, std::string error) {
  SetProgress("indexedDb", status.c_str(), count, error);
  SitePermissions();
}

}  // namespace zan
