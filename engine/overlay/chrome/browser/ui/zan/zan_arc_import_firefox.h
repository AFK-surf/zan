#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_H_

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary.h"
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

struct FirefoxPasswordsScan {
  int count = 0;
  bool available = false;
  std::string error;
};

struct ZenWorkspacesRead {
  arc::Plan plan;
  std::map<std::string, std::string> icons;
  std::string error;
};

// Blocking: parses `root/profiles.ini` and returns profiles whose directories exist (no symlinks) and hold data.
// Where `profiles.ini` is refused or locked: one profile with an empty id, so the browser is still listed.
std::vector<arc::SourceProfile> ExistingFirefoxProfiles(const base::FilePath& root);

// Blocking: how `root/profiles.ini` opened.
arc::OpenDbStatus FirefoxProfileListStatus(const base::FilePath& root);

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

// Blocking: counts non-expired default-container cookies in `cookies.sqlite` (plaintext, no Keychain).
CookieScanSummary CountFirefoxCookies(const base::FilePath& root, std::string_view profile_id);

// Blocking: reads cookies from `cookies.sqlite` into the shared `CookiesRead` model for `ZanArcImport::Cookies()`.
std::unique_ptr<ZanArcImport::CookiesRead> ReadFirefoxCookies(const base::FilePath& root, std::string_view profile_id);

// Blocking: existence probe only (never opens SQLite) for LSNG `storage/default/*/ls/data.sqlite` or legacy
// `webappsstore.sqlite`.
LocalStorageScanSummary ProbeFirefoxLocalStorage(const base::FilePath& root, std::string_view profile_id);

// Blocking: reads LSNG `storage/default/<origin>/ls/data.sqlite` into the shared `LocalStorageReadData` model.
std::unique_ptr<ZanArcImport::LocalStorageReadData> ReadFirefoxLocalStorage(const base::FilePath& root,
                                                                            std::string profile_id);

// Blocking: counts HTML logins in `logins.json` without opening `key4.db` or decrypting (for scan preview).
FirefoxPasswordsScan CountFirefoxPasswords(const base::FilePath& root, std::string_view profile_id);

// Blocking: unlocks `key4.db` (empty primary password) and decrypts `logins.json` into shared `ZanArcImport::Logins`.
std::unique_ptr<ZanArcImport::Logins> ReadFirefoxLogins(const base::FilePath& root, std::string_view profile_id);

// Blocking: reads Zen 1.27b workspaces, Essentials, and pinned tabs from `zen-sessions.jsonlz4`.
ZenWorkspacesRead ReadZenWorkspaces(const base::FilePath& root,
                                    std::string_view profile_id,
                                    arc::assets::Decode decode);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_H_
