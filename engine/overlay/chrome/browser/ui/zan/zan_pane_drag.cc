#include "chrome/browser/ui/zan/zan_pane_drag.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "cc/paint/draw_looper.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkPoint.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_delegate.h"
#include "ui/compositor/layer_type.h"
#include "ui/compositor/paint_recorder.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/views/event_monitor.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {

// Drawn at the pane's size and scaled down with it.
constexpr int kShadowReachDip = 48;
constexpr float kShadowSigma = 16.0f;
constexpr float kShadowOffsetY = 10.0f;
constexpr SkColor4f kShadowColor{0.0f, 0.0f, 0.0f, 0.34f};

pane_drag::Rect ToRect(const gfx::Rect& r) {
  return {static_cast<double>(r.x()), static_cast<double>(r.y()),
          static_cast<double>(r.width()), static_cast<double>(r.height())};
}

double Ms(base::TimeTicks t) {
  return (t - base::TimeTicks()).InMillisecondsF();
}

double Now() {
  return Ms(base::TimeTicks::Now());
}

pane_drag::Point ToPoint(const gfx::Point& p) {
  return {static_cast<double>(p.x()), static_cast<double>(p.y())};
}

bool Still() {
  return gfx::Animation::PrefersReducedMotion();
}

}  // namespace

// The card's shadow, under everything the pane draws.
class ZanPaneDrag::CardShadow : public ui::LayerDelegate {
 public:
  CardShadow(const gfx::Size& pane, float radius)
      : radius_(radius), layer_(ui::Layer::Create(ui::LAYER_TEXTURED)) {
    gfx::Rect bounds(pane);
    bounds.Outset(kShadowReachDip);
    layer_->SetFillsBoundsOpaquely(false);
    layer_->set_delegate(this);
    layer_->SetBounds(bounds);
    layer_->SetOpacity(0.0f);
  }
  ~CardShadow() override { layer_->set_delegate(nullptr); }

  ui::Layer* layer() { return layer_.get(); }

  // ui::LayerDelegate:
  void OnPaintLayer(const ui::PaintContext& context) override {
    const gfx::Size size = layer_->size();
    ui::PaintRecorder recorder(context, size);
    cc::PaintCanvas* canvas = recorder.canvas()->sk_canvas();
    const SkRRect card = SkRRect::MakeRectXY(
        SkRect::MakeLTRB(kShadowReachDip, kShadowReachDip,
                         size.width() - kShadowReachDip,
                         size.height() - kShadowReachDip),
        radius_, radius_);
    cc::DrawLooperBuilder looper;
    looper.AddShadow(SkPoint::Make(0.0f, kShadowOffsetY), kShadowSigma,
                     kShadowColor, cc::DrawLooper::kOverrideAlphaFlag);
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setColor(SK_ColorBLACK);
    flags.setLooper(looper.Detach());
    canvas->save();
    canvas->clipRRect(card, SkClipOp::kDifference, /*do_anti_alias=*/true);
    canvas->drawRRect(card, flags);
    canvas->restore();
  }
  void OnDeviceScaleFactorChanged(float, float) override {}

 private:
  const float radius_;
  std::unique_ptr<ui::Layer> layer_;
};

ZanPaneDrag::Callbacks::Callbacks() = default;
ZanPaneDrag::Callbacks::Callbacks(Callbacks&&) = default;
ZanPaneDrag::Callbacks::~Callbacks() = default;

ZanPaneDrag::ZanPaneDrag(views::View* held,
                         views::View* sibling,
                         const gfx::Point& grab,
                         float corner_radius,
                         Callbacks callbacks)
    : held_{held},
      sibling_{sibling},
      grab_(grab),
      corner_radius_(corner_radius),
      callbacks_(std::move(callbacks)) {
  // (a drag lasts as long as the person holds it)
  set_check_active_duration(false);
}

ZanPaneDrag::~ZanPaneDrag() {
  TearDown();
}

