#ifndef CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_WEB_CONTENTS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_WEB_CONTENTS_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace zan {

// Pure C++20 policy for standalone WebContents hosts (Little Zan and Peek).
// Zero Chromium header dependencies so offline ASan/UBSan tests exercise the
// exact production decisions on Linux, macOS, and Windows (avoiding std::min
// and std::max for Windows headers compiled without NOMINMAX).

inline constexpr size_t kStandaloneMaxExternalSchemeLength = 128;

namespace internal {

constexpr bool IsAsciiAlpha(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

constexpr bool IsAsciiDigit(char c) noexcept {
  return c >= '0' && c <= '9';
}

constexpr char ToLowerAscii(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

constexpr bool EqualsIgnoreCaseAscii(std::string_view a,
                                     std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) {
      return false;
    }
  }
  return true;
}

constexpr int ClampInt(int value, int low, int high) noexcept {
  if (value < low) {
    return low;
  }
  if (value > high) {
    return high;
  }
  return value;
}

}  // namespace internal

// RFC 3986 section 3.1: scheme = ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ).
constexpr bool IsValidExternalSchemeSyntax(std::string_view scheme) noexcept {
  if (scheme.empty() || scheme.size() > kStandaloneMaxExternalSchemeLength) {
    return false;
  }
  if (!internal::IsAsciiAlpha(scheme[0])) {
    return false;
  }
  for (size_t i = 1; i < scheme.size(); ++i) {
    const char c = scheme[i];
    if (!internal::IsAsciiAlpha(c) && !internal::IsAsciiDigit(c) &&
        c != '+' && c != '-' && c != '.') {
      return false;
    }
  }
  return true;
}

// Allows custom external protocol schemes (e.g. monoid, mailto, slack, tel,
// zoommtg) to be forwarded to Chromium's ExternalProtocolHandler while keeping
// internal, web-navigable, and dangerous schemes out of the external launch
// path.
constexpr bool IsAllowedStandaloneExternalScheme(
    std::string_view scheme) noexcept {
  if (!IsValidExternalSchemeSyntax(scheme)) {
    return false;
  }
  constexpr std::string_view kDisallowedSchemes[] = {
      "http",
      "https",
      "javascript",
      "data",
      "blob",
      "file",
      "filesystem",
      "about",
      "chrome",
      "chrome-extension",
      "chrome-untrusted",
      "chrome-search",
      "devtools",
      "view-source",
      "ftp",
      "ws",
      "wss",
  };
  for (std::string_view disallowed : kDisallowedSchemes) {
    if (internal::EqualsIgnoreCaseAscii(scheme, disallowed)) {
      return false;
    }
  }
  return true;
}

constexpr bool ShouldLaunchStandaloneExternalProtocol(
    std::string_view scheme,
    bool user_gesture) noexcept {
  return user_gesture && IsAllowedStandaloneExternalScheme(scheme);
}

// Modal dialog positioning and sizing policy for standalone WebContents hosts.
inline constexpr int kStandaloneModalHorizontalMarginDip = 16;
inline constexpr int kStandaloneModalBottomMarginDip = 16;

struct StandaloneModalRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  constexpr bool operator==(const StandaloneModalRect&) const = default;
};

struct StandaloneModalSize {
  int width = 0;
  int height = 0;
  constexpr bool operator==(const StandaloneModalSize&) const = default;
};

struct StandaloneModalPoint {
  int x = 0;
  int y = 0;
  constexpr bool operator==(const StandaloneModalPoint&) const = default;
};

// Computes the maximum web-modal dialog size constrained to `content_bounds`
// with symmetric horizontal margins and a bottom margin.
constexpr StandaloneModalSize ComputeStandaloneModalMaxSize(
    const StandaloneModalRect& content_bounds) noexcept {
  const int avail_w = content_bounds.width > 0 ? content_bounds.width : 0;
  const int avail_h = content_bounds.height > 0 ? content_bounds.height : 0;
  const int max_w = avail_w > 2 * kStandaloneModalHorizontalMarginDip
                        ? avail_w - 2 * kStandaloneModalHorizontalMarginDip
                        : avail_w;
  const int max_h = avail_h > kStandaloneModalBottomMarginDip
                        ? avail_h - kStandaloneModalBottomMarginDip
                        : avail_h;
  return {max_w, max_h};
}

