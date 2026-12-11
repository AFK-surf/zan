#include "chrome/browser/ui/zan/zan_ui_watchdog.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

#include "base/debug/debugger.h"
#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/profiler/core_unwinders.h"
#include "base/profiler/profile_builder.h"
#include "base/profiler/sampling_profiler_thread_token.h"
#include "base/profiler/stack_sampling_profiler.h"
#include "base/rand_util.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/timer/elapsed_timer.h"
#include "base/trace_event/trace_event.h"
#include "chrome/browser/ui/zan/zan_diag_abi.h"

namespace zan {
namespace {
constexpr auto kInterval = base::Milliseconds(32);
constexpr auto kThreshold = base::Milliseconds(250);

// The profile builder runs on Chromium's sampling sequence. Only the native
// build ID and module-relative PC cross the diagnostic ABI.
struct Sample {
  base::TimeTicks when;
  std::vector<ZanDiagFrame> frames;
};
class Builder : public base::ProfileBuilder {
 public:
  Builder(base::OnceCallback<void(Sample)> done, HeartbeatTestHook hook)
      : done_(std::move(done)), hook_(hook) {}
  base::ModuleCache* GetModuleCache() override { return &modules_; }
  void OnSampleCompleted(std::vector<base::Frame> frames,
                         base::TimeTicks when) override {
    sample_.when = when;
    for (const auto& frame : frames) {
      const auto* mod = frame.module.get();
      if (!mod || !mod->IsNative())
        continue;
      const uintptr_t base_address = mod->GetBaseAddress();
      if (!base_address || frame.instruction_pointer < base_address)
        continue;
      const auto offset = frame.instruction_pointer - base_address;
      if (offset >= mod->GetSize())
        continue;
      const auto id = mod->GetId();
      ZanDiagFrame out{};
      if (id.size() < 32 || id.size() >= std::size(out.build_id) ||
          !std::ranges::all_of(id, [](char c) { return base::IsHexDigit(c); }))
        continue;
      std::ranges::copy(id, std::begin(out.build_id));
      out.rva = offset;
      sample_.frames.push_back(out);
      if (sample_.frames.size() == 32)
        break;
    }
  }
  void OnProfileCompleted(base::TimeDelta, base::TimeDelta) override {
    if (hook_)
      hook_(HeartbeatPoint::kProfileComplete);
    std::move(done_).Run(std::move(sample_));
  }

 private:
  base::ModuleCache modules_;
  Sample sample_;
  base::OnceCallback<void(Sample)> done_;
  const HeartbeatTestHook hook_;
};

// One outstanding UI task. The UI records its own execution time, so delays
// scheduling the watchdog cannot inflate the measured stall.
class Probe : public base::RefCountedThreadSafe<Probe> {
 public:
  Probe(scoped_refptr<base::SingleThreadTaskRunner> worker,
        zan_diag_event_fn sink,
        zan_diag_action_fn action,
        HeartbeatTestHook hook)
      : worker_(std::move(worker)),
        ui_(base::SingleThreadTaskRunner::GetCurrentDefault()),
        token_(base::GetSamplingProfilerCurrentThreadToken()),
        sink_(sink),
        action_(action),
        hook_(hook) {}
  void Start() {
    worker_->PostTask(FROM_HERE, base::BindOnce(&Probe::FirstPing, this));
  }
  void Cancel() {
    cancelled_.store(true);
    // Serialize with Begin/Start, then use Chromium's own synchronous sampler
    // destructor. Sampling and its completion callback never wait for the UI or
    // take gate_. No thread join or nested UI event loop is needed.
    base::AutoLock guard(gate_);
    profiler_.reset();  // Joins Chromium's sampling thread for this profile.
    if (event_.sequence)
      Emit(3, base::Microseconds(event_.duration_us));
    event_ = {};
  }

