#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_EME_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_EME_POLICY_H_

#include <cstdint>
#include <string_view>

namespace zan {

// Pure browser-side policy for turning Chromium EME / CDM signals into
// `DrmTabController::OnEmePlaybackFailure(navigation_serial)` triggers.
//
// Kept header-only and free of Chromium headers so standard C++20 unit tests
// can exercise every branch directly.

// Short grace window for signals that can legitimately precede an immediate
// fallback or player swap (CDM creation failure followed by a software-secure
// fallback, `<video>` teardown on rapid track skip, or a background-tab
// failure re-evaluated when the tab becomes visible). Cancelled immediately
// on succeeding CDM creation, healthy EME playback, cross-document/path
// navigation, tab hide, detach, or destroy.
inline constexpr int kDrmEmeDeferredFailureMs = 1000;

enum class DrmEmeEventKind {
  kCdmCreationResult,
  kPipelineError,
  kWaitingForKeyStalled,
  kWaitingForKeyTeardown,
  kPlaybackHealthy,
};

enum class DrmEmeSignalDecision {
  kIgnore,
  kReportNow,
  kDeferFailure,
  kDeferUntilShown,
  kCancelDeferred,
};

struct DrmEmePolicyInput {
  DrmEmeEventKind kind = DrmEmeEventKind::kCdmCreationResult;
  uint64_t signal_serial = 0;
  uint64_t current_serial = 0;
  bool tab_shown = false;
  std::string_view key_system;
  int status_code = 0;
  bool cdm_created = false;
  bool has_waiting_for_key = false;
  // Note: `has_ever_played` is intentionally excluded. `HTMLMediaElement::play`
  // calls `SetHasPlayed()` as soon as HAVE_METADATA arrives (before keys or
  // frame decode), so only `has_reached_have_enough` and `has_first_frame`
  // prove real decrypted playback progress.
  bool has_reached_have_enough = false;
  bool has_first_frame = false;
};

namespace drm_eme_detail {

inline constexpr char AsciiLowerChar(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

inline constexpr bool AsciiEqualsIgnoreCase(std::string_view a,
                                            std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (AsciiLowerChar(a[i]) != AsciiLowerChar(b[i])) {
      return false;
    }
  }
  return true;
}

}  // namespace drm_eme_detail

// ClearKey is handled natively by Chromium and never benefits from a system
// DRM container.
inline constexpr bool IsClearKeySystem(std::string_view key_system) {
  return drm_eme_detail::AsciiEqualsIgnoreCase(key_system, "org.w3.clearkey") ||
         drm_eme_detail::AsciiEqualsIgnoreCase(key_system,
                                               "webkit-org.w3.clearkey");
}

// Matches `media::CreateCdmStatus` (media/base/cdm_factory.h):
//   0  = kSuccess
//   2  = kCdmCreationAborted (navigation / teardown abort)
//   14 = kNotAllowedOnUniqueOrigin (sandboxed / opaque origin)
// All other positive statuses indicate a real CDM creation failure.
inline constexpr bool IsActionableCdmCreationFailureStatus(int status_code) {
  return status_code > 0 && status_code != 2 && status_code != 14;
}

// Matches `media::PipelineStatusCodes` (media/base/pipeline_status.h):
// Allowlist errors that represent decode, decrypt, init, render, unsupported
// stream/decoder, external DRM renderer, or remote media crash failures while
// excluding transient/network/abort/OOM/hardware-reset statuses.
inline constexpr bool IsActionableEmePipelineErrorStatus(int status_code) {
  switch (status_code) {
    case 3:   // PIPELINE_ERROR_DECODE
    case 6:   // PIPELINE_ERROR_INITIALIZATION_FAILED
    case 8:   // PIPELINE_ERROR_COULD_NOT_RENDER
    case 14:  // DEMUXER_ERROR_NO_SUPPORTED_STREAMS
    case 15:  // DECODER_ERROR_NOT_SUPPORTED
    case 17:  // CHUNK_DEMUXER_ERROR_EOS_STATUS_DECODE_ERROR
    case 21:  // PIPELINE_ERROR_EXTERNAL_RENDERER_FAILED
    case 24:  // PIPELINE_ERROR_DISCONNECTED
      return true;
    default:
      return false;
  }
}

inline constexpr bool HasDecodedPlaybackProgress(const DrmEmePolicyInput& in) {
  return in.has_reached_have_enough || in.has_first_frame;
}

inline constexpr bool QualifiesWaitingForKeyFailure(
    const DrmEmePolicyInput& in) {
  return in.has_waiting_for_key && !HasDecodedPlaybackProgress(in);
}

// Cross-document navigations, same-document path changes (e.g. SPA moving
// from `/watch` to `/`), and same-path media scope changes (e.g. YouTube SPA
// switching `/watch?v=A` to `/watch?v=B`) invalidate the previous player's EME
// signal serial. Only same-document updates that keep both origin+path and
// protected media scope (e.g. `replaceState` adding `&t=10s` on the same
// video) preserve the serial so an in-flight player's signals are not dropped.
inline constexpr bool ShouldResetDrmEmeSerialOnNavigation(
    bool is_same_document,
    std::string_view prev_origin_and_path,
    std::string_view next_origin_and_path,
    std::string_view prev_media_scope,
    std::string_view next_media_scope) {
  return !is_same_document || prev_origin_and_path != next_origin_and_path ||
         prev_media_scope != next_media_scope;
}

inline constexpr DrmEmeSignalDecision EvaluateDrmEmeSignal(
    const DrmEmePolicyInput& in) {
  if (in.signal_serial == 0 || in.signal_serial != in.current_serial) {
    return DrmEmeSignalDecision::kIgnore;
  }
  if (!in.key_system.empty() && IsClearKeySystem(in.key_system)) {
    return DrmEmeSignalDecision::kIgnore;
  }
  switch (in.kind) {
    case DrmEmeEventKind::kPlaybackHealthy:
      return DrmEmeSignalDecision::kCancelDeferred;
    case DrmEmeEventKind::kCdmCreationResult:
      if (in.key_system.empty()) {
        return DrmEmeSignalDecision::kIgnore;
      }
      if (in.cdm_created || in.status_code == 0) {
        return DrmEmeSignalDecision::kCancelDeferred;
      }
      if (!IsActionableCdmCreationFailureStatus(in.status_code)) {
        return DrmEmeSignalDecision::kIgnore;
      }
      return in.tab_shown ? DrmEmeSignalDecision::kDeferFailure
                          : DrmEmeSignalDecision::kDeferUntilShown;
    case DrmEmeEventKind::kPipelineError:
      if (!IsActionableEmePipelineErrorStatus(in.status_code)) {
        return DrmEmeSignalDecision::kIgnore;
      }
      // Do not trigger DRM handoff on a mid-playback GPU/media service crash
      // after the player was already decoding healthy frames.
      if (in.status_code == 24 && HasDecodedPlaybackProgress(in)) {
        return DrmEmeSignalDecision::kIgnore;
      }
      return in.tab_shown ? DrmEmeSignalDecision::kReportNow
                          : DrmEmeSignalDecision::kDeferUntilShown;
    case DrmEmeEventKind::kWaitingForKeyStalled:
      if (!QualifiesWaitingForKeyFailure(in)) {
        return DrmEmeSignalDecision::kIgnore;
      }
      return in.tab_shown ? DrmEmeSignalDecision::kReportNow
                          : DrmEmeSignalDecision::kDeferUntilShown;
    case DrmEmeEventKind::kWaitingForKeyTeardown:
      if (!QualifiesWaitingForKeyFailure(in)) {
        return DrmEmeSignalDecision::kIgnore;
      }
      return in.tab_shown ? DrmEmeSignalDecision::kDeferFailure
                          : DrmEmeSignalDecision::kDeferUntilShown;
  }
  return DrmEmeSignalDecision::kIgnore;
}

// Tracks pending deferred EME failures (active timer and hidden-tab latch)
// for `ZanDrmTabHelper`.
class DrmEmeDeferredFailureState {
 public:
  bool pending() const { return pending_; }
  uint64_t pending_serial() const { return pending_serial_; }
  uint64_t pending_while_hidden_serial() const {
    return pending_while_hidden_serial_;
  }

