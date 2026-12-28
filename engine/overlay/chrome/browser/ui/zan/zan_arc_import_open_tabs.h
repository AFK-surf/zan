#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_OPEN_TABS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_OPEN_TABS_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_open_tabs_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace zan {

struct OpenTabsScanSummary {
  bool available = false;
  std::string error;
};

// Blocking existence probe only (never copies, decompresses, or parses session files).
OpenTabsScanSummary ProbeOpenTabs(const arc::BrowserSource& source,
                                  const base::FilePath& root,
                                  const std::string& profile_dir);

// Blocking read of the latest session file for `source` / `profile_dir`.
std::unique_ptr<ZanArcImport::OpenTabsReadData> ReadOpenTabs(const arc::BrowserSource* source,
                                                             base::FilePath root,
                                                             std::string profile_dir);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_OPEN_TABS_H_
