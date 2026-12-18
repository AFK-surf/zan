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

bool OpenSafariFullDiskAccessSettings() {
  return false;
}

}  // namespace zan
