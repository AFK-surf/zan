#include "chrome/browser/ui/zan/zan_heartbeat.h"

#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "base/timer/elapsed_timer.h"
#include "base/memory/weak_ptr.h"
#include "base/process/process.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include <sys/sysctl.h>
#elif BUILDFLAG(IS_WIN)
#include <windows.h>
#endif
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/scoped_observation.h"
#include "base/task/thread_pool.h"
#include "base/threading/sequence_bound.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "content/common/synthetic_trial_configuration.mojom.h"
#include "content/public/browser/browser_child_process_host_iterator.h"
#include "content/public/browser/browser_child_process_observer.h"
#include "content/public/browser/child_process_data.h"
#include "content/public/browser/child_process_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_process_host_observer.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_iterator.h"
#include "content/public/browser/render_widget_host_observer.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/common/process_type.h"
#include "content/public/common/resource_usage_reporter.mojom.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "mojo/public/cpp/bindings/remote.h"

namespace zan {
namespace {
using Id = content::ChildProcessId;
using Renderer = content::mojom::ResourceUsageReporter;
using Gpu = content::mojom::SyntheticTrialConfiguration;
// Check at dispatch, at each outstanding tick and on receipt. Unknown state
// invalidates the observation. These queries stay on the Mojo sequence.
bool NoDebugger(base::ProcessHandle process) {
#if BUILDFLAG(IS_MAC)
  int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, process};
  struct kinfo_proc info{};
  size_t size = sizeof(info);
  return sysctl(mib, 4, &info, &size, nullptr, 0) == 0 &&
         size == sizeof(info) && !(info.kp_proc.p_flag & P_TRACED);
#elif BUILDFLAG(IS_WIN)
  BOOL attached = TRUE;
  return CheckRemoteDebuggerPresent(process, &attached) && !attached;
#else
  return false;
#endif
}

class Peer {
 public:
  template <class Interface>
  Peer(mojo::PendingRemote<Interface> pipe, base::Process process,
       std::shared_ptr<std::atomic_bool> visible,
       std::shared_ptr<std::atomic_bool> pending, uint32_t kind)
      : process_(std::move(process)), visible_(std::move(visible)),
        pending_(std::move(pending)),
        query_(base::BindRepeating(&mojo::Remote<Interface>::QueryVersion,
            std::make_unique<mojo::Remote<Interface>>(std::move(pipe)))) {
    event_.kind = kind;
  }
  ~Peer() { Interrupt(); }

  void CheckPending() {
    if (clock_ && (!visible_->load() || !Observable()))
      Interrupt();
  }

  void Tick() {
    if (!visible_->load()) return;
    if (!Observable()) { Interrupt(); return; }
    if (busy_) return;
    busy_ = true;
    // A successful version reply proves this pipe has reached the initialized
    // service. Its first request is an untimed readiness handshake.
    query_.Run(mojo::WrapCallbackWithDropHandler(
        base::BindOnce(&Peer::Reply, weak_.GetWeakPtr()),
        base::BindOnce(&Peer::Disconnected, weak_.GetWeakPtr())));
    if (ready_) {
      clock_.emplace();
      pending_->store(true, std::memory_order_relaxed);
      start_ = base::TimeTicks::Now();
      event_.utc_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
      auto action = ZanInvarLoader::Get()->diagnostic_action();
      event_.action = action ? action() : 0;
      if (!visible_->load()) Interrupt();  // Includes a synchronous pipe drop.
    }
  }

