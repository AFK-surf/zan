// Offline ASan+UBSan C++20 unit test for the 4 Zen-aligned pure notification
// toast policies in `zan_toast_policy.h`:
//   1. Page zoom percentage toast (trigger & suppression guards)
//   2. Clear Today unpinned tabs undo toast (0-tab guard + platform shortcuts)
//   3. Drag-narrow sidebar auto-collapse toast (explicit toggle / animation /
//      fullscreen suppression + real macOS vs Windows/Linux hints)
//   4. Split-view limit toast & rename confirmation toast

#include <cstdio>
#include <cstdlib>
#include <string>

#include "chrome/browser/ui/zan/zan_toast_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "TOAST_ACTION_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

void TestZoomToastPolicy() {
  // Valid user zoom change when no persistent zoom indicator is shown.
  zan::ZoomToastInput base;
  base.is_active_tab = true;
  base.is_active_host_window = true;
  base.is_empty_placeholder = false;
  base.is_blank_or_internal_ntp = false;
  base.is_pdf_document = false;
  base.has_persistent_zoom_indicator = false;
  base.sidebar_collapsed = false;
  base.can_show_bubble = true;
  base.old_zoom_percent = 100;
  base.new_zoom_percent = 125;

  Check(zan::ShouldShowZoomToast(base),
        "zoom toast shows on active real page when user zooms 100% -> 125%");
  Check(zan::FormatZoomToast(125) == "125%", "FormatZoomToast(125) == 125%");
  Check(zan::FormatZoomToast(100) == "100%", "FormatZoomToast(100) == 100%");
  Check(zan::FormatZoomToast(0).empty(), "FormatZoomToast(0) is empty");
  Check(zan::FormatZoomToast(-50).empty(), "FormatZoomToast(-50) is empty");

  // Reset back to 100% by user ALSO shows "100%".
  {
    auto in = base;
    in.old_zoom_percent = 125;
    in.new_zoom_percent = 100;
    Check(zan::ShouldShowZoomToast(in),
          "zoom reset 125% -> 100% with can_show_bubble shows toast");
  }

  // Navigation / initial load / tab switch restoring default zoom has
  // can_show_bubble == false -> MUST suppress!
  {
    auto in = base;
    in.can_show_bubble = false;
    Check(!zan::ShouldShowZoomToast(in),
          "navigation/initial-load/tab-switch (can_show_bubble=false) suppressed");
  }

  // No-op zoom (e.g. pressing Cmd+0 at 100% or hitting max zoom clamp) -> suppress!
  {
    auto in = base;
    in.old_zoom_percent = 100;
    in.new_zoom_percent = 100;
    Check(!zan::ShouldShowZoomToast(in), "no-op zoom (100 -> 100) suppressed");
  }
  {
    auto in = base;
    in.new_zoom_percent = 0;
    Check(!zan::ShouldShowZoomToast(in), "invalid 0% zoom suppressed");
  }

  // Background tab or inactive host window -> suppress!
  {
    auto in = base;
    in.is_active_tab = false;
    Check(!zan::ShouldShowZoomToast(in), "background tab zoom suppressed");
  }
  {
    auto in = base;
    in.is_active_host_window = false;
    Check(!zan::ShouldShowZoomToast(in), "inactive window zoom suppressed");
  }

  // Empty placeholder, blank/NTP, and PDF preview pages -> suppress!
  {
    auto in = base;
    in.is_empty_placeholder = true;
    Check(!zan::ShouldShowZoomToast(in), "empty placeholder tab suppressed");
  }
  {
    auto in = base;
    in.is_blank_or_internal_ntp = true;
    Check(!zan::ShouldShowZoomToast(in), "blank/internal NTP tab suppressed");
  }
  {
    auto in = base;
    in.is_pdf_document = true;
    Check(!zan::ShouldShowZoomToast(in), "PDF preview page suppressed");
  }

  // When a persistent zoom indicator exists, suppress while sidebar is expanded
  // and show when sidebar is collapsed.
  {
    auto in = base;
    in.has_persistent_zoom_indicator = true;
    in.sidebar_collapsed = false;
    Check(!zan::ShouldShowZoomToast(in),
          "expanded sidebar with persistent zoom indicator suppressed");
    in.sidebar_collapsed = true;
    Check(zan::ShouldShowZoomToast(in),
          "collapsed sidebar with persistent zoom indicator shows toast");
  }

  // PDF MIME type helper.
  Check(zan::IsPdfMimeType("application/pdf"), "exact application/pdf");
  Check(zan::IsPdfMimeType("APPLICATION/PDF"), "uppercase APPLICATION/PDF");
  Check(zan::IsPdfMimeType(" application/pdf ; charset=binary "),
        "application/pdf with params & whitespace");
  Check(!zan::IsPdfMimeType("text/html"), "text/html is not PDF");
  Check(!zan::IsPdfMimeType("application/pdfx"), "application/pdfx is not PDF");
  Check(!zan::IsPdfMimeType(""), "empty mime is not PDF");
}

