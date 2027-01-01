#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PERMISSION_PROMPT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PERMISSION_PROMPT_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace zan {

// Pure C++20 contract, security gate (S1-S8), and card placement policy for
// Zan's native GPU permission prompt (`kind = "permission_prompt"`).
// Zero Chromium header dependencies so it compiles cleanly offline with strict
// warnings and sanitizers.

inline constexpr uint32_t kPermissionPromptRemoteKindBit = 1u << 12;
inline constexpr uint32_t kPermissionPromptUiCapabilityBit = 1u << 28;

// Wire protocol constants (SSOT shared by C++ host and Pion UI).
namespace permission_prompt_wire {

inline constexpr std::string_view kSurfaceKind = "permission_prompt";

// C++ -> UI snapshot JSON field names.
inline constexpr std::string_view kPromptId = "promptId";
inline constexpr std::string_view kOrigin = "origin";
inline constexpr std::string_view kKind = "kind";
inline constexpr std::string_view kTitle = "title";
inline constexpr std::string_view kItems = "items";
inline constexpr std::string_view kAllowLabel = "allowLabel";
inline constexpr std::string_view kAllowOnceEnabled = "allowOnceEnabled";
inline constexpr std::string_view kAllowOnceLabel = "allowOnceLabel";
inline constexpr std::string_view kBlockLabel = "blockLabel";
inline constexpr std::string_view kAnchorEdge = "anchorEdge";
inline constexpr std::string_view kCardWidth = "cardWidth";
inline constexpr std::string_view kDark = "dark";
inline constexpr std::string_view kBackdrop = "backdrop";
inline constexpr std::string_view kReducedMotion = "reducedMotion";
inline constexpr std::string_view kCooldownActive = "cooldownActive";
inline constexpr std::string_view kDevices = "devices";
inline constexpr std::string_view kMicLevel = "micLevel";
inline constexpr std::string_view kCameraPreviewEnabled =
    "cameraPreviewEnabled";

// UI -> C++ RPC method and action field names.
inline constexpr std::string_view kActionMethod = "permissionPromptAction";
inline constexpr std::string_view kAction = "action";
inline constexpr std::string_view kActionAllow = "allow";
inline constexpr std::string_view kActionAllowOnce = "allow_once";
inline constexpr std::string_view kActionDeny = "deny";
inline constexpr std::string_view kActionDismiss = "dismiss";
inline constexpr std::string_view kDeviceSelectedMethod =
    "permissionPromptSelectDevice";
inline constexpr std::string_view kDeviceListToggledMethod =
    "permissionPromptDeviceListToggled";
inline constexpr std::string_view kPreviewToggledMethod =
    "permissionPromptPreviewToggled";

}  // namespace permission_prompt_wire

enum class PermissionRequestKind : uint8_t {
  kMic,
  kCamera,
  kNotifications,
  kLocation,
  kStorageAccess,
  kSmartCard,
  kExclusiveAccess,
  kEmbeddedPermission,
  kGeneric,
};

enum class PermissionPromptPresentation : uint8_t {
  kFallbackNative,
  kMic,
  kCamera,
  kCameraMic,
  kNotifications,
  kLocation,
  kStorageAccess,
  kGeneric,
  kMultiList,
};

enum class PermissionPromptFallbackReason : uint8_t {
  kNone,
  kNoRequests,
  kShellDisabled,
  kRemoteGpuUnavailable,
  kMissingUiCapability,
  kWebAppWindow,
  kExclusiveAccess,
  kEmbeddedPermission,
  kQuietPromptUnsupported,
  kMediaPromptDeferred,
};

struct PermissionPromptEligibilityInput {
  bool shell_enabled = false;
  bool remote_gpu_available = false;
  uint32_t ui_capabilities = 0;
  bool is_web_app_window = false;
  bool is_quiet_prompt = false;
  bool allow_quiet_prompt = false;  // Enabled in PR 7.
  bool allow_media_prompt = false;  // Enabled in PR 5.
  bool has_exclusive_access = false;
  bool is_embedded_permission = false;
};

