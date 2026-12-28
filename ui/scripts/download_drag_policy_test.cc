#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>

#include "chrome/browser/ui/zan/zan_download_drag_policy.h"

namespace {

using namespace zan;

ZanDownloadDragMetadataFacts ValidMeta() {
  ZanDownloadDragMetadataFacts f;
  f.id = 42;
  f.state = ZanDownloadState::kComplete;
  f.is_transient = false;
  f.is_dangerous = false;
  f.is_insecure = false;
  f.file_externally_removed = false;
  f.hold = "";
  f.target_path = "/Users/lin/Downloads/report.pdf";
  return f;
}

ZanDownloadDragDiskProbe ValidProbe() {
  return {true, true, false};
}

ZanDownloadDragCallbackGuard GuardFor(uint64_t seq) {
  ZanDownloadDragCallbackGuard g;
  g.expected_gesture_seq = seq;
  g.expected_mount_gen = 3;
  g.current_mount_gen = 3;
  g.surface_active = true;
  g.expected_id = 42;
  g.expected_target_path = "/Users/lin/Downloads/report.pdf";
  return g;
}

void TestEligibleCompleteDownloadAllowed() {
  const auto meta_d = EvaluateDownloadFileDragMetadata(ValidMeta());
  assert(meta_d.allowed);
  assert(meta_d.reason == ZanDownloadDragRejectReason::kAllowed);

  const auto probe_d = EvaluateDownloadFileDragDiskProbe(ValidProbe());
  assert(probe_d.allowed);
  assert(probe_d.reason == ZanDownloadDragRejectReason::kAllowed);

  DownloadDragPointerTracker tracker;
  const uint64_t seq = tracker.OnLeftPress();
  assert(seq > 0 && tracker.left_pressed() && tracker.ActiveGestureSeq() == seq);

  const auto commit_d = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq), tracker, ValidProbe(), ValidMeta());
  assert(commit_d.allowed);
  assert(commit_d.reason == ZanDownloadDragRejectReason::kAllowed);

  auto win_meta = ValidMeta();
  win_meta.target_path = "C:\\Users\\lin\\Downloads\\report.pdf";
  auto win_guard = GuardFor(seq);
  win_guard.expected_target_path = win_meta.target_path;
  const auto win_d = ShouldCommitDownloadDragAfterProbe(
      win_guard, tracker, ValidProbe(), win_meta);
  assert(win_d.allowed);
  assert(win_d.reason == ZanDownloadDragRejectReason::kAllowed);
}

void TestInvalidIdAndTransientRejected() {
  auto zero_id = ValidMeta();
  zero_id.id = 0;
  const auto d1 = EvaluateDownloadFileDragMetadata(zero_id);
  assert(!d1.allowed);
  assert(d1.reason == ZanDownloadDragRejectReason::kInvalidId);

  auto transient = ValidMeta();
  transient.is_transient = true;
  const auto d2 = EvaluateDownloadFileDragMetadata(transient);
  assert(!d2.allowed);
  assert(d2.reason == ZanDownloadDragRejectReason::kInvalidId);
}

void TestNonCompleteStatesRejected() {
  for (ZanDownloadState st : {ZanDownloadState::kInProgress,
                              ZanDownloadState::kInterrupted,
                              ZanDownloadState::kCancelled}) {
    auto f = ValidMeta();
    f.state = st;
    const auto d = EvaluateDownloadFileDragMetadata(f);
    assert(!d.allowed);
    assert(d.reason == ZanDownloadDragRejectReason::kNotComplete);
  }
}

void TestDangerousInsecureAndHeldRejected() {
  auto dangerous = ValidMeta();
  dangerous.is_dangerous = true;
  const auto d1 = EvaluateDownloadFileDragMetadata(dangerous);
  assert(!d1.allowed);
  assert(d1.reason == ZanDownloadDragRejectReason::kDangerousOrHeld);

  auto insecure = ValidMeta();
  insecure.is_insecure = true;
  const auto d2 = EvaluateDownloadFileDragMetadata(insecure);
  assert(!d2.allowed);
  assert(d2.reason == ZanDownloadDragRejectReason::kDangerousOrHeld);

  for (const char* hold : {"keep", "review", "blocked"}) {
    auto held = ValidMeta();
    held.hold = hold;
    const auto d3 = EvaluateDownloadFileDragMetadata(held);
    assert(!d3.allowed);
    assert(d3.reason == ZanDownloadDragRejectReason::kDangerousOrHeld);
  }
}

