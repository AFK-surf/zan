#!/usr/bin/env python3
"""Production C++20 regression tests for Stage 3B-2b multi-profile UX fixes.

Extracts and runs the REAL production logic from `zan_hooks.cc`,
`zan_window_group.cc`, `zan_overlay_widget.cc`, and `zan_invar_sidebar.cc`
under `-Wall -Wextra -Werror` (and ASan/UBSan on macOS/Linux):
  1. [P0] Member Browser shortcut forwarding (`zan_hooks.cc`):
     - `Cmd+L` (`IDC_FOCUS_LOCATION`), `Cmd+T` (`IDC_NEW_TAB`),
       `IDC_TAB_SEARCH`, `IDC_TOGGLE_VERTICAL_TABS`,
       and `Cmd+,` (`IDC_OPTIONS` -> `"open_settings"`) invoked on a focused
       Member Browser route to its owning Host Browser's shortcut handler.
     - `ScopedBypassShortcutIntercept` still bypasses interception cleanly
       (so explicit `executeCommand("openSettings")` reaches native settings).
     - `UnregisterMemberBrowser(member)` and `ClearTopToolbarStateForBrowser(host)`
       clean up `MemberHostMap()` with zero dangling host references.
  2. [P1] Overlay focus dismissal with active Member (`zan_overlay_widget.cc`):
     - `HideIfFocusMovedToBrowser()` dismisses the overlay when the Host's
       active Route D Member Widget becomes active (preventing stuck gray scrim
       over sidebar), while staying open when focus moves to an external app.
  3. [P1] External AX / tiling bounds snap-back (`zan_window_group.cc`):
     - When an external tiling tool moves an attached active Member Widget away
       from `GetHostContentBoundsInScreen()`, `OnWidgetBoundsChanged` snaps it
       back without infinite recursion (`base::AutoReset<bool>`).
     - `OnWidgetDestroying` / `OnWidgetVisibilityChanged` for a Member Widget
       does NOT tear down the Host or other sibling members.
  4. [P2] `renameProfile` RPC validation (`zan_invar_sidebar.cc`):
     - Rejects OTR/Guest, blank/whitespace name, invalid path traversal ID,
       unregistered/omitted/deleting profile; updates `SetLocalProfileName` for
       valid visible profiles and pushes a snapshot.
"""

import platform
import sys

import chromium_test_stubs as stubs
import window_group_test_stubs as groups
from cpp_host_harness import (
    REPO_ROOT as ROOT,
    ZAN_DIR,
    compile_and_run,
    cxx_compiler,
    extract_slice as take,
    with_probes,
)

HOOKS_SRC = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
GROUP_SRC = (ZAN_DIR / "zan_window_group.cc").read_text(encoding="utf-8")
MAC_MENU_SRC = (ZAN_DIR / "zan_mac_menu_controller.mm").read_text(encoding="utf-8")
OVERLAY_SRC = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")
SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SHELL_VIEW_SRC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")


