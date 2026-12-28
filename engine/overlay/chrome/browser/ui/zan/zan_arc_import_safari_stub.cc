#include "chrome/browser/ui/zan/zan_arc_import_safari.h"

namespace zan {

bool SafariDirExists(const base::FilePath&) {
  return false;
}

SafariBookmarksRead ReadSafariBookmarks(const base::FilePath&) {
  return {};
}

SafariHistoryScan CountSafariHistory(const base::FilePath&, int64_t) {
  return {};
}

std::string ReadSafariHistory(const base::FilePath&, int64_t, std::vector<arc::Visit>&) {
  return "";
}

CookieScanSummary CountSafariCookies(const base::FilePath&, int64_t) {
  return {};
}

std::unique_ptr<ZanArcImport::CookiesRead> ReadSafariCookies(const base::FilePath&) {
  auto read = std::make_unique<ZanArcImport::CookiesRead>();
  read->db_status = arc::CookieDbStatus::kMissing;
  return read;
}

LocalStorageScanSummary ProbeSafariLocalStorage(const base::FilePath&) {
  return {};
}

std::unique_ptr<ZanArcImport::LocalStorageReadData> ReadSafariLocalStorage(const base::FilePath&) {
  auto read = std::make_unique<ZanArcImport::LocalStorageReadData>();
  read->db_status = arc::LocalStorageDbStatus::kMissing;
  return read;
}

bool OpenBrowserAccessSettings(arc::BrowserAccessPane) {
  return false;
}

}  // namespace zan
