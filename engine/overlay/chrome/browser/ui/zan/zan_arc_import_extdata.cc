#include "chrome/browser/ui/zan/zan_arc_import_extdata.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_indexeddb.h"

namespace zan {

namespace {

constexpr base::FilePath::CharType kLocalExtSettingsDir[] = FILE_PATH_LITERAL("Local Extension Settings");
constexpr base::FilePath::CharType kSyncExtSettingsDir[] = FILE_PATH_LITERAL("Sync Extension Settings");
constexpr base::FilePath::CharType kIndexedDbDir[] = FILE_PATH_LITERAL("IndexedDB");

bool HasSymlinkAncestor(const base::FilePath& dir) {
  for (const base::FilePath& p : {dir, dir.DirName(), dir.DirName().DirName()}) {
    if (!p.empty() && base::IsLink(p)) return true;
  }
  return false;
}

// Probes a single top-level directory (`Local Extension Settings`, `Sync Extension Settings`, or `IndexedDB`)
// for at least one matching extension directory without descending into it.
arc::ExtDataStatus ProbeExtStoreRoot(const base::FilePath& dir, bool is_indexeddb, bool& has_entries) {
  has_entries = false;
  if (HasSymlinkAncestor(dir)) return arc::ExtDataStatus::kReadFailed;
  if (!base::DirectoryExists(dir)) {
    base::File probe(dir, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (!probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) {
      return arc::ExtDataStatus::kPermissionDenied;
    }
    return base::PathExists(dir) ? arc::ExtDataStatus::kReadFailed : arc::ExtDataStatus::kMissing;
  }
  base::FileEnumerator it(dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                          base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                          base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
    if (base::IsLink(p)) continue;
    const std::string name = p.BaseName().AsUTF8Unsafe();
    if (arc::IsIndexedDbTempName(name)) continue;
    if (is_indexeddb) {
      if (name.starts_with("chrome-extension_")) {
        has_entries = true;
        return arc::ExtDataStatus::kOk;
      }
    } else if (arc::IsExtensionId(name)) {
      has_entries = true;
      return arc::ExtDataStatus::kOk;
    }
  }
  const base::File::Error err = it.GetError();
  if (err == base::File::FILE_ERROR_ACCESS_DENIED) return arc::ExtDataStatus::kPermissionDenied;
  if (err == base::File::FILE_ERROR_NOT_FOUND) return arc::ExtDataStatus::kMissing;
  if (err != base::File::FILE_OK) return arc::ExtDataStatus::kReadFailed;
  return arc::ExtDataStatus::kMissing;
}

arc::ExtDataDirStats InspectSourceStoreDir(const base::FilePath& dir, bool& saw_permission_denied) {
  arc::ExtDataDirStats st;
  if (base::IsLink(dir)) return st;
  if (!base::DirectoryExists(dir)) {
    base::File probe(dir, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (!probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) {
      saw_permission_denied = true;
    }
    return st;
  }
  st.exists = true;
  size_t files = 0;
  size_t bytes = 0;
  bool has_sq = false;
  const TreeScanStatus scan =
      ScanImportDirTree(dir, arc::kMaxExtDataPerExtFiles, arc::kMaxExtDataPerExtBytes, files, bytes, has_sq);
  if (scan == TreeScanStatus::kOverLimit) {
    st.has_files = true;
    st.has_sqlite_db_file = true;
    st.file_count = arc::kMaxExtDataPerExtFiles + 1;
    st.total_bytes = arc::kMaxExtDataPerExtBytes + 1;
  } else if (scan == TreeScanStatus::kOk) {
    st.has_files = files > 0;
    st.has_sqlite_db_file = has_sq;
    st.file_count = files;
    st.total_bytes = bytes;
  } else {
    base::File probe(dir, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (!probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) {
      saw_permission_denied = true;
    }
  }
  return st;
}

}  // namespace

ExtDataScanSummary ProbeArcExtensionData(const arc::BrowserSource& source,
                                         const base::FilePath& user_data,
                                         const std::vector<std::string>& profile_dirs) {
  if (arc::IsFirefoxFamily(source)) return {false, ""};
  bool has_any = false;
  arc::ExtDataStatus worst = arc::ExtDataStatus::kMissing;
  for (const std::string& dir : profile_dirs) {
    const base::FilePath profile_path = SourceProfilePath(user_data, dir);
    for (const auto& [sub, is_idb] :
         std::vector<std::pair<const base::FilePath::CharType*, bool>>{
             {kLocalExtSettingsDir, false}, {kSyncExtSettingsDir, false}, {kIndexedDbDir, true}}) {
      bool found = false;
      const arc::ExtDataStatus st = ProbeExtStoreRoot(profile_path.Append(sub), is_idb, found);
      if (found) {
        has_any = true;
        break;
      }
      if (st == arc::ExtDataStatus::kPermissionDenied) {
        worst = arc::ExtDataStatus::kPermissionDenied;
      } else if (st == arc::ExtDataStatus::kReadFailed && worst == arc::ExtDataStatus::kMissing) {
        worst = arc::ExtDataStatus::kReadFailed;
      }
    }
    if (has_any) break;
  }
  const arc::ExtDataScanDecision decision = arc::SummarizeExtDataScan(has_any, worst);
  return {decision.available, decision.error};
}

std::unique_ptr<ZanArcImport::ExtDataRunData> CopyArcExtensionData(const arc::BrowserSource* source,
                                                                   const base::FilePath& user_data,
                                                                   std::vector<ExtDataCopyRequest> requests,
                                                                   const base::FilePath& target_profile_dir,
                                                                   const base::FilePath& target_idb_dir,
                                                                   arc::IndexedDbTargetMode target_mode,
                                                                   int zan_chromium_major) {
  auto out = std::make_unique<ZanArcImport::ExtDataRunData>();
  for (const ExtDataCopyRequest& r : requests) {
    if (!r.installed_in_zan) out->install_ids.push_back(r.id);
  }
  if (!source || arc::IsFirefoxFamily(*source) || requests.empty() || target_profile_dir.empty()) {
    return out;
  }

  const base::FilePath target_local_root = target_profile_dir.Append(kLocalExtSettingsDir);
  const base::FilePath target_sync_root = target_profile_dir.Append(kSyncExtSettingsDir);
  CleanupStaleImportTempDirs(target_local_root);
  CleanupStaleImportTempDirs(target_sync_root);
  if (!target_idb_dir.empty()) CleanupStaleImportTempDirs(target_idb_dir);

  base::FilePath version_profile_path = user_data;
  for (const ExtDataCopyRequest& req : requests) {
    if (!req.src_profile_path.empty()) {
      version_profile_path = req.src_profile_path;
      break;
    }
  }
  out->idb_version_status =
      ReadSourceIndexedDbVersionStatus(*source, user_data, version_profile_path, zan_chromium_major);

  std::vector<arc::ExtDataSourceCandidate> candidates;
  std::map<std::string, base::FilePath> src_profile_by_id;
  candidates.reserve(requests.size());
  bool saw_permission_denied = false;

  for (const ExtDataCopyRequest& req : requests) {
    arc::ExtDataSourceCandidate cand;
    cand.id = req.id;
    cand.installed_in_zan = req.installed_in_zan;
    if (!req.installed_in_zan && arc::IsExtensionId(req.id) && !req.src_profile_path.empty() &&
        !base::IsLink(req.src_profile_path)) {
      src_profile_by_id[req.id] = req.src_profile_path;
      cand.target_local_exists = base::PathExists(target_local_root.AppendASCII(req.id));
      cand.target_sync_exists = base::PathExists(target_sync_root.AppendASCII(req.id));
      if (!target_idb_dir.empty()) {
        cand.target_idb_exists =
            base::PathExists(target_idb_dir.AppendASCII(arc::ExtIndexedDbLevelDbName(req.id))) ||
            base::PathExists(target_idb_dir.AppendASCII(arc::ExtIndexedDbBlobName(req.id))) ||
            base::PathExists(target_idb_dir.AppendASCII(arc::ExtIndexedDbOriginId(req.id)));
      }
      const base::FilePath src_local_root = req.src_profile_path.Append(kLocalExtSettingsDir);
      const base::FilePath src_sync_root = req.src_profile_path.Append(kSyncExtSettingsDir);
      const base::FilePath src_idb_root = req.src_profile_path.Append(kIndexedDbDir);
      if (!HasSymlinkAncestor(src_local_root)) {
        cand.local_settings = InspectSourceStoreDir(src_local_root.AppendASCII(req.id), saw_permission_denied);
      }
      if (!HasSymlinkAncestor(src_sync_root)) {
        cand.sync_settings = InspectSourceStoreDir(src_sync_root.AppendASCII(req.id), saw_permission_denied);
      }
      if (!HasSymlinkAncestor(src_idb_root)) {
        cand.idb_leveldb =
            InspectSourceStoreDir(src_idb_root.AppendASCII(arc::ExtIndexedDbLevelDbName(req.id)), saw_permission_denied);
        cand.idb_blob =
            InspectSourceStoreDir(src_idb_root.AppendASCII(arc::ExtIndexedDbBlobName(req.id)), saw_permission_denied);
        cand.idb_sqlite =
            InspectSourceStoreDir(src_idb_root.AppendASCII(arc::ExtIndexedDbOriginId(req.id)), saw_permission_denied);
      }
    }
    candidates.push_back(std::move(cand));
  }

  const uint64_t run_tag = static_cast<uint64_t>(base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds());
  const std::vector<arc::ExtDataPlan> plans =
      arc::PlanExtensionData(candidates, out->idb_version_status, target_mode, run_tag, out->tally);
  if (plans.empty()) {
    if (saw_permission_denied) out->status = arc::ExtDataStatus::kPermissionDenied;
    return out;
  }

  for (const arc::ExtDataPlan& plan : plans) {
    const auto it = src_profile_by_id.find(plan.id);
    if (it == src_profile_by_id.end()) continue;
    const base::FilePath& src_profile = it->second;
    std::vector<DirCopyPair> pairs;
    pairs.reserve(plan.items.size());
    bool path_ok = true;
    for (const arc::ExtDataCopyItem& item : plan.items) {
      base::FilePath src_parent;
      base::FilePath dst_parent;
      if (item.kind == arc::ExtDataStoreKind::kLocalSettings) {
        src_parent = src_profile.Append(kLocalExtSettingsDir);
        dst_parent = target_local_root;
      } else if (item.kind == arc::ExtDataStoreKind::kSyncSettings) {
        src_parent = src_profile.Append(kSyncExtSettingsDir);
        dst_parent = target_sync_root;
      } else {
        if (target_idb_dir.empty()) {
          path_ok = false;
          break;
        }
        src_parent = src_profile.Append(kIndexedDbDir);
        dst_parent = target_idb_dir;
      }
      pairs.push_back(DirCopyPair{
          src_parent.Append(base::FilePath::FromUTF8Unsafe(item.src_name)),
          dst_parent.Append(base::FilePath::FromUTF8Unsafe(item.temp_name)),
          dst_parent.Append(base::FilePath::FromUTF8Unsafe(item.final_name)),
      });
    }
    if (!path_ok) {
      ++out->tally.extensions_failed;
      continue;
    }
    const DirCopyResult res =
        StageAndCommitDirCopies(pairs, arc::kMaxExtDataPerExtFiles, arc::kMaxExtDataPerExtBytes);
    if (res == DirCopyResult::kChanged) {
      ++out->tally.extensions_changed;
    } else if (res != DirCopyResult::kOk) {
      ++out->tally.extensions_failed;
    } else {
      ++out->tally.extensions_imported;
    }
  }

  if (out->tally.extensions_imported == 0 && saw_permission_denied) {
    out->status = arc::ExtDataStatus::kPermissionDenied;
  }
  return out;
}

}  // namespace zan