HARNESS_CODE = (
    stubs.STD_INCLUDES + r"""
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_frame_drag_policy.h"
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_overlay_command_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_space_shortcut_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"

#define BUILDFLAG(x) 0

using std::string;

""" + stubs.EXPECT + r"""

// Minimal Chromium command IDs matching chrome/app/chrome_command_ids.h.
constexpr int IDC_FOCUS_TOOLBAR = 39000;
constexpr int IDC_FOCUS_LOCATION = 39001;
constexpr int IDC_FOCUS_SEARCH = 39002;
constexpr int IDC_NEW_WINDOW = 34000;
constexpr int IDC_NEW_INCOGNITO_WINDOW = 34001;
constexpr int IDC_NEW_TAB = 34014;
constexpr int IDC_SAVE_PAGE = 35004;
constexpr int IDC_TAB_SEARCH = 52500;
constexpr int IDC_TOGGLE_VERTICAL_TABS = 40299;
constexpr int IDC_OPTIONS = 40015;
constexpr int IDC_HELP_PAGE_VIA_KEYBOARD = 40019;
constexpr int IDC_HELP_PAGE_VIA_MENU = 40020;
constexpr int IDC_COPY_URL = 35001;
constexpr int IDC_MANAGE_EXTENSIONS = 40022;
constexpr int IDC_BACK = 33000;
constexpr int IDC_FORWARD = 33001;
constexpr int IDC_RELOAD = 33002;
constexpr int IDC_RELOAD_BYPASSING_CACHE = 33007;
constexpr int IDC_STOP = 33006;
constexpr int IDC_CLOSE_TAB = 34015;
constexpr int IDC_CYCLE_TO_NEXT_TAB = 34062;
constexpr int IDC_CYCLE_TO_PREV_TAB = 34063;
constexpr int IDC_DUPLICATE_TAB = 34027;
constexpr int IDC_WINDOW_PIN_TAB = 35013;
constexpr int IDC_PIN_TARGET_TAB = 35051;
constexpr int IDC_RESTORE_TAB = 34028;
constexpr int IDC_DEV_TOOLS = 40004;
constexpr int IDC_SHOW_DOWNLOADS = 40012;
constexpr int IDC_SHOW_BOOKMARK_MANAGER = 40011;
constexpr int IDC_SHOW_HISTORY = 40010;
constexpr int IDC_FIND = 37000;
constexpr int IDC_FIND_NEXT = 37001;
constexpr int IDC_FIND_PREVIOUS = 37002;
constexpr int IDC_FULLSCREEN = 34030;
constexpr int IDC_EXIT = 34031;
constexpr int IDC_PRINT = 35003;
constexpr int IDC_ZOOM_PLUS = 38001;
constexpr int IDC_ZOOM_NORMAL = 38002;
constexpr int IDC_ZOOM_MINUS = 38003;
constexpr int IDC_FOCUS_MENU_BAR = 39003;
constexpr int IDC_TASK_MANAGER = 40006;
constexpr int IDC_CLEAR_BROWSING_DATA = 40013;
constexpr int IDC_SHOW_APP_MENU = 40021;

namespace base {
struct SupportsUserData {
  struct Data {
    virtual ~Data() = default;
  };
};

""" + stubs.BASE_NO_DESTRUCTOR + r"""

template <class T>
class AutoReset {
 public:
  AutoReset(T* ptr, T new_val) : ptr_(ptr), old_(*ptr) { *ptr_ = new_val; }
  ~AutoReset() { *ptr_ = old_; }
 private:
  T* ptr_;
  T old_;
};

template <class Sig>
struct RepeatingCallback;

template <class R, class... Args>
struct RepeatingCallback<R(Args...)> {
  std::function<R(Args...)> fn;
  RepeatingCallback() = default;
  template <class F>
  RepeatingCallback(F f) : fn(std::move(f)) {}
  void Reset() { fn = nullptr; }
  explicit operator bool() const { return static_cast<bool>(fn); }
  R Run(Args... args) const { return fn(std::forward<Args>(args)...); }
};

using RepeatingClosure = RepeatingCallback<void()>;

struct OnceClosure {
  std::function<void()> fn;
  explicit operator bool() const { return static_cast<bool>(fn); }
  void Run() && { if (fn) fn(); }
};

""" + stubs.BASE_FILE_PATH + groups.PROFILE_VALUES + r"""

enum TrimPositions { TRIM_ALL };
bool IsUnicodeWhitespace(char16_t c) {
  return c == 0x0009 || c == 0x000A || c == 0x000B || c == 0x000C ||
         c == 0x000D || c == 0x0020 || c == 0x0085 || c == 0x00A0 ||
         c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
         c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

void TrimWhitespace(const std::u16string& in,
                    TrimPositions,
                    std::u16string* out) {
  size_t s = 0;
  while (s < in.size() && IsUnicodeWhitespace(in[s])) ++s;
  size_t e = in.size();
  while (e > s && IsUnicodeWhitespace(in[e - 1])) --e;
  *out = in.substr(s, e - s);
}

std::u16string UTF8ToUTF16(const string& s) {
  std::u16string out;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char b0 = static_cast<unsigned char>(s[i]);
    uint32_t cp = 0;
    if (b0 < 0x80) {
      cp = b0;
      i += 1;
    } else if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
      cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
      i += 2;
    } else if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
      cp = ((b0 & 0x0F) << 12) |
           ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
           (static_cast<unsigned char>(s[i + 2]) & 0x3F);
      i += 3;
    } else if ((b0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
      cp = ((b0 & 0x07) << 18) |
           ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
           ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
           (static_cast<unsigned char>(s[i + 3]) & 0x3F);
      i += 4;
    } else {
      cp = 0xFFFD;
      i += 1;
    }
    if (cp <= 0xFFFF) {
      out.push_back(static_cast<char16_t>(cp));
    } else {
      cp -= 0x10000;
      out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
      out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
    }
  }
  return out;
}
}  // namespace base

namespace gfx {
struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
  bool IsEmpty() const { return w <= 0 || h <= 0; }
  bool operator==(const Rect& o) const {
    return x == o.x && y == o.y && w == o.w && h == o.h;
  }
  bool operator!=(const Rect& o) const { return !(*this == o); }
};
}  // namespace gfx

struct Profile {
  string id;
  bool otr = false;
  bool guest = false;
  bool IsOffTheRecord() const { return otr; }
  bool IsGuestSession() const { return guest; }
  base::FilePath GetPath() const { return base::FilePath("/ud/" + id); }
};

struct MockBaseWindow {
  bool visible = true;
  bool IsVisible() const { return visible; }
};
struct BrowserWindowInterface {
  enum Type { TYPE_NORMAL, TYPE_POPUP, TYPE_DEVTOOLS };
  Profile* prof = nullptr;
  Type type = TYPE_NORMAL;
  MockBaseWindow window = {};
  Profile* GetProfile() { return prof; }
  const Profile* GetProfile() const { return prof; }
  Type GetType() const { return type; }
  MockBaseWindow* GetWindow() { return &window; }
};

namespace views {
struct Widget {
  bool active = false;
  bool visible = true;
  gfx::Rect bounds{240, 0, 960, 800};
  int show_calls = 0;
  int hide_calls = 0;
  int activate_calls = 0;
  bool minimized = false;
  bool IsActive() const { return active; }
  bool IsVisible() const { return visible; }
  bool IsMinimized() const { return minimized; }
  void Show() { visible = true; ++show_calls; }
  void Hide() { visible = false; ++hide_calls; }
  void Activate() { active = true; ++activate_calls; }
};
}  // namespace views

struct ProfileAttributesEntry {
  base::FilePath path;
  std::u16string name;
  bool omitted = false;
  bool is_default_name = true;
  base::FilePath GetPath() const { return path; }
  bool IsOmitted() const { return omitted; }
  void SetLocalProfileName(const std::u16string& n, bool def) {
    name = n;
    is_default_name = def;
  }
};

struct ProfileAttributesStorage {
  std::vector<ProfileAttributesEntry> entries;
  std::vector<ProfileAttributesEntry*> GetAllProfilesAttributes() {
    std::vector<ProfileAttributesEntry*> out;
    for (auto& e : entries) out.push_back(&e);
    return out;
  }
};

struct ProfileManager {
  ProfileAttributesStorage storage;
  ProfileAttributesStorage& GetProfileAttributesStorage() { return storage; }
  static base::FilePath GetGuestProfilePath() {
    return base::FilePath("/ud/Guest Profile");
  }
};

struct BrowserProcess {
  ProfileManager* pm = nullptr;
  ProfileManager* profile_manager() { return pm; }
};
BrowserProcess* g_browser_process = nullptr;

struct GURL {
  string spec_str;
  GURL() = default;
  GURL(string s) : spec_str(std::move(s)) {}
  bool is_valid() const { return !spec_str.empty(); }
  bool IsAboutBlank() const { return spec_str == "about:blank"; }
  const string& spec() const { return spec_str; }
  operator const string&() const { return spec_str; }
};

namespace content {
struct Referrer {};
struct NavigationHandle {
  GURL url;
  bool primary_main_frame = true;
  bool IsInPrimaryMainFrame() const { return primary_main_frame; }
  const GURL& GetURL() const { return url; }
};
struct NavigationController {
  string url;
  int load_count = 0;
  void LoadURL(const string& u, const Referrer&, int, const string&) {
    url = u;
    ++load_count;
  }
};
struct WebContents {
  int session_tab_id = -1;
  NavigationController ctrl;
  NavigationController& GetController() { return ctrl; }
  static std::map<const WebContents*, std::map<string, std::unique_ptr<base::SupportsUserData::Data>>>& Store() {
    static std::map<const WebContents*, std::map<string, std::unique_ptr<base::SupportsUserData::Data>>> s;
    return s;
  }
  void SetUserData(const void* key, std::unique_ptr<base::SupportsUserData::Data> data) {
    Store()[this][static_cast<const char*>(key)] = std::move(data);
  }
  void RemoveUserData(const void* key) {
    auto it = Store().find(this);
    if (it != Store().end()) {
      it->second.erase(static_cast<const char*>(key));
    }
  }
  base::SupportsUserData::Data* GetUserData(const void* key) const {
    auto it = Store().find(this);
    if (it == Store().end()) return nullptr;
    auto kit = it->second.find(static_cast<const char*>(key));
    return kit == it->second.end() ? nullptr : kit->second.get();
  }
};
class WebContentsObserver {
 public:
  explicit WebContentsObserver(WebContents* wc) : wc_(wc) {}
  virtual ~WebContentsObserver() = default;
  virtual void DidStartNavigation(NavigationHandle*) {}
  WebContents* web_contents() const { return wc_; }
 private:
  WebContents* wc_;
};
}  // namespace content

namespace chrome {
inline void AddTabAt(BrowserWindowInterface*, const string&, int, bool) {}
}  // namespace chrome

struct UnloadController {
  bool attempting_to_close = false;
  bool delete_scheduled = false;
  bool is_attempting_to_close_browser() const { return attempting_to_close; }
  bool is_delete_scheduled() const { return delete_scheduled; }
  static UnloadController* From(BrowserWindowInterface*) { return nullptr; }
};

namespace headless {
inline bool IsHeadlessMode() { return false; }
}  // namespace headless

namespace zan {
struct EmptyLastTabCloseInput {
  bool shell_enabled = false;
  bool is_normal_type = false;
  bool closing_all_tabs_for_window_close = false;
  bool attempting_to_close_browser = false;
  bool closing_whole_strip = false;
  bool has_non_placeholder_target = false;
};
constexpr bool ShouldInsertPlaceholderBeforeClose(const EmptyLastTabCloseInput& in) noexcept {
  return in.shell_enabled && in.is_normal_type &&
         !in.closing_all_tabs_for_window_close &&
         !in.attempting_to_close_browser && in.closing_whole_strip &&
         in.has_non_placeholder_target;
}
constexpr bool ShouldSuppressSyntheticStartupNtp(bool shell_enabled,
                                                 bool is_headless) noexcept {
  return shell_enabled && !is_headless;
}
constexpr bool ShouldSkipSyntheticStartupSentinel(
    bool shell_enabled,
    bool is_normal_type,
    bool is_headless,
    bool is_active_tab_overwrite,
    bool tab_url_empty) noexcept {
  return shell_enabled && is_normal_type && !is_headless &&
         !is_active_tab_overwrite && tab_url_empty;
}
constexpr bool ShouldUseEmptyPlaceholderForEmptyBrowser(
    bool shell_enabled,
    bool is_normal_type,
    bool is_headless = false) noexcept {
  return shell_enabled && is_normal_type && !is_headless;
}
constexpr bool CanShowMember(bool is_delete_scheduled) noexcept {
  return !is_delete_scheduled;
}
constexpr bool IsLiveMember(bool is_member, bool is_closing) noexcept {
  return is_member && !is_closing;
}
constexpr bool IsHiddenLiveMember(bool is_member,
                                  bool is_visible,
                                  bool is_closing) noexcept {
  return IsLiveMember(is_member, is_closing) && !is_visible;
}

bool shell_enabled = true;
bool IsShellEnabled() { return shell_enabled; }
bool IsInvarUiEnabled() { return true; }
bool IsTopToolbarHiddenByDefault() { return true; }
bool IsWindowBackdropTranslucent(const BrowserWindowInterface*) { return false; }

using ShortcutHandler = base::RepeatingCallback<bool(const std::string& action)>;
using ToastHandler = base::RepeatingCallback<bool(const std::string& message)>;
enum class SplitDropTargetSide { kLeft, kRight };
using SplitDropTargetCallback = base::RepeatingCallback<void(std::optional<SplitDropTargetSide>, bool)>;
using CompactCurtainCallback = base::RepeatingCallback<void(bool, int, double)>;

class ScopedBypassShortcutIntercept {
 public:
  ScopedBypassShortcutIntercept();
  ~ScopedBypassShortcutIntercept();
};

class ScopedPendingMemberProfile {
 public:
  explicit ScopedPendingMemberProfile(const Profile* profile);
  ~ScopedPendingMemberProfile();
 private:
  const Profile* prev_profile_;
};

void SetTopToolbarHiddenForBrowser(const BrowserWindowInterface*, bool);
bool IsTopToolbarHiddenForBrowser(const BrowserWindowInterface*);
void ClearTopToolbarStateForBrowser(const BrowserWindowInterface*);
uint64_t RegisterShortcutHandler(const BrowserWindowInterface*, ShortcutHandler);
void UnregisterShortcutHandler(const BrowserWindowInterface*, uint64_t);
bool TryHandleBrowserShortcut(const BrowserWindowInterface*, int);
uint64_t RegisterToastHandler(const BrowserWindowInterface*, ToastHandler);
void UnregisterToastHandler(const BrowserWindowInterface*, uint64_t);
bool MaybeShowZanToastForBrowser(const BrowserWindowInterface*, const std::string&);
void RegisterMemberBrowser(const BrowserWindowInterface*, const BrowserWindowInterface* = nullptr);
void UnregisterMemberBrowser(const BrowserWindowInterface*);
bool IsMemberBrowser(const BrowserWindowInterface*);
bool IsHiddenLiveMemberBrowser(BrowserWindowInterface*);
bool IsLiveMemberBrowser(BrowserWindowInterface*);
bool CanShowMemberBrowser(BrowserWindowInterface*);
const BrowserWindowInterface* GetHostForMemberBrowser(const BrowserWindowInterface*);
void RegisterMemberShellPromoter(const BrowserWindowInterface*, base::OnceClosure);
void UnregisterMemberShellPromoter(const BrowserWindowInterface*);
bool PromoteMemberShellForBrowser(const BrowserWindowInterface*);
void MarkAsEmptyPlaceholderTab(content::WebContents* contents);
void ClearEmptyPlaceholderTab(content::WebContents* contents);
bool IsEmptyPlaceholderTab(const content::WebContents* contents);
bool ShouldKeepEmptyWindowOnLastTabClose(const BrowserWindowInterface* browser,
                                         bool closing_all_tabs_for_window_close,
                                         bool closing_whole_strip,
                                         bool has_non_placeholder_target);
bool ShouldSuppressSyntheticStartupNtp();
bool ShouldSkipSyntheticStartupSentinel(const BrowserWindowInterface* browser,
                                        bool is_active_tab_overwrite,
                                        bool tab_url_empty);
bool ShouldUseEmptyPlaceholderForEmptyBrowser(
    const BrowserWindowInterface* browser);

"""
    + take(HOOKS_SRC, "namespace {\n", "}  // namespace zan")
    + r"""

// Minimal harness for ZanWindowGroup bounds snap-back & non-host WidgetObserver guards:
struct MemberGroupHarness {
  views::Widget* host_widget = nullptr;
  views::Widget* member_widget = nullptr;
  BrowserWindowInterface* active_member_browser = nullptr;
  gfx::Rect host_content_rect{240, 0, 960, 800};
  bool syncing_member_bounds_ = false;
  int sync_calls = 0;
  int destroy_all_calls = 0;
  int member_hide_calls = 0;
  int member_show_calls = 0;
  std::set<views::Widget*> observed_members;
  struct ObsWrapper {
    std::set<views::Widget*>* s;
    bool IsObservingSource(views::Widget* w) const { return s->contains(w); }
    void RemoveObservation(views::Widget* w) { s->erase(w); }
    void RemoveAllObservations() { s->clear(); }
  };
  ObsWrapper member_widget_observations_{&observed_members};
  struct DummyObs {
    void RemoveAllObservations() {}
    void Reset() {}
  };
  DummyObs view_observations_;
  DummyObs host_widget_observation_;
  std::vector<int> hidden_host_web_views_;
  void* host_contents_container_ = nullptr;

  views::Widget* GetHostWidget() const { return host_widget; }
  views::Widget* GetActiveMemberWidget() const { return member_widget; }
  BrowserWindowInterface* active_member() const { return active_member_browser; }
  views::Widget* WidgetForBrowser(BrowserWindowInterface*) const { return member_widget; }
  gfx::Rect GetHostContentBoundsInScreen() const { return host_content_rect; }
  void HideMember(BrowserWindowInterface*) { ++member_hide_calls; }
  void DestroyAllMembers() { ++destroy_all_calls; }
  void SyncActiveMemberBounds() {
    base::AutoReset<bool> syncing(&syncing_member_bounds_, true);
    ++sync_calls;
    if (member_widget) {
      member_widget->bounds = host_content_rect;
      // Simulate OS synchronously re-emitting OnWidgetBoundsChanged while syncing:
      OnWidgetBoundsChanged(member_widget, member_widget->bounds);
    }
  }

  void OnWidgetBoundsChanged(views::Widget* widget, const gfx::Rect& new_bounds) {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroup::OnWidgetBoundsChanged(",
        "void ZanWindowGroup::OnWidgetVisibilityChanged(",
    ).split("{\n", 1)[1]
    + r"""
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroup::OnWidgetVisibilityChanged(",
        "void ZanWindowGroup::OnWidgetDestroying(",
    ).split("{\n", 1)[1]
    + r"""
  void OnWidgetDestroying(views::Widget* widget) {
"""
    + take(
        GROUP_SRC,
        "void ZanWindowGroup::OnWidgetDestroying(",
        "void ZanWindowGroup::OnViewBoundsChanged(",
    ).split("{\n", 1)[1]
    + r"""
};

// Minimal harness for ZanOverlayWidget::HideIfFocusMovedToBrowser active-member check:
struct ZanWindowGroup {
  views::Widget* active_mw = nullptr;
  views::Widget* GetActiveMemberWidget() const { return active_mw; }
};
struct ZanWindowGroupManager {
  std::map<BrowserWindowInterface*, ZanWindowGroup*> groups;
  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager mgr;
    return &mgr;
  }
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface* host) const {
    auto it = groups.find(host);
    return it != groups.end() ? it->second : nullptr;
  }
};

struct OverlayHarness {
  static constexpr uint64_t root_revision_ = 0;
  BrowserWindowInterface* browser_ = nullptr;
  views::Widget* browser_widget_ = nullptr;
  views::Widget* peek_ = nullptr;
  int hide_calls = 0;
  views::Widget* GetBrowserWidget() const { return browser_widget_; }
  bool Hide() { return HideInternal(/*restore_member_focus=*/true); }
  bool HideInternal(bool restore_member_focus) {
    ++hide_calls;
    const auto revision = root_revision_;
    const bool weak_self = true;
"""
    + take(
        OVERLAY_SRC.split("bool ZanOverlayWidget::HideInternal(", 1)[1],
        "  if (restore_member_focus) {",
        "  if (invar_surface_id_ > 0) {",
    )
    + r"""
    return true;
  }
  void RunFocusCheck() {
    views::Widget* browser_widget = GetBrowserWidget();
"""
    + take(
        OVERLAY_SRC,
        "  const bool browser_active = browser_widget && browser_widget->IsActive();",
        "}\n\nvoid ZanOverlayWidget::OnWidgetBoundsChanged(",
    )
    + r"""
  }
};

// Extract real ResolveCommandId from zan_invar_sidebar.cc:
"""
    + take(
        SIDEBAR_SRC,
        "int ResolveCommandId(const std::string& command) {",
        "ProfileAttributesEntry* FindProfileEntryById(",
    )
    + r"""

// Minimal harness for ZanInvarSidebar::HandleInvokeJson renameProfile RPC:
struct ZanSharedStore {
  static bool IsSafeProfileId(const string& id) {
    return !id.empty() && id.find('/') == string::npos &&
           id.find("..") == string::npos;
  }
};
std::set<string> g_deleting_pids;
bool IsProfileIdDeletionInFlight(ProfileManager*, const string& pid, const base::FilePath&) {
  return g_deleting_pids.contains(pid);
}
ProfileAttributesEntry* FindProfileEntryById(ProfileManager* pm, const string& id) {
  if (!pm || id.empty()) return nullptr;
  for (auto* e : pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (e && e->GetPath().BaseName().AsUTF8Unsafe() == id) return e;
  }
  return nullptr;
}

struct RenameHarness {
  BrowserWindowInterface* browser_ = nullptr;
  BrowserWindowInterface* active_browser = nullptr;
  int snapshot_pushes = 0;
  bool last_ok = false;
  string last_err;
  string last_toast;
  void PushSnapshot() { ++snapshot_pushes; }
  void ShowToastIfActive(const string& msg) { last_toast = msg; }
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    last_ok = ok;
    last_err = v.GetIfString() ? *v.GetIfString() : (ok ? "ok" : "err");
  }
  void InvokeRename(const base::DictValue& params) {
    using zan::FormatRenameToast;
    using zan::RenameTargetKind;
    last_toast.clear();
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
    const string method = "renameProfile";
"""
    + take(
        SIDEBAR_SRC,
        '  if (method == "renameProfile") {',
        '  if (method == "deleteProfile") {',
    )
    + r"""
  }
};

// Minimal TabStripModel + real `moveTab` handler extracted from zan_invar_sidebar.cc:
struct FakeTabEntry {
  int id = 0;
  bool pinned = false;
};
struct FakeTabStripModel {
  std::vector<FakeTabEntry> tabs;
  int count() const { return static_cast<int>(tabs.size()); }
  bool IsTabPinned(int idx) const { return tabs[idx].pinned; }
  int IndexOfFirstNonPinnedTab() const {
    int i = 0;
    while (i < count() && tabs[i].pinned) ++i;
    return i;
  }
  void MoveWebContentsAt(int from, int to, bool) {
    if (from == to) return;
    FakeTabEntry item = tabs[from];
    tabs.erase(tabs.begin() + from);
    tabs.insert(tabs.begin() + to, item);
  }
  std::vector<int> Ids() const {
    std::vector<int> out;
    for (const auto& t : tabs) out.push_back(t.id);
    return out;
  }
};
std::optional<int> FindTabIndexById(const FakeTabStripModel* m, int id) {
  if (!m) return std::nullopt;
  for (int i = 0; i < m->count(); ++i) {
    if (m->tabs[i].id == id) return i;
  }
  return std::nullopt;
}
struct MoveTabHarness {
  FakeTabStripModel* model = nullptr;
  bool last_ok = false;
  string last_err;
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    last_ok = ok;
    last_err = v.GetIfString() ? *v.GetIfString() : (ok ? "ok" : "err");
  }
  void InvokeMoveTab(const base::DictValue& params) {
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
    const string method = "moveTab";
"""
    + take(
        SIDEBAR_SRC,
        '  if (method == "moveTab") {',
        '  if (method == "setTabPinned") {',
    )
    + r"""
  }
};

// Minimal WebContents / NavigationController harness (defined above).

struct ResolvedNav {
  GURL url;
  int transition = 0;
};
ResolvedNav ResolveNavUrl(Profile*, const string& raw, const string&) {
  return ResolvedNav{GURL(raw), 1};
}
struct FakeNavTabStripModel {
  struct Slot {
    int id;
    content::WebContents wc;
  };
  std::vector<Slot> tabs;
  int active = 0;
  int count() const { return static_cast<int>(tabs.size()); }
  int active_index() const { return active; }
  content::WebContents* GetWebContentsAt(int idx) {
    return (idx >= 0 && idx < count()) ? &tabs[idx].wc : nullptr;
  }
};
namespace sessions {
struct SessionId {
  int v;
  int id() const { return v; }
};
struct SessionTabHelper {
  static SessionId IdForTab(content::WebContents* wc) {
    return SessionId{wc ? wc->session_tab_id : -1};
  }
};
}  // namespace sessions
struct NavigateHarness {
  FakeNavTabStripModel* model = nullptr;
  BrowserWindowInterface* active_browser = nullptr;
  bool last_ok = false;
  string last_err;
  int reply_count = 0;
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    ++reply_count;
    last_ok = ok;
    last_err = v.GetIfString() ? *v.GetIfString() : (ok ? "ok" : "err");
  }
  std::optional<int> FindTabIndexById(FakeNavTabStripModel* m, int tab_id) const {
    auto* model = m;
"""
    + take(
        SIDEBAR_SRC,
        "  if (!model || tab_id <= 0) {",
        "void ZanInvarSidebar::DetachSurface()",
    ).rsplit("}", 1)[0]
    + r"""
  }
  string ActiveSpaceSearchEngine() const { return {}; }
  void InvokeNavigate(const base::DictValue& params) {
    reply_count = 0;
    last_ok = false;
    last_err.clear();
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
    const string method = "navigate";
"""
    + take(
        SIDEBAR_SRC,
        '  if (method == "navigate") {',
        '  if (method == "executeCommand") {',
    )
    + r"""
  }
};

}  // namespace zan

int main() {
  using namespace zan;

  // =========================================================================
  // 1. [P0] Member Browser shortcuts route to owning Host + Cmd+, open_settings
  // =========================================================================
  Profile prof_a{"Default"}, prof_b{"Profile 1"};
  BrowserWindowInterface host{&prof_a}, member{&prof_b};
  SetEmptyNtpMountedForView(&host, true);
  SetEmptyNtpDragRectsForView(&host, {{0, 0, 40, 20}});
  assert(IsPointInEmptyNtpDraggableRegion(&host, 39, 19));
  assert(!IsPointInEmptyNtpDraggableRegion(&host, 40, 19));
  assert(!IsPointInEmptyNtpDraggableRegion(&member, 1, 1));
  SetEmptyNtpMountedForView(&host, false);
  SetEmptyNtpDragRectsForView(&host, {{0, 0, 40, 20}});
  SetEmptyNtpMountedForView(&host, true);
  assert(!IsPointInEmptyNtpDraggableRegion(&host, 1, 1));
  ClearMultiContentsCaptionHitTestCallback(&host);
  assert(!IsEmptyNtpMountedForView(&host));
  std::vector<string> handled;
  uint64_t tok = RegisterShortcutHandler(&host, [&](const string& action) {
    handled.push_back(action);
    return true;
  });
  RegisterMemberBrowser(&member, &host);
  Expect(GetHostForMemberBrowser(&member) == &host,
         "1a: GetHostForMemberBrowser maps member to owning host");
  BrowserWindowInterface popup{&prof_a, BrowserWindowInterface::TYPE_POPUP};
  BrowserWindowInterface devtools{&prof_a, BrowserWindowInterface::TYPE_DEVTOOLS};
  for (auto* window : {&host, &member, &popup, &devtools}) {
    Expect(TryHandleBrowserShortcut(window, IDC_HELP_PAGE_VIA_KEYBOARD),
           "Keyboard help is blocked even without a shell handler");
    Expect(!TryHandleBrowserShortcut(window, IDC_HELP_PAGE_VIA_MENU),
           "Menu help remains available");
    shell_enabled = false;
    Expect(!TryHandleBrowserShortcut(window, IDC_HELP_PAGE_VIA_KEYBOARD),
           "--disable-zan-shell retains Chromium keyboard help");
    shell_enabled = true;
    ScopedBypassShortcutIntercept bypass;
    Expect(!TryHandleBrowserShortcut(window, IDC_HELP_PAGE_VIA_KEYBOARD),
           "Explicit commands retain the shortcut bypass");
  }
  Expect(handled.empty(), "Help never dispatches an overlay action");
  Expect(TryHandleBrowserShortcut(&member, IDC_FOCUS_SEARCH),
         "1b: IDC_FOCUS_SEARCH on hidden Views toolbar is silently consumed without opening an overlay");
  Expect(handled.empty(),
         "1b2: IDC_FOCUS_SEARCH never dispatches an overlay action");
  Expect(TryHandleBrowserShortcut(&member, IDC_FOCUS_LOCATION),
         "1c: Cmd+L on focused member routes to host handler");
  Expect(TryHandleBrowserShortcut(&member, IDC_NEW_TAB),
         "1d: Cmd+T on focused member routes to host handler");
  Expect(TryHandleBrowserShortcut(&member, IDC_TAB_SEARCH),
         "1e: Tab Search on focused member routes to host handler");
  Expect(TryHandleBrowserShortcut(&member, IDC_TOGGLE_VERTICAL_TABS),
         "1f: IDC_TOGGLE_VERTICAL_TABS on focused member routes to host handler");
  Expect(!TryHandleBrowserShortcut(&host, IDC_SAVE_PAGE) &&
             !TryHandleBrowserShortcut(&member, IDC_SAVE_PAGE),
         "1f2: IDC_SAVE_PAGE is NEVER hijacked (preserves Windows/macOS Save Page menu & disabled-save state)");
  Expect(ResolveCommandId("newWindow") == IDC_NEW_WINDOW &&
             ResolveCommandId("newIncognitoWindow") == IDC_NEW_INCOGNITO_WINDOW,
         "Window commands resolve to Chromium's regular and private actions");
  for (int id : {IDC_NEW_WINDOW, IDC_NEW_INCOGNITO_WINDOW}) {
    Expect(!TryHandleBrowserShortcut(&host, id) &&
               !TryHandleBrowserShortcut(&member, id),
           "Window shortcuts reach Chromium on both host and member");
  }
  Expect(TryHandleBrowserShortcut(&member, IDC_OPTIONS),
         "1g: Cmd+, (IDC_OPTIONS) on focused member routes to open_settings");
  Expect(handled == std::vector<string>({"focus_location",
                                         "new_tab", "search_tabs",
                                         "toggle_sidebar", "open_settings"}),
         "1h: all 5 shortcut commands forwarded with exact action names");
  for (int id : {IDC_FIND, IDC_FIND_NEXT, IDC_FIND_PREVIOUS}) {
    Expect(TryHandleBrowserShortcut(&host, id) && handled.back() == "find",
           "1h1: Find / Find Next / Find Previous route to find action on host");
    Expect(TryHandleBrowserShortcut(&member, id) && handled.back() == "find",
           "1h1: Find / Find Next / Find Previous route to find action on member");
  }
  // Anti-drift guard: every command mapped to a ShowFromHost overlay action
  // must skip pre-dismissal in zan_overlay_command_policy.h, while every
  // non-overlay action must dismiss the overlay first.
  const auto is_overlay_retargeting_action = [](const string& action) {
    return action == "focus_location" || action == "new_tab" ||
           action == "search_tabs" || action == "open_settings";
  };
  Expect(MapCommandIdToAction(IDC_FOCUS_SEARCH) == nullptr,
         "1h1a: IDC_FOCUS_SEARCH is no longer mapped to an overlay action");
  for (int id : {IDC_FOCUS_LOCATION, IDC_NEW_TAB,
                 IDC_TAB_SEARCH, IDC_OPTIONS, IDC_FIND, IDC_FIND_NEXT,
                 IDC_FIND_PREVIOUS, IDC_CLOSE_TAB, IDC_RELOAD,
                 IDC_RELOAD_BYPASSING_CACHE, IDC_STOP, IDC_BACK, IDC_FORWARD,
                 IDC_DUPLICATE_TAB, IDC_WINDOW_PIN_TAB, IDC_PIN_TARGET_TAB,
                 IDC_COPY_URL, IDC_TOGGLE_VERTICAL_TABS}) {
    const char* action = MapCommandIdToAction(id);
    Expect(action != nullptr,
           "1h1b: command in anti-drift table must be mapped by MapCommandIdToAction");
    const bool retargets_overlay = is_overlay_retargeting_action(action);
    Expect(ShouldDismissOverlayBeforeBrowserCommand(id) == !retargets_overlay,
           "1h1b: ShouldDismissOverlayBeforeBrowserCommand must stay aligned with ShowFromHost actions");
  }
  Expect(!ShouldDismissOverlayBeforeBrowserCommand(IDC_FOCUS_TOOLBAR),
         "1h1c: IDC_FOCUS_TOOLBAR retargets focus_location and must not pre-dismiss overlay");
  for (int id : {IDC_PRINT, IDC_NEW_WINDOW, IDC_NEW_INCOGNITO_WINDOW,
                 IDC_SAVE_PAGE}) {
    Expect(ShouldDismissOverlayBeforeBrowserCommand(id),
           "1h1d: non-intercepted browser commands must pre-dismiss overlay");
  }
  Expect(ResolveCommandId("savePage") == IDC_SAVE_PAGE &&
             ResolveCommandId("stop") == IDC_STOP &&
             ResolveCommandId("openSettings") == IDC_OPTIONS,
         "1h2: explicit savePage and openSettings commands resolve to M159 command IDs");
  {
    ScopedBypassShortcutIntercept bypass;
    Expect(!TryHandleBrowserShortcut(&member, IDC_OPTIONS),
           "1i: ScopedBypassShortcutIntercept lets explicit openSettings reach Chromium");
  }
  Expect(TryHandleBrowserShortcut(&member, IDC_FOCUS_TOOLBAR) &&
             handled.back() == "focus_location",
         "Hidden toolbar focus uses the host Command Bar");
  // (Windows / Linux: BUILDFLAG(IS_MAC) is 0 here) Alt+F / Alt+E and F10 reach
  // the host's Zan Menu, from the member window too, never Chromium's menu.
  for (int id : {IDC_SHOW_APP_MENU, IDC_FOCUS_MENU_BAR}) {
    Expect(TryHandleBrowserShortcut(&host, id) &&
               handled.back() == "show_app_menu",
           "1j: Alt+F / F10 open the Zan Menu");
    Expect(TryHandleBrowserShortcut(&member, id) &&
               handled.back() == "show_app_menu",
           "1j2: Alt+F / F10 on a focused member route to its host's Zan Menu");
  }
  Expect(ResolveCommandId("zoomIn") == IDC_ZOOM_PLUS &&
             ResolveCommandId("zoomOut") == IDC_ZOOM_MINUS &&
             ResolveCommandId("zoomReset") == IDC_ZOOM_NORMAL &&
             ResolveCommandId("fullscreen") == IDC_FULLSCREEN &&
             ResolveCommandId("print") == IDC_PRINT &&
             ResolveCommandId("clearBrowsingData") == IDC_CLEAR_BROWSING_DATA &&
             ResolveCommandId("taskManager") == IDC_TASK_MANAGER &&
             ResolveCommandId("exit") == IDC_EXIT,
         "1j3: the Zan Menu's Layer 2 commands resolve to M160 command IDs");
  Expect(ResolveCommandId("chromiumSettings") == 0 &&
             ResolveCommandId("showAppMenu") == 0,
         "1j4: no command reaches Chromium's own settings or app menu");
  for (int id : {IDC_ZOOM_PLUS, IDC_ZOOM_MINUS, IDC_ZOOM_NORMAL, IDC_FULLSCREEN,
                 IDC_PRINT, IDC_CLEAR_BROWSING_DATA, IDC_TASK_MANAGER,
                 IDC_EXIT}) {
    Expect(!TryHandleBrowserShortcut(&host, id) &&
               !TryHandleBrowserShortcut(&member, id),
           "1j5: the menu's commands' own shortcuts still reach Chromium");
  }
  UnregisterMemberBrowser(&member);
  SetTopToolbarHiddenForBrowser(&member, false);
  Expect(GetHostForMemberBrowser(&member) == nullptr &&
             !TryHandleBrowserShortcut(&member, IDC_FOCUS_LOCATION),
         "1k: UnregisterMemberBrowser stops member->host routing");
  RegisterMemberBrowser(&member, &host);
  FrameThemeSpec paper_theme = MakeSolidFrameTheme(0xFFECEAE4u);
  paper_theme.paper = true;
  SetFrameThemeForBrowser(&host, paper_theme);
  Expect(GetFrameThemeForBrowser(&host).has_value() &&
             GetFrameThemeForBrowser(&host)->paper,
         "1l0: SetFrameThemeForBrowser stores textured Paper theme");
  ClearTopToolbarStateForBrowser(&host);
  Expect(GetHostForMemberBrowser(&member) == nullptr,
         "1l: ClearTopToolbarStateForBrowser(host) clears dangling member->host entries");
  Expect(!GetFrameThemeForBrowser(&host).has_value() &&
             !GetFrameColorForBrowser(&host).has_value(),
         "1l1: ClearTopToolbarStateForBrowser(host) clears FrameThemeMap and FrameColorMap");
  UnregisterShortcutHandler(&host, tok);
  UnregisterMemberBrowser(&member);
  SetTopToolbarHiddenForBrowser(&host, true);
  Expect(TryHandleBrowserShortcut(&host, IDC_FOCUS_SEARCH),
         "No registered handler must not leak search focus");
  auto declining = RegisterShortcutHandler(&host, [](const string&) {
    return false;
  });
  for (int id : {IDC_FOCUS_SEARCH, IDC_FOCUS_LOCATION, IDC_FOCUS_TOOLBAR,
                 IDC_NEW_TAB}) {
    SetTopToolbarHiddenForBrowser(&host, true);
    Expect(TryHandleBrowserShortcut(&host, id), "Hidden overlay failure consumed");
    SetTopToolbarHiddenForBrowser(&host, false);
    Expect(!TryHandleBrowserShortcut(&host, id), "Visible toolbar fallback retained");
    SetNativeTopToolbar(&host, true);
    Expect(!IsTopToolbarHiddenForBrowser(&host) && TryHandleBrowserShortcut(&host, id),
           "Native toolbar consumes focus even when the overlay declines");
    SetNativeTopToolbar(&host, false);
  }
  UnregisterShortcutHandler(&host, declining);
  ClearTopToolbarStateForBrowser(&host);
  ClearTopToolbarStateForBrowser(&member);

  // 1m. Session restore keeps filling a member hidden behind another profile
  //     (and never shows it); hosts and visible members keep Chromium's path.
  RegisterMemberBrowser(&member, &host);
  member.window.visible = false;
  Expect(IsHiddenLiveMemberBrowser(&member),
         "1m: a hidden, registered member is a live restore target");
  member.window.visible = true;
  Expect(!IsHiddenLiveMemberBrowser(&member),
         "1n: a visible member is not treated as hidden");
  Expect(IsLiveMemberBrowser(&member) && !IsLiveMemberBrowser(&host),
         "1n2: a member is a live restore target visible or not; a host never is");
  Expect(CanShowMemberBrowser(&member),
         "1n3: a member with no scheduled deletion stays showable");
  host.window.visible = false;
  Expect(!IsHiddenLiveMemberBrowser(&host),
         "1o: a hidden host keeps Chromium's about-to-close semantics");
  host.window.visible = true;
  UnregisterMemberBrowser(&member);
  member.window.visible = false;
  Expect(!IsHiddenLiveMemberBrowser(&member),
         "1p: an unregistered (closed) member is not a restore target");
  member.window.visible = true;

  // =========================================================================
  // 2. [P1] Overlay dismisses when focus moves to active Member Widget
  // =========================================================================
  views::Widget host_w, mem_w, peek_w;
  host_w.active = false;
  mem_w.active = false;
  peek_w.active = false;
  ZanWindowGroup grp_ov{&mem_w};
  ZanWindowGroupManager::GetInstance()->groups[&host] = &grp_ov;
  OverlayHarness ov{&host, &host_w, &peek_w, 0};
  ov.RunFocusCheck();
  Expect(ov.hide_calls == 0,
         "2a: overlay stays open when neither host, member, nor peek is active (external app)");
  mem_w.active = true;
  ov.RunFocusCheck();
  Expect(ov.hide_calls == 1 && mem_w.activate_calls == 0,
         "2b: overlay dismisses when active Member Widget takes focus without redundant Activate()");
  // Astra P1 probe: when Host or Peek acquires focus while Member is visible,
  // auto-hide MUST NOT call member->Activate() and steal keyboard focus back.
  for (views::Widget* recipient : {&host_w, &peek_w}) {
    host_w.active = peek_w.active = mem_w.active = false;
    recipient->active = true;
    int prior_hide = ov.hide_calls;
    int prior_act = mem_w.activate_calls;
    ov.RunFocusCheck();
    Expect(ov.hide_calls == prior_hide + 1 && mem_w.activate_calls == prior_act,
           "2c: focus handoff to Host or Peek hides overlay with 0 Member Activate() calls");
  }
  // Explicit dismissal (Esc / Done / overlayClose) DOES return focus to visible Member:
  mem_w.active = false;
  mem_w.visible = true;
  int prior_act = mem_w.activate_calls;
  ov.Hide();
  Expect(mem_w.activate_calls == prior_act + 1,
         "2d: explicit Hide() restores focus to visible active Member");
  // Non-Windows single-window mode leaves key-window handoff to platform orderOut:
  // (0 redundant host_w.Activate() calls):
  ZanWindowGroupManager::GetInstance()->groups.clear();
  host_w.active = false;
  host_w.visible = true;
  const int prior_host_act = host_w.activate_calls;
  ov.Hide();
  Expect(host_w.activate_calls == prior_host_act,
         "2e: non-Windows single-window Hide() does not override platform key-window handoff");

  // =========================================================================
  // 3. [P1] External tiling moving Member snaps back + non-host destroy safe
  // =========================================================================
  MemberGroupHarness mg;
  mg.host_widget = &host_w;
  mg.member_widget = &mem_w;
  mg.active_member_browser = &member;
  mg.observed_members.insert(&mem_w);
  // External tiling tool shifts Member over sidebar (x=0 instead of x=240):
  mem_w.bounds = gfx::Rect{0, 0, 960, 800};
  mg.OnWidgetBoundsChanged(&mem_w, mem_w.bounds);
  Expect(mg.sync_calls == 1 && mem_w.bounds == mg.host_content_rect,
         "3a: externally moved Member Widget snaps back to Host content rect in 1 pass (0 recursion)");
  // Member visibility change does NOT hide/show Host or recurse:
  mg.OnWidgetVisibilityChanged(&mem_w, false);
  Expect(mg.member_hide_calls == 0,
         "3b: Member Widget visibility change ignored by Host visibility handler");
  // Destroying a Member Widget removes observation WITHOUT tearing down Host:
  mg.OnWidgetDestroying(&mem_w);
  Expect(mg.destroy_all_calls == 0 && !mg.observed_members.contains(&mem_w),
         "3c: Member Widget destruction removes observation without destroying Host");
  // Destroying Host Widget tears down all members as expected:
  mg.OnWidgetDestroying(&host_w);
  Expect(mg.destroy_all_calls == 1,
         "3d: Host Widget destruction still tears down group members");

  // =========================================================================
  // 4. [P2] renameProfile RPC validation
  // =========================================================================
  ProfileManager pm;
  BrowserProcess bp{&pm};
  g_browser_process = &bp;
  Profile prof_otr{"Default", true, false};
  BrowserWindowInterface otr_win{&prof_otr};
  pm.storage.entries = {
      {prof_a.GetPath(), u"Personal", false, true},
      {prof_b.GetPath(), u"Work", false, true},
      {base::FilePath("/ud/System"), u"System", true, true},
  };
  RenameHarness rn{&host, &host, 0, false, "", ""};
  base::DictValue req;
  req.Set("id", "Profile 1");
  req.Set("name", "  Work Pro  ");
  rn.InvokeRename(req);
  Expect(rn.last_ok && pm.storage.entries[1].name == u"Work Pro" &&
             !pm.storage.entries[1].is_default_name && rn.snapshot_pushes == 1 &&
             rn.last_toast == "Profile renamed!",
         "4a: valid renameProfile trims name, clears is_default_name, pushes snapshot, shows toast");
  req.Set("name", "   ");
  rn.InvokeRename(req);
  Expect(!rn.last_ok && rn.last_err == "invalid_profile_rename" &&
             rn.last_toast.empty(),
         "4b: ASCII whitespace-only rename rejected without toast");
  req.Set("name", "\xe3\x80\x80");  // U+3000 IDEOGRAPHIC SPACE
  rn.InvokeRename(req);
  Expect(!rn.last_ok && rn.last_err == "invalid_profile_rename",
         "4b2: U+3000 ideographic-space-only rename rejected");
  req.Set("name", "\xc2\xa0 \xe3\x80\x80");  // NBSP + space + U+3000
  rn.InvokeRename(req);
  Expect(!rn.last_ok && rn.last_err == "invalid_profile_rename",
         "4b3: mixed Unicode whitespace-only rename rejected");
  req.Set("name", "\xe3\x80\x80\xe5\xb7\xa5\xe4\xbd\x9c\xe5\x8c\xba\xc2\xa0");  // "　工作区 "
  rn.InvokeRename(req);
  Expect(rn.last_ok && pm.storage.entries[1].name == u"\u5de5\u4f5c\u533a",
         "4b4: CJK profile name trims surrounding Unicode whitespace cleanly");
  req.Set("id", "../bad");
  req.Set("name", "Good");
  rn.InvokeRename(req);
  Expect(!rn.last_ok && rn.last_err == "invalid_profile_rename",
         "4c: unsafe profileId rejected");
  req.Set("id", "System");
  rn.InvokeRename(req);
  Expect(!rn.last_ok && rn.last_err == "profile_not_found",
         "4d: omitted profile rejected");
  g_deleting_pids.insert("Profile 1");
  req.Set("id", "Profile 1");
  rn.InvokeRename(req);
  Expect(!rn.last_ok && rn.last_err == "profile_deleting",
         "4e: deleting profile rejected");
  rn.browser_ = &otr_win;
  rn.active_browser = &otr_win;
  req.Set("id", "Default");
  rn.InvokeRename(req);
  Expect(!rn.last_ok && rn.last_err == "off_the_record_disallowed",
         "4f: OTR window rejected on renameProfile");

  // =========================================================================
  // 5. [P1] moveTab RPC same-group reorder & pinned/unpinned clamping
  // =========================================================================
  FakeTabStripModel tsm;
  tsm.tabs = {{10, true}, {11, true}, {1, false}, {2, false}, {3, false}};
  MoveTabHarness mv{&tsm, false, ""};
  {
    base::DictValue p;
    p.Set("id", 3);
    p.Set("beforeId", 1);
    mv.InvokeMoveTab(p);
    Expect(mv.last_ok && tsm.Ids() == std::vector<int>({10, 11, 3, 1, 2}),
           "5a: drag Today Tab 3 before Tab 1 reorders to [3, 1, 2]");
  }
  {
    base::DictValue p;
    p.Set("id", 3);
    p.Set("beforeId", 2);
    mv.InvokeMoveTab(p);
    Expect(mv.last_ok && tsm.Ids() == std::vector<int>({10, 11, 1, 3, 2}),
           "5b: drag Today Tab 3 down before Tab 2 reorders to [1, 3, 2]");
  }
  {
    base::DictValue p;
    p.Set("id", 1);
    p.Set("toIndex", 4);
    mv.InvokeMoveTab(p);
    Expect(mv.last_ok && tsm.Ids() == std::vector<int>({10, 11, 3, 2, 1}),
           "5c: moveTab toIndex moves Today Tab 1 to end [3, 2, 1]");
  }
  {
    base::DictValue p;
    p.Set("id", 11);
    p.Set("beforeId", 10);
    mv.InvokeMoveTab(p);
    Expect(mv.last_ok && tsm.Ids() == std::vector<int>({11, 10, 3, 2, 1}),
           "5d: pinned tab reorders inside pinned range [11, 10]");
  }
  {
    base::DictValue p;
    p.Set("id", 11);
    p.Set("toIndex", 4);
    mv.InvokeMoveTab(p);
    Expect(mv.last_ok && tsm.Ids() == std::vector<int>({10, 11, 3, 2, 1}),
           "5e: pinned tab toIndex clamps to pinned section [0..first_non_pinned-1]");
  }
  {
    base::DictValue p;
    p.Set("id", 3);
    p.Set("toIndex", 0);
    mv.InvokeMoveTab(p);
    Expect(mv.last_ok && tsm.Ids() == std::vector<int>({10, 11, 3, 2, 1}),
           "5f: unpinned tab toIndex clamps to unpinned section [first_non_pinned..count-1]");
  }
  {
    base::DictValue p;
    p.Set("id", 999);
    p.Set("beforeId", 1);
    mv.InvokeMoveTab(p);
    Expect(!mv.last_ok && mv.last_err == "invalid_move" &&
               tsm.Ids() == std::vector<int>({10, 11, 3, 2, 1}),
           "5g: invalid tab id rejected without mutating TabStripModel");
  }
  {
    base::DictValue p;
    p.Set("id", 3);
    p.Set("toIndex", 99);
    mv.InvokeMoveTab(p);
    Expect(mv.last_ok && tsm.Ids() == std::vector<int>({10, 11, 2, 1, 3}),
           "5h: a toIndex past the end is the end");
    p.Set("toIndex", -1);
    mv.InvokeMoveTab(p);
    Expect(!mv.last_ok && mv.last_err == "invalid_move" &&
               tsm.Ids() == std::vector<int>({10, 11, 2, 1, 3}),
           "5i: negative toIndex rejected without mutating TabStripModel");
  }

  // =========================================================================
  // 6. [B04] `navigate` RPC: explicit stale/invalid/sentinel tab id MUST reply
  //    once with `tab_not_found` without clobbering active tab; omitted id works
  // =========================================================================
  {
    FakeNavTabStripModel ntsm;
    ntsm.tabs.push_back({101, {101, {}}});
    ntsm.tabs.push_back({102, {102, {}}});
    // Include a sentinel tab slot whose SessionTabHelper::IdForTab returns -1 (no helper attached).
    ntsm.tabs.push_back({-1, {-1, {}}});
    ntsm.tabs[0].wc.ctrl.url = "https://active.example.com/";
    ntsm.tabs[1].wc.ctrl.url = "https://background.example.com/";
    ntsm.tabs[2].wc.ctrl.url = "https://sentinel.example.com/";
    ntsm.active = 0;
    NavigateHarness nav{&ntsm, &host, false, "", 0};

    // 6a: explicit valid inactive tab id navigates ONLY that tab
    {
      base::DictValue p;
      p.Set("url", "https://updated-bg.example.com/");
      p.Set("id", 102);
      nav.InvokeNavigate(p);
      Expect(nav.reply_count == 1 && nav.last_ok &&
                 ntsm.tabs[1].wc.ctrl.url == "https://updated-bg.example.com/" &&
                 ntsm.tabs[1].wc.ctrl.load_count == 1 &&
                 ntsm.tabs[0].wc.ctrl.url == "https://active.example.com/" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 0 &&
                 ntsm.tabs[2].wc.ctrl.load_count == 0,
             "6a: explicit valid inactive tab id replies once and navigates only target tab");
    }
    // 6b: close-then-replay (close tab 102, then replay navigate(id=102) -> tab_not_found, 0 loads)
    {
      ntsm.tabs.erase(ntsm.tabs.begin() + 1);
      base::DictValue p;
      p.Set("url", "https://replayed-after-close.example.com/");
      p.Set("id", 102);
      nav.InvokeNavigate(p);
      Expect(nav.reply_count == 1 && !nav.last_ok && nav.last_err == "tab_not_found" &&
                 ntsm.tabs[0].wc.ctrl.url == "https://active.example.com/" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 0 &&
                 ntsm.tabs[1].wc.ctrl.load_count == 0,
             "6b: replaying closed tab id replies once with tab_not_found and touches 0 tabs");
    }
    // 6c: explicit -1 and 0 MUST NOT match the sentinel WebContents whose IdForTab() == -1!
    for (int bad_id : {0, -1}) {
      base::DictValue p;
      p.Set("url", "https://should-not-load-sentinel.example.com/");
      p.Set("id", bad_id);
      nav.InvokeNavigate(p);
      Expect(nav.reply_count == 1 && !nav.last_ok && nav.last_err == "tab_not_found" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 0 &&
                 ntsm.tabs[1].wc.ctrl.load_count == 0,
             "6c: zero/-1 sentinel tab id rejected without mutating active or sentinel tab");
    }
    // 6d: explicit non-integer id (string) replies once with tab_not_found
    {
      base::DictValue p;
      p.Set("url", "https://should-not-load.example.com/");
      p.Set("id", "101");
      nav.InvokeNavigate(p);
      Expect(nav.reply_count == 1 && !nav.last_ok && nav.last_err == "tab_not_found" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 0,
             "6d: non-integer explicit tab id replies once with tab_not_found");
    }
    // 6e: dual-Profile switch: active model switches from Profile A (tab 101) to Profile B (tab 201);
    //     replaying Profile A's tab 101 against Profile B fails and leaves BOTH models untouched!
    {
      FakeNavTabStripModel prof_b_tsm;
      prof_b_tsm.tabs.push_back({201, {201, {}}});
      prof_b_tsm.tabs[0].wc.ctrl.url = "https://profile-b-active.example.com/";
      prof_b_tsm.active = 0;
      NavigateHarness nav_b{&prof_b_tsm, &member, false, "", 0};
      base::DictValue p;
      p.Set("url", "https://stale-from-profile-a.example.com/");
      p.Set("id", 101);
      nav_b.InvokeNavigate(p);
      Expect(nav_b.reply_count == 1 && !nav_b.last_ok && nav_b.last_err == "tab_not_found" &&
                 ntsm.tabs[0].wc.ctrl.url == "https://active.example.com/" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 0 &&
                 prof_b_tsm.tabs[0].wc.ctrl.url == "https://profile-b-active.example.com/" &&
                 prof_b_tsm.tabs[0].wc.ctrl.load_count == 0,
             "6e: cross-profile stale tab id after Profile A->B switch leaves both models untouched");
    }
    // 6f: omitted id (default Address Bar) navigates active tab normally
    {
      base::DictValue p;
      p.Set("url", "https://addressbar.example.com/");
      nav.InvokeNavigate(p);
      Expect(nav.reply_count == 1 && nav.last_ok &&
                 ntsm.tabs[0].wc.ctrl.url == "https://addressbar.example.com/" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 1,
             "6f: omitted id replies once and navigates active tab cleanly");
    }
    // 6g: explicit null/none id behaves like omitted id
    {
      base::DictValue p;
      p.Set("url", "https://addressbar-null.example.com/");
      p.SetNone("id");
      nav.InvokeNavigate(p);
      Expect(nav.reply_count == 1 && nav.last_ok &&
                 ntsm.tabs[0].wc.ctrl.url == "https://addressbar-null.example.com/" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 2,
             "6g: null id replies once and navigates active tab cleanly");
    }
    // 6h: omitted id with empty TabStripModel replies once with tab_not_found
    {
      FakeNavTabStripModel empty_tsm;
      empty_tsm.active = -1;
      NavigateHarness empty_nav{&empty_tsm, &host, false, "", 0};
      base::DictValue p;
      p.Set("url", "https://empty.example.com/");
      empty_nav.InvokeNavigate(p);
      Expect(empty_nav.reply_count == 1 && !empty_nav.last_ok && empty_nav.last_err == "tab_not_found",
             "6h: empty tab strip replies once with tab_not_found");
    }
    // 6i: missing url replies once with missing_url
    {
      base::DictValue p;
      p.Set("id", 101);
      nav.InvokeNavigate(p);
      Expect(nav.reply_count == 1 && !nav.last_ok && nav.last_err == "missing_url" &&
                 ntsm.tabs[0].wc.ctrl.load_count == 2,
             "6i: missing url replies once with missing_url without loading");
    }
  }

  std::cout << "MULTIPROFILE_UX_TEST_PASS assertions=" << g_assertions << "\n";
  return 0;
}
"""
)


