#include <cassert>
#include <cstdio>
#include <initializer_list>

#include "chrome/browser/ui/zan/zan_remote_pointer_policy.h"

namespace {

int g_checks = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      return 1;                                                            \
    }                                                                      \
  } while (0)

// Test-only reference model mirroring `ZanRemoteInputViewWin`'s pointer press
// lifecycle to verify the 1-to-1 press termination invariant across sequences.
struct RemotePointerLifecycleModel {
  struct Step {
    bool forwarded_move = false;
    bool forwarded_up = false;
    bool used_off_surface_coords = false;
    bool sent_capture_lost = false;
    bool scheduled_post_collapse_sync = false;
  };

  bool forward_shortcuts = true;
  bool is_drawn = true;
  bool widget_visible = true;
  bool has_active_press = false;
  bool has_dragged = false;
  int total_presses = 0;
  int total_releases = 0;
  int total_capture_losts = 0;

  bool Press() {
    if (!is_drawn || !widget_visible) {
      return false;
    }
    has_active_press = true;
    has_dragged = false;
    ++total_presses;
    return true;
  }

  Step DragMove(bool point_inside_surface = false) {
    Step out;
    if (!is_drawn &&
        !zan::ShouldAcceptHiddenRemotePointerEvent(
            has_active_press, has_dragged, forward_shortcuts,
            /*is_drag_or_release=*/true, widget_visible)) {
      return out;
    }
    if (has_active_press) {
      has_dragged = true;
    }
    out.forwarded_move = true;
    out.used_off_surface_coords = zan::ShouldRewriteHiddenRemotePointerLocation(
        is_drawn, /*is_drag_or_release=*/true, point_inside_surface);
    return out;
  }

  Step Release(bool point_inside_surface = false,
               uint32_t remaining_button_mask = 0u) {
    Step out;
    if (!is_drawn &&
        !zan::ShouldAcceptHiddenRemotePointerEvent(
            has_active_press, has_dragged, forward_shortcuts,
            /*is_drag_or_release=*/true, widget_visible)) {
      return out;
    }
    if (!has_active_press) {
      return out;
    }
    out.forwarded_up = true;
    out.used_off_surface_coords = zan::ShouldRewriteHiddenRemotePointerLocation(
        is_drawn, /*is_drag_or_release=*/true, point_inside_surface);
    has_active_press = false;
    has_dragged = false;
    ++total_releases;
    if (zan::ShouldCancelRemainingButtonsOnHiddenRelease(
            is_drawn, remaining_button_mask)) {
      out.sent_capture_lost = true;
    }
    return out;
  }

  Step SetDrawn(bool drawn) {
    Step out;
    is_drawn = drawn;
    if (is_drawn) {
      return out;
    }
    if (!has_active_press) {
      has_dragged = false;
      return out;
    }
    switch (zan::DecideHiddenRemotePointerAction(has_active_press, has_dragged,
                                                 forward_shortcuts,
                                                 widget_visible)) {
      case zan::HiddenRemotePointerAction::kContinueHiddenGesture:
        out.scheduled_post_collapse_sync = true;
        break;
      case zan::HiddenRemotePointerAction::kCancelCapture:
        has_active_press = false;
        has_dragged = false;
        out.sent_capture_lost = true;
        ++total_capture_losts;
        break;
      case zan::HiddenRemotePointerAction::kNone:
        break;
    }
    return out;
  }

  Step PostCollapseSync() {
    Step out;
    if (is_drawn ||
        zan::DecideHiddenRemotePointerAction(has_active_press, has_dragged,
                                             forward_shortcuts,
                                             widget_visible) !=
            zan::HiddenRemotePointerAction::kContinueHiddenGesture) {
      return out;
    }
    out.forwarded_move = true;
    out.used_off_surface_coords = true;
    return out;
  }

  Step Interrupt(bool next_widget_visible = true) {
    Step out;
    widget_visible = next_widget_visible;
    if (!has_active_press) {
      has_dragged = false;
      return out;
    }
    has_active_press = false;
    has_dragged = false;
    out.sent_capture_lost = true;
    ++total_capture_losts;
    return out;
  }

  bool InvariantBalancedWhenIdle() const {
    return !has_active_press &&
           total_presses == total_releases + total_capture_losts;
  }
};

