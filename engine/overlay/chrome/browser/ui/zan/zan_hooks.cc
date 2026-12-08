#include "chrome/browser/ui/zan/zan_hooks.h"

#include <map>
#include <utility>

#include "base/no_destructor.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_switches.h"

namespace zan {

namespace {

struct RegisteredShortcut {
  uint64_t token = 0;
  ShortcutHandler handler;
};

int g_bypass_depth = 0;
uint64_t g_next_shortcut_token = 1;

std::map<const BrowserWindowInterface*, bool>& ToolbarHiddenMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, bool>> map;
  return *map;
}

std::map<const BrowserWindowInterface*, RegisteredShortcut>& ShortcutHandlerMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, RegisteredShortcut>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, std::set<std::string>>&
DisabledShortcutsMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, std::set<std::string>>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, const BrowserWindowInterface*>&
MemberHostMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, const BrowserWindowInterface*>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, base::OnceClosure>&
MemberShellPromoters() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, base::OnceClosure>>
      map;
  return *map;
}

const Profile*& PendingMemberProfile() {
  static const Profile* profile = nullptr;
  return profile;
}

ExternalUrlRouter& ExternalUrlRouterSlot() {
  static base::NoDestructor<ExternalUrlRouter> router;
  return *router;
}

const char* MapCommandIdToAction(int command_id) {
  switch (command_id) {
    case IDC_FOCUS_LOCATION:
      return "focus_location";
    case IDC_FOCUS_SEARCH:
      return "command_palette";
    case IDC_NEW_TAB:
      return "new_tab";
    case IDC_TAB_SEARCH:
      return "search_tabs";
    case IDC_TOGGLE_VERTICAL_TABS:
      return "toggle_sidebar";
    case IDC_OPTIONS:
      return "open_settings";
    default:
      return nullptr;
  }
}

}  // namespace

ScopedBypassShortcutIntercept::ScopedBypassShortcutIntercept() {
  ++g_bypass_depth;
}

ScopedBypassShortcutIntercept::~ScopedBypassShortcutIntercept() {
  if (g_bypass_depth > 0) {
    --g_bypass_depth;
  }
}

void SetTopToolbarHiddenForBrowser(const BrowserWindowInterface* browser,
                                   bool hidden) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return;
  }
  ToolbarHiddenMap()[browser] = hidden;
}

bool IsTopToolbarHiddenForBrowser(const BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled() ||
      browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return false;
  }
  if (IsMemberBrowser(browser)) {
    return true;
  }
  auto it = ToolbarHiddenMap().find(browser);
  if (it != ToolbarHiddenMap().end()) {
    return it->second;
  }
  return IsTopToolbarHiddenByDefault();
}

void ClearTopToolbarStateForBrowser(const BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  ToolbarHiddenMap().erase(browser);
  DisabledShortcutsMap().erase(browser);
  MemberHostMap().erase(browser);
  for (auto it = MemberHostMap().begin(); it != MemberHostMap().end();) {
    if (it->second == browser) {
      it = MemberHostMap().erase(it);
    } else {
      ++it;
    }
  }
  MemberShellPromoters().erase(browser);
}

void SetDisabledShortcutsForBrowser(const BrowserWindowInterface* browser,
                                    std::set<std::string> disabled_actions) {
  if (!browser) {
    return;
  }
  if (disabled_actions.empty()) {
    DisabledShortcutsMap().erase(browser);
  } else {
    DisabledShortcutsMap()[browser] = std::move(disabled_actions);
  }
}

bool IsBrowserShortcutDisabled(const BrowserWindowInterface* browser,
                               const std::string& action) {
  if (!browser || action.empty()) {
    return false;
  }
  auto it = DisabledShortcutsMap().find(browser);
  return it != DisabledShortcutsMap().end() && it->second.contains(action);
}

uint64_t RegisterShortcutHandler(const BrowserWindowInterface* browser,
                                 ShortcutHandler handler) {
  if (!browser) {
    return 0;
  }
  const uint64_t token = g_next_shortcut_token++;
  ShortcutHandlerMap()[browser] = RegisteredShortcut{token, std::move(handler)};
  return token;
}

