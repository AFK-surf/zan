// Pure C++20 unit tests for `zan_drm_eme_policy.h` (Wave 4B EME playback
// failure signal filtering and deferred teardown/CDM failure state machine).
// Simulates Windows's `windows.h` macro pollution (`min`/`max`) so any
// accidental `std::min`/`std::max` fails compilation on Linux/macOS too.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))

#include "chrome/browser/ui/zan/zan_drm_eme_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"

#undef min
#undef max

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::cerr << "FAIL line " << line << ": " << expr << "\n";
  }
}

#define EXPECT_TRUE(x) Expect(static_cast<bool>(x), #x, __LINE__)
#define EXPECT_FALSE(x) Expect(!static_cast<bool>(x), "!(" #x ")", __LINE__)
#define EXPECT_EQ(a, b) Expect((a) == (b), #a " == " #b, __LINE__)

using zan::DrmEmeDeferredFailureState;
using zan::DrmEmeEventKind;
using zan::DrmEmePolicyInput;
using zan::DrmEmeSignalDecision;
using zan::EvaluateDrmEmeSignal;
using zan::IsActionableCdmCreationFailureStatus;
using zan::IsActionableEmePipelineErrorStatus;
using zan::IsClearKeySystem;
using zan::ShouldResetDrmEmeSerialOnNavigation;

DrmEmePolicyInput BaseInput(DrmEmeEventKind kind) {
  DrmEmePolicyInput in;
  in.kind = kind;
  in.signal_serial = 7;
  in.current_serial = 7;
  in.tab_shown = true;
  in.key_system = "com.example.drm.alpha";
  return in;
}

void TestClearKeyFilter() {
  EXPECT_TRUE(IsClearKeySystem("org.w3.clearkey"));
  EXPECT_TRUE(IsClearKeySystem("ORG.W3.CLEARKEY"));
  EXPECT_TRUE(IsClearKeySystem("Org.W3.ClearKey"));
  EXPECT_TRUE(IsClearKeySystem("webkit-org.w3.clearkey"));
  EXPECT_TRUE(IsClearKeySystem("WEBKIT-ORG.W3.CLEARKEY"));

  EXPECT_FALSE(IsClearKeySystem(""));
  EXPECT_FALSE(IsClearKeySystem("org.w3.clearkey.extra"));
  EXPECT_FALSE(IsClearKeySystem("com.example.drm.alpha"));
  EXPECT_FALSE(IsClearKeySystem("com.microsoft.playready.recommendation"));
  EXPECT_FALSE(IsClearKeySystem("com.apple.fps"));
}

void TestCdmCreationStatusFilter() {
  // Non-actionable: negative, kSuccess (0), kCdmCreationAborted (2),
  // kNotAllowedOnUniqueOrigin (14).
  EXPECT_FALSE(IsActionableCdmCreationFailureStatus(-1));
  EXPECT_FALSE(IsActionableCdmCreationFailureStatus(0));
  EXPECT_FALSE(IsActionableCdmCreationFailureStatus(2));
  EXPECT_FALSE(IsActionableCdmCreationFailureStatus(14));

  // Actionable: real CDM creation / init / support / config / disconnect errors.
  for (int code : {1, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16, 17, 29}) {
    EXPECT_TRUE(IsActionableCdmCreationFailureStatus(code));
  }
}

void TestPipelineErrorStatusFilter() {
  const int actionable[] = {3, 6, 8, 14, 15, 17, 21, 24};
  for (int code = -2; code <= 30; ++code) {
    bool expected = false;
    for (int a : actionable) {
      if (code == a) {
        expected = true;
        break;
      }
    }
    EXPECT_EQ(IsActionableEmePipelineErrorStatus(code), expected);
  }
}