int TestHoverFlyoutDragSurvivesHideAndReleasesCleanly() {
  RemotePointerLifecycleModel m;
  m.forward_shortcuts = true;

  CHECK(m.Press());
  auto move1 = m.DragMove(/*point_inside_surface=*/true);
  CHECK(move1.forwarded_move && !move1.used_off_surface_coords);

  auto hide = m.SetDrawn(false);
  CHECK(hide.scheduled_post_collapse_sync && !hide.sent_capture_lost);
  CHECK(m.has_active_press && m.has_dragged);

  auto sync = m.PostCollapseSync();
  CHECK(sync.forwarded_move && sync.used_off_surface_coords);

  // Dragging outside the hidden sidebar footprint (e.g. right edge) preserves
  // real view-local coordinates untouched.
  auto move_outside = m.DragMove(/*point_inside_surface=*/false);
  CHECK(move_outside.forwarded_move && !move_outside.used_off_surface_coords);

  // Dragging back inside the hidden sidebar footprint rewrites to off-surface.
  auto move_inside = m.DragMove(/*point_inside_surface=*/true);
  CHECK(move_inside.forwarded_move && move_inside.used_off_surface_coords);

  auto up_outside = m.Release(/*point_inside_surface=*/false);
  CHECK(up_outside.forwarded_up && !up_outside.used_off_surface_coords &&
        !up_outside.sent_capture_lost);
  CHECK(m.InvariantBalancedWhenIdle());
  CHECK(m.total_presses == 1 && m.total_releases == 1 &&
        m.total_capture_losts == 0);

  // Late post-collapse sync after release must be a no-op.
  auto late_sync = m.PostCollapseSync();
  CHECK(!late_sync.forwarded_move);
  // A subsequent hide/interrupt with no press must not double-cancel.
  auto idle_int = m.Interrupt(false);
  CHECK(!idle_int.sent_capture_lost);
  CHECK(m.InvariantBalancedWhenIdle());
  return 0;
}

int TestHiddenReleaseOverUncoveredSidebarFootprintUsesOffSurfaceCoords() {
  RemotePointerLifecycleModel m;
  m.forward_shortcuts = true;
  CHECK(m.Press());
  CHECK(m.DragMove(/*point_inside_surface=*/true).forwarded_move);
  CHECK(m.SetDrawn(false).scheduled_post_collapse_sync);

  auto up_inside = m.Release(/*point_inside_surface=*/true);
  CHECK(up_inside.forwarded_up && up_inside.used_off_surface_coords &&
        !up_inside.sent_capture_lost);
  CHECK(m.InvariantBalancedWhenIdle());
  return 0;
}

int TestHiddenDragInterruptedByCaptureLossOrWidgetHideOrTeardown() {
  for (bool next_widget_visible : {true, false}) {
    RemotePointerLifecycleModel m;
    m.forward_shortcuts = true;
    CHECK(m.Press());
    CHECK(m.DragMove(/*point_inside_surface=*/false).forwarded_move);
    CHECK(m.SetDrawn(false).scheduled_post_collapse_sync);

    auto lost = m.Interrupt(next_widget_visible);
    CHECK(lost.sent_capture_lost);
    CHECK(m.InvariantBalancedWhenIdle());
    CHECK(m.total_presses == 1 && m.total_releases == 0 &&
          m.total_capture_losts == 1);

    CHECK(!m.DragMove(/*point_inside_surface=*/false).forwarded_move);
    CHECK(!m.Release(/*point_inside_surface=*/false).forwarded_up);
    CHECK(!m.PostCollapseSync().forwarded_move);
    CHECK(!m.Interrupt(false).sent_capture_lost);
    CHECK(m.InvariantBalancedWhenIdle());
  }
  return 0;
}

int TestPressWithoutDragCancelsOnHide() {
  RemotePointerLifecycleModel m;
  m.forward_shortcuts = true;
  CHECK(m.Press());
  auto hide = m.SetDrawn(false);
  CHECK(hide.sent_capture_lost && !hide.scheduled_post_collapse_sync);
  CHECK(m.InvariantBalancedWhenIdle());
  CHECK(m.total_releases == 0 && m.total_capture_losts == 1);
  CHECK(!m.DragMove(/*point_inside_surface=*/false).forwarded_move);
  CHECK(!m.Release(/*point_inside_surface=*/false).forwarded_up);
  return 0;
}

int TestNonSidebarSurfaceCancelsOnHideEvenAfterDrag() {
  RemotePointerLifecycleModel m;
  m.forward_shortcuts = false;
  CHECK(m.Press());
  CHECK(m.DragMove(/*point_inside_surface=*/true).forwarded_move);
  auto hide = m.SetDrawn(false);
  CHECK(hide.sent_capture_lost && !hide.scheduled_post_collapse_sync);
  CHECK(m.InvariantBalancedWhenIdle());
  CHECK(!m.DragMove(/*point_inside_surface=*/false).forwarded_move);
  CHECK(!m.Release(/*point_inside_surface=*/false).forwarded_up);
  return 0;
}