// Positions a web-modal dialog horizontally centered over `content_bounds` and
// aligned to its top edge, clamped within `host_bounds`.
constexpr StandaloneModalPoint ComputeStandaloneModalPosition(
    const StandaloneModalRect& host_bounds,
    const StandaloneModalRect& content_bounds,
    const StandaloneModalSize& dialog_size) noexcept {
  const int host_w = host_bounds.width > 0 ? host_bounds.width : 0;
  const int host_h = host_bounds.height > 0 ? host_bounds.height : 0;
  const int dlg_w = dialog_size.width > 0 ? dialog_size.width : 0;
  const int dlg_h = dialog_size.height > 0 ? dialog_size.height : 0;

  const int centered_x = content_bounds.x + (content_bounds.width - dlg_w) / 2;
  const int max_x = host_bounds.x + (host_w > dlg_w ? host_w - dlg_w : 0);
  const int x = internal::ClampInt(centered_x, host_bounds.x, max_x);

  const int max_y = host_bounds.y + (host_h > dlg_h ? host_h - dlg_h : 0);
  const int y = internal::ClampInt(content_bounds.y, host_bounds.y, max_y);

  return {x, y};
}

// Decides whether a standalone host should remove its self-created
// PermissionRequestManager UserData on detach so TabFeatures::Init can recreate
// it bound to the promoted tab's TabInterface (needed for Split View
// activation updates). Only allowed on a real Promote handoff when the
// WebContents is alive and the manager has neither an active nor queued
// permission request (matching ~PermissionRequestManager's DCHECKs).
constexpr bool ShouldResetStandalonePermissionRequestManagerOnDetach(
    bool created_by_host,
    bool for_promote,
    bool web_contents_being_destroyed,
    bool request_in_progress,
    bool has_pending_requests) noexcept {
  return created_by_host && for_promote && !web_contents_being_destroyed &&
         !request_in_progress && !has_pending_requests;
}

// Preserves PermissionRequestManager ownership across re-attach on the same
// WebContents (e.g. Peek reusing its live WebContents for a second link), while
// never claiming ownership of a manager that already existed on a different or
// freshly attached WebContents.
constexpr bool ResolveStandalonePermissionManagerOwnershipOnAttach(
    bool same_web_contents,
    bool previously_owned_by_host,
    bool manager_already_exists) noexcept {
  if (same_web_contents && previously_owned_by_host) {
    return true;
  }
  return !manager_already_exists;
}

// Whether a standalone host should observe a DownloadItem created on its
// Profile's DownloadManager. Only tracks non-transient, non-SavePackage
// downloads belonging to this host's attached WebContents while auto-close is
// armed by an active primary main-frame download navigation.
constexpr bool ShouldObserveStandaloneDownloadItem(
    bool download_auto_close_armed,
    bool web_contents_matches,
    bool is_transient,
    bool is_save_package_download) noexcept {
  return download_auto_close_armed && web_contents_matches && !is_transient &&
         !is_save_package_download;
}

// Whether a newly started navigation invalidates any pending direct-download
// auto-close observations or queued close tasks. Only a new primary main-frame
// cross-document navigation invalidates pending auto-close (HTTP redirects
// stay within the same NavigationHandle via DidRedirectNavigation, and
// subframe/same-document navigations do not replace the top-level document).
constexpr bool ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation(
    bool is_in_primary_main_frame,
    bool is_same_document) noexcept {
  return is_in_primary_main_frame && !is_same_document;
}

// Whether finishing a navigation arms direct-download auto-close for the
// subsequent cross-thread OnDownloadCreated callback. Only the currently active
// primary main-frame cross-document navigation finishing as a download without
// committing a document may arm auto-close; late finishes from superseded
// navigations or non-download navigations must not arm it.
constexpr bool ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
    bool is_in_primary_main_frame,
    bool is_same_document,
    bool navigation_id_matches,
    bool is_download,
    bool has_committed) noexcept {
  return is_in_primary_main_frame && !is_same_document &&
         navigation_id_matches && is_download && !has_committed;
}

struct StandaloneDownloadAutoCloseState {
  bool download_auto_close_armed = false;
  bool web_contents_matches = false;
  bool detaching = false;
  bool close_scheduled = false;
  bool is_initial_navigation = false;
  bool is_save_package_download = false;
  bool is_transient = false;
  bool is_modal_dialog_active = false;
  bool target_path_determined = false;
  bool is_cancelled = false;
  bool is_blocked_with_notification = false;
  uint64_t expected_navigation_generation = 0;
  uint64_t current_navigation_generation = 0;
};

