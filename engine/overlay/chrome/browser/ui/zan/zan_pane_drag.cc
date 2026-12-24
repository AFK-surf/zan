#include "chrome/browser/ui/zan/zan_pane_drag.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "cc/paint/draw_looper.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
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

double Ms(base::TimeDelta d) {
  return d.InMillisecondsF();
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
  sibling_rect_ = ToRect(sibling_.view->GetMirroredBounds());
  if (held_rect_.empty() || sibling_rect_.empty()) {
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

  views_.AddObservation(held_.view);
  views_.AddObservation(sibling_.view);
  layers_.AddObservation(held_.view->layer());
  layers_.AddObservation(sibling_.view->layer());
  window_.Observe(held_.view->GetWidget());
  keys_ = views::EventMonitor::CreateApplicationMonitor(
      this, held_.view->GetWidget()->GetNativeWindow(),
      {ui::EventType::kKeyPressed});

  trade_ = pane_drag::ComputeTrade(held_rect_, sibling_rect_);
  state_ = State::kCarried;
  lifted_at_ = state_at_ = slide_at_ = base::TimeTicks::Now();
  pose_ = pane_drag::RestingPose(held_rect_, {double(grab_.x()), double(grab_.y())},
                                 trade_, false);
  pointer_x_ = ToParent(ScreenPoint()).x;
  compositor_->AddAnimationObserver(this);
  return true;
}

void ZanPaneDrag::Release() {
  switch (state_) {
    case State::kCarried:
      Settle(traded_);
      return;
    case State::kInSidebar:
      state_ = State::kAwaitingSidebar;
      state_at_ = base::TimeTicks::Now();
      // (may answer, or end the Split View and this with it, before it returns)
      Tell(Phase::kDrop, ScreenPoint());
      return;
    case State::kIdle:
    case State::kAwaitingSidebar:
    case State::kSettling:
      return;
  }
}

void ZanPaneDrag::Cancel() {
  if (state_ == State::kInSidebar) {
    auto weak = weak_.GetWeakPtr();
    Tell(Phase::kLeave, ScreenPoint());
    if (!weak) {
      return;
    }
  }
  if (state_ == State::kInSidebar || state_ == State::kCarried) {
    Settle(false);
  }
}

void ZanPaneDrag::OnSidebarAnswer(pane_drag::Answer answer) {
  sidebar_holds_ = false;
  // (it leaves: the Split View ends next, and the header drops this drag)
  if (answer == pane_drag::Answer::kLeaves ||
      (state_ != State::kInSidebar && state_ != State::kAwaitingSidebar)) {
    return;
  }
  if (answer == pane_drag::Answer::kStays) {
    Settle(false);
  } else if (state_ == State::kAwaitingSidebar) {
    Settle(traded_);
  } else {
    sidebar_refused_ = true;
    state_ = State::kCarried;
    ShowHeld(true);
  }
}

void ZanPaneDrag::OnAnimationStep(base::TimeTicks timestamp) {
  const double dt = last_step_ ? Ms(timestamp - *last_step_) : 0;
  last_step_ = timestamp;
  auto weak = weak_.GetWeakPtr();

  if (state_ == State::kAwaitingSidebar) {
    if (Ms(timestamp - state_at_) >= pane_drag::kSidebarAnswerMs) {
      Settle(false);
    }
    return;
  }

  if (state_ == State::kSettling) {
    const double elapsed = Ms(timestamp - state_at_);
    SetPose(pane_drag::SettlingPose(
        settle_from_,
        pane_drag::RestingPose(held_rect_,
                               {double(grab_.x()), double(grab_.y())}, trade_,
                               traded_),
        elapsed));
    shadow_->layer()->SetOpacity(
        1.0f - pane_drag::EaseOut(elapsed, pane_drag::kSettleMs));
    SlideSibling(timestamp);
    if (elapsed >= pane_drag::kSettleMs && slide_ == (traded_ ? 1 : 0)) {
      // (not from inside the compositor's step: it moves tabs. This last frame
      // is drawn exactly as what follows it.)
      state_ = State::kIdle;
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE, base::BindOnce(&ZanPaneDrag::Settled, weak));
    }
    return;
  }

  if (state_ != State::kCarried && state_ != State::kInSidebar) {
    return;
  }

  const gfx::Point screen = ScreenPoint();
  const bool over_sidebar = callbacks_.over_sidebar.Run(screen);
  sidebar_refused_ = sidebar_refused_ && over_sidebar;
  if (over_sidebar && !sidebar_refused_) {
    if (state_ == State::kCarried) {
      state_at_ = timestamp;
    }
    if (Ms(timestamp - state_at_) >= pane_drag::kHandOverMs) {
      ShowHeld(false);
    }
    if (state_ == State::kCarried || screen != told_) {
      state_ = State::kInSidebar;
      told_ = screen;
      Tell(Phase::kMove, screen);
      if (!weak) {
        return;
      }
    }
  } else if (state_ == State::kInSidebar) {
    Tell(Phase::kLeave, screen);
    if (!weak) {
      return;
    }
    if (state_ != State::kInSidebar) {
      return;
    }
    state_ = State::kCarried;
    swing_ = {};
    ShowHeld(true);
  }

  const pane_drag::Point pointer = ToParent(screen);
  const pane_drag::Point grab{double(grab_.x()), double(grab_.y())};
  const bool still = gfx::Animation::PrefersReducedMotion();
  if (!still && dt > 0) {
    swing_.Step((pointer.x - pointer_x_) / dt * 1000, dt);
  }
  pointer_x_ = pointer.x;
  const double lifted = still ? pane_drag::kLiftMs : Ms(timestamp - lifted_at_);
  SetPose(pane_drag::CarriedPose(pointer, lifted, swing_.angle));
  shadow_->layer()->SetOpacity(pane_drag::EaseOut(lifted, pane_drag::kLiftMs));
  if (state_ == State::kCarried) {
    SetTraded(pane_drag::WantsTrade(
                  held_rect_, sibling_rect_, trade_,
                  pane_drag::CardCenter(held_rect_, grab, pointer), traded_),
              timestamp);
  }
  SlideSibling(timestamp);
}

