#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MAC_MENU_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MAC_MENU_POLICY_H_

#include <array>
#include <span>
#include <string_view>
#include <utility>

#include "chrome/browser/ui/zan/zan_space_shortcut_policy.h"

namespace zan::mac_menu {

// Pure C++20 policy for Zan's macOS menu bar (zan_mac_menu_controller.mm):
// each menu's rows and keys, and what each Zan row says and allows. Rows are
// Chromium's commands (kChromium, by IDC_ name), AppKit/Chromium rows kept
// as they are (kKept) or Zan rows (kZan, run by the window's sidebar). `key`
// is Zan's where `zan_key`, else Chromium's (named so no two rows share one).

enum Mod : unsigned { kCmd = 1u, kShift = 2u, kOpt = 4u, kCtrl = 8u };

struct Key {
  std::string_view key;  // "" none; "\t" tab; "\b" delete
  unsigned mods = 0;
  constexpr bool none() const { return key.empty(); }
  constexpr bool operator==(const Key&) const = default;
};

// AppKit's form: a shifted letter is the capital, Shift out of the mask (as
// Chromium writes ⇧⌘W, which AppController looks for).
struct CocoaKey {
  char key = 0;
  unsigned mods = 0;
};
constexpr CocoaKey ToCocoaKey(Key k) {
  if (k.none()) return {};
  char c = k.key[0];
  unsigned mods = k.mods;
  if ((mods & kShift) && c >= 'a' && c <= 'z') {
    c = static_cast<char>(c - 'a' + 'A');
    mods &= ~static_cast<unsigned>(kShift);
  }
  return {c, mods};
}

enum class Action : int {
  kNone = 0,
  kAbout, kCheckForUpdates, kSettings, kImport, kDeleteBrowsingData,
  kAppearanceSystem, kAppearanceLight, kAppearanceDark,
  kToggleTopToolbar, kToggleSplit, kSwapSplit, kBoostSite,
  kNewSpace, kEditSpaceTheme, kManageSpaces, kNextSpace, kPreviousSpace,
  kSelectSpace,  // the Nth Space of the list (its index rides beside it)
  kTogglePin, kToggleFavorite, kNewFolder, kToggleMute, kUnloadTab,
  kResetPinnedTab, kArchiveTab, kClearUnpinned,
  kViewArchive, kLibrary, kBoosts, kBookmarks, kKeyboardShortcuts,
  kReleaseNotes,
  kCount,
};

enum class Kind { kSeparator, kChromium, kKept, kZan, kAppearance, kSpaceList };

struct Item {
  Kind kind = Kind::kSeparator;
  std::string_view title;
  std::string_view chrome;  // kChromium: the IDC_ constant's name
  std::string_view kept;    // kKept: which row
  Action action = Action::kNone;
  Key key;
  bool zan_key = false;  // Zan sets `key` (else it is Chromium's own)
  bool alternate = false;
};

constexpr Item Sep() {
  return {};
}
constexpr Item Cmd(std::string_view title, std::string_view chrome,
                   Key key = {}, bool zan_key = false, bool alternate = false) {
  return {Kind::kChromium, title, chrome, {}, Action::kNone, key, zan_key,
          alternate};
}
constexpr Item Kept(std::string_view kept, std::string_view title,
                    Key key = {}, bool zan_key = false, bool alternate = false) {
  return {Kind::kKept, title, {}, kept, Action::kNone, key, zan_key, alternate};
}
constexpr Item Zan(Action action, std::string_view title, Key key = {}) {
  return {Kind::kZan, title, {}, {}, action, key, !key.none(), false};
}
constexpr Item Special(Kind kind, std::string_view title) {
  return {kind, title, {}, {}, Action::kNone, {}, false, false};
}

struct Menu {
  std::string_view title;
  std::span<const Item> items;  // empty for Edit, which stays Chromium's
};

// Rows of Chromium's History menu HistoryMenuBridge fills (its tags kept).
inline constexpr std::string_view kHistoryClosedSeparator = "historyClosedSep";
inline constexpr std::string_view kHistoryClosedTitle = "historyClosedTitle";
inline constexpr std::string_view kHistoryVisitedSeparator = "historyVisitedSep";
inline constexpr std::string_view kHistoryVisitedTitle = "historyVisitedTitle";
inline constexpr std::string_view kHistoryFullSeparator = "historyFullSep";

inline constexpr Item kAppItems[] = {
    Zan(Action::kAbout, "About Zan"),
    Zan(Action::kCheckForUpdates, "Check for Updates\xE2\x80\xA6"), Sep(),
    Zan(Action::kSettings, "Settings\xE2\x80\xA6", {",", kCmd}),
    Zan(Action::kImport, "Import from Another Browser\xE2\x80\xA6"),
    Zan(Action::kDeleteBrowsingData, "Delete Browsing Data\xE2\x80\xA6",
        {"\b", kCmd | kShift}), Sep(),
    Kept("services", "Services"), Sep(),
    Kept("hide", "Hide Zan", {"h", kCmd}),
    Kept("hideOthers", "Hide Others", {"h", kCmd | kOpt}),
    Kept("showAll", "Show All"), Sep(),
    Kept("confirmQuit", "Warn Before Quitting"), Sep(),
    Kept("quit", "Quit Zan", {"q", kCmd}),
};

inline constexpr Item kFileItems[] = {
    Cmd("New Tab\xE2\x80\xA6", "IDC_NEW_TAB", {"t", kCmd}),
    Cmd("New Window", "IDC_NEW_WINDOW", {"n", kCmd}),
    Cmd("New Private Window", "IDC_NEW_INCOGNITO_WINDOW", {"n", kCmd | kShift}),
    Cmd("Reopen Closed Tab", "IDC_RESTORE_TAB", {"t", kCmd | kShift}), Sep(),
    Cmd("Command Bar\xE2\x80\xA6", "IDC_FOCUS_SEARCH", {"k", kCmd}, true),
    Cmd("Open Location\xE2\x80\xA6", "IDC_FOCUS_LOCATION", {"l", kCmd}),
    Cmd("Open File\xE2\x80\xA6", "IDC_OPEN_FILE", {"o", kCmd}), Sep(),
    Cmd("Close Tab", "IDC_CLOSE_TAB", {"w", kCmd}),
    Kept("closeWindow", "Close Window", {"w", kCmd | kShift}),
    Kept("closeAll", "Close All", {"w", kCmd | kShift | kOpt}, false, true),
    Sep(),
    Cmd("Save Page As\xE2\x80\xA6", "IDC_SAVE_PAGE", {"s", kCmd | kShift}),
    Kept("share", "Share"), Sep(),
    Cmd("Print\xE2\x80\xA6", "IDC_PRINT", {"p", kCmd}),
    Cmd("Print Using System Dialog\xE2\x80\xA6", "IDC_BASIC_PRINT",
        {"p", kCmd | kOpt}, false, true),
};

inline constexpr Item kViewItems[] = {
    Special(Kind::kAppearance, "Appearance"),
    Cmd("Hide Sidebar", "IDC_TOGGLE_VERTICAL_TABS", {"s", kCmd}),
    Zan(Action::kToggleTopToolbar, "Show Top Toolbar"), Sep(),
    Cmd("Stop", "IDC_STOP", {".", kCmd}),
    Cmd("Reload This Page", "IDC_RELOAD", {"r", kCmd}),
    Cmd("Force Reload This Page", "IDC_RELOAD_BYPASSING_CACHE",
        {"r", kCmd | kShift}, false, true), Sep(),
    Zan(Action::kToggleSplit, "Add to Split View"),
    Zan(Action::kSwapSplit, "Swap Split Panes"), Sep(),
    Cmd("Actual Size", "IDC_ZOOM_NORMAL", {"0", kCmd}),
    Cmd("Zoom In", "IDC_ZOOM_PLUS", {"+", kCmd}),
    Cmd("Zoom Out", "IDC_ZOOM_MINUS", {"-", kCmd}), Sep(),
    Zan(Action::kBoostSite, "Boost This Site\xE2\x80\xA6"), Sep(),
    Kept("developer", "Developer"), Sep(),
    Kept("fullscreen", "Enter Full Screen", {"f", kCmd | kCtrl}, true),
};

// View › Appearance ▸ (Settings › General › Theme, both ways).
inline constexpr Item kAppearanceItems[] = {
    Zan(Action::kAppearanceSystem, "System"),
    Zan(Action::kAppearanceLight, "Light"),
    Zan(Action::kAppearanceDark, "Dark"),
};

inline constexpr Item kSpacesItems[] = {
    Zan(Action::kNewSpace, "New Space\xE2\x80\xA6"),
    Zan(Action::kEditSpaceTheme, "Edit Space Theme\xE2\x80\xA6"),
    Zan(Action::kManageSpaces, "Manage Spaces & Profiles\xE2\x80\xA6"), Sep(),
    Zan(Action::kNextSpace, "Next Space"),
    Zan(Action::kPreviousSpace, "Previous Space"),
    Special(Kind::kSpaceList, ""),  // a separator, shown over the listed Spaces
};

inline constexpr Item kTabsItems[] = {
    Cmd("Search Open Tabs\xE2\x80\xA6", "IDC_TAB_SEARCH", {"a", kCmd | kShift}),
    Sep(),
    Zan(Action::kTogglePin, "Pin Tab"),
    Zan(Action::kToggleFavorite, "Add to Favorites"),
    Zan(Action::kNewFolder, "New Folder"),
    Cmd("Duplicate Tab", "IDC_DUPLICATE_TAB"),
    Zan(Action::kToggleMute, "Mute Tab"),
    Zan(Action::kUnloadTab, "Unload Tab"),
    Zan(Action::kResetPinnedTab, "Reset Pinned Tab"), Sep(),
    Cmd("Next Tab", "IDC_CYCLE_TO_NEXT_TAB", {"\t", kCtrl}),
    Cmd("Previous Tab", "IDC_CYCLE_TO_PREV_TAB", {"\t", kCtrl | kShift}),
    Cmd("Move Tab to New Window", "IDC_MOVE_TAB_TO_NEW_WINDOW"), Sep(),
    Zan(Action::kArchiveTab, "Archive Tab"),
    Zan(Action::kClearUnpinned, "Clear Unpinned Tabs"),
};

inline constexpr Item kHistoryItems[] = {
    Cmd("Back", "IDC_BACK", {"[", kCmd}),
    Cmd("Forward", "IDC_FORWARD", {"]", kCmd}),
    Kept(kHistoryClosedSeparator, ""),
    Kept(kHistoryClosedTitle, "Recently Closed"),
    Kept(kHistoryVisitedSeparator, ""),
    Kept(kHistoryVisitedTitle, "Recently Visited"),
    Kept(kHistoryFullSeparator, ""),
    Cmd("Show Full History", "IDC_SHOW_HISTORY", {"y", kCmd}),
    Zan(Action::kViewArchive, "View Archive"),
};

inline constexpr Item kWindowItems[] = {
    Kept("minimize", "Minimize", {"m", kCmd}),
    Kept("zoomWindow", "Zoom"), Sep(),
    Zan(Action::kLibrary, "Library"),
    Cmd("Downloads", "IDC_SHOW_DOWNLOADS", {"j", kCmd | kShift}),
    Cmd("Extensions", "IDC_MANAGE_EXTENSIONS"),
    Zan(Action::kBoosts, "Boosts"),
    Zan(Action::kBookmarks, "Bookmarks", {"b", kCmd | kOpt}),
    Cmd("Task Manager", "IDC_TASK_MANAGER_MAIN_MENU"), Sep(),
    Kept("bringAllToFront", "Bring All to Front"), Sep(),
};

inline constexpr Item kHelpItems[] = {
    Zan(Action::kKeyboardShortcuts, "Keyboard Shortcuts"),
    Zan(Action::kReleaseNotes, "Release Notes"),
};

inline constexpr std::array<Menu, 9> kMenus = {{
    {"Zan", kAppItems},
    {"File", kFileItems},
    {"Edit", {}},
    {"View", kViewItems},
    {"Spaces", kSpacesItems},
    {"Tabs", kTabsItems},
    {"History", kHistoryItems},
    {"Window", kWindowItems},
    {"Help", kHelpItems},
}};

// Edit stays Chromium's (AppKit's text rows, Spelling, Substitutions,
// Transformations, Speech, the Dictation and Emoji rows AppKit adds) with
// Copy URL under Copy, and Find without "Search the Web…" (IDC_FOCUS_SEARCH,
// which is the Command Bar, under File) or the separator under it.
inline constexpr Item kEditCopyUrl =
    Cmd("Copy URL", "IDC_COPY_URL", {"c", kCmd | kShift}, true);
inline constexpr std::string_view kEditFindRemoved = "IDC_FOCUS_SEARCH";

// The Space list: its first nine rows carry ⌃1…⌃9, the keys the Spaces have.
constexpr Key SpaceKey(int index) {
  constexpr std::string_view kDigits = "123456789";
  static_assert(kDigits.size() == kSpaceShortcutCount);
  if (index < 0 || index >= kSpaceShortcutCount) {
    return {};
  }
  return {kDigits.substr(static_cast<size_t>(index), 1), kCtrl};
}

// The Space `step` (+1 next, -1 previous) from `active` among `count`, round
// the end; -1 where there is nowhere to go.
constexpr int StepSpace(int active, int count, int step) {
  if (count < 2) return -1;
  const int from = active >= 0 && active < count ? active : 0;
  return ((from + step) % count + count) % count;
}

enum class Theme { kSystem, kLight, kDark };

// What the window under the menu bar says (the window's Zan sidebar fills it;
// none when no Zan window is in front).
struct Context {
  bool has_window = false, is_private = false;
  bool page_empty = true;      // no page: the empty tab, or no tab
  bool page_internal = false;  // not an http(s) page
  bool tab_pinned = false, tab_favorite = false, tab_muted = false;
  bool tab_unloaded = false, tab_has_pinned_url = false, in_split = false;
  bool update_ready = false, top_toolbar_visible = false;
  // No window, none in front, and AppController may open one: the app's rows
  // open a Zan window first (never Chromium's Settings).
  bool can_open_app_action = false;
  int space_count = 0, active_space = -1;
  Theme theme = Theme::kSystem;
};

struct State {
  bool enabled = false;
  bool checked = false;
  std::string_view title;  // "" keeps the row's own
};
constexpr State St(bool enabled, bool checked = false,
                   std::string_view title = {}) {
  return State{enabled, checked, title};
}

constexpr State Evaluate(Action action, const Context& c, int index = -1) {
  const bool win = c.has_window;
  const bool open = win && !c.is_private;  // not in a private window
  const bool page = win && !c.page_empty;
  switch (action) {
    case Action::kAbout:
    case Action::kSettings:
    case Action::kKeyboardShortcuts:
    case Action::kReleaseNotes: return St(win || c.can_open_app_action);
    case Action::kCheckForUpdates:
      return St(win || c.can_open_app_action, false,
              c.update_ready ? "Restart to Update"
                             : "Check for Updates\xE2\x80\xA6");
    case Action::kImport:
    case Action::kDeleteBrowsingData:
    case Action::kNewSpace:
    case Action::kEditSpaceTheme:
    case Action::kManageSpaces:
    case Action::kNewFolder:
    case Action::kClearUnpinned:
    case Action::kViewArchive:
    case Action::kLibrary:
    case Action::kBoosts:
    case Action::kBookmarks: return St(open);
    case Action::kAppearanceSystem: return St(win, c.theme == Theme::kSystem);
    case Action::kAppearanceLight: return St(win, c.theme == Theme::kLight);
    case Action::kAppearanceDark: return St(win, c.theme == Theme::kDark);
    case Action::kToggleTopToolbar:
      return St(win, false,
              c.top_toolbar_visible ? "Hide Top Toolbar" : "Show Top Toolbar");
    case Action::kToggleSplit:
      return St(win && (c.in_split || !c.page_empty), false,
              c.in_split ? "Exit Split View" : "Add to Split View");
    case Action::kSwapSplit: return St(win && c.in_split);
    case Action::kBoostSite:
      return St(open && !c.page_empty && !c.page_internal);
    case Action::kNextSpace:
    case Action::kPreviousSpace: return St(open && c.space_count >= 2);
    case Action::kSelectSpace:
      return St(open && index >= 0 && index < c.space_count,
                open && index == c.active_space);
    case Action::kTogglePin:
      // (a private window unpins but pins nothing new, as the sidebar's menu)
      return St(page && (!c.is_private || c.tab_pinned), false,
                c.tab_pinned ? "Unpin Tab" : "Pin Tab");
    case Action::kToggleFavorite:
      return St(open && !c.page_empty, false,
              c.tab_favorite ? "Remove from Favorites" : "Add to Favorites");
    case Action::kToggleMute:
      return St(page, false, c.tab_muted ? "Unmute Tab" : "Mute Tab");
    case Action::kUnloadTab: return St(page && !c.tab_unloaded);
    case Action::kResetPinnedTab:
      return St(page && c.tab_pinned && c.tab_has_pinned_url);
    case Action::kArchiveTab: return St(open && !c.page_empty);
    case Action::kNone:
    case Action::kCount:
      break;
  }
  return {};
}

// What the sidebar is asked to do for Zan's own panels (`hostUiAction`).
constexpr std::string_view HostUiActionFor(Action action) {
  constexpr std::pair<Action, std::string_view> kAsks[] = {
      {Action::kAppearanceSystem, "theme:system"},
      {Action::kAppearanceLight, "theme:light"},
      {Action::kAppearanceDark, "theme:dark"}, {Action::kNewSpace, "newSpace"},
      {Action::kNewFolder, "newFolder"}, {Action::kLibrary, "library:spaces"},
      {Action::kClearUnpinned, "clearToday"},
      {Action::kViewArchive, "library:archive"},
      {Action::kBoosts, "library:boosts"}};
  for (const auto& [a, ask] : kAsks) {
    if (a == action) return ask;
  }
  return {};
}

constexpr Theme ParseTheme(std::string_view theme) {
  return theme == "light" ? Theme::kLight
         : theme == "dark" ? Theme::kDark
                           : Theme::kSystem;
}

inline constexpr std::string_view kReleaseNotesUrl = "https://zan.bz/changelog";

}  // namespace zan::mac_menu

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MAC_MENU_POLICY_H_