struct PermissionPromptClassification {
  PermissionPromptPresentation presentation =
      PermissionPromptPresentation::kFallbackNative;
  PermissionPromptFallbackReason fallback_reason =
      PermissionPromptFallbackReason::kNone;

  constexpr bool ShouldUseZan() const {
    return presentation != PermissionPromptPresentation::kFallbackNative;
  }
  constexpr bool operator==(const PermissionPromptClassification&) const =
      default;
};

constexpr std::string_view PermissionPromptKindWireName(
    PermissionPromptPresentation p) {
  using P = PermissionPromptPresentation;
  switch (p) {
    case P::kMic: return "mic";
    case P::kCamera: return "camera";
    case P::kCameraMic: return "camera_mic";
    case P::kNotifications: return "notifications";
    case P::kLocation: return "location";
    case P::kStorageAccess: return "storage_access";
    case P::kGeneric: return "generic";
    case P::kMultiList: return "multi";
    case P::kFallbackNative: return "";
  }
  return "";
}

constexpr PermissionPromptClassification ClassifyPermissionPrompt(
    const PermissionPromptEligibilityInput& env,
    std::span<const PermissionRequestKind> requests) {
  using P = PermissionPromptPresentation;
  using R = PermissionPromptFallbackReason;
  if (!env.shell_enabled) return {P::kFallbackNative, R::kShellDisabled};
  if (!env.remote_gpu_available)
    return {P::kFallbackNative, R::kRemoteGpuUnavailable};
  if ((env.ui_capabilities & kPermissionPromptUiCapabilityBit) == 0u)
    return {P::kFallbackNative, R::kMissingUiCapability};
  if (env.is_web_app_window) return {P::kFallbackNative, R::kWebAppWindow};
  if (env.is_embedded_permission)
    return {P::kFallbackNative, R::kEmbeddedPermission};
  if (env.is_quiet_prompt && !env.allow_quiet_prompt)
    return {P::kFallbackNative, R::kQuietPromptUnsupported};
  if (env.has_exclusive_access)
    return {P::kFallbackNative, R::kExclusiveAccess};
  if (requests.empty()) return {P::kFallbackNative, R::kNoRequests};

  bool has_mic = false;
  bool has_camera = false;
  bool has_other = false;
  for (PermissionRequestKind kind : requests) {
    if (kind == PermissionRequestKind::kExclusiveAccess)
      return {P::kFallbackNative, R::kExclusiveAccess};
    if (kind == PermissionRequestKind::kEmbeddedPermission)
      return {P::kFallbackNative, R::kEmbeddedPermission};
    if (kind == PermissionRequestKind::kMic) {
      has_mic = true;
    } else if (kind == PermissionRequestKind::kCamera) {
      has_camera = true;
    } else {
      has_other = true;
    }
  }
  if ((has_mic || has_camera) && !env.allow_media_prompt)
    return {P::kFallbackNative, R::kMediaPromptDeferred};

  if (requests.size() == 1) {
    switch (requests[0]) {
      case PermissionRequestKind::kMic: return {P::kMic, R::kNone};
      case PermissionRequestKind::kCamera: return {P::kCamera, R::kNone};
      case PermissionRequestKind::kNotifications:
        return {P::kNotifications, R::kNone};
      case PermissionRequestKind::kLocation: return {P::kLocation, R::kNone};
      case PermissionRequestKind::kStorageAccess:
        return {P::kStorageAccess, R::kNone};
      case PermissionRequestKind::kSmartCard:
      case PermissionRequestKind::kGeneric:
      case PermissionRequestKind::kExclusiveAccess:
      case PermissionRequestKind::kEmbeddedPermission:
        return {P::kGeneric, R::kNone};
    }
  }
  if (requests.size() == 2 && has_mic && has_camera && !has_other)
    return {P::kCameraMic, R::kNone};
  return {P::kMultiList, R::kNone};
}

