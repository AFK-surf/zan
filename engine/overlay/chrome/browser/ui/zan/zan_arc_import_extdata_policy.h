#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTDATA_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTDATA_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_indexeddb_policy.h"

// Chromium-family extension data import policy: validates 32-char [a-p] extension IDs, plans atomic directory
// copies for `Local Extension Settings/<id>`, `Sync Extension Settings/<id>`, and
// `IndexedDB/chrome-extension_<id>_0.{indexeddb.leveldb,indexeddb.blob}` (or SQLite), skips already-installed
// extensions and pre-existing target directories, enforces per-extension and total byte/file caps, reuses the
// IndexedDB `Last Version` gate for extension IndexedDB only (LeveldbValueStore has no schema version), and
// produces honest reason codes. Pure C++20 with no Chromium headers.
namespace zan::arc {

inline constexpr size_t kMaxExtDataExtensions = kMaxExtensionInstalls;
inline constexpr size_t kMaxExtDataPerExtBytes = 50u << 20;   // 50 MiB per extension
inline constexpr size_t kMaxExtDataPerExtFiles = 1'000;       // files per extension
inline constexpr size_t kMaxExtDataTotalBytes = 256u << 20;   // 256 MiB total
inline constexpr size_t kMaxExtDataTotalFiles = 10'000;       // total files across all extensions

enum class ExtDataStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kReadFailed,
  kCopyFailed,
};

enum class ExtDataStoreKind {
  kLocalSettings,
  kSyncSettings,
  kIndexedDbLevelDb,
  kIndexedDbBlob,
  kIndexedDbSqlite,
};

inline std::string ExtIndexedDbOriginId(std::string_view id) {
  return "chrome-extension_" + std::string(id) + "_0";
}

inline std::string ExtIndexedDbLevelDbName(std::string_view id) {
  return ExtIndexedDbOriginId(id) + std::string(kIndexedDbLevelDbSuffix);
}

inline std::string ExtIndexedDbBlobName(std::string_view id) {
  return ExtIndexedDbOriginId(id) + std::string(kIndexedDbBlobSuffix);
}

struct ExtDataDirStats {
  bool exists = false;
  bool has_files = false;
  bool has_sqlite_db_file = false;
  size_t file_count = 0;
  size_t total_bytes = 0;
};

struct ExtDataSourceCandidate {
  std::string id;
  bool installed_in_zan = false;
  bool target_local_exists = false;
  bool target_sync_exists = false;
  bool target_idb_exists = false;
  ExtDataDirStats local_settings;
  ExtDataDirStats sync_settings;
  ExtDataDirStats idb_leveldb;
  ExtDataDirStats idb_blob;
  ExtDataDirStats idb_sqlite;
};

struct ExtDataCopyItem {
  ExtDataStoreKind kind = ExtDataStoreKind::kLocalSettings;
  std::string src_name;
  std::string temp_name;
  std::string final_name;
};

struct ExtDataPlan {
  std::string id;
  std::vector<ExtDataCopyItem> items;
  size_t file_count = 0;
  size_t total_bytes = 0;
};

struct ExtDataLimits {
  size_t max_extensions = kMaxExtDataExtensions;
  size_t max_ext_bytes = kMaxExtDataPerExtBytes;
  size_t max_ext_files = kMaxExtDataPerExtFiles;
  size_t max_total_bytes = kMaxExtDataTotalBytes;
  size_t max_total_files = kMaxExtDataTotalFiles;
};

struct ExtDataTally {
  int extensions_imported = 0;
  int extensions_skipped_installed = 0;
  int extensions_skipped_existing = 0;
  int extensions_invalid_id = 0;
  int extensions_over_limit = 0;
  int extensions_changed = 0;
  int extensions_failed = 0;
  int idb_skipped_version = 0;
  int idb_skipped_backend = 0;
  bool limit_reached = false;
  int SkippedOther() const {
    return extensions_invalid_id + extensions_over_limit + extensions_changed;
  }
};