void TestDanglingMovedDeletedDirectoryAndNonRegularFilesRejected() {
  auto removed = ValidMeta();
  removed.file_externally_removed = true;
  const auto d1 = EvaluateDownloadFileDragMetadata(removed);
  assert(!d1.allowed);
  assert(d1.reason == ZanDownloadDragRejectReason::kExternallyRemoved);

  // Empty target path must be rejected in Stage 1 without any disk IO.
  auto empty_meta = ValidMeta();
  empty_meta.target_path = "";
  const auto d2 = EvaluateDownloadFileDragMetadata(empty_meta);
  assert(!d2.allowed);
  assert(d2.reason == ZanDownloadDragRejectReason::kEmptyPath);

  std::string huge(kZanDownloadDragMaxPathBytes + 1u, 'a');
  auto too_long = ValidMeta();
  too_long.target_path = huge;
  const auto d3 = EvaluateDownloadFileDragMetadata(too_long);
  assert(!d3.allowed);
  assert(d3.reason == ZanDownloadDragRejectReason::kPathTooLong);

  // Deleted or moved file / dangling symlink / dangling reparse point.
  const auto d4 = EvaluateDownloadFileDragDiskProbe({false, false, false});
  assert(!d4.allowed);
  assert(d4.reason == ZanDownloadDragRejectReason::kFileMissingOnDisk);

  // Directory rejected.
  const auto d5 = EvaluateDownloadFileDragDiskProbe({true, false, true});
  assert(!d5.allowed);
  assert(d5.reason == ZanDownloadDragRejectReason::kIsDirectory);

  // Non-regular special file (FIFO, socket, pipe, char/block device) rejected.
  const auto d6 = EvaluateDownloadFileDragDiskProbe({true, false, false});
  assert(!d6.allowed);
  assert(d6.reason == ZanDownloadDragRejectReason::kNotRegularFile);
}

// Regression test for R3->R4 causal chain:
// Drag A (OnLeftPress -> seq_a) -> slow disk probe in flight ->
// Release A (OnReleaseOrCancel) -> Press B (OnLeftPress, zero RPC sent) ->
// Slow probe A returns: must be rejected with kStaleGesture so A never steals
// capture from press B.
void TestSlowProbeACannotHijackSilentPressBOrReleasedState() {
  DownloadDragPointerTracker tracker;
  assert(!tracker.left_pressed() && tracker.ActiveGestureSeq() == 0);

  // Gesture A starts and dispatches slow disk probe capturing seq_a.
  const uint64_t seq_a = tracker.OnLeftPress();
  assert(seq_a > 0 && tracker.ActiveGestureSeq() == seq_a);

  // User releases A: probe A returning while released must be rejected.
  tracker.OnReleaseOrCancel();
  assert(!tracker.left_pressed() && tracker.ActiveGestureSeq() == 0);
  const auto while_released = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq_a), tracker, ValidProbe(), ValidMeta());
  assert(!while_released.allowed);
  assert(while_released.reason == ZanDownloadDragRejectReason::kStaleGesture);

  // User presses B (still < 5 DIP, ZERO RPCs sent): seq_b != seq_a.
  const uint64_t seq_b = tracker.OnLeftPress();
  assert(seq_b > seq_a && tracker.left_pressed() &&
         tracker.ActiveGestureSeq() == seq_b);

  // Delayed slow-disk callback for A arrives while B is held: MUST reject!
  const auto hijack_attempt = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq_a), tracker, ValidProbe(), ValidMeta());
  assert(!hijack_attempt.allowed);
  assert(hijack_attempt.reason == ZanDownloadDragRejectReason::kStaleGesture);

  // Meanwhile, a probe belonging to B itself is allowed while B stays held.
  const auto b_ok = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq_b), tracker, ValidProbe(), ValidMeta());
  assert(b_ok.allowed);

  // Capture lost / blur / right-click / window resign key calls OnReleaseOrCancel.
  tracker.OnReleaseOrCancel();
  assert(!tracker.left_pressed() && tracker.ActiveGestureSeq() == 0);
  const auto after_cancel = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq_b), tracker, ValidProbe(), ValidMeta());
  assert(!after_cancel.allowed);
  assert(after_cancel.reason == ZanDownloadDragRejectReason::kStaleGesture);
}

