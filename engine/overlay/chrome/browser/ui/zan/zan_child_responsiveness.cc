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
       std::shared_ptr<std::atomic_bool> visible, uint32_t kind)
      : process_(std::move(process)), visible_(std::move(visible)),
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
              visible_, widget ? 3u : 2u) {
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

  void Visit() { peer_.AsyncCall(&Peer::Tick); }
  void CheckPending() {
    if (!retired())
      peer_.AsyncCall(&Peer::CheckPending);
  }
  void Stop() {
    visible_->store(false);
    widget_.Reset();
    process_.Reset();
    peer_.Reset();
  }
  bool retired() const { return !visible_->load(); }

 private:
  std::shared_ptr<std::atomic_bool> visible_ = std::make_shared<std::atomic_bool>(true);
  base::SequenceBound<Peer> peer_;
  base::ScopedObservation<content::RenderWidgetHost, content::RenderWidgetHostObserver> widget_{this};
  base::ScopedObservation<content::RenderProcessHost, content::RenderProcessHostObserver> process_{this};
};

// Sample the action window every second, including during backoff. Keep the
// first two visits close together for the untimed handshake and first probe.
class ProbeCadence {
 public:
  bool Due(zan_diag_action_fn action) {
    if (!action || action() || --remaining_ == 0) {
      remaining_ = initial_ ? 1 : 5;
      initial_ = false;
      return true;
    }
    return false;
  }

 private:
  int remaining_ = 1;
  bool initial_ = true;
};

class Monitor : public content::BrowserChildProcessObserver {
 public:
  void Active(bool active) {
    if (timer_.IsRunning() == active) return;
    if (active) {
      cadence_ = {};
      Add(this);
      timer_.Start(FROM_HERE, base::Seconds(1), this, &Monitor::Tick);
    } else {
      timer_.Stop();
      Remove(this);
      for (auto& [id, target] : targets_) target->Stop();
      targets_.clear();
    }
  }
  void BrowserChildProcessHostDisconnected(const content::ChildProcessData& data) override {
    auto it = targets_.find(data.GetChildProcessId());
    if (it != targets_.end()) it->second->Stop();
  }

 private:
  void Tick() {
    if (!cadence_.Due(ZanInvarLoader::Get()->diagnostic_action())) {
      // A debugger or suspend during an outstanding request must still
      // invalidate it even if it has gone away by the time the reply arrives.
      for (auto& [id, target] : targets_)
        target->CheckPending();
      return;
    }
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
  }
  const scoped_refptr<base::SequencedTaskRunner> runner_ =
      base::ThreadPool::CreateSequencedTaskRunner({base::TaskPriority::USER_VISIBLE});
  std::map<Id, std::unique_ptr<Target>> targets_;
  ProbeCadence cadence_;
  base::RepeatingTimer timer_;
};
}  // namespace

void SetChildMonitoringActive(bool active) {
  static base::NoDestructor<Monitor> monitor;
  monitor->Active(active);
}
}  // namespace zan
