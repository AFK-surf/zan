#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SESSION_PLACEMENT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SESSION_PLACEMENT_H_

#include <map>
#include <optional>
#include <string>

class BrowserWindowInterface;
namespace content {
class WebContents;
}

namespace zan {

inline constexpr char kTabPlacement[] = "zan.tabPlacement";
inline constexpr char kWindowSpace[] = "zan.activeSpace";

struct SessionPlacement {
  std::string space_id;
  std::string folder_id;
  std::string pinned_url = {};
  std::string essential_id = {};
  bool operator==(const SessionPlacement&) const = default;
};

// Called by the native session reader/writer, including full journal rebuilds.
std::string SerializedTabPlacement(content::WebContents* tab);
std::string SerializedWindowSpace(BrowserWindowInterface* browser);
bool IsTabInWindowSpace(content::WebContents* tab, const std::string& space);
bool IsTabEssential(content::WebContents* tab);
std::string WindowSpace(BrowserWindowInterface* browser);
void RestoreTabPlacement(content::WebContents* tab,
                         const std::map<std::string, std::string>& extra);
void RestoreWindowSpace(BrowserWindowInterface* browser,
                        const std::map<std::string, std::string>& extra);

// The sidebar consumes data once, when both the strip and sidebar exist.
// The session writer can still rebuild it before or after it is consumed.
std::optional<SessionPlacement> TakeRestoredPlacement(content::WebContents* tab);
std::optional<std::string> TakeRestoredWindowSpace(BrowserWindowInterface* browser);
void SaveTabPlacement(BrowserWindowInterface* browser, content::WebContents* tab,
                      const SessionPlacement& placement);
void SaveWindowSpace(BrowserWindowInterface* browser, const std::string& space);
}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SESSION_PLACEMENT_H_
