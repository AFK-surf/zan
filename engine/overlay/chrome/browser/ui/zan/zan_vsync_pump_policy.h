#ifndef CHROME_BROWSER_UI_ZAN_ZAN_VSYNC_PUMP_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_VSYNC_PUMP_POLICY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace zan {

// Pure C++20 state machine for the Windows single-leader Chromium BeginFrame /
// VSync frame pump driving Invar (`mb_embed_set_host_pump` + `mb_embed_tick`).
//
// Core invariants:
// 1. At most ONE `leader_compositor_key` across the entire process is attached
//    to `ui::Compositor::AddAnimationObserver` at any instant -> strictly 1x
//    process-wide `mb_embed_tick()` per unique BeginFrame timestamp even across
//    N open windows or mid-frame leader handoffs.
// 2. Prove-liveness-before-claim (fail-open): attaching or switching to a
//    candidate leader NEVER suppresses Invar's fallback timer (`host_pump_active`
//    stays `false`) until that leader delivers a real `OnAnimationStep`. If a
//    proven leader stalls (50 ms deadman), `host_pump_active` immediately drops
//    to `false` even while probing the next candidate, so N stalled/occluded
//    windows can NEVER starve another window's local UI input.
// 3. Mixed-refresh display priority: among eligible visible non-stalled windows
//    with an active burst lease, the highest `refresh_rate_hz` window leads
//    (keeping the current leader on ties), so a 240 Hz active window is never
//    throttled to a 60 Hz sibling monitor.
// 4. Wall-clock burst expiry (`burst_until_ms`): never depends on
//    `OnAnimationStep` to clear expired leases, guaranteeing 0% idle CPU.

inline constexpr int64_t kZanVsyncBurstDurationMs = 400;
inline constexpr int64_t kZanVsyncDeadmanTimeoutMs = 50;
inline constexpr int64_t kZanVsyncStallCooldownMs = 500;

struct VsyncPumpPlan {
  uintptr_t leader_compositor_key = 0;
  bool host_pump_active = false;
  int64_t deadman_delay_ms = 0;
  int64_t burst_until_ms = 0;
  bool operator==(const VsyncPumpPlan&) const = default;
};

struct VsyncStepResult {
  bool should_tick = false;
  VsyncPumpPlan plan{};
};

class ZanVsyncPumpPolicy {
 public:
  static constexpr size_t kMaxTrackedWindows = 64;

  void RegisterWindow(uint64_t window_id,
                      uintptr_t compositor_key,
                      bool visible,
                      float refresh_rate_hz = 60.0f) {
    if (window_id == 0) {
      return;
    }
    const float hz = SanitizeRefreshRate(refresh_rate_hz);
    if (Slot* s = FindSlot(window_id)) {
      s->compositor_key = compositor_key;
      s->visible = visible;
      s->refresh_rate_hz = hz;
      if (visible) {
        s->stalled_until_ms = 0;
      }
      return;
    }
    AppendSlot(Slot{window_id, compositor_key, visible, hz, 0, 0});
  }

  void SyncWindowMetadata(uint64_t window_id,
                          uintptr_t compositor_key,
                          bool visible,
                          float refresh_rate_hz = 60.0f) {
    const float hz = SanitizeRefreshRate(refresh_rate_hz);
    if (Slot* s = FindSlot(window_id)) {
      const bool became_visible = !s->visible && visible;
      const bool compositor_changed = s->compositor_key != compositor_key;
      s->compositor_key = compositor_key;
      s->visible = visible;
      s->refresh_rate_hz = hz;
      if (became_visible || compositor_changed) {
        s->stalled_until_ms = 0;
      }
    } else if (window_id != 0) {
      AppendSlot(Slot{window_id, compositor_key, visible, hz, 0, 0});
    }
  }

  VsyncPumpPlan UpdateWindow(uint64_t window_id,
                             uintptr_t compositor_key,
                             bool visible,
                             int64_t now_ms,
                             float refresh_rate_hz = 60.0f) {
    SyncWindowMetadata(window_id, compositor_key, visible, refresh_rate_hz);
    return Reconcile(now_ms);
  }