void UnregisterShortcutHandler(const BrowserWindowInterface* browser,
                               uint64_t token) {
  if (!browser || token == 0) {
    return;
  }
  auto it = ShortcutHandlerMap().find(browser);
  if (it != ShortcutHandlerMap().end() && it->second.token == token) {
    ShortcutHandlerMap().erase(it);
  }
}

bool TryHandleBrowserShortcut(const BrowserWindowInterface* browser,
                              int command_id) {
  if (!browser || !IsShellEnabled() || g_bypass_depth > 0) {
    return false;
  }
  const char* action = MapCommandIdToAction(command_id);
  if (!action) {
    return false;
  }
  // Route shortcuts triggered while a Route D member Browser holds OS focus
  // to its owning Host Browser's ZanShellView shortcut handler.
  const BrowserWindowInterface* target = GetHostForMemberBrowser(browser);
  if (!target) {
    target = browser;
  }
  if (IsBrowserShortcutDisabled(target, action)) {
    return false;
  }
  auto it = ShortcutHandlerMap().find(target);
  if (it == ShortcutHandlerMap().end() || !it->second.handler) {
    return false;
  }
  return it->second.handler.Run(action);
}

ScopedPendingMemberProfile::ScopedPendingMemberProfile(const Profile* profile)
    : prev_profile_(PendingMemberProfile()) {
  PendingMemberProfile() = profile;
}

ScopedPendingMemberProfile::~ScopedPendingMemberProfile() {
  PendingMemberProfile() = prev_profile_;
}

void RegisterMemberBrowser(const BrowserWindowInterface* browser,
                           const BrowserWindowInterface* host) {
  if (browser) {
    MemberHostMap()[browser] = (host && host != browser) ? host : nullptr;
  }
}

void UnregisterMemberBrowser(const BrowserWindowInterface* browser) {
  if (browser) {
    MemberHostMap().erase(browser);
  }
}

const BrowserWindowInterface* GetHostForMemberBrowser(
    const BrowserWindowInterface* browser) {
  if (!browser) {
    return nullptr;
  }
  const auto& map = MemberHostMap();
  auto it = map.find(browser);
  return it != map.end() ? it->second : nullptr;
}

bool IsMemberBrowser(const BrowserWindowInterface* browser) {
  // O(1) zero-overhead hot path in single-Profile mode (no command-line check).
  const Profile* pending = PendingMemberProfile();
  const auto& members = MemberHostMap();
  if (!browser || (!pending && members.empty())) {
    return false;
  }
  if (members.contains(browser)) {
    return true;
  }
  return pending && browser->GetProfile() == pending;
}

void RegisterMemberShellPromoter(const BrowserWindowInterface* browser,
                                 base::OnceClosure promoter) {
  if (!browser || !promoter) {
    return;
  }
  MemberShellPromoters()[browser] = std::move(promoter);
}

void UnregisterMemberShellPromoter(const BrowserWindowInterface* browser) {
  if (browser) {
    MemberShellPromoters().erase(browser);
  }
}

bool PromoteMemberShellForBrowser(const BrowserWindowInterface* browser) {
  if (!browser) {
    return false;
  }
  auto& promoters = MemberShellPromoters();
  auto it = promoters.find(browser);
  if (it == promoters.end()) {
    return false;
  }
  base::OnceClosure promoter = std::move(it->second);
  promoters.erase(it);
  if (!promoter) {
    return false;
  }
  std::move(promoter).Run();
  return true;
}

void RegisterExternalUrlRouter(ExternalUrlRouter router) {
  ExternalUrlRouterSlot() = std::move(router);
}

bool TryRouteExternalUrl(const GURL& url,
                         BrowserWindowInterface* source_browser,
                         bool is_untrusted_launch,
                         bool open_in_background) {
  if (!IsShellEnabled() || !url.is_valid()) {
    return false;
  }
  ExternalUrlRouter& router = ExternalUrlRouterSlot();
  if (!router) {
    return false;
  }
  return router.Run(url, source_browser, is_untrusted_launch,
                    open_in_background);
}

}  // namespace zan