def run_mac_menu_front_sidebar_probe(cxx: str) -> None:
    """Compile and run the REAL macOS menu bar window resolution (FrontSidebar)."""
    resolver = take(
        MAC_MENU_SRC,
        "// The window under the menu bar's Zan sidebar",
        "}  // namespace\n\n@interface ZanMacMenuController",
    )
    probe_src = (
        r"""
#import <Cocoa/Cocoa.h>
#include <cstdio>
#include <cstdlib>
#include <string>

@interface ProbeWindow : NSObject
@property(nonatomic, weak) NSWindow* parentWindow;
@end
@implementation ProbeWindow
@end

@interface ProbeApp : NSObject
@property(nonatomic, strong) NSWindow* keyWindow;
@property(nonatomic, strong) NSWindow* mainWindow;
@end
@implementation ProbeApp
@end

static ProbeApp* g_app = nil;
#undef NSApp
#define NSApp g_app

static ProbeWindow* g_host_win = nil;
static ProbeWindow* g_member_win = nil;
static ProbeWindow* g_overlay_win = nil;
static ProbeWindow* g_peek_win = nil;
static ProbeWindow* g_popup_win = nil;
static ProbeWindow* g_sheet_win = nil;

namespace gfx {
struct NativeWindow {
  NSWindow* win = nil;
  explicit NativeWindow(NSWindow* w) : win(w) {}
};
}  // namespace gfx

namespace views {
struct Widget {
  std::string name;
  std::string GetName() const { return name; }
  static Widget* GetWidgetForNativeWindow(gfx::NativeWindow nw) {
    static Widget overlay_w{"ZanOverlayWidget"};
    static Widget peek_w{"ZanPeekWidget"};
    static Widget sheet_w{"SystemSheet"};
    if (nw.win == reinterpret_cast<NSWindow*>(g_overlay_win)) return &overlay_w;
    if (nw.win == reinterpret_cast<NSWindow*>(g_peek_win)) return &peek_w;
    if (nw.win == reinterpret_cast<NSWindow*>(g_sheet_win)) return &sheet_w;
    return nullptr;
  }
};
}  // namespace views

struct BrowserView {
  int sidebar = 0;  // 0: a window with no Zan sidebar (a popup)
  BrowserView* browser() { return this; }
  static BrowserView* GetBrowserViewForNativeWindow(gfx::NativeWindow nw) {
    static BrowserView host_bv{1};
    static BrowserView member_bv{1};  // (a Route D member: its host's sidebar)
    static BrowserView popup_bv{0};
    if (nw.win == reinterpret_cast<NSWindow*>(g_host_win)) return &host_bv;
    if (nw.win == reinterpret_cast<NSWindow*>(g_member_win)) return &member_bv;
    if (nw.win == reinterpret_cast<NSWindow*>(g_popup_win)) return &popup_bv;
    return nullptr;
  }
};

namespace zan {
struct ZanInvarSidebar {
  static ZanInvarSidebar* ForMenuBar(BrowserView* b) {
    static ZanInvarSidebar host_sidebar;
    return b && b->sidebar ? &host_sidebar : nullptr;
  }
};
bool IsMemberBrowser(BrowserView* b) {
  return b == BrowserView::GetBrowserViewForNativeWindow(
                  gfx::NativeWindow(reinterpret_cast<NSWindow*>(g_member_win)));
}
}  // namespace zan

namespace {
"""
        + resolver
        + r"""
}  // namespace

int main() {
  @autoreleasepool {
    g_app = [ProbeApp new];
    g_host_win = [ProbeWindow new];
    g_member_win = [ProbeWindow new];
    g_overlay_win = [ProbeWindow new];
    g_overlay_win.parentWindow = reinterpret_cast<NSWindow*>(g_host_win);
    g_peek_win = [ProbeWindow new];
    g_peek_win.parentWindow = reinterpret_cast<NSWindow*>(g_host_win);
    g_popup_win = [ProbeWindow new];
    g_sheet_win = [ProbeWindow new];
    g_sheet_win.parentWindow = reinterpret_cast<NSWindow*>(g_host_win);
    zan::ZanInvarSidebar* host = zan::ZanInvarSidebar::ForMenuBar(
        BrowserView::GetBrowserViewForNativeWindow(
            gfx::NativeWindow(reinterpret_cast<NSWindow*>(g_host_win))));

    auto check = [&](const char* label, ProbeWindow* key, ProbeWindow* main,
                     bool expect_sidebar) {
      g_app.keyWindow = reinterpret_cast<NSWindow*>(key);
      g_app.mainWindow = reinterpret_cast<NSWindow*>(main);
      zan::ZanInvarSidebar* got = FrontSidebar();
      if ((got == host) != expect_sidebar || (!expect_sidebar && got)) {
        std::fprintf(stderr, "FAIL %s: sidebar=%p (expected %d)\n", label,
                     static_cast<void*>(got), int(expect_sidebar));
        std::exit(1);
      }
    };
    check("Host", g_host_win, nil, true);
    check("Member", g_member_win, nil, true);
    check("ZanOverlayWidget", g_overlay_win, nil, true);
    check("ZanPeekWidget", g_peek_win, nil, true);
    check("Popup", g_popup_win, nil, false);
    check("SystemSheet", g_sheet_win, nil, false);
    check("NoWindow", nil, nil, false);
    check("MainOnly", nil, g_host_win, true);
    // Window rows: a Route D member (borderless child) acts on its host.
    g_member_win.parentWindow = reinterpret_cast<NSWindow*>(g_host_win);
    auto window_for = [&](ProbeWindow* key) {
      g_app.keyWindow = reinterpret_cast<NSWindow*>(key);
      g_app.mainWindow = nil;
      return reinterpret_cast<ProbeWindow*>(ResolveWindowTarget());
    };
    if (window_for(g_member_win) != g_host_win || window_for(g_host_win) != g_host_win ||
        window_for(g_overlay_win) != g_host_win || window_for(g_peek_win) != g_host_win ||
        window_for(g_popup_win) != g_popup_win || window_for(g_sheet_win) != g_sheet_win ||
        window_for(nil) != nil) {
      std::fprintf(stderr, "FAIL: ResolveWindowTarget\n");
      std::exit(1);
    }
    std::printf("MAC_MENU_FRONT_SIDEBAR_PROBE_PASS cases=15\n");
    return 0;
  }
}
"""
    )
    compile_and_run(
        probe_src,
        "mac_menu_front_sidebar_probe",
        prefix="zan_mac_menu_front_sidebar_",
        suffix=".mm",
        include_overlay=False,
        extra_flags=["-fobjc-arc", "-framework", "Cocoa"],
        cxx=cxx,
    )


