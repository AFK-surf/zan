#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

namespace zan {

struct SafariBookmarksRead {
  std::vector<arc::Bookmark> bookmarks;
  std::string error;
  bool permission_denied = false;
};

struct SafariHistoryScan {
  int count = 0;
  std::string error;
  bool permission_denied = false;
};

// Blocking: existence check for `~/Library/Safari` (never follows symlinks; returns true even when
// macOS denies reading inside the folder due to missing Full Disk Access).
bool SafariDirExists(const base::FilePath& root);

// Blocking: reads `root/Bookmarks.plist` via Foundation `NSPropertyListSerialization`, converts to
// neutral `arc::Json`, and runs `arc::AddSafariBookmarks`. Never follows symlinks.
SafariBookmarksRead ReadSafariBookmarks(const base::FilePath& root);

// Blocking: counts recent http(s) history items in `root/History.db` (reuses `OpenArcDatabase`).
SafariHistoryScan CountSafariHistory(const base::FilePath& root, int64_t now_chromium_us);

// Blocking: reads recent http(s) history items from `root/History.db` into `out`; returns error code or "".
std::string ReadSafariHistory(const base::FilePath& root,
                              int64_t now_chromium_us,
                              std::vector<arc::Visit>& out);

// Opens macOS System Settings -> Privacy & Security -> Full Disk Access (no-op returning false off macOS).
bool OpenSafariFullDiskAccessSettings();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_H_