// Mirrors Chromium's DownloadUIController::OnDownloadUpdated auto-close rule
// for standalone WebContents hosts (Little Zan and Peek) that live outside
// any Browser/TabStripModel: once a direct-download navigation reaches its
// decision point (target path determined, cancelled, or non-silently blocked)
// while auto-close is armed for the current primary main-frame navigation,
// the window is still on its initial blank navigation, belongs to the current
// primary main-frame navigation generation, and has no active web-modal dialog,
// schedule an async close so the empty window does not stay stranded on screen.
constexpr bool ShouldAutoCloseStandaloneOnDownload(
    const StandaloneDownloadAutoCloseState& state) noexcept {
  if (!state.download_auto_close_armed || !state.web_contents_matches ||
      state.detaching || state.close_scheduled ||
      !state.is_initial_navigation || state.is_save_package_download ||
      state.is_transient || state.is_modal_dialog_active ||
      state.expected_navigation_generation !=
          state.current_navigation_generation) {
    return false;
  }
  return state.target_path_determined || state.is_cancelled ||
         state.is_blocked_with_notification;
}

enum class StandaloneExtensionWindowState {
  kNormal,
  kMinimized,
  kMaximized,
  kFullscreen,
};

// Matches BrowserExtensionWindowController window-state precedence
// (minimized > fullscreen > maximized > normal).
constexpr StandaloneExtensionWindowState ResolveStandaloneExtensionWindowState(
    bool widget_alive,
    bool is_minimized,
    bool is_fullscreen,
    bool is_maximized) noexcept {
  if (!widget_alive) {
    return StandaloneExtensionWindowState::kNormal;
  }
  if (is_minimized) {
    return StandaloneExtensionWindowState::kMinimized;
  }
  if (is_fullscreen) {
    return StandaloneExtensionWindowState::kFullscreen;
  }
  if (is_maximized) {
    return StandaloneExtensionWindowState::kMaximized;
  }
  return StandaloneExtensionWindowState::kNormal;
}

constexpr bool ShouldAssignStandaloneExtensionWindowIdOnAttach(
    bool has_session_tab_helper,
    bool existing_window_id_valid) noexcept {
  return has_session_tab_helper && !existing_window_id_valid;
}

constexpr bool ShouldResetStandaloneExtensionWindowIdOnDetach(
    bool owned_window_id_valid,
    bool current_window_id_matches_owned,
    bool web_contents_being_destroyed) noexcept {
  return owned_window_id_valid && current_window_id_matches_owned &&
         !web_contents_being_destroyed;
}

// Fire chrome.tabs.onRemoved once when a standalone WebContents closes without
// promotion or same-WebContents re-attach, so extensions release per-tab state
// without emitting a spurious removal when TabStripModel adopts the tab.
constexpr bool ShouldDispatchStandaloneTabRemovedOnDetach(
    bool owned_window_id_valid,
    bool has_valid_tab_id,
    bool for_promote,
    bool for_reattach_same_web_contents) noexcept {
  return owned_window_id_valid && has_valid_tab_id && !for_promote &&
         !for_reattach_same_web_contents;
}

struct StandaloneTabsQueryFocus {
  bool current_is_dispatcher_standalone = false;
  bool current_is_last_focused_standalone = false;
  bool last_focused_is_standalone = false;
  constexpr bool operator==(const StandaloneTabsQueryFocus&) const = default;
};

// Arbitrates currentWindow / lastFocusedWindow between an explicit extension
// dispatcher window, a live or retained-last-focused standalone surface (Little
// Zan / Peek), and the underlying Browser fallback. Consumed directly by
// chrome/browser/extensions/api/tabs/tabs_api.cc.
constexpr StandaloneTabsQueryFocus ResolveStandaloneTabsQueryFocus(
    bool has_dispatcher_window,
    bool dispatcher_is_eligible_standalone,
    bool has_active_browser,
    bool has_active_standalone,
    bool has_retained_last_focused_standalone) noexcept {
  const bool standalone_is_last_focused =
      has_active_standalone ||
      (!has_active_browser && has_retained_last_focused_standalone);
  return {
      .current_is_dispatcher_standalone =
          has_dispatcher_window && dispatcher_is_eligible_standalone,
      .current_is_last_focused_standalone =
          !has_dispatcher_window && standalone_is_last_focused,
      .last_focused_is_standalone = standalone_is_last_focused,
  };
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_WEB_CONTENTS_POLICY_H_