void TestClearTodayToastPolicy() {
  Check(!zan::ShouldShowClearTodayToast(0, true),
        "0 closed tabs must not show Clear Today toast");
  Check(!zan::ShouldShowClearTodayToast(-1, true),
        "negative closed count must not show Clear Today toast");
  Check(!zan::ShouldShowClearTodayToast(3, false),
        "inactive host window must not show Clear Today toast");
  Check(zan::ShouldShowClearTodayToast(1, true),
        "1 closed tab on active window shows Clear Today toast");
  Check(zan::ShouldShowClearTodayToast(5, true),
        "5 closed tabs on active window shows Clear Today toast");

  Check(zan::FormatClearTodayToast(/*is_mac=*/true) ==
            "Tabs closed! Use \xE2\x8C\x98\xE2\x87\xA7T to undo.",
        "macOS Clear Today toast uses Cmd+Shift+T glyph");
  Check(zan::FormatClearTodayToast(/*is_mac=*/false) ==
            "Tabs closed! Use Ctrl+Shift+T to undo.",
        "Windows/Linux Clear Today toast uses Ctrl+Shift+T");
}

void TestSidebarHiddenToastPolicy() {
  // 1. Explicit Toggle Sidebar shortcut/button must NOT show drag-hidden toast,
  //    neither on kCollapsing nor on animation finish kCollapsed.
  {
    zan::SidebarCollapseToastState st;
    zan::MarkExplicitSidebarToggle(st, /*target_collapsed=*/true);
    Check(!zan::ShouldShowSidebarHiddenToast(st, /*now_collapsed=*/true,
                                             /*active=*/true,
                                             /*fullscreen=*/false),
          "explicit toggle to collapsing suppressed");
    Check(!zan::ShouldShowSidebarHiddenToast(st, /*now_collapsed=*/true,
                                             /*active=*/true,
                                             /*fullscreen=*/false),
          "explicit toggle collapsing -> collapsed completion suppressed");
    // Expand back.
    Check(!zan::ShouldShowSidebarHiddenToast(st, /*now_collapsed=*/false,
                                             /*active=*/true,
                                             /*fullscreen=*/false),
          "expanding sidebar never shows hidden toast");
    // Now drag-narrow triggers collapse without explicit toggle -> MUST show once!
    Check(zan::ShouldShowSidebarHiddenToast(st, /*now_collapsed=*/true,
                                            /*active=*/true,
                                            /*fullscreen=*/false),
          "drag-narrow collapse after expand shows sidebar hidden toast");
    // Animation completion kCollapsing -> kCollapsed must NOT double-fire.
    Check(!zan::ShouldShowSidebarHiddenToast(st, /*now_collapsed=*/true,
                                             /*active=*/true,
                                             /*fullscreen=*/false),
          "drag-narrow collapsing -> collapsed does not double-fire");
  }

  // 2. Startup already collapsed must not fire on initial state observation.
  {
    zan::SidebarCollapseToastState st;
    st.was_collapsed_or_collapsing = true;
    Check(!zan::ShouldShowSidebarHiddenToast(st, true, true, false),
          "already-collapsed window does not spuriously fire");
  }

  // 3. Fullscreen or inactive window suppresses drag-hidden toast.
  {
    zan::SidebarCollapseToastState st;
    Check(!zan::ShouldShowSidebarHiddenToast(st, true, true,
                                             /*fullscreen=*/true),
          "fullscreen collapse suppressed");
  }
  {
    zan::SidebarCollapseToastState st;
    Check(!zan::ShouldShowSidebarHiddenToast(st, true, /*active=*/false,
                                             /*fullscreen=*/false),
          "inactive window collapse suppressed");
  }

  const std::string win_msg = zan::FormatSidebarHiddenToast(/*is_mac=*/false);
  const std::string mac_msg = zan::FormatSidebarHiddenToast(/*is_mac=*/true);
  Check(win_msg == "Sidebar hidden! Use Ctrl+Shift+S to bring it back.",
        "Windows/Linux sidebar hidden toast uses verified Ctrl+Shift+S");
  Check(mac_msg == "Sidebar hidden! Use \xE2\x8C\x98S to bring it back.",
        "macOS sidebar hidden toast uses Cmd+S");
}