  // Arms a deferred failure for `serial`. Returns true iff the caller should
  // start the deferral timer (repeated failures for the same serial keep the
  // existing deadline so rapid retries cannot starve reporting).
  bool Arm(uint64_t serial) {
    if (serial == 0) {
      return false;
    }
    pending_while_hidden_serial_ = 0;
    if (pending_ && pending_serial_ == serial) {
      return false;
    }
    pending_ = true;
    pending_serial_ = serial;
    return true;
  }

  // Records an actionable failure observed while the tab is hidden (no timer
  // runs while hidden). Consumed when the tab becomes visible on the same
  // serial unless cancelled earlier by healthy playback, CDM success,
  // navigation, detach, or teardown.
  bool ArmWhileHidden(uint64_t serial) {
    if (serial == 0) {
      return false;
    }
    pending_while_hidden_serial_ = serial;
    return true;
  }

  // Moves an active deferred failure into the hidden-tab latch when the tab
  // becomes hidden so one-shot failures (CDM creation / teardown) are not lost
  // while the timer is stopped.
  bool StashPendingOnHidden() {
    if (!pending_) {
      return false;
    }
    pending_while_hidden_serial_ = pending_serial_;
    pending_ = false;
    pending_serial_ = 0;
    return true;
  }

  // Consumes a hidden-tab pending failure when the tab becomes visible.
  // Returns the serial to arm (or 0 if none / stale).
  uint64_t TakeHiddenOnShown(uint64_t current_serial) {
    const uint64_t serial = pending_while_hidden_serial_;
    pending_while_hidden_serial_ = 0;
    if (serial == 0 || serial != current_serial) {
      return 0;
    }
    return serial;
  }

  bool Cancel() {
    const bool had_any = pending_ || pending_while_hidden_serial_ != 0;
    pending_ = false;
    pending_serial_ = 0;
    pending_while_hidden_serial_ = 0;
    return had_any;
  }

  // Resolves the deferred failure when the timer fires. Always clears pending
  // state and returns the serial to report (or 0 if stale/hidden).
  uint64_t Fire(uint64_t current_serial, bool tab_shown) {
    const uint64_t serial = pending_ ? pending_serial_ : 0;
    pending_ = false;
    pending_serial_ = 0;
    pending_while_hidden_serial_ = 0;
    if (serial == 0 || !tab_shown || serial != current_serial) {
      return 0;
    }
    return serial;
  }

 private:
  bool pending_ = false;
  uint64_t pending_serial_ = 0;
  uint64_t pending_while_hidden_serial_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_EME_POLICY_H_
