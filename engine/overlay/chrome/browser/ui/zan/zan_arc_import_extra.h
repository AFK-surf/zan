#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/function_ref.h"
#include "base/strings/cstring_view.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "sql/database.h"

namespace sql {
class Statement;
}

namespace zan {

// One of Arc's JSON files, size- and depth-capped; none when missing or not JSON (zan_arc_import.cc).
std::optional<arc::Json> ReadArcJson(const base::FilePath& path);

// Blocking: the rows of one of Arc's SQLite files (History, Login Data), opened read-only, or a private copy (0600,
// deleted as this returns) when Arc holds it locked. `since`, if any, binds the query's one parameter; `row` answers
// false when no more rows are wanted. False unless every row wanted was read.
bool QueryArc(const base::FilePath& file,
              sql::Database::Tag tag,
              base::cstring_view query,
              std::optional<int64_t> since,
              base::FunctionRef<bool(sql::Statement&)> row);

// Arc's profile folders under its User Data ("Default", "Profile 1", ...), from its Local State.
std::vector<std::string> ArcProfiles(const base::FilePath& user_data);

// Blocking scan of Arc history, saved-login count and extension metadata.
base::DictValue ReadArcExtras(const base::FilePath& root);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
