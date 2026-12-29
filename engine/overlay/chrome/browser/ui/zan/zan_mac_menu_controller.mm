#include "chrome/browser/ui/zan/zan_mac_menu_controller.h"

#import <Cocoa/Cocoa.h>

#include <iterator>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/apple/foundation_util.h"
#include "base/logging.h"
#include "base/strings/sys_string_conversions.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/app_mode/app_mode_utils.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_custom_shortcuts.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_mac_menu_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget.h"

namespace mm = zan::mac_menu;

namespace {

bool g_installed = false;

// Zan rows' tags, clear of IDC_ and HistoryMenuBridge's.
constexpr NSInteger kZanTagBase = 0x5A000;
constexpr NSInteger kSpaceListTag = kZanTagBase - 1;

#define ZAN_IDC(x) {#x, x}
constexpr std::pair<std::string_view, int> kChromeCommands[] = {
    ZAN_IDC(IDC_NEW_TAB), ZAN_IDC(IDC_NEW_WINDOW),
    ZAN_IDC(IDC_NEW_INCOGNITO_WINDOW), ZAN_IDC(IDC_RESTORE_TAB),
    ZAN_IDC(IDC_FOCUS_SEARCH), ZAN_IDC(IDC_FOCUS_LOCATION),
    ZAN_IDC(IDC_OPEN_FILE), ZAN_IDC(IDC_CLOSE_TAB), ZAN_IDC(IDC_SAVE_PAGE),
    ZAN_IDC(IDC_PRINT), ZAN_IDC(IDC_BASIC_PRINT), ZAN_IDC(IDC_COPY_URL),
    ZAN_IDC(IDC_TOGGLE_VERTICAL_TABS), ZAN_IDC(IDC_STOP), ZAN_IDC(IDC_RELOAD),
    ZAN_IDC(IDC_RELOAD_BYPASSING_CACHE), ZAN_IDC(IDC_ZOOM_NORMAL),
    ZAN_IDC(IDC_ZOOM_PLUS), ZAN_IDC(IDC_ZOOM_MINUS), ZAN_IDC(IDC_TAB_SEARCH),
    ZAN_IDC(IDC_DUPLICATE_TAB), ZAN_IDC(IDC_CYCLE_TO_NEXT_TAB),
    ZAN_IDC(IDC_CYCLE_TO_PREV_TAB), ZAN_IDC(IDC_MOVE_TAB_TO_NEW_WINDOW),
    ZAN_IDC(IDC_BACK), ZAN_IDC(IDC_FORWARD), ZAN_IDC(IDC_SHOW_HISTORY),
    ZAN_IDC(IDC_SHOW_DOWNLOADS), ZAN_IDC(IDC_MANAGE_EXTENSIONS),
    ZAN_IDC(IDC_TASK_MANAGER_MAIN_MENU),
};
#undef ZAN_IDC

int ChromeCommand(std::string_view name) {
  for (const auto& [n, id] : kChromeCommands) {
    if (n == name) return id;
  }
  return 0;
}

void SetKey(NSMenuItem* item, mm::Key key) {
  const mm::CocoaKey k = mm::ToCocoaKey(key);
  item.keyEquivalent = k.key ? [NSString stringWithFormat:@"%c", k.key] : @"";
  item.keyEquivalentModifierMask =
      (k.mods & mm::kCmd ? NSEventModifierFlagCommand : 0) |
      (k.mods & mm::kShift ? NSEventModifierFlagShift : 0) |
      (k.mods & mm::kOpt ? NSEventModifierFlagOption : 0) |
      (k.mods & mm::kCtrl ? NSEventModifierFlagControl : 0);
}

// Chromium's menu command (AppController, the browser window).
SEL CommandDispatch() {
  return NSSelectorFromString(@"commandDispatch:");
}

NSString* Title(std::string_view title) {
  return base::SysUTF8ToNSString(std::string(title));
}

// The window under the menu bar's Zan sidebar, which Close Window, Full Screen,
// Minimize and Zoom act on: the key (or main) window; for Zan's own Command
// Bar / Settings overlay or Peek, the window under it; for a Route D member (a
// borderless child), its host. `out` gets that window's BrowserView.
NSWindow* ResolveWindowTarget(BrowserView** out = nullptr) {
  auto view_of = [](NSWindow* w) {
    return w ? BrowserView::GetBrowserViewForNativeWindow(gfx::NativeWindow(w))
             : nullptr;
  };
  NSWindow* window = NSApp.keyWindow ?: NSApp.mainWindow;
  BrowserView* bv = view_of(window);
  if (!bv && window.parentWindow) {
    views::Widget* w =
        views::Widget::GetWidgetForNativeWindow(gfx::NativeWindow(window));
    const std::string name = w ? w->GetName() : std::string();
    if (name == "ZanOverlayWidget" || name == "ZanPeekWidget") {
      window = window.parentWindow;
      bv = view_of(window);
    }
  }
  if (bv && zan::IsMemberBrowser(bv->browser()) && window.parentWindow) {
    window = window.parentWindow;
    bv = view_of(window);
  }
  if (out) *out = bv;
  return window;
}

zan::ZanInvarSidebar* FrontSidebar() {
  BrowserView* bv = nullptr;
  ResolveWindowTarget(&bv);
  return bv ? zan::ZanInvarSidebar::ForMenuBar(bv->browser()) : nullptr;
}

}  // namespace