bool ZanPaneDrag::Start() {
  if (!held_.view || !sibling_.view || held_.view == sibling_.view ||
      held_.view->parent() != sibling_.view->parent() ||
      !held_.view->GetWidget()) {
    return false;
  }
  held_rect_ = ToRect(held_.view->GetMirroredBounds());
  const pane_drag::Rect sibling_rect =
      ToRect(sibling_.view->GetMirroredBounds());
  if (held_rect_.empty() || sibling_rect.empty()) {
    return false;
  }
  if (!TakeLayer(held_) || !TakeLayer(sibling_)) {
    TearDown();
    return false;
  }
  ui::Layer* layer = held_.view->layer();
  compositor_ = layer->GetCompositor();
  if (!compositor_) {
    TearDown();
    return false;
  }
  layer->parent()->StackAtTop(layer);
  // One surface for the whole card: turned, a page's own rounded corners are
  // cut in that surface's upright terms, where they stay sharp and exact.
  one_surface_ = std::make_unique<ui::ScopedCacheRenderSurfaceLock>(layer);
  shadow_ = std::make_unique<CardShadow>(held_.view->size(), corner_radius_);
  layer->Add(shadow_->layer());
  layer->StackAtBottom(shadow_->layer());
  // (in hand it has this one; the still shadow stays with the frame)
  SetSplitPaneShadowHidden(held_.view, true);

  views_.AddObservation(held_.view);
  views_.AddObservation(sibling_.view);
  layers_.AddObservation(held_.view->layer());
  layers_.AddObservation(sibling_.view->layer());
  window_.Observe(held_.view->GetWidget());
  keys_ = views::EventMonitor::CreateApplicationMonitor(
      this, held_.view->GetWidget()->GetNativeWindow(),
      {ui::EventType::kKeyPressed});

  course_.Start(held_rect_, sibling_rect, ToPoint(grab_),
                ToParent(ScreenPoint()).x, Now());
  compositor_->AddAnimationObserver(this);
  return true;
}

void ZanPaneDrag::Release() {
  const auto phase = course_.Release(Now(), Still());
  Draw();
  if (phase) {
    // (may answer, or end the Split View and this with it, before it returns)
    callbacks_.tell_sidebar.Run(*phase, ScreenPoint());
  }
}

void ZanPaneDrag::Cancel() {
  if (const auto phase = course_.CallOff()) {
    auto weak = weak_.GetWeakPtr();
    callbacks_.tell_sidebar.Run(*phase, ScreenPoint());
    if (!weak) {
      return;
    }
  }
  course_.GoBack(Now(), Still());
  Draw();
}

void ZanPaneDrag::OnSidebarAnswer(pane_drag::Answer answer) {
  course_.OnAnswer(answer, Now(), Still());
  Draw();
}

void ZanPaneDrag::OnAnimationStep(base::TimeTicks timestamp) {
  const double now = Ms(timestamp);
  auto weak = weak_.GetWeakPtr();
  if (course_.in_hand()) {
    const gfx::Point screen = ScreenPoint();
    if (const auto phase = course_.Track(now, ToPoint(screen),
                                         callbacks_.over_sidebar.Run(screen))) {
      callbacks_.tell_sidebar.Run(*phase, screen);
      if (!weak || course_.over()) {
        return;
      }
    }
    course_.Carry(now, ToParent(screen), Still());
  } else if (course_.Coast(now, Still())) {
    // (not from inside the compositor's step: it moves tabs. This last frame is
    // drawn exactly as what follows it.)
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanPaneDrag::Settled, weak));
  }
  Draw();
}

void ZanPaneDrag::OnCompositingShuttingDown(ui::Compositor* compositor) {
  Interrupt(pane_drag::Interruption::kCompositorGone);
}

void ZanPaneDrag::OnEvent(const ui::Event& event) {
  if (event.IsKeyEvent() &&
      event.AsKeyEvent()->key_code() == ui::VKEY_ESCAPE) {
    Cancel();
  }
}

void ZanPaneDrag::OnViewBoundsChanged(views::View* view) {
  // The window was resized, or the panes laid out anew: nothing measured
  // stands any more.
  Interrupt(pane_drag::Interruption::kPanesLaidOut);
}

void ZanPaneDrag::OnViewIsDeleting(views::View* view) {
  views_.RemoveObservation(view);
  (view == held_.view ? held_ : sibling_).view = nullptr;
  Interrupt(pane_drag::Interruption::kPaneGone);
}

void ZanPaneDrag::LayerDestroyed(ui::Layer* layer) {
  layers_.RemoveObservation(layer);
  Interrupt(pane_drag::Interruption::kLayerGone);
}

