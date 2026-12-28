#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SITE_PERMISSIONS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SITE_PERMISSIONS_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_site_permissions_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace zan {

struct ZanArcImport::SitePermissionsReadData {
  arc::SitePermissionsStatus status = arc::SitePermissionsStatus::kOk;
  std::vector<arc::SitePermissionEntry> entries;
  arc::SitePermissionsTally tally;
};

struct SitePermissionsScanSummary {
  int count = 0;
  std::string error;  // empty when ok or missing; honest reason code otherwise
};

// Blocking, read-only, never follows symlinks: counts eligible site permissions in `<profile>/Preferences`.
SitePermissionsScanSummary CountArcSitePermissions(const arc::BrowserSource& source,
                                                   const base::FilePath& user_data,
                                                   const std::string& profile_dir);

// Blocking, read-only, never follows symlinks: reads eligible site permissions from `<profile>/Preferences`.
std::unique_ptr<ZanArcImport::SitePermissionsReadData> ReadArcSitePermissions(const arc::BrowserSource* source,
                                                                              const base::FilePath& root,
                                                                              const std::string& profile_dir);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SITE_PERMISSIONS_H_
