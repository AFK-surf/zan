#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_permission_prompt_policy.h"
#include "chrome/browser/ui/zan/zan_remote_api.h"

namespace {

// Static contract checks: exact bit positions and mutual exclusion with all
// existing remote surface kinds and UI capability bits.
static_assert(ZAN_REMOTE_PERMISSION_PROMPT == (1u << 12));
static_assert(zan::kPermissionPromptRemoteKindBit ==
              ZAN_REMOTE_PERMISSION_PROMPT);
static_assert(
    (ZAN_REMOTE_PERMISSION_PROMPT &
     (ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY | ZAN_REMOTE_NTP |
      ZAN_REMOTE_TOAST | ZAN_REMOTE_DRAG_CARD | ZAN_REMOTE_PEEK_RAIL |
      ZAN_REMOTE_CONTEXT_MENU | ZAN_REMOTE_LITTLE_ZAN | ZAN_REMOTE_TOP_TOOLBAR |
      ZAN_REMOTE_SPLIT_HEADER | ZAN_REMOTE_SPACE_TIP |
      ZAN_REMOTE_DOWNLOAD_FLIGHT | ZAN_REMOTE_DEVICE_REPORTS)) == 0u);

static_assert(ZAN_INVAR_CAP_PERMISSION_PROMPT == (1u << 28));
static_assert(zan::kPermissionPromptUiCapabilityBit ==
              ZAN_INVAR_CAP_PERMISSION_PROMPT);
static_assert(
    (ZAN_INVAR_CAP_PERMISSION_PROMPT &
     (ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_HOST_PUMP |
      ZAN_INVAR_CAP_SITE_ICON | ZAN_INVAR_CAP_TEXTURE_SURFACE |
      ZAN_INVAR_CAP_PEEK_RAIL | ZAN_INVAR_CAP_PRESENTED |
      ZAN_INVAR_CAP_PRESENT_NOW | ZAN_INVAR_CAP_OMNIBOX_DELTA |
      ZAN_INVAR_CAP_DRAG_CARD | ZAN_INVAR_CAP_EMPTY_NTP |
      ZAN_INVAR_CAP_FRAME_DEMAND | ZAN_INVAR_CAP_PEEK_HEADER |
      ZAN_INVAR_CAP_TEXTURE_TEXT_INPUT | ZAN_INVAR_CAP_LITTLE_ZAN_BAR |
      ZAN_INVAR_CAP_TOP_TOOLBAR | ZAN_INVAR_CAP_PEEK_ARC_RAIL |
      ZAN_INVAR_CAP_LAZY_BOOST_CSS | ZAN_INVAR_CAP_SPLIT_HEADER |
      ZAN_INVAR_CAP_SPACE_TIP | ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL |
      ZAN_INVAR_CAP_FOLDER_DELETE_ASK | ZAN_INVAR_CAP_DOWNLOAD_FLIGHT |
      ZAN_INVAR_CAP_DRM_CONTAINER | ZAN_INVAR_CAP_DOWNLOAD_HOLD |
      ZAN_INVAR_CAP_PREPARE_SHOW | ZAN_INVAR_CAP_RAIL_IN_PLACE |
      ZAN_INVAR_CAP_SYNC | ZAN_INVAR_CAP_PEEK_BAR)) == 0u);

using zan::ClassifyPermissionPrompt;
using zan::ComputePermissionButtons;
using zan::ComputePermissionCardPlacement;
using zan::ComputePermissionCardWidth;
using zan::PermissionAction;
using zan::PermissionAnchorKind;
using zan::PermissionButtonsSpec;
using zan::PermissionCardPlacement;
using zan::PermissionCardPlacementInput;
using zan::PermissionDelegateOutcome;
using zan::PermissionGateRejectReason;
using zan::PermissionPromptClassification;
using zan::PermissionPromptDecisionGate;
using zan::PermissionPromptEligibilityInput;
using zan::PermissionPromptFallbackReason;
using zan::PermissionPromptKindWireName;
using zan::PermissionPromptPresentation;
using zan::PermissionRect;
using zan::PermissionRectsIntersect;
using zan::PermissionRequestButtonSpec;
using zan::PermissionRequestKind;
using zan::ResolvePermissionDelegateOutcome;
using zan::ShouldUseZanPermissionPrompt;

PermissionPromptEligibilityInput ReadyEnv(bool allow_media = true,
                                          bool allow_quiet = false) {
  PermissionPromptEligibilityInput env;
  env.shell_enabled = true;
  env.remote_gpu_available = true;
  env.ui_capabilities = ZAN_INVAR_CAP_PERMISSION_PROMPT;
  env.allow_media_prompt = allow_media;
  env.allow_quiet_prompt = allow_quiet;
  return env;
}

void TestRemoteKindTableContainsPermissionPrompt() {
  bool found = false;
  for (const auto& entry : kZanRemoteKinds) {
    if (std::string_view(entry.name) ==
        zan::permission_prompt_wire::kSurfaceKind) {
      assert(entry.bit == ZAN_REMOTE_PERMISSION_PROMPT);
      found = true;
    }
  }
  assert(found);
}

void TestClassificationAndFallbacks() {
  const auto env = ReadyEnv(/*allow_media=*/true);

  // Single-permission classifications.
  {
    const std::array r{PermissionRequestKind::kMic};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.ShouldUseZan());
    assert(c.presentation == PermissionPromptPresentation::kMic);
    assert(PermissionPromptKindWireName(c.presentation) == "mic");
  }
  {
    const std::array r{PermissionRequestKind::kCamera};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.presentation == PermissionPromptPresentation::kCamera);
    assert(PermissionPromptKindWireName(c.presentation) == "camera");
  }
  {
    const std::array r{PermissionRequestKind::kCamera,
                       PermissionRequestKind::kMic};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.presentation == PermissionPromptPresentation::kCameraMic);
    assert(PermissionPromptKindWireName(c.presentation) == "camera_mic");
  }
  {
    const std::array r{PermissionRequestKind::kNotifications};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.presentation == PermissionPromptPresentation::kNotifications);
    assert(PermissionPromptKindWireName(c.presentation) == "notifications");
  }
  {
    const std::array r{PermissionRequestKind::kLocation};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.presentation == PermissionPromptPresentation::kLocation);
    assert(PermissionPromptKindWireName(c.presentation) == "location");
  }
  {
    const std::array r{PermissionRequestKind::kStorageAccess};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.presentation == PermissionPromptPresentation::kStorageAccess);
    assert(PermissionPromptKindWireName(c.presentation) == "storage_access");
  }
  {
    const std::array r{PermissionRequestKind::kGeneric};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.presentation == PermissionPromptPresentation::kGeneric);
    assert(PermissionPromptKindWireName(c.presentation) == "generic");
  }

  // Multi-permission (non cam+mic combo) -> list mode.
  {
    const std::array r{PermissionRequestKind::kNotifications,
                       PermissionRequestKind::kLocation};
    const auto c = ClassifyPermissionPrompt(env, r);
    assert(c.ShouldUseZan());
    assert(c.presentation == PermissionPromptPresentation::kMultiList);
    assert(PermissionPromptKindWireName(c.presentation) == "multi");
  }
  {
    const std::array r{PermissionRequestKind::kCamera,
                       PermissionRequestKind::kMic,
                       PermissionRequestKind::kLocation};
    assert(ClassifyPermissionPrompt(env, r).presentation ==
           PermissionPromptPresentation::kMultiList);
  }

  // Mandatory fallbacks.
  const std::array notif{PermissionRequestKind::kNotifications};
  {
    auto e = env;
    e.shell_enabled = false;
    assert(ClassifyPermissionPrompt(e, notif).fallback_reason ==
           PermissionPromptFallbackReason::kShellDisabled);
  }
  {
    auto e = env;
    e.remote_gpu_available = false;
    assert(ClassifyPermissionPrompt(e, notif).fallback_reason ==
           PermissionPromptFallbackReason::kRemoteGpuUnavailable);
  }
  {
    auto e = env;
    e.ui_capabilities = ZAN_INVAR_CAP_PEEK_BAR;  // missing bit 28
    assert(ClassifyPermissionPrompt(e, notif).fallback_reason ==
           PermissionPromptFallbackReason::kMissingUiCapability);
  }
  {
    auto e = env;
    e.is_web_app_window = true;
    assert(ClassifyPermissionPrompt(e, notif).fallback_reason ==
           PermissionPromptFallbackReason::kWebAppWindow);
  }
  {
    auto e = env;
    e.is_quiet_prompt = true;
    e.allow_quiet_prompt = false;
    assert(ClassifyPermissionPrompt(e, notif).fallback_reason ==
           PermissionPromptFallbackReason::kQuietPromptUnsupported);
  }
  {
    auto e = env;
    e.has_exclusive_access = true;
    assert(ClassifyPermissionPrompt(e, notif).fallback_reason ==
           PermissionPromptFallbackReason::kExclusiveAccess);
    const std::array excl{PermissionRequestKind::kExclusiveAccess};
    assert(ClassifyPermissionPrompt(env, excl).fallback_reason ==
           PermissionPromptFallbackReason::kExclusiveAccess);
  }
  {
    auto e = env;
    e.is_embedded_permission = true;
    assert(ClassifyPermissionPrompt(e, notif).fallback_reason ==
           PermissionPromptFallbackReason::kEmbeddedPermission);
    const std::array emb{PermissionRequestKind::kEmbeddedPermission};
    assert(ClassifyPermissionPrompt(env, emb).fallback_reason ==
           PermissionPromptFallbackReason::kEmbeddedPermission);
  }
  {
    // Before PR 5 lands, mic/cam requests fall back to Chromium native prompt.
    const auto pre_pr5 = ReadyEnv(/*allow_media=*/false);
    const std::array mic{PermissionRequestKind::kMic};
    const std::array cam_loc{PermissionRequestKind::kCamera,
                             PermissionRequestKind::kLocation};
    assert(ClassifyPermissionPrompt(pre_pr5, mic).fallback_reason ==
           PermissionPromptFallbackReason::kMediaPromptDeferred);
    assert(ClassifyPermissionPrompt(pre_pr5, cam_loc).fallback_reason ==
           PermissionPromptFallbackReason::kMediaPromptDeferred);
    assert(ShouldUseZanPermissionPrompt(pre_pr5, notif));
  }
  {
    const std::array<PermissionRequestKind, 0> empty{};
    assert(ClassifyPermissionPrompt(env, empty).fallback_reason ==
           PermissionPromptFallbackReason::kNoRequests);
  }
}