constexpr bool ShouldUseZanPermissionPrompt(
    const PermissionPromptEligibilityInput& env,
    std::span<const PermissionRequestKind> requests) {
  return ClassifyPermissionPrompt(env, requests).ShouldUseZan();
}

// Button set and delegate outcome semantics.
enum class PermissionAction : uint8_t { kAllow, kAllowOnce, kDeny, kDismiss };
enum class PermissionDelegateOutcome : uint8_t {
  kNone,
  kAccept,
  kAcceptThisTime,
  kDeny,
  kDismiss,
};

inline constexpr uint32_t kPermissionActionAllowBit = 1u << 0;
inline constexpr uint32_t kPermissionActionAllowOnceBit = 1u << 1;
inline constexpr uint32_t kPermissionActionDenyBit = 1u << 2;
inline constexpr uint32_t kPermissionActionDismissBit = 1u << 3;

constexpr uint32_t PermissionActionBit(PermissionAction action) {
  switch (action) {
    case PermissionAction::kAllow: return kPermissionActionAllowBit;
    case PermissionAction::kAllowOnce: return kPermissionActionAllowOnceBit;
    case PermissionAction::kDeny: return kPermissionActionDenyBit;
    case PermissionAction::kDismiss: return kPermissionActionDismissBit;
  }
  return 0u;
}

constexpr std::optional<PermissionAction> ParsePermissionActionWire(
    std::string_view action) {
  if (action == permission_prompt_wire::kActionAllow)
    return PermissionAction::kAllow;
  if (action == permission_prompt_wire::kActionAllowOnce)
    return PermissionAction::kAllowOnce;
  if (action == permission_prompt_wire::kActionDeny)
    return PermissionAction::kDeny;
  if (action == permission_prompt_wire::kActionDismiss)
    return PermissionAction::kDismiss;
  return std::nullopt;
}

struct PermissionRequestButtonSpec {
  PermissionRequestKind kind = PermissionRequestKind::kGeneric;
  bool supports_one_time = false;
  std::string_view allow_always_label;
  std::string_view block_label;
};

struct PermissionButtonsSpec {
  bool show_allow = true;
  bool show_allow_once = false;
  bool show_block = true;
  bool block_maps_to_dismiss = false;
  std::string_view allow_label = "Allow";
  std::string_view allow_once_label = "Allow Once";
  std::string_view block_label = "Block";
  uint32_t allowed_action_mask = kPermissionActionAllowBit |
                                 kPermissionActionDenyBit |
                                 kPermissionActionDismissBit;
};

constexpr PermissionButtonsSpec ComputePermissionButtons(
    std::span<const PermissionRequestButtonSpec> specs) {
  PermissionButtonsSpec out;
  if (specs.empty()) {
    out.show_allow = false;
    out.show_block = false;
    out.allowed_action_mask = kPermissionActionDismissBit;
    return out;
  }
  bool all_one_time = true;
  for (const auto& s : specs) {
    if (!s.supports_one_time) all_one_time = false;
    if (s.kind == PermissionRequestKind::kSmartCard)
      out.block_maps_to_dismiss = true;
    if (!s.allow_always_label.empty() && out.allow_label == "Allow")
      out.allow_label = s.allow_always_label;
    if (!s.block_label.empty() && out.block_label == "Block")
      out.block_label = s.block_label;
  }
  out.show_allow_once = all_one_time;
  out.allowed_action_mask = kPermissionActionAllowBit |
                            kPermissionActionDenyBit |
                            kPermissionActionDismissBit;
  if (out.show_allow_once)
    out.allowed_action_mask |= kPermissionActionAllowOnceBit;
  return out;
}

