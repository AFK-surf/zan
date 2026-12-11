#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_TAB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_TAB_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace zan {

// Pure C++20 policy decisions for keeping normal Zan windows open with an
// on-demand invisible placeholder tab when the user/page/extension closes the
// last real tab (`TabStripModel::CloseTabs`), leaving `Browser::TabStripEmpty`
// and the window-close chain untouched.
// Zero Chromium header dependencies so offline ASan/UBSan tests compile and
// exercise the exact production logic.

struct EmptyLastTabCloseInput {
  bool shell_enabled = false;
  bool is_normal_type = false;
  bool closing_all_tabs_for_window_close = false;  // TabStripModel::closing_all_
  bool attempting_to_close_browser = false;        // UnloadController::is_attempting_to_close_browser()
  bool closing_whole_strip = false;                // filtered_items.size() == count()
  bool has_non_placeholder_target = false;         // at least 1 real tab in filtered_items
};

// Returns true when `TabStripModel::CloseTabs` / `ExecuteCloseTabs` should
// pre-insert an invisible empty placeholder tab BEFORE detaching the last real
// tab(s), preventing `TabStripEmpty()` from closing the window.
constexpr bool ShouldInsertPlaceholderBeforeClose(
    const EmptyLastTabCloseInput& in) noexcept {
  return in.shell_enabled && in.is_normal_type &&
         !in.closing_all_tabs_for_window_close &&
         !in.attempting_to_close_browser && in.closing_whole_strip &&
         in.has_non_placeholder_target;
}

// Returns true when a pre-inserted placeholder must be cleaned up with
// `CLOSE_NONE` after close finishes (e.g. `beforeunload` cancelled on the sole
// tab or on ≥1 tab of a multi-tab close-all, or a synchronous observer opened
// a real tab during insertion).
constexpr bool ShouldCleanupPlaceholderAfterClose(
    bool inserted_placeholder,
    int remaining_real_tabs) noexcept {
  return inserted_placeholder && remaining_real_tabs > 0;
}

enum class EmptyTabCommandAction {
  kPassThrough,
  kCloseWindow,
  kSuppress,
};

// Decides how a browser shortcut / command behaves when the active tab is the
// invisible empty-window placeholder.
// Matches Zen (`browser-commands-js.patch:39-45`, `prefs/zen/zen.yaml:20-21`):
// - `close_tab` (Ctrl/Cmd+W) while empty closes the window when
//   `close_window_with_empty` is true (default), otherwise no-ops.
// - Page/tab-specific actions (`reload`, `stop`, `back`, `forward`,
//   `duplicate_tab`, `pin_tab`, `copy_url`, `find`, `mute_site`, `split_tab`)
//   are suppressed (no-op).
// - Window/creation actions (`new_tab`, `focus_location`, `command_palette`,
//   `search_tabs`, `toggle_sidebar`, `open_settings`, `restore_tab`,
//   `close_window`, `exit`) pass through normally.
constexpr EmptyTabCommandAction DecideCommandOnEmptyPlaceholder(
    std::string_view action,
    bool active_is_placeholder,
    bool close_window_with_empty = true) noexcept {
  if (!active_is_placeholder) {
    return EmptyTabCommandAction::kPassThrough;
  }
  if (action == "close_tab" || action == "closeTab") {
    return close_window_with_empty ? EmptyTabCommandAction::kCloseWindow
                                   : EmptyTabCommandAction::kSuppress;
  }
  if (action == "reload" || action == "stop" || action == "back" ||
      action == "forward" || action == "duplicate_tab" || action == "pin_tab" ||
      action == "copy_url" || action == "find" || action == "mute_site" ||
      action == "split_tab") {
    return EmptyTabCommandAction::kSuppress;
  }
  return EmptyTabCommandAction::kPassThrough;
}

// Returns true when inserting a real (non-placeholder) tab into a tab strip
// that currently holds an invisible placeholder should prune the placeholder
// with `CLOSE_NONE` (never entering TabRestoreService / Recently Closed).
constexpr bool ShouldPrunePlaceholderOnInsert(
    bool inserted_is_placeholder,
    bool has_existing_placeholder) noexcept {
  return !inserted_is_placeholder && has_existing_placeholder;
}

