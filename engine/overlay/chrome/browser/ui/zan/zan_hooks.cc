#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_window_backdrop.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/supports_user_data.h"
#include "base/task/single_thread_task_runner.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/headless/headless_mode_util.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/unload_controller.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/base/base_window.h"
#include "url/gurl.h"

namespace zan {

namespace {

struct RegisteredShortcut {
  uint64_t token = 0;
  ShortcutHandler handler;
};

struct RegisteredToastHandler {
  uint64_t token = 0;
  ToastHandler handler;
};

int g_bypass_depth = 0;
bool g_native_restore_tab_active = false;
uint64_t g_native_restore_tab_seq = 0;
uint64_t g_next_shortcut_token = 1;
uint64_t g_next_toast_token = 1;

std::map<const BrowserWindowInterface*, bool>& ToolbarHiddenMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, bool>> map;
  return *map;
}

std::map<const BrowserWindowInterface*, bool>& ToolbarPreferredVisibleMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, bool>> map;
  return *map;
}

std::map<const BrowserWindowInterface*, int>& DockedSidebarClaimedGapMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, int>> map;
  return *map;
}

std::map<const BrowserWindowInterface*, base::RepeatingCallback<bool()>>&
DropTargetVisibleQueryMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, base::RepeatingCallback<bool()>>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, RegisteredShortcut>& ShortcutHandlerMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, RegisteredShortcut>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, RegisteredToastHandler>&
ToastHandlerMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, RegisteredToastHandler>>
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

std::set<const BrowserWindowInterface*>& RouteDHiddenHosts() {
  static base::NoDestructor<std::set<const BrowserWindowInterface*>> hosts;
  return *hosts;
}

std::map<const BrowserWindowInterface*, base::OnceClosure>&
MemberShellPromoters() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, base::OnceClosure>>
      map;
  return *map;
}

uint64_t g_next_frame_color_token = 1;

std::map<const BrowserWindowInterface*, uint32_t>& FrameColorMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, uint32_t>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, FrameThemeSpec>& FrameThemeMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, FrameThemeSpec>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, SidebarSlideState>&
SidebarSlideStateMap() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, SidebarSlideState>>
      map;
  return *map;
}

std::map<const BrowserWindowInterface*, std::set<const void*>>&
WinChildHwndTopObstructions() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, std::set<const void*>>>
      map;
  return *map;
}

using FrameColorCallbackEntry = std::pair<uint64_t, base::RepeatingClosure>;
std::map<const BrowserWindowInterface*, std::vector<FrameColorCallbackEntry>>&
FrameColorCallbacks() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*,
               std::vector<FrameColorCallbackEntry>>>
      map;
  return *map;
}

std::set<const BrowserWindowInterface*>& WinStaticControlsStripActive() {
  static base::NoDestructor<std::set<const BrowserWindowInterface*>> active;
  return *active;
}
using CompactCurtainEntry = std::pair<uint64_t, CompactCurtainCallback>;
struct CompactCurtainState {
  bool active = false;
  int edge_y = 0;
  double progress = 0;
  bool held = false;
};
std::map<const BrowserWindowInterface*, CompactCurtainState>& CompactCurtainStates() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, CompactCurtainState>> m;
  return *m;
}
std::map<const BrowserWindowInterface*, CompactCurtainEntry>& CompactCurtainHandlers() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, CompactCurtainEntry>> m;
  return *m;
}
std::map<const BrowserWindowInterface*, CompactHeaderRect>& CompactInterceptRects() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, CompactHeaderRect>> m;
  return *m;
}

const Profile*& PendingMemberProfile() {
  static const Profile* profile = nullptr;
  return profile;
}

constexpr char kZanEmptyTabMarkerKey[] = "zan_empty_tab_marker";

class ZanEmptyTabMarker : public base::SupportsUserData::Data,
                          public content::WebContentsObserver {
 public:
  explicit ZanEmptyTabMarker(content::WebContents* contents)
      : content::WebContentsObserver(contents) {}
  ~ZanEmptyTabMarker() override = default;

  // If any caller (e.g. extension chrome.tabs.update) navigates the
  // placeholder WebContents in-place to a real URL, immediately promote it
  // to a real tab by removing the marker so it becomes visible and is never
  // pruned as a placeholder.
  void DidStartNavigation(content::NavigationHandle* handle) override {
    if (!handle || !handle->IsInPrimaryMainFrame()) {
      return;
    }
    const GURL& url = handle->GetURL();
    if (url.is_valid() && !url.IsAboutBlank()) {
      if (content::WebContents* wc = web_contents()) {
        wc->RemoveUserData(kZanEmptyTabMarkerKey);
      }
    }
  }
};

