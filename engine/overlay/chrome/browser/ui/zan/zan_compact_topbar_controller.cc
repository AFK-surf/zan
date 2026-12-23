#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "chrome/browser/ui/zan/zan_compact_topbar_controller.h"

#include "base/functional/bind.h"
#include "base/i18n/rtl.h"
#include "ui/compositor/compositor.h"
#include "ui/display/screen.h"
#include "ui/display/win/screen_win.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/animation/animation.h"
#include "ui/views/event_monitor.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {
namespace {
constexpr base::TimeDelta kRevealDelay = base::Milliseconds(kZanCompactRevealDelayMs);
constexpr base::TimeDelta kHideDelay = base::Milliseconds(kZanCompactHideDelayMs);
constexpr base::TimeDelta kExitPollInterval = base::Milliseconds(50);
}  // namespace

ZanCompactTopbarController::ZanCompactTopbarController(Delegate* delegate)
    : delegate_(delegate) {}
ZanCompactTopbarController::~ZanCompactTopbarController() { Stop(); }

void ZanCompactTopbarController::Start(gfx::NativeWindow native_window) {
  Stop();
  if (!native_window) return;
  monitor_ = views::EventMonitor::CreateWindowMonitor(
      this, native_window,
      {ui::EventType::kMouseEntered, ui::EventType::kMouseMoved,
       ui::EventType::kMousePressed, ui::EventType::kMouseExited,
       ui::EventType::kTouchPressed, ui::EventType::kTouchMoved,
       ui::EventType::kKeyPressed});
}

void ZanCompactTopbarController::Stop() {
  reveal_delay_timer_.Stop();
  hide_delay_timer_.Stop();
  StopExitPoll();
  DetachCompositorObserver();
  monitor_.reset();
}

void ZanCompactTopbarController::SyncModeAndLayout() {
  if (!delegate_) return;
  if (!delegate_->IsCompactTopbarMode()) {
    ResetImmediate();
    return;
  }
  PushGeometry(true);
}

void ZanCompactTopbarController::OnWindowActivationChanged(bool active) {
  if (!delegate_ || !delegate_->IsCompactTopbarMode() || active) return;
  reveal_delay_timer_.Stop();
  hide_delay_timer_.Stop();
  crossed_top_edge_ = last_hovered_max_button_ =
      suppress_hover_until_exit_ = suppress_touch_move_reveal_ = false;
  if (state_ == CompactTopbarState::kRevealPending) {
    state_ = CompactTopbarState::kHidden;
    StopExitPoll();
    PushGeometry();
  } else if (state_ != CompactTopbarState::kHidden) {
    reveal_source_ = CompactRevealSource::kNone;
    BeginHideAnimation(false);
  }
}

void ZanCompactTopbarController::ResetImmediate() {
  reveal_delay_timer_.Stop();
  hide_delay_timer_.Stop();
  DetachCompositorObserver();
  suppress_hover_until_exit_ = suppress_touch_move_reveal_ = false;
  FinishHiddenState();
  progress_ = 0.0;
  animation_.Snap(0.0);
  PushGeometry(true);
}