 private:
  bool Observable() const {
    return process_.IsValid() && NoDebugger(base::GetCurrentProcessHandle()) &&
           NoDebugger(process_.Handle()) && (!clock_ || clock_->Elapsed());
  }
  void Reply(uint32_t) {
    const auto received = base::TimeTicks::Now();
    busy_ = false;
    ready_ = true;
    if (!clock_) return;
    if (!Observable() || !visible_->load()) { Interrupt(); return; }
    clock_.reset();
    pending_->store(false, std::memory_order_relaxed);
    const auto duration = received - start_;
    if (duration >= base::Seconds(3)) Record(2, duration.InMicroseconds());
  }
  void Disconnected() {
    visible_->store(false);  // The monitor replaces this target on its next tick.
    Interrupt();
  }
  void Interrupt() {
    if (!clock_) return;
    clock_.reset();
    pending_->store(false, std::memory_order_relaxed);
    Record(4, 0);
  }
  void Record(uint32_t phase, int64_t duration) {
    event_.phase = phase;
    event_.duration_us = duration;
    event_.sequence = base::RandUint64() | 1;
    ZanInvarLoader::Get()->child_event()(&event_);
  }
  base::Process process_;
  std::shared_ptr<std::atomic_bool> visible_;
  std::shared_ptr<std::atomic_bool> pending_;
  base::RepeatingCallback<void(base::OnceCallback<void(uint32_t)>)> query_;
  ZanDiagEvent event_{};
  base::TimeTicks start_;
  std::optional<base::ElapsedNoSleepTimer> clock_;
  bool ready_ = false, busy_ = false;
  base::WeakPtrFactory<Peer> weak_{this};
};

// The statistics API routes replies through UI. This existing interface is
// exposed on GPU main after service connection. Use only Mojo QueryVersion.
mojo::PendingRemote<Gpu> BindGpuMain(content::ChildProcessHost* host) {
  mojo::PendingRemote<Gpu> pipe;
  host->BindReceiver(pipe.InitWithNewPipeAndPassReceiver());
  return pipe;
}

class Target : public content::RenderWidgetHostObserver, public content::RenderProcessHostObserver {
 public:
  template <class Interface>
  Target(scoped_refptr<base::SequencedTaskRunner> runner,
         mojo::PendingRemote<Interface> pipe, const base::Process& process,
         content::RenderWidgetHost* widget)
      : peer_(std::move(runner), std::move(pipe), process.Duplicate(),
              visible_, pending_, widget ? 3u : 2u) {
    if (widget) {
      widget_.Observe(widget);
      process_.Observe(widget->GetProcess());
    }
  }
  void RenderWidgetHostVisibilityChanged(content::RenderWidgetHost*, bool visible) override {
    if (!visible) Stop();
  }
  void RenderWidgetHostDestroyed(content::RenderWidgetHost*) override { Stop(); }

  void RenderProcessExited(content::RenderProcessHost*,
                           const content::ChildProcessTerminationInfo&) override { Stop(); }
  void RenderProcessHostDestroyed(content::RenderProcessHost*) override { Stop(); }

  void Visit() {
    if (visited_once_)
      pending_->store(true, std::memory_order_relaxed);
    visited_once_ = true;
    peer_.AsyncCall(&Peer::Tick);
  }
  void CheckPending() {
    if (has_pending())
      peer_.AsyncCall(&Peer::CheckPending);
  }
  void Stop() {
    visible_->store(false);
    pending_->store(false, std::memory_order_relaxed);
    widget_.Reset();
    process_.Reset();
    peer_.Reset();
  }
  bool retired() const { return !visible_->load(); }
  bool has_pending() const {
    return !retired() && pending_->load(std::memory_order_relaxed);
  }

 private:
  std::shared_ptr<std::atomic_bool> visible_ = std::make_shared<std::atomic_bool>(true);
  std::shared_ptr<std::atomic_bool> pending_ = std::make_shared<std::atomic_bool>(false);
  bool visited_once_ = false;
  base::SequenceBound<Peer> peer_;
  base::ScopedObservation<content::RenderWidgetHost, content::RenderWidgetHostObserver> widget_{this};
  base::ScopedObservation<content::RenderProcessHost, content::RenderProcessHostObserver> process_{this};
};

// Keep the first two visits 1 s apart for the untimed handshake and first probe;
// when idle with no probe in flight, sleep the remaining backoff interval directly
// instead of waking every second to poll.
class ProbeCadence {
 public:
  static constexpr int kIdleBackoffSeconds = 10;

  bool Due(zan_diag_action_fn action, int elapsed_seconds = 1) {
    remaining_ -= elapsed_seconds;
    if (!action || action() || remaining_ <= 0) {
      remaining_ = initial_ ? 1 : kIdleBackoffSeconds;
      initial_ = false;
      return true;
    }
    return false;
  }

  int NextDelaySeconds(zan_diag_action_fn action, bool any_pending) const {
    if (initial_ || any_pending || !action || action())
      return 1;
    return remaining_ > 0 ? remaining_ : 1;
  }

  void WakeNow() { remaining_ = 0; }

