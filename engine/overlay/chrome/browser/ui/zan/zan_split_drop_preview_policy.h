#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DROP_PREVIEW_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DROP_PREVIEW_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace zan {

// Pure, Chromium-free geometry and threaded compositor transition planner for
// Arc-parity no-reflow Split View drop preview.
//
// During a sidebar tab drag over the left or right 25% of the web area:
// - The active page's WebContents keeps its full pre-drag viewport dimensions
//   (zero Layout() / zero DOM reflow).
// - A 3-layer compositor hierarchy animates strictly via threaded TRANSFORM
//   and OPACITY properties on the compositor (cc impl) thread:
//     1. `outer_clip_layer` (static, bounds = active_rect, masks_to_bounds,
//        rounded corners): clips to the full page slot.
//     2. `slide_clip_layer` (bounds = active_rect.size(), masks_to_bounds,
//        rounded corners): threaded TranslateX(`clip_translate_x`).
//     3. `active_container->layer()` (child of `slide_clip_layer`): threaded
//        TranslateX(`content_translate_x`).
//   For right preview: `clip_tx = -right_advance`, `content_tx = +right_advance`
//   so page content stays stationary while its right rounded edge glides left.
//   For left preview: `clip_tx = +left_advance`, `content_tx = 0` so the page's
//   top-left content glides right alongside its moving left rounded edge while
//   the right side is clipped by `outer_clip_layer`.
// - Left and right placeholder cards are sized ONCE to their final 50% split
//   pane dimensions (rasterized once) and slide/fade in via threaded TRANSFORM
//   and OPACITY inside a static clip container.

inline constexpr int kSplitDropPreviewDefaultGapDip = 8;
inline constexpr int kSplitDropPreviewMinRemainingWidthDip = 200;
inline constexpr int kSplitDropPreviewSingleDurationMs = 180;
inline constexpr int kSplitDropPreviewSwitchRetractMs = 85;
inline constexpr int kSplitDropPreviewSwitchExpandMs = 125;

enum class SplitDropPreviewTarget : int {
  kLeft = -1,
  kNone = 0,
  kRight = 1,
};

struct SplitDropPreviewRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;

  int right() const { return x + w; }
  int bottom() const { return y + h; }
  bool IsEmpty() const { return w <= 0 || h <= 0; }
  bool operator==(const SplitDropPreviewRect&) const = default;
};

// Fixed static geometry computed ONCE from `active_rect` and `split_gap_dip`.
// Matches `MultiContentsView::GetViewSizes` 50/50 split pane dimensions.
struct SplitDropPreviewGeometry {
  SplitDropPreviewRect active_rect;
  SplitDropPreviewRect left_placeholder_rect;
  SplitDropPreviewRect right_placeholder_rect;
  int effective_gap_dip = 0;
  int left_advance_dip = 0;
  int right_advance_dip = 0;
  bool valid = false;

  bool operator==(const SplitDropPreviewGeometry&) const = default;
};

struct SplitDropPreviewLayerTargets {
  int clip_translate_x = 0;
  int content_translate_x = 0;
  int left_placeholder_tx = 0;
  float left_placeholder_opacity = 0.0f;
  int right_placeholder_tx = 0;
  float right_placeholder_opacity = 0.0f;

  bool operator==(const SplitDropPreviewLayerTargets&) const = default;
};

struct SplitDropPreviewTransitionPlan {
  bool two_stage = false;
  int stage1_duration_ms = 0;
  int stage2_duration_ms = 0;
  SplitDropPreviewLayerTargets stage1_targets;
  SplitDropPreviewLayerTargets final_targets;

  bool operator==(const SplitDropPreviewTransitionPlan&) const = default;
};

