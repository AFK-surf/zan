#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_DRAG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_DRAG_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "chrome/browser/ui/zan/zan_download_policy.h"

namespace zan {

inline constexpr int kZanDownloadDragPreviewSizeDip = 48;
inline constexpr size_t kZanDownloadDragMaxPathBytes = 4096;

enum class ZanDownloadDragRejectReason {
  kAllowed,
  kInvalidId,
  kNotComplete,
  kDangerousOrHeld,
  kExternallyRemoved,
  kEmptyPath,
  kPathTooLong,
  kFileMissingOnDisk,
  kIsDirectory,
  kNotRegularFile,
  kStaleGesture,
  kTargetChanged,
};

// Pure state machine fed directly by raw OS pointer/focus events so a slow
// background disk probe from gesture A can never hijack a subsequent press B
// (even when B has not crossed the drag threshold or sent any RPC yet).
class DownloadDragPointerTracker {
 public:
  uint64_t OnLeftPress() {
    ++seq_;
    left_pressed_ = true;
    return seq_;
  }

  void OnReleaseOrCancel() {
    ++seq_;
    left_pressed_ = false;
  }

  bool left_pressed() const { return left_pressed_; }

  uint64_t ActiveGestureSeq() const { return left_pressed_ ? seq_ : 0; }

 private:
  uint64_t seq_ = 0;
  bool left_pressed_ = false;
};

// Pure in-memory facts checked synchronously on the UI thread with zero disk IO.
struct ZanDownloadDragMetadataFacts {
  uint32_t id = 0;
  ZanDownloadState state = ZanDownloadState::kInProgress;
  bool is_transient = false;
  bool is_dangerous = false;
  bool is_insecure = false;
  bool file_externally_removed = false;
  std::string_view hold;
  // Strictly DownloadItem::GetTargetFilePath() (never falls back to GetFullPath).
  std::string_view target_path;
};

// Result of probing the resolved target path on a background MayBlock thread.
struct ZanDownloadDragDiskProbe {
  bool path_exists_on_disk = false;
  bool is_regular_file = false;
  bool is_directory = false;
};

// UI-thread callback guard capturing the gesture and mount identity when the
// background disk probe was dispatched.
struct ZanDownloadDragCallbackGuard {
  uint64_t expected_gesture_seq = 0;
  uint64_t expected_mount_gen = 0;
  uint64_t current_mount_gen = 0;
  bool surface_active = false;
  uint32_t expected_id = 0;
  std::string_view expected_target_path;
};

struct ZanDownloadDragDecision {
  bool allowed = false;
  ZanDownloadDragRejectReason reason = ZanDownloadDragRejectReason::kInvalidId;
};

// Stage 1 (UI thread, zero disk IO): validates download item state and target
// path metadata before scheduling any background filesystem probe.
inline ZanDownloadDragDecision EvaluateDownloadFileDragMetadata(
    const ZanDownloadDragMetadataFacts& facts) {
  if (facts.id == 0 || facts.is_transient) {
    return {false, ZanDownloadDragRejectReason::kInvalidId};
  }
  if (facts.state != ZanDownloadState::kComplete) {
    return {false, ZanDownloadDragRejectReason::kNotComplete};
  }
  if (facts.is_dangerous || facts.is_insecure || !facts.hold.empty()) {
    return {false, ZanDownloadDragRejectReason::kDangerousOrHeld};
  }
  if (facts.file_externally_removed) {
    return {false, ZanDownloadDragRejectReason::kExternallyRemoved};
  }
  if (facts.target_path.empty()) {
    return {false, ZanDownloadDragRejectReason::kEmptyPath};
  }
  if (facts.target_path.size() > kZanDownloadDragMaxPathBytes) {
    return {false, ZanDownloadDragRejectReason::kPathTooLong};
  }
  return {true, ZanDownloadDragRejectReason::kAllowed};
}

// Stage 2 (after background ThreadPool probe): requires an existing regular
// file; rejects missing/dangling links, directories, FIFOs, sockets, devices.
inline ZanDownloadDragDecision EvaluateDownloadFileDragDiskProbe(
    const ZanDownloadDragDiskProbe& probe) {
  if (!probe.path_exists_on_disk) {
    return {false, ZanDownloadDragRejectReason::kFileMissingOnDisk};
  }
  if (probe.is_directory) {
    return {false, ZanDownloadDragRejectReason::kIsDirectory};
  }
  if (!probe.is_regular_file) {
    return {false, ZanDownloadDragRejectReason::kNotRegularFile};
  }
  return {true, ZanDownloadDragRejectReason::kAllowed};
}

// Stage 3 (UI thread reply): verifies that the originating left-press gesture
// is still actively held, the mount is unchanged, the background probe
// confirmed a regular file, and the download item still matches target & state.
inline ZanDownloadDragDecision ShouldCommitDownloadDragAfterProbe(
    const ZanDownloadDragCallbackGuard& guard,
    const DownloadDragPointerTracker& tracker,
    const ZanDownloadDragDiskProbe& probe,
    const ZanDownloadDragMetadataFacts& current_facts) {
  if (guard.expected_gesture_seq == 0 || !tracker.left_pressed() ||
      guard.expected_gesture_seq != tracker.ActiveGestureSeq() ||
      guard.expected_mount_gen != guard.current_mount_gen ||
      !guard.surface_active) {
    return {false, ZanDownloadDragRejectReason::kStaleGesture};
  }
  const ZanDownloadDragDecision probe_decision =
      EvaluateDownloadFileDragDiskProbe(probe);
  if (!probe_decision.allowed) {
    return probe_decision;
  }
  if (guard.expected_id == 0 || guard.expected_target_path.empty() ||
      current_facts.id != guard.expected_id ||
      current_facts.target_path != guard.expected_target_path) {
    return {false, ZanDownloadDragRejectReason::kTargetChanged};
  }
  return EvaluateDownloadFileDragMetadata(current_facts);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_DRAG_POLICY_H_