void TestButtonsAndSemantics() {
  // Multi-request allow_once is enabled ONLY when ALL requests support it.
  {
    const std::array specs{
        PermissionRequestButtonSpec{PermissionRequestKind::kMic, true, {}, {}},
        PermissionRequestButtonSpec{PermissionRequestKind::kCamera, true, {},
                                    {}},
    };
    const PermissionButtonsSpec b = ComputePermissionButtons(specs);
    assert(b.show_allow && b.show_allow_once && b.show_block);
    assert(!b.block_maps_to_dismiss);
    // Standard requests leave labels empty so Pion UI localization applies.
    assert(b.allow_label.empty());
    assert(b.allow_once_label.empty());
    assert(b.block_label.empty());
    assert(ResolvePermissionDelegateOutcome(PermissionAction::kAllow, b) ==
           PermissionDelegateOutcome::kAccept);
    assert(ResolvePermissionDelegateOutcome(PermissionAction::kAllowOnce, b) ==
           PermissionDelegateOutcome::kAcceptThisTime);
    assert(ResolvePermissionDelegateOutcome(PermissionAction::kDeny, b) ==
           PermissionDelegateOutcome::kDeny);
    assert(ResolvePermissionDelegateOutcome(PermissionAction::kDismiss, b) ==
           PermissionDelegateOutcome::kDismiss);
  }
  {
    const std::array specs{
        PermissionRequestButtonSpec{PermissionRequestKind::kNotifications,
                                    false, {}, {}},
    };
    const PermissionButtonsSpec b = ComputePermissionButtons(specs);
    assert(b.show_allow && !b.show_allow_once && b.show_block);
    assert(b.allow_label.empty());
    assert(b.allow_once_label.empty());
    assert(b.block_label.empty());
  }
  {
    const std::array specs{
        PermissionRequestButtonSpec{PermissionRequestKind::kMic, true, {}, {}},
        PermissionRequestButtonSpec{PermissionRequestKind::kNotifications,
                                    false, {}, {}},
    };
    const PermissionButtonsSpec b = ComputePermissionButtons(specs);
    assert(!b.show_allow_once);
    assert((b.allowed_action_mask & zan::kPermissionActionAllowOnceBit) == 0u);
    assert(ResolvePermissionDelegateOutcome(PermissionAction::kAllowOnce, b) ==
           PermissionDelegateOutcome::kNone);
  }

  // Smart card: Block maps to Dismiss(), and custom labels are preserved.
  {
    const std::array specs{
        PermissionRequestButtonSpec{PermissionRequestKind::kSmartCard, false,
                                    "Allow reader", "Cancel"},
    };
    const PermissionButtonsSpec b = ComputePermissionButtons(specs);
    assert(b.block_maps_to_dismiss);
    assert(b.allow_label == "Allow reader");
    assert(b.allow_once_label.empty());
    assert(b.block_label == "Cancel");
    assert(ResolvePermissionDelegateOutcome(PermissionAction::kDeny, b) ==
           PermissionDelegateOutcome::kDismiss);
  }
}