void TestCaptureLostWithoutMouseUpRejectsSlowProbeEvenWhilePhysicallyHeld() {
  // Windows Views delivers capture loss directly to OnMouseCaptureLost() (not
  // OnMouseEvent(kMouseCaptureChanged)), and no mouseUp or new mouseDown
  // arrives if the user keeps the physical left button held after capture is
  // stolen. OnMouseCaptureLost() / OnBlur() unconditionally call
  // OnReleaseOrCancel(), so the in-flight slow-disk probe MUST be rejected.
  DownloadDragPointerTracker tracker;
  const uint64_t seq = tracker.OnLeftPress();
  assert(seq != 0 && tracker.left_pressed() &&
         tracker.ActiveGestureSeq() == seq);

  // Capture lost (no mouseUp, no new mouseDown; physical button still held):
  tracker.OnReleaseOrCancel();
  assert(!tracker.left_pressed() && tracker.ActiveGestureSeq() == 0);

  const auto delayed_after_capture_lost = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq), tracker, ValidProbe(), ValidMeta());
  assert(!delayed_after_capture_lost.allowed);
  assert(delayed_after_capture_lost.reason ==
         ZanDownloadDragRejectReason::kStaleGesture);
}

void TestStaleMountDetachedSurfaceAndMutatedTargetRejected() {
  DownloadDragPointerTracker tracker;
  const uint64_t seq = tracker.OnLeftPress();

  auto zero_seq = GuardFor(0);
  const auto d1 = ShouldCommitDownloadDragAfterProbe(
      zero_seq, tracker, ValidProbe(), ValidMeta());
  assert(!d1.allowed);
  assert(d1.reason == ZanDownloadDragRejectReason::kStaleGesture);

  auto stale_mount = GuardFor(seq);
  stale_mount.current_mount_gen = 4;
  const auto d2 = ShouldCommitDownloadDragAfterProbe(
      stale_mount, tracker, ValidProbe(), ValidMeta());
  assert(!d2.allowed);
  assert(d2.reason == ZanDownloadDragRejectReason::kStaleGesture);

  auto detached = GuardFor(seq);
  detached.surface_active = false;
  const auto d3 = ShouldCommitDownloadDragAfterProbe(
      detached, tracker, ValidProbe(), ValidMeta());
  assert(!d3.allowed);
  assert(d3.reason == ZanDownloadDragRejectReason::kStaleGesture);

  auto moved_meta = ValidMeta();
  moved_meta.target_path = "/Users/lin/Downloads/other.pdf";
  const auto d4 = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq), tracker, ValidProbe(), moved_meta);
  assert(!d4.allowed);
  assert(d4.reason == ZanDownloadDragRejectReason::kTargetChanged);

  auto missing_item = ZanDownloadDragMetadataFacts{};
  const auto d5 = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq), tracker, ValidProbe(), missing_item);
  assert(!d5.allowed);
  assert(d5.reason == ZanDownloadDragRejectReason::kTargetChanged);

  auto removed_meta = ValidMeta();
  removed_meta.file_externally_removed = true;
  const auto d6 = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq), tracker, ValidProbe(), removed_meta);
  assert(!d6.allowed);
  assert(d6.reason == ZanDownloadDragRejectReason::kExternallyRemoved);

  auto dangerous_meta = ValidMeta();
  dangerous_meta.is_dangerous = true;
  const auto d7 = ShouldCommitDownloadDragAfterProbe(
      GuardFor(seq), tracker, ValidProbe(), dangerous_meta);
  assert(!d7.allowed);
  assert(d7.reason == ZanDownloadDragRejectReason::kDangerousOrHeld);
}

}  // namespace

int main() {
  TestEligibleCompleteDownloadAllowed();
  TestInvalidIdAndTransientRejected();
  TestNonCompleteStatesRejected();
  TestDangerousInsecureAndHeldRejected();
  TestDanglingMovedDeletedDirectoryAndNonRegularFilesRejected();
  TestSlowProbeACannotHijackSilentPressBOrReleasedState();
  TestCaptureLostWithoutMouseUpRejectsSlowProbeEvenWhilePhysicallyHeld();
  TestStaleMountDetachedSurfaceAndMutatedTargetRejected();
  std::cout << "download_drag_policy_test: PASS\n";
  return 0;
}
