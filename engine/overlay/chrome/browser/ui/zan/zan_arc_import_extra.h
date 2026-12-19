#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/function_ref.h"
#include "base/strings/cstring_view.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"
#include "sql/database.h"

namespace sql {
class Statement;
}

namespace zan {

// One of Arc's JSON files, size- and depth-capped; none when missing or not JSON (zan_arc_import.cc).
std::optional<arc::Json> DecodeArcJson(std::string_view text);
std::optional<arc::Json> ReadArcJson(const base::FilePath& path);

enum class OpenDbStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kError,
};

// Blocking: opens one of the source browser's SQLite files read-only (no symlinks, size-capped), falling back to a
// private 0600 copy (including -journal/-wal) when locked. Distinguishes missing vs EPERM/EACCES vs other errors.
OpenDbStatus OpenArcDatabase(const base::FilePath& file,
                             sql::Database::Tag tag,
                             size_t max_bytes,
                             base::FunctionRef<arc::QueryResult(sql::Database&)> fn);

// Blocking: the rows of one of Arc's SQLite files (History, Login Data), opened read-only, or a private copy (0600,
// deleted as this returns) when Arc holds it locked. `since`, if any, binds the query's one parameter; `row` answers
// false when no more rows are wanted. False unless every row wanted was read.
bool QueryArc(const base::FilePath& file,
              sql::Database::Tag tag,
              base::cstring_view query,
              std::optional<int64_t> since,
              base::FunctionRef<bool(sql::Statement&)> row);

// Directory holding Local State and profile folders for `source` under `root`.
base::FilePath SourceUserDataDir(const arc::BrowserSource& source, const base::FilePath& root);

// Path to a profile directory under `user_data` (`dir` empty: `user_data` itself, for root-level Opera installs).
base::FilePath SourceProfilePath(const base::FilePath& user_data, const std::string& dir);

// Arc's profile folders under its User Data ("Default", "Profile 1", ...), from its Local State.
std::vector<std::string> ArcProfiles(const base::FilePath& user_data);

// Blocking scan of history, saved-login count and extension metadata for `source` (`profile_dir` empty: all profiles).
// `safari_bookmarks_denied`: true when `~/Library/Safari/Bookmarks.plist` returned EPERM/EACCES, preventing
// Safari scans from touching `~/Library/Containers/com.apple.Safari/...` before Full Disk Access is confirmed.
base::DictValue ReadArcExtras(const arc::BrowserSource& source,
                              const base::FilePath& root,
                              const std::string& profile_dir,
                              bool quiet = false,
                              std::map<std::string, base::FilePath>* ext_profiles_out = nullptr,
                              bool safari_bookmarks_denied = false);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