constexpr PermissionDelegateOutcome ResolvePermissionDelegateOutcome(
    PermissionAction action,
    const PermissionButtonsSpec& buttons) {
  using O = PermissionDelegateOutcome;
  switch (action) {
    case PermissionAction::kAllow:
      return buttons.show_allow ? O::kAccept : O::kNone;
    case PermissionAction::kAllowOnce:
      return buttons.show_allow_once ? O::kAcceptThisTime : O::kNone;
    case PermissionAction::kDeny:
      if (!buttons.show_block) return O::kNone;
      return buttons.block_maps_to_dismiss ? O::kDismiss : O::kDeny;
    case PermissionAction::kDismiss: return O::kDismiss;
  }
  return O::kNone;
}

// S1-S8 anti-clickjacking and contract-authorization gate.
// All timestamps use a monotonic microsecond clock (e.g. TimeTicks::since_origin).
inline constexpr int64_t kPermissionCooldownUs = 500'000;
inline constexpr int64_t kPermissionInputEventMaxAgeUs = 1'000'000;

constexpr uint64_t SafeUnsignedDeltaUs(int64_t later_us, int64_t earlier_us) {
  return static_cast<uint64_t>(later_us) - static_cast<uint64_t>(earlier_us);
}

constexpr bool IsElapsedAtLeastUs(int64_t now_us,
                                  int64_t since_us,
                                  int64_t delta_us) {
  if (now_us < since_us) return false;
  return SafeUnsignedDeltaUs(now_us, since_us) >=
         static_cast<uint64_t>((std::max)(int64_t{0}, delta_us));
}

constexpr bool IsElapsedExceedingUs(int64_t now_us,
                                    int64_t since_us,
                                    int64_t limit_us) {
  if (now_us < since_us) return true;
  return SafeUnsignedDeltaUs(now_us, since_us) >
         static_cast<uint64_t>((std::max)(int64_t{0}, limit_us));
}

enum class PermissionGateRejectReason : uint8_t {
  kAccepted,
  kNoActivePrompt,
  kPromptIdMismatch,
  kAlreadyDecided,
  kActionNotAllowed,
  kOccludedByPip,
  kRepeatKeyEvent,
  kCooldownActive,
  kMissingOsInputEvent,
  kReplayedOsInputEvent,
  kStaleOrFutureOsInputEvent,
  kOsInputBeforeCooldownReset,
};

struct PermissionOsInputStamp {
  uint64_t input_event_id = 0u;
  uint64_t prompt_id = 0u;
  int64_t timestamp_us = 0;
  bool is_keyboard = false;
  bool is_repeat = false;
  bool valid = false;
};

struct PermissionDecisionEval {
  bool accepted = false;
  PermissionGateRejectReason reason =
      PermissionGateRejectReason::kNoActivePrompt;
  PermissionDelegateOutcome outcome = PermissionDelegateOutcome::kNone;
};

class PermissionPromptDecisionGate {
 public:
  constexpr explicit PermissionPromptDecisionGate(
      int64_t cooldown_us = kPermissionCooldownUs,
      int64_t input_max_age_us = kPermissionInputEventMaxAgeUs)
      : cooldown_us_((std::max)(int64_t{0}, cooldown_us)),
        input_max_age_us_((std::max)(int64_t{0}, input_max_age_us)) {}

  constexpr uint64_t BeginPrompt(int64_t now_us,
                                 const PermissionButtonsSpec& buttons) {
    if (++active_prompt_id_ == 0u) ++active_prompt_id_;
    decided_ = false;
    buttons_ = buttons;
    prompt_opened_us_ = now_us;
    last_reset_us_ = now_us;
    pip_occluded_ = false;
    last_os_input_ = {};
    return active_prompt_id_;
  }

  // S2/S3: Called on move, resize, device-list toggle, window reactivation.
  constexpr void ResetCooldown(int64_t now_us) {
    if (now_us > last_reset_us_) last_reset_us_ = now_us;
  }