int TestReshowMidDragRestoresLocalCoordinates() {
  RemotePointerLifecycleModel m;
  m.forward_shortcuts = true;
  CHECK(m.Press());
  CHECK(m.DragMove(/*point_inside_surface=*/true).forwarded_move);
  CHECK(m.SetDrawn(false).scheduled_post_collapse_sync);
  CHECK(m.DragMove(/*point_inside_surface=*/true).used_off_surface_coords);

  auto show = m.SetDrawn(true);
  CHECK(!show.sent_capture_lost && !show.scheduled_post_collapse_sync);
  CHECK(!m.PostCollapseSync().forwarded_move);

  auto move_visible = m.DragMove(/*point_inside_surface=*/true);
  CHECK(move_visible.forwarded_move && !move_visible.used_off_surface_coords);
  auto up_visible = m.Release(/*point_inside_surface=*/true);
  CHECK(up_visible.forwarded_up && !up_visible.used_off_surface_coords);
  CHECK(m.InvariantBalancedWhenIdle());
  return 0;
}

int TestHiddenChordedReleaseCancelsRemainingButtons() {
  RemotePointerLifecycleModel m;
  m.forward_shortcuts = true;
  CHECK(m.Press());
  CHECK(m.DragMove(/*point_inside_surface=*/false).forwarded_move);
  CHECK(m.SetDrawn(false).scheduled_post_collapse_sync);

  auto up =
      m.Release(/*point_inside_surface=*/false, /*remaining_button_mask=*/0x2u);
  CHECK(up.forwarded_up && !up.used_off_surface_coords && up.sent_capture_lost);
  CHECK(m.InvariantBalancedWhenIdle());
  return 0;
}

int TestPredicateMatrix() {
  using Action = zan::HiddenRemotePointerAction;
  CHECK(zan::kHiddenRemotePointerCoord == -1);
  CHECK(zan::kHiddenRemotePointerSyncDelayMs >= 16);

  CHECK(zan::DecideHiddenRemotePointerAction(false, true, true, true) ==
        Action::kNone);
  CHECK(zan::DecideHiddenRemotePointerAction(true, true, true, true) ==
        Action::kContinueHiddenGesture);
  CHECK(zan::DecideHiddenRemotePointerAction(true, false, true, true) ==
        Action::kCancelCapture);
  CHECK(zan::DecideHiddenRemotePointerAction(true, true, false, true) ==
        Action::kCancelCapture);
  CHECK(zan::DecideHiddenRemotePointerAction(true, true, true, false) ==
        Action::kCancelCapture);

  CHECK(!zan::ShouldAcceptHiddenRemotePointerEvent(true, true, true, false,
                                                   true));
  CHECK(zan::ShouldAcceptHiddenRemotePointerEvent(true, true, true, true,
                                                  true));
  CHECK(!zan::ShouldAcceptHiddenRemotePointerEvent(true, true, true, true,
                                                   false));

  CHECK(!zan::ShouldRewriteHiddenRemotePointerLocation(true, true, true));
  CHECK(!zan::ShouldRewriteHiddenRemotePointerLocation(true, true, false));
  CHECK(!zan::ShouldRewriteHiddenRemotePointerLocation(false, false, true));
  CHECK(!zan::ShouldRewriteHiddenRemotePointerLocation(false, true, false));
  CHECK(zan::ShouldRewriteHiddenRemotePointerLocation(false, true, true));

  CHECK(!zan::ShouldCancelRemainingButtonsOnHiddenRelease(true, 0x2u));
  CHECK(!zan::ShouldCancelRemainingButtonsOnHiddenRelease(false, 0u));
  CHECK(zan::ShouldCancelRemainingButtonsOnHiddenRelease(false, 0x2u));
  return 0;
}

