#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_DOWNLOAD_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_DOWNLOAD_POLICY_H_

namespace zan {

// Pure C++20 policy for Little Zan download feedback and owned-Peek host
// window download presentation. Zero Chromium header dependencies so offline
// ASan/UBSan tests exercise the exact production decisions on Linux, macOS,
// and Windows.

// Admission filter for Little Zan's ZanDownloadObserver (SetProfile seed and
// OnDownloadCreated). Once admitted, an item stays observed across navigations
// even if Chromium clears its frame/WebContents association.
constexpr bool ShouldLittleZanObserveDownloadItem(
    bool has_item,
    bool has_contents,
    bool web_contents_matches) noexcept {
  return has_item && has_contents && web_contents_matches;
}

enum class LittleZanDownloadFeedbackAction {
  kSuppress,
  kShowInLittleZan,
  kHandoffToMainWindow,
};

struct LittleZanDownloadFeedbackInput {
  bool has_contents = false;
  bool widget_alive = false;
  bool widget_closed = false;
  bool widget_minimized = false;
  bool widget_active = false;
  bool before_unload = false;
  bool discard = false;
  bool shrinking = false;
  // True when ZanStandaloneWebContentsHost has armed or scheduled
  // CloseIfStillEmptyForDownload for an empty initial direct-download page.
  bool pending_auto_close_for_download = false;
};

// Ensures a single presentation window per download event:
// - Inactive, closing, or minimized Little Zan suppresses its own popups so an
//   active main browser window owns feedback without duplicate toasts/flights.
// - An active Little Zan pending empty-page direct-download auto-close never
//   spawns popups on its dying widget, and instead hands off notifications to
//   an existing visible main browser window for the same Profile so held /
//   blocked notices are not dropped on both ends.
constexpr LittleZanDownloadFeedbackAction ResolveLittleZanDownloadFeedback(
    const LittleZanDownloadFeedbackInput& input) noexcept {
  if (!input.has_contents || !input.widget_alive || input.widget_closed ||
      input.widget_minimized || !input.widget_active || input.before_unload ||
      input.discard || input.shrinking) {
    return LittleZanDownloadFeedbackAction::kSuppress;
  }
  if (input.pending_auto_close_for_download) {
    return LittleZanDownloadFeedbackAction::kHandoffToMainWindow;
  }
  return LittleZanDownloadFeedbackAction::kShowInLittleZan;
}

struct LittleZanDownloadStartPlan {
  bool show_dock = false;
  bool run_flight = false;
  bool dock_at_right = false;
  constexpr bool operator==(const LittleZanDownloadStartPlan&) const = default;
};

// Plans bottom-corner Dock + flight badge feedback when a Little Zan download
// starts. Reduced motion skips the parabolic flight while keeping the Dock
// button reachable.
constexpr LittleZanDownloadStartPlan ResolveLittleZanDownloadStart(
    const LittleZanDownloadFeedbackInput& feedback,
    bool flight_widget_available,
    bool prefers_reduced_motion,
    bool is_rtl) noexcept {
  if (ResolveLittleZanDownloadFeedback(feedback) !=
          LittleZanDownloadFeedbackAction::kShowInLittleZan ||
      !flight_widget_available) {
    return {};
  }
  return {
      .show_dock = true,
      .run_flight = !prefers_reduced_motion,
      .dock_at_right = is_rtl,
  };
}

// Eligibility check for handing off an auto-closing Little Zan toast to an
// existing main browser window. Evaluated both when selecting a candidate
// window and again when the queued handoff task executes so a ZanWindowGroup
// profile switch (Profile A -> Profile B) never displays Profile A's filename
// or hold reason on Profile B's window.
struct LittleZanHandoffCandidate {
  bool browser_alive = false;
  bool is_normal_type = false;
  bool is_delete_scheduled = false;
  bool profile_matches = false;
  bool window_visible_not_minimized = false;
  bool has_invar_sidebar = false;
  bool sidebar_active_browser_matches = false;
};

constexpr bool CanHandoffLittleZanToastToBrowser(
    const LittleZanHandoffCandidate& c) noexcept {
  return c.browser_alive && c.is_normal_type && !c.is_delete_scheduled &&
         c.profile_matches && c.window_visible_not_minimized &&
         c.has_invar_sidebar && c.sidebar_active_browser_matches;
}

enum class LittleZanDockClickAction {
  kNone,
  kOpenSidebarDownloads,
  kOpenDownloadsTabFallback,
};

// Resolves how clicking Little Zan's bottom-corner Download Dock opens the
// profile's Downloads view in a main browser window.
constexpr LittleZanDockClickAction ResolveLittleZanDockClickAction(
    bool has_target_browser,
    bool has_host_window,
    bool has_invar_sidebar) noexcept {
  if (!has_target_browser || !has_host_window) {
    return LittleZanDockClickAction::kNone;
  }
  return has_invar_sidebar
             ? LittleZanDockClickAction::kOpenSidebarDownloads
             : LittleZanDockClickAction::kOpenDownloadsTabFallback;
}

// Download feedback activation check for a host browser window (OnDownloadToast
// and FlyDownload only): recognizes an active owned ZanPeekWidget without
// altering IsActiveHostWindow() semantics for site-data or other callers.
constexpr bool ShouldShowDownloadFeedbackInHostWindow(
    bool host_window_active,
    bool host_widget_visible_and_open,
    bool owned_peek_active) noexcept {
  return host_window_active ||
         (host_widget_visible_and_open && owned_peek_active);
}

// Guards asynchronous `downloadFlight` replies so a main browser window only
// plays a flight animation if it was ALREADY eligible to present download
// feedback when `OnDownloadStarted` fired (preventing a second flight when the
// user switches focus from Little Zan back to the main window mid-flight).
constexpr bool ShouldRunHostDownloadFlight(
    bool armed_at_download_start,
    bool host_window_active,
    bool host_widget_visible_and_open,
    bool owned_peek_active) noexcept {
  return armed_at_download_start &&
         ShouldShowDownloadFeedbackInHostWindow(
             host_window_active, host_widget_visible_and_open,
             owned_peek_active);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_DOWNLOAD_POLICY_H_