void ZanCompactTopbarController::OnEvent(const ui::Event& event) {
  if (!delegate_ || !delegate_->IsCompactTopbarMode()) {
    reveal_delay_timer_.Stop();
    hide_delay_timer_.Stop();
    StopExitPoll();
    return;
  }
  views::View* frame_view = delegate_->GetFrameView();
  views::Widget* widget = delegate_->GetFrameWidget();
  if (!frame_view || !widget) return;

  auto dismiss_by_user = [&](bool suppress_hover) {
    reveal_delay_timer_.Stop();
    hide_delay_timer_.Stop();
    suppress_hover_until_exit_ = suppress_hover;
    crossed_top_edge_ = false;
    reveal_source_ = CompactRevealSource::kNone;
    if (state_ == CompactTopbarState::kRevealPending) {
      state_ = CompactTopbarState::kHidden;
      StopExitPoll();
      PushGeometry();
    } else {
      BeginHideAnimation(false);
    }
  };

  if (event.type() == ui::EventType::kKeyPressed) {
    const ui::KeyEvent* key = event.AsKeyEvent();
    if (!key || key->is_repeat()) return;
    if (key->key_code() == ui::VKEY_Y && key->IsAltDown() &&
        key->IsShiftDown() && !key->IsControlDown()) {
      if (IsCompactTopbarShownOrPendingHide(state_)) {
        dismiss_by_user(true);
      } else {
        reveal_delay_timer_.Stop();
        hide_delay_timer_.Stop();
        suppress_hover_until_exit_ = false;
        BeginRevealAnimation(CompactRevealSource::kKeyboard, false);
      }
    } else if (key->key_code() == ui::VKEY_ESCAPE &&
               state_ != CompactTopbarState::kHidden) {
      dismiss_by_user(true);
    }
    return;
  }

  const int visible_top = ComputeCompactVisibleTopY(
      delegate_->GetFrameWindowTopY(), delegate_->IsFrameMaximized());
  const CompactHeaderRect bar_visual = delegate_->GetCompactBarVisualRect();

  if (event.type() == ui::EventType::kMouseExited) {
    const gfx::Point cursor = GetLiveCursorInFrame();
    if (ShouldArmCompactTopOvershoot(cursor.x(), cursor.y(), visible_top,
                                     bar_visual, IsMouseButtonDown(&event),
                                     widget->IsActive())) {
      if (suppress_hover_until_exit_) {
        suppress_hover_until_exit_ = false;
        return;
      }
      crossed_top_edge_ = true;
      if (state_ == CompactTopbarState::kHidden) {
        StartRevealDelay();
        StartExitPoll();
      } else if (state_ == CompactTopbarState::kHidePending ||
                 state_ == CompactTopbarState::kHiding) {
        hide_delay_timer_.Stop();
        BeginRevealAnimation(CompactRevealSource::kHover, false);
      }
      return;
    }
    if (!ComputeCompactRevealTriggerRect(bar_visual, visible_top)
             .Contains(cursor.x(), cursor.y()) &&
        !bar_visual.Contains(cursor.x(), cursor.y())) {
      suppress_hover_until_exit_ = false;
    }
    if (state_ == CompactTopbarState::kRevealPending) {
      if (!EvaluateLiveCursorKeepOpen()) {
        reveal_delay_timer_.Stop();
        crossed_top_edge_ = false;
        state_ = CompactTopbarState::kHidden;
        StopExitPoll();
      }
    } else if (IsCompactTopbarShownOrPendingHide(state_) &&
               ShouldRunCompactHoverExitWatchdog(reveal_source_)) {
      CheckExitPoll();
    }
    return;
  }

  if (!event.IsLocatedEvent()) return;
  gfx::Point pt = event.AsLocatedEvent()->root_location();
  views::View::ConvertPointFromScreen(frame_view, &pt);

  if (event.type() == ui::EventType::kTouchPressed ||
      event.type() == ui::EventType::kTouchMoved) {
    const bool pressed = event.type() == ui::EventType::kTouchPressed;
    if (pressed) suppress_touch_move_reveal_ = false;
    if (!IsCompactTopbarShownOrPendingHide(state_)) {
      if ((pressed || !suppress_touch_move_reveal_) &&
          pt.x() >= bar_visual.x && pt.x() < bar_visual.right() &&
          pt.y() >= visible_top &&
          pt.y() <= visible_top + kZanCompactTouchRevealHeightDip) {
        reveal_delay_timer_.Stop();
        hide_delay_timer_.Stop();
        suppress_hover_until_exit_ = false;
        BeginRevealAnimation(CompactRevealSource::kTouch, false);
      }
    } else if (pressed &&
               !geometry_.revealed_bar_visual.Contains(pt.x(), pt.y())) {
      dismiss_by_user(false);
      suppress_touch_move_reveal_ = true;
    }
    return;
  }

  if (event.type() == ui::EventType::kMousePressed) {
    if (state_ == CompactTopbarState::kRevealPending &&
        !bar_visual.Contains(pt.x(), pt.y())) {
      reveal_delay_timer_.Stop();
      state_ = CompactTopbarState::kHidden;
      StopExitPoll();
    } else if (IsCompactTopbarShownOrPendingHide(state_) &&
               !geometry_.revealed_bar_visual.Contains(pt.x(), pt.y())) {
      dismiss_by_user(false);
    }
    return;
  }

  if (event.type() != ui::EventType::kMouseEntered &&
      event.type() != ui::EventType::kMouseMoved) {
    return;
  }

  const bool active = widget->IsActive();
  const bool btn_down = IsMouseButtonDown(&event);
  const bool in_trigger = ShouldRevealCompactHeaderOnMouseHover(
      pt.x(), pt.y(), visible_top, bar_visual, btn_down);
  if (pt.y() >= visible_top) crossed_top_edge_ = false;
  if (!in_trigger && !bar_visual.Contains(pt.x(), pt.y()))
    suppress_hover_until_exit_ = false;

  if (state_ == CompactTopbarState::kHidden) {
    if (active && in_trigger && !suppress_hover_until_exit_) StartRevealDelay();
    return;
  }
  if (state_ == CompactTopbarState::kRevealPending) {
    if (!active || btn_down || !in_trigger) {
      reveal_delay_timer_.Stop();
      state_ = CompactTopbarState::kHidden;
      StopExitPoll();
    }
    return;
  }
  if (state_ == CompactTopbarState::kHiding) {
    if (active && !btn_down && !suppress_hover_until_exit_ &&
        (in_trigger || geometry_.revealed_bar_visual.Contains(pt.x(), pt.y()))) {
      hide_delay_timer_.Stop();
      BeginRevealAnimation(CompactRevealSource::kHover, false);
    }
    return;
  }
  if (!ShouldRunCompactHoverExitWatchdog(reveal_source_)) return;
  UpdateMaxButtonHoverState(pt);
  const bool inside =
      in_trigger || (pt.x() >= bar_visual.x && pt.x() < bar_visual.right() &&
                     pt.y() >= visible_top &&
                     pt.y() <= bar_visual.bottom() + kZanCompactHideHysteresisDip);
  if (inside) {
    hide_delay_timer_.Stop();
    if (state_ == CompactTopbarState::kHidePending) {
      state_ = progress_ >= 0.999 ? CompactTopbarState::kVisible
                                  : CompactTopbarState::kRevealing;
      PushGeometry();
    }
  } else if (!IsNativeDragOrCaptureActive()) {
    StartHideDelay();
  }
}