const char* MapCommandIdToAction(int command_id) {
  switch (command_id) {
    case IDC_FOCUS_LOCATION:
      return "focus_location";
    case IDC_NEW_TAB:
      return "new_tab";
    case IDC_TAB_SEARCH:
      return "search_tabs";
    case IDC_TOGGLE_VERTICAL_TABS:
      return "toggle_sidebar";
    case IDC_OPTIONS:
      return "open_settings";
    case IDC_COPY_URL:
      return "copy_url";
    case IDC_CLOSE_TAB:
      return "close_tab";
    case IDC_RELOAD:
    case IDC_RELOAD_BYPASSING_CACHE:
      return "reload";
    case IDC_STOP:
      return "stop";
    case IDC_BACK:
      return "back";
    case IDC_FORWARD:
      return "forward";
    case IDC_DUPLICATE_TAB:
      return "duplicate_tab";
    case IDC_CYCLE_TO_NEXT_TAB:
      return "mru_next_tab";
    case IDC_CYCLE_TO_PREV_TAB:
      return "mru_prev_tab";
    case IDC_WINDOW_PIN_TAB:
    case IDC_PIN_TARGET_TAB:
      return "pin_tab";
    case IDC_FIND:
    case IDC_FIND_NEXT:
    case IDC_FIND_PREVIOUS:
      return "find";
#if !BUILDFLAG(IS_MAC)
    // Alt+F / Alt+E and F10: the sidebar's Zan Menu (zan_shell_view.cc).
    case IDC_SHOW_APP_MENU:
    case IDC_FOCUS_MENU_BAR:
      return "show_app_menu";
#endif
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

namespace {
auto& NativeTopToolbars() {
  static base::NoDestructor<std::set<const BrowserWindowInterface*>> active;
  return *active;
}
auto& CollapsedIconRailPreferred() {
  static base::NoDestructor<std::set<const BrowserWindowInterface*>> enabled;
  return *enabled;
}
auto& SidebarSideRightPreferred() {
  static base::NoDestructor<std::set<const BrowserWindowInterface*>> right;
  return *right;
}
auto& SidebarSideRightActive() {
  static base::NoDestructor<std::set<const BrowserWindowInterface*>> active;
  return *active;
}
}  // namespace

void SetNativeTopToolbar(const BrowserWindowInterface* browser, bool active) {
  if (active)
    NativeTopToolbars().insert(browser);
  else
    NativeTopToolbars().erase(browser);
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

void SetTopToolbarPreferredVisibleForBrowser(
    const BrowserWindowInterface* browser,
    bool visible) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return;
  }
  ToolbarPreferredVisibleMap()[browser] = visible;
}

std::optional<bool> TopToolbarPreferredVisibleForBrowser(
    const BrowserWindowInterface* browser) {
  if (!browser) {
    return std::nullopt;
  }
  auto it = ToolbarPreferredVisibleMap().find(browser);
  if (it != ToolbarPreferredVisibleMap().end()) {
    return it->second;
  }
  return std::nullopt;
}

bool IsNativeTopToolbarActiveForBrowser(const BrowserWindowInterface* browser) {
  return NativeTopToolbars().contains(browser);
}

bool IsViewsToolbarHiddenForBrowser(const BrowserWindowInterface* browser) {
  return IsTopToolbarHiddenForBrowser(browser) ||
         IsNativeTopToolbarActiveForBrowser(browser);
}

void SetCollapsedIconRailPreferredForBrowser(
    const BrowserWindowInterface* browser,
    bool enabled) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return;
  }
  if (enabled) {
    CollapsedIconRailPreferred().insert(browser);
  } else {
    CollapsedIconRailPreferred().erase(browser);
  }
}

bool IsCollapsedIconRailPreferredForBrowser(
    const BrowserWindowInterface* browser) {
  return browser && CollapsedIconRailPreferred().contains(browser);
}

void SetSidebarSideRightPreferredForBrowser(
    const BrowserWindowInterface* browser,
    bool right) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return;
  }
  if (right) {
    SidebarSideRightPreferred().insert(browser);
  } else {
    SidebarSideRightPreferred().erase(browser);
  }
}