  // S3/S4: Tracks Picture-in-Picture occlusion; clearing resets cooldown.
  constexpr void SetPipOccluded(bool occluded, int64_t now_us) {
    if (pip_occluded_ && !occluded) ResetCooldown(now_us);
    pip_occluded_ = occluded;
  }

  // S5/S6: Called exclusively by C++ OS event hooks on real pointer/key input.
  // `input_event_id` is a monotonic non-zero event sequence number.
  constexpr void RecordOsInputEvent(uint64_t input_event_id,
                                    int64_t event_us,
                                    bool is_keyboard,
                                    bool is_repeat) {
    last_os_input_ = {input_event_id, active_prompt_id_, event_us,
                      is_keyboard,    is_repeat,         true};
  }

  constexpr uint64_t active_prompt_id() const { return active_prompt_id_; }
  constexpr bool decided() const { return decided_; }
  constexpr bool pip_occluded() const { return pip_occluded_; }
  constexpr bool IsCooldownActive(int64_t now_us) const {
    return !IsElapsedAtLeastUs(now_us, last_reset_us_, cooldown_us_);
  }

  constexpr PermissionDecisionEval EvaluateDecision(
      uint64_t prompt_id,
      std::string_view action_wire,
      int64_t now_us) {
    using R = PermissionGateRejectReason;
    using O = PermissionDelegateOutcome;
    if (active_prompt_id_ == 0u) return {false, R::kNoActivePrompt, O::kNone};
    if (prompt_id == 0u || prompt_id != active_prompt_id_)
      return {false, R::kPromptIdMismatch, O::kNone};
    if (decided_) return {false, R::kAlreadyDecided, O::kNone};

    const std::optional<PermissionAction> action =
        ParsePermissionActionWire(action_wire);
    if (!action ||
        (buttons_.allowed_action_mask & PermissionActionBit(*action)) == 0u) {
      return {false, R::kActionNotAllowed, O::kNone};
    }
    if (pip_occluded_) return {false, R::kOccludedByPip, O::kNone};
    if (!last_os_input_.valid)
      return {false, R::kMissingOsInputEvent, O::kNone};
    if (last_os_input_.prompt_id != active_prompt_id_ ||
        last_os_input_.input_event_id == 0u ||
        last_os_input_.input_event_id <= last_consumed_input_event_id_ ||
        last_os_input_.timestamp_us < prompt_opened_us_) {
      return {false, R::kReplayedOsInputEvent, O::kNone};
    }
    if (last_os_input_.is_keyboard && last_os_input_.is_repeat)
      return {false, R::kRepeatKeyEvent, O::kNone};
    if (now_us < last_reset_us_)
      return {false, R::kCooldownActive, O::kNone};
    if (last_os_input_.timestamp_us > now_us ||
        IsElapsedExceedingUs(now_us, last_os_input_.timestamp_us,
                             input_max_age_us_)) {
      return {false, R::kStaleOrFutureOsInputEvent, O::kNone};
    }
    if (last_os_input_.timestamp_us < last_reset_us_)
      return {false, R::kOsInputBeforeCooldownReset, O::kNone};

    // S1: Rapid clicks during cooldown keep resetting the timer.
    if (!IsElapsedAtLeastUs(now_us, last_reset_us_, cooldown_us_) ||
        !IsElapsedAtLeastUs(last_os_input_.timestamp_us, last_reset_us_,
                            cooldown_us_)) {
      ResetCooldown(now_us);
      return {false, R::kCooldownActive, O::kNone};
    }

    const O outcome = ResolvePermissionDelegateOutcome(*action, buttons_);
    if (outcome == O::kNone) return {false, R::kActionNotAllowed, O::kNone};

    // S7: Lock prompt_id and consume input_event_id before invoking delegate.
    decided_ = true;
    last_consumed_input_event_id_ = last_os_input_.input_event_id;
    last_os_input_ = {};
    return {true, R::kAccepted, outcome};
  }