  VsyncPumpPlan UnregisterWindow(uint64_t window_id, int64_t now_ms) {
    size_t write = 0;
    for (size_t i = 0; i < slot_count_; ++i) {
      if (slots_.at(i).window_id != window_id) {
        if (write != i) {
          slots_.at(write) = slots_.at(i);
        }
        ++write;
      }
    }
    slot_count_ = write;
    return Reconcile(now_ms);
  }

  VsyncPumpPlan OnCompositorShuttingDown(uintptr_t compositor_key,
                                         int64_t now_ms) {
    if (compositor_key == 0) {
      return Reconcile(now_ms);
    }
    for (size_t i = 0; i < slot_count_; ++i) {
      if (slots_.at(i).compositor_key == compositor_key) {
        slots_.at(i).compositor_key = 0;
        slots_.at(i).stalled_until_ms = 0;
      }
    }
    if (active_leader_ == compositor_key) {
      active_leader_ = 0;
      leader_proven_live_ = false;
    }
    return Reconcile(now_ms);
  }

  VsyncPumpPlan KickBurst(uint64_t window_id,
                          int64_t now_ms,
                          int64_t duration_ms = kZanVsyncBurstDurationMs) {
    if (duration_ms <= 0) {
      return Reconcile(now_ms);
    }
    if (Slot* s = FindSlot(window_id)) {
      const int64_t target = now_ms + duration_ms;
      if (target > s->burst_until_ms) {
        s->burst_until_ms = target;
      }
    }
    return Reconcile(now_ms);
  }

  VsyncStepResult OnLeaderAnimationStep(uintptr_t compositor_key,
                                        int64_t now_ms,
                                        int64_t frame_time_us = -1) {
    VsyncStepResult res;
    if (compositor_key == 0 || compositor_key != active_leader_) {
      res.plan = Reconcile(now_ms);
      return res;
    }
    // Proof of liveness: this leader just delivered a real BeginFrame.
    leader_proven_live_ = true;
    last_leader_step_ms_ = now_ms;
    for (size_t i = 0; i < slot_count_; ++i) {
      if (slots_.at(i).compositor_key == compositor_key) {
        slots_.at(i).stalled_until_ms = 0;
      }
    }
    res.plan = Reconcile(now_ms);
    // Deduplicate same-or-older BeginFrame timestamps across mid-frame leader
    // handoffs so out-of-order late frames never double-tick or regress the
    // process-wide high-water mark while still proving the new leader live.
    if (frame_time_us >= 0 && frame_time_us <= last_tick_frame_us_) {
      res.should_tick = false;
    } else {
      if (frame_time_us >= 0) {
        last_tick_frame_us_ = frame_time_us;
      }
      res.should_tick = true;
    }
    return res;
  }

  VsyncPumpPlan OnFrameDemand(bool needs_frame, int64_t now_ms) {
    // One tick services every surface. Leaving a sibling lease behind would
    // immediately reattach it when the current leader stops.
    for (size_t i = 0; i < slot_count_; ++i) {
      Slot& slot = slots_.at(i);
      if (!needs_frame) {
        slot.burst_until_ms = 0;
      } else if (slot.visible && slot.burst_until_ms > now_ms &&
                 slot.burst_until_ms - now_ms <= kZanVsyncBurstDurationMs / 2) {
        // A later kick on a slower display must not mask the leader's expiry.
        slot.burst_until_ms = now_ms + kZanVsyncBurstDurationMs;
      }
    }
    return Reconcile(now_ms);
  }

  VsyncPumpPlan OnDeadmanTimeout(int64_t now_ms) {
    if (active_leader_ != 0) {
      const uintptr_t stalled = active_leader_;
      for (size_t i = 0; i < slot_count_; ++i) {
        if (slots_.at(i).compositor_key == stalled) {
          slots_.at(i).stalled_until_ms = now_ms + kZanVsyncStallCooldownMs;
        }
      }
      active_leader_ = 0;
      leader_proven_live_ = false;
    }
    return Reconcile(now_ms);
  }

