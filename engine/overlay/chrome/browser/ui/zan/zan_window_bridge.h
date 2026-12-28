#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_

#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_site_controls_policy.h"

class BrowserWindowInterface;
class Profile;

namespace content {
class WebContents;
}

namespace zan {

struct SitePwaInfo {
  SitePwaState state = SitePwaState::kNone;
  std::string name;
  std::string app_id;
  bool can_uninstall = false;
};

bool SetTopToolbarVisible(BrowserWindowInterface* browser, bool visible);
base::DictValue GetSiteSecurityInfo(content::WebContents* wc,
                                    std::string& legacy_level);
bool OpenCertificateViewer(content::WebContents* wc);

// An empty value means failure. Destructive operations require the target
// returned by the snapshot or on-demand summary to still match.
using SiteReply = base::OnceCallback<void(base::Value)>;
bool IsCurrentSiteDocument(content::WebContents* wc);
void RequestSiteData(content::WebContents* wc,
                     std::optional<std::string> clear_origin,
                     base::RepeatingCallback<bool()> still_active,
                     SiteReply reply);
void UninstallSitePwa(content::WebContents* wc,
                      const std::string& app_id,
                      SiteReply reply);
base::ListValue GetSitePermissions(content::WebContents* wc);
SitePwaInfo GetSitePwaState(content::WebContents* wc);
bool SetSitePermission(content::WebContents* wc,
                       SitePermissionKey key,
                       SitePermissionSetting setting);
bool TriggerPwaAction(BrowserWindowInterface* browser, SitePwaAction action);

// Zan allows Automatic Picture-in-Picture by default. Migrates a regular
// profile's default from Ask to Allow once (never over a user's Allow/Block,
// never again after `kAutoPipDefaultAppliedPref`); a no-op otherwise.
void EnsureAutoPipDefaultApplied(Profile* profile);
// Settings' global switch: On only while a regular profile's default is Allow.
bool GetAutoPipDefaultEnabled(Profile* profile);
// Sets the default to Allow (on) or Block (off); false for non-regular profiles.
bool SetAutoPipDefaultEnabled(Profile* profile, bool enabled);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_
