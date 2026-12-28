#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_AUTOFILL_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_AUTOFILL_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_autofill_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_form_history_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace zan {

struct AddressScanSummary {
  int count = 0;
  std::string error;
};

struct FormHistoryScanSummary {
  int count = 0;
  std::string error;
};

struct ZanArcImport::AddressesReadData {
  AddressesReadData();
  ~AddressesReadData();
  std::vector<arc::AddressRecord> records;
  arc::WebDataStatus status = arc::WebDataStatus::kOk;
};

struct ZanArcImport::FormHistoryReadData {
  FormHistoryReadData();
  ~FormHistoryReadData();
  std::vector<arc::FormHistoryEntry> entries;
  arc::FormHistoryTally tally;
  arc::FormHistoryStatus status = arc::FormHistoryStatus::kOk;
};

// Blocking: reads user-created custom search engines from Chromium `Web Data` (`keywords` table) for a non-Arc
// Chromium profile. Returns an error code on failure, or "" when ok/missing.
std::string ReadChromiumSearchEngines(const arc::BrowserSource& source,
                                      const base::FilePath& root,
                                      const std::string& profile_dir,
                                      std::vector<arc::assets::Engine>& out);

// Blocking: counts saved autofill addresses in Chromium `Web Data` for `source` (`profile_dir` empty on Arc: all
// profiles). When `quiet` is true, performs an existence check only (no SQLite open/copy/parse).
AddressScanSummary CountArcAddresses(const arc::BrowserSource& source,
                                     const base::FilePath& user_data,
                                     const std::string& profile_dir,
                                     bool quiet = false);

// Blocking: reads autofill address records from Chromium `Web Data` for `source`.
std::unique_ptr<ZanArcImport::AddressesReadData> ReadArcAddresses(const arc::BrowserSource* source,
                                                                  base::FilePath root,
                                                                  std::string profile_dir);

// Blocking: counts saved form-input history rows in Chromium `Web Data` (`autofill` table).
// When `quiet` is true, skips SQLite open/copy.
FormHistoryScanSummary CountArcFormHistory(const arc::BrowserSource& source,
                                           const base::FilePath& user_data,
                                           const std::string& profile_dir,
                                           bool quiet = false);

// Blocking: counts saved form-input history rows in Firefox `formhistory.sqlite` (`moz_formhistory`, excluding
// `searchbar-history`). When `quiet` is true, skips SQLite open/copy.
FormHistoryScanSummary CountFirefoxFormHistory(const base::FilePath& root,
                                               const std::string& profile_dir,
                                               bool quiet = false);

// Blocking: reads and normalizes form-input history entries from Chromium `Web Data` or Firefox `formhistory.sqlite`.
std::unique_ptr<ZanArcImport::FormHistoryReadData> ReadArcFormHistory(const arc::BrowserSource* source,
                                                                      base::FilePath root,
                                                                      std::string profile_dir);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_AUTOFILL_H_