bool IsSidebarSideRightPreferredForBrowser(
    const BrowserWindowInterface* browser) {
  return browser && SidebarSideRightPreferred().contains(browser);
}

void SetSidebarSideRightActiveForBrowser(
    const BrowserWindowInterface* browser,
    bool active) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return;
  }
  if (active) {
    SidebarSideRightActive().insert(browser);
  } else {
    SidebarSideRightActive().erase(browser);
  }
}

bool IsSidebarSideRightActiveForBrowser(
    const BrowserWindowInterface* browser) {
  return browser && SidebarSideRightActive().contains(browser);
}

void SetDockedSidebarClaimedGapForBrowser(const BrowserWindowInterface* browser,
                                          int gap_dip) {
  if (!browser) {
    return;
  }
  if (gap_dip > 0) {
    DockedSidebarClaimedGapMap()[browser] = gap_dip;
  } else {
    DockedSidebarClaimedGapMap().erase(browser);
  }
}

int DockedSidebarClaimedGapForBrowser(const BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled()) {
    return 0;
  }
  auto it = DockedSidebarClaimedGapMap().find(browser);
  return it != DockedSidebarClaimedGapMap().end() ? it->second : 0;
}

void SetSidebarSlideStateForBrowser(const BrowserWindowInterface* browser,
                                    std::string_view slide,
                                    int edge_x_dip) {
  if (!browser) {
    return;
  }
  if (slide.empty()) {
    SidebarSlideStateMap().erase(browser);
  } else {
    SidebarSlideStateMap()[browser] =
        SidebarSlideState{std::string(slide), edge_x_dip};
  }
}

SidebarSlideState GetSidebarSlideStateForBrowser(
    const BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled()) {
    return {};
  }
  auto it = SidebarSlideStateMap().find(browser);
  return it != SidebarSlideStateMap().end() ? it->second : SidebarSlideState{};
}

void SetDropTargetVisibleQueryForBrowser(
    const BrowserWindowInterface* browser,
    base::RepeatingCallback<bool()> query) {
  if (!browser) {
    return;
  }
  if (query) {
    DropTargetVisibleQueryMap()[browser] = std::move(query);
  } else {
    DropTargetVisibleQueryMap().erase(browser);
  }
}

bool IsMultiContentsDropTargetVisibleForBrowser(
    const BrowserWindowInterface* browser) {
  if (!browser) {
    return false;
  }
  auto it = DropTargetVisibleQueryMap().find(browser);
  return it != DropTargetVisibleQueryMap().end() && it->second &&
         it->second.Run();
}

void ClearTopToolbarStateForBrowser(const BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  NativeTopToolbars().erase(browser);
  CollapsedIconRailPreferred().erase(browser);
  SidebarSideRightPreferred().erase(browser);
  SidebarSideRightActive().erase(browser);
  ToolbarHiddenMap().erase(browser);
  ToolbarPreferredVisibleMap().erase(browser);
  DockedSidebarClaimedGapMap().erase(browser);
  SidebarSlideStateMap().erase(browser);
  DropTargetVisibleQueryMap().erase(browser);
  MemberHostMap().erase(browser);
  for (auto it = MemberHostMap().begin(); it != MemberHostMap().end();) {
    if (it->second == browser) {
      it = MemberHostMap().erase(it);
    } else {
      ++it;
    }
  }
  MemberShellPromoters().erase(browser);
  FrameColorMap().erase(browser);
  FrameThemeMap().erase(browser);
  FrameColorCallbacks().erase(browser);
  WinChildHwndTopObstructions().erase(browser);
  WinStaticControlsStripActive().erase(browser);
  CompactCurtainHandlers().erase(browser);
  CompactCurtainStates().erase(browser);
  CompactInterceptRects().erase(browser);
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

void NoteNativeRestoreTabCommand() {
  if (!base::SingleThreadTaskRunner::HasCurrentDefault()) {
    return;
  }
  g_native_restore_tab_active = true;
  const uint64_t seq = ++g_native_restore_tab_seq;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](uint64_t expected) {
                       if (g_native_restore_tab_seq == expected) {
                         g_native_restore_tab_active = false;
                       }
                     },
                     seq));
}

bool IsNativeRestoreTabCommandActive() {
  return g_native_restore_tab_active;
}

