#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTDATA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTDATA_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_extdata_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_indexeddb_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace zan {

struct ExtDataScanSummary {
  bool available = false;
  std::string error;  // empty when ok or missing; independent reason code otherwise
};

struct ExtDataCopyRequest {
  std::string id;
  base::FilePath src_profile_path;
  bool installed_in_zan = false;
};

struct ZanArcImport::ExtDataRunData {
  arc::ExtDataStatus status = arc::ExtDataStatus::kOk;
  arc::IndexedDbStatus idb_version_status = arc::IndexedDbStatus::kOk;
  arc::ExtDataTally tally;
  std::vector<std::string> install_ids;
};

// Blocking, existence probe only (never enumerates files or copies): checks whether any of `profile_dirs`
// under `user_data` has extension data under Local/Sync Extension Settings or IndexedDB.
ExtDataScanSummary ProbeArcExtensionData(const arc::BrowserSource& source,
                                         const base::FilePath& user_data,
                                         const std::vector<std::string>& profile_dirs);

// Blocking: cleans stale `.zan-import-*` staging dirs in Zan's extension storage dirs, checks source
// `Last Version` for extension IndexedDB only, and atomically copies eligible extension data directories
// BEFORE Web Store installation is triggered on the UI thread. If Web Store installation later fails for an
// extension, its copied data is kept on disk.
std::unique_ptr<ZanArcImport::ExtDataRunData> CopyArcExtensionData(const arc::BrowserSource* source,
                                                                   const base::FilePath& user_data,
                                                                   std::vector<ExtDataCopyRequest> requests,
                                                                   const base::FilePath& target_profile_dir,
                                                                   const base::FilePath& target_idb_dir,
                                                                   arc::IndexedDbTargetMode target_mode,
                                                                   int zan_chromium_major);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTDATA_H_