void ZanCompactTopbarController::OnAnimationStep(base::TimeTicks timestamp) {
  if (!delegate_ || !delegate_->IsCompactTopbarMode()) {
    ResetImmediate();
    return;
  }
  const CompactCurtainSample sample =
      animation_.Sample((timestamp - base::TimeTicks()).InMillisecondsF());
  progress_ = sample.progress;
  if (sample.finished) {
    animation_.Snap(progress_);
    DetachCompositorObserver();
    if (state_ == CompactTopbarState::kRevealing) state_ = CompactTopbarState::kVisible;
    else if (state_ == CompactTopbarState::kHiding) FinishHiddenState();
  }
  PushGeometry();
}

void ZanCompactTopbarController::OnCompositingShuttingDown(ui::Compositor* c) {
  if (compositor_ != c) return;
  DetachCompositorObserver();
  if (state_ == CompactTopbarState::kRevealing) {
    progress_ = 1.0;
    animation_.Snap(1.0);
    state_ = CompactTopbarState::kVisible;
    PushGeometry();
  } else if (state_ == CompactTopbarState::kHidePending && animation_.active) {
    progress_ = animation_.target_progress;
    animation_.Snap(progress_);
    PushGeometry();
  } else if (state_ == CompactTopbarState::kHiding) {
    progress_ = 0.0;
    animation_.Snap(0.0);
    FinishHiddenState();
    PushGeometry();
  }
}