@interface ZanMacMenuController : NSObject <NSMenuDelegate, NSMenuItemValidation>
- (void)zanMenuAction:(id)sender;
@end

namespace {

ZanMacMenuController* Controller() {
  static ZanMacMenuController* controller = [[ZanMacMenuController alloc] init];
  return controller;
}

NSMenuItem* Row(std::string_view title, SEL action, NSInteger tag) {
  NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:Title(title)
                                                action:action
                                         keyEquivalent:@""];
  item.tag = tag;
  return item;
}

NSMenuItem* NewWindowRow() {
  return Row("", CommandDispatch(), IDC_NEW_WINDOW);
}

// No window at all, none modal, and AppController may open one.
bool CanOpenWindowForAppRow() {
  id app = NSApp.delegate;
  return !NSApp.keyWindow && !NSApp.mainWindow && !NSApp.modalWindow &&
         [app respondsToSelector:@selector(validateUserInterfaceItem:)] &&
         [app validateUserInterfaceItem:NewWindowRow()];
}

// Runs `action` once the new window's sidebar is in front (up to ~2 s).
void RunInFrontWindow(mm::Action action, int index, int tries) {
  if (zan::ZanInvarSidebar* sidebar = FrontSidebar()) {
    sidebar->RunMenuBarAction(action, index);
  } else if (tries > 0) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{
                     RunInFrontWindow(action, index, tries - 1);
                   });
  }
}

bool IsWindowAction(SEL action) {
  return action == @selector(performClose:) ||
         action == @selector(toggleFullScreen:) ||
         action == @selector(performMiniaturize:) ||
         action == @selector(performZoom:);
}

NSMenuItem* MakeZan(const mm::Item& spec) {
  NSMenuItem* item = Row(spec.title, @selector(zanMenuAction:),
                         kZanTagBase + static_cast<NSInteger>(spec.action));
  item.target = Controller();
  SetKey(item, spec.key);
  return item;
}

NSMenuItem* Submenu(std::string_view title) {
  NSMenuItem* item = Row(title, nil, 0);
  item.submenu = [[NSMenu alloc] initWithTitle:Title(title)];
  return item;
}

}  // namespace

@implementation ZanMacMenuController

