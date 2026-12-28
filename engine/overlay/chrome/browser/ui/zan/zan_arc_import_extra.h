#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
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

using arc::OpenDbStatus;

struct JsonReadResult {
  std::optional<arc::Json> json;
  OpenDbStatus status = OpenDbStatus::kMissing;
};

// One look at a browser, while it lasts: all of it runs on one thread, so what each file answered is noted here by the
// functions that open them (ProbeImportRegularFile, ReadFileBytesExact, OpenArcDatabase): no reader has to hand it up.
class ScanReads {
 public:
  ScanReads();
  ScanReads(const ScanReads&) = delete;
  ScanReads& operator=(const ScanReads&) = delete;
  ~ScanReads();

  static ScanReads* Current();  // null outside a look

  arc::ScanAccessInput access;
  // Each `profiles.ini` read so far: many readers resolve a Firefox profile, and one look opens the file once.
  std::map<base::FilePath, std::pair<OpenDbStatus, std::string>> profile_lists;

 private:
  const base::AutoReset<ScanReads*> current_;
};

// Whether a regular file is there and opens. A pipe or a folder under its name is kError, and is not waited for.
// `note_ok` false: that it opened says nothing of the source, and is not noted (a refusal always is).
OpenDbStatus ProbeImportRegularFile(const base::FilePath& path, bool note_ok = true);

// Reads a regular file (no symlink or reparse point; `max_bytes` at most, 0: any size) from the one handle it was
// checked on.
OpenDbStatus ReadFileBytesExact(const base::FilePath& path, size_t max_bytes, std::string& out);

// Same as ReadArcJson, but preserves whether open failed due to missing vs EPERM/EACCES vs Windows lock vs error.
JsonReadResult ReadArcJsonWithStatus(const base::FilePath& path);

// Blocking: opens one of the source browser's SQLite files read-only (no symlinks, size-capped), falling back to a
// private 0600 copy (including -journal/-wal) when locked (kLocked: nor could it be copied).
OpenDbStatus OpenArcDatabase(const base::FilePath& file,
                             sql::Database::Tag tag,
                             size_t max_bytes,
                             base::FunctionRef<arc::QueryResult(sql::Database&)> fn);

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

// What the answer to every look says, here for one that reads nothing of the source: the platform, and whether Zan is
// the default browser.
base::DictValue UnreadExtras();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