void TestSecurityGateS1ThroughS8() {
  constexpr int64_t kMs = 1000;
  PermissionPromptDecisionGate gate(/*cooldown_us=*/500 * kMs,
                                    /*input_max_age_us=*/1000 * kMs);
  const std::array no_once_specs{
      PermissionRequestButtonSpec{PermissionRequestKind::kNotifications, false,
                                  {}, {}},
  };
  const PermissionButtonsSpec buttons = ComputePermissionButtons(no_once_specs);
  uint64_t ev = 0;

  // Before BeginPrompt -> rejected.
  assert(gate.EvaluateDecision(1, "allow", 1000 * kMs).reason ==
         PermissionGateRejectReason::kNoActivePrompt);

  const uint64_t id = gate.BeginPrompt(/*now_us=*/1000 * kMs, buttons);
  assert(id == 1u);

  // S7: Zero prompt_id and wrong prompt_id rejected.
  gate.RecordOsInputEvent(++ev, 1600 * kMs, /*is_keyboard=*/false,
                          /*is_repeat=*/false);
  assert(gate.EvaluateDecision(0u, "allow", 1600 * kMs).reason ==
         PermissionGateRejectReason::kPromptIdMismatch);
  assert(gate.EvaluateDecision(id + 1, "allow", 1600 * kMs).reason ==
         PermissionGateRejectReason::kPromptIdMismatch);

  // S8: Forged allow_once when allow_once_enabled == false rejected.
  assert(gate.EvaluateDecision(id, "allow_once", 1600 * kMs).reason ==
         PermissionGateRejectReason::kActionNotAllowed);
  assert(gate.EvaluateDecision(id, "unknown_action", 1600 * kMs).reason ==
         PermissionGateRejectReason::kActionNotAllowed);

  // S6: Missing OS input timestamp rejected (fresh prompt).
  const uint64_t id2 = gate.BeginPrompt(/*now_us=*/2000 * kMs, buttons);
  assert(gate.EvaluateDecision(id2, "allow", 2600 * kMs).reason ==
         PermissionGateRejectReason::kMissingOsInputEvent);

  // Zero input_event_id and event predating prompt_opened_us rejected.
  gate.RecordOsInputEvent(0u, 2600 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 2600 * kMs).reason ==
         PermissionGateRejectReason::kReplayedOsInputEvent);
  gate.RecordOsInputEvent(++ev, 1999 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 2600 * kMs).reason ==
         PermissionGateRejectReason::kReplayedOsInputEvent);

  // S1: Click inside 500ms cooldown rejected AND resets cooldown timer.
  gate.RecordOsInputEvent(++ev, 2300 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 2300 * kMs).reason ==
         PermissionGateRejectReason::kCooldownActive);
  // 2600ms is only 300ms after the rapid click at 2300ms -> still cooling down!
  gate.RecordOsInputEvent(++ev, 2600 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 2600 * kMs).reason ==
         PermissionGateRejectReason::kCooldownActive);

  // S5: Key repeat (held Enter) ALWAYS rejected even after cooldown.
  gate.RecordOsInputEvent(++ev, 3500 * kMs, /*is_keyboard=*/true,
                          /*is_repeat=*/true);
  assert(gate.EvaluateDecision(id2, "allow", 3500 * kMs).reason ==
         PermissionGateRejectReason::kRepeatKeyEvent);

  // S2: Device-list expansion / move / resize resets cooldown; prior OS input
  // cannot authorize after reset.
  gate.RecordOsInputEvent(++ev, 3600 * kMs, false, false);
  gate.ResetCooldown(3700 * kMs);
  assert(gate.EvaluateDecision(id2, "allow", 4300 * kMs).reason ==
         PermissionGateRejectReason::kOsInputBeforeCooldownReset);
  gate.RecordOsInputEvent(++ev, 4000 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 4000 * kMs).reason ==
         PermissionGateRejectReason::kCooldownActive);

  // Clock regression (now_us < last_reset_us) rejected safely.
  gate.RecordOsInputEvent(++ev, 4100 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 3000 * kMs).reason ==
         PermissionGateRejectReason::kCooldownActive);

  // S4 & S3: PiP occlusion blocks decision; clearing PiP resets cooldown.
  gate.SetPipOccluded(true, 5000 * kMs);
  gate.RecordOsInputEvent(++ev, 5600 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 5600 * kMs).reason ==
         PermissionGateRejectReason::kOccludedByPip);
  gate.SetPipOccluded(false, 5700 * kMs);
  gate.RecordOsInputEvent(++ev, 6000 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 6000 * kMs).reason ==
         PermissionGateRejectReason::kCooldownActive);

  // S6: Stale OS input (> 1000ms old) rejected.
  gate.RecordOsInputEvent(++ev, 6600 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "allow", 7700 * kMs).reason ==
         PermissionGateRejectReason::kStaleOrFutureOsInputEvent);

  // Valid decision after cooldown with fresh OS event succeeds & locks id2.
  const uint64_t consumed_ev = ++ev;
  gate.RecordOsInputEvent(consumed_ev, 8000 * kMs, false, false);
  const auto ok = gate.EvaluateDecision(id2, "allow", 8010 * kMs);
  assert(ok.accepted);
  assert(ok.reason == PermissionGateRejectReason::kAccepted);
  assert(ok.outcome == PermissionDelegateOutcome::kAccept);
  assert(gate.decided());

  // S7: Replay on same prompt_id rejected immediately.
  gate.RecordOsInputEvent(++ev, 8100 * kMs, false, false);
  assert(gate.EvaluateDecision(id2, "deny", 8110 * kMs).reason ==
         PermissionGateRejectReason::kAlreadyDecided);

  // Cross-prompt OS input replay: reusing consumed_ev on a new prompt MUST fail.
  const uint64_t id3 = gate.BeginPrompt(/*now_us=*/9000 * kMs, buttons);
  gate.RecordOsInputEvent(consumed_ev, 9600 * kMs, false, false);
  assert(gate.EvaluateDecision(id3, "allow", 9600 * kMs).reason ==
         PermissionGateRejectReason::kReplayedOsInputEvent);

  // Extreme int64_t timestamp boundaries (INT64_MIN / INT64_MAX) never overflow.
  {
    constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
    constexpr int64_t kMin = std::numeric_limits<int64_t>::min();
    PermissionPromptDecisionGate extreme_gate;
    const uint64_t pid = extreme_gate.BeginPrompt(kMax - 100, buttons);
    assert(extreme_gate.IsCooldownActive(kMax));
    extreme_gate.RecordOsInputEvent(1u, kMax, false, false);
    assert(extreme_gate.EvaluateDecision(pid, "allow", kMax).reason ==
           PermissionGateRejectReason::kCooldownActive);

    const uint64_t pid2 = extreme_gate.BeginPrompt(kMin, buttons);
    extreme_gate.RecordOsInputEvent(2u, kMin + 600'000, false, false);
    assert(extreme_gate.EvaluateDecision(pid2, "allow", kMax).reason ==
           PermissionGateRejectReason::kStaleOrFutureOsInputEvent);
    assert(extreme_gate.EvaluateDecision(pid2, "allow", kMin + 600'000)
               .accepted);
  }
}

void AssertWithinSafeViewport(const PermissionRect& card,
                              const PermissionRect& vp,
                              int margin = zan::kPermissionCardViewportMarginDip) {
  assert(card.x >= vp.x + margin);
  assert(card.y >= vp.y + margin);
  assert(card.right() <= vp.right() - margin);
  assert(card.bottom() <= vp.bottom() - margin);
}

bool HasAnyFeasiblePlacement(const PermissionRect& vp,
                             int w,
                             int h,
                             const PermissionRect& nav) {
  const int min_x = vp.x + zan::kPermissionCardViewportMarginDip;
  const int max_x = vp.right() - zan::kPermissionCardViewportMarginDip - w;
  const int min_y = vp.y + zan::kPermissionCardViewportMarginDip;
  const int max_y = vp.bottom() - zan::kPermissionCardViewportMarginDip - h;
  if (max_x < min_x || max_y < min_y) return false;
  if (nav.IsEmpty()) return true;
  // Safe rect S = [min_x, max_x] x [min_y, max_y] minus open forbidden rect F.
  return (min_x <= nav.x - w) || (nav.right() <= max_x) ||
         (min_y <= nav.y - h) || (nav.bottom() <= max_y);
}

void TestCardPlacementAllSurfacesAndInvariants() {
  const PermissionRect vp{0, 0, 1440, 900};

  // Width rules: 316 default, avail - 16 when < 332, min 240.
  assert(ComputePermissionCardWidth(1440) == 316);
  assert(ComputePermissionCardWidth(332) == 316);
  assert(ComputePermissionCardWidth(300) == 284);
  assert(ComputePermissionCardWidth(256) == 240);
  assert(ComputePermissionCardWidth(250) == 240);
  assert(ComputePermissionCardWidth(200) == 240);

  // 1) Left expanded sidebar.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = vp;
    in.anchor_kind = PermissionAnchorKind::kSidebarLeft;
    in.anchor_rect = {108, 102, 224, 36};
    in.back_button_rect = {108, 60, 28, 28};
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    assert(p.card_rect == PermissionRect({108, 142, 316, 160}));
    assert(!p.flipped_above);
    AssertWithinSafeViewport(p.card_rect, vp);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
  }

  // 2) Right expanded sidebar (trailing aligned).
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = vp;
    in.anchor_kind = PermissionAnchorKind::kSidebarRight;
    in.anchor_rect = {1180, 102, 224, 36};
    in.back_button_rect = {1180, 60, 28, 28};
    in.align_trailing = true;
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    assert(p.card_rect.right() == 1180 + 224);
    assert(p.card_rect.w == 316);
    assert(p.card_rect.y == 142);
    AssertWithinSafeViewport(p.card_rect, vp);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
  }

  // 3) Top toolbar / 52 DIP icon rail.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = vp;
    in.anchor_kind = PermissionAnchorKind::kTopToolbar;
    in.anchor_rect = {312, 50, 480, 40};
    in.back_button_rect = {210, 50, 32, 40};
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    assert(p.card_rect == PermissionRect({312, 94, 316, 160}));
    AssertWithinSafeViewport(p.card_rect, vp);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
  }

  // 4) Split pane header.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = vp;
    in.anchor_kind = PermissionAnchorKind::kSplitHeader;
    in.anchor_rect = {876, 90, 328, 32};
    in.back_button_rect = {788, 90, 28, 32};
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    assert(p.card_rect == PermissionRect({876, 126, 316, 160}));
    AssertWithinSafeViewport(p.card_rect, vp);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
  }

  // 5) Peek / Little Zan.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = vp;
    in.anchor_kind = PermissionAnchorKind::kPeekOrLittleZan;
    in.anchor_rect = {314, 100, 430, 41};
    in.back_button_rect = {278, 106, 28, 28};
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    assert(p.card_rect == PermissionRect({314, 145, 316, 160}));
    AssertWithinSafeViewport(p.card_rect, vp);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
  }

  // 6) Full-hidden page corner (8 DIP inset, never reveals sidebar).
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = vp;
    in.page_bounds = {100, 50, 1200, 800};
    in.anchor_kind = PermissionAnchorKind::kPageCorner;
    in.align_trailing = false;
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    assert(p.card_rect == PermissionRect({108, 58, 316, 160}));
    AssertWithinSafeViewport(p.card_rect, vp);
  }

  // Flip above when insufficient room below anchor.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = {0, 0, 1440, 400};
    in.anchor_kind = PermissionAnchorKind::kTopToolbar;
    in.anchor_rect = {200, 320, 400, 32};
    in.card_height = 180;
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    assert(p.flipped_above);
    assert(p.card_rect.bottom() == 320 - 4);
    AssertWithinSafeViewport(p.card_rect, in.viewport_bounds);
  }

  // Review counterexample 1: tight height + nav on right must sidestep left
  // instead of pushing out of bottom viewport bounds.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = {0, 0, 600, 220};
    in.anchor_kind = PermissionAnchorKind::kTopToolbar;
    in.anchor_rect = {280, 50, 240, 36};
    in.back_button_rect = {550, 50, 36, 36};
    in.card_height = 160;
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    AssertWithinSafeViewport(p.card_rect, in.viewport_bounds);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
    assert(p.card_rect == PermissionRect({230, 52, 316, 160}));
    assert(!p.flipped_above);
  }

  // Review counterexample 2: flipped-above anchor with nav overlap must stay
  // inside viewport safe zone with zero overlap and accurate flipped_above.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = {0, 0, 600, 300};
    in.anchor_kind = PermissionAnchorKind::kTopToolbar;
    in.anchor_rect = {300, 218, 240, 36};
    in.back_button_rect = {540, 180, 36, 36};
    in.card_height = 160;
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    AssertWithinSafeViewport(p.card_rect, in.viewport_bounds);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
    assert(p.flipped_above);
  }

  // Narrow viewport boundaries: 250 DIP cannot hold min-width 240 with 8 DIP
  // margins on both sides (must NOT degrade right margin to 2 DIP -> unplaced),
  // whereas 256 DIP fits 240 with exact 8 DIP margins on all 4 sides.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = {100, 50, 250, 300};
    in.anchor_kind = PermissionAnchorKind::kTopToolbar;
    in.anchor_rect = {110, 50, 180, 36};
    const auto p250 = ComputePermissionCardPlacement(in);
    assert(!p250.placed);

    in.viewport_bounds = {100, 50, 256, 300};
    const auto p256 = ComputePermissionCardPlacement(in);
    assert(p256.placed);
    assert(p256.card_rect.w == 240);
    AssertWithinSafeViewport(p256.card_rect, in.viewport_bounds);
  }

  // Tiny 200x120 viewport has no valid placement -> placed == false.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = {0, 0, 200, 120};
    in.anchor_kind = PermissionAnchorKind::kTopToolbar;
    in.anchor_rect = {10, 10, 100, 30};
    in.card_height = 160;
    const auto p = ComputePermissionCardPlacement(in);
    assert(!p.placed);
  }

  // Adversarial: card landing directly on back_button_rect is pushed clear.
  {
    PermissionCardPlacementInput in;
    in.viewport_bounds = vp;
    in.page_bounds = {100, 50, 1200, 800};
    in.anchor_kind = PermissionAnchorKind::kPageCorner;
    in.back_button_rect = {100, 50, 40, 40};
    const auto p = ComputePermissionCardPlacement(in);
    assert(p.placed);
    AssertWithinSafeViewport(p.card_rect, vp);
    assert(!PermissionRectsIntersect(p.card_rect, in.back_button_rect));
  }

  // Grid stress test: verify overlap == 0, out_of_bounds == 0,
  // avoidable_unplaced == 0 across viewport/anchor/nav/height/alignment grid.
  {
    int total = 0;
    int overlap = 0;
    int out_of_bounds = 0;
    int avoidable_unplaced = 0;
    const std::array vp_dims{
        PermissionRect{0, 0, 600, 220},
        PermissionRect{0, 0, 600, 300},
        PermissionRect{0, 0, 340, 200},
        PermissionRect{0, 0, 256, 200},
        PermissionRect{0, 0, 200, 120},
    };
    const std::array heights{140, 160, 184};
    for (const auto& grid_vp : vp_dims) {
      for (const int h : heights) {
        const int w = ComputePermissionCardWidth(grid_vp.w);
        for (int ax = 0; ax <= grid_vp.w; ax += 80) {
          for (int ay = 0; ay <= grid_vp.h; ay += 60) {
            for (int nx = 0; nx <= grid_vp.w; nx += 90) {
              for (int ny = 0; ny <= grid_vp.h; ny += 60) {
                for (const bool trailing : {false, true}) {
                  ++total;
                  PermissionCardPlacementInput in;
                  in.viewport_bounds = grid_vp;
                  in.anchor_rect = {ax, ay, 180, 36};
                  in.back_button_rect = {nx, ny, 36, 36};
                  in.align_trailing = trailing;
                  in.card_height = h;
                  const auto p = ComputePermissionCardPlacement(in);
                  const bool feasible =
                      HasAnyFeasiblePlacement(grid_vp, w, h,
                                              in.back_button_rect);
                  if (p.placed) {
                    if (PermissionRectsIntersect(p.card_rect,
                                                 in.back_button_rect)) {
                      ++overlap;
                    }
                    if (p.card_rect.x < grid_vp.x + 8 ||
                        p.card_rect.y < grid_vp.y + 8 ||
                        p.card_rect.right() > grid_vp.right() - 8 ||
                        p.card_rect.bottom() > grid_vp.bottom() - 8) {
                      ++out_of_bounds;
                    }
                  } else if (feasible) {
                    ++avoidable_unplaced;
                  }
                }
              }
            }
          }
        }
      }
    }
    assert(total > 10000);
    assert(overlap == 0);
    assert(out_of_bounds == 0);
    assert(avoidable_unplaced == 0);
  }
}

