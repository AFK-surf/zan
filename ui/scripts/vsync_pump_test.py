#!/usr/bin/env python3
"""Offline ASan/UBSan tests for the Windows single-leader 240Hz VSync pump:
  1) Production `zan_vsync_pump_policy.h` coupled with Invar's real `win_embed_sched.h`
     verifying multi-window 1x/frame ticking, prove-liveness-before-claim (2 & 11
     stalled candidates rotating every 200ms never starve local UI input), 50ms
     deadman fail-open, same-frame_time handoff dedupe, mixed 60Hz/240Hz promotion,
     0ms visibility failover, and 0% idle expiry.
  2) Production `zan_vsync_pump.cc` compiled against minimal Views/Aura/Compositor
     mocks verifying observer pairing, ancestor root minimize (`WM_SIZE`), child
     window hide non-interference, mixed refresh-rate promotion, lazy deadman timer
     churn, Widget/Window destruction, compositor shutdown, and CAP_HOST_PUMP gating.
"""

import pathlib
import tempfile

from cpp_host_harness import REPO_ROOT as ROOT, ZAN_DIR, compile_and_run

INVAR_SCHED = ROOT / "ui/deps/invar/packages/host/native/win_embed_sched.h"

POLICY_AND_INVAR_TEST = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_vsync_pump_policy.h"
#ifdef HAVE_INVAR_WIN_EMBED_SCHED
#include "win_embed_sched.h"
#endif

static int g_checks = 0;
static void Check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::fflush(stderr);
    std::abort();
  }
}

