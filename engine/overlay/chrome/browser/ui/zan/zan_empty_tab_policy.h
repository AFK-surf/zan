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
//   `close_window_with_empty` is true (default) AND `has_other_real_tabs` is
//   false; if any real tab still exists in the strip (e.g. a discarded pinned
//   tab or a live tab in another Space), suppress instead of closing the window.
// - Page/tab-specific actions (`reload`, `stop`, `back`, `forward`,
//   `duplicate_tab`, `pin_tab`, `copy_url`, `find`, `mute_site`, `split_tab`)
//   are suppressed (no-op).
// - Window/creation actions (`new_tab`, `focus_location`, `command_palette`,
//   `search_tabs`, `toggle_sidebar`, `open_settings`, `restore_tab`,
//   `close_window`, `exit`) pass through normally.
constexpr EmptyTabCommandAction DecideCommandOnEmptyPlaceholder(
    std::string_view action,
    bool active_is_placeholder,
    bool close_window_with_empty = true,
    bool has_other_real_tabs = false) noexcept {
  if (!active_is_placeholder) {
    return EmptyTabCommandAction::kPassThrough;
  }
  if (action == "close_tab" || action == "closeTab") {
    if (has_other_real_tabs) {
      return EmptyTabCommandAction::kSuppress;
    }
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
// When the placeholder is STILL active after the insert (e.g. a background
// insert while resting on a placeholder created by unloading the last live
// pinned tab), defer pruning until `active_tab_changed` switches away so we
// never accidentally refocus/reload a discarded pinned tab.
constexpr bool ShouldPrunePlaceholderOnInsert(
    bool inserted_is_placeholder,
    bool has_existing_placeholder,
    bool active_is_placeholder = false) noexcept {
  return !inserted_is_placeholder && has_existing_placeholder &&
         !active_is_placeholder;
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

// Fallback surface color for the empty-window inset canvas card when the frame
// has no solid color (e.g. a custom image theme).
inline constexpr uint32_t kZanFallbackEmptyCanvasColor = 0xFFF5F4F2u;

struct EmptyCanvasCardInput {
  bool shell_enabled = false;
  bool is_normal_type = false;
  bool is_fullscreen = false;
  bool is_in_split = false;
  bool host_hidden_by_route_d = false;
  bool active_is_placeholder = false;
};

// Single-source-of-truth decision for whether MultiContentsView should show
// the native rounded empty-window canvas card in place of the hidden empty
// placeholder ContentsWebView.
// - Hidden whenever Route D hides the Host (`host_hidden_by_route_d == true`).
// - Hidden whenever a real tab is active (`!active_is_placeholder`).
// - Shown only in normal, non-fullscreen, single-pane Zan inset windows.
constexpr bool ShouldShowEmptyCanvasCard(
    const EmptyCanvasCardInput& in) noexcept {
  return in.shell_enabled && in.is_normal_type && !in.is_fullscreen &&
         !in.is_in_split && !in.host_hidden_by_route_d &&
         in.active_is_placeholder;
}

// Single-source-of-truth decision for whether MultiContentsView should mount
// and display the persistent native Invar `kind == "ntp"` empty-state search
// surface in the right-hand content view. Unlike the inset canvas card, the
// persistent search box remains available in fullscreen empty state too while
// still yielding immediately to Route D member ownership and real tabs.
constexpr bool ShouldShowEmptyNtpSurface(
    const EmptyCanvasCardInput& in) noexcept {
  return in.shell_enabled && in.is_normal_type && !in.is_in_split &&
         !in.host_hidden_by_route_d && in.active_is_placeholder;
}

// Computes an opaque ARGB surface color for the empty-window inset canvas card
// that separates cleanly from `frame_argb` across light, dark, pure-white, and
// custom Space themes without harsh pure-white glare:
// - Dark frames (luma < 128): subtle ~5.5% lift toward white (e.g. #19191C -> #262628).
// - Near-white light frames (luma >= 246): subtle step down toward warm grey (#F6F5F4)
//   so the card still separates from a #FFFFFF frame.
// - Standard light frames (e.g. #EDEAE5 -> #F7F6F3, or tinted Space themes):
//   soft 65% lift toward clean warm-neutral off-white (#FCFCFB).
constexpr uint32_t ComputeEmptyCanvasSurfaceColor(uint32_t frame_argb) noexcept {
  const uint32_t a = (frame_argb >> 24) & 0xFFu;
  if (a != 0xFFu) {
    return kZanFallbackEmptyCanvasColor;
  }
  const uint32_t r = (frame_argb >> 16) & 0xFFu;
  const uint32_t g = (frame_argb >> 8) & 0xFFu;
  const uint32_t b = frame_argb & 0xFFu;
  const uint32_t luma = (r * 299u + g * 587u + b * 114u) / 1000u;

  auto blend = [](uint32_t base, uint32_t target, uint32_t alpha) -> uint32_t {
    return (base * (255u - alpha) + target * alpha + 127u) / 255u;
  };

  uint32_t out_r = r;
  uint32_t out_g = g;
  uint32_t out_b = b;
  if (luma < 128u) {
    constexpr uint32_t kDarkLiftAlpha = 14u;  // ~5.5% toward white
    out_r = blend(r, 255u, kDarkLiftAlpha);
    out_g = blend(g, 255u, kDarkLiftAlpha);
    out_b = blend(b, 255u, kDarkLiftAlpha);
  } else if (luma >= 246u) {
    constexpr uint32_t kWhiteStepAlpha = 102u;  // 40% toward #E8E7E4
    out_r = blend(r, 0xE8u, kWhiteStepAlpha);
    out_g = blend(g, 0xE7u, kWhiteStepAlpha);
    out_b = blend(b, 0xE4u, kWhiteStepAlpha);
  } else {
    constexpr uint32_t kLightLiftAlpha = 166u;  // ~65% toward #FCFCFB
    out_r = blend(r, 0xFCu, kLightLiftAlpha);
    out_g = blend(g, 0xFCu, kLightLiftAlpha);
    out_b = blend(b, 0xFBu, kLightLiftAlpha);
  }
  return 0xFF000000u | (out_r << 16) | (out_g << 8) | out_b;
}

// Returns true when `StartupBrowserCreatorImpl::DetermineStartupTabs` /
// `RestoreOrCreateBrowser` should suppress Chromium's synthetic default NTP
// (distinct from user-configured startup URLs in prefs, which are never
// suppressed even if the user explicitly configured `chrome://newtab/`).
constexpr bool ShouldSuppressSyntheticStartupNtp(bool shell_enabled,
                                                 bool is_headless) noexcept {
  return shell_enabled && !is_headless;
}

// Returns true when `StartupBrowserCreatorImpl::OpenTabsInBrowser` should skip
// the synthetic empty-URL startup sentinel (`StartupTab(GURL())`) so that the
// empty-strip fallback seeds the invisible empty-window placeholder.
constexpr bool ShouldSkipSyntheticStartupSentinel(
    bool shell_enabled,
    bool is_normal_type,
    bool is_headless,
    bool is_active_tab_overwrite,
    bool tab_url_empty) noexcept {
  return shell_enabled && is_normal_type && !is_headless &&
         !is_active_tab_overwrite && tab_url_empty;
}

// Returns true when an empty normal Zan window fallback (`count() == 0`) should
// insert the invisible empty-window placeholder instead of `chrome::AddTabAt(GURL())`.
constexpr bool ShouldUseEmptyPlaceholderForEmptyBrowser(
    bool shell_enabled,
    bool is_normal_type,
    bool is_headless = false) noexcept {
  return shell_enabled && is_normal_type && !is_headless;
}

// Returns true when a new Route D member window should start with the invisible
// empty-window placeholder instead of `about:blank`: the member is about to
// restore its profile's last session, whose tabs replace the placeholder.
constexpr bool ShouldSeedRestoringMemberWithPlaceholder(
    bool has_initial_url,
    bool restoring_session) noexcept {
  return !has_initial_url && restoring_session;
}

// Whether a Route D member, the first window of its profile, restores the
// profile's last session: as configured after a clean exit, and after a crash
// only when the crash-loop guard allows it (a first crash, never a second).
constexpr bool ShouldRestoreMemberSession(bool restores_last_session,
                                          bool last_exit_crashed,
                                          bool crash_plan_restores) noexcept {
  return last_exit_crashed ? crash_plan_restores : restores_last_session;
}

// Returns true for a Route D member that is not closing (e.g. waiting on
// beforeunload), visible or not: the only target a member's restore may fill.
constexpr bool IsLiveMember(bool is_member, bool is_closing) noexcept {
  return is_member && !is_closing;
}

// Whether a Route D member may be shown (switched to, or re-shown with its
// host). One waiting on a beforeunload prompt may: the prompt lives in it and
// the close can still be cancelled. One whose deletion is scheduled may not.
constexpr bool CanShowMember(bool is_delete_scheduled) noexcept {
  return !is_delete_scheduled;
}

// Returns true for a Route D member hidden behind another profile: unlike
// Chromium's other invisible browsers it is alive, so a session restore that
// finishes after the user switched away still fills it, without showing or
// activating it over the profile the user is on.
constexpr bool IsHiddenLiveMember(bool is_member,
                                  bool is_visible,
                                  bool is_closing) noexcept {
  return IsLiveMember(is_member, is_closing) && !is_visible;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_TAB_POLICY_H_
