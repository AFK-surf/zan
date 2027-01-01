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

}  // namespace

int main() {
  TestRemoteKindTableContainsPermissionPrompt();
  TestClassificationAndFallbacks();
  TestButtonsAndSemantics();
  TestSecurityGateS1ThroughS8();
  TestCardPlacementAllSurfacesAndInvariants();
  std::cout << "permission_prompt_policy_test: OK\n";
  return 0;
}
