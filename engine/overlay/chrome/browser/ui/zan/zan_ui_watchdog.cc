#include "chrome/browser/ui/zan/zan_ui_watchdog.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <utility>

#include "base/debug/debugger.h"
#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/rand_util.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/timer/elapsed_timer.h"
#include "base/trace_event/trace_event.h"

namespace zan {
namespace {
constexpr auto kPeriod = base::Milliseconds(32);
constexpr auto kIdlePeriod = base::Milliseconds(2000);
constexpr auto kThreshold = base::Milliseconds(250);

// The worker owns the interval and the event. UI acknowledges tasks,
// requests a wake or cancels without waiting for the worker.
class Probe : public base::RefCountedThreadSafe<Probe> {
 public:
  Probe(zan_diag_heartbeat_fn sink,
        zan_diag_action_fn action,
        HeartbeatTestHook hook, bool (*debugger)())
      : ui_(base::SingleThreadTaskRunner::GetCurrentDefault()),
        worker_(base::ThreadPool::CreateSingleThreadTaskRunner(
            {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
            base::SingleThreadTaskRunnerThreadMode::DEDICATED)),
        sink_(sink),
        action_(action),
        hook_(hook), debugger_(debugger ? debugger : &base::debug::BeingDebugged) {}

  void Start() {
    worker_->PostTask(FROM_HERE, base::BindOnce(&Probe::Ping, this));
  }
  void RequestWake() {
    worker_->PostTask(FROM_HERE, base::BindOnce(&Probe::Wake, this));
  }
  void Cancel() { cancelled_.store(true); }

 private:
  friend class base::RefCountedThreadSafe<Probe>;
  ~Probe() = default;
  void Checkpoint(HeartbeatPoint point) {
    if (hook_)
      hook_(point, ticket_);
  }
  void Later(bool retry = false) {
    idle_ = action_ && !action_();
    worker_->PostDelayedTask(FROM_HERE,
                             base::BindOnce(&Probe::Tick, this, ++generation_),
                             (idle_ && !retry) ? kIdlePeriod : kPeriod);
  }
  void Wake() {
    // Finish the acknowledged interval before replacing its delayed tick.
    if (idle_ && !cancelled_.load() && !ack_.load().is_null())
      Tick(generation_);
  }
  void Ping() {
    if (cancelled_.load()) {
      Checkpoint(HeartbeatPoint::kRetired);
      return;
    }
    ++ticket_;
    ack_.store(base::TimeTicks());
    Checkpoint(HeartbeatPoint::kPosting);
    timer_.emplace();
    if (!ui_->PostTask(FROM_HERE, base::BindOnce(&Probe::Ack, this))) {
      Checkpoint(HeartbeatPoint::kRetired);
      return;
    }
    // PostTask can itself be descheduled. Only time after it returns is
    // certainly time during which this particular UI task was outstanding.
    post_ = base::TimeTicks::Now();
    previous_gap_us_ = previous_ack_.is_null() ? -1 : (post_ - previous_ack_).InMicroseconds();
    Checkpoint(HeartbeatPoint::kQueued);
    Later();
  }
  void Ack() {
    if (cancelled_.load())
      return;
    TRACE_EVENT_INSTANT(TRACE_DISABLED_BY_DEFAULT("cpu_profiler"),
                        "ZanHeartbeat.UI");
    auto ack = base::TimeTicks::Now();
    ack_utc_ms_.store(base::Time::Now().InMillisecondsSinceUnixEpoch(), std::memory_order_relaxed);
    Checkpoint(HeartbeatPoint::kAck);
    ack_.store(ack);
  }
  void Tick(uint64_t generation) {
    if (generation != generation_)
      return;
    TRACE_EVENT_INSTANT(TRACE_DISABLED_BY_DEFAULT("cpu_profiler"),
                        "ZanHeartbeat.Watchdog");
    if (cancelled_.load()) {
      Checkpoint(HeartbeatPoint::kRetired);
      return;
    }
    const auto ack = ack_.load();
    const auto end = ack.is_null() ? base::TimeTicks::Now() : ack;
    const auto duration = std::max(base::TimeDelta(), end - post_);
    auto elapsed = timer_->Elapsed();
    if (discarded_ || !elapsed || (duration >= kThreshold && debugger_())) {
      event_ = {};
      discarded_ = true;
      previous_ack_ = {};
      previous_ack_utc_ms_ = 0;
      if (!ack.is_null()) {
        discarded_ = false;
        Ping();
      } else {
        Later(/*retry=*/true);
      }
      return;
    }
    if (duration >= kThreshold && !event_.sequence) {
      event_.utc_ms =
          (base::Time::Now() - (base::TimeTicks::Now() - post_)).InMillisecondsSinceUnixEpoch();
      event_.sequence = ticket_;
      event_.kind = 1;
      event_.action = action_ ? action_() : 0;
      Checkpoint(HeartbeatPoint::kThresholdReached);
    }
    if (ack.is_null()) {
      Later(/*retry=*/true);
      return;
    }
    if (event_.sequence && duration >= kThreshold && !cancelled_.load()) {
      event_.phase = 2;
      event_.duration_us = duration.InMicroseconds();
      sink_(&event_, previous_gap_us_, previous_ack_utc_ms_);
    }
    event_ = {};
    previous_ack_ = ack;
    previous_ack_utc_ms_ = ack_utc_ms_.load(std::memory_order_relaxed);
    Checkpoint(HeartbeatPoint::kFinish);
    Ping();
  }

  const scoped_refptr<base::SingleThreadTaskRunner> ui_, worker_;
  const zan_diag_heartbeat_fn sink_;
  const zan_diag_action_fn action_;
  const HeartbeatTestHook hook_;
  bool (*const debugger_)();
  uint64_t ticket_ = base::RandUint64() >> 1;
  std::atomic<bool> cancelled_{false};
  std::atomic<base::TimeTicks> ack_{};
  std::optional<base::ElapsedNoSleepTimer> timer_;
  uint64_t generation_ = 0;
  bool idle_ = false;
  bool discarded_ = false;
  base::TimeTicks post_, previous_ack_;
  std::atomic<int64_t> ack_utc_ms_{0};
  int64_t previous_ack_utc_ms_ = 0;
  int64_t previous_gap_us_ = -1;
  ZanDiagEvent event_{};
};
}  // namespace

base::OnceClosure StartUiHeartbeat(zan_diag_heartbeat_fn sink,
                                   zan_diag_action_fn action,
                                   HeartbeatTestHook hook,
                                   bool (*debugger_for_testing)(),
                                   base::RepeatingClosure* wake) {
  auto probe = base::MakeRefCounted<Probe>(sink, action, hook, debugger_for_testing);
  if (wake)
    *wake = base::BindRepeating(&Probe::RequestWake, probe);
  probe->Start();
  return base::BindOnce(&Probe::Cancel, std::move(probe));
}
}  // namespace zan