void TestSerialAndVisibilityGuards() {
  // Zero or mismatched serial is always ignored, even for healthy/CDM success.
  for (DrmEmeEventKind kind : {
           DrmEmeEventKind::kCdmCreationResult,
           DrmEmeEventKind::kPipelineError,
           DrmEmeEventKind::kWaitingForKeyStalled,
           DrmEmeEventKind::kWaitingForKeyTeardown,
           DrmEmeEventKind::kPlaybackHealthy,
       }) {
    DrmEmePolicyInput zero_serial = BaseInput(kind);
    zero_serial.signal_serial = 0;
    zero_serial.current_serial = 0;
    zero_serial.status_code = 10;
    zero_serial.has_waiting_for_key = true;
    EXPECT_EQ(EvaluateDrmEmeSignal(zero_serial), DrmEmeSignalDecision::kIgnore);

    DrmEmePolicyInput stale = BaseInput(kind);
    stale.signal_serial = 6;
    stale.current_serial = 7;
    stale.status_code = 15;
    stale.has_waiting_for_key = true;
    EXPECT_EQ(EvaluateDrmEmeSignal(stale), DrmEmeSignalDecision::kIgnore);
  }

  // Hidden tabs latch actionable failures until shown (no background prompt),
  // while still allowing healthy playback and succeeding CDM creation to cancel.
  for (DrmEmeEventKind kind : {
           DrmEmeEventKind::kCdmCreationResult,
           DrmEmeEventKind::kPipelineError,
           DrmEmeEventKind::kWaitingForKeyStalled,
           DrmEmeEventKind::kWaitingForKeyTeardown,
       }) {
    DrmEmePolicyInput hidden = BaseInput(kind);
    hidden.tab_shown = false;
    hidden.status_code = (kind == DrmEmeEventKind::kPipelineError) ? 15 : 10;
    hidden.has_waiting_for_key = true;
    EXPECT_EQ(EvaluateDrmEmeSignal(hidden),
              DrmEmeSignalDecision::kDeferUntilShown);
  }
  DrmEmePolicyInput healthy_hidden = BaseInput(DrmEmeEventKind::kPlaybackHealthy);
  healthy_hidden.tab_shown = false;
  EXPECT_EQ(EvaluateDrmEmeSignal(healthy_hidden),
            DrmEmeSignalDecision::kCancelDeferred);

  DrmEmePolicyInput cdm_ok_hidden = BaseInput(DrmEmeEventKind::kCdmCreationResult);
  cdm_ok_hidden.tab_shown = false;
  cdm_ok_hidden.cdm_created = true;
  cdm_ok_hidden.status_code = 0;
  EXPECT_EQ(EvaluateDrmEmeSignal(cdm_ok_hidden),
            DrmEmeSignalDecision::kCancelDeferred);
}

void TestCdmCreationDecisions() {
  DrmEmePolicyInput in = BaseInput(DrmEmeEventKind::kCdmCreationResult);
  in.status_code = 10;  // kCdmNotSupported
  in.cdm_created = false;
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kDeferFailure);

  // Succeeding CDM creation (either valid receiver or status==kSuccess)
  // cancels any pending deferred failure (e.g. hardware -> software fallback).
  DrmEmePolicyInput ok_by_status = BaseInput(DrmEmeEventKind::kCdmCreationResult);
  ok_by_status.status_code = 0;
  ok_by_status.cdm_created = false;
  EXPECT_EQ(EvaluateDrmEmeSignal(ok_by_status),
            DrmEmeSignalDecision::kCancelDeferred);

  DrmEmePolicyInput ok_by_receiver = BaseInput(DrmEmeEventKind::kCdmCreationResult);
  ok_by_receiver.status_code = 10;
  ok_by_receiver.cdm_created = true;
  EXPECT_EQ(EvaluateDrmEmeSignal(ok_by_receiver),
            DrmEmeSignalDecision::kCancelDeferred);

  // ClearKey CDM creation (even when succeeding) never cancels a real DRM
  // pending failure and never triggers a failure.
  ok_by_receiver.key_system = "org.w3.clearkey";
  EXPECT_EQ(EvaluateDrmEmeSignal(ok_by_receiver), DrmEmeSignalDecision::kIgnore);

  // Empty key_system is ignored for CreateCdm.
  in.key_system = "";
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);

  // ClearKey failure is ignored.
  in.key_system = "org.w3.clearkey";
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);

  // Aborted / unique origin / negative statuses are ignored.
  in.key_system = "com.example.drm.alpha";
  for (int code : {-1, 2, 14}) {
    in.status_code = code;
    EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);
  }
}