 private:
  uint64_t active_prompt_id_ = 0u;
  uint64_t last_consumed_input_event_id_ = 0u;
  bool decided_ = false;
  PermissionButtonsSpec buttons_{};
  int64_t cooldown_us_ = kPermissionCooldownUs;
  int64_t input_max_age_us_ = kPermissionInputEventMaxAgeUs;
  int64_t prompt_opened_us_ = 0;
  int64_t last_reset_us_ = 0;
  bool pip_occluded_ = false;
  PermissionOsInputStamp last_os_input_{};
};

// Card geometry placement policy (unified with PR 2 width 316 / min 240).
inline constexpr int kPermissionCardDefaultWidthDip = 316;
inline constexpr int kPermissionCardNarrowThresholdDip = 332;
inline constexpr int kPermissionCardMinWidthDip = 240;
inline constexpr int kPermissionCardAnchorGapDip = 4;
inline constexpr int kPermissionCardViewportMarginDip = 8;
inline constexpr int kPermissionCardPageCornerInsetDip = 8;

struct PermissionRect {
  int x = 0, y = 0, w = 0, h = 0;
  constexpr int right() const { return x + w; }
  constexpr int bottom() const { return y + h; }
  constexpr bool IsEmpty() const { return w <= 0 || h <= 0; }
  constexpr bool operator==(const PermissionRect&) const = default;
};

constexpr bool PermissionRectsIntersect(const PermissionRect& a,
                                        const PermissionRect& b) {
  if (a.IsEmpty() || b.IsEmpty()) return false;
  return a.x < b.right() && a.right() > b.x && a.y < b.bottom() &&
         a.bottom() > b.y;
}

enum class PermissionAnchorKind : uint8_t {
  kSidebarLeft,
  kSidebarRight,
  kTopToolbar,
  kSplitHeader,
  kPeekOrLittleZan,
  kPageCorner,
};

struct PermissionCardPlacementInput {
  PermissionRect anchor_rect;
  PermissionRect viewport_bounds;
  PermissionRect page_bounds;
  PermissionRect back_button_rect;
  PermissionAnchorKind anchor_kind = PermissionAnchorKind::kTopToolbar;
  bool align_trailing = false;
  int card_height = 160;
};

struct PermissionCardPlacement {
  PermissionRect card_rect;
  bool placed = false;
  bool flipped_above = false;
  bool clamped_to_viewport = false;
  constexpr bool operator==(const PermissionCardPlacement&) const = default;
};

constexpr int ComputePermissionCardWidth(int available_width) {
  if (available_width < kPermissionCardNarrowThresholdDip) {
    return (std::max)(kPermissionCardMinWidthDip,
                      available_width - 2 * kPermissionCardViewportMarginDip);
  }
  return kPermissionCardDefaultWidthDip;
}

