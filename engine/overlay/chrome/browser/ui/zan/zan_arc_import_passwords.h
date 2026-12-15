#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"

namespace zan {

// Blocking, and never asks for Arc's key: how many saved logins the profiles' Login Data hold that an import would
// open (for the preview; a login two profiles hold counts twice).
int CountArcPasswords(const base::FilePath& user_data, const std::vector<std::string>& profiles);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_H_