def make_overlay_focus_subclass_probe() -> str:
    """Extract and execute the REAL ZanOverlayWidget focus & Win32 subclass code."""
    hdr = (ZAN_DIR / "zan_overlay_widget.h").read_text(encoding="utf-8")
    src = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")

    # Guard against [chromium-rawptr] regressions in zan_overlay_widget.h.
    assert "void* parent_focus_subclass_hwnd_" not in hdr, (
        "zan_overlay_widget.h must not store raw pointer fields"
    )
    # Guard production lifecycle wiring: EnsureWidget installs, DestroyWidget &
    # OnWidgetDestroying uninstall.
    ensure_body = take(src, "void ZanOverlayWidget::EnsureWidget() {", "void ZanOverlayWidget::DestroyWidget() {")
    assert "invar_attached_ = true;" in ensure_body
    assert "InstallParentFocusSubclass();" in ensure_body
    assert ensure_body.index("invar_attached_ = true;") < ensure_body.index("InstallParentFocusSubclass();")
    assert "ZanOverlayNativeViewHost" in ensure_body
    assert "OnInvarHostFocused" in ensure_body
    assert "ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this)," in ensure_body
    destroy_body = take(src, "void ZanOverlayWidget::DestroyWidget() {", "void ZanOverlayWidget::SyncBounds() {")
    assert "UninstallParentFocusSubclass();" in destroy_body
    assert "ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));" in destroy_body
    destroying_body = take(src, "void ZanOverlayWidget::OnWidgetDestroying(views::Widget* widget) {", "}  // namespace zan")
    assert "UninstallParentFocusSubclass();" in destroying_body
    show_body = take(src, "bool ZanOverlayWidget::Show(base::DictValue request) {", "bool ZanOverlayWidget::ShowFromHost(")
    assert "FocusInvarSurface(/*request_view_focus=*/true);" in show_body
    assert "weak_self->KickVsyncPump();" in show_body
    show_lock_and_present = take(
        show_body,
        "  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();",
        "\n}\n",
    )

    # Extract the real production ScopedInvarRootCloak, ZanOverlayNativeViewHost,
    # Win32 subclass, and focus-guard methods verbatim so breaking any of them fails.
    assert "ScopedOverlayCloak" not in src and "DWMWA_CLOAK" not in src, (
        "zan_overlay_widget.cc must not use raw DWMWA_CLOAK / ScopedOverlayCloak (Order #2 retired)"
    )
    loader_src = (
        ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_loader.h"
    ).read_text(encoding="utf-8")
    cloak_cls_block = take(
        loader_src,
        "class ScopedInvarRootCloak {",
        "}  // namespace zan",
    )
    host_cls_block = take(
        src,
        "class ZanOverlayNativeViewHost : public views::NativeViewHost {",
        "BEGIN_METADATA(ZanOverlayNativeViewHost)",
    )
    prod_block = take(
        src,
        "#if BUILDFLAG(IS_WIN)\nnamespace {\n\nconstexpr UINT_PTR kZanOverlayParentFocusSubclassId",
        "void ZanOverlayWidget::HideIfFocusMovedToBrowser(",
    )
    sync_bounds_block = take(
        src,
        "void ZanOverlayWidget::SyncBounds() {",
        "void ZanOverlayWidget::ApplyWindowCorners() {",
    )
    act_block = take(
        src,
        "void ZanOverlayWidget::OnWidgetVisibilityChanged(",
        "void ZanOverlayWidget::OnWidgetDestroying(",
    )
    hide_internal_body = take(
        src.split("bool ZanOverlayWidget::HideInternal(", 1)[1],
        "  const bool showing = IsShowing();",
        "    RegisterHiddenWarm();",
    ) + "  }\n"
    overlay_close_branch = take(
        src.split("void ZanOverlayWidget::HandleInvarInvoke(", 1)[1],
        '  if (method == "overlayClose") {',
        "  if (invar_sidebar_) {\n    invar_sidebar_->HandleOverlayInvokeJson(",
    ).rsplit("  base::WeakPtr<ZanOverlayWidget>", 1)[0]
    probe_src = (
        r"""#include <cstdint>
""" + stubs.STD_INCLUDES + r"""
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
using zan::ShouldAutoDismissOverlayOnFocusLoss;

#define IS_WIN 1
#define IS_MAC 0
#define BUILDFLAG(x) (x)
#define CALLBACK
#define FROM_HERE 0
#define METADATA_HEADER(cls, base_cls)

using HWND = void*;
using BOOL = int;
using DWORD = unsigned long;
using HRESULT = long;
using UINT = unsigned int;
using LRESULT = long;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using DWORD_PTR = uintptr_t;
using UINT_PTR = uintptr_t;

[[maybe_unused]] constexpr BOOL TRUE = 1;
[[maybe_unused]] constexpr BOOL FALSE = 0;
constexpr HRESULT S_OK = 0;
constexpr HRESULT E_FAIL = -1;
constexpr DWORD DWMWA_CLOAK = 13u;
constexpr UINT WM_SETFOCUS = 0x0007u;
constexpr UINT WM_NCDESTROY = 0x0082u;
constexpr UINT GA_ROOT = 2u;
inline bool SUCCEEDED(HRESULT hr) { return hr >= 0; }

static bool g_trace_show_events = false;
static std::vector<std::string> g_show_trace;
static std::map<HWND, bool> g_hwnd_cloaked;
static HRESULT g_dwm_cloak_on_hr = S_OK;
static HRESULT g_dwm_flush_hr = S_OK;
static int g_dwm_cloak_calls = 0;
static int g_dwm_flush_calls = 0;
static std::function<void()> g_on_invar_tick;
static int g_invar_tick_calls = 0;
static std::function<int32_t(int32_t)> g_on_present_now;
static int g_present_now_calls = 0;
static int32_t g_last_present_now_sid = 0;
static int32_t g_present_now_rc = 1;
static int g_present_now_ex_calls = 0;
static int32_t g_last_present_now_ex_sid = 0;
static uint32_t g_last_present_now_ex_flags = 0;
static int32_t g_present_now_ex_rc = 1;
static int g_clear_visual_calls = 0;
static int32_t g_last_clear_visual_sid = 0;
static int32_t g_clear_visual_rc = 1;

static void RecordShowEvent(const char* ev) {
  if (g_trace_show_events) {
    g_show_trace.emplace_back(ev);
  }
}

namespace base {
struct DictValue {};
""" + stubs.BASE_REPEATING_CLOSURE + stubs.BASE_WEAK_PTR + stubs.BASE_NO_DESTRUCTOR + r"""
struct TimeDelta { int ms = 0; };
constexpr TimeDelta Milliseconds(int ms) { return TimeDelta{ms}; }
static int g_delayed_hide_posts = 0;
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() {
    static SequencedTaskRunner r;
    return &r;
  }
  template <typename Cb>
  void PostDelayedTask(int, Cb, TimeDelta) { ++g_delayed_hide_posts; }
};
template <typename Method, typename Ptr>
int BindOnce(Method, Ptr, uint64_t) { return 0; }
}  // namespace base

namespace views {
struct PaintAsActiveLock {
  int* live_count = nullptr;
  PaintAsActiveLock() = default;
  explicit PaintAsActiveLock(int* c) : live_count(c) { if (live_count) ++(*live_count); }
  ~PaintAsActiveLock() { if (live_count) --(*live_count); }
};
struct Widget {
  bool visible = true;
  bool active = true;
  bool minimized = false;
  int layout_calls = 0;
  int show_calls = 0;
  int hide_calls = 0;
  int stack_calls = 0;
  int activate_calls = 0;
  int lock_live_count = 0;
  std::function<void()> on_set_bounds;
  std::function<void()> on_lock_paint_as_active;
  std::function<void()> on_show;
  std::function<void()> on_hide;
  std::function<void()> on_activate;
  bool IsVisible() const { return visible; }
  bool IsActive() const { return active; }
  bool IsMinimized() const { return minimized; }
  int GetClientAreaBoundsInScreen() const { return 1; }
  void SetBounds(int) {
    RecordShowEvent("SyncBounds");
    if (on_set_bounds) on_set_bounds();
  }
  void LayoutRootViewIfNecessary() { ++layout_calls; }
  void Show() {
    visible = true;
    ++show_calls;
    RecordShowEvent("Show");
    if (auto cb = on_show) cb();
  }
  void ShowInactive() {
    visible = true;
    ++show_calls;
    RecordShowEvent("ShowInactive");
    if (auto cb = on_show) cb();
  }
  void Hide() {
    visible = false;
    ++hide_calls;
    if (auto cb = on_hide) cb();
  }
  void StackAtTop() {
    ++stack_calls;
    RecordShowEvent("StackAtTop");
  }
  void Activate() {
    active = true;
    ++activate_calls;
    RecordShowEvent("Activate");
    if (auto cb = on_activate) cb();
  }
  std::unique_ptr<PaintAsActiveLock> LockPaintAsActive() {
    auto lock = std::make_unique<PaintAsActiveLock>(&lock_live_count);
    if (on_lock_paint_as_active) on_lock_paint_as_active();
    return lock;
  }
};
struct NativeViewHost {
  enum class FocusBehavior { NEVER, ALWAYS };
  bool focused = false;
  int request_focus_calls = 0;
  FocusBehavior focus_behavior = FocusBehavior::NEVER;
  std::function<void()> focus_manager_listener;
  virtual ~NativeViewHost() = default;
  void SetFocusBehavior(FocusBehavior fb) { focus_behavior = fb; }
  bool HasFocus() const { return focused; }
  virtual void OnFocus() {}
  void RequestFocus() {
    ++request_focus_calls;
    focused = true;
    OnFocus();
    if (focus_manager_listener) focus_manager_listener();
  }
};
HWND HWNDForWidget(Widget* w) { return static_cast<HWND>(w); }
}  // namespace views

static void* g_fake_child_nv = reinterpret_cast<void*>(0xC0FFEEu);
static HWND g_os_focus = nullptr;
static HWND g_os_foreground = nullptr;
static HWND g_child_parent_hwnd = nullptr;
static std::map<HWND, HWND> g_root_ancestor_map;
static std::set<HWND> g_destroyed_hwnds;
static int g_set_focus_calls = 0;
static int g_invoke_reply_calls = 0;
static bool g_last_reply_ok = false;
static int g_focus_native_calls = 0;
static void* g_last_focused_nv = nullptr;
static bool g_window_valid = true;

using SUBCLASSPROC = LRESULT (*)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
struct SubclassSlot {
  HWND hwnd = nullptr;
  SUBCLASSPROC proc = nullptr;
  UINT_PTR id = 0;
  DWORD_PTR ref = 0;
};
static SubclassSlot g_subclass{};
static int g_set_subclass_calls = 0;
static int g_remove_subclass_calls = 0;

bool SetWindowSubclass(HWND h, SUBCLASSPROC p, UINT_PTR id, DWORD_PTR ref) {
  ++g_set_subclass_calls;
  g_subclass = {h, p, id, ref};
  return true;
}
bool RemoveWindowSubclass(HWND h, SUBCLASSPROC p, UINT_PTR id) {
  ++g_remove_subclass_calls;
  if (g_subclass.hwnd != h || g_subclass.proc != p || g_subclass.id != id) {
    return false;
  }
  g_subclass = {};
  return true;
}
bool IsWindow(HWND h) {
  return h != nullptr && g_window_valid && !g_destroyed_hwnds.contains(h);
}
bool IsWindowEnabled(HWND h) { return IsWindow(h); }
HWND GetFocus() { return g_os_focus; }
HWND GetForegroundWindow() { return g_os_foreground; }
HWND GetAncestor(HWND h, UINT flags) {
  if (flags == GA_ROOT) {
    auto it = g_root_ancestor_map.find(h);
    if (it != g_root_ancestor_map.end()) return it->second;
  }
  return h;
}
bool IsChild(HWND parent, HWND child) {
  return parent != nullptr && child == g_fake_child_nv &&
         parent == g_child_parent_hwnd;
}
HWND SetFocus(HWND h) {
  HWND prev = g_os_focus;
  g_os_focus = h;
  ++g_set_focus_calls;
  return prev;
}
LRESULT DefSubclassProc(HWND, UINT, WPARAM, LPARAM) { return 0; }
HRESULT DwmSetWindowAttribute(HWND hwnd, DWORD attr, const void* pv, DWORD cb) {
  if (attr == DWMWA_CLOAK && pv && cb == sizeof(BOOL)) {
    ++g_dwm_cloak_calls;
    const BOOL on = *static_cast<const BOOL*>(pv);
    if (on) {
      RecordShowEvent("DWMWA_CLOAK(TRUE)");
      if (!SUCCEEDED(g_dwm_cloak_on_hr)) {
        return g_dwm_cloak_on_hr;
      }
      g_hwnd_cloaked[hwnd] = true;
      return S_OK;
    }
    RecordShowEvent("DWMWA_CLOAK(FALSE)");
    g_hwnd_cloaked[hwnd] = false;
    return S_OK;
  }
  return S_OK;
}
HRESULT DwmFlush() {
  ++g_dwm_flush_calls;
  RecordShowEvent("DwmFlush");
  return g_dwm_flush_hr;
}

void DispatchWinMsg(HWND h, UINT msg) {
  if (g_subclass.hwnd == h && g_subclass.proc) {
    g_subclass.proc(h, msg, 0, 0, g_subclass.id, g_subclass.ref);
  }
}

namespace zan {

constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);

struct ZanWinVsyncPump {
  std::vector<uint64_t> registered_keys;
  std::vector<uint64_t> kicked_keys;
  std::vector<uint64_t> unregistered_keys;
  static ZanWinVsyncPump* Get() {
    static ZanWinVsyncPump p;
    return &p;
  }
  void Reset() {
    registered_keys.clear();
    kicked_keys.clear();
    unregistered_keys.clear();
  }
  void RegisterSurface(uint64_t key, views::Widget*) { registered_keys.push_back(key); }
  void Kick(uint64_t key) { kicked_keys.push_back(key); }
  void UnregisterSurface(uint64_t key) { unregistered_keys.push_back(key); }
};

inline void PrepareRemoteLayer(auto...) {}
inline void SyncRemoteLayer(auto...) {}
inline void ParkRemoteLayer(auto...) {}
inline void SetWindowGlassRegionPlatform(auto...) {}

struct ZanInvarLoader {
  bool loaded = true;
  bool has_tick = true;
  bool has_present_now = false;
  bool has_present_now_ex = false;
  bool has_clear_visual = false;
  bool has_set_root_cloaked = true;
  static ZanInvarLoader* Get() {
    static ZanInvarLoader l;
    return &l;
  }
  static ZanInvarLoader* ForSurface(const char*) { return Get(); }
  static ZanInvarLoader* RemoteIfLoaded() { return nullptr; }
  bool is_loaded() const { return loaded; }
  static void* NativeViewFn(int32_t id) { return id > 0 ? g_fake_child_nv : nullptr; }
  static void InvokeReplyFn(int32_t, uint64_t, int32_t ok, const char*, uint32_t) {
    g_last_reply_ok = ok;
    ++g_invoke_reply_calls;
  }
  static void TickFn() {
    ++g_invar_tick_calls;
    RecordShowEvent("tick");
    if (auto cb = g_on_invar_tick) cb();
  }
  static int32_t PresentNowFn(int32_t sid) {
    ++g_present_now_calls;
    g_last_present_now_sid = sid;
    RecordShowEvent("present_now");
    if (auto cb = g_on_present_now) return cb(sid);
    return g_present_now_rc;
  }
  static int32_t PresentNowExFn(int32_t sid, uint32_t flags) {
    ++g_present_now_ex_calls;
    g_last_present_now_ex_sid = sid;
    g_last_present_now_ex_flags = flags;
    RecordShowEvent("present_now_ex");
    if (auto cb = g_on_present_now) return cb(sid);
    return g_present_now_ex_rc;
  }
  static int32_t ClearVisualFn(int32_t sid) {
    ++g_clear_visual_calls;
    g_last_clear_visual_sid = sid;
    RecordShowEvent("clear_visual");
    return g_clear_visual_rc;
  }
  static int32_t SetRootCloakedFn(int32_t sid, int32_t cloaked) {
    ++g_dwm_cloak_calls;
    HWND key = reinterpret_cast<HWND>(static_cast<uintptr_t>(sid));
    if (cloaked) {
      RecordShowEvent("root_cloak(1)");
      if (!SUCCEEDED(g_dwm_cloak_on_hr)) {
        return 0;
      }
      g_hwnd_cloaked[key] = true;
      return 1;
    }
    RecordShowEvent("root_cloak(0)");
    g_hwnd_cloaked[key] = false;
    return 1;
  }
  auto native_view() const { return &NativeViewFn; }
  auto invoke_reply() const { return &InvokeReplyFn; }
  void (*tick() const)() { return has_tick ? &TickFn : nullptr; }
  int32_t (*present_now() const)(int32_t) {
    return has_present_now ? &PresentNowFn : nullptr;
  }
  int32_t (*present_now_ex() const)(int32_t, uint32_t) {
    return has_present_now_ex ? &PresentNowExFn : nullptr;
  }
  int32_t (*clear_visual() const)(int32_t) {
    return has_clear_visual ? &ClearVisualFn : nullptr;
  }
  int32_t (*set_root_cloaked() const)(int32_t, int32_t) {
    return has_set_root_cloaked ? &SetRootCloakedFn : nullptr;
  }
};

"""
        + take(src, "ZanInvarLoader* OverlayLoader()", "constexpr base::TimeDelta kDeactivationSettleDelay")
        + cloak_cls_block
        + r"""
static int g_sync_native_bounds_calls = 0;
struct WinNativeSurfaceHandle {
  uintptr_t bits = 0;
  static WinNativeSurfaceHandle FromRaw(void* raw) {
    return {reinterpret_cast<uintptr_t>(raw)};
  }
  bool is_remote() const {
    return (bits & (uintptr_t{0xFFFFFFFFu} << 32)) == (uintptr_t{0x5A414E52u} << 32) &&
           (bits & 0xFFFFFFFFu) != 0u;
  }
};
void FocusInvarNativeViewPlatform(views::NativeViewHost*, void* nv) {
  ++g_focus_native_calls;
  g_last_focused_nv = nv;
  g_os_focus = nv;
}
void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost*, void*) {
  ++g_sync_native_bounds_calls;
}

"""
        + host_cls_block
        + r"""
class ZanOverlayWidget {
 public:
  ZanInvarLoader* SurfaceLoader() const { return OverlayLoader(); }
  struct MockSidebar {
    int stop_omnibox_calls = 0;
    int focus_active_wc_calls = 0;
    std::string active_profile_id = "Default";
    void StopOmniboxSession() { ++stop_omnibox_calls; }
    void FocusActiveWebContents() { ++focus_active_wc_calls; }
    std::string GetActiveProfileId() const { return active_profile_id; }
  };
  struct ZanWindowGroup {
    views::Widget* active_mw = nullptr;
    views::Widget* GetActiveMemberWidget() const { return active_mw; }
  };
  struct ZanWindowGroupManager {
    ZanWindowGroup* active_group = nullptr;
    static ZanWindowGroupManager* GetInstance() {
      static ZanWindowGroupManager mgr;
      return &mgr;
    }
    ZanWindowGroup* GetGroupForHost(void*) const { return active_group; }
  };
  void* browser_ = nullptr;
  struct { int generation = 0; } popup_owner_;
  void ReleasePopupKeyboard(bool to_sidebar);
  void RefreshPopupMouseAccess(bool = true) {}
  bool CanPresentPopup() const { return true; }
  struct Surface {
    int slot;
    uint64_t instance;
    bool operator==(const Surface&) const = default;
  };
  uint64_t instance = 1;
  Surface surface() const { return {invar_surface_id_, instance}; }
  int popup_screen_bounds_ = 0;
  bool stage_ = false;
  int stage_screen_bounds_ = 0;
  void EndStage(bool = false, bool = false) { stage_ = false; }
  uint64_t root_revision_ = 0;
  MockSidebar* invar_sidebar_ = nullptr;
  std::unique_ptr<views::Widget> widget_ = std::make_unique<views::Widget>();
  views::Widget* browser_widget_ = nullptr;
  views::NativeViewHost* invar_host_ = nullptr;
  int32_t invar_surface_id_ = 1;
  bool invar_attached_ = true;
  bool visual_cleared_ = false;
  bool focus_active_web_contents_on_hide_ = false;
  bool focusing_invar_surface_ = false;
  std::unique_ptr<views::PaintAsActiveLock> paint_as_active_lock_;
  base::WeakPtrFactory<ZanOverlayWidget> weak_factory_{this};

  bool IsShowing() const { return widget_ && widget_->IsVisible(); }
  bool floating_boost_ = false;
  std::string floating_boost_profile_id_;
  struct { void clear() {} } last_overlay_request_;
  bool IsFloatingBoost() const { return popup_owner_.generation == 0 && floating_boost_; }
  bool IsMruSwitcher() const { return false; }
  static int FloatingBoostBoundsFor(int b) { return b; }
  static int MruSwitcherBoundsFor(views::Widget* w) { return w->GetClientAreaBoundsInScreen(); }
  views::Widget* GetBrowserWidget() const { return browser_widget_; }
  void ApplyWindowCorners() {}
  bool BeginRemoteFrameCloak(ZanInvarLoader*) { return false; }
  void ScheduleRemoteFrameUncloak() {}
  void EndRemoteFrameCloak() {}
  void OnRemoteFrameHidden() {}
  void PushInvarOverlayDeltaOnly(const base::DictValue&, bool) {}
  void KickVsyncPump();
  int default_browser_refresh_calls = 0;
  void MaybeRefreshDefaultBrowserStatus() { ++default_browser_refresh_calls; }
  void SyncBounds();
  bool RunShowLockAndPresent(views::Widget* browser_widget,
                             bool duplicate_burst = false) {
    const auto revision = root_revision_;
"""
        + show_lock_and_present
        + r"""
  }
  bool Hide() { return RunHideInternalWin(/*restore_member_focus=*/true); }
  bool HideInternal(bool restore_member_focus, bool externally_hidden = false) {
    return RunHideInternalWin(restore_member_focus, externally_hidden);
  }
  bool RunHideInternalWin(bool restore_member_focus, bool externally_hidden = false) {
    base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
    const auto revision = root_revision_;
    const bool focus_web_contents =
        std::exchange(focus_active_web_contents_on_hide_, false);
"""
        + hide_internal_body
        + r"""
    return true;
  }
  void RunOverlayCloseInvoke(uint64_t req_id, const std::string& method) {
"""
        + overlay_close_branch
        + r"""
  }
  void HideIfFocusMovedToBrowser(uint64_t) {}
  void InstallParentFocusSubclass();
  void UninstallParentFocusSubclass();
  void HandleParentNativeSetFocus();
  void FocusInvarSurface(bool request_view_focus);
  void OnInvarHostFocused();
  bool ClosePopup(const char*) { popup_owner_.generation = 0; return true; }
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible);
  void OnWidgetVisibilityOnScreenChanged(views::Widget* widget, bool visible);
  void OnWidgetActivationChanged(views::Widget* widget, bool active);
};
"""
        + take(src, "void ZanOverlayWidget::ReleasePopupKeyboard(", "void ZanOverlayWidget::DismissPopup()")
        + prod_block
        + "\n"
        + sync_bounds_block
        + "\n"
        + act_block
        + r"""
}  // namespace zan

static int g_checks = 0;
static void Check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
  ++g_checks;
}

int main() {
  using namespace zan;
  views::Widget browser_w;
  ZanOverlayWidget ov;
  ZanOverlayNativeViewHost host(base::RepeatingClosure([&]() { ov.OnInvarHostFocused(); }));
  ov.browser_widget_ = &browser_w;
  ov.invar_host_ = &host;

  // 1. Show / FocusInvarSurface(true) with REAL ZanOverlayNativeViewHost::OnFocus()
  //    must guard re-entrancy and focus native child once.
  ov.FocusInvarSurface(true);
  Check(host.focus_behavior == views::NativeViewHost::FocusBehavior::ALWAYS &&
            host.request_focus_calls == 1 && g_focus_native_calls == 1 &&
            g_last_focused_nv == g_fake_child_nv,
        "FocusInvarSurface(true) guards real OnFocus recursion and focuses native child once");

  // 2. Direct REAL Views OnFocus() override forwards to native child without RequestFocus loop.
  host.OnFocus();
  Check(host.request_focus_calls == 1 && g_focus_native_calls == 2,
        "Real ZanOverlayNativeViewHost::OnFocus forwards without RequestFocus loop");

  // 3. Activation restores native child focus with 0 delayed hide posts and refreshes default-browser state.
  host.focused = false;
  const int db_calls_before_act = ov.default_browser_refresh_calls;
  ov.OnWidgetActivationChanged(ov.widget_.get(), true);
  Check(host.request_focus_calls == 2 && g_focus_native_calls == 3 &&
            base::g_delayed_hide_posts == 0 &&
            ov.default_browser_refresh_calls == db_calls_before_act + 1,
        "OnWidgetActivationChanged(overlay, true) refocuses child and refreshes default browser");

  // 4. Deactivation schedules hide without touching native focus or refreshing default browser.
  ov.OnWidgetActivationChanged(ov.widget_.get(), false);
  Check(g_focus_native_calls == 3 && base::g_delayed_hide_posts == 1 &&
            ov.default_browser_refresh_calls == db_calls_before_act + 1,
        "OnWidgetActivationChanged(overlay, false) schedules hide only");

  // 5. Real Win32 subclass install -> WM_SETFOCUS while active & Views still focused.
  ov.InstallParentFocusSubclass();
  HWND parent_hwnd = views::HWNDForWidget(ov.widget_.get());
  Check(g_set_subclass_calls == 1 && g_subclass.hwnd == parent_hwnd &&
            g_subclass.proc != nullptr,
        "InstallParentFocusSubclass registers proc on overlay parent HWND");

  ov.widget_->visible = true;
  ov.widget_->active = true;
  host.focused = true;
  g_os_focus = parent_hwnd;
  const int req_before = host.request_focus_calls;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  Check(g_focus_native_calls == 4 && g_os_focus == g_fake_child_nv &&
            host.request_focus_calls == req_before,
        "WM_SETFOCUS through real subclass proc restores child HWND focus with 0 Views churn");

  // 6. WM_SETFOCUS when focus already left parent_hwnd (GetFocus() != parent_hwnd) is ignored.
  g_os_focus = g_fake_child_nv;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  Check(g_focus_native_calls == 4,
        "WM_SETFOCUS ignored when child already owns OS focus");

  // 7. Inactive or hidden overlay ignores WM_SETFOCUS through real subclass proc.
  ov.widget_->active = false;
  g_os_focus = parent_hwnd;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  ov.widget_->active = true;
  ov.widget_->visible = false;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  Check(g_focus_native_calls == 4 && g_os_focus == parent_hwnd,
        "Inactive or hidden overlay never steals focus on WM_SETFOCUS");

  // 7b. Floating Boost overlay: clicking web page leaves focus on web page
  //     (widget_->active == false), while returning focus to the Boost HWND
  //     forwards WM_SETFOCUS back to the embedded child Invar editor.
  ov.floating_boost_ = true;
  ov.widget_->visible = true;
  ov.widget_->active = false;
  g_os_focus = parent_hwnd;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  Check(g_focus_native_calls == 4 && g_os_focus == parent_hwnd,
        "Floating boost leaves focus on webpage when overlay HWND is inactive");
  ov.widget_->active = true;
  g_os_focus = parent_hwnd;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  Check(g_focus_native_calls == 5 && g_os_focus == g_fake_child_nv,
        "Floating boost restores child Invar keyboard focus when Boost HWND regains WM_SETFOCUS");

  // 7c. Re-entrant deactivation inside LockPaintAsActive() must NOT write back
  //     a stale paint_as_active_lock_ (live_locks must return to 0).
  ov.paint_as_active_lock_.reset();
  browser_w.on_lock_paint_as_active = [&]() {
    ov.widget_->active = false;
    ov.OnWidgetActivationChanged(ov.widget_.get(), false);
  };
  ov.widget_->active = true;
  ov.OnWidgetActivationChanged(ov.widget_.get(), true);
  browser_w.on_lock_paint_as_active = {};
  Check(!ov.widget_->active && !ov.paint_as_active_lock_ &&
            browser_w.lock_live_count == 0,
        "Re-entrant deactivation inside LockPaintAsActive drops local lock (live_locks == 0)");

  ov.floating_boost_ = false;
  g_focus_native_calls = 4;

  // 8. Unloaded loader / detached / invalid surface never refocuses Views or native child.
  ov.widget_->visible = true;
  ov.widget_->active = true;
  ZanInvarLoader::Get()->loaded = false;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  ov.FocusInvarSurface(true);
  ZanInvarLoader::Get()->loaded = true;
  ov.invar_attached_ = false;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  ov.invar_attached_ = true;
  ov.invar_surface_id_ = -1;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  ov.invar_surface_id_ = 1;
  Check(g_focus_native_calls == 4 && host.request_focus_calls == req_before,
        "Unloaded/detached/invalid surface guards block WM_SETFOCUS and FocusInvarSurface");

  // 9. WM_NCDESTROY removes subclass and cleans up registry cleanly.
  DispatchWinMsg(parent_hwnd, WM_NCDESTROY);
  Check(g_subclass.proc == nullptr && ParentFocusSubclasses().empty(),
        "WM_NCDESTROY removes subclass and erases registry");
  g_os_focus = parent_hwnd;
  DispatchWinMsg(parent_hwnd, WM_SETFOCUS);
  Check(g_focus_native_calls == 4, "Removed subclass ignores subsequent WM_SETFOCUS");

  // 10. Re-install and explicit UninstallParentFocusSubclass cleans up cleanly.
  ov.InstallParentFocusSubclass();
  Check(g_subclass.proc != nullptr && ParentFocusSubclasses().size() == 1,
        "Re-install registers subclass cleanly");
  ov.UninstallParentFocusSubclass();
  Check(g_subclass.proc == nullptr && ParentFocusSubclasses().empty(),
        "Explicit UninstallParentFocusSubclass removes subclass and erases registry");

  // 11. Astra R1 P1: synchronous FocusManager listener hiding overlay during RequestFocus()
  //     must NOT forward native focus after RequestFocus returns, and must reset guard.
  host.focused = false;
  ov.widget_->visible = true;
  ov.widget_->active = true;
  host.focus_manager_listener = [&]() { ov.widget_->visible = false; };
  const int before_hide = g_focus_native_calls;
  ov.FocusInvarSurface(true);
  host.focus_manager_listener = nullptr;
  Check(g_focus_native_calls == before_hide && !ov.focusing_invar_surface_,
        "Synchronous hide during RequestFocus skips native focus and resets guard");

  // 11b. Astra R2 P2: synchronous deactivation during RequestFocus() while still visible
  //      must NOT steal focus back from browser (pending delayed hide).
  host.focused = false;
  ov.widget_->visible = true;
  ov.widget_->active = true;
  host.focus_manager_listener = [&]() {
    ov.widget_->active = false;
    g_os_focus = &browser_w;
    ov.OnWidgetActivationChanged(ov.widget_.get(), false);
  };
  const int before_deactivate = g_focus_native_calls;
  ov.OnWidgetActivationChanged(ov.widget_.get(), true);
  host.focus_manager_listener = nullptr;
  Check(g_focus_native_calls == before_deactivate && g_os_focus == &browser_w &&
            !ov.focusing_invar_surface_,
        "Focus moved to browser during restoration must stay with browser");

  // 12. Astra R1 P1: synchronous owner destruction during RequestFocus() must not UAF
  //     on guard teardown or post-RequestFocus member access (verified under ASan).
  {
    auto owned_ov = std::make_unique<ZanOverlayWidget>();
    ZanOverlayNativeViewHost owned_host(base::RepeatingClosure([&]() {
      if (owned_ov) owned_ov->OnInvarHostFocused();
    }));
    owned_ov->browser_widget_ = &browser_w;
    owned_ov->invar_host_ = &owned_host;
    owned_host.focus_manager_listener = [&]() { owned_ov.reset(); };
    const int before_destroy = g_focus_native_calls;
    owned_ov->OnWidgetActivationChanged(owned_ov->widget_.get(), true);
    Check(!owned_ov && g_focus_native_calls == before_destroy,
          "Synchronous destroy during OnWidgetActivationChanged/RequestFocus exits cleanly with zero UAF");
  }

  // 13. PR #99 R1 Astra P1: owner stays alive while `widget_` is closed/reset
  //     synchronously during RequestFocus -> OnWidgetActivationChanged MUST NOT
  //     kick VSync or touch the replaced/null widget.
  {
    ZanWinVsyncPump::Get()->Reset();
    ZanOverlayWidget ov_w;
    ZanOverlayNativeViewHost w_host(base::RepeatingClosure([&]() { ov_w.OnInvarHostFocused(); }));
    ov_w.browser_widget_ = &browser_w;
    ov_w.invar_host_ = &w_host;
    w_host.focus_manager_listener = [&]() { ov_w.widget_.reset(); };
    ov_w.OnWidgetActivationChanged(ov_w.widget_.get(), true);
    Check(!ov_w.widget_ && ZanWinVsyncPump::Get()->kicked_keys.empty(),
          "Owner alive with synchronously destroyed widget skips KickVsyncPump");
  }

  // 14. Production SyncBounds() widget-swap re-entrancy: if SetBounds() swaps
  //     `widget_` to a replacement widget while keeping both widgets alive,
  //     the stale SyncBounds() frame MUST abort before layout, native bounds,
  //     or KickVsyncPump on the replacement widget.
  {
    ZanWinVsyncPump::Get()->Reset();
    ZanOverlayWidget ov_swap;
    ZanOverlayNativeViewHost swap_host(base::RepeatingClosure([&]() {}));
    ov_swap.browser_widget_ = &browser_w;
    ov_swap.invar_host_ = &swap_host;
    std::unique_ptr<views::Widget> parked_old;
    views::Widget* old_raw = ov_swap.widget_.get();
    views::Widget* repl_raw = nullptr;
    const int sync_before = g_sync_native_bounds_calls;
    old_raw->on_set_bounds = [&]() {
      auto repl = std::make_unique<views::Widget>();
      repl_raw = repl.get();
      parked_old = std::move(ov_swap.widget_);
      ov_swap.widget_ = std::move(repl);
    };
    ov_swap.SyncBounds();
    Check(parked_old.get() == old_raw && repl_raw != nullptr &&
              old_raw->layout_calls == 0 && repl_raw->layout_calls == 0 &&
              g_sync_native_bounds_calls == sync_before &&
              ZanWinVsyncPump::Get()->kicked_keys.empty(),
          "SyncBounds() aborts immediately when SetBounds() swaps widget_ (0 old/replacement layout, 0 kick)");
  }

  // 15. Production SyncBounds() owner destruction during SetBounds() must exit
  //     cleanly with 0 UAF under ASan.
  {
    auto owned_swap = std::make_unique<ZanOverlayWidget>();
    ZanOverlayNativeViewHost swap_host(base::RepeatingClosure([&]() {}));
    owned_swap->browser_widget_ = &browser_w;
    owned_swap->invar_host_ = &swap_host;
    const int sync_before = g_sync_native_bounds_calls;
    owned_swap->widget_->on_set_bounds = [&]() { owned_swap.reset(); };
    owned_swap->SyncBounds();
    Check(!owned_swap && g_sync_native_bounds_calls == sync_before,
          "SyncBounds() owner destroy during SetBounds() exits with 0 UAF");
  }

  {
    ZanOverlayWidget ov;
    ov.browser_widget_ = &browser_w;
    auto* same = ov.widget_.get();
    same->on_set_bounds = [&]() { ++ov.root_revision_; };
    Check(!ov.RunShowLockAndPresent(&browser_w) && same->show_calls == 0 &&
              same->activate_calls == 0, "replacement root on same widget aborts old Show");
    ov.popup_owner_.generation = 1;
    const int before = g_invoke_reply_calls;
    ov.RunOverlayCloseInvoke(123, "overlayClose");
    Check(g_invoke_reply_calls == before + 1 && same->hide_calls == 0 &&
              !g_last_reply_ok, "legacy close returns rejection without hiding popup");
  }

  {
    ZanOverlayWidget ov;
    views::Widget clicked, host;
    ov.browser_widget_ = &host;
    HWND hidden = views::HWNDForWidget(ov.widget_.get());
    HWND target = views::HWNDForWidget(&host);
    host.on_activate = [&]() { g_os_foreground = target; };
    g_os_foreground = hidden;
    g_os_focus = hidden;
    ov.ReleasePopupKeyboard(false);
    Check(g_os_foreground == target && g_os_focus == target,
          "action releases native keyboard stuck on hidden popup to browser");
    g_os_foreground = g_os_focus = views::HWNDForWidget(&clicked);
    ov.ReleasePopupKeyboard(false);
    Check(g_os_foreground == views::HWNDForWidget(&clicked) && host.activate_calls == 1,
          "an outside click that took focus keeps it");
    g_os_foreground = nullptr;
    g_os_focus = nullptr;
  }

  // 16. Production Show() LockPaintAsActive() re-entrancy (PR #105 R1 P1):
  //     if LockPaintAsActive() clears widget_, replaces widget_, or destroys
  //     owner, Show() MUST abort before writing paint_as_active_lock_ or
  //     calling SyncBounds()/Show()/KickVsyncPump(), and release the lock.
  {
    ZanWinVsyncPump::Get()->Reset();
    views::Widget bw;
    ZanOverlayWidget ov_clear;
    ZanOverlayNativeViewHost h1(base::RepeatingClosure([&]() {}));
    ov_clear.browser_widget_ = &bw;
    ov_clear.invar_host_ = &h1;
    bw.on_lock_paint_as_active = [&]() { ov_clear.widget_.reset(); };
    const bool ok_clear = ov_clear.RunShowLockAndPresent(&bw);
    Check(!ok_clear && !ov_clear.paint_as_active_lock_ && bw.lock_live_count == 0 &&
              ZanWinVsyncPump::Get()->kicked_keys.empty(),
          "Show() aborts and drops lock when LockPaintAsActive() clears widget_");

    ZanOverlayWidget ov_repl;
    ZanOverlayNativeViewHost h2(base::RepeatingClosure([&]() {}));
    ov_repl.browser_widget_ = &bw;
    ov_repl.invar_host_ = &h2;
    std::unique_ptr<views::Widget> old_w;
    views::Widget* repl_w = nullptr;
    bw.on_lock_paint_as_active = [&]() {
      auto nw = std::make_unique<views::Widget>();
      repl_w = nw.get();
      old_w = std::move(ov_repl.widget_);
      ov_repl.widget_ = std::move(nw);
    };
    const bool ok_repl = ov_repl.RunShowLockAndPresent(&bw);
    Check(!ok_repl && !ov_repl.paint_as_active_lock_ && bw.lock_live_count == 0 &&
              repl_w && repl_w->show_calls == 0 && repl_w->layout_calls == 0 &&
              ZanWinVsyncPump::Get()->kicked_keys.empty(),
          "Show() aborts when LockPaintAsActive() replaces widget_ (0 show/layout/kick on replacement)");

    auto owned_lock = std::make_unique<ZanOverlayWidget>();
    ZanOverlayNativeViewHost h3(base::RepeatingClosure([&]() {}));
    owned_lock->browser_widget_ = &bw;
    owned_lock->invar_host_ = &h3;
    bw.on_lock_paint_as_active = [&]() { owned_lock.reset(); };
    const bool ok_destroy = owned_lock->RunShowLockAndPresent(&bw);
    Check(!ok_destroy && !owned_lock && bw.lock_live_count == 0,
          "Show() owner destroy inside LockPaintAsActive() exits with 0 UAF and releases lock");
  }

  // 17. Production FocusInvarSurface() target-swap re-entrancy (PR #105 R1 P2):
  //     if RequestFocus() swaps in another live visible active widget/host/surface,
  //     the stale activation frame MUST NOT focus the replacement or kick VSync.
  {
    ZanWinVsyncPump::Get()->Reset();
    ZanOverlayWidget ov_f;
    ZanOverlayNativeViewHost old_host(base::RepeatingClosure([&]() {}));
    ZanOverlayNativeViewHost repl_host(base::RepeatingClosure([&]() {}));
    ov_f.browser_widget_ = &browser_w;
    ov_f.invar_host_ = &old_host;
    std::unique_ptr<views::Widget> parked;
    old_host.focus_manager_listener = [&]() {
      parked = std::move(ov_f.widget_);
      ov_f.widget_ = std::make_unique<views::Widget>();
      ov_f.widget_->visible = true;
      ov_f.widget_->active = true;
      ov_f.invar_host_ = &repl_host;
      ov_f.invar_surface_id_ = 2;
    };
    const int before_focus = g_focus_native_calls;
    ov_f.OnWidgetActivationChanged(ov_f.widget_.get(), true);
    Check(g_focus_native_calls == before_focus &&
              ZanWinVsyncPump::Get()->kicked_keys.empty(),
          "FocusInvarSurface() skips native focus and VSync kick when RequestFocus() swaps widget/host/surface");
  }

  // 18. Production KickVsyncPump() positive wiring check (PR #105 R1 P2):
  //     visible overlay kicks pump with exact reinterpret_cast<uint64_t>(this)
  //     key; hidden overlay emits 0 kicks.
  {
    ZanWinVsyncPump::Get()->Reset();
    views::Widget bw;
    ZanOverlayWidget ov_pos;
    ZanOverlayNativeViewHost pos_host(base::RepeatingClosure([&]() {}));
    ov_pos.browser_widget_ = &bw;
    ov_pos.invar_host_ = &pos_host;
    const uint64_t expected_key = reinterpret_cast<uint64_t>(&ov_pos);
    ov_pos.widget_->visible = false;
    ov_pos.KickVsyncPump();
    Check(ZanWinVsyncPump::Get()->kicked_keys.empty(),
          "KickVsyncPump() emits 0 kicks when overlay is hidden");
    ov_pos.widget_->visible = true;
    const bool ok_show = ov_pos.RunShowLockAndPresent(&bw);
    Check(ok_show && !ZanWinVsyncPump::Get()->kicked_keys.empty() &&
              ZanWinVsyncPump::Get()->kicked_keys.front() == expected_key &&
              ZanWinVsyncPump::Get()->kicked_keys.back() == expected_key,
          "Production Show()/KickVsyncPump() kicks ZanWinVsyncPump with exact overlay key");
  }

  // 19. Production Win32 HideInternal() focus restoration after WS_EX_TOOLWINDOW
  //     SWP_NOACTIVATE hide (real Win11 Gate 2 GetGUIThreadInfo P0 regression).
  {
    views::Widget bw;
    bw.visible = true;
    bw.active = false;
    ZanOverlayWidget::MockSidebar sb;
    ZanOverlayWidget ov_h;
    ov_h.browser_widget_ = &bw;
    ov_h.invar_sidebar_ = &sb;
    ov_h.widget_->visible = true;
    ov_h.widget_->active = true;
    g_os_foreground = views::HWNDForWidget(ov_h.widget_.get());
    g_child_parent_hwnd = views::HWNDForWidget(ov_h.widget_.get());
    g_os_focus = g_fake_child_nv;
    bw.on_activate = [&]() { g_os_foreground = views::HWNDForWidget(&bw); };
    const int prev_set_focus = g_set_focus_calls;
    const bool hid = ov_h.RunHideInternalWin(/*restore_member_focus=*/true);
    Check(hid && sb.stop_omnibox_calls == 1 && bw.activate_calls == 1 &&
              sb.focus_active_wc_calls == 0 &&
              g_os_foreground == views::HWNDForWidget(&bw) &&
              g_os_focus == views::HWNDForWidget(&bw) &&
              g_set_focus_calls == prev_set_focus + 1,
          "Win32 HideInternal restores foreground and moves Win32 focus off hidden child HWND to browser without stealing WebContents focus on cancel");

    // Committed navigation in overlay -> HideInternal hands focus to active WebContents once:
    ov_h.widget_->visible = true;
    ov_h.widget_->active = true;
    ov_h.focus_active_web_contents_on_hide_ = true;
    g_os_foreground = views::HWNDForWidget(ov_h.widget_.get());
    g_os_focus = g_fake_child_nv;
    const bool hid_nav = ov_h.RunHideInternalWin(/*restore_member_focus=*/true);
    Check(hid_nav && sb.focus_active_wc_calls == 1 &&
              !ov_h.focus_active_web_contents_on_hide_,
          "Win32 HideInternal calls FocusActiveWebContents once after navigation commit");

    // External app holds foreground -> zero focus theft:
    ov_h.widget_->visible = true;
    ov_h.widget_->active = false;
    bw.active = false;
    int ext_marker = 0;
    g_os_foreground = &ext_marker;
    g_os_focus = nullptr;
    const int before_ext_act = bw.activate_calls;
    const int before_ext_foc = g_set_focus_calls;
    ov_h.RunHideInternalWin(/*restore_member_focus=*/true);
    Check(bw.activate_calls == before_ext_act &&
              g_set_focus_calls == before_ext_foc &&
              g_os_foreground == &ext_marker,
          "Win32 HideInternal does not steal foreground from external app");

    // Minimized browser window -> MUST NOT un-minimize:
    ov_h.widget_->visible = true;
    ov_h.widget_->active = true;
    bw.minimized = true;
    g_os_foreground = views::HWNDForWidget(ov_h.widget_.get());
    g_os_focus = g_fake_child_nv;
    const int before_min_act = bw.activate_calls;
    ov_h.RunHideInternalWin(/*restore_member_focus=*/true);
    Check(bw.activate_calls == before_min_act,
          "Win32 HideInternal does not activate a minimized browser widget");
    bw.minimized = false;

    // 19b. Hide() hands foreground to another window -> 0 old host Activate/SetFocus:
    {
      views::Widget old_browser;
      views::Widget new_win;
      ZanOverlayWidget ov_ho;
      ov_ho.browser_widget_ = &old_browser;
      g_os_foreground = views::HWNDForWidget(ov_ho.widget_.get());
      g_os_focus = g_os_foreground;
      ov_ho.widget_->on_hide = [&]() {
        ov_ho.widget_->active = false;
        g_os_foreground = views::HWNDForWidget(&new_win);
        g_os_focus = views::HWNDForWidget(&new_win);
      };
      const int prev_foc = g_set_focus_calls;
      ov_ho.RunHideInternalWin(/*restore_member_focus=*/true);
      Check(old_browser.activate_calls == 0 && g_set_focus_calls == prev_foc &&
                g_os_foreground == views::HWNDForWidget(&new_win),
            "Win32 HideInternal skips Activate/SetFocus when Hide() hands foreground to another window");
    }

    // 19b2. Hide() leaves transient null foreground (OS window handoff) -> 0 Activate/SetFocus:
    {
      views::Widget old_browser;
      ZanOverlayWidget ov_null_fg;
      ov_null_fg.browser_widget_ = &old_browser;
      g_os_foreground = views::HWNDForWidget(ov_null_fg.widget_.get());
      g_os_focus = g_os_foreground;
      ov_null_fg.widget_->on_hide = [&]() {
        ov_null_fg.widget_->active = false;
        g_os_foreground = nullptr;
        g_os_focus = nullptr;
      };
      const int prev_foc = g_set_focus_calls;
      ov_null_fg.RunHideInternalWin(/*restore_member_focus=*/true);
      Check(old_browser.activate_calls == 0 && g_set_focus_calls == prev_foc,
            "Win32 HideInternal skips Activate/SetFocus when GetForegroundWindow() is nullptr during handoff");
    }

    // 19c. Activate() fails to take foreground while another thread holds focus:
    {
      views::Widget bw_fail;
      views::Widget other_thread_win;
      ZanOverlayWidget ov_nf;
      ov_nf.browser_widget_ = &bw_fail;
      g_os_foreground = views::HWNDForWidget(ov_nf.widget_.get());
      g_os_focus = g_os_foreground;
      bw_fail.on_activate = [&]() {
        g_os_foreground = views::HWNDForWidget(&other_thread_win);
        g_os_focus = nullptr;
      };
      const int prev_foc = g_set_focus_calls;
      ov_nf.RunHideInternalWin(/*restore_member_focus=*/true);
      Check(bw_fail.activate_calls == 1 && g_set_focus_calls == prev_foc,
            "Win32 HideInternal does not call SetFocus when target does not own foreground after Activate()");
    }

    // 19d. Split View member: destroy inside Activate() -> 0 UAF; alive child
    //      member resolves foreground via GA_ROOT host HWND and receives SetFocus.
    {
      views::Widget host_top;
      auto split_member = std::make_unique<views::Widget>();
      HWND member_hwnd = views::HWNDForWidget(split_member.get());
      g_root_ancestor_map[member_hwnd] = views::HWNDForWidget(&host_top);
      ZanOverlayWidget::ZanWindowGroup grp{split_member.get()};
      ZanOverlayWidget::ZanWindowGroupManager::GetInstance()->active_group = &grp;
      ZanOverlayWidget ov_sp;
      ov_sp.browser_widget_ = &host_top;
      g_os_foreground = views::HWNDForWidget(ov_sp.widget_.get());
      g_child_parent_hwnd = views::HWNDForWidget(ov_sp.widget_.get());
      g_os_focus = g_fake_child_nv;
      split_member->on_activate = [&]() {
        g_destroyed_hwnds.insert(member_hwnd);
        grp.active_mw = nullptr;
        split_member.reset();
      };
      const int prev_foc = g_set_focus_calls;
      ov_sp.RunHideInternalWin(/*restore_member_focus=*/true);
      Check(!split_member && g_set_focus_calls == prev_foc,
            "Win32 HideInternal handles Split member destroy inside Activate() with 0 UAF");
      g_destroyed_hwnds.erase(member_hwnd);
      g_root_ancestor_map.erase(member_hwnd);

      views::Widget alive_member;
      HWND alive_hwnd = views::HWNDForWidget(&alive_member);
      g_root_ancestor_map[alive_hwnd] = views::HWNDForWidget(&host_top);
      grp.active_mw = &alive_member;
      ZanOverlayWidget ov_sp2;
      ov_sp2.browser_widget_ = &host_top;
      g_os_foreground = views::HWNDForWidget(ov_sp2.widget_.get());
      g_child_parent_hwnd = views::HWNDForWidget(ov_sp2.widget_.get());
      g_os_focus = g_fake_child_nv;
      alive_member.on_activate = [&]() {
        g_os_foreground = views::HWNDForWidget(&host_top);
      };
      const int prev_foc2 = g_set_focus_calls;
      ov_sp2.RunHideInternalWin(/*restore_member_focus=*/true);
      Check(alive_member.activate_calls == 1 && g_os_focus == alive_hwnd &&
                g_set_focus_calls == prev_foc2 + 1,
            "Win32 HideInternal resolves Split member foreground via GA_ROOT and moves SetFocus to member");
      g_root_ancestor_map.erase(alive_hwnd);
      ZanOverlayWidget::ZanWindowGroupManager::GetInstance()->active_group = nullptr;
    }

    // 19e. HandleInvarInvoke("overlayClose") with non-zero req_id when Hide()
    //      synchronously destroys ZanOverlayWidget -> 0 UAF and 0 stale reply:
    {
      views::Widget bw_close;
      auto owned_close = std::make_unique<ZanOverlayWidget>();
      owned_close->browser_widget_ = &bw_close;
      g_os_foreground = views::HWNDForWidget(owned_close->widget_.get());
      g_os_focus = g_os_foreground;
      bw_close.on_activate = [&]() { owned_close.reset(); };
      const int prev_replies = g_invoke_reply_calls;
      owned_close->RunOverlayCloseInvoke(/*req_id=*/42u, "overlayClose");
      Check(!owned_close && g_invoke_reply_calls == prev_replies,
            "HandleInvarInvoke(overlayClose) checks weak_self after Hide() with 0 UAF and 0 stale reply");
    }

    g_child_parent_hwnd = nullptr;
  }

  // 20. Production unified Show() Invar Order #2 (present_now_ex + set_root_cloaked) anti-flash gate:
  {
    auto reset_cloak_probe = [&]() {
      g_show_trace.clear();
      g_hwnd_cloaked.clear();
      g_dwm_cloak_on_hr = S_OK;
      g_dwm_flush_hr = S_OK;
      g_dwm_cloak_calls = 0;
      g_dwm_flush_calls = 0;
      g_on_invar_tick = nullptr;
      g_invar_tick_calls = 0;
      g_on_present_now = nullptr;
      g_present_now_calls = 0;
      g_last_present_now_sid = 0;
      g_present_now_rc = 1;
      g_destroyed_hwnds.clear();
      ZanInvarLoader::Get()->loaded = true;
      ZanInvarLoader::Get()->has_tick = true;
      ZanInvarLoader::Get()->has_present_now = false;
      ZanInvarLoader::Get()->has_present_now_ex = false;
      ZanInvarLoader::Get()->has_clear_visual = false;
      ZanInvarLoader::Get()->has_set_root_cloaked = true;
    };

    // 20a. Legacy fallback (!was_showing, no present_now/present_now_ex):
    //      SyncBounds -> root_cloak(1) -> ShowInactive -> tick -> root_cloak(0) -> StackAtTop -> Activate.
    reset_cloak_probe();
    g_trace_show_events = true;
    {
      views::Widget bw;
      ZanOverlayWidget ov_c;
      ZanOverlayNativeViewHost ch(base::RepeatingClosure([&]() {}));
      ov_c.browser_widget_ = &bw;
      ov_c.invar_host_ = &ch;
      ov_c.invar_surface_id_ = 7;
      ov_c.widget_->visible = false;
      bool visible_during_tick = false;
      bool cloaked_during_tick = false;
      HWND sid_key = reinterpret_cast<HWND>(static_cast<uintptr_t>(7));
      g_on_invar_tick = [&]() {
        visible_during_tick = ov_c.widget_->IsVisible();
        cloaked_during_tick = g_hwnd_cloaked[sid_key];
      };
      const bool ok = ov_c.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "ShowInactive", "tick",
          "root_cloak(0)", "StackAtTop", "Activate"};
      Check(ok && g_show_trace == expected && visible_during_tick &&
                cloaked_during_tick && !g_hwnd_cloaked[sid_key] &&
                g_dwm_flush_calls == 0,
            "fallback !was_showing runs SyncBounds->root_cloak(1)->ShowInactive->tick(visible,cloaked)->root_cloak(0)->StackAtTop->Activate");
    }

    // 20b. Reentrancy failure inside ShowInactive(): RAII uncloaks and skips tick().
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_s;
      ov_s.browser_widget_ = &bw;
      ov_s.invar_surface_id_ = 7;
      ov_s.widget_->visible = false;
      HWND sid_key = reinterpret_cast<HWND>(static_cast<uintptr_t>(7));
      ov_s.widget_->on_show = [&]() { ++ov_s.root_revision_; };
      const bool ok = ov_s.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "ShowInactive", "root_cloak(0)"};
      Check(!ok && g_show_trace == expected && g_invar_tick_calls == 0 &&
                !g_hwnd_cloaked[sid_key],
            "ShowInactive() reentrancy failure uncloaks via RAII and skips tick()");
    }

    // 20c. Reentrancy / owner destroy inside tick(): RAII uncloaks with 0 UAF under ASan.
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_t;
      ov_t.browser_widget_ = &bw;
      ov_t.invar_surface_id_ = 7;
      ov_t.widget_->visible = false;
      HWND sid_key = reinterpret_cast<HWND>(static_cast<uintptr_t>(7));
      g_on_invar_tick = [&]() {
        ov_t.widget_->visible = false;
        ++ov_t.root_revision_;
      };
      const bool ok = ov_t.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "ShowInactive", "tick", "root_cloak(0)"};
      Check(!ok && g_show_trace == expected && !g_hwnd_cloaked[sid_key] &&
                ov_t.widget_->stack_calls == 0 && ov_t.widget_->activate_calls == 0,
            "tick() reentrancy failure uncloaks via RAII and skips StackAtTop/Activate");
    }
    reset_cloak_probe();
    {
      views::Widget bw;
      auto owned_t = std::make_unique<ZanOverlayWidget>();
      owned_t->browser_widget_ = &bw;
      owned_t->invar_surface_id_ = 7;
      owned_t->widget_->visible = false;
      HWND sid_key = reinterpret_cast<HWND>(static_cast<uintptr_t>(7));
      g_on_invar_tick = [&]() { owned_t.reset(); };
      const bool ok = owned_t->RunShowLockAndPresent(&bw);
      Check(!ok && !owned_t && !g_hwnd_cloaked[sid_key] && g_dwm_cloak_calls == 2,
            "tick() destroying owner uncloaks via RAII with 0 UAF");
    }

    // 20d. set_root_cloaked returning 0 (fail-open / macOS) skips redundant uncloak;
    //      null tick() still uncloaks cleanly.
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_fo;
      ZanOverlayNativeViewHost foh(base::RepeatingClosure([&]() {}));
      ov_fo.browser_widget_ = &bw;
      ov_fo.invar_host_ = &foh;
      ov_fo.invar_surface_id_ = 7;
      ov_fo.widget_->visible = false;
      g_dwm_cloak_on_hr = E_FAIL;
      const bool ok = ov_fo.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "ShowInactive", "tick", "StackAtTop", "Activate"};
      Check(ok && g_show_trace == expected && g_dwm_cloak_calls == 1,
            "set_root_cloaked fail-open skips redundant uncloak and still activates");
    }
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_nt;
      ZanOverlayNativeViewHost nth(base::RepeatingClosure([&]() {}));
      ov_nt.browser_widget_ = &bw;
      ov_nt.invar_host_ = &nth;
      ov_nt.invar_surface_id_ = 7;
      ov_nt.widget_->visible = false;
      ZanInvarLoader::Get()->has_tick = false;
      const bool ok = ov_nt.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "ShowInactive",
          "root_cloak(0)", "StackAtTop", "Activate"};
      Check(ok && g_show_trace == expected,
            "Null tick() still uncloaks cleanly");
    }

    // 20e. was_showing == true && !duplicate_burst: 0 cloak calls, synchronous tick() runs;
    //      reentrancy in tick() aborts before StackAtTop/Activate.
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_vis;
      ZanOverlayNativeViewHost vh(base::RepeatingClosure([&]() {}));
      ov_vis.browser_widget_ = &bw;
      ov_vis.invar_host_ = &vh;
      ov_vis.widget_->visible = true;
      const bool ok = ov_vis.RunShowLockAndPresent(&bw, /*duplicate_burst=*/false);
      const std::vector<std::string> expected = {
          "SyncBounds", "Show", "tick", "StackAtTop", "Activate"};
      Check(ok && g_show_trace == expected && g_dwm_cloak_calls == 0,
            "was_showing && !duplicate_burst skips cloak and still runs synchronous tick()");
    }
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_vis_re;
      ov_vis_re.browser_widget_ = &bw;
      ov_vis_re.widget_->visible = true;
      g_on_invar_tick = [&]() { ++ov_vis_re.root_revision_; };
      const bool ok = ov_vis_re.RunShowLockAndPresent(&bw, /*duplicate_burst=*/false);
      Check(!ok && g_dwm_cloak_calls == 0 && ov_vis_re.widget_->stack_calls == 0 &&
                ov_vis_re.widget_->activate_calls == 0,
            "was_showing tick() reentrancy aborts cleanly before StackAtTop/Activate");
    }

    // 20f. was_showing == true && duplicate_burst == true: 0 cloak calls, 0 tick() calls.
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_dup;
      ZanOverlayNativeViewHost dh(base::RepeatingClosure([&]() {}));
      ov_dup.browser_widget_ = &bw;
      ov_dup.invar_host_ = &dh;
      ov_dup.widget_->visible = true;
      const bool ok = ov_dup.RunShowLockAndPresent(&bw, /*duplicate_burst=*/true);
      const std::vector<std::string> expected = {
          "SyncBounds", "Show", "StackAtTop", "Activate"};
      Check(ok && g_show_trace == expected && g_dwm_cloak_calls == 0 &&
                g_invar_tick_calls == 0,
            "was_showing && duplicate_burst skips both cloak and tick()");
    }

    // 20g. Legacy present_now() returning 1 runs before ShowInactive() and skips tick().
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_pn;
      ZanOverlayNativeViewHost pnh(base::RepeatingClosure([&]() {}));
      ov_pn.browser_widget_ = &bw;
      ov_pn.invar_host_ = &pnh;
      ov_pn.invar_surface_id_ = 7;
      ov_pn.widget_->visible = false;
      ZanInvarLoader::Get()->has_present_now = true;
      g_present_now_rc = 1;
      const bool ok = ov_pn.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "present_now", "ShowInactive",
          "root_cloak(0)", "StackAtTop", "Activate"};
      Check(ok && g_show_trace == expected && g_last_present_now_sid == 7 &&
                g_invar_tick_calls == 0,
            "legacy present_now()==1 runs before ShowInactive() and skips tick()");
    }

    // 20h. Legacy present_now() returning 0 retries after ShowInactive() and falls back to tick().
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_fb;
      ZanOverlayNativeViewHost fbh(base::RepeatingClosure([&]() {}));
      ov_fb.browser_widget_ = &bw;
      ov_fb.invar_host_ = &fbh;
      ov_fb.invar_surface_id_ = 7;
      ov_fb.widget_->visible = false;
      ZanInvarLoader::Get()->has_present_now = true;
      g_present_now_rc = 0;
      const bool ok = ov_fb.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "present_now", "ShowInactive",
          "present_now", "tick", "root_cloak(0)", "StackAtTop", "Activate"};
      Check(ok && g_show_trace == expected && g_last_present_now_sid == 7,
            "legacy present_now()==0 retries after ShowInactive() and falls back to tick()");
    }

    // 20i. Reentrancy failure inside present_now() uncloaks via RAII and skips ShowInactive/tick().
    reset_cloak_probe();
    {
      views::Widget bw;
      ZanOverlayWidget ov_re;
      ov_re.browser_widget_ = &bw;
      ov_re.invar_surface_id_ = 7;
      ov_re.widget_->visible = false;
      HWND sid_key = reinterpret_cast<HWND>(static_cast<uintptr_t>(7));
      ZanInvarLoader::Get()->has_present_now = true;
      g_on_present_now = [&](int32_t) -> int32_t {
        ++ov_re.root_revision_;
        return 0;
      };
      const bool ok = ov_re.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "root_cloak(1)", "present_now", "root_cloak(0)"};
      Check(!ok && g_show_trace == expected && !g_hwnd_cloaked[sid_key] &&
                g_invar_tick_calls == 0,
            "present_now() reentrancy failure uncloaks via RAII and skips ShowInactive/tick");
    }

    // 20j. Order #2 0-VBlank atomic reveal when visual_cleared_==true and both
    //      symbols are exported: skips root cloak, calls present_now_ex with
    //      SYNC_PARENT | NO_DWM_FLUSH BEFORE ShowInactive(), clears visual_cleared_.
    reset_cloak_probe();
    g_present_now_ex_calls = 0;
    g_last_present_now_ex_sid = 0;
    g_last_present_now_ex_flags = 0;
    g_present_now_ex_rc = 1;
    {
      views::Widget bw;
      views::NativeViewHost zvh;
      ZanOverlayWidget ov_zv;
      ov_zv.browser_widget_ = &bw;
      ov_zv.invar_host_ = &zvh;
      ov_zv.invar_surface_id_ = 9;
      ov_zv.widget_->visible = false;
      ov_zv.visual_cleared_ = true;
      ZanInvarLoader::Get()->has_present_now = true;
      ZanInvarLoader::Get()->has_present_now_ex = true;
      ZanInvarLoader::Get()->has_clear_visual = true;
      const bool ok = ov_zv.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected = {
          "SyncBounds", "present_now_ex", "ShowInactive", "StackAtTop",
          "Activate"};
      const uint32_t expected_zv_flags =
          ZAN_INVAR_PRESENT_SYNC_PARENT | ZAN_INVAR_PRESENT_NO_DWM_FLUSH;
      Check(ok && g_show_trace == expected && g_dwm_cloak_calls == 0 &&
                g_dwm_flush_calls == 0 && g_present_now_ex_calls == 1 &&
                g_last_present_now_ex_sid == 9 &&
                g_last_present_now_ex_flags == expected_zv_flags &&
                !ov_zv.visual_cleared_,
            "0-VBlank reveal skips cloak, calls present_now_ex(SYNC_PARENT|NO_DWM_FLUSH) before ShowInactive()");

      // 20k. Boundary safety: reopening without clear_visual (visual_cleared_==false)
      //      MUST NOT skip root cloak and MUST NOT pass NO_DWM_FLUSH!
      g_show_trace.clear();
      g_dwm_cloak_calls = 0;
      ov_zv.widget_->visible = false;
      const bool ok2 = ov_zv.RunShowLockAndPresent(&bw);
      const std::vector<std::string> expected2 = {
          "SyncBounds", "root_cloak(1)", "present_now_ex", "ShowInactive",
          "root_cloak(0)", "StackAtTop", "Activate"};
      Check(ok2 && g_show_trace == expected2 && g_present_now_ex_calls == 2 &&
                g_last_present_now_ex_flags == ZAN_INVAR_PRESENT_SYNC_PARENT,
            "uncleared visual keeps root_cloak and drops NO_DWM_FLUSH (SYNC_PARENT only)");

      // 20l. Closed-loop HideInternal() -> clear_visual() == 1 -> Show()
      //      uses 0-VBlank without cloak; HideInternal() -> clear_visual() == 0
      //      -> Show() engages root_cloak + present_now_ex(SYNC_PARENT).
      g_show_trace.clear();
      g_clear_visual_calls = 0;
      g_last_clear_visual_sid = 0;
      g_clear_visual_rc = 1;
      g_dwm_cloak_calls = 0;
      ov_zv.widget_->visible = true;
      Check(ov_zv.RunHideInternalWin(/*restore_member_focus=*/false) &&
                g_clear_visual_calls == 1 && g_last_clear_visual_sid == 9 &&
                ov_zv.visual_cleared_,
            "HideInternal calls clear_visual(9) and marks visual_cleared_ = true on rc=1");
      g_show_trace.clear();
      Check(ov_zv.RunShowLockAndPresent(&bw) && g_show_trace == expected &&
                g_dwm_cloak_calls == 0 && g_present_now_ex_calls == 3 &&
                g_last_present_now_ex_flags == expected_zv_flags &&
                !ov_zv.visual_cleared_,
            "closed-loop warm reopen after clear_visual()==1 skips cloak and calls present_now_ex(SYNC_PARENT|NO_DWM_FLUSH)");

      g_clear_visual_rc = 0;
      g_show_trace.clear();
      g_dwm_cloak_calls = 0;
      ov_zv.widget_->visible = true;
      Check(ov_zv.RunHideInternalWin(/*restore_member_focus=*/false) &&
                g_clear_visual_calls == 2 && !ov_zv.visual_cleared_,
            "HideInternal leaves visual_cleared_ = false when clear_visual() returns 0");
      g_show_trace.clear();
      Check(ov_zv.RunShowLockAndPresent(&bw) && g_show_trace == expected2 &&
                g_present_now_ex_calls == 4 &&
                g_last_present_now_ex_flags == ZAN_INVAR_PRESENT_SYNC_PARENT,
            "closed-loop warm reopen after clear_visual()==0 keeps root_cloak and SYNC_PARENT-only present_now_ex");
    }
    g_clear_visual_rc = 1;
    ZanInvarLoader::Get()->has_present_now_ex = false;
    ZanInvarLoader::Get()->has_clear_visual = false;

    g_trace_show_events = false;
    reset_cloak_probe();
  }

  std::printf("OVERLAY_FOCUS_SUBCLASS_PROBE_PASS checks=%d\n", g_checks);
  return 0;
}
"""
    )
    return probe_src


