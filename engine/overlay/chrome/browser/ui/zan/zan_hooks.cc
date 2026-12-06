#include "chrome/browser/ui/zan/zan_hooks.h"

#include <map>
#include <utility>

#include "base/no_destructor.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ui/zan/zan_switches.h"

namespace zan {

namespace {

int g_bypass_depth = 0;

std::map<const BrowserWindowInterface*, bool>& ToolbarHiddenMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, bool>> map;
  return *map;
}

std::map<const BrowserWindowInterface*, ShortcutHandler>& ShortcutHandlerMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, ShortcutHandler>>
      map;
  return *map;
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
  if (!browser) {
    return;
  }
  ToolbarHiddenMap()[browser] = hidden;
}

bool IsTopToolbarHiddenForBrowser(const BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled()) {
    return false;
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
}

void RegisterShortcutHandler(const BrowserWindowInterface* browser,
                             ShortcutHandler handler) {
  if (!browser) {
    return;
  }
  ShortcutHandlerMap()[browser] = std::move(handler);
}

void UnregisterShortcutHandler(const BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  ShortcutHandlerMap().erase(browser);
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
  auto it = ShortcutHandlerMap().find(browser);
  if (it == ShortcutHandlerMap().end() || !it->second) {
    return false;
  }
  return it->second.Run(action);
}

}  // namespace zan