void TestDynamicCardHeightAndShadowBounds() {
  using zan::ComputePermissionCardHeight;
  using zan::ComputePermissionPromptWidgetBounds;
  using zan::PermissionCardHeightInput;
  using zan::PermissionDeviceListState;

  // Single permission (horizontal buttons, standard width).
  {
    PermissionCardHeightInput in;
    assert(ComputePermissionCardHeight(in) == 112);
  }
  // Mic only (~152-156 DIP).
  {
    PermissionCardHeightInput in;
    in.has_mic = true;
    const int h = ComputePermissionCardHeight(in);
    assert(h >= 152 && h <= 164);
  }
  // Camera + Mic (~188-196 DIP, strictly taller than old 160 DIP hardcode).
  {
    PermissionCardHeightInput in;
    in.has_camera = true;
    in.has_mic = true;
    const int h = ComputePermissionCardHeight(in);
    assert(h >= 188 && h <= 200);
  }
  // Expanded 5-row device dropdown (~292-308 DIP for mic, ~330-344 for cam+mic).
  {
    PermissionCardHeightInput mic_dd;
    mic_dd.has_mic = true;
    mic_dd.open_device_rows = 5;
    const int h5 = ComputePermissionCardHeight(mic_dd);
    assert(h5 >= 292 && h5 <= 316);

    // >5 devices cap at 5 visible rows (scrollable).
    mic_dd.open_device_rows = 12;
    assert(ComputePermissionCardHeight(mic_dd) == h5);
  }
  // Narrow screen vertical buttons (2 buttons vs 3 buttons + wrapped title).
  {
    PermissionCardHeightInput narrow2;
    narrow2.card_width = 240;
    narrow2.allow_once_enabled = false;
    PermissionCardHeightInput narrow3 = narrow2;
    narrow3.allow_once_enabled = true;
    const int h2 = ComputePermissionCardHeight(narrow2);
    const int h3 = ComputePermissionCardHeight(narrow3);
    assert(h2 > 112);
    assert(h3 == h2 + 40);
  }
  // Custom / long button labels at 316 DIP trigger vertical stacking (+40 / +80).
  {
    using zan::ShouldStackPermissionButtonsVertically;
    assert(!ShouldStackPermissionButtonsVertically(
        316, true, "Allow", "Allow Once", "Block"));
    assert(!ShouldStackPermissionButtonsVertically(
        316, true, "允许", "仅允许本次", "阻止"));
    assert(ShouldStackPermissionButtonsVertically(
        316, true, "Always Allow This Site", "Allow Once", "Block"));
    assert(ShouldStackPermissionButtonsVertically(
        316, false, "Always Allow Access Permanently", "", "Block"));

    PermissionCardHeightInput std2;
    std2.allow_once_enabled = false;
    PermissionCardHeightInput vert2 = std2;
    vert2.vertical_buttons = true;
    assert(ComputePermissionCardHeight(vert2) ==
           ComputePermissionCardHeight(std2) + 40);

    PermissionCardHeightInput std3;
    std3.allow_once_enabled = true;
    PermissionCardHeightInput vert3 = std3;
    vert3.vertical_buttons = true;
    assert(ComputePermissionCardHeight(vert3) ==
           ComputePermissionCardHeight(std3) + 80);
  }
  // Small viewport (360x240) with expanded 5-row camera+mic dropdown (340 DIP)
  // must fail placement (placed == false) instead of clipping action buttons.
  {
    PermissionCardHeightInput cam_mic_dd;
    cam_mic_dd.has_camera = true;
    cam_mic_dd.has_mic = true;
    cam_mic_dd.open_device_rows = 5;
    const int expanded_h = ComputePermissionCardHeight(cam_mic_dd);
    assert(expanded_h >= 336);

    PermissionCardPlacementInput small_vp;
    small_vp.viewport_bounds = {0, 0, 360, 240};
    small_vp.anchor_rect = {48, 8, 180, 32};
    small_vp.card_height = expanded_h;
    assert(!ComputePermissionCardPlacement(small_vp).placed);

    small_vp.back_button_rect = {8, 8, 30, 30};
    assert(!ComputePermissionCardPlacement(small_vp).placed);
  }
  // 360x290 camera+mic card: expanded 2-row camera list fits (placed=true),
  // hotplugging a 3rd camera overflows safe height (placed=false -> S10).
  {
    PermissionCardHeightInput two_rows;
    two_rows.has_camera = true;
    two_rows.has_mic = true;
    two_rows.open_device_rows = 2;
    PermissionCardHeightInput three_rows = two_rows;
    three_rows.open_device_rows = 3;

    PermissionCardPlacementInput vp;
    vp.viewport_bounds = {0, 0, 360, 290};
    vp.anchor_rect = {16, 8, 180, 32};
    vp.card_height = ComputePermissionCardHeight(two_rows);
    assert(ComputePermissionCardPlacement(vp).placed);

    vp.card_height = ComputePermissionCardHeight(three_rows);
    assert(!ComputePermissionCardPlacement(vp).placed);
  }
  // Strict JSON promptId integer validation rejects floats, <=0, NaN, >=2^53.
  {
    using zan::ParseStrictPromptIdDouble;
    assert(ParseStrictPromptIdDouble(1.0) == 1u);
    assert(ParseStrictPromptIdDouble(42.0) == 42u);
    assert(ParseStrictPromptIdDouble(9007199254740991.0) == 9007199254740991u);
    assert(!ParseStrictPromptIdDouble(0.0).has_value());
    assert(!ParseStrictPromptIdDouble(-1.0).has_value());
    assert(!ParseStrictPromptIdDouble(1.5).has_value());
    assert(!ParseStrictPromptIdDouble(42.0001).has_value());
    assert(!ParseStrictPromptIdDouble(9007199254740992.0).has_value());
    assert(!ParseStrictPromptIdDouble(std::numeric_limits<double>::quiet_NaN())
                .has_value());
    assert(!ParseStrictPromptIdDouble(std::numeric_limits<double>::infinity())
                .has_value());
  }
  // 52 DIP shadow room outer widget bounds on all 4 sides (matching POPUP_MENU_SHADOW_D)
  // without shrinking visible card placement or triggering false S10 fallbacks.
  {
    static_assert(zan::kPermissionCardShadowRoomDip == 52);
    const PermissionRect card{100, 200, 316, 304};
    const PermissionRect widget = ComputePermissionPromptWidgetBounds(card);
    assert(widget == (PermissionRect{48, 148, 420, 408}));

    // Full-hidden page corner keeps visible card inset at (8, 8) while the
    // outer transparent popup window extends 52 DIP past the card edges.
    PermissionCardPlacementInput corner;
    corner.viewport_bounds = {0, 0, 1280, 800};
    corner.page_bounds = {0, 0, 1280, 800};
    corner.anchor_kind = PermissionAnchorKind::kPageCorner;
    corner.card_height = 112;
    const auto p = ComputePermissionCardPlacement(corner);
    assert(p.placed);
    assert(p.card_rect == (PermissionRect{8, 8, 316, 112}));
    const PermissionRect wb = ComputePermissionPromptWidgetBounds(p.card_rect);
    assert(wb == (PermissionRect{-44, -44, 420, 216}));
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds(wb) == p.card_rect);

    // Local outer window bounds (Windows PromptCardWindowTargeter) inset to
    // (52, 52, 316, H); screen outer bounds (macOS pointer gate &
    // GetBoundsInScreen) inset to exact visible card screen rect.
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds({0, 0, 420, 264}) ==
           (PermissionRect{52, 52, 316, 160}));
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds({48, 148, 420, 264}) ==
           (PermissionRect{100, 200, 316, 160}));
    // Narrow 240pt card local bounds inset cleanly.
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds({0, 0, 344, 224}) ==
           (PermissionRect{52, 52, 240, 120}));
    // Fail-safe on tiny / degenerate outer bounds (<= 2 * 52 DIP on either axis).
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds({0, 0, 104, 104})
               .IsEmpty());
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds({0, 0, 104, 200})
               .IsEmpty());
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds({0, 0, 200, 104})
               .IsEmpty());
    assert(zan::ComputePermissionCardBoundsFromWidgetBounds({0, 0, 0, 0})
               .IsEmpty());
  }
  // Single-slot mutual exclusion for device dropdowns (#1898 P2-1).
  {
    PermissionDeviceListState st;
    assert(st.OpenRowCount(3, 4) == 0);
    st.ApplyToggle(/*is_camera=*/true, true);
    assert(st.camera_open && !st.mic_open);
    assert(st.OpenRowCount(3, 4) == 3);
    // Opening mic clears camera.
    st.ApplyToggle(/*is_camera=*/false, true);
    assert(!st.camera_open && st.mic_open);
    assert(st.OpenRowCount(3, 7) == 5);  // Capped at 5 rows.
    // Single-device list does not open a dropdown.
    assert(st.OpenRowCount(3, 1) == 0);
    st.ApplyToggle(/*is_camera=*/false, false);
    assert(!st.camera_open && !st.mic_open);
    assert(st.OpenRowCount(3, 4) == 0);
  }
}

