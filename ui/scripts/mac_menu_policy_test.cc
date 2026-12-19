// Zan's macOS menu bar (`zan_mac_menu_policy.h`): the nine menus in order,
// the rows each holds, no Chrome/Google leftovers and no Chromium Settings,
// no two rows on the same keys, and what each Zan row says and allows in a
// normal or private window, on the empty tab, with no window, in split view,
// with an update ready and with one or many Spaces.
// Evidence tier: Mock host (the policy alone; not Real Chromium 160).

#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "chrome/browser/ui/zan/zan_mac_menu_policy.h"

namespace {

using namespace zan::mac_menu;

const Menu& MenuOf(std::string_view title) {
  for (const Menu& m : kMenus) {
    if (m.title == title) {
      return m;
    }
  }
  assert(false);
  return kMenus[0];
}

bool HasTitle(std::string_view menu, std::string_view title) {
  for (const Item& it : MenuOf(menu).items) {
    if (it.title == title) {
      return true;
    }
  }
  return false;
}

bool HasChrome(std::string_view idc) {
  for (const Menu& m : kMenus) {
    for (const Item& it : m.items) {
      if (it.kind == Kind::kChromium && it.chrome == idc) {
        return true;
      }
    }
  }
  return kEditCopyUrl.chrome == idc;
}

const Item* FindAction(Action a) {
  for (const Menu& m : kMenus) {
    for (const Item& it : m.items) {
      if (it.kind == Kind::kZan && it.action == a) {
        return &it;
      }
    }
  }
  return nullptr;
}

bool Contains(std::string_view hay, std::string_view needle) {
  return hay.find(needle) != std::string_view::npos;
}

}  // namespace

