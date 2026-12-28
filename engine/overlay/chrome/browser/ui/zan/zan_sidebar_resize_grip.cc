#include "chrome/browser/ui/zan/zan_sidebar_resize_grip.h"

#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/i18n/rtl.h"
#include "base/time/time.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/ui/zan/zan_sidebar_resize_policy.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/types/event_type.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view_targeter.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

SkColor WithOpacity(uint32_t argb, double opacity) {
  const SkColor color = static_cast<SkColor>(argb);
  return SkColorSetA(color, static_cast<U8CPU>(SkColorGetA(color) * opacity + 0.5));
}

}  // namespace

SidebarResizeGrip::SidebarResizeGrip(Role role, FrameColor frame_color)
    : role_(role), frame_color_(std::move(frame_color)) {
  SetID(role_ == Role::kStrip ? kZanSidebarResizeStripGripViewId
                              : kZanSidebarResizeGapGripViewId);
  if (role_ == Role::kGap) {
    SetEventTargeter(std::make_unique<views::ViewTargeter>(this));
  }
  // Its own layer keeps the bar above the card's shadow and corner pieces.
  SetPaintToLayer();
  layer()->SetFillsBoundsOpaquely(false);
  GetViewAccessibility().SetIsIgnored(true);
  fade_.SetSlideDuration(base::Milliseconds(kSidebarResizeBarFadeMs));
  fade_.SetTweenType(gfx::Tween::EASE_IN_OUT);
}

SidebarResizeGrip::~SidebarResizeGrip() = default;

void SidebarResizeGrip::SetSeamClaimed(bool claimed) {
  if (role_ != Role::kStrip || seam_claimed_ == claimed) {
    return;
  }
  seam_claimed_ = claimed;
  SchedulePaint();
  EngagementChanged();
}

void SidebarResizeGrip::SetTrailingSide(bool trailing_side) {
  if (trailing_side_ == trailing_side) {
    return;
  }
  trailing_side_ = trailing_side;
  SyncUncoveredStripBackground();
  SchedulePaint();
  RefreshAfterLayout();
}

void SidebarResizeGrip::SetInnerPassthroughDip(int dip) {
  const int safe = dip > 0 ? dip : 0;
  if (role_ != Role::kStrip || inner_passthrough_dip_ == safe) {
    return;
  }
  inner_passthrough_dip_ = safe;
  SyncUncoveredStripBackground();
  SchedulePaint();
}

void SidebarResizeGrip::SyncUncoveredStripBackground() {
  if (role_ != Role::kStrip || !parent()) {
    return;
  }
  views::View* bg = parent()->GetViewByID(kZanSidebarResizeStripBgViewId);
  if (!bg) {
    return;
  }
  const int uncovered_w =
      width() > inner_passthrough_dip_ ? (width() - inner_passthrough_dip_) : 0;
  const int visual_x = trailing_side_ ? 0 : inner_passthrough_dip_;
  bg->SetBoundsRect(gfx::Rect(visual_x, 0, uncovered_w, height()));
}

bool SidebarResizeGrip::GetCanProcessEventsWithinSubtree() const {
  // Both CanAcceptEvent and View::OnEvent check this for the pressed
  // handler, even after layout moves the gap away from the sidebar.
  return (dragging() || const_cast<SidebarResizeGrip*>(this)->ResizeArea()) &&
         views::View::GetCanProcessEventsWithinSubtree();
}

bool SidebarResizeGrip::DoesIntersectRect(const views::View* target,
                                          const gfx::Rect& rect) const {
  // New hits still pass through the undocked gap during capture.
  return views::ViewTargeterDelegate::DoesIntersectRect(target, rect) &&
         const_cast<SidebarResizeGrip*>(this)->ResizeArea();
}

ui::Cursor SidebarResizeGrip::GetCursor(const ui::MouseEvent& event) {
  return ResizeArea() ? ui::Cursor(ui::mojom::CursorType::kEastWestResize)
                      : ui::Cursor();
}

bool SidebarResizeGrip::OnMousePressed(const ui::MouseEvent& event) {
  views::View* area = ResizeArea();
  if (!area || dragging()) {
    return false;
  }
  ui::MouseEvent forwarded(event, static_cast<views::View*>(this), area);
  if (!area->OnMousePressed(forwarded)) {
    return false;
  }
  drag_area_.SetView(area);
  RememberPosition(event.location());
  EngagementChanged();
  return true;
}

bool SidebarResizeGrip::OnMouseDragged(const ui::MouseEvent& event) {
  views::View* area = drag_area_.view();
  if (!area || !event.IsLeftMouseButton()) {
    return false;
  }
  RememberPosition(event.location());
  ui::MouseEvent forwarded(event, static_cast<views::View*>(this), area);
  return area->OnMouseDragged(forwarded);
}

void SidebarResizeGrip::OnMouseReleased(const ui::MouseEvent& event) {
  if (views::View* area = drag_area_.view()) {
    ui::MouseEvent forwarded(event, static_cast<views::View*>(this), area);
    FinishDrag();
    area->OnMouseReleased(forwarded);
  }
}

void SidebarResizeGrip::OnMouseCaptureLost() {
  InterruptDrag();
}

