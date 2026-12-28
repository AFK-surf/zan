#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_RESIZE_GRIP_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_RESIZE_GRIP_H_

#include <optional>

#include "base/functional/callback.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/animation/animation_delegate.h"
#include "ui/gfx/animation/slide_animation.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/view_targeter_delegate.h"
#include "ui/views/view_tracker.h"

namespace zan {

inline constexpr int kZanSidebarResizeStripGripViewId = 0x5A414E02;
inline constexpr int kZanSidebarResizeGapGripViewId = 0x5A414E03;
inline constexpr int kZanSidebarResizeStripBgViewId = 0x5A414E04;

// Makes the sidebar's resize handle visible and as wide as it looks. Chromium's
// views::ResizeArea is a transparent strip inside the sidebar's region, which
// leaves the frame gap between the sidebar and the web card dead. Two of these
// views cover the whole seam and hand every pointer and touch event to that
// one ResizeArea, so width, snapping and pinning stay where they are decided:
//
//   kStrip fills the ResizeArea itself (its only laid-out child).
//   kGap   fills the frame gap beside the web card in MultiContentsView.
//
// While the pointer rests on either, or a drag is under way, a rounded bar
// fades in: in the gap when the sidebar is docked to it, and beside the card
// when the sidebar floats over the page. The gap passes events through
// whenever no docked sidebar touches it.
class SidebarResizeGrip : public views::View,
                          public views::ViewObserver,
                          public views::ViewTargeterDelegate,
                          public gfx::AnimationDelegate {
  METADATA_HEADER(SidebarResizeGrip, views::View)

 public:
  enum class Role { kStrip, kGap };
  using FrameColor = base::RepeatingCallback<std::optional<SkColor>()>;

  SidebarResizeGrip(Role role, FrameColor frame_color);
  SidebarResizeGrip(const SidebarResizeGrip&) = delete;
  SidebarResizeGrip& operator=(const SidebarResizeGrip&) = delete;
  ~SidebarResizeGrip() override;

  // True on a docked kStrip narrowed to 4 DIP beside the web card when the
  // frame gap is claimed: paints the 2 DIP docked frame-color bar centered in
  // the strip (`[1, 3)`).
  void SetSeamClaimed(bool claimed);
  bool seam_claimed() const { return seam_claimed_; }
  void SetTrailingSide(bool trailing_side);
  bool trailing_side() const { return trailing_side_; }
  // Width (DIP) of the inner side of the ResizeArea that overlaps ZanShellView
  // for pointer passthrough. Background, card-side shadow, and the hover bar
  // stay strictly inside the uncovered outer sub-band (`width() - dip`).
  void SetInnerPassthroughDip(int dip);
  int inner_passthrough_dip() const { return inner_passthrough_dip_; }

  // views::View:
  bool GetCanProcessEventsWithinSubtree() const override;
  ui::Cursor GetCursor(const ui::MouseEvent& event) override;
  bool OnMousePressed(const ui::MouseEvent& event) override;
  bool OnMouseDragged(const ui::MouseEvent& event) override;
  void OnMouseReleased(const ui::MouseEvent& event) override;
  void OnMouseCaptureLost() override;
  void OnMouseEntered(const ui::MouseEvent& event) override;
  void OnMouseExited(const ui::MouseEvent& event) override;
  void OnGestureEvent(ui::GestureEvent* event) override;
  void OnPaint(gfx::Canvas* canvas) override;
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
  void VisibilityChanged(views::View* starting_from, bool is_visible) override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;

  // views::ViewTargeterDelegate:
  bool DoesIntersectRect(const views::View* target,
                         const gfx::Rect& rect) const override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // gfx::AnimationDelegate:
  void AnimationProgressed(const gfx::Animation* animation) override;
  void AnimationEnded(const gfx::Animation* animation) override;

 private:
  // The other grip of this window, if it has one.
  SidebarResizeGrip* Peer();
  // The gap grip that this strip is docked to, or the strip docked to this gap.
  SidebarResizeGrip* DockedPeer();
  // The ResizeArea that takes this grip's events.
  views::View* ResizeArea();

  bool dragging() const { return drag_area_.view() != nullptr; }
  void RememberPosition(gfx::Point point);
  void FinishDrag();
  void InterruptDrag();
  void SetHovered(bool hovered);
  void EngagementChanged();
  // Layout moves the sidebar and the page one after the other; whether they
  // touch is only meaningful once both are placed.
  void RefreshAfterLayout();
  void ResetBar();
  void SyncUncoveredStripBackground();
  void Refresh(bool engaged, bool dragging, double inherited_opacity);
  void FadeIn();

  const Role role_;
  const FrameColor frame_color_;
  views::ViewTracker peer_;
  // A gesture ends on the ResizeArea it began on, wherever layout has moved
  // the two grips since.
  views::ViewTracker drag_area_;
  gfx::Point last_screen_position_;
  // The strip moves with its ResizeArea between the docked edge and the card's
  // side without changing its own bounds, so it watches the area's.
  base::ScopedObservation<views::View, views::ViewObserver> area_observation_{
      this};
  bool hovered_ = false;
  bool docked_ = false;
  bool seam_claimed_ = false;
  bool trailing_side_ = false;
  int inner_passthrough_dip_ = 0;
  bool shown_ = false;
  base::OneShotTimer show_delay_;
  base::OneShotTimer after_layout_;
  gfx::SlideAnimation fade_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_RESIZE_GRIP_H_