def make_overlay_omnibox_teardown_probe() -> str:
    src_text = OVERLAY_SRC
    start = src_text.index("void ZanOverlayWidget::OnWidgetDestroying")
    end = src_text.index("\n}", start) + 2
    probe_src = (
        r"""
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>
#define BUILDFLAG(x) 0
#define FROM_HERE 0
namespace omnibox {
namespace views { struct Widget {}; }
struct Sidebar {
  bool query_active = true;
  bool detached_before_stop = false;
  void StopOmniboxSession() { query_active = false; }
};
struct Timer { void Stop() {} };
struct Observation { void RemoveObservation(views::Widget*) {} };
static Sidebar* g_sidebar_for_order = nullptr;
inline void PrepareRemoteLayer(auto...) {}
inline void SyncRemoteLayer(auto...) {}
inline void ParkRemoteLayer(auto...) {}
inline void SetWindowGlassRegionPlatform(auto...) {}

struct ZanInvarLoader {
  static ZanInvarLoader* Get() { static ZanInvarLoader self; return &self; }
  bool is_loaded() { return true; }
  auto native_view() { return [](int) -> void* { return nullptr; }; }
  auto detach() {
    return [](int) {
      if (g_sidebar_for_order && g_sidebar_for_order->query_active) {
        g_sidebar_for_order->detached_before_stop = true;
      }
    };
  }
};
ZanInvarLoader* OverlayLoader() { return ZanInvarLoader::Get(); }
namespace base { struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() { static SequencedTaskRunner self; return &self; }
  void DeleteSoon(int, std::unique_ptr<views::Widget>) {}
}; }
void DetachInvarNativeViewPlatform(void*, void*) {}
struct ZanOverlayWidget {
  ZanInvarLoader* owner_ = nullptr;
  ZanInvarLoader* SurfaceLoader() const { return OverlayLoader(); }
  Sidebar sidebar;
  Sidebar* invar_sidebar_ = &sidebar;
  views::Widget* browser_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_ = std::make_unique<views::Widget>();
  Timer release_hidden_timer_;
  Timer remote_cloak_fallback_timer_;
  bool remote_frame_cloaked_ = false;
  bool remote_frame_stale_ = false;
  Observation widget_observations_;
  bool invar_attached_ = true;
  int invar_surface_id_ = 1;
  void* invar_host_ = this;
  struct ResetCounter {
    int resets = 0;
    void Reset() { ++resets; }
  };
  ResetCounter overlay_sync_state_;
  ResetCounter overlay_snapshot_gate_;
  struct ClearCounter { void clear() {} } last_omnibox_delta_json_;
  ClearCounter floating_boost_profile_id_;
  ClearCounter last_overlay_request_;
  std::unique_ptr<int> paint_as_active_lock_;
  void UnregisterHiddenWarm() {}
  void UninstallParentFocusSubclass() {}
  void DestroyWidget() { invar_sidebar_->StopOmniboxSession(); }
  void EndStage(bool = false, bool = false) {}
  void InvalidatePopupSurface() {}
  void OnWidgetDestroying(views::Widget*);
};
"""
        + src_text[start:end]
        + r"""
int Run() {
  ZanOverlayWidget overlay;
  g_sidebar_for_order = &overlay.sidebar;
  overlay.OnWidgetDestroying(overlay.widget_.get());
  if (overlay.sidebar.query_active || overlay.sidebar.detached_before_stop ||
      overlay.invar_surface_id_ != -1) {
    std::fprintf(stderr, "FAIL: active=%d detached_before_stop=%d surface=%d\n",
                 overlay.sidebar.query_active, overlay.sidebar.detached_before_stop,
                 overlay.invar_surface_id_);
    return 1;
  }
  std::printf("OVERLAY_OMNIBOX_TEARDOWN_PROBE_PASS\n");
  return 0;
}
}  // namespace omnibox
#undef BUILDFLAG
#undef FROM_HERE
"""
    )
    return probe_src