void SidebarResizeGrip::OnMouseEntered(const ui::MouseEvent& event) {
  SetHovered(true);
}

void SidebarResizeGrip::OnMouseExited(const ui::MouseEvent& event) {
  SetHovered(false);
}

void SidebarResizeGrip::OnGestureEvent(ui::GestureEvent* event) {
  if (dragging() && event->type() == ui::EventType::kGestureTapDown) {
    return;
  }
  const bool begins = event->type() == ui::EventType::kGestureTapDown ||
                      event->type() == ui::EventType::kGestureScrollBegin;
  if (begins && !dragging()) {
    drag_area_.SetView(ResizeArea());
    if (dragging()) {
      EngagementChanged();
    }
  }
  views::View* area = drag_area_.view();
  if (!area) {
    return;
  }
  ui::GestureEvent forwarded(*event, static_cast<views::View*>(this), area);
  if (event->type() == ui::EventType::kGestureEnd) {
    FinishDrag();
  } else if (begins || event->type() == ui::EventType::kGestureScrollUpdate) {
    RememberPosition(event->location());
  }
  area->OnGestureEvent(&forwarded);
  if (forwarded.handled()) {
    event->SetHandled();
  }
}

void SidebarResizeGrip::OnPaint(gfx::Canvas* canvas) {
  const double opacity = fade_.GetCurrentValue();
  const bool claimed_strip = role_ == Role::kStrip && seam_claimed_;
  const SidebarResizeBar bar = ComputeSidebarResizeBar(
      width(), height(), claimed_strip, inner_passthrough_dip_, trailing_side_);
  if (opacity <= 0.0 || bar.empty()) {
    return;
  }
  SkColor frame = SK_ColorWHITE;
  if (const auto color = frame_color_.Run()) {
    frame = *color;
  } else if (const ui::ColorProvider* provider = GetColorProvider()) {
    frame = provider->GetColor(ui::kColorFrameActive);
  }
  const uint32_t frame_rgb = static_cast<uint32_t>(frame) & 0xFFFFFF;
  const gfx::RectF rect(bar.x, bar.y, bar.w, bar.h);
  const float radius = bar.w / 2.0f;
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  if (role_ == Role::kGap || claimed_strip) {
    flags.setColor(WithOpacity(SidebarResizeBarColor(frame_rgb), opacity));
    canvas->DrawRoundRect(rect, radius, flags);
    return;
  }
  const SidebarResizeBarOverPage colors =
      SidebarResizeBarOverPageColors(frame_rgb);
  flags.setColor(WithOpacity(colors.fill, opacity));
  canvas->DrawRoundRect(rect, radius, flags);
  gfx::RectF outline = rect;
  outline.Inset(0.5f);
  flags.setStyle(cc::PaintFlags::kStroke_Style);
  flags.setStrokeWidth(1.0f);
  flags.setColor(WithOpacity(colors.outline, opacity));
  canvas->DrawRoundRect(outline, radius - 0.5f, flags);
}

void SidebarResizeGrip::OnBoundsChanged(const gfx::Rect& previous_bounds) {
  SyncUncoveredStripBackground();
  RefreshAfterLayout();
}

void SidebarResizeGrip::VisibilityChanged(views::View* starting_from,
                                          bool is_visible) {
  if (!is_visible) {
    hovered_ = false;
    InterruptDrag();
  }
  EngagementChanged();
}

void SidebarResizeGrip::AddedToWidget() {
  if (role_ == Role::kStrip && parent() && !area_observation_.IsObserving()) {
    area_observation_.Observe(parent());
  }
  SyncUncoveredStripBackground();
}

void SidebarResizeGrip::RemovedFromWidget() {
  InterruptDrag();
  if (auto* peer = views::AsViewClass<SidebarResizeGrip>(peer_.view())) {
    if (role_ == Role::kStrip && peer->drag_area_.view() == parent()) {
      peer->InterruptDrag();
    }
    peer->peer_.SetView(nullptr);
    peer->hovered_ = false;
    peer->ResetBar();
  }
  peer_.SetView(nullptr);
  hovered_ = false;
  after_layout_.Stop();
  ResetBar();
  area_observation_.Reset();
}

void SidebarResizeGrip::OnViewBoundsChanged(views::View* observed_view) {
  RefreshAfterLayout();
}

void SidebarResizeGrip::OnViewIsDeleting(views::View* observed_view) {
  area_observation_.Reset();
}

void SidebarResizeGrip::AnimationProgressed(const gfx::Animation* animation) {
  SchedulePaint();
}

void SidebarResizeGrip::AnimationEnded(const gfx::Animation* animation) {
  SchedulePaint();
}

SidebarResizeGrip* SidebarResizeGrip::Peer() {
  if (!peer_.view() && GetWidget()) {
    peer_.SetView(GetWidget()->GetRootView()->GetViewByID(
        role_ == Role::kStrip ? kZanSidebarResizeGapGripViewId
                              : kZanSidebarResizeStripGripViewId));
  }
  return views::AsViewClass<SidebarResizeGrip>(peer_.view());
}