 private:
  int remaining_ = 1;
  bool initial_ = true;
};

class Monitor : public content::BrowserChildProcessObserver {
 public:
  void Active(bool active) {
    if (active_ == active) return;
    active_ = active;
    if (active) {
      cadence_ = {};
      last_probe_ = {};
      Add(this);
      Schedule(1);
    } else {
      timer_.Stop();
      sleeping_backoff_ = false;
      Remove(this);
      for (auto& [id, target] : targets_) target->Stop();
      targets_.clear();
    }
  }
  void Wake() {
    if (!active_ || !sleeping_backoff_) return;
    sleeping_backoff_ = false;
    cadence_.WakeNow();
    const auto elapsed =
        last_probe_.is_null() ? base::Seconds(1) : base::TimeTicks::Now() - last_probe_;
    const auto delay =
        elapsed >= base::Seconds(1) ? base::TimeDelta() : base::Seconds(1) - elapsed;
    scheduled_step_ = 1;
    timer_.Start(FROM_HERE, delay, this, &Monitor::Tick);
  }
  void BrowserChildProcessHostDisconnected(const content::ChildProcessData& data) override {
    auto it = targets_.find(data.GetChildProcessId());
    if (it != targets_.end()) it->second->Stop();
  }

 private:
  void Schedule(int seconds) {
    scheduled_step_ = seconds;
    sleeping_backoff_ = seconds > 1;
    timer_.Start(FROM_HERE, base::Seconds(seconds), this, &Monitor::Tick);
  }
  void Tick() {
    sleeping_backoff_ = false;
    auto action = ZanInvarLoader::Get()->diagnostic_action();
    if (!cadence_.Due(action, scheduled_step_)) {
      // A debugger or suspend during an outstanding request must still
      // invalidate it even if it has gone away by the time the reply arrives.
      for (auto& [id, target] : targets_)
        target->CheckPending();
      ScheduleNext(action);
      return;
    }
    last_probe_ = base::TimeTicks::Now();
    std::set<Id> present;
    for (content::BrowserChildProcessHostIterator it(content::PROCESS_TYPE_GPU);
         !it.Done(); ++it) {
      if (!it.GetProcess().IsValid()) continue;
      Id id = it.GetData().GetChildProcessId();
      present.insert(id);
      auto& target = targets_[id];
      if (!target || target->retired())
        target = std::make_unique<Target>(runner_, BindGpuMain(it.GetHost()), it.GetProcess(), nullptr);
      target->Visit();
    }
    auto widgets = content::RenderWidgetHost::GetRenderWidgetHosts();
    while (auto* widget = widgets->GetNextHost()) {
      auto* host = widget->GetProcess();
      if (!host->IsReady() || host->VisibleClientCount() == 0 || !widget->GetView() || !widget->GetView()->IsShowing() ||
          !present.insert(host->GetID()).second) continue;
      auto& target = targets_[host->GetID()];
      if (!target || target->retired()) {
        mojo::PendingRemote<Renderer> pipe;
        host->BindReceiver(pipe.InitWithNewPipeAndPassReceiver());
        target = std::make_unique<Target>(
            runner_, std::move(pipe), host->GetProcess(), widget);
      }
      target->Visit();
    }
    for (auto it = targets_.begin(); it != targets_.end();) {
      if (present.contains(it->first)) { ++it; continue; }
      it->second->Stop();  // removal from enumeration does not prove exit
      it = targets_.erase(it);
    }
    ScheduleNext(action);
  }
  void ScheduleNext(zan_diag_action_fn action) {
    if (!active_) return;
    bool any_pending = false;
    for (const auto& [id, target] : targets_) {
      if (target->has_pending()) {
        any_pending = true;
        break;
      }
    }
    Schedule(cadence_.NextDelaySeconds(action, any_pending));
  }
  const scoped_refptr<base::SequencedTaskRunner> runner_ =
      base::ThreadPool::CreateSequencedTaskRunner({base::TaskPriority::USER_VISIBLE});
  std::map<Id, std::unique_ptr<Target>> targets_;
  ProbeCadence cadence_;
  base::OneShotTimer timer_;
  base::TimeTicks last_probe_;
  int scheduled_step_ = 1;
  bool active_ = false;
  bool sleeping_backoff_ = false;
};

Monitor& GetChildMonitor() {
  static base::NoDestructor<Monitor> monitor;
  return *monitor;
}
}  // namespace

void SetChildMonitoringActive(bool active) {
  GetChildMonitor().Active(active);
}

void WakeChildMonitoring() {
  GetChildMonitor().Wake();
}
}  // namespace zan