- (BOOL)validateMenuItem:(NSMenuItem*)item {
  if (zan::IsShortcutRecordingActive()) {
    return NO;
  }
  if (IsWindowAction(item.action)) {
    NSWindow* window = ResolveWindowTarget();
    return window && [window validateUserInterfaceItem:item];
  }
  if (item.action == CommandDispatch()) {  // (Close Tab, when ⌘W is it)
    id target = [NSApp targetForAction:item.action to:nil from:item];
    return [target respondsToSelector:@selector(validateUserInterfaceItem:)]
               ? [target validateUserInterfaceItem:item]
               : target != nil;
  }
  const NSInteger raw = item.tag - kZanTagBase;
  if (raw <= 0 || raw >= static_cast<NSInteger>(mm::Action::kCount)) return NO;
  const int index =
      item.representedObject ? [item.representedObject intValue] : -1;
  zan::ZanInvarSidebar* sidebar = FrontSidebar();
  mm::Context context = sidebar ? sidebar->MenuBarContext() : mm::Context();
  context.can_open_app_action = !sidebar && CanOpenWindowForAppRow();
  const mm::State state =
      mm::Evaluate(static_cast<mm::Action>(raw), context, index);
  if (!state.title.empty()) item.title = Title(state.title);
  item.state =
      state.checked ? NSControlStateValueOn : NSControlStateValueOff;
  return state.enabled;
}

- (void)zanMenuAction:(id)sender {
  NSMenuItem* item = base::apple::ObjCCast<NSMenuItem>(sender);
  if (!item) return;
  const auto action = static_cast<mm::Action>(item.tag - kZanTagBase);
  const int index =
      item.representedObject ? [item.representedObject intValue] : -1;
  if (!FrontSidebar() && CanOpenWindowForAppRow()) {
    // (no window: AppController opens a Zan window, the row runs in it)
    [NSApp sendAction:CommandDispatch() to:NSApp.delegate from:NewWindowRow()];
    return RunInFrontWindow(action, index, 20);
  }
  RunInFrontWindow(action, index, 0);
}

// Window rows (a Route D member acts as its host) and ⌘W's Close Tab.
- (void)performClose:(id)s { [ResolveWindowTarget() performClose:s]; }
- (void)toggleFullScreen:(id)s { [ResolveWindowTarget() toggleFullScreen:s]; }
- (void)performMiniaturize:(id)s { [ResolveWindowTarget() performMiniaturize:s]; }
- (void)performZoom:(id)s { [ResolveWindowTarget() performZoom:s]; }
- (void)commandDispatch:(id)s {
  if ([s respondsToSelector:@selector(tag)] && [s tag] == IDC_RESTORE_TAB) {
    zan::NoteNativeRestoreTabCommand();
  }
  [NSApp sendAction:CommandDispatch() to:nil from:s];
}

// Spaces: the window's Spaces listed under the marker as it opens.
- (void)menuNeedsUpdate:(NSMenu*)menu {
  const NSInteger marker = [menu indexOfItemWithTag:kSpaceListTag];
  if (marker < 0) return;
  while (menu.numberOfItems > marker + 1) {
    [menu removeItemAtIndex:menu.numberOfItems - 1];
  }
  zan::ZanInvarSidebar* sidebar = FrontSidebar();
  const std::vector<std::string> names =
      sidebar ? sidebar->MenuBarSpaceNames() : std::vector<std::string>();
  [menu itemAtIndex:marker].hidden = names.empty();
  for (int i = 0; i < static_cast<int>(names.size()); ++i) {
    NSMenuItem* row =
        MakeZan(mm::Zan(mm::Action::kSelectSpace, names[i], mm::SpaceKey(i)));
    row.representedObject = @(i);
    [menu addItem:row];
  }
}

@end

