#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_LOCALSTORAGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_LOCALSTORAGE_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"

namespace zan {

struct LocalStorageSitePayload {
  blink::StorageKey storage_key;
  std::vector<arc::LocalStorageEntry> entries;
};

struct ZanArcImport::LocalStorageReadData {
  std::vector<LocalStorageSitePayload> sites;
  arc::LocalStorageTally tally;
  arc::LocalStorageDbStatus db_status = arc::LocalStorageDbStatus::kOk;
};

struct LocalStorageScanSummary {
  bool available = false;
  std::string error;  // empty when ok or missing; independent reason code otherwise
};

// Blocking, never asks for Keychain/DPAPI and never copies or opens LevelDB/SQLite: probes whether
// localStorage data exists for the selected profile (Arc without explicit profile uses "Default" only).
LocalStorageScanSummary ProbeArcLocalStorage(const arc::BrowserSource& source,
                                             const base::FilePath& user_data,
                                             const std::string& profile_dir);

// Blocking: reads localStorage entries from SQLite (`<profile>/LocalStorage`) or LevelDB
// (`<profile>/Local Storage/leveldb`, always copied to a 0600 temporary directory before opening).
std::unique_ptr<ZanArcImport::LocalStorageReadData> ReadArcLocalStorage(const arc::BrowserSource* source,
                                                                        const base::FilePath& root,
                                                                        const std::string& profile_dir);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_LOCALSTORAGE_H_
