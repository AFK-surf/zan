#include <cassert>

#include "chrome/browser/ui/zan/zan_default_browser_policy.h"

int main() {
  using zan::ClassifyDefaultBrowserState;
  using zan::ClassifyWinDefaultBrowserProgIds;
  using zan::DefaultBrowserHostState;
  using zan::DefaultBrowserProbeResult;
  using zan::DefaultBrowserSetStartKind;
  using zan::DefaultBrowserState;
  using zan::DefaultBrowserStateToWire;
  using zan::IsValidDefaultBrowserStateWire;
  using zan::IsValidZanWinUrlAssociations;
  using zan::ResolveSetDefaultBrowserOutcome;
  using zan::ResolveWinDefaultBrowserRegistration;
  using zan::ShouldAcceptDefaultBrowserCheckReply;
  using zan::ShouldRefreshDefaultBrowserOnOverlayIntent;
  using zan::WinDefaultBrowserRegistration;
  using zan::WinProtocolAssociationProbe;

  // 1. State classification & wire format.
  assert(ClassifyDefaultBrowserState(DefaultBrowserProbeResult::kIsDefault, true) ==
         DefaultBrowserState::kDefault);
  assert(ClassifyDefaultBrowserState(DefaultBrowserProbeResult::kNotDefault, true) ==
         DefaultBrowserState::kNotDefault);
  assert(ClassifyDefaultBrowserState(
             DefaultBrowserProbeResult::kOtherModeIsDefault, true) ==
         DefaultBrowserState::kNotDefault);
  assert(ClassifyDefaultBrowserState(DefaultBrowserProbeResult::kUnknown, true) ==
         DefaultBrowserState::kUnknown);

  assert(ClassifyDefaultBrowserState(DefaultBrowserProbeResult::kIsDefault, false) ==
         DefaultBrowserState::kUnavailable);
  assert(ClassifyDefaultBrowserState(DefaultBrowserProbeResult::kNotDefault, false) ==
         DefaultBrowserState::kUnavailable);
  assert(ClassifyDefaultBrowserState(DefaultBrowserProbeResult::kUnknown, false) ==
         DefaultBrowserState::kUnavailable);

  assert(DefaultBrowserStateToWire(DefaultBrowserState::kDefault) == "default");
  assert(DefaultBrowserStateToWire(DefaultBrowserState::kNotDefault) ==
         "not_default");
  assert(DefaultBrowserStateToWire(DefaultBrowserState::kUnavailable) ==
         "unavailable");
  assert(DefaultBrowserStateToWire(DefaultBrowserState::kUnknown).empty());

  assert(IsValidDefaultBrowserStateWire("default"));
  assert(IsValidDefaultBrowserStateWire("not_default"));
  assert(IsValidDefaultBrowserStateWire("unavailable"));
  assert(!IsValidDefaultBrowserStateWire(""));
  assert(!IsValidDefaultBrowserStateWire("unknown"));

  assert(ShouldRefreshDefaultBrowserOnOverlayIntent("settings"));
  assert(!ShouldRefreshDefaultBrowserOnOverlayIntent("command"));
  assert(!ShouldRefreshDefaultBrowserOnOverlayIntent("navigate"));
  assert(!ShouldRefreshDefaultBrowserOnOverlayIntent(""));

  assert(ShouldAcceptDefaultBrowserCheckReply(3, 3, false));
  assert(!ShouldAcceptDefaultBrowserCheckReply(0, 0, false));
  assert(!ShouldAcceptDefaultBrowserCheckReply(2, 3, false));
  assert(!ShouldAcceptDefaultBrowserCheckReply(3, 3, true));

  // 2. Windows installer identity (`Zan` / `ZanHTML`): both protocols on Zan,
  //    split handlers, another Chromium install, COM failure, and unregistered.
  assert(ResolveWinDefaultBrowserRegistration(true, false) ==
         WinDefaultBrowserRegistration::kPerUser);
  assert(ResolveWinDefaultBrowserRegistration(false, true) ==
         WinDefaultBrowserRegistration::kPerMachine);
  assert(ResolveWinDefaultBrowserRegistration(true, true) ==
         WinDefaultBrowserRegistration::kPerUser);
  assert(ResolveWinDefaultBrowserRegistration(false, false) ==
         WinDefaultBrowserRegistration::kUnregistered);

  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ZanHTML",
             .https_ok = true,
             .https_prog_id = L"ZanHTML",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kIsDefault);
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"zanhtml",
             .https_ok = true,
             .https_prog_id = L"ZANHTML",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kIsDefault);
  // Split handlers: only one protocol on Zan.
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ZanHTML",
             .https_ok = true,
             .https_prog_id = L"MSEdgeHTM",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kNotDefault);
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ChromeHTML",
             .https_ok = true,
             .https_prog_id = L"ZanHTML",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kNotDefault);
  // Another Chromium install must never match ZanHTML.
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ChromiumHTM",
             .https_ok = true,
             .https_prog_id = L"ChromiumHTM",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kNotDefault);
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ChromiumHTM.ABC123",
             .https_ok = true,
             .https_prog_id = L"ChromiumHTM.ABC123",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kNotDefault);
  // Hive URLAssociations validation: stale HKCU ChromiumHTM must fail so valid
  // HKLM ZanHTML is selected instead, and split registrations are rejected.
  assert(IsValidZanWinUrlAssociations(L"ZanHTML", L"ZanHTML"));
  assert(IsValidZanWinUrlAssociations(L"zanhtml", L"ZANHTML"));
  assert(!IsValidZanWinUrlAssociations(L"ChromiumHTM", L"ChromiumHTM"));
  assert(!IsValidZanWinUrlAssociations(L"ZanHTML", L"ChromiumHTM"));
  assert(!IsValidZanWinUrlAssociations(L"ChromiumHTM", L"ZanHTML"));
  assert(!IsValidZanWinUrlAssociations(L"", L"ZanHTML"));
  assert(ResolveWinDefaultBrowserRegistration(
             IsValidZanWinUrlAssociations(L"ChromiumHTM", L"ChromiumHTM"),
             IsValidZanWinUrlAssociations(L"ZanHTML", L"ZanHTML")) ==
         WinDefaultBrowserRegistration::kPerMachine);
  // Even if both registered and effective ProgIDs match a non-Zan ChromiumHTM
  // or diverge on one scheme, it must never report Zan as default.
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ChromiumHTM",
             .https_ok = true,
             .https_prog_id = L"ChromiumHTM",
             .expected_http_prog_id = L"ChromiumHTM",
             .expected_https_prog_id = L"ChromiumHTM",
         }) == DefaultBrowserProbeResult::kNotDefault);
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ZanHTML",
             .https_ok = true,
             .https_prog_id = L"ChromiumHTM",
             .expected_http_prog_id = L"ZanHTML",
             .expected_https_prog_id = L"ChromiumHTM",
         }) == DefaultBrowserProbeResult::kNotDefault);

  // Unregistered install or query failure.
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = true,
             .http_prog_id = L"ZanHTML",
             .https_ok = true,
             .https_prog_id = L"ZanHTML",
             .expected_http_prog_id = L"",
             .expected_https_prog_id = L"",
         }) == DefaultBrowserProbeResult::kNotDefault);
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = true,
             .http_ok = false,
             .http_prog_id = L"",
             .https_ok = true,
             .https_prog_id = L"ZanHTML",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kNotDefault);
  assert(ClassifyWinDefaultBrowserProgIds({
             .com_ready = false,
             .http_ok = false,
             .http_prog_id = L"",
             .https_ok = false,
             .https_prog_id = L"",
             .expected_http_prog_id = zan::kZanWinBrowserProgId,
             .expected_https_prog_id = zan::kZanWinBrowserProgId,
         }) == DefaultBrowserProbeResult::kUnknown);

  // 3. Direct set outcome resolver.
  {
    const auto out = ResolveSetDefaultBrowserOutcome(
        DefaultBrowserProbeResult::kIsDefault, true);
    assert(out.state == DefaultBrowserState::kDefault && out.ok &&
           out.is_default && out.error.empty());
  }
  {
    const auto out = ResolveSetDefaultBrowserOutcome(
        DefaultBrowserProbeResult::kNotDefault, true);
    assert(out.state == DefaultBrowserState::kNotDefault && out.ok &&
           !out.is_default && out.error.empty());
  }
  {
    const auto out = ResolveSetDefaultBrowserOutcome(
        DefaultBrowserProbeResult::kOtherModeIsDefault, true);
    assert(out.state == DefaultBrowserState::kNotDefault && out.ok &&
           !out.is_default && out.error.empty());
  }
  {
    const auto out = ResolveSetDefaultBrowserOutcome(
        DefaultBrowserProbeResult::kUnknown, true);
    assert(out.state == DefaultBrowserState::kUnknown && !out.ok &&
           !out.is_default && out.error == "default_browser_unknown");
  }
  {
    const auto out = ResolveSetDefaultBrowserOutcome(
        DefaultBrowserProbeResult::kIsDefault, false);
    assert(out.state == DefaultBrowserState::kUnavailable && !out.ok &&
           !out.is_default && out.error == "default_browser_not_allowed");
  }

  // 4. Multi-window A -> B, bounded timeout/cancellation recovery, retry, and
  //    late callback rejection by op_id.
  {
    DefaultBrowserHostState win_a;
    DefaultBrowserHostState win_b;
    const auto init_a = win_a.BeginCheck(true);
    assert(init_a.should_dispatch);
    assert(win_a.CompleteCheck(init_a.seq,
                               DefaultBrowserProbeResult::kNotDefault, true)
               .accepted);
    assert(win_a.cached_state == DefaultBrowserState::kNotDefault);

    // Window A starts set (op 1); duplicate click in A is rejected as busy.
    const auto set_a1 = win_a.BeginSet(true);
    assert(set_a1.kind == DefaultBrowserSetStartKind::kStarted &&
           set_a1.op_id == 1);
    const auto dup_a = win_a.BeginSet(true);
    assert(dup_a.kind == DefaultBrowserSetStartKind::kBusy &&
           dup_a.outcome.error == "busy");

    // Window B starts and completes its own set independently without locking A.
    const auto set_b1 = win_b.BeginSet(true);
    assert(set_b1.kind == DefaultBrowserSetStartKind::kStarted &&
           set_b1.op_id == 1);
    const auto done_b1 =
        win_b.CompleteSet(set_b1.op_id, DefaultBrowserProbeResult::kNotDefault,
                          true);
    assert(done_b1.accepted && done_b1.outcome.ok && !done_b1.outcome.is_default);

    // If A's worker callback is lost/cancelled, bounded timeout completes op 1
    // once, clears busy, keeps prior known state, requests a recheck, and
    // unlocks immediate retry (op 2).
    const auto timed_out_a1 = win_a.TimeoutSet(set_a1.op_id, true);
    assert(timed_out_a1.accepted && !timed_out_a1.outcome.ok &&
           timed_out_a1.outcome.error == "default_browser_unknown");
    assert(timed_out_a1.should_refresh);
    assert(win_a.cached_state == DefaultBrowserState::kNotDefault);

    // A late callback for timed-out op 1 is strictly ignored.
    const auto late_a1 = win_a.CompleteSet(
        set_a1.op_id, DefaultBrowserProbeResult::kIsDefault, true);
    assert(!late_a1.accepted);
    assert(win_a.cached_state == DefaultBrowserState::kNotDefault);

    // Retry on A succeeds with a fresh op_id (2), and op 1 late callback still
    // cannot complete op 2.
    const auto set_a2 = win_a.BeginSet(true);
    assert(set_a2.kind == DefaultBrowserSetStartKind::kStarted &&
           set_a2.op_id == 2);
    assert(!win_a
                .CompleteSet(set_a1.op_id, DefaultBrowserProbeResult::kNotDefault,
                             true)
                .accepted);
    const auto done_a2 = win_a.CompleteSet(
        set_a2.op_id, DefaultBrowserProbeResult::kIsDefault, true);
    assert(done_a2.accepted && done_a2.snapshot_dirty && done_a2.outcome.ok &&
           done_a2.outcome.is_default);
    assert(win_a.cached_state == DefaultBrowserState::kDefault);
  }

  // 5. macOS early-false & activation refresh racing an in-flight set:
  //    BeginCheck(true) while set is active queues refresh_pending_after_set
  //    instead of dropping it, so completion triggers a fresh probe.
  {
    DefaultBrowserHostState mac_win;
    const auto set_op = mac_win.BeginSet(true);
    assert(set_op.kind == DefaultBrowserSetStartKind::kStarted);

    // Activation arrives before set callback returns.
    const auto raced_check = mac_win.BeginCheck(true);
    assert(!raced_check.should_dispatch && !raced_check.snapshot_dirty);

    // Set callback returns early false (NSWorkspace returns before prompt choice).
    const auto early_done = mac_win.CompleteSet(
        set_op.op_id, DefaultBrowserProbeResult::kNotDefault, true);
    assert(early_done.accepted && early_done.outcome.ok &&
           !early_done.outcome.is_default && early_done.should_refresh);

    // Follow-up refresh picks up the user's acceptance.
    const auto followup = mac_win.BeginCheck(true);
    assert(followup.should_dispatch);
    const auto accepted = mac_win.CompleteCheck(
        followup.seq, DefaultBrowserProbeResult::kIsDefault, true);
    assert(accepted.accepted && accepted.snapshot_dirty);
    assert(mac_win.cached_state == DefaultBrowserState::kDefault);
  }

  // 6. P2 managed-policy race: denial invalidates outstanding checks and
  //    completion re-evaluates current policy so stale probes never restore UI.
  {
    // 6a. Denied via Refresh while an older allowed probe is still in flight.
    DefaultBrowserHostState s;
    const auto old_check = s.BeginCheck(true);
    assert(old_check.should_dispatch);

    const auto denied_refresh = s.BeginCheck(false);
    assert(!denied_refresh.should_dispatch && denied_refresh.snapshot_dirty);
    assert(s.cached_state == DefaultBrowserState::kUnavailable);

    // Even if a stale callback arrived while policy flipped back or stayed
    // false, old_check.seq was invalidated by BeginCheck(false).
    const auto stale_with_true = s.CompleteCheck(
        old_check.seq, DefaultBrowserProbeResult::kNotDefault, true);
    assert(!stale_with_true.accepted && !stale_with_true.snapshot_dirty);
    assert(s.cached_state == DefaultBrowserState::kUnavailable);

    const auto stale_with_false = s.CompleteCheck(
        old_check.seq, DefaultBrowserProbeResult::kNotDefault, false);
    assert(stale_with_false.accepted && !stale_with_false.snapshot_dirty);
    assert(s.cached_state == DefaultBrowserState::kUnavailable);
  }
  {
    // 6b. Denied via click (BeginSet(false)) while an older allowed probe is in
    //     flight, plus a started set completing after policy becomes disabled.
    DefaultBrowserHostState s;
    const auto old_check = s.BeginCheck(true);
    assert(old_check.should_dispatch);

    const auto denied_set = s.BeginSet(false);
    assert(denied_set.kind == DefaultBrowserSetStartKind::kDenied &&
           denied_set.snapshot_dirty && !denied_set.outcome.ok &&
           denied_set.outcome.error == "default_browser_not_allowed");
    assert(s.cached_state == DefaultBrowserState::kUnavailable);
    assert(!s.CompleteCheck(old_check.seq, DefaultBrowserProbeResult::kIsDefault,
                            true)
                .accepted);
    assert(s.cached_state == DefaultBrowserState::kUnavailable);

    // Policy re-enabled -> start set -> policy disabled before set completes.
    const auto set_op = s.BeginSet(true);
    assert(set_op.kind == DefaultBrowserSetStartKind::kStarted);
    const auto done_denied =
        s.CompleteSet(set_op.op_id, DefaultBrowserProbeResult::kIsDefault, false);
    assert(done_denied.accepted && !done_denied.outcome.ok &&
           done_denied.outcome.error == "default_browser_not_allowed" &&
           !done_denied.should_refresh);
    assert(s.cached_state == DefaultBrowserState::kUnavailable);
  }

  return 0;
}