void TestSplitLimitAndRenameToastPolicy() {
  // Active tab already in split -> show limit toast.
  {
    zan::SplitLimitToastInput in;
    in.has_valid_active = true;
    in.active_already_in_split = true;
    Check(zan::ShouldShowSplitLimitToast(in),
          "active tab already in split shows split limit toast");
  }
  // Target/partner already in split -> show limit toast.
  {
    zan::SplitLimitToastInput in;
    in.has_valid_active = true;
    in.target_already_in_split = true;
    Check(zan::ShouldShowSplitLimitToast(in),
          "target tab already in split shows split limit toast");
  }
  // Empty / placeholder / no active / no partner (neither in split) -> suppress!
  {
    zan::SplitLimitToastInput in;
    in.has_valid_active = false;
    in.active_already_in_split = true;
    Check(!zan::ShouldShowSplitLimitToast(in),
          "invalid active index suppressed");
  }
  {
    zan::SplitLimitToastInput in;
    in.has_valid_active = true;
    in.active_is_placeholder = true;
    in.active_already_in_split = true;
    Check(!zan::ShouldShowSplitLimitToast(in),
          "placeholder active tab suppressed");
  }
  {
    zan::SplitLimitToastInput in;
    in.has_valid_active = true;
    in.target_is_placeholder = true;
    in.active_already_in_split = true;
    Check(!zan::ShouldShowSplitLimitToast(in),
          "placeholder target tab suppressed");
  }
  {
    zan::SplitLimitToastInput in;
    in.has_valid_active = true;
    Check(!zan::ShouldShowSplitLimitToast(in),
          "non-limit cannot_split (no partner) suppressed");
  }

  Check(zan::FormatSplitLimitToast() ==
            "Can't add more panels to the split view!",
        "split limit toast message matches Zen copy");

  Check(zan::FormatRenameToast(zan::RenameTargetKind::kProfile) ==
            "Profile renamed!",
        "profile rename toast");
  Check(zan::FormatRenameToast(zan::RenameTargetKind::kSpace) ==
            "Space renamed!",
        "space rename toast");
  Check(zan::FormatRenameToast(zan::RenameTargetKind::kTab) == "Tab renamed!",
        "tab rename toast");
}