SidebarResizeGrip* SidebarResizeGrip::DockedPeer() {
  SidebarResizeGrip* peer = Peer();
  if (!peer || !peer->IsDrawn() || !IsDrawn()) {
    return nullptr;
  }
  const gfx::Rect strip =
      (role_ == Role::kStrip ? this : peer)->GetBoundsInScreen();
  const gfx::Rect gap =
      (role_ == Role::kGap ? this : peer)->GetBoundsInScreen();
  return IsSidebarResizeGapDocked(strip.x(), strip.right(), gap.x(),
                                  gap.right(),
                                  trailing_side_ != base::i18n::IsRTL())
             ? peer
             : nullptr;
}

views::View* SidebarResizeGrip::ResizeArea() {
  if (role_ == Role::kStrip) {
    return parent();
  }
  SidebarResizeGrip* strip = DockedPeer();
  return strip ? strip->parent() : nullptr;
}

void SidebarResizeGrip::RememberPosition(gfx::Point point) {
  last_screen_position_ = ConvertPointToScreen(this, point);
}

void SidebarResizeGrip::FinishDrag() {
  // Resize callbacks can synchronously hide the grip.
  drag_area_.SetView(nullptr);
  EngagementChanged();
}

void SidebarResizeGrip::InterruptDrag() {
  views::View* area = drag_area_.view();
  if (!area) {
    return;
  }
  // M160 ResizeArea::OnMouseCaptureLost feeds its initial screen coordinate
  // back as a local one. End at the last delivered position even if layout
  // has since moved the area. ResizeArea ends touch and mouse the same way.
  const gfx::Point local = ConvertPointFromScreen(area, last_screen_position_);
  ui::MouseEvent release(ui::EventType::kMouseReleased, local, local,
                         base::TimeTicks::Now(), ui::EF_LEFT_MOUSE_BUTTON,
                         ui::EF_LEFT_MOUSE_BUTTON);
  FinishDrag();
  area->OnMouseReleased(release);
}

void SidebarResizeGrip::SetHovered(bool hovered) {
  if (hovered_ != hovered) {
    hovered_ = hovered;
    EngagementChanged();
  }
}

void SidebarResizeGrip::EngagementChanged() {
  SidebarResizeGrip* strip = role_ == Role::kStrip ? this : Peer();
  SidebarResizeGrip* gap = role_ == Role::kGap ? this : Peer();
  if (!strip || !strip->IsDrawn()) {
    for (auto* grip : {strip, gap}) {
      if (grip) {
        grip->hovered_ = false;
        grip->ResetBar();
      }
    }
    return;
  }

  const bool docked = gap && strip->DockedPeer() == gap;
  if (strip->docked_ != docked) {
    strip->docked_ = docked;
    // An undocked gap no longer receives mouse exits. Revalidate the
    // pointer against the new seam before handing off the visible bar.
    if (strip->hovered_ || (gap && gap->hovered_)) {
      strip->hovered_ = strip->IsMouseHovered();
      if (gap) {
        gap->hovered_ = docked && gap->IsMouseHovered();
      }
    }
  }
  SidebarResizeGrip* painter = docked ? gap : strip;
  SidebarResizeGrip* other = docked ? strip : gap;
  const double opacity = other ? other->fade_.GetCurrentValue() : 0.0;
  if (other) {
    other->ResetBar();
  }
  const bool dragging = strip->dragging() || (gap && gap->dragging());
  painter->Refresh(dragging || strip->hovered_ || (docked && gap->hovered_),
                   dragging, opacity);
}

void SidebarResizeGrip::RefreshAfterLayout() {
  if (!after_layout_.IsRunning()) {
    after_layout_.Start(FROM_HERE, base::TimeDelta(),
                        base::BindOnce(&SidebarResizeGrip::EngagementChanged,
                                       base::Unretained(this)));
  }
}

void SidebarResizeGrip::ResetBar() {
  if (!shown_ && fade_.GetCurrentValue() == 0.0) {
    return;
  }
  shown_ = false;
  show_delay_.Stop();
  fade_.Reset();
  SchedulePaint();
}

void SidebarResizeGrip::Refresh(bool engaged,
                                bool dragging,
                                double inherited_opacity) {
  if (!engaged) {
    shown_ = false;
    show_delay_.Stop();
    fade_.Hide();
    return;
  }
  if (inherited_opacity > 0.0) {
    fade_.Reset(inherited_opacity);
    SchedulePaint();
    shown_ = true;
    FadeIn();
    return;
  }
  if (shown_ && !(dragging && show_delay_.IsRunning())) {
    return;
  }
  shown_ = true;
  if (dragging || !gfx::Animation::ShouldRenderRichAnimation()) {
    FadeIn();
  } else {
    show_delay_.Start(FROM_HERE,
                      base::Milliseconds(kSidebarResizeBarShowDelayMs),
                      base::BindOnce(&SidebarResizeGrip::FadeIn,
                                     base::Unretained(this)));
  }
}

void SidebarResizeGrip::FadeIn() {
  show_delay_.Stop();
  fade_.Show();
}

BEGIN_METADATA(SidebarResizeGrip)
END_METADATA

}  // namespace zan