// Single-source-of-truth visibility decision for a ContentsWebView inside
// `MultiContentsView::SyncZanInsetFrameVisuals`:
// - While `host_hidden_by_route_d` is true (a Route D member Profile is active
//   over this Host), NEVER un-hide the Host ContentsWebView even if the Host
//   receives a background real tab or in-place navigation.
// - Otherwise, hide when the WebContents is the invisible empty placeholder,
//   and show when a real WebContents is attached and currently hidden.
enum class EmptyContentsVisibilityOp {
  kNoChange,
  kHide,
  kShow,
};

constexpr EmptyContentsVisibilityOp DecideEmptyContentsVisibilityOp(
    bool shell_enabled,
    bool is_normal_type,
    bool has_web_contents,
    bool active_is_placeholder,
    bool currently_visible,
    bool host_hidden_by_route_d) noexcept {
  if (host_hidden_by_route_d) {
    return (has_web_contents && currently_visible)
               ? EmptyContentsVisibilityOp::kHide
               : EmptyContentsVisibilityOp::kNoChange;
  }
  const bool want_hidden =
      shell_enabled && is_normal_type && active_is_placeholder;
  if (want_hidden) {
    return currently_visible ? EmptyContentsVisibilityOp::kHide
                             : EmptyContentsVisibilityOp::kNoChange;
  }
  if (!currently_visible && has_web_contents) {
    return EmptyContentsVisibilityOp::kShow;
  }
  return EmptyContentsVisibilityOp::kNoChange;
}

// Single-source-of-truth decision for `ZanWindowGroup::SetHostContentVisible(true)`:
// when switching back from a Route D member to the Host, skip `SetVisible(true)`
// on any unbound empty slot (`wc == nullptr`) or empty placeholder WebView.
constexpr bool ShouldShowHostWebViewOnRouteDRestore(
    bool has_web_contents,
    bool web_view_is_placeholder) noexcept {
  return has_web_contents && !web_view_is_placeholder;
}

// Returns true when `url` is an empty or default Chromium New Tab Page URL
// that Zan replaces with its invisible empty-window placeholder on startup /
// new-window creation (never matching real web URLs or other chrome:// pages).
constexpr bool IsDefaultNewTabUrl(std::string_view url) noexcept {
  return url.empty() || url == "chrome://newtab" || url == "chrome://newtab/" ||
         url == "chrome://new-tab-page" || url == "chrome://new-tab-page/";
}

struct StartupEmptyPlaceholderInput {
  bool shell_enabled = false;
  bool is_normal_type = false;
  bool is_headless = false;
  bool is_active_tab_overwrite = false;
  bool tab_strip_empty = false;
  size_t tab_count = 0;
  bool first_tab_pinned = false;
  std::string_view first_tab_url;
};

// Returns true when `StartupBrowserCreatorImpl::OpenTabsInBrowser` should skip
// a synthetic unpinned default NTP tab in a normal non-headless Zan window
// (both solo `[NTP]` startup and `[NTP, pinned_1, ...]` startup when the user
// has pinned tabs). When all tabs are skipped, the empty-strip fallback seeds
// the invisible empty-window placeholder; when pinned tabs exist, the pinned
// tab activates cleanly with zero Google Doodle NTP.
constexpr bool ShouldUseEmptyPlaceholderOnStartup(
    const StartupEmptyPlaceholderInput& in) noexcept {
  return in.shell_enabled && in.is_normal_type && !in.is_headless &&
         !in.is_active_tab_overwrite && !in.first_tab_pinned &&
         IsDefaultNewTabUrl(in.first_tab_url);
}

// Returns true when an empty normal Zan window fallback (`count() == 0`) should
// insert the invisible empty-window placeholder instead of `chrome::AddTabAt(GURL())`.
constexpr bool ShouldUseEmptyPlaceholderForEmptyBrowser(
    bool shell_enabled,
    bool is_normal_type,
    bool is_headless = false) noexcept {
  return shell_enabled && is_normal_type && !is_headless;
}

// Rejects stale `overlayClose` RPCs carrying an older `seq` when an action
// (e.g. single-tab `toggleSplit` or empty `createTab`) opened a newer overlay
// session (`current_open_seq > requested_seq`). Omitting `seq` remains
// accepted for backwards compatibility with legacy `overlayClose:{}` callers.
constexpr bool ShouldAcceptOverlayClose(bool has_seq,
                                        uint64_t requested_seq,
                                        uint64_t current_open_seq) noexcept {
  if (!has_seq) {
    return true;
  }
  return requested_seq >= current_open_seq;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_TAB_POLICY_H_