double ZanCompactTopbarController::NowMs() {
  return (base::TimeTicks::Now() - base::TimeTicks()).InMillisecondsF();
}

bool ZanCompactTopbarController::ShouldAnimate() {
  return gfx::Animation::ShouldRenderRichAnimation() &&
         !gfx::Animation::PrefersReducedMotion();
}

void ZanCompactTopbarController::StartRevealDelay() {
  state_ = CompactTopbarState::kRevealPending;
  if (!reveal_delay_timer_.IsRunning()) {
    reveal_delay_timer_.Start(
        FROM_HERE, kRevealDelay,
        base::BindOnce(&ZanCompactTopbarController::OnRevealDelayFired,
                       base::Unretained(this)));
  }
}

void ZanCompactTopbarController::OnRevealDelayFired() {
  if (!delegate_ || !delegate_->IsCompactTopbarMode() ||
      state_ != CompactTopbarState::kRevealPending) {
    return;
  }
  views::Widget* widget = delegate_->GetFrameWidget();
  bool on_trigger = false;
  const bool keep = EvaluateLiveCursorKeepOpen(&on_trigger);
  if (!widget || !widget->IsActive() || IsMouseButtonDown() ||
      (!on_trigger && !(crossed_top_edge_ && keep))) {
    state_ = CompactTopbarState::kHidden;
    crossed_top_edge_ = false;
    StopExitPoll();
    return;
  }
  BeginRevealAnimation(CompactRevealSource::kHover, false);
}

void ZanCompactTopbarController::StartHideDelay() {
  if (state_ == CompactTopbarState::kHidden ||
      state_ == CompactTopbarState::kHiding) {
    return;
  }
  state_ = CompactTopbarState::kHidePending;
  PushGeometry();
  if (!hide_delay_timer_.IsRunning()) {
    hide_delay_timer_.Start(
        FROM_HERE, kHideDelay,
        base::BindOnce(&ZanCompactTopbarController::OnHideDelayFired,
                       base::Unretained(this)));
  }
}

void ZanCompactTopbarController::OnHideDelayFired() {
  if (!delegate_ || !delegate_->IsCompactTopbarMode() ||
      state_ != CompactTopbarState::kHidePending ||
      !ShouldRunCompactHoverExitWatchdog(reveal_source_)) {
    return;
  }
  if (EvaluateLiveCursorKeepOpen()) {
    state_ = progress_ >= 0.999 ? CompactTopbarState::kVisible
                                : CompactTopbarState::kRevealing;
    PushGeometry();
    return;
  }
  BeginHideAnimation(false);
}

void ZanCompactTopbarController::BeginRevealAnimation(
    CompactRevealSource source, bool immediate) {
  reveal_delay_timer_.Stop();
  hide_delay_timer_.Stop();
  reveal_source_ = source;
  if (ShouldRunCompactHoverExitWatchdog(source)) StartExitPoll();
  else StopExitPoll();
  if (immediate || !ShouldAnimate() || progress_ >= 0.999) {
    DetachCompositorObserver();
    progress_ = 1.0;
    animation_.Snap(1.0);
    state_ = CompactTopbarState::kVisible;
    PushGeometry();
    return;
  }
  state_ = CompactTopbarState::kRevealing;
  animation_.Start(NowMs(), progress_, 1.0, false);
  AttachCompositorObserver();
  PushGeometry();
}