def make_toast_widget_abi_and_teardown_probe() -> str:
    toast_cc = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_toast_widget.cc").read_text(encoding="utf-8")
    vt_start = toast_cc.index("const ZanInvarHostVtable& GetToastInvarVtable(")
    vt_end = toast_cc.index("\n}", vt_start) + 2
    attach_start = toast_cc.index('constexpr char kKind[] = "toast";')
    attach_end = toast_cc.index("RegisterActiveToast();", attach_start)
    dest_start = toast_cc.index("void ZanToastWidget::OnWidgetDestroying")
    dest_end = toast_cc.index("\n}", dest_start) + 2
    bounds_start = toast_cc.index("void ZanToastWidget::OnWidgetBoundsChanged")
    bounds_end = toast_cc.index("\n}", bounds_start) + 2
    probe_src = (
        stubs.STD_INCLUDES + r"""#include <cstring>
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#define FROM_HERE 0
#define BUILDFLAG(x) 0
namespace toast {
namespace gfx { struct Rect { int w = 800; int h = 600; }; }
namespace views {
struct Widget {
  int remove_obs_calls = 0;
  int close_now_calls = 0;
  bool closed = false;
  bool visible = true;
  void RemoveObserver(void*) { ++remove_obs_calls; }
  bool IsClosed() const { return closed; }
  bool IsVisible() const { return visible; }
  void CloseNow() { ++close_now_calls; closed = true; }
};
}
struct Timer {
  int stop_calls = 0;
  void Stop() { ++stop_calls; }
};
static int g_attach_calls = 0;
static int g_reclaim_overlay_calls = 0;
static int g_hidden_overlays = 0;
static int g_active_slots = 0;
static constexpr int kMaxSlots = 31;
static int g_delete_soon_calls = 0;
static std::unique_ptr<views::Widget> g_deferred_deleted;
namespace ZanOverlayWidget {
static bool ReclaimOneHiddenOverlay() {
  ++g_reclaim_overlay_calls;
  if (g_hidden_overlays > 0) {
    --g_hidden_overlays;
    --g_active_slots;
    return true;
  }
  return false;
}
}
static int32_t FakeAttach(const char* kind, uint32_t kind_len, int32_t clear_bg,
                          const ZanInvarHostVtable* vtable, void* host_ctx) {
  ++g_attach_calls;
  if (!kind || kind_len != 5 || std::memcmp(kind, "toast", 5) != 0 ||
      clear_bg != 1 || !vtable || vtable->struct_size != sizeof(ZanInvarHostVtable) ||
      !host_ctx) {
    return -1;
  }
  if (g_active_slots >= kMaxSlots) {
    return -1;
  }
  ++g_active_slots;
  return 70 + g_active_slots;
}
struct FakeLoader {
  zan_invar_attach_fn attach() const { return &FakeAttach; }
};
namespace base {
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() {
    static SequencedTaskRunner r;
    return &r;
  }
  void DeleteSoon(int, std::unique_ptr<views::Widget> w) {
    ++g_delete_soon_calls;
    g_deferred_deleted = std::move(w);
  }
};
}
"""
        + toast_cc[vt_start:vt_end]
        + r"""
struct ZanToastWidget {
  views::Widget* anchor_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  void* invar_host_ = this;
  int32_t invar_surface_id_ = -1;
  bool widget_accept_events_ = false;
  int last_pad_dip_ = 8;
  std::string action_kind_;
  std::optional<int> action_tab_id_;
  struct FakeClosure { void Reset() {} } on_action_;
  uint64_t show_generation_ = 0;
  bool next_reposition_ok = true;
  Timer dismiss_timer_;
  int dismiss_calls = 0;
  int detach_calls = 0;
  static void OnInvokeJsonThunk(void*, uint64_t, const char*, uint32_t, const char*, uint32_t) {}
  void Dismiss() { ++dismiss_calls; if (invar_surface_id_ > 0) { DetachInvarSurface(); } }
  void DetachInvarSurface() { ++detach_calls; if (invar_surface_id_ > 0) { --g_active_slots; } invar_surface_id_ = -1; }
  bool Reposition() { return next_reposition_ok; }
  bool RunExtractedAttach(FakeLoader* loader) {
"""
        + toast_cc[attach_start:attach_end]
        + r"""
    return true;
  }
  void OnWidgetDestroying(views::Widget* widget);
  void OnWidgetBoundsChanged(views::Widget* widget, const gfx::Rect& new_bounds);
};
"""
        + toast_cc[dest_start:dest_end]
        + "\n"
        + toast_cc[bounds_start:bounds_end]
        + r"""
int Run() {
  FakeLoader loader;
  ZanToastWidget t;
  // 1. Real 5-arg zan_invar_attach_fn compile + runtime vtable check + reclaim hidden overlay at 31-slot cap
  g_active_slots = kMaxSlots;
  g_hidden_overlays = 1;
  t.RunExtractedAttach(&loader);
  const int32_t sid = t.invar_surface_id_;
  if (sid <= 0 || g_attach_calls != 2 || g_reclaim_overlay_calls != 1) {
    std::fprintf(stderr, "FAIL attach/reclaim sid=%d calls=%d reclaim=%d\n",
                 sid, g_attach_calls, g_reclaim_overlay_calls);
    return 1;
  }
  // 2. Empty anchor bounds during OnWidgetBoundsChanged dismisses active toast
  views::Widget anchor;
  t.anchor_widget_ = &anchor;
  t.widget_ = std::make_unique<views::Widget>();
  t.next_reposition_ok = false;
  t.OnWidgetBoundsChanged(&anchor, gfx::Rect{0, 0});
  if (t.dismiss_calls != 1 || t.invar_surface_id_ != -1) {
    std::fprintf(stderr, "FAIL empty bounds dismiss=%d sid=%d\n",
                 t.dismiss_calls, t.invar_surface_id_);
    return 1;
  }
  t.dismiss_calls = 0;
  t.detach_calls = 0;
  t.invar_surface_id_ = 77;
  ++g_active_slots;
  // 3. Self-widget OnWidgetDestroying defers destruction via DeleteSoon (no CloseNow/sync delete)
  views::Widget* raw_self = t.widget_.get();
  t.OnWidgetDestroying(raw_self);
  if (t.dismiss_calls != 0 || raw_self->close_now_calls != 0 ||
      g_delete_soon_calls != 1 || g_deferred_deleted.get() != raw_self ||
      t.widget_ != nullptr || t.anchor_widget_ != nullptr ||
      t.invar_surface_id_ != -1 || anchor.remove_obs_calls != 1 ||
      raw_self->remove_obs_calls != 1 || t.detach_calls != 1) {
    std::fprintf(stderr, "FAIL self destroying\n");
    return 1;
  }
  g_deferred_deleted.reset();
  // 4. Anchor-widget OnWidgetDestroying calls Dismiss()
  t.anchor_widget_ = &anchor;
  t.OnWidgetDestroying(&anchor);
  if (t.dismiss_calls != 1) {
    std::fprintf(stderr, "FAIL anchor destroying\n");
    return 1;
  }
  std::printf("TOAST_WIDGET_ABI_AND_TEARDOWN_PROBE_PASS\n");
  return 0;
}
}  // namespace toast
#undef FROM_HERE
#undef BUILDFLAG
"""
    )
    return probe_src