  VsyncPumpPlan OnBurstExpiryTimeout(int64_t now_ms) {
    return Reconcile(now_ms);
  }

  VsyncPumpPlan Reconcile(int64_t now_ms) {
    int64_t max_eligible_burst_until = 0;
    uintptr_t best_compositor = 0;
    float best_hz = -1.0f;
    bool current_leader_eligible = false;
    float current_leader_hz = -1.0f;

    for (size_t i = 0; i < slot_count_; ++i) {
      const Slot& s = slots_.at(i);
      if (!s.visible || s.compositor_key == 0) {
        continue;
      }
      if (s.burst_until_ms <= now_ms) {
        continue;
      }
      if (s.stalled_until_ms > now_ms) {
        continue;
      }
      if (s.burst_until_ms > max_eligible_burst_until) {
        max_eligible_burst_until = s.burst_until_ms;
      }
      if (s.compositor_key == active_leader_ && active_leader_ != 0) {
        current_leader_eligible = true;
        if (s.refresh_rate_hz > current_leader_hz) {
          current_leader_hz = s.refresh_rate_hz;
        }
      }
      if (s.refresh_rate_hz > best_hz + 0.5f) {
        best_hz = s.refresh_rate_hz;
        best_compositor = s.compositor_key;
      }
    }

    if (best_compositor == 0) {
      active_leader_ = 0;
      leader_proven_live_ = false;
      return VsyncPumpPlan{0, false, 0, 0};
    }

    // Keep current leader on refresh-rate tie; promote strictly higher refresh
    // rate window (e.g. 240 Hz over 60 Hz). Whenever leader changes, require a
    // real OnAnimationStep from the new leader before claiming host_pump_active.
    uintptr_t next_leader = best_compositor;
    if (current_leader_eligible && current_leader_hz >= best_hz - 0.5f) {
      next_leader = active_leader_;
    }
    if (next_leader != active_leader_) {
      active_leader_ = next_leader;
      leader_proven_live_ = false;
    }

    return VsyncPumpPlan{
        active_leader_,
        /*host_pump_active=*/leader_proven_live_,
        kZanVsyncDeadmanTimeoutMs,
        max_eligible_burst_until,
    };
  }

  uintptr_t active_leader() const { return active_leader_; }
  bool leader_proven_live() const { return leader_proven_live_; }
  int64_t last_leader_step_ms() const { return last_leader_step_ms_; }
  size_t registered_window_count() const { return slot_count_; }

 private:
  struct Slot {
    uint64_t window_id;
    uintptr_t compositor_key;
    bool visible;
    float refresh_rate_hz;
    int64_t burst_until_ms;
    int64_t stalled_until_ms;
  };

  static constexpr float SanitizeRefreshRate(float hz) {
    return (hz >= 15.0f && hz <= 1000.0f) ? hz : 60.0f;
  }

  Slot* FindSlot(uint64_t window_id) {
    for (size_t i = 0; i < slot_count_; ++i) {
      if (slots_.at(i).window_id == window_id) {
        return &slots_.at(i);
      }
    }
    return nullptr;
  }

  void AppendSlot(const Slot& slot) {
    if (slot_count_ < kMaxTrackedWindows) {
      slots_.at(slot_count_++) = slot;
      return;
    }
    // Capacity guard: reclaim the first invisible/detached slot before dropping
    // new entries so degenerate multi-window churn never overflows fixed storage.
    for (size_t i = 0; i < slot_count_; ++i) {
      if (!slots_.at(i).visible || slots_.at(i).compositor_key == 0) {
        slots_.at(i) = slot;
        return;
      }
    }
  }

  std::array<Slot, kMaxTrackedWindows> slots_{};
  size_t slot_count_ = 0;
  uintptr_t active_leader_ = 0;
  bool leader_proven_live_ = false;
  int64_t last_leader_step_ms_ = -1;
  int64_t last_tick_frame_us_ = -1;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_VSYNC_PUMP_POLICY_H_