 private:
  friend class base::RefCountedThreadSafe<Probe>;
  ~Probe() = default;
  void FirstPing() {
    base::AutoLock guard(gate_);
    PostPing();
  }
  void PostPing() {
    if (cancelled_.load())
      return;
    ack_us_.store(0);
    if (hook_)
      hook_(HeartbeatPoint::kPosting);
    timer_.emplace();
    if (!ui_->PostTask(FROM_HERE, base::BindOnce(&Probe::Ack, this, *timer_)))
      return;
    if (hook_)
      hook_(HeartbeatPoint::kQueued);
    NextTick();
  }
  void NextTick() {
    worker_->PostDelayedTask(FROM_HERE, base::BindOnce(&Probe::Tick, this),
                             kInterval);
  }
  void Ack(base::ElapsedNoSleepTimer timer) {
    if (cancelled_.load())
      return;
    TRACE_EVENT_INSTANT(TRACE_DISABLED_BY_DEFAULT("cpu_profiler"),
                        "ZanHeartbeat.UI");
    const auto when = base::TimeTicks::Now();
    auto elapsed = timer.Elapsed();
    if (hook_)
      hook_(HeartbeatPoint::kAck);
    ack_time_ = when;
    ack_us_.store(
        elapsed ? std::max<int64_t>(1, elapsed->InMicroseconds()) : -1,
        std::memory_order_release);
  }
  void Emit(uint32_t phase, base::TimeDelta duration) {
    event_.phase = phase;
    event_.duration_us = duration.InMicroseconds();
    sink_(&event_);
  }
  void Sampled(uint64_t seq, Sample sample) {
    base::AutoLock guard(gate_);
    if (cancelled_.load())
      return;
    if (event_.sequence != seq || !timer_->Elapsed())
      return;
    if (ack_us_.load(std::memory_order_acquire) && sample.when >= ack_time_)
      return;
    event_.frame_count = sample.frames.size();
    std::ranges::copy(sample.frames, std::begin(event_.frames));
    if (event_.frame_count)
      Emit(1, base::Microseconds(event_.duration_us));
  }
  void Begin(base::TimeDelta duration, bool outstanding) {
    event_ = {};
    event_.utc_ms = (base::Time::Now() - timer_->Elapsed().value_or(duration))
                        .InMillisecondsSinceUnixEpoch();
    event_.sequence = base::RandUint64() | 1;
    event_.kind = 1;
    event_.action = action_ ? action_() : 0;
    if (!outstanding)
      return;
    Emit(1, duration);
    if (cancelled_.load() ||
        !base::StackSamplingProfiler::IsSupportedForCurrentPlatform())
      return;
    base::StackSamplingProfiler::SamplingParams params;
    params.samples_per_profile = 1;
    auto done = base::BindPostTask(
        worker_, base::BindOnce(&Probe::Sampled, this, event_.sequence));
    profiler_ = std::make_unique<base::StackSamplingProfiler>(
        token_.Clone(), params,
        std::make_unique<Builder>(std::move(done), hook_),
        base::CreateCoreUnwindersFactory(),
        hook_ ? base::BindRepeating(hook_, HeartbeatPoint::kSampling)
              : base::RepeatingClosure());
    profiler_->Start();
  }
  void Tick() {
    base::AutoLock guard(gate_);
    if (cancelled_.load())
      return;
    TRACE_EVENT_INSTANT(TRACE_DISABLED_BY_DEFAULT("cpu_profiler"),
                        "ZanHeartbeat.Watchdog");
    const int64_t ack = ack_us_.load(std::memory_order_acquire);
    auto elapsed = timer_->Elapsed();
    const bool over_budget = elapsed && *elapsed >= kThreshold;
    if (cancelled_.load() || !elapsed || ack < 0 ||
        (over_budget && base::debug::BeingDebugged())) {
      if (event_.sequence)
        Emit(3, base::Microseconds(event_.duration_us));
      profiler_.reset();
      event_ = {};
      if (cancelled_.load())
        return;
      // Do not reuse the ack slot until the outstanding UI callback has run.
      if (!ack) {
        NextTick();
        return;
      }
      PostPing();
      return;
    }
    const auto duration = ack ? base::Microseconds(ack) : *elapsed;
    if (duration >= kThreshold && !event_.sequence)
      Begin(duration, !ack);
    if (!ack) {
      NextTick();
      return;
    }
    // Destruction joins the single sample, without blocking the UI sequence.
    // Finish on the next worker task so its posted Sampled() runs first.
    profiler_.reset();
    worker_->PostTask(FROM_HERE,
                      base::BindOnce(&Probe::Finish, this, duration));
  }
  void Finish(base::TimeDelta duration) {
    base::AutoLock guard(gate_);
    if (cancelled_.load())
      return;
    if (event_.sequence) {
      Emit(cancelled_.load() || duration < kThreshold ? 3 : 2, duration);
      event_ = {};
    }
    if (hook_)
      hook_(HeartbeatPoint::kFinish);
    PostPing();
  }

  const scoped_refptr<base::SingleThreadTaskRunner> worker_, ui_;
  const base::SamplingProfilerThreadToken token_;
  const zan_diag_event_fn sink_;
  const zan_diag_action_fn action_;
  const HeartbeatTestHook hook_;
  base::Lock gate_;
  std::atomic<bool> cancelled_{false};
  std::atomic<int64_t> ack_us_{0};
  base::TimeTicks ack_time_;  // Published by ack_us_, read only after acquire.
  std::optional<base::ElapsedNoSleepTimer> timer_;
  ZanDiagEvent event_{};
  std::unique_ptr<base::StackSamplingProfiler> profiler_;
};

}  // namespace

base::OnceClosure StartUiHeartbeat(zan_diag_event_fn sink,
                                   zan_diag_action_fn action,
                                   HeartbeatTestHook hook) {
  auto worker = base::ThreadPool::CreateSingleThreadTaskRunner(
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::SingleThreadTaskRunnerThreadMode::DEDICATED);
  auto probe =
      base::MakeRefCounted<Probe>(std::move(worker), sink, action, hook);
  probe->Start();
  return base::BindOnce(&Probe::Cancel, std::move(probe));
}
}  // namespace zan
