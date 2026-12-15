#include "chrome/browser/ui/zan/zan_vsync_pump.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "ui/aura/window.h"
#include "ui/aura/window_observer.h"
#include "ui/compositor/compositor.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

namespace zan {

namespace {

bool IsWidgetAndWindowVisible(views::Widget* widget) {
  if (!widget || widget->IsClosed() || !widget->IsVisible() ||
      widget->IsMinimized()) {
    return false;
  }
  aura::Window* win = widget->GetNativeWindow();
  return win && win->IsVisible();
}

ui::Compositor* CompositorForWidget(views::Widget* widget) {
  return (widget && !widget->IsClosed()) ? widget->GetCompositor() : nullptr;
}

float RefreshRateForCompositor(ui::Compositor* compositor) {
  return compositor ? compositor->refresh_rate() : 60.0f;
}

}  // namespace

class ZanWinVsyncPump::WindowTracker : public views::WidgetObserver,
                                       public aura::WindowObserver {
 public:
  WindowTracker(ZanWinVsyncPump* owner,
                uint64_t surface_key,
                views::Widget* widget)
      : owner_(owner), surface_key_(surface_key), widget_(widget) {
    if (widget_) {
      widget_obs_.Observe(widget_);
      if (aura::Window* win = widget_->GetNativeWindow()) {
        window_obs_.Observe(win);
      }
    }
  }
  WindowTracker(const WindowTracker&) = delete;
  WindowTracker& operator=(const WindowTracker&) = delete;
  ~WindowTracker() override = default;

  views::Widget* widget() const { return widget_; }

  // views::WidgetObserver:
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override {
    if (widget != widget_) {
      return;
    }
    const bool eff_visible = visible && IsWidgetAndWindowVisible(widget_);
    owner_->OnSurfaceStateChanged(surface_key_, CompositorForWidget(widget_),
                                  eff_visible);
  }

  void OnWidgetDestroying(views::Widget* widget) override {
    if (widget != widget_) {
      return;
    }
    widget_obs_.Reset();
    window_obs_.Reset();
    widget_ = nullptr;
    owner_->OnSurfaceWidgetDestroying(surface_key_);
  }

  // aura::WindowObserver:
  // M159 WM_SIZE minimize hides the DesktopWindowTreeHostWin root window and
  // delivers OnWindowVisibilityChanged(&root, false) to descendant observers,
  // so NEVER filter out ancestor targets — always re-evaluate effective widget
  // visibility (widget visible && !minimized && content window visible &&
  // ancestor visibility).
  void OnWindowVisibilityChanged(aura::Window* /*window*/,
                                 bool /*visible*/) override {
    if (!widget_) {
      return;
    }
    const bool eff_visible = IsWidgetAndWindowVisible(widget_);
    owner_->OnSurfaceStateChanged(surface_key_, CompositorForWidget(widget_),
                                  eff_visible);
  }

  void OnWindowDestroying(aura::Window* window) override {
    if (window_obs_.IsObservingSource(window)) {
      window_obs_.Reset();
    }
    owner_->OnSurfaceStateChanged(surface_key_, nullptr, false);
  }

 private:
  raw_ptr<ZanWinVsyncPump> owner_;
  const uint64_t surface_key_;
  raw_ptr<views::Widget> widget_;
  base::ScopedObservation<views::Widget, views::WidgetObserver> widget_obs_{
      this};
  base::ScopedObservation<aura::Window, aura::WindowObserver> window_obs_{this};
};

// static
ZanWinVsyncPump* ZanWinVsyncPump::Get() {
  static base::NoDestructor<ZanWinVsyncPump> instance;
  return instance.get();
}

ZanWinVsyncPump::ZanWinVsyncPump() {
  set_check_active_duration(false);
}

ZanWinVsyncPump::~ZanWinVsyncPump() {
  deadman_timer_.Stop();
  burst_expiry_timer_.Stop();
  DetachLeaderObserver();
  SetHostPumpActive(false);
  trackers_.clear();
}

int64_t ZanWinVsyncPump::NowMs() const {
  return (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds();
}

ui::Compositor* ZanWinVsyncPump::FindLiveCompositor(
    uintptr_t compositor_key) const {
  if (compositor_key == 0) {
    return nullptr;
  }
  for (const auto& [key, tracker] : trackers_) {
    if (!tracker || !tracker->widget()) {
      continue;
    }
    ui::Compositor* comp = CompositorForWidget(tracker->widget());
    if (comp && reinterpret_cast<uintptr_t>(comp) == compositor_key) {
      return comp;
    }
  }
  return nullptr;
}

void ZanWinVsyncPump::RegisterSurface(uint64_t surface_key,
                                      views::Widget* widget) {
  if (surface_key == 0 || !widget || widget->IsClosed()) {
    return;
  }
  for (auto it = trackers_.begin(); it != trackers_.end();) {
    if (!it->second || !it->second->widget()) {
      it = trackers_.erase(it);
    } else {
      ++it;
    }
  }
  ui::Compositor* compositor = CompositorForWidget(widget);
  const uintptr_t comp_key = reinterpret_cast<uintptr_t>(compositor);
  trackers_[surface_key] =
      std::make_unique<WindowTracker>(this, surface_key, widget);
  const bool visible = IsWidgetAndWindowVisible(widget);
  const int64_t now_ms = NowMs();
  const VsyncPumpPlan plan = policy_.UpdateWindow(
      surface_key, comp_key, visible, now_ms,
      RefreshRateForCompositor(compositor));
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::UnregisterSurface(uint64_t surface_key) {
  if (surface_key == 0) {
    return;
  }
  trackers_.erase(surface_key);
  const int64_t now_ms = NowMs();
  const VsyncPumpPlan plan = policy_.UnregisterWindow(surface_key, now_ms);
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::Kick(uint64_t surface_key) {
  if (surface_key == 0) {
    return;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!loader->is_loaded() || !loader->tick() || !loader->set_host_pump() ||
      !loader->HasCapability(ZAN_INVAR_CAP_HOST_PUMP)) {
    return;
  }
  auto it = trackers_.find(surface_key);
  if (it == trackers_.end() || !it->second || !it->second->widget()) {
    return;
  }
  const int64_t now_ms = NowMs();
  // Refresh every tracked window's current compositor refresh rate (M159's
  // Compositor::FrameIntervalUpdated updates refresh_rate_ in place without a
  // callback) so an active 240Hz window immediately promotes over a 60Hz leader.
  for (const auto& [k, tracker] : trackers_) {
    if (!tracker || !tracker->widget()) {
      continue;
    }
    views::Widget* w = tracker->widget();
    ui::Compositor* c = CompositorForWidget(w);
    policy_.SyncWindowMetadata(k, reinterpret_cast<uintptr_t>(c),
                               IsWidgetAndWindowVisible(w),
                               RefreshRateForCompositor(c));
  }
  ++generation_;
  const VsyncPumpPlan plan = policy_.KickBurst(surface_key, now_ms);
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::OnSurfaceStateChanged(uint64_t surface_key,
                                            ui::Compositor* compositor,
                                            bool visible) {
  const uintptr_t comp_key = reinterpret_cast<uintptr_t>(compositor);
  const int64_t now_ms = NowMs();
  const VsyncPumpPlan plan = policy_.UpdateWindow(
      surface_key, comp_key, visible, now_ms,
      RefreshRateForCompositor(compositor));
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::OnSurfaceWidgetDestroying(uint64_t surface_key) {
  const int64_t now_ms = NowMs();
  const VsyncPumpPlan plan = policy_.UnregisterWindow(surface_key, now_ms);
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::OnAnimationStep(base::TimeTicks timestamp) {
  if (!attached_leader_) {
    return;
  }
  const int64_t now_ms = NowMs();
  last_step_ms_ = now_ms;
  const int64_t frame_us = (timestamp - base::TimeTicks()).InMicroseconds();
  const uintptr_t leader_key = reinterpret_cast<uintptr_t>(attached_leader_.get());
  const VsyncStepResult step =
      policy_.OnLeaderAnimationStep(leader_key, now_ms, frame_us);
  // Sample all tracked windows' live compositor refresh rates on each step so a
  // candidate window upgraded from 60Hz -> 240Hz by M159 FrameIntervalUpdated
  // mid-lease promotes automatically without requiring another Kick().
  for (const auto& [k, tracker] : trackers_) {
    if (!tracker || !tracker->widget()) {
      continue;
    }
    views::Widget* w = tracker->widget();
    ui::Compositor* c = CompositorForWidget(w);
    policy_.SyncWindowMetadata(k, reinterpret_cast<uintptr_t>(c),
                               IsWidgetAndWindowVisible(w),
                               RefreshRateForCompositor(c));
  }
  const VsyncPumpPlan plan = policy_.Reconcile(now_ms);
  ApplyPlan(plan, now_ms);
  if (step.should_tick) {
    ZanInvarLoader* loader = ZanInvarLoader::Get();
    if (loader->is_loaded() && loader->tick()) {
      const uint64_t generation = generation_;
      loader->tick()();
      // A synchronous input or window callback can renew even the same
      // compositor at the same timestamp. Its kick owns the next frame.
      auto needs_frame_fn = loader->needs_frame();
      if (generation != generation_ || !host_pump_active_ || !needs_frame_fn ||
          !loader->HasCapability(ZAN_INVAR_CAP_FRAME_DEMAND)) {
        return;
      }
      const bool needs_frame = needs_frame_fn() != 0;
      if (generation != generation_) {
        return;
      }
      const int64_t after_ms = NowMs();
      const auto next = policy_.OnFrameDemand(needs_frame, after_ms);
      if (next != plan) {
        ApplyPlan(next, after_ms);
      }
    }
  }
}

void ZanWinVsyncPump::OnCompositingShuttingDown(ui::Compositor* compositor) {
  if (!compositor) {
    return;
  }
  const uintptr_t comp_key = reinterpret_cast<uintptr_t>(compositor);
  if (attached_leader_ == compositor) {
    ++generation_;
    compositor->RemoveAnimationObserver(this);
    attached_leader_ = nullptr;
  }
  const int64_t now_ms = NowMs();
  const VsyncPumpPlan plan =
      policy_.OnCompositorShuttingDown(comp_key, now_ms);
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::OnDeadmanFired() {
  if (!attached_leader_) {
    return;
  }
  const int64_t now_ms = NowMs();
  // Lazy deadman verification: if a real OnAnimationStep arrived within the
  // last kZanVsyncDeadmanTimeoutMs, simply reschedule for the remaining window
  // instead of calling OneShotTimer::Start on every 240Hz frame!
  const int64_t reference_ms = std::max(leader_attached_ms_, last_step_ms_);
  const int64_t elapsed_ms = now_ms - reference_ms;
  if (elapsed_ms < kZanVsyncDeadmanTimeoutMs) {
    deadman_timer_.Start(
        FROM_HERE, base::Milliseconds(kZanVsyncDeadmanTimeoutMs - elapsed_ms),
        base::BindOnce(&ZanWinVsyncPump::OnDeadmanFired,
                       base::Unretained(this)));
    return;
  }
  const VsyncPumpPlan plan = policy_.OnDeadmanTimeout(now_ms);
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::OnBurstExpiryFired() {
  scheduled_burst_until_ms_ = 0;
  const int64_t now_ms = NowMs();
  const VsyncPumpPlan plan = policy_.OnBurstExpiryTimeout(now_ms);
  ApplyPlan(plan, now_ms);
}

void ZanWinVsyncPump::ApplyPlan(const VsyncPumpPlan& plan, int64_t now_ms) {
  ui::Compositor* desired =
      (plan.leader_compositor_key != 0)
          ? FindLiveCompositor(plan.leader_compositor_key)
          : nullptr;

  if (!desired) {
    deadman_timer_.Stop();
    burst_expiry_timer_.Stop();
    scheduled_burst_until_ms_ = 0;
    DetachLeaderObserver();
    SetHostPumpActive(false);
    return;
  }

  const bool switched_leader = (attached_leader_ != desired);
  if (switched_leader) {
    DetachLeaderObserver();
    attached_leader_ = desired;
    leader_attached_ms_ = now_ms;
    last_step_ms_ = -1;
    attached_leader_->AddAnimationObserver(this);
  }
  // Only claim Invar clock ownership (`host_pump_active = true`) once the
  // attached leader has proven liveness by delivering a real OnAnimationStep.
  SetHostPumpActive(plan.host_pump_active);

  if (switched_leader || !deadman_timer_.IsRunning()) {
    deadman_timer_.Start(
        FROM_HERE, base::Milliseconds(plan.deadman_delay_ms),
        base::BindOnce(&ZanWinVsyncPump::OnDeadmanFired,
                       base::Unretained(this)));
  }
  if (plan.burst_until_ms > now_ms &&
      (plan.burst_until_ms != scheduled_burst_until_ms_ ||
       !burst_expiry_timer_.IsRunning())) {
    scheduled_burst_until_ms_ = plan.burst_until_ms;
    burst_expiry_timer_.Start(
        FROM_HERE, base::Milliseconds(plan.burst_until_ms - now_ms),
        base::BindOnce(&ZanWinVsyncPump::OnBurstExpiryFired,
                       base::Unretained(this)));
  }
}

void ZanWinVsyncPump::SetHostPumpActive(bool active) {
  if (host_pump_active_ == active) {
    return;
  }
  host_pump_active_ = active;
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (loader->is_loaded() && loader->set_host_pump()) {
    loader->set_host_pump()(active ? 1 : 0);
  }
}

void ZanWinVsyncPump::DetachLeaderObserver() {
  if (attached_leader_) {
    ++generation_;
    attached_leader_->RemoveAnimationObserver(this);
    attached_leader_ = nullptr;
  }
}

}  // namespace zan
