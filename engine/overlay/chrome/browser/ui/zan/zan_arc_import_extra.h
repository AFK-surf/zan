#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_

#include <optional>

#include "base/files/file_path.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

namespace zan {

// One of Arc's JSON files, size- and depth-capped; none when missing or not JSON (zan_arc_import.cc).
std::optional<arc::Json> ReadArcJson(const base::FilePath& path);

// Blocking scan of Arc history and extension metadata.
base::DictValue ReadArcExtras(const base::FilePath& root);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_H_
