#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_

#include <string>

#include "base/functional/callback.h"
#include "base/values.h"

class BrowserWindowInterface;
class Profile;

namespace content {
class WebContents;
}

namespace zan {

bool SetTopToolbarVisible(BrowserWindowInterface* browser, bool visible);
bool SetWindowThemeColor(Profile* profile, const std::string& rgb_hex);
base::DictValue GetSiteSecurityInfo(content::WebContents* wc);
bool OpenPageInfo(BrowserWindowInterface* browser, content::WebContents* wc);
std::string OpenLittleArc(Profile* profile, const std::string& raw_url);
bool PromoteWindowToMain(BrowserWindowInterface* current,
                         const std::string& source_window_id);
void OpenNewWindow(Profile* current_profile,
                   const std::string& profile_id,
                   base::OnceCallback<void(bool)> callback);
base::ListValue ListWindows(BrowserWindowInterface* current);
bool MoveTabToWindow(BrowserWindowInterface* source,
                     int tab_id,
                     const std::string& target_window_id);
std::string DetachTabToNewWindow(BrowserWindowInterface* source, int tab_id);
bool CanInstallPwa(BrowserWindowInterface* browser);
bool InstallPwa(BrowserWindowInterface* browser);
bool ToggleTabPictureInPicture(content::WebContents* wc);
std::string GetAutoPipMode(Profile* profile);
bool SetAutoPipMode(Profile* profile, const std::string& mode);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BRIDGE_H_