namespace zan {
namespace {

// The rows Chromium built that Zan's menu keeps or takes keys from.
struct Harvest {
  std::map<std::string, NSMenuItem*, std::less<>> kept;
  std::map<NSInteger, NSMenuItem*> commands;  // commandDispatch: rows by tag
};

void Collect(NSMenu* menu, Harvest& h, bool history) {
  const std::pair<NSInteger, const char*> kByTag[] = {
      {IDC_HIDE_APP, "hide"}, {IDC_EXIT, "quit"},
      {IDC_CLOSE_WINDOW, "closeWindow"}, {IDC_DEVELOPER_MENU, "developer"},
      {IDC_FULLSCREEN, "fullscreen"}, {IDC_MINIMIZE_WINDOW, "minimize"},
      {IDC_MAXIMIZE_WINDOW, "zoomWindow"},
      {IDC_ALL_WINDOWS_FRONT, "bringAllToFront"}};
  const std::pair<SEL, const char*> kByAction[] = {
      {@selector(hideOtherApplications:), "hideOthers"},
      {@selector(unhideAllApplications:), "showAll"},
      {NSSelectorFromString(@"toggleConfirmToQuit:"), "confirmQuit"},
      {NSSelectorFromString(@"closeAll:"), "closeAll"}};
  NSMenu* file = [[NSApp.mainMenu itemWithTag:IDC_FILE_MENU] submenu];
  int history_row = 0;
  // (HistoryMenuBridge's tagged rows, in its order)
  constexpr std::string_view kHistoryRows[] = {
      mm::kHistoryClosedSeparator, mm::kHistoryClosedTitle,
      mm::kHistoryVisitedSeparator, mm::kHistoryVisitedTitle,
      mm::kHistoryFullSeparator};
  for (NSMenuItem* item in menu.itemArray) {
    const SEL action = item.action;
    if (action == CommandDispatch() && item.tag > 0 &&
        !item.alternate) {
      h.commands.emplace(item.tag, item);
    }
    if (history && item.tag != 0 && action == nil && history_row < 5) {
      h.kept[std::string(kHistoryRows[history_row++])] = item;
      continue;
    }
    const char* name = nullptr;
    for (const auto& [tag, kept] : kByTag) {
      name = item.tag == tag && !item.alternate ? kept : name;
    }
    for (const auto& [sel, kept] : kByAction) {
      name = action == sel ? kept : name;
    }
    if (item.submenu && item.submenu == NSApp.servicesMenu) {
      name = "services";
    } else if (menu == file && !item.separatorItem && item.tag == 0 &&
               action == nil && !item.submenu) {
      name = "share";  // (AppController gives it its submenu later)
    }
    if (name) h.kept[name] = item;
  }
}

NSMenuItem* MakeChromium(const mm::Item& spec, const Harvest& h) {
  const int command = ChromeCommand(spec.chrome);
  if (!command) return nil;
  NSMenuItem* item = Row(spec.title, CommandDispatch(), command);
  if (command == IDC_RESTORE_TAB) {
    item.target = Controller();
  }
  auto it = h.commands.find(command);
  if (spec.zan_key || it == h.commands.end()) {
    SetKey(item, spec.key);
  } else {
    // (Chromium's own keys, as its accelerator table set them)
    item.keyEquivalent = it->second.keyEquivalent;
    item.keyEquivalentModifierMask = it->second.keyEquivalentModifierMask;
  }
  item.alternate = spec.alternate;
  return item;
}

// The rows of `items`, nothing moved or changed yet; nil where one is missing.
NSArray<NSMenuItem*>* Rows(std::span<const mm::Item> items,
                           const Harvest& h,
                           bool* lists_spaces) {
  NSMutableArray<NSMenuItem*>* rows = [NSMutableArray array];
  for (const mm::Item& spec : items) {
    NSMenuItem* row = nil;
    switch (spec.kind) {
      case mm::Kind::kSeparator:
        row = [NSMenuItem separatorItem];
        break;
      case mm::Kind::kChromium:
        row = MakeChromium(spec, h);
        break;
      case mm::Kind::kKept: {
        auto it = h.kept.find(spec.kept);
        row = it == h.kept.end() ? nil : it->second;
        break;
      }
      case mm::Kind::kZan:
        row = MakeZan(spec);
        break;
      case mm::Kind::kAppearance:
        row = Submenu(spec.title);
        for (const mm::Item& theme : mm::kAppearanceItems) {
          [row.submenu addItem:MakeZan(theme)];
        }
        break;
      case mm::Kind::kSpaceList:
        row = [NSMenuItem separatorItem];
        row.tag = kSpaceListTag;
        row.hidden = YES;
        *lists_spaces = true;
        break;
    }
    if (!row) {
      LOG(ERROR) << "Zan menu bar: Chromium built no row for " << spec.title
                 << spec.kept << spec.chrome << "; keeping Chromium's menu";
      return nil;
    }
    [rows addObject:row];
  }
  return rows;
}

void ApplyCustomChordToMenuItem(NSMenuItem* item,
                                const CustomShortcutChord& chord) {
  if (chord.empty()) {
    item.keyEquivalent = @"";
    item.keyEquivalentModifierMask = 0;
    return;
  }
  NSString* key_eq = nil;
  unsigned mods = chord.mods;
  if (chord.key == "Space") {
    key_eq = @" ";
  } else if (chord.key == "Left") {
    const unichar ch = NSLeftArrowFunctionKey;
    key_eq = [NSString stringWithCharacters:&ch length:1];
  } else if (chord.key == "Right") {
    const unichar ch = NSRightArrowFunctionKey;
    key_eq = [NSString stringWithCharacters:&ch length:1];
  } else if (chord.key == "Up") {
    const unichar ch = NSUpArrowFunctionKey;
    key_eq = [NSString stringWithCharacters:&ch length:1];
  } else if (chord.key == "Down") {
    const unichar ch = NSDownArrowFunctionKey;
    key_eq = [NSString stringWithCharacters:&ch length:1];
  } else if (chord.key.size() == 1) {
    char c = chord.key[0];
    if (c >= 'A' && c <= 'Z') {
      if ((mods & kShortcutModShift) != 0u) {
        mods &= ~kShortcutModShift;
      } else {
        c = static_cast<char>(c - 'A' + 'a');
      }
    }
    key_eq = [NSString stringWithFormat:@"%c", c];
  }
  if (!key_eq) {
    item.keyEquivalent = @"";
    item.keyEquivalentModifierMask = 0;
    return;
  }
  item.keyEquivalent = key_eq;
  item.keyEquivalentModifierMask =
      ((mods & kShortcutModCmd) ? NSEventModifierFlagCommand : 0) |
      ((mods & kShortcutModShift) ? NSEventModifierFlagShift : 0) |
      ((mods & kShortcutModAlt) ? NSEventModifierFlagOption : 0) |
      ((mods & kShortcutModCtrl) ? NSEventModifierFlagControl : 0);
}

void SyncMenuShortcutsRecursive(NSMenu* menu) {
  if (!menu) return;
  for (NSMenuItem* item in menu.itemArray) {
    if (item.hasSubmenu) {
      SyncMenuShortcutsRecursive(item.submenu);
    }
    if (item.tag == kZanTagBase + static_cast<NSInteger>(mm::Action::kSettings)) {
      ApplyCustomChordToMenuItem(
          item, GetEffectiveActiveShortcutChord(CustomShortcutCommand::kSettings));
      continue;
    }
    if (auto cmd = IdcToCustomShortcutCommand(static_cast<int>(item.tag))) {
      ApplyCustomChordToMenuItem(item, GetEffectiveActiveShortcutChord(*cmd));
    }
  }
}

}  // namespace

void SyncZanMacMainMenuShortcuts() {
  if (!g_installed || !NSApp.mainMenu) return;
  SyncMenuShortcutsRecursive(NSApp.mainMenu);
}

bool IsZanMacMainMenuInstalled() {
  return g_installed;
}

void SetZanHistoryMenuItemsAttached(bool attached) {
  static NSMutableArray<NSMenuItem*>* detached = [NSMutableArray array];
  NSMenu* history = [[NSApp.mainMenu itemWithTag:IDC_HISTORY_MENU] submenu];
  if (!g_installed || !history) return;
  if (attached) {
    for (NSMenuItem* item in detached) [history addItem:item];
    [detached removeAllObjects];
    return;
  }
  for (NSMenuItem* item in [history.itemArray copy]) {
    if (item.tag >= kZanTagBase) {
      [detached addObject:item];
      [history removeItem:item];
    }
  }
}

bool InstallZanMacMainMenu() {
  if (g_installed) return true;
  NSMenu* main_menu = NSApp.mainMenu;
  // (a PWA's menu has no Tab menu; --disable-zan-shell keeps Chromium's)
  if (!IsShellEnabled() || IsRunningInForcedAppMode() || !main_menu ||
      ![main_menu itemWithTag:IDC_TAB_MENU]) {
    return false;
  }
  NSMenuItem* app = [main_menu itemWithTag:IDC_CHROME_MENU];
  NSMenuItem* file = [main_menu itemWithTag:IDC_FILE_MENU];
  NSMenuItem* edit = [main_menu itemWithTag:IDC_EDIT_MENU];
  NSMenuItem* view = [main_menu itemWithTag:IDC_VIEW_MENU];
  NSMenuItem* history = [main_menu itemWithTag:IDC_HISTORY_MENU];
  NSMenuItem* window = [main_menu itemWithTag:IDC_WINDOW_MENU];
  NSMenuItem* help = nil;
  for (NSMenuItem* item in main_menu.itemArray) {
    if (item.submenu && item.submenu == NSApp.helpMenu) help = item;
  }
  if (!app || !file || !edit || !view || !history || !window || !help) {
    return false;
  }

  Harvest h;
  for (NSMenuItem* top in main_menu.itemArray) {
    if (top != edit && top.submenu) Collect(top.submenu, h, top == history);
  }

  // Build every menu aside first: Chromium's stays as it is if one fails.
  NSMenuItem* const tops[] = {app,  file,    edit,   view, Submenu("Spaces"),
                              Submenu("Tabs"), history, window, help};
  static_assert(std::size(tops) == mm::kMenus.size());
  NSArray<NSMenuItem*>* built[std::size(tops)] = {};
  bool lists_spaces[std::size(tops)] = {};
  for (size_t i = 0; i < mm::kMenus.size(); ++i) {
    if (tops[i] != edit &&
        !(built[i] = Rows(mm::kMenus[i].items, h, &lists_spaces[i]))) {
      return false;
    }
  }
  // No failure past here. Move the rows into the menus AppKit and
  // AppController hold (File's delegate, windowsMenu and helpMenu stay), and
  // give the rows kept from Chromium the keys Zan says they carry.
  for (NSArray<NSMenuItem*>* rows : built) {
    for (NSMenuItem* row in rows) [row.menu removeItem:row];
  }
  for (size_t i = 0; i < mm::kMenus.size(); ++i) {
    NSMenu* menu = tops[i].submenu;
    menu.title = Title(mm::kMenus[i].title);
    tops[i].title = i ? menu.title : tops[i].title;
    if (!built[i]) continue;
    [menu removeAllItems];
    for (NSUInteger r = 0; r < built[i].count; ++r) {
      const mm::Item& spec = mm::kMenus[i].items[r];
      if (spec.kind == mm::Kind::kKept && spec.zan_key) {
        SetKey(built[i][r], spec.key);
      }
      if (IsWindowAction(built[i][r].action) || built[i][r].tag == IDC_CLOSE_TAB) {
        built[i][r].target = Controller();
      }
      [menu addItem:built[i][r]];
    }
    if (lists_spaces[i]) menu.delegate = Controller();
  }

  // Edit: Copy URL under Copy; Find without "Search the Web…"
  // (IDC_FOCUS_SEARCH) and the separator under it.
  NSMenu* edit_menu = edit.submenu;
  const NSInteger copy_at = [edit_menu indexOfItemWithTag:IDC_CONTENT_CONTEXT_COPY];
  if (NSMenuItem* copy_url = MakeChromium(mm::kEditCopyUrl, h); copy_url) {
    [edit_menu insertItem:copy_url atIndex:copy_at >= 0 ? copy_at + 1 : 0];
  }
  if (NSMenu* find = [[edit_menu itemWithTag:IDC_FIND_MENU] submenu]) {
    const NSInteger at =
        [find indexOfItemWithTag:ChromeCommand(mm::kEditFindRemoved)];
    if (at >= 0) {
      [find removeItemAtIndex:at];
      if (at < find.numberOfItems && [find itemAtIndex:at].separatorItem) {
        [find removeItemAtIndex:at];
      }
    }
  }

  // The bar itself (no Bookmarks, Profiles or Tab menu).
  [main_menu removeAllItems];
  for (NSMenuItem* top : tops) [main_menu addItem:top];
  g_installed = true;
  static bool registered_shortcut_cb = false;
  if (!registered_shortcut_cb) {
    registered_shortcut_cb = true;
    RegisterCustomShortcutsChangedCallback(
        base::BindRepeating(&SyncZanMacMainMenuShortcuts));
  }
  SyncZanMacMainMenuShortcuts();
  return true;
}

}  // namespace zan