// Let go in another window, or under a system dialog, the grip never hears of
// it: the window losing the person calls the drag off.
void ZanPaneDrag::OnWidgetActivationChanged(views::Widget* widget,
                                            bool active) {
  if (!active) {
    Interrupt(pane_drag::Interruption::kWindowInactive);
  }
}

void ZanPaneDrag::OnWidgetVisibilityChanged(views::Widget* widget,
                                            bool visible) {
  if (!visible) {
    Interrupt(pane_drag::Interruption::kWindowHidden);
  }
}

void ZanPaneDrag::OnWidgetDestroying(views::Widget* widget) {
  window_.Reset();
  Interrupt(pane_drag::Interruption::kWindowClosing);
}

bool ZanPaneDrag::TakeLayer(Pane& pane) {
  if (!pane.view->layer()) {
    pane.view->SetPaintToLayer(ui::LAYER_TEXTURED);
    pane.view->layer()->SetFillsBoundsOpaquely(false);
    pane.owns_layer = true;
  }
  pane.opacity = pane.view->layer()->opacity();
  // (one already moved by something else is not ours)
  return pane.view->layer()->parent() &&
         pane.view->layer()->transform().IsIdentity();
}

void ZanPaneDrag::GiveLayerBack(Pane& pane) {
  if (!pane.view || !pane.view->layer()) {
    return;
  }
  if (compositor_) {
    pane.view->layer()->SetTransform(gfx::Transform());
    pane.view->layer()->SetOpacity(pane.opacity);
  }
  if (pane.owns_layer) {
    pane.owns_layer = false;
    pane.view->DestroyLayer();
  }
}

void ZanPaneDrag::Draw() {
  if (course_.over()) {
    return;
  }
  const pane_drag::Pose& pose = course_.pose();
  gfx::Transform t;
  t.Translate(pose.at.x - held_rect_.x, pose.at.y - held_rect_.y);
  t.Rotate(pose.angle);
  t.Scale(pose.scale, pose.scale);
  t.Translate(-grab_.x(), -grab_.y());
  held_.view->layer()->SetTransform(t);
  shadow_->layer()->SetOpacity(static_cast<float>(course_.shadow()));
  if (drawn_shown_ != course_.held_shown()) {
    drawn_shown_ = course_.held_shown();
    held_.view->layer()->SetOpacity(drawn_shown_ ? held_.opacity : 0.0f);
  }
  if (const pane_drag::Point to = course_.sibling_offset();
      to != drawn_sibling_) {
    drawn_sibling_ = to;
    gfx::Transform slid;
    slid.Translate(to.x, to.y);
    sibling_.view->layer()->SetTransform(slid);
    SetSplitPaneShadowTransform(sibling_.view, slid);
  }
}

void ZanPaneDrag::Settled() {
  if (!course_.at_rest() || !course_.End()) {
    return;
  }
  TearDown();
  std::move(callbacks_.finished).Run(course_.traded());
}

void ZanPaneDrag::Interrupt(pane_drag::Interruption why) {
  if (!pane_drag::Course::EndsAtOnce(why)) {
    Cancel();
    return;
  }
  if (!course_.End()) {
    return;
  }
  TearDown();
  // (a task of its own: a view is being laid out or deleted)
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(std::move(callbacks_.finished), false));
}

void ZanPaneDrag::TearDown() {
  course_.End();
  views_.RemoveAllObservations();
  layers_.RemoveAllObservations();
  window_.Reset();
  keys_.reset();
  shadow_.reset();
  one_surface_.reset();
  SetSplitPaneShadowHidden(held_.view, false);
  SetSplitPaneShadowTransform(sibling_.view, gfx::Transform());
  GiveLayerBack(held_);
  GiveLayerBack(sibling_);
  if (compositor_) {
    compositor_->RemoveAnimationObserver(this);
    compositor_ = nullptr;
  }
}

gfx::Point ZanPaneDrag::ScreenPoint() const {
  return display::Screen::Get()->GetCursorScreenPoint();
}

pane_drag::Point ZanPaneDrag::ToParent(const gfx::Point& screen) const {
  gfx::Point p = screen;
  views::View* parent = held_.view->parent();
  views::View::ConvertPointFromScreen(parent, &p);
  return {static_cast<double>(parent->GetMirroredXInView(p.x())),
          static_cast<double>(p.y())};
}

}  // namespace zan