def make_copy_url_shortcut_routing_probe() -> str:
    shell_cc = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc").read_text(encoding="utf-8")
    copy_fn_start = shell_cc.index("void ZanShellView::CopyCurrentUrl(")
    copy_fn_end = shell_cc.index("bool ZanShellView::ShowCommandOverlay(", copy_fn_start)
    copy_fn_body = (
        shell_cc[copy_fn_start:copy_fn_end]
        .replace("void ZanShellView::CopyCurrentUrl(", "void CopyCurrentUrl(")
        .replace("void ZanShellView::OnCopyCurrentUrlVerified(", "void OnCopyCurrentUrlVerified(")
        .replace("&ZanShellView::OnCopyCurrentUrlVerified", "&FakeShellView::OnCopyCurrentUrlVerified")
    )
    start = shell_cc.index('  if (action == "copy_url") {')
    end = shell_cc.index('  if (!overlay_) {', start)
    copy_block = shell_cc[start:end]
    probe_src = (
        stubs.STD_INCLUDES + r"""#include "chrome/browser/ui/zan/zan_toast_policy.h"

#define BUILDFLAG(x) x
#ifndef IS_ANDROID
#define IS_ANDROID 0
#endif
#ifndef IS_CHROMEOS
#define IS_CHROMEOS 0
#endif
namespace shortcut {
constexpr int IDC_COPY_URL = 35001;
namespace prefs {
constexpr const char* kDesktopSharingHubEnabled = "sharing_hub.desktop_sharing_hub_enabled";
}
struct PrefService {
  bool sharing_enabled = true;
  bool GetBoolean(const char* name) const {
    assert(std::string(name) == prefs::kDesktopSharingHubEnabled);
    return sharing_enabled;
  }
};
struct Profile {
  PrefService prefs;
  bool has_prefs = true;
  PrefService* GetPrefs() { return has_prefs ? &prefs : nullptr; }
};
struct GURL {
  std::string s;
  bool is_valid() const { return !s.empty(); }
  bool IsAboutBlank() const { return zan::IsAboutBlankSpec(s); }
  const std::string& spec() const { return s; }
};
""" + stubs.COPY_URL_CONTENTS + r"""
inline std::optional<std::string> DrmTabVisibleUrl(content::WebContents*) {
  return std::nullopt;
}

struct TabStripModel {
  content::WebContents* wc = nullptr;
  content::WebContents* GetActiveWebContents() const { return wc; }
};
struct BrowserWindowInterface {
  bool copy_url_command_enabled = true;
  bool has_profile = true;
  Profile profile;
  TabStripModel model;
  TabStripModel* GetTabStripModel() { return &model; }
  Profile* GetProfile() { return has_profile ? &profile : nullptr; }
};
namespace chrome {
[[maybe_unused]] static bool IsCommandEnabled(BrowserWindowInterface* b, int cmd) {
  return b && cmd == IDC_COPY_URL && b->copy_url_command_enabled;
}
}
""" + stubs.COPY_URL_CALLBACKS + r"""
namespace base {
static OnceCallback<void(bool)> NullCallback() { return OnceCallback<void(bool)>(); }
}

static std::string g_clipboard;
// kAcquireFail: OpenClipboard fails (sequence unchanged); kEmptyOnly: EmptyClipboard succeeds but
// SetClipboardData fails (sequence +1, clipboard left empty).
enum class ClipboardMode { kOk, kAcquireFail, kEmptyOnly };
static ClipboardMode g_clipboard_mode = ClipboardMode::kOk;
static std::u16string ReadClipboardText() {
  return std::u16string(g_clipboard.begin(), g_clipboard.end());
}
""" + stubs.CLIPBOARD + r"""
namespace ui {
struct ScopedClipboardWriter {
  explicit ScopedClipboardWriter(ClipboardBuffer) {}
  void WriteText(const std::u16string& s) {
    if (g_clipboard_mode == ClipboardMode::kAcquireFail) return;
    if (g_clipboard_mode == ClipboardMode::kEmptyOnly) {
      g_clipboard.clear();
      ++g_clipboard_seq;
      return;
    }
    g_clipboard.assign(s.begin(), s.end());
    ++g_clipboard_writes;
    ++g_clipboard_seq;
  }
};
}
struct ZanWindowGroup {
  BrowserWindowInterface* member = nullptr;
  BrowserWindowInterface* active_member() const { return member; }
};
struct ZanWindowGroupManager {
  ZanWindowGroup* group = nullptr;
  static ZanWindowGroupManager* GetInstance() {
    static ZanWindowGroupManager mgr;
    return &mgr;
  }
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface*) { return group; }
};
using zan::ShouldCopyTabUrl;
inline bool IsEmptyPlaceholderTab(const content::WebContents*) { return false; }
struct FakeShellView {
  BrowserWindowInterface* browser_ = nullptr;
  std::string last_toast;
  int toast_calls = 0;
  base::WeakPtrFactory<FakeShellView> weak_factory_{this};
  void ShowToast(const std::string& msg) { last_toast = msg; ++toast_calls; }
"""
        + copy_fn_body
        + r"""
  bool HandleCopyUrl(const std::string& action) {
"""
        + copy_block
        + r"""
    return false;
  }
};
int Run() {
  BrowserWindowInterface host, member;
  content::WebContents host_wc{{"https://host.example/a#top"}, {"https://host.example/a#top"}};
  content::WebContents member_wc{{"https://member.example/b?k=1#frag"}, {"https://member.example/b?k=1#frag"}};
  host.model.wc = &host_wc;
  member.model.wc = &member_wc;
  ZanWindowGroup grp;
  ZanWindowGroupManager::GetInstance()->group = &grp;
  FakeShellView sv;
  sv.browser_ = &host;

#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
  // 1. Host disabled, active Route D Member enabled (even with stale command_updater_=false
  //    from window-open time) -> copies Member URL preserving fragment!
  host.profile.prefs.sharing_enabled = false;
  host.copy_url_command_enabled = true;
  member.profile.prefs.sharing_enabled = true;
  member.copy_url_command_enabled = false;
  grp.member = &member;
  g_clipboard.clear(); g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "https://member.example/b?k=1#frag" && g_clipboard_writes == 1);
  assert(sv.toast_calls == 1 && sv.last_toast == "Copied current URL!");

  // 2. Runtime policy tightening (true -> false) on already-open Member while
  //    command_updater_ stays stale true -> blocked immediately, consume=true!
  member.copy_url_command_enabled = true;
  member.profile.prefs.sharing_enabled = false;
  g_clipboard = "keep-tight"; g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "keep-tight" && g_clipboard_writes == 0 && sv.toast_calls == 0);

  // 3. Runtime policy loosening (false -> true) on already-open Host while
  //    command_updater_ stays stale false -> copies immediately!
  grp.member = nullptr;
  host.copy_url_command_enabled = false;
  host.profile.prefs.sharing_enabled = false;
  g_clipboard = "keep-initial-off"; g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "keep-initial-off" && g_clipboard_writes == 0 && sv.toast_calls == 0);
  host.profile.prefs.sharing_enabled = true;
  g_clipboard.clear(); g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "https://host.example/a#top" && g_clipboard_writes == 1 && sv.toast_calls == 1);

  // 4. Null profile or null prefs fails closed (0 writes, 0 toasts, consume=true).
  host.has_profile = false;
  g_clipboard = "keep-null"; g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "keep-null" && g_clipboard_writes == 0 && sv.toast_calls == 0);
  host.has_profile = true;
  host.profile.has_prefs = false;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "keep-null" && g_clipboard_writes == 0 && sv.toast_calls == 0);
  host.profile.has_prefs = true;
#else
  // Non-desktop branch delegates to chrome::IsCommandEnabled on active browser.
  grp.member = &member;
  host.copy_url_command_enabled = false;
  member.copy_url_command_enabled = true;
  g_clipboard.clear(); g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "https://member.example/b?k=1#frag" && g_clipboard_writes == 1);
  member.copy_url_command_enabled = false;
  g_clipboard = "keep-cros"; g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "keep-cros" && g_clipboard_writes == 0 && sv.toast_calls == 0);
  grp.member = nullptr;
  host.copy_url_command_enabled = true;
#endif

  // 5. Blank / about:blank variants & internal NTP URLs (normal + incognito
  //    query/fragment suffixes) -> 0 writes, 0 toasts, consume=true.
  for (const char* blank : {"about:blank", "about:blank/", "about:blank#section",
                            "about:blank?q=1", "about:blank/?q=1#sec",
                            "about:blank/#top", "chrome://newtab/",
                            "chrome://newtab", "chrome://newtab/#section",
                            "chrome://newtab/?q=1", "chrome://new-tab-page/",
                            "chrome://new-tab-page/#section",
                            "chrome://new-tab-page/?q=1",
                            "chrome://new-tab-page-third-party/",
                            "chrome-native://newtab/"}) {
    host_wc.visible = {blank};
    host_wc.committed = {blank};
    g_clipboard = "keep-me"; g_clipboard_writes = 0; sv.toast_calls = 0;
    assert(sv.HandleCopyUrl("copy_url") == true);
    assert(g_clipboard == "keep-me" && g_clipboard_writes == 0 && sv.toast_calls == 0);
  }
  // Non-blank URLs (including fragments, queries, non-NTP chrome:// pages, and
  // "about:blank" / "newtab" in paths or hosts) MUST still copy verbatim!
  for (const char* valid : {"https://example.com/page#section",
                            "https://example.com/?q=1#section",
                            "https://example.com/about:blank#section",
                            "https://newtab.example/home",
                            "chrome://settings/appearance",
                            "chrome://newtab-footer/"}) {
    host_wc.visible = {valid};
    host_wc.committed = {valid};
    g_clipboard.clear(); g_clipboard_writes = 0; sv.toast_calls = 0;
    assert(sv.HandleCopyUrl("copy_url") == true);
    assert(g_clipboard == valid && g_clipboard_writes == 1 && sv.toast_calls == 1);
  }

  // 6. Pending navigation visible URL falls back cleanly when committed is valid.
  host_wc.visible = {""};
  host_wc.committed = {"https://fallback.example/c#frag"};
  g_clipboard.clear(); g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(sv.HandleCopyUrl("copy_url") == true);
  assert(g_clipboard == "https://fallback.example/c#frag" && g_clipboard_writes == 1 && sv.toast_calls == 1);

  // 7. The copy reports its result: a verified write is true; a failed clipboard
  //    acquire (sequence unchanged, prior text kept) or an EmptyClipboard-only
  //    write (sequence +1, clipboard emptied) is false with 0 writes and 0 toasts.
  auto copy = [&sv] {
    int calls = 0;
    bool result = false;
    sv.CopyCurrentUrl(base::OnceCallback<void(bool)>([&](bool ok) { ++calls; result = ok; }));
    assert(calls == 1);
    return result;
  };
  host_wc.visible = host_wc.committed = {"https://host.example/next"};
  g_clipboard.clear(); g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(copy() && g_clipboard == "https://host.example/next" && sv.toast_calls == 1);
  g_clipboard_mode = ClipboardMode::kAcquireFail;
  g_clipboard = "keep-acquire"; g_clipboard_writes = 0; sv.toast_calls = 0;
  assert(!copy() && g_clipboard == "keep-acquire" && g_clipboard_writes == 0 && sv.toast_calls == 0);
  g_clipboard_mode = ClipboardMode::kEmptyOnly;
  const int seq_before = g_clipboard_seq;
  assert(!copy() && g_clipboard.empty() && g_clipboard_seq - seq_before == 1);
  assert(g_clipboard_writes == 0 && sv.toast_calls == 0);
  g_clipboard_mode = ClipboardMode::kOk;
  host_wc.visible = host_wc.committed = {"about:blank"};
  assert(!copy() && sv.toast_calls == 0);

  ZanWindowGroupManager::GetInstance()->group = nullptr;
  std::printf("COPY_URL_SHORTCUT_ROUTING_PROBE_PASS (IS_CHROMEOS=%d)\n", IS_CHROMEOS);
  return 0;
}
}  // namespace shortcut
#undef BUILDFLAG
#undef IS_ANDROID
"""
    )
    return probe_src


def main() -> int:
    cxx = cxx_compiler()
    shortcut = make_copy_url_shortcut_routing_probe()
    compile_and_run(
        with_probes(make_overlay_focus_subclass_probe(), shortcut=shortcut),
        "overlay_focus_subclass_probe", defines=["IS_CHROMEOS=1"], cxx=cxx,
    )
    if platform.system() == "Darwin":
        run_mac_menu_front_sidebar_probe(cxx)
    compile_and_run(
        with_probes(HARNESS_CODE, omnibox=make_overlay_omnibox_teardown_probe(),
                    toast=make_toast_widget_abi_and_teardown_probe(), shortcut=shortcut),
        "multiprofile_ux_test", defines=["IS_CHROMEOS=0"], cxx=cxx,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