void ZanPaneDrag::OnCompositingShuttingDown(ui::Compositor* compositor) {
  Abort();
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
  Abort();
}

void ZanPaneDrag::OnViewIsDeleting(views::View* view) {
  views_.RemoveObservation(view);
  (view == held_.view ? held_ : sibling_).view = nullptr;
  Abort();
}

void ZanPaneDrag::LayerDestroyed(ui::Layer* layer) {
  layers_.RemoveObservation(layer);
  Abort();
}

// Let go in another window, or under a system dialog, the grip never hears of
// it: the window losing the person calls the drag off.
void ZanPaneDrag::OnWidgetActivationChanged(views::Widget* widget,
                                            bool active) {
  if (!active) {
    Cancel();
  }
}

void ZanPaneDrag::OnWidgetVisibilityChanged(views::Widget* widget,
                                            bool visible) {
  // (no frame comes any more to bring the pane back by)
  if (!visible) {
    Abort();
  }
}

void ZanPaneDrag::OnWidgetDestroying(views::Widget* widget) {
  window_.Reset();
  Abort();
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

void ZanPaneDrag::Tell(Phase phase, const gfx::Point& screen) {
  // (let go, it is the sidebar's to answer: it holds nothing after)
  sidebar_holds_ = phase == Phase::kMove;
  callbacks_.tell_sidebar.Run(phase, screen);
}

void ZanPaneDrag::SetPose(const pane_drag::Pose& pose) {
  pose_ = pose;
  gfx::Transform t;
  t.Translate(pose.at.x - held_rect_.x, pose.at.y - held_rect_.y);
  t.Rotate(pose.angle);
  t.Scale(pose.scale, pose.scale);
  t.Translate(-grab_.x(), -grab_.y());
  held_.view->layer()->SetTransform(t);
}

void ZanPaneDrag::SetTraded(bool traded, base::TimeTicks now) {
  if (traded_ == traded) {
    return;
  }
  traded_ = traded;
  slide_from_ = slide_;
  slide_at_ = now;
}

void ZanPaneDrag::SlideSibling(base::TimeTicks now) {
  const double to = traded_ ? 1 : 0;
  if (slide_ == to) {
    return;
  }
  const double elapsed = gfx::Animation::PrefersReducedMotion()
                             ? pane_drag::kSlideMs
                             : Ms(now - slide_at_);
  slide_ = elapsed >= pane_drag::kSlideMs
               ? to
               : pane_drag::Mix(slide_from_, to,
                                pane_drag::EaseOut(elapsed,
                                                   pane_drag::kSlideMs));
  gfx::Transform t;
  t.Translate(trade_.sibling.x * slide_, trade_.sibling.y * slide_);
  sibling_.view->layer()->SetTransform(t);
}

void ZanPaneDrag::ShowHeld(bool shown) {
  held_.view->layer()->SetOpacity(shown ? held_.opacity : 0.0f);
}

void ZanPaneDrag::Settle(bool traded) {
  const base::TimeTicks now = base::TimeTicks::Now();
  state_ = State::kSettling;
  state_at_ = now;
  if (gfx::Animation::PrefersReducedMotion()) {
    state_at_ -= base::Milliseconds(pane_drag::kSettleMs);
  }
  settle_from_ = pose_;
  SetTraded(traded, now);
  ShowHeld(true);
}

void ZanPaneDrag::Settled() {
  if (state_ != State::kIdle || !callbacks_.finished) {
    return;
  }
  TearDown();
  std::move(callbacks_.finished).Run(traded_);
}

void ZanPaneDrag::Abort() {
  if (!callbacks_.finished) {
    return;
  }
  TearDown();
  // (a task of its own: a view is being laid out or deleted)
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(std::move(callbacks_.finished), false));
}

void ZanPaneDrag::TearDown() {
  state_ = State::kIdle;
  views_.RemoveAllObservations();
  layers_.RemoveAllObservations();
  window_.Reset();
  keys_.reset();
  shadow_.reset();
  one_surface_.reset();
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
