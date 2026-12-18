#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_INDEXEDDB_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_INDEXEDDB_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_indexeddb_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace zan {

struct ZanArcImport::IndexedDbRunData {
  arc::IndexedDbStatus status = arc::IndexedDbStatus::kOk;
  arc::IndexedDbTally tally;
  std::vector<std::string> imported_origins;
};

struct IndexedDbScanSummary {
  bool available = false;
  std::string error;  // empty when ok or missing; independent reason code otherwise
};

// Blocking, never asks for Keychain/DPAPI and never enumerates or copies database files:
// probes whether `<profile>/IndexedDB/` exists and contains at least one origin directory.
IndexedDbScanSummary ProbeArcIndexedDb(const arc::BrowserSource& source,
                                       const base::FilePath& user_data,
                                       const std::string& profile_dir);

// Blocking: cleans stale `.zan-import-*` staging dirs in `target_idb_dir`, checks source `Last Version`
// against `zan_chromium_major`, and atomically copies eligible first-party IndexedDB directories.
std::unique_ptr<ZanArcImport::IndexedDbRunData> CopyArcIndexedDb(const arc::BrowserSource* source,
                                                                 const base::FilePath& root,
                                                                 const std::string& profile_dir,
                                                                 const base::FilePath& target_idb_dir,
                                                                 arc::IndexedDbTargetMode target_mode,
                                                                 int zan_chromium_major);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_INDEXEDDB_H_
