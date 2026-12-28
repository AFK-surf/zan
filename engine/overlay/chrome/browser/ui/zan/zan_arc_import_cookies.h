#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_COOKIES_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_COOKIES_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"
#include "net/cookies/canonical_cookie.h"

namespace zan {

class SharedSourceKey;

struct ZanArcImport::CookiesRead {
  std::vector<std::unique_ptr<net::CanonicalCookie>> cookies;
  arc::CookieTally tally;
  arc::CookieDbStatus db_status = arc::CookieDbStatus::kOk;
  arc::KeyStatus key = arc::KeyStatus::kOk;
};

struct CookieScanSummary {
  int count = 0;
  std::string error;  // empty when ok or missing; independent reason code otherwise
};

// Blocking, never asks for Keychain/DPAPI: counts non-expired cookies for the selected profile (Arc without explicit
// profile uses "Default" only, never merging multiple profiles).
CookieScanSummary CountArcCookies(const arc::BrowserSource& source,
                                  const base::FilePath& user_data,
                                  const std::string& profile_dir);

// Blocking: reads and decrypts cookies using `shared_key` (never prompts Keychain a second time).
std::unique_ptr<ZanArcImport::CookiesRead> ReadArcCookiesWithKey(const arc::BrowserSource* source,
                                                                 const base::FilePath& root,
                                                                 const std::string& profile_dir,
                                                                 SharedSourceKey& shared_key);

// Builds a `net::CanonicalCookie` from a source-neutral `arc::CookieRow` and plaintext value.
std::unique_ptr<net::CanonicalCookie> BuildCanonicalCookie(const arc::CookieRow& r, std::string_view value);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_COOKIES_H_
