#include "chrome/browser/ui/zan/zan_split_drop_preview_policy.h"

#include <cassert>
#include <iostream>

using zan::ComputeSplitDropPreviewGeometry;
using zan::ComputeSplitDropPreviewLayerTargets;
using zan::PlanSplitDropPreviewTransition;
using zan::SplitDropPreviewGeometry;
using zan::SplitDropPreviewLayerTargets;
using zan::SplitDropPreviewRect;
using zan::SplitDropPreviewTarget;
using zan::SplitDropPreviewTransitionPlan;

namespace {

void TestGeometryMatchesSplitView() {
  const SplitDropPreviewRect full{8, 8, 1200, 800};
  constexpr int kGap = 16;
  const SplitDropPreviewGeometry geom =
      ComputeSplitDropPreviewGeometry(full, kGap);
  assert(geom.valid);
  assert(geom.effective_gap_dip == kGap);
  // 50/50 of (1200 - 16) = 1184 -> 592 each.
  assert(geom.left_placeholder_rect == (SplitDropPreviewRect{8, 8, 592, 800}));
  assert(geom.right_placeholder_rect ==
         (SplitDropPreviewRect{8 + 592 + 16, 8, 592, 800}));
  assert(geom.left_advance_dip == 592 + 16);
  assert(geom.right_advance_dip == 592 + 16);

  // Odd width: left rounds up, right gets remainder.
  const SplitDropPreviewGeometry odd =
      ComputeSplitDropPreviewGeometry({8, 8, 1201, 800}, kGap);
  assert(odd.valid);
  assert(odd.left_placeholder_rect.w == 593);
  assert(odd.right_placeholder_rect.w == 592);
  assert(odd.left_placeholder_rect.right() + kGap ==
         odd.right_placeholder_rect.x);

  // Empty rect stays invalid.
  assert(!ComputeSplitDropPreviewGeometry({0, 0, 0, 800}, kGap).valid);
}

void TestLayerTargetsContentInvariants() {
  const SplitDropPreviewGeometry geom =
      ComputeSplitDropPreviewGeometry({0, 0, 1000, 700}, 16);
  assert(geom.valid);

  // Neutral: zero clip shift, zero content shift, both placeholders offscreen.
  const auto none =
      ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kNone, geom);
  assert(none.clip_translate_x == 0);
  assert(none.content_translate_x == 0);
  assert(none.left_placeholder_tx == -geom.left_placeholder_rect.w);
  assert(none.left_placeholder_opacity == 0.0f);
  assert(none.right_placeholder_tx == geom.right_placeholder_rect.w);
  assert(none.right_placeholder_opacity == 0.0f);

  // Right preview: clip slides left, content counter-translates right equally
  // so net content offset is 0 (page stays stationary, right edge clips).
  const auto right =
      ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kRight, geom);
  assert(right.clip_translate_x == -geom.right_advance_dip);
  assert(right.content_translate_x == geom.right_advance_dip);
  assert(right.clip_translate_x + right.content_translate_x == 0);
  assert(right.right_placeholder_tx == 0);
  assert(right.right_placeholder_opacity == 1.0f);
  assert(right.left_placeholder_opacity == 0.0f);

  // Left preview: clip slides right, content stays at 0 relative to clip so
  // net content offset == +left_advance_dip (top-left glides with left edge).
  const auto left =
      ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kLeft, geom);
  assert(left.clip_translate_x == geom.left_advance_dip);
  assert(left.content_translate_x == 0);
  assert(left.clip_translate_x + left.content_translate_x ==
         geom.left_advance_dip);
  assert(left.left_placeholder_tx == 0);
  assert(left.left_placeholder_opacity == 1.0f);
  assert(left.right_placeholder_opacity == 0.0f);
}

void TestTransitionPlans() {
  const SplitDropPreviewGeometry geom =
      ComputeSplitDropPreviewGeometry({0, 0, 1000, 700}, 16);

  // Single-stage enter & cancel.
  const auto enter_r = PlanSplitDropPreviewTransition(
      SplitDropPreviewTarget::kNone, SplitDropPreviewTarget::kRight, geom);
  assert(!enter_r.two_stage);
  assert(enter_r.stage1_duration_ms == zan::kSplitDropPreviewSingleDurationMs);
  assert(enter_r.final_targets ==
         ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kRight, geom));

  const auto cancel_r = PlanSplitDropPreviewTransition(
      SplitDropPreviewTarget::kRight, SplitDropPreviewTarget::kNone, geom);
  assert(!cancel_r.two_stage);
  assert(cancel_r.final_targets ==
         ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kNone, geom));

  // Cross-switch Left <-> Right uses 2-stage threaded sequence through kNone
  // so clip_tx + content_tx never opens a gap between clip edge and content.
  const auto r_to_l = PlanSplitDropPreviewTransition(
      SplitDropPreviewTarget::kRight, SplitDropPreviewTarget::kLeft, geom);
  assert(r_to_l.two_stage);
  assert(r_to_l.stage1_duration_ms == zan::kSplitDropPreviewSwitchRetractMs);
  assert(r_to_l.stage2_duration_ms == zan::kSplitDropPreviewSwitchExpandMs);
  assert(r_to_l.stage1_targets ==
         ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kNone, geom));
  assert(r_to_l.final_targets ==
         ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kLeft, geom));

  const auto l_to_r = PlanSplitDropPreviewTransition(
      SplitDropPreviewTarget::kLeft, SplitDropPreviewTarget::kRight, geom);
  assert(l_to_r.two_stage);
  assert(l_to_r.stage1_targets ==
         ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kNone, geom));
  assert(l_to_r.final_targets ==
         ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kRight, geom));
}

}  // namespace

int main() {
  TestGeometryMatchesSplitView();
  TestLayerTargetsContentInvariants();
  TestTransitionPlans();
  std::cout << "SPLIT_DROP_PREVIEW_POLICY_OK\n";
  return 0;
}
