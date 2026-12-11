#ifndef CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_

#include <cstdint>
#include <optional>
#include <set>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/stack_allocated.h"

class BrowserWindowInterface;
class Profile;

namespace views {
class View;
}

namespace zan {

int EffectiveSidebarWidth(views::View* browser_view, int user_width);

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

// Active Space frame/titlebar background color (0xAARRGGBB, matching SkColor)
// synchronized from the native GPU sidebar surface to Chromium's frame chrome,
// MultiContentsBackgroundView, resize strip, and Windows compact topbar.
void SetFrameColorForBrowser(const BrowserWindowInterface* browser,
                             std::optional<uint32_t> argb);
std::optional<uint32_t> GetFrameColorForBrowser(
    const BrowserWindowInterface* browser);
uint64_t RegisterFrameColorChangedCallback(const BrowserWindowInterface* browser,
                                           base::RepeatingClosure callback);
void UnregisterFrameColorChangedCallback(const BrowserWindowInterface* browser,
                                         uint64_t token);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
