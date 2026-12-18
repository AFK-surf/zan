#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace zan {

struct FirefoxBookmarksRead {
  std::vector<arc::Bookmark> bookmarks;
  std::string error;
};

struct FirefoxHistoryScan {
  int count = 0;
  std::string error;
};

// Blocking: parses `root/profiles.ini` and returns profiles whose directories exist (no symlinks) and hold data.
std::vector<arc::SourceProfile> ExistingFirefoxProfiles(const base::FilePath& root);

// Blocking: resolves `profile_id` (section name from `profiles.ini`, or default when empty) to its directory path.
base::FilePath ResolveFirefoxProfileDir(const base::FilePath& root, std::string_view profile_id);

// Blocking: reads bookmarks from `places.sqlite` (reusing `OpenArcDatabase` WAL-safe copy fallback).
FirefoxBookmarksRead ReadFirefoxBookmarks(const base::FilePath& root, std::string_view profile_id);

// Blocking: counts recent user-visited history URLs in `places.sqlite`.
FirefoxHistoryScan CountFirefoxHistory(const base::FilePath& root,
                                       std::string_view profile_id,
                                       int64_t now_chromium_us);

// Blocking: reads recent user-visited history rows from `places.sqlite` into `out`; returns honest error code or "".
std::string ReadFirefoxHistory(const base::FilePath& root,
                               std::string_view profile_id,
                               int64_t now_chromium_us,
                               std::vector<arc::Visit>& out);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_H_