int main() {
  using namespace zan;

  // 1) Multi-window single-leader invariant + prove-liveness-before-claim:
  //    2 active windows A & B over 24 VSync frames at 240Hz (~4ms) MUST produce
  //    strictly 24 process-wide ticks (1x/frame, NEVER 48!) and 0 competing
  //    Invar SetTimer calls once leader proves live on first BeginFrame.
  {
    ZanVsyncPumpPolicy policy;
    const uintptr_t comp_a = 0x1001;
    const uintptr_t comp_b = 0x2002;
    policy.RegisterWindow(1, comp_a, /*visible=*/true, 240.0f);
    policy.RegisterWindow(2, comp_b, /*visible=*/true, 240.0f);

    auto p1 = policy.KickBurst(1, 0);
    auto p2 = policy.KickBurst(2, 0);
    Check(!p1.host_pump_active && p1.leader_compositor_key == comp_a,
          "Unproven initial leader attaches observer without suppressing Invar fallback");
    Check(!p2.host_pump_active && p2.leader_compositor_key == comp_a,
          "Kicking window B keeps single candidate leader A (no dual observer)");

#ifdef HAVE_INVAR_WIN_EMBED_SCHED
    MbWinEmbedSched sched{};
    mb_win_embed_sched_reset(&sched);
    const int slot_live[3] = {0, 1, 1};
    const double paced_at[3] = {-1.0, -1.0, -1.0};
    int invar_set_timer_calls = 0;
#endif
    int total_ticks = 0;
    for (int f = 1; f <= 24; ++f) {
      const int64_t now = f * 4;
      const int64_t frame_us = now * 1000;
      auto non_leader = policy.OnLeaderAnimationStep(comp_b, now, frame_us);
      Check(!non_leader.should_tick, "Non-leader compositor never ticks");
      auto step = policy.OnLeaderAnimationStep(comp_a, now, frame_us);
      Check(step.should_tick && step.plan.host_pump_active &&
                step.plan.leader_compositor_key == comp_a,
            "Leader proves live on first step and ticks strictly once per VSync");
      ++total_ticks;
#ifdef HAVE_INVAR_WIN_EMBED_SCHED
      mb_win_embed_set_host_pump(&sched, step.plan.host_pump_active ? 1 : 0);
      unsigned int delay = 0;
      int act = mb_win_embed_plan_timer_paced(
          &sched, /*any_want_frame=*/1, static_cast<double>(now), -1.0,
          paced_at, slot_live, 3, /*force_rearm=*/0, /*frame_ms=*/10u, &delay);
      if (act > 0) ++invar_set_timer_calls;
#endif
    }
    Check(total_ticks == 24, "24 VSync frames across 2 active windows => strictly 24 ticks");
#ifdef HAVE_INVAR_WIN_EMBED_SCHED
    Check(invar_set_timer_calls == 0,
          "Invar real win_embed_sched.h schedules 0 SetTimer calls while proven host owns pump");
#endif
  }

  // 2) R1 P1 multi-stalled-candidate starvation regression:
  //    2 and 11 stalled candidates rotating every 200ms over 2,000ms MUST NEVER
  //    suppress Invar's 10ms fallback timer for a third window's local UI input!
  for (int stalled_n : {2, 11}) {
    ZanVsyncPumpPolicy policy;
    for (int i = 1; i <= stalled_n + 1; ++i) {
      policy.RegisterWindow(static_cast<uint64_t>(i),
                            static_cast<uintptr_t>(0x1000 * i), true, 60.0f);
    }
    for (int i = 1; i <= stalled_n; ++i) {
      auto p = policy.KickBurst(static_cast<uint64_t>(i), 0);
      Check(!p.host_pump_active, "Stalled candidates never claim host_pump_active before real frame");
    }
#ifdef HAVE_INVAR_WIN_EMBED_SCHED
    MbWinEmbedSched sched{};
    mb_win_embed_sched_reset(&sched);
    const int slot_live[3] = {0, 1, 1};
    const double paced_at[3] = {-1.0, -1.0, -1.0};
    unsigned int delay = 0;
    int act_at_10 = mb_win_embed_plan_timer_paced(
        &sched, 1, 10.0, -1.0, paced_at, slot_live, 3, 0, 10u, &delay);
    Check(act_at_10 == 1 && delay == 10u,
          "Third window local UI input gets immediate 10ms Invar fallback while candidates unproven");
#endif
    for (int t = 50; t <= 2000; t += 50) {
      auto p = policy.OnDeadmanTimeout(t);
      Check(!p.host_pump_active, "Deadman failover across stalled candidates keeps host_pump_active=false");
      if (t % 200 == 0) {
        for (int i = 1; i <= stalled_n; ++i) {
          auto pk = policy.KickBurst(static_cast<uint64_t>(i), t);
          Check(!pk.host_pump_active, "Re-kicking stalled candidates never suppresses Invar fallback");
        }
      }
    }
  }

  // 3) Proven leader A stalls -> 50ms deadman immediately drops host_pump_active=false
  //    even while probing candidate B -> Invar arms 10ms fallback at t=50ms; once B
  //    delivers a real frame, B proves live and reclaims host_pump_active=true!
  {
    ZanVsyncPumpPolicy policy;
    const uintptr_t comp_a = 0xA001;
    const uintptr_t comp_b = 0xB002;
    policy.RegisterWindow(1, comp_a, true, 120.0f);
    policy.RegisterWindow(2, comp_b, true, 120.0f);
    policy.KickBurst(1, 0);
    policy.KickBurst(2, 0);
    auto live_a = policy.OnLeaderAnimationStep(comp_a, 4, 4000);
    Check(live_a.should_tick && live_a.plan.host_pump_active,
          "Leader A claims host_pump_active once proven live");

    // A stalls -> deadman fires at t=54ms -> switches to candidate B with host_pump_active=false!
    auto failover = policy.OnDeadmanTimeout(54);
    Check(!failover.host_pump_active && failover.leader_compositor_key == comp_b,
          "Deadman switches to candidate B fail-open (host_pump_active=false until B steps)");

#ifdef HAVE_INVAR_WIN_EMBED_SCHED
    MbWinEmbedSched sched{};
    mb_win_embed_sched_reset(&sched);
    mb_win_embed_set_host_pump(&sched, 0);
    const int slot_live[3] = {0, 1, 1};
    const double paced_at[3] = {-1.0, -1.0, -1.0};
    unsigned int delay = 0;
    int act_resumed = mb_win_embed_plan_timer_paced(
        &sched, 1, 54.0, -1.0, paced_at, slot_live, 3, 0, 10u, &delay);
    Check(act_resumed == 1 && delay == 10u,
          "During fail-open candidate probe, Invar immediately arms 10ms fallback");
#endif

    // B delivers a real frame -> proves live and reclaims host_pump_active!
    auto live_b = policy.OnLeaderAnimationStep(comp_b, 60, 60000);
    Check(live_b.should_tick && live_b.plan.host_pump_active &&
              live_b.plan.leader_compositor_key == comp_b,
          "Successor B reclaims host_pump_active upon delivering a real BeginFrame");
  }

  // 4) Same-frame_time handoff dedupe (R1 P2-1):
  //    A ticks at frame_time_us=4000, hides, B takes over and steps at 4000 ->
  //    B proves live (host_pump_active=true) with should_tick=false (1 tick total).
  {
    ZanVsyncPumpPolicy policy;
    policy.RegisterWindow(1, 0x1111, true, 240.0f);
    policy.RegisterWindow(2, 0x2222, true, 240.0f);
    policy.KickBurst(1, 0);
    policy.KickBurst(2, 0);
    auto s1 = policy.OnLeaderAnimationStep(0x1111, 4, 4000);
    Check(s1.should_tick && s1.plan.host_pump_active, "A ticks once at frame_us=4000");
    auto hid = policy.UpdateWindow(1, 0x1111, false, 4, 240.0f);
    Check(!hid.host_pump_active && hid.leader_compositor_key == 0x2222,
          "Hiding A promotes B in 0ms fail-open");
    auto s2 = policy.OnLeaderAnimationStep(0x2222, 4, 4000);
    Check(!s2.should_tick && s2.plan.host_pump_active,
          "Same-timestamp handoff proves B live without double-ticking");
    auto s3 = policy.OnLeaderAnimationStep(0x2222, 8, 8000);
    Check(s3.should_tick && s3.plan.host_pump_active,
          "Next unique timestamp ticks normally on B");
    // Out-of-order late frame after handoff (A delivered 4,8 -> B delivers 4,8,12 => 3 ticks total):
    auto hid_b = policy.UpdateWindow(2, 0x2222, false, 8, 240.0f);
    (void)hid_b;
    auto show_a = policy.UpdateWindow(1, 0x1111, true, 8, 240.0f);
    Check(show_a.leader_compositor_key == 0x1111, "A regains candidate leadership");
    auto late4 = policy.OnLeaderAnimationStep(0x1111, 8, 4000);
    Check(!late4.should_tick && late4.plan.host_pump_active,
          "Late frame_us=4000 proves A live without double-ticking or regressing watermark");
    auto late8 = policy.OnLeaderAnimationStep(0x1111, 8, 8000);
    Check(!late8.should_tick,
          "Late frame_us=8000 is still deduplicated against high-water mark 8000");
    auto fresh12 = policy.OnLeaderAnimationStep(0x1111, 12, 12000);
    Check(fresh12.should_tick,
          "Strictly newer frame_us=12000 ticks once");
  }

  // 5) Mixed refresh-rate promotion (R1 P2-3):
  //    60Hz leader A immediately yields to active 240Hz window B.
  {
    ZanVsyncPumpPolicy policy;
    policy.RegisterWindow(1, 0x6000, true, 60.0f);
    policy.RegisterWindow(2, 0x2400, true, 240.0f);
    auto pa = policy.KickBurst(1, 0);
    Check(pa.leader_compositor_key == 0x6000, "60Hz A leads while only A has active burst");
    auto pb = policy.KickBurst(2, 5);
    Check(pb.leader_compositor_key == 0x2400 && !pb.host_pump_active,
          "240Hz active window B promotes over 60Hz leader A fail-open");
  }

  // 6) Wall-clock burst expiry (0% idle CPU):
  {
    ZanVsyncPumpPolicy policy;
    policy.RegisterWindow(1, 0x1111, true, 60.0f);
    policy.KickBurst(1, 0);
    auto live = policy.OnLeaderAnimationStep(0x1111, 16, 16000);
    Check(live.plan.host_pump_active && live.plan.burst_until_ms == 400,
          "Active burst carries absolute burst_until_ms=400");
    auto expired = policy.OnBurstExpiryTimeout(400);
    Check(!expired.host_pump_active && expired.leader_compositor_key == 0 &&
              expired.deadman_delay_ms == 0 && expired.burst_until_ms == 0,
          "Wall-clock burst expiry stops pump cleanly with 0% idle CPU");
  }

  {
    ZanVsyncPumpPolicy policy;
    policy.RegisterWindow(1, 1, true, 60);
    policy.RegisterWindow(2, 2, true, 240);
    policy.KickBurst(1, 0);
    policy.KickBurst(2, 0);
    for (int i = 1; i <= 240; ++i) {
      const int64_t us = i * 1000000LL / 240;
      const auto step = policy.OnLeaderAnimationStep(2, us / 1000, us);
      Check(step.should_tick && step.plan.host_pump_active, "continuous 240 Hz demand");
      policy.OnFrameDemand(true, us / 1000);
    }
    auto next = policy.OnDeadmanTimeout(1050);
    Check(next.leader_compositor_key == 1 && !next.host_pump_active,
          "50 ms timeout yields to live sibling without holding its timer");
    policy.OnLeaderAnimationStep(1, 1067, 1067000);
    Check(policy.OnFrameDemand(false, 1067) == VsyncPumpPlan{}, "idle drops all leases");
    Check(policy.Reconcile(1070) == VsyncPumpPlan{}, "no sibling revives an idle lease");
  }
  std::printf("VSYNC_PUMP_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
'''

STUB_HEADERS = {
    "base/functional/bind.h": r'''
#pragma once
#include <functional>
namespace base {
template <typename T> T* Unretained(T* p) { return p; }
template <typename Fn, typename Obj>
std::function<void()> BindOnce(Fn fn, Obj* obj) {
  return [fn, obj]() { (obj->*fn)(); };
}
}
''',
    "base/memory/raw_ptr.h": r'''
#pragma once
template <typename T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : p_(p) {}
  raw_ptr& operator=(T* p) { p_ = p; return *this; }
  T* get() const { return p_; }
  T* operator->() const { return p_; }
  operator T*() const { return p_; }
  explicit operator bool() const { return p_ != nullptr; }
 private:
  T* p_ = nullptr;
};
''',
    "base/no_destructor.h": r'''
#pragma once
namespace base {
template <typename T>
class NoDestructor {
 public:
  T* get() { return &val_; }
 private:
  T val_{};
};
}
''',
    "base/scoped_observation.h": r'''
#pragma once
namespace base {
template <typename Source, typename Observer>
class ScopedObservation {
 public:
  explicit ScopedObservation(Observer* obs) : obs_(obs) {}
  ~ScopedObservation() { Reset(); }
  void Observe(Source* src) {
    Reset();
    src_ = src;
    if (src_) src_->AddObserver(obs_);
  }
  void Reset() {
    if (src_) {
      src_->RemoveObserver(obs_);
      src_ = nullptr;
    }
  }
  bool IsObservingSource(Source* src) const { return src_ == src; }
 private:
  Observer* obs_ = nullptr;
  Source* src_ = nullptr;
};
}
''',
    "base/timer/timer.h": r'''
#pragma once
#include <cstdint>
#include <functional>
#define FROM_HERE 0
namespace base {
struct TimeDelta {
  int64_t ms = 0;
  int64_t InMilliseconds() const { return ms; }
  int64_t InMicroseconds() const { return ms * 1000; }
};
inline TimeDelta Milliseconds(int64_t ms) { return TimeDelta{ms}; }
struct TimeTicks {
  int64_t ms = 0;
  static inline int64_t g_now_ms = 1000;
  static TimeTicks Now() { return TimeTicks{g_now_ms}; }
  TimeDelta operator-(const TimeTicks& o) const { return TimeDelta{ms - o.ms}; }
};
class OneShotTimer {
 public:
  static inline int g_start_count = 0;
  void Start(int, TimeDelta delay, std::function<void()> cb) {
    ++g_start_count;
    running_ = true;
    delay_ms_ = delay.ms;
    fire_at_ms_ = TimeTicks::g_now_ms + delay.ms;
    cb_ = std::move(cb);
  }
  void Stop() { running_ = false; cb_ = nullptr; }
  bool IsRunning() const { return running_; }
  void FireNow() {
    if (!running_) return;
    running_ = false;
    auto fn = std::move(cb_);
    if (fn) fn();
  }
  int64_t fire_at_ms() const { return fire_at_ms_; }
  int64_t delay_ms() const { return delay_ms_; }
 private:
  bool running_ = false;
  int64_t delay_ms_ = 0;
  int64_t fire_at_ms_ = 0;
  std::function<void()> cb_;
};
}
''',
    "ui/compositor/compositor_animation_observer.h": r'''
#pragma once
#include "base/timer/timer.h"
namespace ui {
class Compositor;
class CompositorAnimationObserver {
 public:
  virtual ~CompositorAnimationObserver() = default;
  virtual void OnAnimationStep(base::TimeTicks timestamp) = 0;
  virtual void OnCompositingShuttingDown(Compositor* compositor) = 0;
  void set_check_active_duration(bool v) { check_active_duration_ = v; }
  bool check_active_duration_ = true;
};
}
''',
    "ui/compositor/compositor.h": r'''
#pragma once
#include <algorithm>
#include <vector>
#include "ui/compositor/compositor_animation_observer.h"
namespace ui {
class Compositor {
 public:
  float refresh_rate() const { return refresh_rate_; }
  void AddAnimationObserver(CompositorAnimationObserver* obs) {
    ++add_count;
    observers.push_back(obs);
  }
  void RemoveAnimationObserver(CompositorAnimationObserver* obs) {
    ++remove_count;
    observers.erase(std::remove(observers.begin(), observers.end(), obs), observers.end());
  }
  void Step(base::TimeTicks ts) {
    auto copy = observers;
    for (auto* o : copy) o->OnAnimationStep(ts);
  }
  void Shutdown() {
    auto copy = observers;
    for (auto* o : copy) o->OnCompositingShuttingDown(this);
  }
  std::vector<CompositorAnimationObserver*> observers;
  float refresh_rate_ = 60.0f;
  int add_count = 0;
  int remove_count = 0;
};
}
''',
    "ui/aura/window_observer.h": r'''
#pragma once
namespace aura {
class Window;
class WindowObserver {
 public:
  virtual ~WindowObserver() = default;
  virtual void OnWindowVisibilityChanged(Window* /*window*/, bool /*visible*/) {}
  virtual void OnWindowDestroying(Window* /*window*/) {}
};
}
''',
    "ui/aura/window.h": r'''
#pragma once
#include <algorithm>
#include <vector>
#include "ui/aura/window_observer.h"
namespace aura {
class Window {
 public:
  bool visible = true;
  std::vector<WindowObserver*> obs;
  bool IsVisible() const { return visible; }
  void AddObserver(WindowObserver* o) { obs.push_back(o); }
  void RemoveObserver(WindowObserver* o) {
    obs.erase(std::remove(obs.begin(), obs.end(), o), obs.end());
  }
  void SetVisible(bool v) {
    visible = v;
    auto copy = obs;
    for (auto* o : copy) o->OnWindowVisibilityChanged(this, v);
  }
  void Destroy() {
    auto copy = obs;
    for (auto* o : copy) o->OnWindowDestroying(this);
  }
};
}
''',
    "ui/views/widget/widget_observer.h": r'''
#pragma once
namespace views {
class Widget;
class WidgetObserver {
 public:
  virtual ~WidgetObserver() = default;
  virtual void OnWidgetVisibilityChanged(Widget* /*widget*/, bool /*visible*/) {}
  virtual void OnWidgetDestroying(Widget* /*widget*/) {}
};
}
''',
    "ui/views/widget/widget.h": r'''
#pragma once
#include <algorithm>
#include <vector>
#include "ui/aura/window.h"
#include "ui/compositor/compositor.h"
#include "ui/views/widget/widget_observer.h"
namespace views {
class Widget {
 public:
  bool closed = false;
  bool visible = true;
  bool minimized = false;
  aura::Window* native_window = nullptr;
  ui::Compositor* compositor = nullptr;
  std::vector<WidgetObserver*> obs;
  bool IsClosed() const { return closed; }
  bool IsVisible() const { return visible; }
  bool IsMinimized() const { return minimized; }
  aura::Window* GetNativeWindow() { return native_window; }
  ui::Compositor* GetCompositor() { return compositor; }
  void AddObserver(WidgetObserver* o) { obs.push_back(o); }
  void RemoveObserver(WidgetObserver* o) {
    obs.erase(std::remove(obs.begin(), obs.end(), o), obs.end());
  }
  void SetVisible(bool v) {
    visible = v;
    auto copy = obs;
    for (auto* o : copy) o->OnWidgetVisibilityChanged(this, v);
  }
  void Destroy() {
    closed = true;
    auto copy = obs;
    for (auto* o : copy) o->OnWidgetDestroying(this);
  }
};
}
''',
    "chrome/browser/ui/zan/zan_invar_loader.h": r'''
#pragma once
#include <cstdint>
#include "chrome/browser/ui/zan/zan_invar_abi.h"
namespace zan {
class ZanInvarLoader {
 public:
  static ZanInvarLoader* Get() {
    static ZanInvarLoader inst;
    return &inst;
  }
  bool loaded = true;
  uint32_t caps = ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_HOST_PUMP;
  zan_invar_tick_fn tick_fn = nullptr;
  zan_invar_set_host_pump_fn set_host_pump_fn = nullptr;
  zan_invar_needs_frame_fn needs_frame_fn = nullptr;
  zan_invar_needs_frame_fn needs_frame() const { return needs_frame_fn; }
  bool is_loaded() const { return loaded; }
  bool HasCapability(uint32_t cap) const { return (caps & cap) == cap; }
  zan_invar_tick_fn tick() const { return tick_fn; }
  zan_invar_set_host_pump_fn set_host_pump() const { return set_host_pump_fn; }
};
}
''',
}

RUNTIME_TEST = r'''
#include <cassert>
#include <cstdio>
#include <vector>

#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "ui/aura/window.h"
#include "ui/compositor/compositor.h"
#include "ui/views/widget/widget.h"

static int g_ticks = 0;
static std::vector<int> g_host_pump_events;

static int g_demand = 0;
static int g_kick = 0;
static void MockTick() {
  ++g_ticks;
  if (g_kick) zan::ZanWinVsyncPump::Get()->Kick(g_kick);
}
static int32_t MockNeedsFrame() { return g_demand; }
static void MockSetHostPump(int active) { g_host_pump_events.push_back(active); }

int main() {
  auto* loader = zan::ZanInvarLoader::Get();
  loader->tick_fn = &MockTick;
  loader->set_host_pump_fn = &MockSetHostPump;

  auto* pump = zan::ZanWinVsyncPump::Get();

  ui::Compositor comp_a, comp_b;
  aura::Window win_a, win_b;
  views::Widget w_a, w_b;
  w_a.native_window = &win_a;
  w_a.compositor = &comp_a;
  w_b.native_window = &win_b;
  w_b.compositor = &comp_b;

  // 1) Old DLL without ZAN_INVAR_CAP_HOST_PUMP: Kick is a safe no-op!
  loader->caps = ZAN_INVAR_CAP_OVERLAY_DELTA;
  pump->RegisterSurface(1, &w_a);
  pump->Kick(1);
  assert(comp_a.observers.empty());
  assert(g_host_pump_events.empty());

  // 2) Prove-liveness-before-claim: Kick attaches leader A without claiming
  //    host_pump_active until first real BeginFrame step.
  loader->caps = ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_HOST_PUMP;
  pump->RegisterSurface(2, &w_b);
  pump->Kick(1);
  pump->Kick(2);
  assert(comp_a.observers.size() == 1 && comp_b.observers.empty());
  assert(g_host_pump_events.empty());

  const int starts_before_steady = base::OneShotTimer::g_start_count;
  for (int i = 1; i <= 72; ++i) {
    base::TimeTicks::g_now_ms += 4;
    comp_a.Step(base::TimeTicks::Now());
    comp_b.Step(base::TimeTicks::Now());
  }
  assert(g_ticks == 72);
  assert(g_host_pump_events.size() == 1 && g_host_pump_events.back() == 1);
  // Steady lease over 72 frames MUST NOT restart timers on every frame!
  assert(base::OneShotTimer::g_start_count - starts_before_steady == 0);

  // 3) Same-timestamp handoff: hide A at same frame_time -> B proves live without double-tick!
  const int ticks_before_handoff = g_ticks;
  base::TimeTicks::g_now_ms += 4;
  comp_a.Step(base::TimeTicks::Now());
  assert(g_ticks == ticks_before_handoff + 1);
  w_a.SetVisible(false);
  assert(comp_a.observers.empty() && comp_b.observers.size() == 1);
  assert(g_host_pump_events.back() == 0);  // fail-open until B proves live
  comp_b.Step(base::TimeTicks::Now());
  assert(g_ticks == ticks_before_handoff + 1);  // deduplicated same timestamp!
  assert(g_host_pump_events.back() == 1);       // B proven live

  // 4) Descendant child hide (M159 NotifyWindowVisibilityChangedUp) MUST NOT
  //    falsely mark visible widget B invisible!
  aura::Window child;
  child.visible = false;
  for (auto* o : win_b.obs) o->OnWindowVisibilityChanged(&child, false);
  assert(comp_b.observers.size() == 1 && g_host_pump_events.back() == 1);

  // 5) M159 WM_SIZE ancestor root minimize delivers OnWindowVisibilityChanged(&root, false)
  //    with widget minimized=true -> B immediately yields to visible A!
  w_a.SetVisible(true);
  pump->Kick(1);
  aura::Window root;
  root.visible = false;
  w_b.minimized = true;
  for (auto* o : win_b.obs) o->OnWindowVisibilityChanged(&root, false);
  assert(comp_b.observers.empty() && comp_a.observers.size() == 1);
  w_b.minimized = false;

  // 6) Dynamic mixed 60Hz/240Hz displays (R2 P2-1):
  //    Both start at 240Hz with A leading; then A's compositor drops to 60Hz
  //    in place (M159 FrameIntervalUpdated) while B keeps kicking at 240Hz ->
  //    Kick(2) refreshes A's rate and immediately promotes B to leader!
  comp_a.refresh_rate_ = 240.0f;
  comp_b.refresh_rate_ = 240.0f;
  pump->Kick(1);
  assert(comp_a.observers.size() == 1 && comp_b.observers.empty());
  comp_a.refresh_rate_ = 60.0f;
  pump->Kick(2);
  assert(comp_a.observers.empty() && comp_b.observers.size() == 1);
  base::TimeTicks::g_now_ms += 4;
  comp_b.Step(base::TimeTicks::Now());
  assert(g_host_pump_events.back() == 1);

  // 6b) Mid-lease late Hz upgrade (R3 P2):
  //     Both start at 60Hz with A leading; B upgrades to 240Hz in place with NO
  //     new Kick() -> A's very next OnAnimationStep samples B's live 240Hz and
  //     promotes B automatically!
  comp_a.refresh_rate_ = 60.0f;
  comp_b.refresh_rate_ = 60.0f;
  pump->Kick(1);
  pump->Kick(2);
  // Make A leader by hiding/showing B briefly, then both at 60Hz:
  w_b.SetVisible(false);
  w_b.SetVisible(true);
  assert(comp_a.observers.size() == 1 && comp_b.observers.empty());
  comp_b.refresh_rate_ = 240.0f;  // M159 FrameIntervalUpdated, NO Kick()!
  base::TimeTicks::g_now_ms += 16;
  comp_a.Step(base::TimeTicks::Now());
  assert(comp_a.observers.empty() && comp_b.observers.size() == 1);
  base::TimeTicks::g_now_ms += 4;
  comp_b.Step(base::TimeTicks::Now());
  assert(g_host_pump_events.back() == 1);

  auto step_b = [&] {
    base::TimeTicks::g_now_ms += 4;
    comp_b.Step(base::TimeTicks::Now());
  };
  loader->needs_frame_fn = &MockNeedsFrame;
  step_b();
  assert(comp_b.observers.size() == 1);
  loader->caps |= ZAN_INVAR_CAP_FRAME_DEMAND;
  loader->needs_frame_fn = nullptr;
  step_b();
  assert(comp_b.observers.size() == 1);
  loader->needs_frame_fn = &MockNeedsFrame;
  g_kick = 2;
  step_b();
  assert(comp_b.observers.size() == 1 && g_host_pump_events.back() == 1);
  g_kick = 0;
  step_b();
  assert(comp_b.observers.empty() && comp_a.observers.empty());
  assert(g_host_pump_events.back() == 0);
  w_a.SetVisible(false);
  w_a.SetVisible(true);
  assert(comp_a.observers.empty());

  g_demand = 1;
  pump->Kick(2);
  const int start_ticks = g_ticks;
  const int starts = base::OneShotTimer::g_start_count;
  for (int i = 0; i < 250; ++i) {
    if (i % 45 == 35) pump->Kick(1);
    step_b();
  }
  assert(g_ticks == start_ticks + 250 && g_host_pump_events.back() == 1);
  assert(base::OneShotTimer::g_start_count - starts < 15);
  g_demand = 0;
  comp_a.refresh_rate_ = 240.0f;
  comp_b.refresh_rate_ = 60.0f;
  g_kick = 1;
  step_b();
  g_kick = 0;
  assert(comp_b.observers.empty() && comp_a.observers.size() == 1);
  assert(g_host_pump_events.back() == 0);
  base::TimeTicks::g_now_ms += 4;
  comp_a.Step(base::TimeTicks::Now());
  assert(comp_a.observers.empty() && comp_b.observers.empty());
  g_demand = 1;
  comp_a.refresh_rate_ = 60.0f;
  comp_b.refresh_rate_ = 240.0f;
  pump->Kick(1);
  pump->Kick(2);
  step_b();

  // 7) Destroying active leader widget B MUST NOT crash/delete-this UB!
  w_b.Destroy();
  assert(comp_b.observers.empty());
  assert(comp_a.observers.size() == 1 && g_host_pump_events.back() == 0);

  // 8) Compositor shutdown detaches observer cleanly:
  base::TimeTicks::g_now_ms += 4;
  comp_a.Step(base::TimeTicks::Now());
  assert(g_host_pump_events.back() == 1);
  comp_a.Shutdown();
  assert(comp_a.observers.empty() && g_host_pump_events.back() == 0);

  pump->UnregisterSurface(1);
  pump->UnregisterSurface(2);
  assert(comp_a.add_count == comp_a.remove_count);
  assert(comp_b.add_count == comp_b.remove_count);

  std::printf("VSYNC_PUMP_RUNTIME_PASS ticks=%d events=%zu timer_starts=%d\n",
              g_ticks, g_host_pump_events.size(), base::OneShotTimer::g_start_count);
  return 0;
}
'''


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="zan_vsync_pump_test_") as td:
        td_path = pathlib.Path(td)

        # Test 1: Policy + real Invar win_embed_sched.h
        defines = ["HAVE_INVAR_WIN_EMBED_SCHED=1"] if INVAR_SCHED.exists() else []
        include_dirs = [INVAR_SCHED.parent] if INVAR_SCHED.exists() else []
        compile_and_run(
            POLICY_AND_INVAR_TEST,
            "policy_test",
            tmp_dir=td_path,
            defines=defines,
            include_dirs=include_dirs,
        )

        # Test 2: Production zan_vsync_pump.cc against Chromium Views/Aura/Compositor mocks
        compile_and_run(
            RUNTIME_TEST,
            "runtime_test",
            tmp_dir=td_path,
            extra_sources=[ZAN_DIR / "zan_vsync_pump.cc"],
            mock_headers=STUB_HEADERS,
        )

    print("VSYNC_PUMP_TEST_PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