// Plans atomic directory copies for each candidate extension. Duplicates are ignored.
// Already-installed extensions and extensions with any existing target directory in Zan are skipped wholesale.
// `idb_version_status` gates extension IndexedDB only (`chrome.storage.{local,sync}` LeveldbValueStore has no
// schema version).
inline std::vector<ExtDataPlan> PlanExtensionData(const std::vector<ExtDataSourceCandidate>& candidates,
                                                  IndexedDbStatus idb_version_status,
                                                  IndexedDbTargetMode idb_target_mode,
                                                  uint64_t run_tag,
                                                  ExtDataTally& tally,
                                                  const ExtDataLimits& limits = {}) {
  std::vector<ExtDataPlan> out;
  std::set<std::string> seen;
  size_t total_bytes = 0;
  size_t total_files = 0;
  size_t plan_idx = 0;

  auto add_dir = [&](ExtDataPlan& plan, ExtDataStoreKind kind, std::string name, std::string_view part,
                     const ExtDataDirStats& st) -> bool {
    if (st.file_count > limits.max_ext_files || plan.file_count > limits.max_ext_files - st.file_count ||
        st.total_bytes > limits.max_ext_bytes || plan.total_bytes > limits.max_ext_bytes - st.total_bytes) {
      return false;
    }
    plan.file_count += st.file_count;
    plan.total_bytes += st.total_bytes;
    plan.items.push_back(
        ExtDataCopyItem{kind, name, MakeIndexedDbTempName(run_tag, plan_idx, part), std::move(name)});
    return true;
  };

  for (const ExtDataSourceCandidate& c : candidates) {
    if (!IsExtensionId(c.id)) {
      ++tally.extensions_invalid_id;
      continue;
    }
    if (!seen.insert(c.id).second) continue;
    if (c.installed_in_zan) {
      ++tally.extensions_skipped_installed;
      continue;
    }

    const bool has_local = c.local_settings.exists && c.local_settings.has_files;
    const bool has_sync = c.sync_settings.exists && c.sync_settings.has_files;
    const bool has_idb_ldb = c.idb_leveldb.exists && c.idb_leveldb.has_files;
    const bool has_idb_sq = c.idb_sqlite.exists && c.idb_sqlite.has_sqlite_db_file;
    const bool has_any_idb = has_idb_ldb || has_idb_sq;
    if (!has_local && !has_sync && !has_any_idb) continue;

    if (c.target_local_exists || c.target_sync_exists || c.target_idb_exists) {
      ++tally.extensions_skipped_existing;
      continue;
    }

    ExtDataPlan plan;
    plan.id = c.id;
    bool over_limit = false;

    if (has_local && !add_dir(plan, ExtDataStoreKind::kLocalSettings, c.id, "ext-local", c.local_settings)) {
      over_limit = true;
    }
    if (!over_limit && has_sync &&
        !add_dir(plan, ExtDataStoreKind::kSyncSettings, c.id, "ext-sync", c.sync_settings)) {
      over_limit = true;
    }

    if (!over_limit && has_any_idb) {
      if (idb_version_status != IndexedDbStatus::kOk) {
        ++tally.idb_skipped_version;
      } else {
        IndexedDbBackend chosen = IndexedDbBackend::kNone;
        if (idb_target_mode == IndexedDbTargetMode::kLevelDbPrefer) {
          chosen = has_idb_ldb ? IndexedDbBackend::kLevelDb : IndexedDbBackend::kSqlite;
        } else if (idb_target_mode == IndexedDbTargetMode::kSqliteOnly) {
          if (has_idb_sq) chosen = IndexedDbBackend::kSqlite;
          else ++tally.idb_skipped_backend;
        } else {
          if (has_idb_ldb) chosen = IndexedDbBackend::kLevelDb;
          else ++tally.idb_skipped_backend;
        }

        if (chosen == IndexedDbBackend::kLevelDb) {
          if (!add_dir(plan, ExtDataStoreKind::kIndexedDbLevelDb, ExtIndexedDbLevelDbName(c.id), "ext-idb-ldb",
                       c.idb_leveldb)) {
            over_limit = true;
          } else if (c.idb_blob.exists && c.idb_blob.has_files &&
                     !add_dir(plan, ExtDataStoreKind::kIndexedDbBlob, ExtIndexedDbBlobName(c.id), "ext-idb-blob",
                              c.idb_blob)) {
            over_limit = true;
          }
        } else if (chosen == IndexedDbBackend::kSqlite) {
          if (!add_dir(plan, ExtDataStoreKind::kIndexedDbSqlite, ExtIndexedDbOriginId(c.id), "ext-idb-sq",
                       c.idb_sqlite)) {
            over_limit = true;
          }
        }
      }
    }

    if (over_limit) {
      ++tally.extensions_over_limit;
      continue;
    }
    if (plan.items.empty()) continue;

    if (out.size() >= limits.max_extensions || plan.file_count > limits.max_total_files - total_files ||
        plan.total_bytes > limits.max_total_bytes - total_bytes) {
      tally.limit_reached = true;
      break;
    }
    total_files += plan.file_count;
    total_bytes += plan.total_bytes;
    ++plan_idx;
    out.push_back(std::move(plan));
  }
  return out;
}

struct ExtDataScanDecision {
  bool available = false;
  std::string error;
};

inline ExtDataScanDecision SummarizeExtDataScan(bool has_any_data, ExtDataStatus probe_status) {
  if (has_any_data) return {true, ""};
  if (probe_status == ExtDataStatus::kPermissionDenied) return {false, "extension_data_permission_denied"};
  if (probe_status == ExtDataStatus::kReadFailed) return {false, "extension_data_read_failed"};
  return {false, ""};
}

struct ExtDataSummary {
  std::string error;
  std::string idb_error;
};

inline ExtDataSummary SummarizeExtData(ExtDataStatus status,
                                       IndexedDbStatus idb_version_status,
                                       const ExtDataTally& t) {
  ExtDataSummary out;
  if (t.idb_skipped_version > 0) {
    if (idb_version_status == IndexedDbStatus::kSourceNewer) {
      out.idb_error = "indexed_db_source_newer";
    } else if (idb_version_status == IndexedDbStatus::kSourceVersionUnknown) {
      out.idb_error = "indexed_db_source_version_unknown";
    }
  }
  if (status == ExtDataStatus::kPermissionDenied) {
    out.error = "extension_data_permission_denied";
    return out;
  }
  if (status == ExtDataStatus::kReadFailed) {
    out.error = "extension_data_read_failed";
    return out;
  }
  if (status == ExtDataStatus::kCopyFailed) {
    out.error = "extension_data_copy_failed";
    return out;
  }
  if (t.extensions_failed > 0) {
    out.error = "extension_data_copy_failed";
    return out;
  }
  if (t.extensions_imported == 0 && !out.idb_error.empty()) {
    out.error = out.idb_error == "indexed_db_source_newer" ? "extension_data_source_newer"
                                                           : "extension_data_source_version_unknown";
  }
  return out;
}

// Re-entrancy gate for asynchronous extension-data copying in `ZanArcImport::QueueExtensions`:
// rejects overlapping `arcImportExtensions` calls while a background copy is in flight.
struct ExtDataCopyGate {
  bool in_flight = false;
  bool TryBegin() {
    if (in_flight) return false;
    in_flight = true;
    return true;
  }
  void Finish() { in_flight = false; }
};

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTDATA_POLICY_H_