void ZanCompactTopbarController::BeginHideAnimation(bool immediate) {
  reveal_delay_timer_.Stop();
  hide_delay_timer_.Stop();
  if (immediate || !ShouldAnimate() || progress_ <= 0.001) {
    DetachCompositorObserver();
    progress_ = 0.0;
    animation_.Snap(0.0);
    FinishHiddenState();
    PushGeometry();
    return;
  }
  state_ = CompactTopbarState::kHiding;
  animation_.Start(NowMs(), progress_, 0.0, false);
  AttachCompositorObserver();
  PushGeometry();
}

void ZanCompactTopbarController::FinishHiddenState() {
  state_ = CompactTopbarState::kHidden;
  crossed_top_edge_ = last_hovered_max_button_ = false;
  reveal_source_ = CompactRevealSource::kNone;
  StopExitPoll();
}

void ZanCompactTopbarController::AttachCompositorObserver() {
  views::Widget* widget = delegate_ ? delegate_->GetFrameWidget() : nullptr;
  ui::Compositor* c = widget ? widget->GetCompositor() : nullptr;
  if (!c) {
    DetachCompositorObserver();
    progress_ = animation_.target_progress;
    animation_.Snap(progress_);
    if (progress_ >= 0.5) state_ = CompactTopbarState::kVisible;
    else FinishHiddenState();
    return;
  }
  if (compositor_ != c) {
    DetachCompositorObserver();
    compositor_ = c;
    compositor_->AddAnimationObserver(this);
  }
}

void ZanCompactTopbarController::DetachCompositorObserver() {
  if (compositor_) {
    compositor_->RemoveAnimationObserver(this);
    compositor_ = nullptr;
  }
}

void ZanCompactTopbarController::StartExitPoll() {
  if (!exit_poll_timer_.IsRunning()) {
    exit_poll_timer_.Start(
        FROM_HERE, kExitPollInterval,
        base::BindRepeating(&ZanCompactTopbarController::CheckExitPoll,
                            base::Unretained(this)));
  }
}

void ZanCompactTopbarController::StopExitPoll() { exit_poll_timer_.Stop(); }

void ZanCompactTopbarController::CheckExitPoll() {
  if (!delegate_ || !delegate_->IsCompactTopbarMode()) {
    StopExitPoll();
    return;
  }
  if (state_ == CompactTopbarState::kRevealPending) {
    if (!EvaluateLiveCursorKeepOpen()) {
      reveal_delay_timer_.Stop();
      crossed_top_edge_ = false;
      state_ = CompactTopbarState::kHidden;
      StopExitPoll();
    }
    return;
  }
  if (!IsCompactTopbarShownOrPendingHide(state_) ||
      !ShouldRunCompactHoverExitWatchdog(reveal_source_)) {
    StopExitPoll();
    return;
  }
  if (EvaluateLiveCursorKeepOpen()) {
    hide_delay_timer_.Stop();
    if (state_ == CompactTopbarState::kHidePending) {
      state_ = progress_ >= 0.999 ? CompactTopbarState::kVisible
                                  : CompactTopbarState::kRevealing;
      PushGeometry();
    }
  } else {
    StartHideDelay();
  }
}

void ZanCompactTopbarController::PushGeometry(bool force) {
  if (!delegate_) return;
  const int top = ComputeCompactVisibleTopY(delegate_->GetFrameWindowTopY(),
                                            delegate_->IsFrameMaximized());
  const CompactFrameGeometry next = ComputeCompactFrameGeometry(
      top, delegate_->GetCompactBarVisualRect(), progress_, state_);
  if (!force && has_pushed_geometry_ && next == geometry_) return;
  geometry_ = next;
  has_pushed_geometry_ = true;
  delegate_->OnCompactGeometryUpdated(geometry_);
}

void ZanCompactTopbarController::UpdateMaxButtonHoverState(const gfx::Point& pt) {
  if (!delegate_) return;
  if (delegate_->IsPointOnMaximizeButton(pt)) {
    last_hovered_max_button_ = true;
  } else if (pt.y() < delegate_->GetCompactBarVisualRect().bottom()) {
    last_hovered_max_button_ = false;
  }
}