void TestPipelineErrorDecisions() {
  DrmEmePolicyInput in = BaseInput(DrmEmeEventKind::kPipelineError);
  in.status_code = 15;  // DECODER_ERROR_NOT_SUPPORTED
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kReportNow);

  // Empty key_system still reports (encrypted media failed before CDM attached).
  in.key_system = "";
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kReportNow);

  // ClearKey is ignored.
  in.key_system = "org.w3.clearkey";
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);

  // Network / abort / hardware-reset / OOM are ignored.
  in.key_system = "com.example.drm.alpha";
  for (int code : {0, 2, 5, 18, 23, 26}) {
    in.status_code = code;
    EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);
  }

  // PIPELINE_ERROR_DISCONNECTED (24) reports on startup failure, but is ignored
  // once healthy playback progress has already been reached (avoid switching a
  // healthy movie on a mid-playback GPU/media process crash).
  in.status_code = 24;
  in.has_reached_have_enough = false;
  in.has_first_frame = false;
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kReportNow);

  in.has_reached_have_enough = true;
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);
  in.has_reached_have_enough = false;

  in.has_first_frame = true;
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);

  // Non-disconnect errors (e.g. DECODER_ERROR_NOT_SUPPORTED during a
  // preview-to-encrypted transition) still report even after initial frames.
  in.status_code = 15;
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kReportNow);
}

void TestWaitingForKeyDecisions() {
  for (DrmEmeEventKind kind : {
           DrmEmeEventKind::kWaitingForKeyStalled,
           DrmEmeEventKind::kWaitingForKeyTeardown,
       }) {
    const DrmEmeSignalDecision expected =
        (kind == DrmEmeEventKind::kWaitingForKeyStalled)
            ? DrmEmeSignalDecision::kReportNow
            : DrmEmeSignalDecision::kDeferFailure;

    DrmEmePolicyInput in = BaseInput(kind);
    in.has_waiting_for_key = true;
    EXPECT_EQ(EvaluateDrmEmeSignal(in), expected);

    // Empty key_system also qualifies (e.g. requestMediaKeySystemAccess
    // rejected in JS, so no CDM attached and player stalled on waitingforkey).
    in.key_system = "";
    EXPECT_EQ(EvaluateDrmEmeSignal(in), expected);

    // ClearKey is excluded.
    in.key_system = "webkit-org.w3.clearkey";
    EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);

    // Missing waiting_for_key or real decoded playback progress disqualifies.
    in.key_system = "com.example.drm.alpha";
    in.has_waiting_for_key = false;
    EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);

    in.has_waiting_for_key = true;
    in.has_reached_have_enough = true;
    EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);
    in.has_reached_have_enough = false;

    in.has_first_frame = true;
    EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);
  }
}

void TestPlaybackHealthyDecision() {
  DrmEmePolicyInput in = BaseInput(DrmEmeEventKind::kPlaybackHealthy);
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kCancelDeferred);

  in.key_system = "";
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kCancelDeferred);

  // ClearKey playback does not cancel a pending real-DRM deferred failure.
  in.key_system = "org.w3.clearkey";
  EXPECT_EQ(EvaluateDrmEmeSignal(in), DrmEmeSignalDecision::kIgnore);
}

