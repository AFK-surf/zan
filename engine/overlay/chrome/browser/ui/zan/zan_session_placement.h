#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SESSION_PLACEMENT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SESSION_PLACEMENT_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class BrowserWindowInterface;
namespace content {
class NavigationEntry;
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
  // The pin of the Profile this tab holds (ZanSharedStore `pinnedTabs`).
  std::string pin_id = {};
  // Asleep on this URL, to wake at `pinned_url` (ConsumePinnedWakeReset).
  std::string reset_from_url = {};
  bool operator==(const SessionPlacement&) const = default;
};

std::string SerializePlacement(const SessionPlacement& placement);
// Called by the native session reader/writer, including full journal rebuilds.
std::string SerializedTabPlacement(content::WebContents* tab);
std::string SerializedWindowSpace(BrowserWindowInterface* browser);
bool IsTabInWindowSpace(content::WebContents* tab, const std::string& space);
bool IsTabEssential(content::WebContents* tab);
std::string WindowSpace(BrowserWindowInterface* browser);
void RestoreTabPlacement(content::WebContents* tab,
                         const std::map<std::string, std::string>& extra);
// A pin the session left on another page comes back at its own: that one is
// added after `entries`' `selected`, and its index returned.
int RestoreAtPin(content::WebContents* tab,
                 std::vector<std::unique_ptr<content::NavigationEntry>>& entries,
                 int selected);
void RestoreWindowSpace(BrowserWindowInterface* browser,
                        const std::map<std::string, std::string>& extra);

// The sidebar consumes data once, when both the strip and sidebar exist.
// The session writer can still rebuild it before or after it is consumed.
std::optional<SessionPlacement> TakeRestoredPlacement(content::WebContents* tab);
std::optional<std::string> TakeRestoredWindowSpace(BrowserWindowInterface* browser);
void SaveTabPlacement(BrowserWindowInterface* browser, content::WebContents* tab,
                      const SessionPlacement& placement);
void SaveWindowSpace(BrowserWindowInterface* browser, const std::string& space);
std::string GetTabPlacementPinId(const content::WebContents* tab);
void ClearTabPinPlacementForLivePageTakeover(content::WebContents* tab);

// Ephemeral in-memory companion marker helpers stored in TabState (separate
// from `kTabPlacement`, never written to sessions or closed-tab history).
bool IsTabLivePageCompanion(const content::WebContents* tab);
bool IsLivePageCompanionSessionTabId(int tab_id);
std::string GetTabLivePageCompanionPinId(const content::WebContents* tab);
void SetTabLivePageCompanion(content::WebContents* tab,
                             const std::string& pin_id);
void ClearTabLivePageCompanion(content::WebContents* tab,
                               bool keep_session_excluded = false);
}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SESSION_PLACEMENT_H_