int main() {
  // 1. Nine menus, in this order, no Bookmarks / Profiles / Tab menu.
  constexpr std::string_view kOrder[] = {"Zan",  "File",    "Edit",
                                         "View", "Spaces",  "Tabs",
                                         "History", "Window", "Help"};
  static_assert(kMenus.size() == 9);
  for (size_t i = 0; i < kMenus.size(); ++i) {
    assert(kMenus[i].title == kOrder[i]);
    assert(kMenus[i].title != "Bookmarks" && kMenus[i].title != "Profiles" &&
           kMenus[i].title != "Tab");
  }
  // Edit is Chromium's own (patched in place); every other menu is listed.
  for (const Menu& m : kMenus) {
    assert((m.title == "Edit") == m.items.empty());
  }

  // 2. No Chromium Settings, no Troubleshooting, no Google Help, no Chrome
  //    leftovers anywhere.
  constexpr std::string_view kBanned[] = {
      "Chromium Settings", "Troubleshooting", "Zan Help", "Chrome",
      "Google", "Bookmarks Bar", "Toolbar in Full Screen", "Full URLs",
      "Image Search", "AI Mode", "Search Shortcuts", "Collapse Vertical Tabs",
      "Touch Bar", "Cast", "Isolated", "Name Window", "Show as Tab", "Home",
      "Group Tab", "to the Right", "Close Other Tabs", "Search the Web",
      "Preferences"};
  for (const Menu& m : kMenus) {
    for (const Item& it : m.items) {
      for (std::string_view banned : kBanned) {
        assert(!Contains(it.title, banned));
      }
    }
  }
  constexpr std::string_view kBannedIdc[] = {
      "IDC_OPTIONS",              // Chromium's Settings window
      "IDC_HELP_PAGE_VIA_MENU",   // Google Help
      "IDC_SHOW_BOOKMARK_BAR",    "IDC_TOGGLE_FULLSCREEN_TOOLBAR",
      "IDC_SHOW_FULL_URLS",       "IDC_SHOW_GOOGLE_LENS_SHORTCUT",
      "IDC_SHOW_AI_MODE_OMNIBOX_BUTTON", "IDC_SHOW_SEARCH_TOOLS",
      "IDC_TOGGLE_VERTICAL_TABS_COLLAPSE", "IDC_ROUTE_MEDIA",
      "IDC_NEW_ISOLATED_WINDOW",  "IDC_NAME_WINDOW", "IDC_SHOW_AS_TAB",
      "IDC_HOME",                 "IDC_NEW_TAB_TO_RIGHT",
      "IDC_WINDOW_CLOSE_OTHER_TABS", "IDC_WINDOW_CLOSE_TABS_TO_RIGHT",
      "IDC_WINDOW_GROUP_TAB",     "IDC_NEW_SPLIT_TAB",
      "IDC_SHOW_BOOKMARK_MANAGER",  // Window › Bookmarks is Zan's (private)
      "IDC_CLEAR_BROWSING_DATA",    // Zan's row (off in a private window)
  };
  for (std::string_view idc : kBannedIdc) {
    assert(!HasChrome(idc));
  }
  assert(kEditFindRemoved == "IDC_FOCUS_SEARCH");

  // 3. No two rows share keys (an alternate differs by its modifiers), and
  //    ⌘L is Open Location's alone (Collapse Vertical Tabs is gone).
  std::set<std::pair<std::string, unsigned>> keys;
  auto add_key = [&](const Item& it) {
    if (it.key.none()) {
      return;
    }
    const bool inserted =
        keys.insert({std::string(it.key.key), it.key.mods}).second;
    if (!inserted) {
      std::fprintf(stderr, "duplicate key for %.*s\n",
                   static_cast<int>(it.title.size()), it.title.data());
    }
    assert(inserted);
  };
  for (const Menu& m : kMenus) {
    for (const Item& it : m.items) {
      add_key(it);
    }
  }
  add_key(kEditCopyUrl);
  for (int i = 0; i < zan::kSpaceShortcutCount; ++i) {
    const Key k = SpaceKey(i);
    assert(k.mods == kCtrl && k.key.size() == 1 && k.key[0] == '1' + i);
    assert(keys.insert({std::string(k.key), k.mods}).second);
  }
  assert(SpaceKey(-1).none() && SpaceKey(zan::kSpaceShortcutCount).none());
  // Edit's own AppKit keys (⌘Z ⇧⌘Z ⌘X ⌘C ⌘V ⌥⇧⌘V ⌘A ⌘F ⌘G ⇧⌘G ⌘E ⌘J ⌘: ⌘;).
  for (const auto& [k, mods] : std::initializer_list<std::pair<const char*, unsigned>>{
           {"z", kCmd}, {"z", kCmd | kShift}, {"x", kCmd}, {"c", kCmd},
           {"v", kCmd}, {"v", kCmd | kShift | kOpt}, {"a", kCmd}, {"f", kCmd},
           {"g", kCmd}, {"g", kCmd | kShift}, {"e", kCmd}, {"j", kCmd},
           {":", kCmd}, {";", kCmd}}) {
    assert(keys.insert({k, mods}).second);
  }
  // Developer's (⌥⌘U ⌥⌘I ⌥⌘C ⌥⌘J).
  for (const char* k : {"u", "i", "c", "j"}) {
    assert(keys.insert({k, kCmd | kOpt}).second);
  }

  // 4. The rows the menus must hold, each on its keys.
  struct Want {
    std::string_view menu;
    std::string_view title;
    Key key;
  };
  constexpr Want kWant[] = {
      {"Zan", "Settings\xE2\x80\xA6", {",", kCmd}},
      {"Zan", "Delete Browsing Data\xE2\x80\xA6", {"\b", kCmd | kShift}},
      {"Zan", "Quit Zan", {"q", kCmd}},
      {"File", "New Tab\xE2\x80\xA6", {"t", kCmd}},
      {"File", "New Private Window", {"n", kCmd | kShift}},
      {"File", "Command Bar\xE2\x80\xA6", {"k", kCmd}},
      {"File", "Open Location\xE2\x80\xA6", {"l", kCmd}},
      {"File", "Close Tab", {"w", kCmd}},
      {"File", "Close Window", {"w", kCmd | kShift}},
      {"File", "Save Page As\xE2\x80\xA6", {"s", kCmd | kShift}},
      {"View", "Hide Sidebar", {"s", kCmd}},
      {"View", "Stop", {".", kCmd}},
      {"View", "Enter Full Screen", {"f", kCmd | kCtrl}},
      {"Tabs", "Search Open Tabs\xE2\x80\xA6", {"a", kCmd | kShift}},
      {"Tabs", "Next Tab", {"\t", kCtrl}},
      {"Tabs", "Previous Tab", {"\t", kCtrl | kShift}},
      {"History", "Back", {"[", kCmd}},
      {"History", "Show Full History", {"y", kCmd}},
      {"Window", "Downloads", {"j", kCmd | kShift}},
      {"Window", "Bookmarks", {"b", kCmd | kOpt}},
      {"Window", "Minimize", {"m", kCmd}},
  };
  for (const Want& w : kWant) {
    bool found = false;
    for (const Item& it : MenuOf(w.menu).items) {
      if (it.title == w.title) {
        assert(it.key == w.key);
        found = true;
      }
    }
    assert(found);
  }
  assert(kEditCopyUrl.title == "Copy URL" && kEditCopyUrl.zan_key &&
         (kEditCopyUrl.key == Key{"c", kCmd | kShift}));
  // Help keeps only these two (AppKit adds its own search field).
  assert(MenuOf("Help").items.size() == 2);
  assert(HasTitle("Help", "Keyboard Shortcuts") &&
         HasTitle("Help", "Release Notes"));
  // Task Manager stays in Window; Spaces opens with New Space.
  assert(HasTitle("Window", "Task Manager"));
  assert(MenuOf("Spaces").items.front().action == Action::kNewSpace);
  assert(MenuOf("Spaces").items.back().kind == Kind::kSpaceList);
  // (the list's own marker is its separator, hidden with no Space listed)
  assert(MenuOf("Spaces").items.end()[-2].kind != Kind::kSeparator);
  // History keeps HistoryMenuBridge's five rows, in its order.
  {
    std::string_view seen[5];
    int n = 0;
    for (const Item& it : MenuOf("History").items) {
      if (it.kind == Kind::kKept) {
        seen[n++] = it.kept;
      }
    }
    assert(n == 5 && seen[0] == kHistoryClosedSeparator &&
           seen[1] == kHistoryClosedTitle &&
           seen[2] == kHistoryVisitedSeparator &&
           seen[3] == kHistoryVisitedTitle && seen[4] == kHistoryFullSeparator);
  }
  // An alternate follows a row on the same key with fewer modifiers.
  for (const Menu& m : kMenus) {
    for (size_t i = 0; i < m.items.size(); ++i) {
      if (!m.items[i].alternate) {
        continue;
      }
      assert(i > 0);
      const Item& prev = m.items[i - 1];
      assert(prev.key.key == m.items[i].key.key &&
             (prev.key.mods & m.items[i].key.mods) == prev.key.mods &&
             prev.key.mods != m.items[i].key.mods);
    }
  }
  // Every Zan row has an action; every Chromium row names its IDC_.
  for (const Menu& m : kMenus) {
    for (const Item& it : m.items) {
      if (it.kind == Kind::kZan) {
        assert(it.action != Action::kNone && !it.title.empty());
      }
      if (it.kind == Kind::kChromium) {
        assert(it.chrome.starts_with("IDC_"));
      }
      // A row Zan keys is a row Zan says it keys.
      if (it.zan_key) {
        assert(!it.key.none());
      }
    }
  }

  // 5. AppKit's form: a shifted letter is the capital, Shift dropped.
  static_assert(ToCocoaKey({"w", kCmd | kShift}).key == 'W');
  static_assert(ToCocoaKey({"w", kCmd | kShift}).mods == kCmd);
  static_assert(ToCocoaKey({"\b", kCmd | kShift}).mods == (kCmd | kShift));
  static_assert(ToCocoaKey({"\t", kCtrl | kShift}).key == '\t');
  static_assert(ToCocoaKey({}).key == 0);

  // 6. No window in front: only the app's own rows stay, the window's go off.
  {
    const Context none;
    for (int a = 1; a < static_cast<int>(Action::kCount); ++a) {
      assert(!Evaluate(static_cast<Action>(a), none, 0).enabled);
    }
    for (const Action a : {Action::kAbout, Action::kCheckForUpdates,
                           Action::kSettings, Action::kImport,
                           Action::kKeyboardShortcuts, Action::kReleaseNotes}) {
      assert(FindAction(a) != nullptr);
    }
    // With no window at all, and a new one allowed, the app's rows open one
    // first; the window's rows (and Import, Delete Browsing Data) stay off.
    Context app = none;
    app.can_open_app_action = true;
    for (int a = 1; a < static_cast<int>(Action::kCount); ++a) {
      const Action act = static_cast<Action>(a);
      const bool app_row = act == Action::kAbout || act == Action::kSettings ||
                           act == Action::kCheckForUpdates ||
                           act == Action::kKeyboardShortcuts ||
                           act == Action::kReleaseNotes;
      assert(Evaluate(act, app, 0).enabled == app_row);
    }
  }

  // 7. A normal window on a page.
  Context c;
  c.has_window = true;
  c.page_empty = false;
  c.space_count = 3;
  c.active_space = 1;
  for (int a = 1; a < static_cast<int>(Action::kCount); ++a) {
    const Action act = static_cast<Action>(a);
    const State s = Evaluate(act, c, 0);
    const bool off = act == Action::kSwapSplit || act == Action::kResetPinnedTab;
    assert(s.enabled == !off);
  }
  assert(Evaluate(Action::kCheckForUpdates, c).title ==
         "Check for Updates\xE2\x80\xA6");
  assert(Evaluate(Action::kTogglePin, c).title == "Pin Tab");
  assert(Evaluate(Action::kToggleFavorite, c).title == "Add to Favorites");
  assert(Evaluate(Action::kToggleMute, c).title == "Mute Tab");
  assert(Evaluate(Action::kToggleSplit, c).title == "Add to Split View");
  assert(Evaluate(Action::kToggleTopToolbar, c).title == "Show Top Toolbar");
  assert(Evaluate(Action::kSelectSpace, c, 1).checked);
  assert(!Evaluate(Action::kSelectSpace, c, 0).checked);
  assert(!Evaluate(Action::kSelectSpace, c, 3).enabled);
  assert(Evaluate(Action::kAppearanceSystem, c).checked &&
         !Evaluate(Action::kAppearanceDark, c).checked);

  // The titles follow the window.
  {
    Context d = c;
    d.update_ready = true;
    d.tab_pinned = true;
    d.tab_favorite = true;
    d.tab_muted = true;
    d.in_split = true;
    d.top_toolbar_visible = true;
    d.theme = Theme::kDark;
    assert(Evaluate(Action::kCheckForUpdates, d).title == "Restart to Update");
    assert(Evaluate(Action::kTogglePin, d).title == "Unpin Tab");
    assert(Evaluate(Action::kToggleFavorite, d).title ==
           "Remove from Favorites");
    assert(Evaluate(Action::kToggleMute, d).title == "Unmute Tab");
    assert(Evaluate(Action::kToggleSplit, d).title == "Exit Split View");
    assert(Evaluate(Action::kSwapSplit, d).enabled);
    assert(Evaluate(Action::kToggleTopToolbar, d).title == "Hide Top Toolbar");
    assert(Evaluate(Action::kAppearanceDark, d).checked &&
           !Evaluate(Action::kAppearanceSystem, d).checked);
    // Reset Pinned Tab: only a pinned tab with a pinned URL.
    assert(!Evaluate(Action::kResetPinnedTab, d).enabled);
    d.tab_has_pinned_url = true;
    assert(Evaluate(Action::kResetPinnedTab, d).enabled);
    d.tab_pinned = false;
    assert(!Evaluate(Action::kResetPinnedTab, d).enabled);
    // An unloaded tab cannot be unloaded again.
    d.tab_unloaded = true;
    assert(!Evaluate(Action::kUnloadTab, d).enabled);
    // Boost needs a web page.
    d.page_internal = true;
    assert(!Evaluate(Action::kBoostSite, d).enabled);
  }

  // 8. A private window: Spaces, Favorites, folders, Library, Archive,
  //    Boosts, Bookmarks, Import and Delete Browsing Data go off.
  {
    Context p = c;
    p.is_private = true;
    for (const Action a :
         {Action::kImport, Action::kDeleteBrowsingData, Action::kNewSpace,
          Action::kEditSpaceTheme, Action::kManageSpaces, Action::kNextSpace,
          Action::kPreviousSpace, Action::kSelectSpace, Action::kToggleFavorite,
          Action::kNewFolder, Action::kArchiveTab, Action::kClearUnpinned,
          Action::kViewArchive, Action::kLibrary, Action::kBoosts,
          Action::kBookmarks, Action::kBoostSite}) {
      assert(!Evaluate(a, p, 0).enabled);
    }
    // (another window's Space is never ticked in a private one)
    assert(!Evaluate(Action::kSelectSpace, p, 1).checked);
    // A private window pins nothing new but may unpin.
    assert(!Evaluate(Action::kTogglePin, p).enabled);
    p.tab_pinned = true;
    assert(Evaluate(Action::kTogglePin, p).enabled);
    for (const Action a :
         {Action::kAbout, Action::kSettings, Action::kCheckForUpdates,
          Action::kTogglePin, Action::kToggleMute, Action::kUnloadTab,
          Action::kToggleSplit, Action::kToggleTopToolbar,
          Action::kKeyboardShortcuts, Action::kReleaseNotes,
          Action::kAppearanceDark}) {
      assert(Evaluate(a, p, 0).enabled);
    }
  }

  // 9. The empty tab: the page's rows go off, the window's stay.
  {
    Context e = c;
    e.page_empty = true;
    for (const Action a :
         {Action::kTogglePin, Action::kToggleFavorite, Action::kToggleMute,
          Action::kUnloadTab, Action::kResetPinnedTab, Action::kArchiveTab,
          Action::kToggleSplit, Action::kSwapSplit, Action::kBoostSite}) {
      assert(!Evaluate(a, e).enabled);
    }
    for (const Action a : {Action::kNewSpace, Action::kNewFolder,
                           Action::kLibrary, Action::kClearUnpinned,
                           Action::kSettings, Action::kToggleTopToolbar}) {
      assert(Evaluate(a, e).enabled);
    }
    // Still in a split, the empty pane may leave it.
    e.in_split = true;
    assert(Evaluate(Action::kToggleSplit, e).enabled);
  }

  // 10. Spaces round the ends; one Space has nowhere to go.
  static_assert(StepSpace(0, 3, 1) == 1);
  static_assert(StepSpace(2, 3, 1) == 0);
  static_assert(StepSpace(0, 3, -1) == 2);
  static_assert(StepSpace(-1, 3, 1) == 1);
  static_assert(StepSpace(0, 1, 1) == -1);
  static_assert(StepSpace(0, 0, -1) == -1);
  {
    Context one = c;
    one.space_count = 1;
    assert(!Evaluate(Action::kNextSpace, one).enabled);
    assert(!Evaluate(Action::kPreviousSpace, one).enabled);
    assert(Evaluate(Action::kSelectSpace, one, 0).enabled);
  }

  // 11. The panels the sidebar opens for the menu bar, and the theme back.
  static_assert(HostUiActionFor(Action::kLibrary) == "library:spaces");
  static_assert(HostUiActionFor(Action::kViewArchive) == "library:archive");
  static_assert(HostUiActionFor(Action::kBoosts) == "library:boosts");
  static_assert(HostUiActionFor(Action::kNewSpace) == "newSpace");
  static_assert(HostUiActionFor(Action::kNewFolder) == "newFolder");
  static_assert(HostUiActionFor(Action::kClearUnpinned) == "clearToday");
  static_assert(HostUiActionFor(Action::kAppearanceDark) == "theme:dark");
  static_assert(HostUiActionFor(Action::kSettings).empty());
  static_assert(ParseTheme("dark") == Theme::kDark);
  static_assert(ParseTheme("light") == Theme::kLight);
  static_assert(ParseTheme("system") == Theme::kSystem);
  static_assert(ParseTheme("bogus") == Theme::kSystem);
  static_assert(kReleaseNotesUrl == "https://zan.bz/changelog");

  std::puts("mac_menu_policy_test: ok");
  return 0;
}
