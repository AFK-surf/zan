// Offline C++20 policy test for Little Zan download feedback, cross-profile
// handoff safety, and owned-Peek host window download presentation
// (zan_little_zan_download_policy.h).

#include <cstdio>
#include <cstdlib>

#include "chrome/browser/ui/zan/zan_little_zan_download_policy.h"

namespace {

using zan::CanHandoffLittleZanToastToBrowser;
using zan::LittleZanDockClickAction;
using zan::LittleZanDownloadFeedbackAction;
using zan::LittleZanDownloadFeedbackInput;
using zan::LittleZanDownloadStartPlan;
using zan::LittleZanHandoffCandidate;
using zan::ResolveLittleZanDockClickAction;
using zan::ResolveLittleZanDownloadFeedback;
using zan::ResolveLittleZanDownloadStart;
using zan::ShouldLittleZanObserveDownloadItem;
using zan::ShouldRunHostDownloadFlight;
using zan::ShouldShowDownloadFeedbackInHostWindow;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "LITTLE_ZAN_DOWNLOAD_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

LittleZanDownloadFeedbackInput HealthyActiveWindow() {
  return {
      .has_contents = true,
      .widget_alive = true,
      .widget_closed = false,
      .widget_minimized = false,
      .widget_active = true,
      .before_unload = false,
      .discard = false,
      .shrinking = false,
      .pending_auto_close_for_download = false,
  };
}

LittleZanHandoffCandidate HealthyHandoffCandidate() {
  return {
      .browser_alive = true,
      .is_normal_type = true,
      .is_delete_scheduled = false,
      .profile_matches = true,
      .window_visible_not_minimized = true,
      .has_invar_sidebar = true,
      .sidebar_active_browser_matches = true,
  };
}

void TestOwnershipFilter() {
  Check(ShouldLittleZanObserveDownloadItem(true, true, true),
        "accepts download belonging to Little Zan WebContents at admission");
  Check(!ShouldLittleZanObserveDownloadItem(false, true, true),
        "rejects null DownloadItem");
  Check(!ShouldLittleZanObserveDownloadItem(true, false, true),
        "rejects when Little Zan has no live WebContents");
  Check(!ShouldLittleZanObserveDownloadItem(true, true, false),
        "rejects download belonging to main window or another profile/Little Zan");
}

void TestFeedbackRoutingAndSuppression() {
  const auto healthy = HealthyActiveWindow();
  Check(ResolveLittleZanDownloadFeedback(healthy) ==
            LittleZanDownloadFeedbackAction::kShowInLittleZan,
        "healthy active Little Zan shows download feedback");

  {
    auto inactive = healthy;
    inactive.widget_active = false;
    Check(ResolveLittleZanDownloadFeedback(inactive) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "inactive Little Zan suppresses feedback so main window owns single display");
  }
  {
    auto dying = healthy;
    dying.pending_auto_close_for_download = true;
    Check(ResolveLittleZanDownloadFeedback(dying) ==
              LittleZanDownloadFeedbackAction::kHandoffToMainWindow,
          "active empty direct-download window pending auto-close hands off to main window");
  }
  {
    auto dying_inactive = healthy;
    dying_inactive.widget_active = false;
    dying_inactive.pending_auto_close_for_download = true;
    Check(ResolveLittleZanDownloadFeedback(dying_inactive) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "inactive pending auto-close suppresses to avoid duplicate main window toast");
  }
  {
    auto no_wc = healthy;
    no_wc.has_contents = false;
    Check(ResolveLittleZanDownloadFeedback(no_wc) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "missing WebContents suppresses feedback");
  }
  {
    auto no_widget = healthy;
    no_widget.widget_alive = false;
    Check(ResolveLittleZanDownloadFeedback(no_widget) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "missing widget suppresses feedback");
  }
  {
    auto closed = healthy;
    closed.widget_closed = true;
    Check(ResolveLittleZanDownloadFeedback(closed) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "closed widget suppresses feedback");
  }
  {
    auto minimized = healthy;
    minimized.widget_minimized = true;
    Check(ResolveLittleZanDownloadFeedback(minimized) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "minimized Little Zan suppresses feedback");
  }
  {
    auto before_unload = healthy;
    before_unload.before_unload = true;
    Check(ResolveLittleZanDownloadFeedback(before_unload) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "beforeunload in flight suppresses feedback");
  }
  {
    auto discard = healthy;
    discard.discard = true;
    Check(ResolveLittleZanDownloadFeedback(discard) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "discarding window suppresses feedback");
  }
  {
    auto shrinking = healthy;
    shrinking.shrinking = true;
    Check(ResolveLittleZanDownloadFeedback(shrinking) ==
              LittleZanDownloadFeedbackAction::kSuppress,
          "macOS shrink-dismissing window suppresses feedback");
  }
}

void TestHandoffCrossProfileGuard() {
  // 1. Same Profile actively displayed on visible, non-minimized host: accept.
  const auto active_same_profile = HealthyHandoffCandidate();
  Check(CanHandoffLittleZanToastToBrowser(active_same_profile),
        "accepts same-profile visible host whose active sidebar browser matches");

  // 2. Profile A host currently showing Profile B in ZanWindowGroup: reject at
  // candidate selection so Profile A's filename/reason never leaks onto B.
  auto host_a_showing_b = active_same_profile;
  host_a_showing_b.sidebar_active_browser_matches = false;
  Check(!CanHandoffLittleZanToastToBrowser(host_a_showing_b),
        "rejects Profile A host currently displaying Profile B");

  // 3. Candidate selected while A was active, then switched A -> B while queued
  // in PostTask: execution-time re-check rejects before showing toast.
  auto queued_then_switched = active_same_profile;
  Check(CanHandoffLittleZanToastToBrowser(queued_then_switched),
        "candidate valid at selection time");
  queued_then_switched.sidebar_active_browser_matches = false;
  Check(!CanHandoffLittleZanToastToBrowser(queued_then_switched),
        "rejects at execution time after A->B switch in ZanWindowGroup");

  // Additional safety checks: minimized/closed/delete-scheduled/different profile.
  auto minimized = active_same_profile;
  minimized.window_visible_not_minimized = false;
  Check(!CanHandoffLittleZanToastToBrowser(minimized),
        "rejects minimized or hidden host window");

  auto deleting = active_same_profile;
  deleting.is_delete_scheduled = true;
  Check(!CanHandoffLittleZanToastToBrowser(deleting),
        "rejects delete-scheduled host window");

  auto wrong_profile = active_same_profile;
  wrong_profile.profile_matches = false;
  Check(!CanHandoffLittleZanToastToBrowser(wrong_profile),
        "rejects different profile host window");
}

void TestDownloadStartPlan() {
  const auto healthy = HealthyActiveWindow();
  Check(ResolveLittleZanDownloadStart(healthy, /*flight_widget_available=*/true,
                                      /*prefers_reduced_motion=*/false,
                                      /*is_rtl=*/false) ==
            LittleZanDownloadStartPlan{true, true, false},
        "LTR normal motion shows bottom-left dock and runs flight");
  Check(ResolveLittleZanDownloadStart(healthy, /*flight_widget_available=*/true,
                                      /*prefers_reduced_motion=*/false,
                                      /*is_rtl=*/true) ==
            LittleZanDownloadStartPlan{true, true, true},
        "RTL mirrors dock to bottom-right");
  Check(ResolveLittleZanDownloadStart(healthy, /*flight_widget_available=*/true,
                                      /*prefers_reduced_motion=*/true,
                                      /*is_rtl=*/false) ==
            LittleZanDownloadStartPlan{true, false, false},
        "reduced motion keeps dock button and skips parabolic flight");
  Check(ResolveLittleZanDownloadStart(healthy,
                                      /*flight_widget_available=*/false,
                                      /*prefers_reduced_motion=*/false,
                                      /*is_rtl=*/false) ==
            LittleZanDownloadStartPlan{false, false, false},
        "unavailable flight widget skips dock and flight");

  auto inactive = healthy;
  inactive.widget_active = false;
  Check(ResolveLittleZanDownloadStart(inactive, /*flight_widget_available=*/true,
                                      /*prefers_reduced_motion=*/false,
                                      /*is_rtl=*/false) ==
            LittleZanDownloadStartPlan{false, false, false},
        "inactive Little Zan never launches duplicate dock or flight");

  auto auto_closing = healthy;
  auto_closing.pending_auto_close_for_download = true;
  Check(ResolveLittleZanDownloadStart(auto_closing,
                                      /*flight_widget_available=*/true,
                                      /*prefers_reduced_motion=*/false,
                                      /*is_rtl=*/false) ==
            LittleZanDownloadStartPlan{false, false, false},
        "pending auto-close never launches dock or flight on dying widget");
}

void TestDockClickAction() {
  Check(ResolveLittleZanDockClickAction(true, true, true) ==
            LittleZanDockClickAction::kOpenSidebarDownloads,
        "opens sidebar Library -> Downloads when Invar sidebar is present");
  Check(ResolveLittleZanDockClickAction(true, true, false) ==
            LittleZanDockClickAction::kOpenDownloadsTabFallback,
        "falls back to chrome://downloads tab when Invar sidebar is absent");
  Check(ResolveLittleZanDockClickAction(false, true, true) ==
            LittleZanDockClickAction::kNone,
        "no-op when target browser could not be prepared");
  Check(ResolveLittleZanDockClickAction(true, false, true) ==
            LittleZanDockClickAction::kNone,
        "no-op when host window is unavailable");
}

void TestHostWindowDownloadFeedbackAndFlightArming() {
  Check(ShouldShowDownloadFeedbackInHostWindow(true, true, false),
        "active host window shows download feedback");
  Check(ShouldShowDownloadFeedbackInHostWindow(false, true, true),
        "active owned Peek on visible open host shows download feedback");
  Check(!ShouldShowDownloadFeedbackInHostWindow(false, true, false),
        "inactive host without active Peek suppresses download feedback");
  Check(!ShouldShowDownloadFeedbackInHostWindow(false, false, true),
        "closed or hidden host suppresses download feedback even if Peek active");

  // Asynchronous downloadFlight reply arming guard (P2-1):
  Check(ShouldRunHostDownloadFlight(true, true, true, false),
        "runs flight when host was armed at start and is still active");
  Check(ShouldRunHostDownloadFlight(true, false, true, true),
        "runs flight when host was armed at start via active owned Peek");
  Check(!ShouldRunHostDownloadFlight(false, true, true, false),
        "blocks duplicate flight when host was inactive at start and focused later");
  Check(!ShouldRunHostDownloadFlight(true, false, true, false),
        "blocks flight if host became inactive before reply arrived");
}

}  // namespace

int main() {
  TestOwnershipFilter();
  TestFeedbackRoutingAndSuppression();
  TestHandoffCrossProfileGuard();
  TestDownloadStartPlan();
  TestDockClickAction();
  TestHostWindowDownloadFeedbackAndFlightArming();
  std::printf("LITTLE_ZAN_DOWNLOAD_POLICY_TEST_OK\n");
  return 0;
}