bool TryHandleBrowserShortcut(const BrowserWindowInterface* browser,
                              int command_id) {
  if (command_id == IDC_RESTORE_TAB) {
    NoteNativeRestoreTabCommand();
  }
  if (!browser || !IsShellEnabled() || g_bypass_depth > 0) {
    return false;
  }
  // Windows APPCOMMAND_HELP can bypass BrowserView's accelerator table.
  if (command_id == IDC_HELP_PAGE_VIA_KEYBOARD) {
    return true;
  }
  // Cmd/Ctrl+K belongs to web apps. If an unhandled IDC_FOCUS_SEARCH (e.g.
  // Windows Ctrl+K / Ctrl+E) still reaches the browser, consume it silently
  // while the Views toolbar is hidden so it neither focuses a hidden
  // LocationBar nor pops an overlay.
  if (command_id == IDC_FOCUS_SEARCH &&
      IsViewsToolbarHiddenForBrowser(browser)) {
    return true;
  }
  // A missing or declining overlay must not hand focus to a hidden
  // LocationBar. Compute this before dispatch, which can close the window.
  const bool block_fallback =
      (command_id == IDC_FOCUS_LOCATION || command_id == IDC_FOCUS_TOOLBAR ||
       command_id == IDC_NEW_TAB) &&
      IsViewsToolbarHiddenForBrowser(browser);
  const char* action = command_id == IDC_FOCUS_TOOLBAR && block_fallback
                           ? "focus_location"
                           : MapCommandIdToAction(command_id);
  if (!action) {
    return false;
  }
  // Route shortcuts triggered while a Route D member Browser holds OS focus
  // to its owning Host Browser's ZanShellView shortcut handler.
  const BrowserWindowInterface* target = GetHostForMemberBrowser(browser);
  if (!target) {
    target = browser;
  }
  auto it = ShortcutHandlerMap().find(target);
  if (it == ShortcutHandlerMap().end() || !it->second.handler) {
    return block_fallback;
  }
  ShortcutHandler handler = it->second.handler;
  return handler.Run(action) || block_fallback;
}

bool TryHandleSpaceShortcut(const BrowserWindowInterface* browser, int index) {
  const std::string action = SpaceShortcutAction(index);
  if (!browser || action.empty() || !IsShellEnabled() || g_bypass_depth > 0) {
    return false;
  }
  const BrowserWindowInterface* target = GetHostForMemberBrowser(browser);
  if (!target) {
    target = browser;
  }
  auto it = ShortcutHandlerMap().find(target);
  if (it == ShortcutHandlerMap().end() || !it->second.handler) {
    return false;
  }
  ShortcutHandler handler = it->second.handler;
  return handler.Run(action);
}

bool TryHandleTabUndoShortcut(const BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled() || g_bypass_depth > 0) {
    return false;
  }
  const BrowserWindowInterface* target = GetHostForMemberBrowser(browser);
  if (!target) {
    target = browser;
  }
  auto it = ShortcutHandlerMap().find(target);
  if (it == ShortcutHandlerMap().end() || !it->second.handler) {
    return false;
  }
  ShortcutHandler handler = it->second.handler;
  return handler.Run("undo_tab_op");
}

bool TryHandleTabRedoShortcut(const BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled() || g_bypass_depth > 0) {
    return false;
  }
  const BrowserWindowInterface* target = GetHostForMemberBrowser(browser);
  if (!target) {
    target = browser;
  }
  auto it = ShortcutHandlerMap().find(target);
  if (it == ShortcutHandlerMap().end() || !it->second.handler) {
    return false;
  }
  ShortcutHandler handler = it->second.handler;
  return handler.Run("redo_tab_op");
}

uint64_t RegisterToastHandler(const BrowserWindowInterface* browser,
                              ToastHandler handler) {
  if (!browser || !handler) {
    return 0;
  }
  const uint64_t token = g_next_toast_token++;
  ToastHandlerMap()[browser] =
      RegisteredToastHandler{token, std::move(handler)};
  return token;
}

void UnregisterToastHandler(const BrowserWindowInterface* browser,
                            uint64_t token) {
  if (!browser || token == 0) {
    return;
  }
  auto& map = ToastHandlerMap();
  auto it = map.find(browser);
  if (it != map.end() && it->second.token == token) {
    map.erase(it);
  }
}