void TestNavigationSerialResetRule() {
  zan::DrmUrl yt_a;
  yt_a.scheme = "https";
  yt_a.host = "www.youtube.com";
  yt_a.path = "/watch";
  yt_a.query = "v=AAAAAAAAAAA";

  zan::DrmUrl yt_a_seek = yt_a;
  yt_a_seek.query = "v=AAAAAAAAAAA&t=10s";

  zan::DrmUrl yt_b = yt_a;
  yt_b.query = "v=BBBBBBBBBBB";

  zan::DrmUrl yt_home;
  yt_home.scheme = "https";
  yt_home.host = "www.youtube.com";
  yt_home.path = "/";

  const std::string scope_a = zan::ComputeProtectedMediaScope(yt_a);
  const std::string scope_a_seek = zan::ComputeProtectedMediaScope(yt_a_seek);
  const std::string scope_b = zan::ComputeProtectedMediaScope(yt_b);
  const std::string scope_home = zan::ComputeProtectedMediaScope(yt_home);
  EXPECT_EQ(scope_a, "youtube:video:AAAAAAAAAAA");
  EXPECT_EQ(scope_a_seek, scope_a);
  EXPECT_EQ(scope_b, "youtube:video:BBBBBBBBBBB");
  EXPECT_EQ(scope_home, "");

  // Cross-document navigations always reset serial, even on identical URL/scope.
  EXPECT_TRUE(ShouldResetDrmEmeSerialOnNavigation(
      false, "https://www.youtube.com//watch",
      "https://www.youtube.com//watch", scope_a, scope_a));
  // Same-document SPA path change resets serial (e.g. /watch -> / home).
  EXPECT_TRUE(ShouldResetDrmEmeSerialOnNavigation(
      true, "https://www.youtube.com//watch", "https://www.youtube.com//",
      scope_a, scope_home));
  // Same-document YouTube video switch (?v=A -> ?v=B) on the same /watch path
  // MUST reset serial so video A's teardown cannot prompt on video B.
  EXPECT_TRUE(ShouldResetDrmEmeSerialOnNavigation(
      true, "https://www.youtube.com//watch", "https://www.youtube.com//watch",
      scope_a, scope_b));
  // Same-document replaceState/query update on the SAME video (?v=A -> ?v=A&t=10s)
  // preserves serial so in-flight video stall/health signals are not dropped.
  EXPECT_FALSE(ShouldResetDrmEmeSerialOnNavigation(
      true, "https://www.youtube.com//watch", "https://www.youtube.com//watch",
      scope_a, scope_a_seek));

  // P1-B: Non-YouTube same-document query/hash updates (e.g. ?id=1 -> ?id=1&t=10,
  // stripping utm_source, Netflix ?trackId=a -> ?trackId=b, #/watch/1?t=3) must
  // also preserve EME serial so in-flight player signals are never dropped.
  zan::DrmUrl u1{"https://vid.example/play?id=1", "https", "vid.example", "/play", "id=1"};
  zan::DrmUrl u1_t{"https://vid.example/play?id=1&t=10", "https", "vid.example", "/play", "id=1&t=10"};
  zan::DrmUrl u1_utm{"https://vid.example/play?id=1&utm_source=x", "https", "vid.example", "/play", "id=1&utm_source=x"};
  zan::DrmUrl nf_a{"https://www.netflix.com/watch/1?trackId=a", "https", "www.netflix.com", "/watch/1", "trackId=a"};
  zan::DrmUrl nf_b{"https://www.netflix.com/watch/1?trackId=b", "https", "www.netflix.com", "/watch/1", "trackId=b"};
  EXPECT_FALSE(ShouldResetDrmEmeSerialOnNavigation(
      true, "https://vid.example//play", "https://vid.example//play",
      zan::ComputeProtectedMediaScope(u1), zan::ComputeProtectedMediaScope(u1_t)));
  EXPECT_FALSE(ShouldResetDrmEmeSerialOnNavigation(
      true, "https://vid.example//play", "https://vid.example//play",
      zan::ComputeProtectedMediaScope(u1_utm), zan::ComputeProtectedMediaScope(u1)));
  EXPECT_FALSE(ShouldResetDrmEmeSerialOnNavigation(
      true, "https://www.netflix.com//watch/1", "https://www.netflix.com//watch/1",
      zan::ComputeProtectedMediaScope(nf_a), zan::ComputeProtectedMediaScope(nf_b)));
}