constexpr PermissionCardPlacement ComputePermissionCardPlacement(
    const PermissionCardPlacementInput& in) {
  PermissionCardPlacement out;
  const PermissionRect vp =
      in.viewport_bounds.IsEmpty() ? in.page_bounds : in.viewport_bounds;
  if (vp.IsEmpty()) return out;

  const int w = ComputePermissionCardWidth(vp.w);
  const int h = (std::max)(1, in.card_height);
  const int min_x = vp.x + kPermissionCardViewportMarginDip;
  const int max_x = vp.right() - kPermissionCardViewportMarginDip - w;
  const int min_y = vp.y + kPermissionCardViewportMarginDip;
  const int max_y = vp.bottom() - kPermissionCardViewportMarginDip - h;
  if (max_x < min_x || max_y < min_y) return out;

  PermissionRect anchor = in.anchor_rect;
  if (in.anchor_kind == PermissionAnchorKind::kPageCorner || anchor.IsEmpty()) {
    const PermissionRect pg = in.page_bounds.IsEmpty() ? vp : in.page_bounds;
    const int inset_x =
        (std::min)(kPermissionCardPageCornerInsetDip, (std::max)(0, pg.w / 2));
    const int inset_y =
        (std::min)(kPermissionCardPageCornerInsetDip, (std::max)(0, pg.h / 2));
    const int ax = in.align_trailing ? pg.right() - inset_x : pg.x + inset_x;
    anchor = PermissionRect{ax, pg.y + inset_y, 0, 0};
  }

  const int pref_x_raw = in.align_trailing ? (anchor.right() - w) : anchor.x;
  const int pref_x = (std::clamp)(pref_x_raw, min_x, max_x);
  const int gap = anchor.h > 0 ? kPermissionCardAnchorGapDip : 0;
  const int below_y_raw = anchor.bottom() + gap;
  const int above_y_raw = anchor.y - kPermissionCardAnchorGapDip - h;
  const bool below_fits = below_y_raw <= max_y;
  const bool above_fits = above_y_raw >= min_y;
  const int below_y = (std::clamp)(below_y_raw, min_y, max_y);
  const int above_y = (std::clamp)(above_y_raw, min_y, max_y);
  const int primary_y = below_fits ? below_y : (above_fits ? above_y : below_y);

  struct Candidate {
    int x;
    int y;
    int tier;
  };
  const PermissionRect& nav = in.back_button_rect;
  const int g = kPermissionCardAnchorGapDip;
  const Candidate candidates[] = {
      {pref_x, primary_y, 0},
      {pref_x, below_fits ? above_y : below_y, 1},
      {nav.x - g - w, primary_y, 2},
      {nav.right() + g, primary_y, 2},
      {pref_x, nav.bottom() + g, 2},
      {pref_x, nav.y - g - h, 2},
      {nav.x - g - w, above_y, 2},
      {nav.right() + g, above_y, 2},
      {nav.x - w, primary_y, 3},
      {nav.right(), primary_y, 3},
      {pref_x, nav.bottom(), 3},
      {pref_x, nav.y - h, 3},
      {min_x, min_y, 4},
      {max_x, min_y, 4},
      {min_x, max_y, 4},
      {max_x, max_y, 4},
  };

  bool found = false;
  int best_tier = 999;
  int64_t best_dist = 0;
  PermissionRect best_rect{};

  auto abs64 = [](int64_t v) -> int64_t { return v < 0 ? -v : v; };

  for (const Candidate& c : candidates) {
    if (c.tier == 1 && !(below_fits && above_fits)) continue;
    if (c.tier >= 2 && c.tier <= 3 && nav.IsEmpty()) continue;
    const int cx = (std::clamp)(c.x, min_x, max_x);
    const int cy = (std::clamp)(c.y, min_y, max_y);
    const PermissionRect rect{cx, cy, w, h};
    if (!nav.IsEmpty() && PermissionRectsIntersect(rect, nav)) continue;
    const int64_t dist = abs64(int64_t{cx} - pref_x) +
                         abs64(int64_t{cy} - primary_y);
    if (!found || c.tier < best_tier ||
        (c.tier == best_tier && dist < best_dist)) {
      found = true;
      best_tier = c.tier;
      best_dist = dist;
      best_rect = rect;
    }
  }

  if (!found) return out;
  out.placed = true;
  out.card_rect = best_rect;
  out.flipped_above =
      (best_rect.bottom() <= anchor.y) ||
      (anchor.h > 0 &&
       (best_rect.y + best_rect.h / 2) < (anchor.y + anchor.h / 2) &&
       best_rect.y < below_y_raw);
  out.clamped_to_viewport =
      (best_rect.x != pref_x_raw) ||
      (best_rect.y != below_y_raw && best_rect.y != above_y_raw);
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PERMISSION_PROMPT_POLICY_H_
