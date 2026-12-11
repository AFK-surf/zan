#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_TAB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_TAB_POLICY_H_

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

// Returns true when `StartupBrowserCreatorImpl::RestoreOrCreateBrowser` ran
// synchronous session restore (normal "continue where you left off" or PR-A
// crash recovery) and found zero tracked tabs (because the previous session
// only held an empty placeholder), so Zan should restore an empty window
// instead of spawning a visible `chrome://newtab/` tab or dropping the window.
constexpr bool ShouldRestoreAsEmptyWindow(bool shell_enabled,
                                          bool is_sync_restore,
                                          bool session_restored_window,
                                          bool startup_tabs_empty,
                                          bool is_regular_profile) noexcept {
  return shell_enabled && is_sync_restore && !session_restored_window &&
         startup_tabs_empty && is_regular_profile;
}

// Returns true when inserting a real (non-placeholder) tab into a tab strip
// that currently holds an invisible placeholder should prune the placeholder
// with `CLOSE_NONE` (never entering TabRestoreService / Recently Closed).
constexpr bool ShouldPrunePlaceholderOnInsert(
    bool inserted_is_placeholder,
    bool has_existing_placeholder) noexcept {
  return !inserted_is_placeholder && has_existing_placeholder;
}

// Visibility transition for `MultiContentsView::SyncZanInsetFrameVisuals`:
// hides `ContentsWebView` only when entering empty state, and restores
// visibility ONLY for views that this empty-state gate itself hid — never
// un-hiding a Host `ContentsWebView` hidden by Route D multi-Profile switching.
enum class EmptyContentsVisibilityOp {
  kNoChange,
  kHideAndTrack,
  kRestoreTracked,
};

constexpr EmptyContentsVisibilityOp DecideEmptyContentsVisibilityOp(
    bool shell_enabled,
    bool is_normal_type,
    bool active_is_placeholder,
    bool currently_visible,
    bool hidden_by_empty_gate) noexcept {
  const bool want_hidden =
      shell_enabled && is_normal_type && active_is_placeholder;
  if (want_hidden) {
    return currently_visible ? EmptyContentsVisibilityOp::kHideAndTrack
                             : EmptyContentsVisibilityOp::kNoChange;
  }
  return hidden_by_empty_gate ? EmptyContentsVisibilityOp::kRestoreTracked
                              : EmptyContentsVisibilityOp::kNoChange;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_TAB_POLICY_H_