void TestDeferredFailureStateMachine() {
  DrmEmeDeferredFailureState state;
  EXPECT_FALSE(state.pending());
  EXPECT_EQ(state.pending_serial(), 0u);
  EXPECT_EQ(state.pending_while_hidden_serial(), 0u);
  EXPECT_FALSE(state.Cancel());
  EXPECT_FALSE(state.Arm(0));
  EXPECT_FALSE(state.ArmWhileHidden(0));
  EXPECT_EQ(state.TakeHiddenOnShown(5), 0u);
  EXPECT_EQ(state.Fire(5, true), 0u);

  // Arm once for serial 5 -> starts timer; repeat for serial 5 does NOT restart
  // timer (prevents retry starvation).
  EXPECT_TRUE(state.Arm(5));
  EXPECT_TRUE(state.pending());
  EXPECT_EQ(state.pending_serial(), 5u);
  EXPECT_FALSE(state.Arm(5));

  // Firing with mismatched serial drops and clears state.
  EXPECT_EQ(state.Fire(6, true), 0u);
  EXPECT_FALSE(state.pending());

  // Re-arm and fire while hidden -> drops and clears state.
  EXPECT_TRUE(state.Arm(6));
  EXPECT_EQ(state.Fire(6, false), 0u);
  EXPECT_FALSE(state.pending());

  // Re-arm and fire while shown with matching serial -> reports once.
  EXPECT_TRUE(state.Arm(8));
  EXPECT_EQ(state.Fire(8, true), 8u);
  EXPECT_FALSE(state.pending());
  EXPECT_EQ(state.Fire(8, true), 0u);

  // Hidden-tab latch: ArmWhileHidden stores serial without arming timer;
  // TakeHiddenOnShown consumes it when serial matches, drops if stale, and
  // Cancel() clears it.
  EXPECT_TRUE(state.ArmWhileHidden(11));
  EXPECT_FALSE(state.pending());
  EXPECT_EQ(state.pending_while_hidden_serial(), 11u);
  EXPECT_EQ(state.TakeHiddenOnShown(12), 0u);
  EXPECT_EQ(state.pending_while_hidden_serial(), 0u);

  EXPECT_TRUE(state.ArmWhileHidden(12));
  EXPECT_EQ(state.TakeHiddenOnShown(12), 12u);
  EXPECT_EQ(state.pending_while_hidden_serial(), 0u);
  EXPECT_EQ(state.TakeHiddenOnShown(12), 0u);

  EXPECT_TRUE(state.ArmWhileHidden(13));
  EXPECT_TRUE(state.Cancel());
  EXPECT_EQ(state.pending_while_hidden_serial(), 0u);
  EXPECT_FALSE(state.Cancel());

  // StashPendingOnHidden moves an active deferred failure into the hidden
  // latch when a tab hides mid-grace-window, and returns false when idle.
  EXPECT_FALSE(state.StashPendingOnHidden());
  EXPECT_TRUE(state.Arm(14));
  EXPECT_TRUE(state.StashPendingOnHidden());
  EXPECT_FALSE(state.pending());
  EXPECT_EQ(state.pending_serial(), 0u);
  EXPECT_EQ(state.pending_while_hidden_serial(), 14u);
  EXPECT_EQ(state.TakeHiddenOnShown(14), 14u);
  EXPECT_EQ(state.pending_while_hidden_serial(), 0u);

  // Arm for serial 9, then newer serial 10 replaces and restarts timer.
  EXPECT_TRUE(state.Arm(9));
  EXPECT_TRUE(state.Arm(10));
  EXPECT_EQ(state.pending_serial(), 10u);
  EXPECT_TRUE(state.Cancel());
  EXPECT_FALSE(state.pending());
  EXPECT_FALSE(state.Cancel());
}

}  // namespace

int main() {
  TestClearKeyFilter();
  TestCdmCreationStatusFilter();
  TestPipelineErrorStatusFilter();
  TestSerialAndVisibilityGuards();
  TestCdmCreationDecisions();
  TestPipelineErrorDecisions();
  TestWaitingForKeyDecisions();
  TestPlaybackHealthyDecision();
  TestNavigationSerialResetRule();
  TestDeferredFailureStateMachine();

  if (g_failures != 0) {
    std::cerr << "drm_eme_policy_test: " << g_failures << " / " << g_checks
              << " checks failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "drm_eme_policy_test: " << g_checks << " checks passed\n";
  return EXIT_SUCCESS;
}