void TestDeviceIdAllowlistAndMicLevelTracker() {
  using zan::IsDeviceIdAllowed;
  using zan::PermissionMicLevelTracker;

  // Device ID allowlist rejects empty and forged IDs.
  {
    const std::array<std::string_view, 2> allowed{"mic-1", "mic-2"};
    assert(IsDeviceIdAllowed("mic-1", allowed));
    assert(IsDeviceIdAllowed("mic-2", allowed));
    assert(!IsDeviceIdAllowed("", allowed));
    assert(!IsDeviceIdAllowed("mic-forged", allowed));
    const std::array<std::string_view, 0> empty{};
    assert(!IsDeviceIdAllowed("mic-1", empty));
  }

  // Mic level smoothing, [0, 1] clamp, NaN/negative safety, 20 Hz throttle,
  // and 0-frame silence suppression.
  {
    PermissionMicLevelTracker tracker;
    float out = -1.0f;

    // Silence from start: 0 frames emitted.
    assert(tracker.SmoothAndClamp(0.0f) == 0.0f);
    assert(!tracker.ShouldEmit(1'000'000, &out));

    // Negative and NaN peaks clamp cleanly to 0.
    assert(tracker.SmoothAndClamp(-0.5f) == 0.0f);
    assert(tracker.SmoothAndClamp(std::numeric_limits<float>::quiet_NaN()) ==
           0.0f);
    assert(!tracker.ShouldEmit(1'100'000, &out));

    // Loud peak (> 1.0 after scaling) clamps to 1.0, rolled average = 0.2.
    const float lv1 = tracker.SmoothAndClamp(1.5f);
    assert(lv1 > 0.19f && lv1 < 0.21f);
    assert(tracker.ShouldEmit(1'200'000, &out));
    assert(out == lv1);

    // Within 50 ms (< 20 Hz): throttled even on large change.
    tracker.SmoothAndClamp(1.5f);
    assert(!tracker.ShouldEmit(1'249'999, &out));

    // At exactly 50 ms: emits updated level.
    assert(tracker.ShouldEmit(1'250'000, &out));
    assert(out > lv1 && out <= 1.0f);

    // Tiny change (< 0.01) after >= 50 ms: suppressed.
    const float steady = tracker.smoothed();
    const float raw_to_hold = steady / zan::kPermissionMicLevelScaler;
    tracker.SmoothAndClamp(raw_to_hold);
    assert(!tracker.ShouldEmit(1'400'000, &out));

    // Decay to silence eventually settles cleanly to 0.0 and then stops.
    int64_t t = 1'500'000;
    bool hit_zero = false;
    for (int i = 0; i < 60; ++i) {
      t += 60'000;
      tracker.SmoothAndClamp(0.0f);
      if (tracker.ShouldEmit(t, &out) && out == 0.0f) {
        hit_zero = true;
        break;
      }
    }
    assert(hit_zero);
    assert(tracker.smoothed() == 0.0f);
    // Further silence emits 0 frames.
    tracker.SmoothAndClamp(0.0f);
    assert(!tracker.ShouldEmit(t + 100'000, &out));

    // Reset clears all state (used on device switch / StopCapture).
    tracker.SmoothAndClamp(1.0f);
    tracker.Reset();
    assert(tracker.smoothed() == 0.0f);
    assert(tracker.last_emitted_level() == 0.0f);
  }
}

void TestPipOcclusionIgnoresShadowRoomAndKeepsCooldown() {
  using zan::ComputePermissionCardBoundsFromWidgetBounds;
  using zan::ComputePermissionCardOccludedByPip;
  using zan::ComputePermissionPromptWidgetBounds;
  using zan::kPermissionCooldownUs;
  using zan::PermissionButtonsSpec;
  using zan::PermissionDelegateOutcome;
  using zan::PermissionGateRejectReason;
  using zan::PermissionPromptDecisionGate;
  using zan::PermissionRect;
  using zan::PermissionRectsIntersect;

  const PermissionRect card{100, 200, 316, 160};
  const PermissionRect outer_widget = ComputePermissionPromptWidgetBounds(card);
  assert(outer_widget == (PermissionRect{48, 148, 420, 264}));
  assert(ComputePermissionCardBoundsFromWidgetBounds(outer_widget) == card);

  // Stage 1: PiP sits 24 DIP right of visible card (x = 100 + 316 + 24 = 440).
  // It intersects the outer 52 DIP shadow halo by 28 DIP (440 < 468), so
  // Chromium's tracker reports outer_widget_occluded=true, yet the visible card
  // is NOT occluded and allow / deny / dismiss must all pass.
  const PermissionRect pip_shadow_only{card.right() + 24, card.y, 200, 120};
  assert(PermissionRectsIntersect(outer_widget, pip_shadow_only));
  assert(!PermissionRectsIntersect(card, pip_shadow_only));
  assert(!ComputePermissionCardOccludedByPip(
      /*outer_widget_occluded=*/true, outer_widget, pip_shadow_only));

  for (const std::string_view act : {"allow", "deny", "dismiss"}) {
    PermissionPromptDecisionGate g;
    const uint64_t pid = g.BeginPrompt(1'000'000, PermissionButtonsSpec{});
    g.SetPipOccluded(
        ComputePermissionCardOccludedByPip(true, outer_widget, pip_shadow_only),
        1'600'000);
    g.RecordOsInputEvent(1, 1'600'000, false, false);
    const auto r = g.EvaluateDecision(pid, act, 1'600'000);
    assert(r.accepted);
  }

  // Stage 2 -> Stage 3: While outer_widget_occluded stays true throughout, PiP
  // moves over the visible card (blocked as kOccludedByPip), then retreats back
  // to 24 DIP away (immediately starts 500ms S4 cooldown; blocked during
  // cooldown and accepted once >= 500ms elapses).
  {
    PermissionPromptDecisionGate g;
    const uint64_t pid = g.BeginPrompt(1'000'000, PermissionButtonsSpec{});

    // Stage 1: shadow-only at t = 1.6s -> not occluded.
    g.SetPipOccluded(
        ComputePermissionCardOccludedByPip(true, outer_widget, pip_shadow_only),
        1'600'000);
    assert(!g.pip_occluded());

    // Stage 2: PiP slides left to cover the visible card at t = 2.0s.
    const PermissionRect pip_over_card{card.right() - 20, card.y, 200, 120};
    assert(PermissionRectsIntersect(outer_widget, pip_over_card));
    assert(PermissionRectsIntersect(card, pip_over_card));
    const bool occ_stage2 =
        ComputePermissionCardOccludedByPip(true, outer_widget, pip_over_card);
    assert(occ_stage2);
    g.SetPipOccluded(occ_stage2, 2'000'000);
    assert(g.pip_occluded());
    g.RecordOsInputEvent(2, 2'100'000, false, false);
    const auto blocked = g.EvaluateDecision(pid, "allow", 2'100'000);
    assert(!blocked.accepted);
    assert(blocked.reason == PermissionGateRejectReason::kOccludedByPip);

    // Stage 3: PiP retreats back to 24 DIP away at t = 3.0s (still intersects
    // outer 52 DIP shadow room, so tracker stays true, but visible card clears).
    const bool occ_stage3 =
        ComputePermissionCardOccludedByPip(true, outer_widget, pip_shadow_only);
    assert(!occ_stage3);
    g.SetPipOccluded(occ_stage3, 3'000'000);
    assert(!g.pip_occluded());

    // Inside 500ms cooldown (t = 3.499999s): cooldown active and click is
    // rejected by kCooldownActive (S1 also resets cooldown to t = 3.499999s).
    const int64_t t_in_cd = 3'000'000 + kPermissionCooldownUs - 1;
    assert(g.IsCooldownActive(t_in_cd));
    assert(!g.IsCooldownActive(3'000'000 + kPermissionCooldownUs));
    g.RecordOsInputEvent(3, t_in_cd, false, false);
    const auto in_cd = g.EvaluateDecision(pid, "allow", t_in_cd);
    assert(!in_cd.accepted);
    assert(in_cd.reason == PermissionGateRejectReason::kCooldownActive);

    // Full 500ms after the S1 cooldown reset -> accepted.
    const int64_t t_after_cd = t_in_cd + kPermissionCooldownUs;
    g.RecordOsInputEvent(4, t_after_cd, false, false);
    const auto after_cd = g.EvaluateDecision(pid, "allow", t_after_cd);
    assert(after_cd.accepted);
    assert(after_cd.outcome == PermissionDelegateOutcome::kAccept);
  }

  // Stage 3 without premature click: accepted at exact 500ms after PiP clears.
  {
    PermissionPromptDecisionGate g;
    const uint64_t pid = g.BeginPrompt(1'000'000, PermissionButtonsSpec{});
    const PermissionRect pip_over_card{card.right() - 20, card.y, 200, 120};
    g.SetPipOccluded(
        ComputePermissionCardOccludedByPip(true, outer_widget, pip_over_card),
        2'000'000);
    g.SetPipOccluded(
        ComputePermissionCardOccludedByPip(true, outer_widget, pip_shadow_only),
        3'000'000);
    g.RecordOsInputEvent(1, 3'000'000 + kPermissionCooldownUs, false, false);
    const auto ok =
        g.EvaluateDecision(pid, "allow", 3'000'000 + kPermissionCooldownUs);
    assert(ok.accepted);
    assert(ok.outcome == PermissionDelegateOutcome::kAccept);
  }

  // Defensive fail-closed / fast-path checks:
  // - outer_widget_occluded=false -> always unoccluded even with overlapping rect.
  assert(!ComputePermissionCardOccludedByPip(
      false, outer_widget, PermissionRect{card.x, card.y, 100, 100}));
  // - outer_widget_occluded=true with missing/empty PiP bounds -> fail closed.
  assert(ComputePermissionCardOccludedByPip(true, outer_widget, std::nullopt));
  assert(ComputePermissionCardOccludedByPip(true, outer_widget,
                                            PermissionRect{0, 0, 0, 0}));
}

void TestPromptFamilyActivationTracker() {
  using zan::PromptFamilyActivationTracker;
  using zan::PromptFamilyMember;
  constexpr int64_t kMs = 1000;
  const std::array specs{
      PermissionRequestButtonSpec{PermissionRequestKind::kNotifications, false,
                                  {}, {}},
  };
  const PermissionButtonsSpec buttons = ComputePermissionButtons(specs);

  // 1) parent active -> synchronous same-family handoff
  //    (OnActivationChanged(kParent, false) requests settle -> synchronous
  //    OnActivationChanged(kPrompt, true)) => should_reset_cooldown == false,
  //    so the very first click after initial 500ms succeeds.
  {
    PermissionPromptDecisionGate gate;
    const uint64_t pid = gate.BeginPrompt(1000 * kMs, buttons);
    PromptFamilyActivationTracker tracker;
    tracker.Reset(/*parent_active=*/true, /*prompt_active=*/false);
    assert(tracker.family_active());

    const auto u_deact =
        tracker.OnActivationChanged(PromptFamilyMember::kParent, false);
    assert(!u_deact.should_reset_cooldown);
    assert(u_deact.schedule_deactivation_settle);
    assert(tracker.family_active());
    assert(tracker.deactivation_pending());

    const auto u_act =
        tracker.OnActivationChanged(PromptFamilyMember::kPrompt, true);
    assert(!u_act.should_reset_cooldown);
    assert(!u_act.schedule_deactivation_settle);
    assert(tracker.family_active());
    assert(!tracker.deactivation_pending());
    assert(!tracker.parent_active() && tracker.prompt_active());

    // First click arrives at 1600ms (>500ms since show) -> accepted immediately.
    gate.RecordOsInputEvent(1u, 1600 * kMs, false, false);
    const auto eval = gate.EvaluateDecision(pid, "allow", 1650 * kMs);
    assert(eval.accepted);
    assert(eval.outcome == PermissionDelegateOutcome::kAccept);
  }

  // 2) parent active -> external app / another browser window -> deferred
  //    CommitPendingDeactivation(false) -> user returns to prompt or parent =>
  //    MUST reset 500ms S1 anti-clickjacking cooldown.
  {
    PermissionPromptDecisionGate gate;
    const uint64_t pid = gate.BeginPrompt(1000 * kMs, buttons);
    PromptFamilyActivationTracker tracker;
    tracker.Reset(/*parent_active=*/true, /*prompt_active=*/false);

    const auto u_deact =
        tracker.OnActivationChanged(PromptFamilyMember::kParent, false);
    assert(!u_deact.should_reset_cooldown);
    assert(u_deact.schedule_deactivation_settle);
    tracker.CommitPendingDeactivation(/*any_family_member_active=*/false);
    assert(!tracker.family_active());
    assert(!tracker.deactivation_pending());

    // User clicks directly on prompt at 2000ms -> external return resets S1!
    const auto u_ret =
        tracker.OnActivationChanged(PromptFamilyMember::kPrompt, true);
    assert(u_ret.should_reset_cooldown);
    assert(!u_ret.schedule_deactivation_settle);
    assert(tracker.family_active());
    gate.ResetCooldown(2000 * kMs);
    gate.RecordOsInputEvent(1u, 2100 * kMs, false, false);
    assert(gate.EvaluateDecision(pid, "allow", 2100 * kMs).reason ==
           PermissionGateRejectReason::kCooldownActive);
  }

  // 3) ShowInactive() while parent is inactive -> return to prompt (click or
  //    FocusPrompt()) => MUST reset 500ms S1 cooldown.
  {
    PermissionPromptDecisionGate gate;
    const uint64_t pid = gate.BeginPrompt(1000 * kMs, buttons);
    PromptFamilyActivationTracker tracker;
    tracker.Reset(/*parent_active=*/false, /*prompt_active=*/false);
    assert(!tracker.family_active());

    const auto u_act =
        tracker.OnActivationChanged(PromptFamilyMember::kPrompt, true);
    assert(u_act.should_reset_cooldown);
    assert(!u_act.schedule_deactivation_settle);
    gate.ResetCooldown(2000 * kMs);
    gate.RecordOsInputEvent(1u, 2200 * kMs, false, false);
    assert(gate.EvaluateDecision(pid, "allow", 2200 * kMs).reason ==
           PermissionGateRejectReason::kCooldownActive);
  }

  // 4) Reverse handoff (kPrompt -> kParent) does NOT reset cooldown, while real
  //    deactivation from kPrompt followed by return to kParent MUST reset S1.
  {
    PromptFamilyActivationTracker tracker;
    tracker.Reset(/*parent_active=*/false, /*prompt_active=*/true);

    // Synchronous kPrompt -> kParent handoff.
    const auto u_deact =
        tracker.OnActivationChanged(PromptFamilyMember::kPrompt, false);
    assert(!u_deact.should_reset_cooldown);
    assert(u_deact.schedule_deactivation_settle);
    const auto u_parent =
        tracker.OnActivationChanged(PromptFamilyMember::kParent, true);
    assert(!u_parent.should_reset_cooldown);
    assert(tracker.family_active() && tracker.parent_active() &&
           !tracker.prompt_active());

    // Switch back to prompt synchronously, then deactivate externally.
    assert(tracker.OnActivationChanged(PromptFamilyMember::kParent, false)
               .schedule_deactivation_settle);
    assert(!tracker.OnActivationChanged(PromptFamilyMember::kPrompt, true)
                .should_reset_cooldown);
    assert(tracker.OnActivationChanged(PromptFamilyMember::kPrompt, false)
               .schedule_deactivation_settle);
    tracker.CommitPendingDeactivation(/*any_family_member_active=*/false);
    assert(!tracker.family_active());
    assert(tracker.OnActivationChanged(PromptFamilyMember::kParent, true)
               .should_reset_cooldown);
    assert(tracker.family_active());
  }

  // 5) Stale settle arriving after a synchronous re-activation must NOT clear
  //    `family_active_` (mirrors stale `seq` / cleared `deactivation_pending_`).
  {
    PromptFamilyActivationTracker tracker;
    tracker.Reset(/*parent_active=*/true, /*prompt_active=*/false);

    const auto u_deact =
        tracker.OnActivationChanged(PromptFamilyMember::kParent, false);
    assert(u_deact.schedule_deactivation_settle);
    assert(!tracker.OnActivationChanged(PromptFamilyMember::kPrompt, true)
                .should_reset_cooldown);
    assert(!tracker.deactivation_pending());

    // Even if a stale CommitPendingDeactivation(false) runs, it is a no-op.
    tracker.CommitPendingDeactivation(/*any_family_member_active=*/false);
    assert(tracker.family_active());
    assert(tracker.prompt_active());
  }
}

void TestPromptCardWindowTargeterHitTestBounds() {
  // DesktopNativeWidgetAura passes target->bounds() in root-window coords
  // (origin 0,0, size = outer widget size). PromptCardWindowTargeter insets by
  // kPermissionCardShadowRoomDip (52 DIP) so card interior clicks pass through
  // while the outer shadow halo remains click-through.
  const PermissionRect card{100, 80, 316, 112};
  const PermissionRect outer = zan::ComputePermissionPromptWidgetBounds(card);
  assert(outer.w == 316 + 2 * zan::kPermissionCardShadowRoomDip);
  assert(outer.h == 112 + 2 * zan::kPermissionCardShadowRoomDip);
  const PermissionRect target_local{0, 0, outer.w, outer.h};
  const PermissionRect hit =
      zan::ComputePermissionCardBoundsFromWidgetBounds(target_local);
  assert((hit == PermissionRect{zan::kPermissionCardShadowRoomDip,
                                zan::kPermissionCardShadowRoomDip, 316, 112}));
  // Interior button point (e.g. Allow button near bottom-right of card) is inside.
  assert(280 >= hit.x && 280 < hit.right() && 140 >= hit.y &&
         140 < hit.bottom());
  // Shadow halo corners are outside.
  assert(!(10 >= hit.x && 10 < hit.right() && 10 >= hit.y && 10 < hit.bottom()));
  assert(!(outer.w - 10 >= hit.x && outer.w - 10 < hit.right()));
}

void TestCooldownResetOnlyOnActualBoundsChange() {
  using zan::ShouldResetPermissionCooldownOnBoundsChange;
  const PermissionRect base{100, 80, 316, 112};

  // Fail-closed when no previous rect has been recorded yet.
  assert(ShouldResetPermissionCooldownOnBoundsChange(std::nullopt, base));

  // 0px no-op must NOT reset cooldown.
  assert(!ShouldResetPermissionCooldownOnBoundsChange(base, base));

  // Any 1px change in x, y, w, or h MUST reset cooldown.
  assert(ShouldResetPermissionCooldownOnBoundsChange(
      base, PermissionRect{101, 80, 316, 112}));
  assert(ShouldResetPermissionCooldownOnBoundsChange(
      base, PermissionRect{100, 81, 316, 112}));
  assert(ShouldResetPermissionCooldownOnBoundsChange(
      base, PermissionRect{100, 80, 317, 112}));
  assert(ShouldResetPermissionCooldownOnBoundsChange(
      base, PermissionRect{100, 80, 316, 113}));

  // End-to-end PermissionPromptDecisionGate: after 500ms, a 0px no-op
  // UpdateAnchor (e.g. BrowserView::Layout() on WA_INACTIVE between LEFTDOWN
  // and LEFTUP) must preserve the elapsed cooldown so the first click succeeds,
  // while a genuine 1px shift resets cooldown and rejects with kCooldownActive.
  constexpr int64_t kMs = 1000;
  const std::array reqs{PermissionRequestButtonSpec{
      .kind = PermissionRequestKind::kNotifications,
      .supports_one_time = false,
      .allow_always_label = {},
      .block_label = {}}};
  const PermissionButtonsSpec buttons = ComputePermissionButtons(reqs);

  {
    PermissionPromptDecisionGate gate;
    const uint64_t pid = gate.BeginPrompt(1000 * kMs, buttons);
    std::optional<PermissionRect> last_card = base;

    // 650ms elapsed; 0px no-op UpdateAnchor arrives right before click release.
    if (ShouldResetPermissionCooldownOnBoundsChange(last_card, base)) {
      gate.ResetCooldown(1650 * kMs);
    }
    gate.RecordOsInputEvent(1u, 1660 * kMs, false, false);
    const auto eval = gate.EvaluateDecision(pid, "allow", 1665 * kMs);
    assert(eval.accepted);
    assert(eval.outcome == PermissionDelegateOutcome::kAccept);
  }

  {
    PermissionPromptDecisionGate gate;
    const uint64_t pid = gate.BeginPrompt(1000 * kMs, buttons);
    std::optional<PermissionRect> last_card = base;
    const PermissionRect shifted{101, 80, 316, 112};

    // 650ms elapsed; genuine 1px card move arrives right before click release.
    if (ShouldResetPermissionCooldownOnBoundsChange(last_card, shifted)) {
      last_card = shifted;
      gate.ResetCooldown(1650 * kMs);
    }
    gate.RecordOsInputEvent(1u, 1660 * kMs, false, false);
    const auto blocked = gate.EvaluateDecision(pid, "allow", 1665 * kMs);
    assert(!blocked.accepted);
    assert(blocked.reason == PermissionGateRejectReason::kCooldownActive);

    // After a fresh 500ms cooldown window passes, click is accepted.
    gate.RecordOsInputEvent(2u, 2200 * kMs, false, false);
    const auto allowed = gate.EvaluateDecision(pid, "allow", 2205 * kMs);
    assert(allowed.accepted);
    assert(allowed.outcome == PermissionDelegateOutcome::kAccept);
  }

  // DecidePermissionPromptReposition: fractional DPI round-trip (125%:
  // requested 420 DIP settles as 422 DIP), OS external drift, 1 DIP target
  // change, and initial invisible positioning.
  {
    using zan::DecidePermissionPromptReposition;
    const PermissionRect card{100, 80, 316, 112};
    const PermissionRect req_420{48, 28, 420, 216};
    const PermissionRect settled_422{48, 28, 422, 216};

    // 1) Initial invisible positioning (Show -> Reposition before ShowInactive):
    //    never flags actual_drifted; needs SetBounds for first requested rect.
    const auto d_init = DecidePermissionPromptReposition(
        std::nullopt, card, std::nullopt, req_420, std::nullopt,
        PermissionRect{0, 0, 0, 0}, /*reset_cooldown_requested=*/false,
        /*widget_visible=*/false);
    assert(d_init.needs_set_bounds);
    assert(!d_init.should_reset_cooldown);

    // 2) 125% DPI round-trip: requested stays 420, actual stays 422 -> no-op,
    //    cooldown preserved and first click accepted.
    {
      PermissionPromptDecisionGate gate;
      const uint64_t pid = gate.BeginPrompt(1000 * kMs, buttons);
      const auto d_dpi = DecidePermissionPromptReposition(
          card, card, req_420, req_420, settled_422, settled_422,
          /*reset_cooldown_requested=*/true, /*widget_visible=*/true);
      assert(!d_dpi.needs_set_bounds);
      assert(!d_dpi.should_reset_cooldown);
      if (d_dpi.should_reset_cooldown) gate.ResetCooldown(1650 * kMs);
      gate.RecordOsInputEvent(1u, 1660 * kMs, false, false);
      assert(gate.EvaluateDecision(pid, "allow", 1665 * kMs).accepted);
    }

    // 3) OS/WM external move: settled was 422, current actual drifted to 423
    //    while target is still 420 -> realign and reset cooldown (kCooldownActive).
    {
      PermissionPromptDecisionGate gate;
      const uint64_t pid = gate.BeginPrompt(1000 * kMs, buttons);
      const PermissionRect drifted_423{49, 28, 422, 216};
      const auto d_drift = DecidePermissionPromptReposition(
          card, card, req_420, req_420, settled_422, drifted_423,
          /*reset_cooldown_requested=*/true, /*widget_visible=*/true);
      assert(d_drift.needs_set_bounds);
      assert(d_drift.should_reset_cooldown);
      if (d_drift.should_reset_cooldown) gate.ResetCooldown(1650 * kMs);
      gate.RecordOsInputEvent(1u, 1660 * kMs, false, false);
      const auto eval = gate.EvaluateDecision(pid, "allow", 1665 * kMs);
      assert(!eval.accepted);
      assert(eval.reason == PermissionGateRejectReason::kCooldownActive);
    }

    // 4) Target moves by 1 DIP (420 -> 421) -> SetBounds + cooldown reset.
    const PermissionRect card_421{101, 80, 316, 112};
    const PermissionRect req_421{49, 28, 420, 216};
    const auto d_move = DecidePermissionPromptReposition(
        card, card_421, req_420, req_421, settled_422, settled_422,
        /*reset_cooldown_requested=*/true, /*widget_visible=*/true);
    assert(d_move.needs_set_bounds);
    assert(d_move.should_reset_cooldown);
  }
}

void TestMicMeterStateAndAnchorSnapshotSync() {
  using zan::ComputeAudioSamplesAbsPeak;
  using zan::kPermissionMicSilentTimeoutUs;
  using zan::MicMeterState;
  using zan::MicMeterStateWireName;
  using zan::PermissionMicStateTracker;
  using zan::ShouldPushPermissionSnapshotAfterReposition;

  static_assert(zan::permission_prompt_wire::kMicState == "micState");
  static_assert(MicMeterStateWireName(MicMeterState::kNone) == "none");
  static_assert(MicMeterStateWireName(MicMeterState::kLive) == "live");
  static_assert(MicMeterStateWireName(MicMeterState::kSilent) == "silent");

  // Absolute-value peak extraction: negative half-cycle detected, NaN/Inf ignored.
  {
    const float kNaN = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    const std::array<float, 0> empty{};
    assert(ComputeAudioSamplesAbsPeak(empty) == 0.0f);

    const std::array<float, 3> neg_only{0.0f, -0.25f, -0.10f};
    assert(ComputeAudioSamplesAbsPeak(neg_only) == 0.25f);

    const std::array<float, 4> mixed{0.12f, -0.35f, 0.20f, -0.05f};
    assert(ComputeAudioSamplesAbsPeak(mixed) == 0.35f);

    const std::array<float, 5> with_non_finite{kNaN, kInf, -kInf, -0.25f, 0.10f};
    assert(ComputeAudioSamplesAbsPeak(with_non_finite) == 0.25f);

    const std::array<float, 3> only_non_finite{kNaN, kInf, -kInf};
    assert(ComputeAudioSamplesAbsPeak(only_non_finite) == 0.0f);
  }

  // 1) Unauthorized / unstarted / stopped -> "none"; negative non-zero sample -> "live".
  {
    PermissionMicStateTracker st;
    assert(st.state() == MicMeterState::kNone);
    assert(MicMeterStateWireName(st.state()) == "none");

    const std::array<float, 2> neg_buf{0.0f, -0.25f};
    const float peak = ComputeAudioSamplesAbsPeak(neg_buf);
    assert(peak == 0.25f);
    assert(st.OnFrame(peak, 1'000'000));
    assert(st.state() == MicMeterState::kLive);
    assert(MicMeterStateWireName(st.state()) == "live");

    // Subsequent non-zero frame keeps "live" without redundant notification.
    assert(!st.OnFrame(0.15f, 1'050'000));
    assert(st.state() == MicMeterState::kLive);

    // Continuous 0.0f frames for < 2.0s stay "live" with 0 notifications.
    int64_t t = 1'050'000;
    for (int i = 0; i < 39; ++i) {
      t += 50'000;  // reaches 3'000'000 (+1.95s after 1'050'000)
      assert(!st.OnFrame(0.0f, t));
      assert(st.state() == MicMeterState::kLive);
    }
    assert(!st.OnFrame(0.0f, 1'050'000 + kPermissionMicSilentTimeoutUs - 1));
    assert(st.state() == MicMeterState::kLive);

    // At exactly >= 2.0s of continuous 0.0f -> transitions to "silent" ONCE.
    assert(st.OnFrame(0.0f, 1'050'000 + kPermissionMicSilentTimeoutUs));
    assert(st.state() == MicMeterState::kSilent);
    assert(MicMeterStateWireName(st.state()) == "silent");

    // Further silence emits 0 state-change notifications (no 20 Hz spam).
    assert(!st.OnFrame(0.0f, 1'050'000 + kPermissionMicSilentTimeoutUs + 50'000));
    assert(!st.OnFrame(0.0f, 1'050'000 + kPermissionMicSilentTimeoutUs + 500'000));
    assert(st.state() == MicMeterState::kSilent);

    // NaN / Inf while silent do NOT falsely wake state back to "live".
    const float kNaN = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    assert(!st.OnFrame(kNaN, 4'000'000));
    assert(!st.OnFrame(kInf, 4'050'000));
    assert(!st.OnFrame(-kInf, 4'100'000));
    assert(st.state() == MicMeterState::kSilent);

    // Any finite non-zero sample immediately restores "live".
    assert(st.OnFrame(ComputeAudioSamplesAbsPeak(neg_buf), 4'150'000));
    assert(st.state() == MicMeterState::kLive);

    // Device switch / StopCapture resets cleanly back to "none".
    st.Reset();
    assert(st.state() == MicMeterState::kNone);
    assert(MicMeterStateWireName(st.state()) == "none");
  }

  // 2) First frame being 0.0f enters "live" and transitions to "silent" at >= 2.0s.
  {
    PermissionMicStateTracker st;
    assert(st.state() == MicMeterState::kNone);
    assert(st.OnFrame(0.0f, 5'000'000));
    assert(st.state() == MicMeterState::kLive);
    assert(!st.OnFrame(0.0f, 5'000'000 + kPermissionMicSilentTimeoutUs - 1));
    assert(st.state() == MicMeterState::kLive);
    assert(st.OnFrame(0.0f, 5'000'000 + kPermissionMicSilentTimeoutUs));
    assert(st.state() == MicMeterState::kSilent);
    assert(!st.OnFrame(0.0f, 5'000'000 + kPermissionMicSilentTimeoutUs + 100'000));
    assert(st.state() == MicMeterState::kSilent);
  }

  // 3) UpdateAnchor snapshot sync policy: push iff anchorEdge or cardWidth
  //    changed while shown and undecided.
  {
    assert(ShouldPushPermissionSnapshotAfterReposition(
        /*prev_flipped_above=*/false, 316, /*next_flipped_above=*/true, 316,
        /*shown=*/true, /*decided=*/false));
    assert(ShouldPushPermissionSnapshotAfterReposition(
        true, 316, false, 316, true, false));
    assert(ShouldPushPermissionSnapshotAfterReposition(
        false, 316, false, 284, true, false));
    assert(!ShouldPushPermissionSnapshotAfterReposition(
        false, 316, false, 316, true, false));
    assert(!ShouldPushPermissionSnapshotAfterReposition(
        false, 316, true, 284, /*shown=*/false, false));
    assert(!ShouldPushPermissionSnapshotAfterReposition(
        false, 316, true, 284, true, /*decided=*/true));
  }
}

}  // namespace

int main() {
  TestRemoteKindTableContainsPermissionPrompt();
  TestClassificationAndFallbacks();
  TestButtonsAndSemantics();
  TestSecurityGateS1ThroughS8();
  TestCardPlacementAllSurfacesAndInvariants();
  TestDynamicCardHeightAndShadowBounds();
  TestDeviceIdAllowlistAndMicLevelTracker();
  TestPipOcclusionIgnoresShadowRoomAndKeepsCooldown();
  TestPromptFamilyActivationTracker();
  TestPromptCardWindowTargeterHitTestBounds();
  TestCooldownResetOnlyOnActualBoundsChange();
  TestMicMeterStateAndAnchorSnapshotSync();
  std::cout << "permission_prompt_policy_test: OK\n";
  return 0;
}