void TestActionToastWidthsNoTruncation() {
  Check(zan::kZanToastHeightDip == 44,
        "kZanToastHeightDip aligned to Zen 44 DIP height");
  Check(zan::kZanToastCornerRadiusDip == 14,
        "kZanToastCornerRadiusDip aligned to Zen 14 DIP radius");
  Check(zan::kZanToastShadowPadDip == 28 &&
            zan::kZanToastMarginTrailingDip == 28 &&
            zan::kZanToastMarginTopDip == 28,
        "shadow pad and outer margins reserve 28 DIP for full Zen 22px glow");
  Check(zan::kZanToastDurationMs == 2000 &&
            zan::ToastDurationMs(/*has_action=*/false) == 2000,
        "plain toast duration aligned to Zen DEFAULT_TOAST_TIMEOUT_MS (2000ms)");
  Check(zan::kZanToastActionDurationMs == 3000 &&
            zan::ToastDurationMs(/*has_action=*/true) == 3000,
        "action toast duration aligned to Zen 3000ms");
  Check(zan::kZanToastDrmRetryDurationMs == 6000 &&
            zan::ToastDurationMsForAction(zan::kZanToastDrmRetryAction) == 6000 &&
            zan::ToastDurationMsForAction(zan::kZanToastUndoAction) == 3000 &&
            zan::ToastDurationMsForAction("") == 2000,
        "drmRetry toast stays 6000ms while undo/plain stay 3000ms/2000ms");
  Check(!zan::FormatDrmFallbackToast(/*is_crash=*/true).empty() &&
            !zan::FormatDrmFallbackToast(/*is_crash=*/false).empty() &&
            zan::FormatDrmFallbackToast(/*is_crash=*/true) !=
                zan::FormatDrmFallbackToast(/*is_crash=*/false),
        "DRM crash and activation-failure toasts have distinct copy");
  Check(zan::EstimateToastPillWidthDip("Retry test",
                                       zan::kZanToastDrmRetryAction) ==
            zan::EstimateToastPillWidthDip("Retry test",
                                           zan::kZanToastUndoAction),
        "drmRetry pill reserves retry button width matching undo button");
  const int w_drm_crash = zan::EstimateToastPillWidthDip(
      zan::FormatDrmFallbackToast(/*is_crash=*/true),
      zan::kZanToastDrmRetryAction);
  const int w_drm_fail = zan::EstimateToastPillWidthDip(
      zan::FormatDrmFallbackToast(/*is_crash=*/false),
      zan::kZanToastDrmRetryAction);
  Check(w_drm_crash < zan::kZanToastMaxWidthDip &&
            w_drm_fail < zan::kZanToastMaxWidthDip,
        "DRM fallback retry toast copy fits strictly below 460 DIP cap without truncation");
  Check(zan::ShouldDismissDrmRetryToastWhenNotVisible(
            zan::kZanToastDrmRetryAction, 42, /*tab_still_visible=*/false),
        "drmRetry toast dismisses when failed tab is no longer visible");
  Check(!zan::ShouldDismissDrmRetryToastWhenNotVisible(
            zan::kZanToastDrmRetryAction, 42, /*tab_still_visible=*/true),
        "drmRetry toast stays alive when failed split pane remains visible");
  Check(!zan::ShouldDismissDrmRetryToastWhenNotVisible(
            zan::kZanToastUndoAction, 42, /*tab_still_visible=*/false) &&
            !zan::ShouldDismissDrmRetryToastWhenNotVisible(
                "switch_tab", 42, /*tab_still_visible=*/false),
        "non-drmRetry action toasts are not dismissed by drmRetry visibility rule");
  Check(zan::kZanToastMaxWidthDip == 460,
        "kZanToastMaxWidthDip raised to 460 for longer action toast copy");

  const std::string win_hidden = zan::FormatSidebarHiddenToast(/*is_mac=*/false);
  const std::string mac_hidden = zan::FormatSidebarHiddenToast(/*is_mac=*/true);
  const std::string split_limit = zan::FormatSplitLimitToast();
  const std::string win_clear = zan::FormatClearTodayToast(/*is_mac=*/false);
  const std::string mac_clear = zan::FormatClearTodayToast(/*is_mac=*/true);
  const std::string zoom_msg = zan::FormatZoomToast(125);
  const std::string rename_msg =
      zan::FormatRenameToast(zan::RenameTargetKind::kProfile);

  const int w_win_hidden = zan::EstimateToastPillWidthDip(win_hidden);
  const int w_mac_hidden = zan::EstimateToastPillWidthDip(mac_hidden);
  const int w_split_limit = zan::EstimateToastPillWidthDip(split_limit);
  const int w_win_clear = zan::EstimateToastPillWidthDip(win_clear);
  const int w_mac_clear = zan::EstimateToastPillWidthDip(mac_clear);
  const int w_zoom = zan::EstimateToastPillWidthDip(zoom_msg);
  const int w_rename = zan::EstimateToastPillWidthDip(rename_msg);

  // Longer action toasts must not be truncated at the old 340 DIP cap.
  Check(w_win_hidden == 421 && w_win_hidden > 340 &&
            w_win_hidden <= zan::kZanToastMaxWidthDip,
        "Windows sidebar-hidden toast fits full 421 DIP width without 340 cap");
  Check(w_mac_hidden == 352 && w_mac_hidden > 340 &&
            w_mac_hidden <= zan::kZanToastMaxWidthDip,
        "macOS sidebar-hidden toast fits full 352 DIP width without 340 cap");
  Check(w_split_limit == 350 && w_split_limit > 340 &&
            w_split_limit <= zan::kZanToastMaxWidthDip,
        "split-limit toast fits full 350 DIP width without 340 cap");
  Check(zan::EstimateToastPillWidthDip(
            zan::FormatRenameToast(zan::RenameTargetKind::kSpace)) == 172,
        "space rename toast includes 66 DIP base width for 8pt trailing pad");
  Check(zan::EstimateToastPillWidthDip(zan::kZanBackgroundTabToastMessage) == 262,
        "background-tab toast includes 66 DIP base width for 8pt trailing pad");
  Check(zan::EstimateToastPillWidthDip(win_clear, zan::kZanToastUndoAction) ==
                w_win_clear + 26 &&
            w_win_clear + 26 <= zan::kZanToastMaxWidthDip &&
            zan::EstimateToastPillWidthDip(win_clear, "switch_tab") ==
                w_win_clear,
        "a toast with an Undo button is wider by what the button is wider");
  Check(w_win_clear >= zan::kZanToastMinWidthDip &&
            w_win_clear <= zan::kZanToastMaxWidthDip,
        "Windows clear-today toast fits within pill bounds");
  Check(w_mac_clear >= zan::kZanToastMinWidthDip &&
            w_mac_clear <= zan::kZanToastMaxWidthDip,
        "macOS clear-today toast fits within pill bounds");
  Check(w_zoom == zan::kZanToastMinWidthDip,
        "short zoom toast uses min width");
  Check(w_rename >= zan::kZanToastMinWidthDip &&
            w_rename <= zan::kZanToastMaxWidthDip,
        "rename toast fits within pill bounds");

  // ComputeToastBoundsInScreen preserves full 414 DIP width on a normal window
  // and still safely clamps strictly inside a narrow 320 DIP window.
  const auto wide = zan::ComputeToastBoundsInScreen(
      0, 0, 1280, 800, w_win_hidden, 0, /*is_rtl=*/false);
  Check(wide.pill_w == w_win_hidden,
        "normal window preserves full 414 DIP pill width");
  const auto narrow = zan::ComputeToastBoundsInScreen(
      0, 0, 320, 480, w_win_hidden, 0, /*is_rtl=*/false);
  Check(narrow.widget_x >= 0 && narrow.widget_x + narrow.widget_w <= 320 &&
            narrow.pill_w <= 320 - 2 * zan::kZanToastMarginTrailingDip,
        "narrow window clamps wide toast safely inside anchor bounds");
}

}  // namespace

int main() {
  TestZoomToastPolicy();
  TestClearTodayToastPolicy();
  TestSidebarHiddenToastPolicy();
  TestSplitLimitAndRenameToastPolicy();
  TestActionToastWidthsNoTruncation();
  std::printf("TOAST_ACTION_POLICY_TEST_OK: %d checks passed\n", g_checks);
  return 0;
}