int TestMacHiddenRemotePointerCoordinateMapping() {
  // Cocoa window-space frame (origin=(10, 20), size=(240, 600)) has top at y=620.
  // Visible drag inside surface maps directly to flipped local coords without rewrite.
  const auto vis_inside = zan::ResolveMacHiddenRemotePointerLocalPoint(
      10.0, 20.0, 240.0, 600.0, 60.0, 520.0, /*is_drawn=*/true,
      /*is_drag_or_release=*/true);
  CHECK(vis_inside.x == 50.0 && vis_inside.y == 100.0 &&
        !vis_inside.rewritten_off_surface);

  // Hidden drag outside last drawn frame (e.g. over webview to the right) preserves
  // exact flipped local coordinates relative to last drawn frame.
  const auto hid_outside = zan::ResolveMacHiddenRemotePointerLocalPoint(
      10.0, 20.0, 240.0, 600.0, 310.0, 520.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true);
  CHECK(hid_outside.x == 300.0 && hid_outside.y == 100.0 &&
        !hid_outside.rewritten_off_surface);

  // Hidden drag outside window bounds (negative X or past right edge) stays exact.
  const auto hid_neg = zan::ResolveMacHiddenRemotePointerLocalPoint(
      0.0, 0.0, 240.0, 600.0, -40.0, 500.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true);
  CHECK(hid_neg.x == -40.0 && hid_neg.y == 100.0 &&
        !hid_neg.rewritten_off_surface);

  // Hidden drag back inside last drawn frame rewrites to off-surface sentinel (-1, -1).
  const auto hid_inside = zan::ResolveMacHiddenRemotePointerLocalPoint(
      10.0, 20.0, 240.0, 600.0, 60.0, 520.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true);
  CHECK(hid_inside.x == zan::kHiddenRemotePointerCoord &&
        hid_inside.y == zan::kHiddenRemotePointerCoord &&
        hid_inside.rewritten_off_surface);

  // Half-open boundary [0, w) x [0, h): (0, 0) is inside, (w, 0) and (0, h) are outside.
  const auto hid_origin = zan::ResolveMacHiddenRemotePointerLocalPoint(
      10.0, 20.0, 240.0, 600.0, 10.0, 620.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true);
  CHECK(hid_origin.rewritten_off_surface &&
        hid_origin.x == zan::kHiddenRemotePointerCoord &&
        hid_origin.y == zan::kHiddenRemotePointerCoord);

  const auto hid_right_edge = zan::ResolveMacHiddenRemotePointerLocalPoint(
      10.0, 20.0, 240.0, 600.0, 250.0, 620.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true);
  CHECK(!hid_right_edge.rewritten_off_surface && hid_right_edge.x == 240.0 &&
        hid_right_edge.y == 0.0);

  const auto hid_bottom_edge = zan::ResolveMacHiddenRemotePointerLocalPoint(
      10.0, 20.0, 240.0, 600.0, 10.0, 20.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true);
  CHECK(!hid_bottom_edge.rewritten_off_surface && hid_bottom_edge.x == 0.0 &&
        hid_bottom_edge.y == 600.0);

  // Unflipped view uses Y-up local coordinate (win_y - frame_y).
  const auto unflipped = zan::ResolveMacHiddenRemotePointerLocalPoint(
      10.0, 20.0, 240.0, 600.0, 310.0, 120.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true, /*is_flipped=*/false);
  CHECK(!unflipped.rewritten_off_surface && unflipped.x == 300.0 &&
        unflipped.y == 100.0);

  // Empty/invalid last drawn frame while hidden rewrites to off-surface sentinel.
  const auto empty_frame = zan::ResolveMacHiddenRemotePointerLocalPoint(
      0.0, 0.0, 0.0, 0.0, 300.0, 500.0, /*is_drawn=*/false,
      /*is_drag_or_release=*/true);
  CHECK(empty_frame.rewritten_off_surface &&
        empty_frame.x == zan::kHiddenRemotePointerCoord &&
        empty_frame.y == zan::kHiddenRemotePointerCoord);

  return 0;
}

}  // namespace

int main() {
  if (TestHoverFlyoutDragSurvivesHideAndReleasesCleanly() != 0) return 1;
  if (TestHiddenReleaseOverUncoveredSidebarFootprintUsesOffSurfaceCoords() != 0)
    return 1;
  if (TestHiddenDragInterruptedByCaptureLossOrWidgetHideOrTeardown() != 0)
    return 1;
  if (TestPressWithoutDragCancelsOnHide() != 0) return 1;
  if (TestNonSidebarSurfaceCancelsOnHideEvenAfterDrag() != 0) return 1;
  if (TestReshowMidDragRestoresLocalCoordinates() != 0) return 1;
  if (TestHiddenChordedReleaseCancelsRemainingButtons() != 0) return 1;
  if (TestPredicateMatrix() != 0) return 1;
  if (TestMacHiddenRemotePointerCoordinateMapping() != 0) return 1;
  std::printf("remote_pointer_policy_test: OK (%d checks passed)\n", g_checks);
  return 0;
}