inline SplitDropPreviewGeometry ComputeSplitDropPreviewGeometry(
    const SplitDropPreviewRect& active_rect,
    int split_gap_dip,
    int min_remaining_w = kSplitDropPreviewMinRemainingWidthDip) {
  SplitDropPreviewGeometry out;
  out.active_rect = active_rect;
  if (active_rect.IsEmpty()) {
    return out;
  }

  const int raw_gap =
      split_gap_dip > 0 ? split_gap_dip : kSplitDropPreviewDefaultGapDip;
  const int effective_gap = std::clamp(raw_gap, 0, active_rect.w / 4);
  const int clamped_min_remaining =
      std::clamp(min_remaining_w, 0, active_rect.w / 2);
  const int max_pane_w =
      std::max(0, active_rect.w - effective_gap - clamped_min_remaining);

  const int raw_left_w = static_cast<int>(
      std::lround(0.5 * static_cast<double>(active_rect.w - effective_gap)));
  const int raw_right_w = active_rect.w - effective_gap - raw_left_w;

  const int left_w = std::clamp(raw_left_w, 0, max_pane_w);
  const int right_w = std::clamp(raw_right_w, 0, max_pane_w);
  if (left_w <= 0 || right_w <= 0) {
    return out;
  }

  out.effective_gap_dip = effective_gap;
  out.left_placeholder_rect = {active_rect.x, active_rect.y, left_w,
                               active_rect.h};
  out.right_placeholder_rect = {active_rect.right() - right_w, active_rect.y,
                                right_w, active_rect.h};
  out.left_advance_dip = std::clamp(left_w + effective_gap, 0, active_rect.w);
  out.right_advance_dip = std::clamp(right_w + effective_gap, 0, active_rect.w);
  out.valid = true;
  return out;
}

inline SplitDropPreviewLayerTargets ComputeSplitDropPreviewLayerTargets(
    SplitDropPreviewTarget target,
    const SplitDropPreviewGeometry& geom) {
  SplitDropPreviewLayerTargets out;
  if (!geom.valid) {
    return out;
  }
  const int left_hidden_tx = -geom.left_placeholder_rect.w;
  const int right_hidden_tx = geom.right_placeholder_rect.w;

  switch (target) {
    case SplitDropPreviewTarget::kNone:
      out.clip_translate_x = 0;
      out.content_translate_x = 0;
      out.left_placeholder_tx = left_hidden_tx;
      out.left_placeholder_opacity = 0.0f;
      out.right_placeholder_tx = right_hidden_tx;
      out.right_placeholder_opacity = 0.0f;
      break;
    case SplitDropPreviewTarget::kLeft:
      out.clip_translate_x = geom.left_advance_dip;
      out.content_translate_x = 0;
      out.left_placeholder_tx = 0;
      out.left_placeholder_opacity = 1.0f;
      out.right_placeholder_tx = right_hidden_tx;
      out.right_placeholder_opacity = 0.0f;
      break;
    case SplitDropPreviewTarget::kRight:
      out.clip_translate_x = -geom.right_advance_dip;
      out.content_translate_x = geom.right_advance_dip;
      out.left_placeholder_tx = left_hidden_tx;
      out.left_placeholder_opacity = 0.0f;
      out.right_placeholder_tx = 0;
      out.right_placeholder_opacity = 1.0f;
      break;
  }
  return out;
}

// Plans a 1-stage or 2-stage threaded compositor transition.
// Direct Left <-> Right switches pass through neutral (kNone) in stage 1 so
// `clip_translate_x + content_translate_x` never opens a gap on the page edge.
inline SplitDropPreviewTransitionPlan PlanSplitDropPreviewTransition(
    SplitDropPreviewTarget from_target,
    SplitDropPreviewTarget to_target,
    const SplitDropPreviewGeometry& geom) {
  SplitDropPreviewTransitionPlan plan;
  plan.final_targets = ComputeSplitDropPreviewLayerTargets(to_target, geom);
  if (!geom.valid || from_target == to_target) {
    return plan;
  }
  const bool is_cross_switch =
      (from_target == SplitDropPreviewTarget::kLeft &&
       to_target == SplitDropPreviewTarget::kRight) ||
      (from_target == SplitDropPreviewTarget::kRight &&
       to_target == SplitDropPreviewTarget::kLeft);
  if (is_cross_switch) {
    plan.two_stage = true;
    plan.stage1_duration_ms = kSplitDropPreviewSwitchRetractMs;
    plan.stage2_duration_ms = kSplitDropPreviewSwitchExpandMs;
    plan.stage1_targets =
        ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kNone, geom);
  } else {
    plan.two_stage = false;
    plan.stage1_duration_ms = kSplitDropPreviewSingleDurationMs;
    plan.stage1_targets = plan.final_targets;
  }
  return plan;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DROP_PREVIEW_POLICY_H_
