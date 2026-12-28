#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MAC_MENU_CONTROLLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MAC_MENU_CONTROLLER_H_

namespace zan {

// Rebuilds the main menu Chromium just built into Zan's (zan_mac_menu_policy.h)
// from -[AppController mainMenuCreated]; false, Chromium's left as built, with
// --disable-zan-shell, for a PWA's menu, or where a row it keeps is missing.
bool InstallZanMacMainMenu();
// AppController then bridges no Profiles, Bookmarks or Tab menu.
bool IsZanMacMainMenuInstalled();
// Zan's History rows out (false) while a HistoryMenuBridge is made, which
// NOTREACHED()s on any row it does not know, and back in (true) after.
void SetZanHistoryMenuItemsAttached(bool attached);
// Applies active custom shortcut overrides to Zan's macOS main menu items.
void SyncZanMacMainMenuShortcuts();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MAC_MENU_CONTROLLER_H_
