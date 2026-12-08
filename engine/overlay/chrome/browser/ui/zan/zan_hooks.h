#ifndef CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_

#include <cstdint>
#include <set>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/stack_allocated.h"
#include "url/gurl.h"

class BrowserWindowInterface;
class Profile;

namespace zan {

using ShortcutHandler = base::RepeatingCallback<bool(const std::string& action)>;

class ScopedBypassShortcutIntercept {
 public:
  ScopedBypassShortcutIntercept();
  ScopedBypassShortcutIntercept(const ScopedBypassShortcutIntercept&) = delete;
  ScopedBypassShortcutIntercept& operator=(const ScopedBypassShortcutIntercept&) = delete;
  ~ScopedBypassShortcutIntercept();
};

void SetTopToolbarHiddenForBrowser(const BrowserWindowInterface* browser,
                                   bool hidden);
bool IsTopToolbarHiddenForBrowser(const BrowserWindowInterface* browser);
void ClearTopToolbarStateForBrowser(const BrowserWindowInterface* browser);

uint64_t RegisterShortcutHandler(const BrowserWindowInterface* browser,
                                 ShortcutHandler handler);
void UnregisterShortcutHandler(const BrowserWindowInterface* browser,
                               uint64_t token);
bool TryHandleBrowserShortcut(const BrowserWindowInterface* browser,
                              int command_id);

void SetDisabledShortcutsForBrowser(const BrowserWindowInterface* browser,
                                    std::set<std::string> disabled_actions);
bool IsBrowserShortcutDisabled(const BrowserWindowInterface* browser,
                               const std::string& action);

// Route D single-window multi-Profile membership tracking.
// Member browsers are reparented as frameless content-area child widgets of a
// host browser; they render no sidebar, no top toolbar, and no OS window chrome.
class ScopedPendingMemberProfile {
  STACK_ALLOCATED();

 public:
  explicit ScopedPendingMemberProfile(const Profile* profile);
  ScopedPendingMemberProfile(const ScopedPendingMemberProfile&) = delete;
  ScopedPendingMemberProfile& operator=(const ScopedPendingMemberProfile&) =
      delete;
  ~ScopedPendingMemberProfile();

 private:
  const Profile* prev_profile_;
};

void RegisterMemberBrowser(const BrowserWindowInterface* browser,
                           const BrowserWindowInterface* host = nullptr);
void UnregisterMemberBrowser(const BrowserWindowInterface* browser);
bool IsMemberBrowser(const BrowserWindowInterface* browser);
const BrowserWindowInterface* GetHostForMemberBrowser(
    const BrowserWindowInterface* browser);

// Registers a one-shot callback owned by a member Browser's
// VerticalTabStripRegionView that mounts a full ZanShellView sidebar if that
// member must be promoted to a standalone top-level window (e.g. when host
// deletion cannot create a new Browser due to policy).
void RegisterMemberShellPromoter(const BrowserWindowInterface* browser,
                                 base::OnceClosure promoter);
void UnregisterMemberShellPromoter(const BrowserWindowInterface* browser);
bool PromoteMemberShellForBrowser(const BrowserWindowInterface* browser);

// Air Traffic Control (ATC) external HTTP(S) link router hook invoked from
// StartupBrowserCreatorImpl (command-line / direct external URLs) and
// app_controller_mac.mm (macOS AppleEvent external URLs).
using ExternalUrlRouter =
    base::RepeatingCallback<bool(const GURL& url,
                                 BrowserWindowInterface* source_browser,
                                 bool is_untrusted_launch,
                                 bool open_in_background)>;
void RegisterExternalUrlRouter(ExternalUrlRouter router);
bool TryRouteExternalUrl(const GURL& url,
                         BrowserWindowInterface* source_browser,
                         bool is_untrusted_launch,
                         bool open_in_background = false);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