bool MaybeShowZanToastForBrowser(const BrowserWindowInterface* browser,
                                 const std::string& message) {
  if (!browser || message.empty() || !IsShellEnabled() || !IsInvarUiEnabled()) {
    return false;
  }
  auto& map = ToastHandlerMap();
  auto it = map.find(browser);
  if (it == map.end() || !it->second.handler) {
    const BrowserWindowInterface* host = GetHostForMemberBrowser(browser);
    if (!host) {
      return false;
    }
    it = map.find(host);
    if (it == map.end() || !it->second.handler) {
      return false;
    }
  }
  // Copy handler before invoking so re-entrant unregistration cannot invalidate
  // the map iterator or destroy the callback mid-call.
  ToastHandler handler = it->second.handler;
  return handler.Run(message);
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

bool IsHiddenLiveMemberBrowser(BrowserWindowInterface* browser) {
  if (!IsMemberBrowser(browser) || !browser->GetWindow()) {
    return false;
  }
  const UnloadController* uc = UnloadController::From(browser);
  return IsHiddenLiveMember(/*is_member=*/true, browser->GetWindow()->IsVisible(),
                            uc && uc->is_attempting_to_close_browser());
}

bool CanShowMemberBrowser(BrowserWindowInterface* browser) {
  const UnloadController* uc = browser ? UnloadController::From(browser) : nullptr;
  return browser && CanShowMember(uc && uc->is_delete_scheduled());
}

bool IsLiveMemberBrowser(BrowserWindowInterface* browser) {
  if (!IsMemberBrowser(browser)) {
    return false;
  }
  const UnloadController* uc = UnloadController::From(browser);
  return IsLiveMember(/*is_member=*/true,
                      uc && uc->is_attempting_to_close_browser());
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

void SetWinChildHwndTopObstruction(const BrowserWindowInterface* browser,
                                   const void* source_key,
                                   bool active) {
  if (!browser || !source_key) {
    return;
  }
  auto& map = WinChildHwndTopObstructions();
  if (active) {
    map[browser].insert(source_key);
    return;
  }
  auto it = map.find(browser);
  if (it == map.end()) {
    return;
  }
  it->second.erase(source_key);
  if (it->second.empty()) {
    map.erase(it);
  }
}

bool HasWinChildHwndTopObstruction(const BrowserWindowInterface* browser) {
  if (!browser) {
    return false;
  }
  const auto& map = WinChildHwndTopObstructions();
  auto it = map.find(browser);
  return it != map.end() && !it->second.empty();
}

void NotifyFrameColorChanged(const BrowserWindowInterface* browser) {
  auto cb_it = FrameColorCallbacks().find(browser);
  if (cb_it == FrameColorCallbacks().end()) {
    return;
  }
  // Copy callback list before invoking in case a callback mutates registrations.
  std::vector<base::RepeatingClosure> snapshot;
  snapshot.reserve(cb_it->second.size());
  for (const auto& entry : cb_it->second) {
    snapshot.push_back(entry.second);
  }
  for (const auto& cb : snapshot) {
    if (cb) {
      cb.Run();
    }
  }
}

void SetFrameThemeForBrowser(const BrowserWindowInterface* browser,
                             std::optional<FrameThemeSpec> theme) {
  if (!browser) {
    return;
  }
  auto& colors = FrameColorMap();
  auto& themes = FrameThemeMap();
  auto color_it = colors.find(browser);
  auto theme_it = themes.find(browser);
  if (theme.has_value()) {
    const bool same_theme =
        theme_it != themes.end() && theme_it->second == *theme;
    const bool same_color =
        color_it != colors.end() && color_it->second == theme->solid_argb;
    if (same_theme && same_color) {
      return;
    }
    colors[browser] = theme->solid_argb;
    themes[browser] = *theme;
  } else {
    if (color_it == colors.end() && theme_it == themes.end()) {
      return;
    }
    if (color_it != colors.end()) {
      colors.erase(color_it);
    }
    if (theme_it != themes.end()) {
      themes.erase(theme_it);
    }
  }
  NotifyFrameColorChanged(browser);
}

std::optional<FrameThemeSpec> GetFrameThemeForBrowser(
    const BrowserWindowInterface* browser) {
  if (!browser) {
    return std::nullopt;
  }
  const auto& themes = FrameThemeMap();
  if (auto it = themes.find(browser); it != themes.end()) {
    FrameThemeSpec spec = it->second;
    spec.translucent = spec.translucent && IsWindowBackdropTranslucent(browser);
    return spec;
  }
  const auto& colors = FrameColorMap();
  if (auto it = colors.find(browser); it != colors.end()) {
    return MakeSolidFrameTheme(it->second);
  }
  return std::nullopt;
}

void NotifyFrameThemeBoundsChanged(const BrowserWindowInterface* browser) {
  if (!browser) {
    return;
  }
  const auto& themes = FrameThemeMap();
  if (auto it = themes.find(browser);
      it != themes.end() && it->second.IsTextured()) {
    NotifyFrameColorChanged(browser);
  }
}

void NotifyFrameThemeChangedForBrowser(const BrowserWindowInterface* browser) {
  if (browser) {
    NotifyFrameColorChanged(browser);
  }
}

std::optional<uint32_t> GetFrameColorForBrowser(
    const BrowserWindowInterface* browser) {
  if (!browser) {
    return std::nullopt;
  }
  const auto& colors = FrameColorMap();
  auto it = colors.find(browser);
  if (it == colors.end()) {
    return std::nullopt;
  }
  return it->second;
}

uint64_t RegisterFrameColorChangedCallback(const BrowserWindowInterface* browser,
                                           base::RepeatingClosure callback) {
  if (!browser || !callback) {
    return 0;
  }
  const uint64_t token = g_next_frame_color_token++;
  FrameColorCallbacks()[browser].emplace_back(token, std::move(callback));
  return token;
}

void UnregisterFrameColorChangedCallback(const BrowserWindowInterface* browser,
                                         uint64_t token) {
  if (!browser || token == 0) {
    return;
  }
  auto& callbacks = FrameColorCallbacks();
  auto it = callbacks.find(browser);
  if (it == callbacks.end()) {
    return;
  }
  auto& vec = it->second;
  vec.erase(std::remove_if(vec.begin(), vec.end(),
                           [token](const FrameColorCallbackEntry& e) {
                             return e.first == token;
                           }),
            vec.end());
  if (vec.empty()) {
    callbacks.erase(it);
  }
}

namespace {

using SplitDropTargetEntry = std::pair<uint64_t, SplitDropTargetCallback>;

std::map<const BrowserWindowInterface*, std::vector<SplitDropTargetEntry>>&
SplitDropTargetHandlers() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*,
                                     std::vector<SplitDropTargetEntry>>>
      handlers;
  return *handlers;
}

uint64_t g_next_split_drop_target_token = 1;

}  // namespace

uint64_t RegisterSplitDropTargetHandler(const BrowserWindowInterface* browser,
                                        SplitDropTargetCallback callback) {
  if (!browser || !callback) {
    return 0;
  }
  const uint64_t token = g_next_split_drop_target_token++;
  SplitDropTargetHandlers()[browser].emplace_back(token, std::move(callback));
  return token;
}

void UnregisterSplitDropTargetHandler(const BrowserWindowInterface* browser,
                                      uint64_t token) {
  if (!browser || token == 0) {
    return;
  }
  auto& handlers = SplitDropTargetHandlers();
  auto it = handlers.find(browser);
  if (it == handlers.end()) {
    return;
  }
  auto& vec = it->second;
  vec.erase(std::remove_if(vec.begin(), vec.end(),
                           [token](const SplitDropTargetEntry& e) {
                             return e.first == token;
                           }),
            vec.end());
  if (vec.empty()) {
    handlers.erase(it);
  }
}

void UpdateMultiContentsDropTarget(const BrowserWindowInterface* browser,
                                   std::optional<SplitDropTargetSide> side,
                                   bool suppress_animation) {
  if (!browser) {
    return;
  }
  auto& handlers = SplitDropTargetHandlers();
  auto it = handlers.find(browser);
  if (it == handlers.end()) {
    return;
  }
  // Snapshot before invoking so handlers can safely unregister during callback.
  std::vector<SplitDropTargetCallback> snapshot;
  snapshot.reserve(it->second.size());
  for (const auto& entry : it->second) {
    snapshot.push_back(entry.second);
  }
  for (const auto& cb : snapshot) {
    if (cb) {
      cb.Run(side, suppress_animation);
    }
  }
}

void MarkAsEmptyPlaceholderTab(content::WebContents* contents) {
  if (!contents) {
    return;
  }
  if (!contents->GetUserData(kZanEmptyTabMarkerKey)) {
    contents->SetUserData(kZanEmptyTabMarkerKey,
                          std::make_unique<ZanEmptyTabMarker>(contents));
  }
}

bool IsEmptyPlaceholderTab(const content::WebContents* contents) {
  return contents && contents->GetUserData(kZanEmptyTabMarkerKey) != nullptr;
}

void SetHostContentHiddenByRouteD(const BrowserWindowInterface* host,
                                  bool hidden) {
  if (!host) {
    return;
  }
  if (hidden) {
    RouteDHiddenHosts().insert(host);
  } else {
    RouteDHiddenHosts().erase(host);
  }
}

bool IsHostContentHiddenByRouteD(const BrowserWindowInterface* host) {
  return host && RouteDHiddenHosts().contains(host);
}

bool ShouldKeepEmptyWindowOnLastTabClose(const BrowserWindowInterface* browser,
                                         bool closing_all_tabs_for_window_close,
                                         bool closing_whole_strip,
                                         bool has_non_placeholder_target) {
  const UnloadController* uc =
      browser ? UnloadController::From(
                    const_cast<BrowserWindowInterface*>(browser))
              : nullptr;
  EmptyLastTabCloseInput in;
  in.shell_enabled = IsShellEnabled();
  in.is_normal_type =
      browser && browser->GetType() == BrowserWindowInterface::TYPE_NORMAL;
  in.closing_all_tabs_for_window_close = closing_all_tabs_for_window_close;
  in.attempting_to_close_browser = uc && uc->is_attempting_to_close_browser();
  in.closing_whole_strip = closing_whole_strip;
  in.has_non_placeholder_target = has_non_placeholder_target;
  return ShouldInsertPlaceholderBeforeClose(in);
}

bool ShouldSuppressSyntheticStartupNtp() {
  return ShouldSuppressSyntheticStartupNtp(IsShellEnabled(),
                                           headless::IsHeadlessMode());
}

bool ShouldSkipSyntheticStartupSentinel(const BrowserWindowInterface* browser,
                                        bool is_active_tab_overwrite,
                                        bool tab_url_empty) {
  return ShouldSkipSyntheticStartupSentinel(
      IsShellEnabled(),
      browser && browser->GetType() == BrowserWindowInterface::TYPE_NORMAL,
      headless::IsHeadlessMode(), is_active_tab_overwrite, tab_url_empty);
}

bool ShouldUseEmptyPlaceholderForEmptyBrowser(
    const BrowserWindowInterface* browser) {
  return ShouldUseEmptyPlaceholderForEmptyBrowser(
      IsShellEnabled(),
      browser && browser->GetType() == BrowserWindowInterface::TYPE_NORMAL,
      headless::IsHeadlessMode());
}

namespace {

std::map<const void*, base::RepeatingCallback<bool(int, int, bool)>>&
MultiContentsCaptionHitTestCallbacks() {
  static base::NoDestructor<
      std::map<const void*, base::RepeatingCallback<bool(int, int, bool)>>>
      map;
  return *map;
}

using EmptyNtpViews = std::map<const void*, std::vector<FrameDragRect>>;

EmptyNtpViews& EmptyNtpMountedViews() {
  static base::NoDestructor<EmptyNtpViews> views;
  return *views;
}

}  // namespace

void SetMultiContentsCaptionHitTestCallback(
    const void* multi_contents_view_key,
    base::RepeatingCallback<bool(int, int, bool)> callback) {
  if (!multi_contents_view_key) {
    return;
  }
  if (!callback) {
    MultiContentsCaptionHitTestCallbacks().erase(multi_contents_view_key);
    return;
  }
  MultiContentsCaptionHitTestCallbacks()[multi_contents_view_key] =
      std::move(callback);
}

void ClearMultiContentsCaptionHitTestCallback(
    const void* multi_contents_view_key) {
  if (multi_contents_view_key) {
    MultiContentsCaptionHitTestCallbacks().erase(multi_contents_view_key);
    EmptyNtpMountedViews().erase(multi_contents_view_key);
  }
}

bool IsMultiContentsPointInZanWindowCaption(const void* multi_contents_view_key,
                                            int point_x,
                                            int point_y,
                                            bool widget_owned_by_anchor_hit) {
  if (!multi_contents_view_key || !IsShellEnabled()) {
    return false;
  }
  auto& map = MultiContentsCaptionHitTestCallbacks();
  auto it = map.find(multi_contents_view_key);
  return it != map.end() && it->second &&
         it->second.Run(point_x, point_y, widget_owned_by_anchor_hit);
}

void SetEmptyNtpMountedForView(const void* multi_contents_view_key,
                               bool mounted) {
  if (!multi_contents_view_key) {
    return;
  }
  if (mounted) {
    EmptyNtpMountedViews().try_emplace(multi_contents_view_key);
  } else {
    EmptyNtpMountedViews().erase(multi_contents_view_key);
  }
}

void SetEmptyNtpDragRectsForView(const void* key,
                                 std::vector<FrameDragRect> rects) {
  auto& views = EmptyNtpMountedViews();
  if (auto it = views.find(key); it != views.end()) {
    it->second = std::move(rects);
  }
}

bool IsPointInEmptyNtpDraggableRegion(const void* key, int x, int y) {
  const auto& views = EmptyNtpMountedViews();
  const auto it = views.find(key);
  return it != views.end() &&
         std::ranges::any_of(it->second, [x, y](const FrameDragRect& rect) {
           return rect.contains(x, y);
         });
}

bool IsEmptyNtpMountedForView(const void* multi_contents_view_key) {
  return multi_contents_view_key &&
         EmptyNtpMountedViews().contains(multi_contents_view_key);
}

bool TryHandleJumpListNewTabShortcut(const BrowserWindowInterface* browser) {
  if (!browser || !IsShellEnabled() || g_bypass_depth > 0) {
    return false;
  }
  const BrowserWindowInterface* target = GetHostForMemberBrowser(browser);
  if (!target) {
    target = browser;
  }
  auto it = ShortcutHandlerMap().find(target);
  if (it == ShortcutHandlerMap().end() || !it->second.handler) {
    return false;
  }
  ShortcutHandler handler = it->second.handler;
  return handler.Run("new_tab");
}

void SetWinStaticControlsStripActiveForBrowser(const BrowserWindowInterface* b, bool active) {
  if (!b) return;
  if (active) WinStaticControlsStripActive().insert(b);
  else WinStaticControlsStripActive().erase(b);
}
bool IsWinStaticControlsStripActiveForBrowser(const BrowserWindowInterface* b) {
  return b && WinStaticControlsStripActive().contains(b);
}
uint64_t RegisterCompactCurtainHandler(const BrowserWindowInterface* b,
                                       CompactCurtainCallback cb) {
  if (!b || !cb) return 0;
  static uint64_t next = 1;
  const uint64_t token = next++;
  CompactCurtainHandlers()[b] = {token, std::move(cb)};
  return token;
}
void UnregisterCompactCurtainHandler(const BrowserWindowInterface* b, uint64_t token) {
  if (!b || token == 0) return;
  auto& m = CompactCurtainHandlers();
  if (auto it = m.find(b); it != m.end() && it->second.first == token) m.erase(it);
}
static void RunCompactCurtain(const BrowserWindowInterface* b,
                              bool active, int edge_y, double progress) {
  auto& m = CompactCurtainHandlers();
  if (auto it = m.find(b); it != m.end() && it->second.second)
    it->second.second.Run(active, edge_y, progress);
}
void UpdateCompactCurtainForBrowser(const BrowserWindowInterface* b,
                                    bool active, int edge_y, double progress) {
  if (!b) return;
  CompactCurtainState& state = CompactCurtainStates()[b];
  state = {active, edge_y, progress, state.held};
  if (!state.held) RunCompactCurtain(b, active, edge_y, progress);
}
void HoldCompactCurtainForBrowser(const BrowserWindowInterface* b, bool hold) {
  if (!b) return;
  auto& states = CompactCurtainStates();
  const auto it = states.find(b);
  if ((it != states.end() && it->second.held) == hold) return;
  states[b].held = hold;
  const CompactCurtainState state = states[b];
  if (!state.active) return;
  if (hold) RunCompactCurtain(b, false, 0, 0);
  else RunCompactCurtain(b, true, state.edge_y, state.progress);
}
void SetCompactInterceptRectForBrowser(const BrowserWindowInterface* b,
                                       const CompactHeaderRect& rect) {
  if (!b) return;
  if (rect.IsEmpty()) CompactInterceptRects().erase(b);
  else CompactInterceptRects()[b] = rect;
}
bool IsPointInCompactInterceptRectForBrowser(const BrowserWindowInterface* b, int x, int y) {
  if (!b) return false;
  const auto& m = CompactInterceptRects();
  auto it = m.find(b);
  return it != m.end() && it->second.Contains(x, y);
}

}  // namespace zan