gfx::Point ZanCompactTopbarController::GetLiveCursorInFrame(
    bool* out_on_external_window) const {
  views::View* frame = delegate_ ? delegate_->GetFrameView() : nullptr;
  views::Widget* widget = delegate_ ? delegate_->GetFrameWidget() : nullptr;
  POINT screen_px{};
  if (::GetCursorPos(&screen_px)) {
    HWND self = widget ? views::HWNDForWidget(widget) : nullptr;
    if (out_on_external_window) {
      HWND over = ::WindowFromPoint(screen_px);
      HWND root = over ? ::GetAncestor(over, GA_ROOT) : nullptr;
      *out_on_external_window = (root != nullptr && root != self);
    }
    if (self && frame) {
      POINT client_px = screen_px;
      if (::ScreenToClient(self, &client_px)) {
        gfx::Point pt = display::win::GetScreenWin()->ClientToDIPPoint(
            self, gfx::Point(client_px.x, client_px.y));
        views::View::ConvertPointFromWidget(frame, &pt);
        return pt;
      }
    }
  }
  if (out_on_external_window) *out_on_external_window = false;
  gfx::Point cursor = display::Screen::Get()->GetCursorScreenPoint();
  if (frame) views::View::ConvertPointFromScreen(frame, &cursor);
  return cursor;
}

bool ZanCompactTopbarController::EvaluateLiveCursorKeepOpen(
    bool* out_on_trigger) const {
  if (!delegate_) return false;
  views::View* frame = delegate_->GetFrameView();
  views::Widget* widget = delegate_->GetFrameWidget();
  if (!frame || !widget) return false;
  bool on_external = false;
  const gfx::Point cursor = GetLiveCursorInFrame(&on_external);
  const int top = ComputeCompactVisibleTopY(delegate_->GetFrameWindowTopY(),
                                            delegate_->IsFrameMaximized());
  const CompactHeaderRect bar = delegate_->GetCompactBarVisualRect();
  if (out_on_trigger) {
    *out_on_trigger =
        ComputeCompactRevealTriggerRect(bar, top).Contains(cursor.x(), cursor.y());
  }
  const bool in_snap = IsInWin11SnapLayoutsZone(
      last_hovered_max_button_, on_external,
      delegate_->GetCaptionButtonsVisualRect(), bar.bottom(),
      cursor.x(), cursor.y(), base::i18n::IsRTL());
  return ShouldKeepCompactHeaderOpen(CompactHeaderKeepOpenInput{
      .cursor_x = cursor.x(), .cursor_y = cursor.y(), .visible_top_y = top,
      .frame_width = frame->width(), .full_bar_visual = bar,
      .hide_hysteresis = kZanCompactHideHysteresisDip,
      .window_active = widget->IsActive(), .crossed_top_edge = crossed_top_edge_,
      .in_snap_layouts_zone = in_snap,
      .native_drag_or_capture = IsNativeDragOrCaptureActive()});
}

bool ZanCompactTopbarController::IsMouseButtonDown(const ui::Event* event) const {
  if (event && (event->flags() & (ui::EF_LEFT_MOUSE_BUTTON |
                                  ui::EF_RIGHT_MOUSE_BUTTON |
                                  ui::EF_MIDDLE_MOUSE_BUTTON)) != 0) {
    return true;
  }
  views::Widget* w = delegate_ ? delegate_->GetFrameWidget() : nullptr;
  return w && w->IsMouseButtonDown();
}

bool ZanCompactTopbarController::IsNativeDragOrCaptureActive() const {
  views::Widget* w = delegate_ ? delegate_->GetFrameWidget() : nullptr;
  if (!w) return false;
  if (w->HasCapture()) return true;
  HWND hwnd = views::HWNDForWidget(w);
  return hwnd && ::GetCapture() == hwnd;
}

}  // namespace zan
