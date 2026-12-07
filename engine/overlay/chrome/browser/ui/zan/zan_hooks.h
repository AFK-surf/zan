#ifndef CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_

#include <cstdint>
#include <set>
#include <string>

#include "base/functional/callback.h"

class BrowserWindowInterface;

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

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_HOOKS_H_
