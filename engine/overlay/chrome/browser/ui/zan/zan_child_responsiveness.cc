#include "chrome/browser/ui/zan/zan_child_responsiveness.h"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>

#include "base/functional/bind.h"
#include "base/timer/elapsed_timer.h"
#include "base/no_destructor.h"
#include "base/rand_util.h"
#include "base/scoped_observation.h"
#include "base/task/thread_pool.h"
#include "base/threading/sequence_bound.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_child_interval.h"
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
using Change = ChildInterval::Change;
int64_t Now() { return base::TimeTicks::Now().since_origin().InMicroseconds(); }

// Construction, QueryVersion, reply dispatch and destruction all run on the
// same non-UI sequence. A late UI timer reads the original reception time.
class Peer {
 public:
  explicit Peer(mojo::PendingRemote<Renderer> pipe) : renderer_(std::move(pipe)) {}
  explicit Peer(mojo::PendingRemote<Gpu> pipe) : gpu_(std::move(pipe)) {}
  void Query(std::shared_ptr<ChildInterval> interval) {
    auto reply = mojo::WrapCallbackWithDropHandler(
        base::BindOnce([](std::shared_ptr<ChildInterval> i, uint32_t) {
          i->Received(Now());
        }, interval),
        base::BindOnce([](std::shared_ptr<ChildInterval> i) {
          i->Disconnected();
        }, interval));
    if (renderer_) renderer_.QueryVersion(std::move(reply));
    else gpu_.QueryVersion(std::move(reply));
    interval->Sent(Now(), base::Time::Now().InMillisecondsSinceUnixEpoch());
  }
  void Record(zan_diag_event_fn sink, ZanDiagEvent event) { sink(&event); }
 private:
  mojo::Remote<Renderer> renderer_;
  mojo::Remote<Gpu> gpu_;
};

// The GPU memory statistics API always hops through browser UI before reply.
// This existing receiver binds on GPU main and accepts independent pipes.
// Use only Mojo's QueryVersion control message. Never call trial methods.
base::SequenceBound<Peer> BindGpuMain(
    scoped_refptr<base::SequencedTaskRunner> runner, content::ChildProcessHost* host) {
  mojo::PendingRemote<Gpu> pipe;
  host->BindReceiver(pipe.InitWithNewPipeAndPassReceiver());
  return base::SequenceBound<Peer>(std::move(runner), std::move(pipe));
}

class Target : public content::RenderWidgetHostObserver, public content::RenderProcessHostObserver {
 public:
  Target(base::SequenceBound<Peer> peer, content::RenderWidgetHost* widget)
      : peer_(std::move(peer)), kind_(widget ? 3 : 2) {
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
                           const content::ChildProcessTerminationInfo&) override { Stop(true); }
  void RenderProcessHostDestroyed(content::RenderProcessHost*) override { Stop(); }

  void Visit(uint64_t sequence) {
    if (retired_) return;
    if (interval_) {
      if (!sleep_check_->Elapsed()) { Stop(); return; }
      Emit(interval_->Observe(Now()));
      if (interval_->disconnected()) { Stop(); return; }
      if (!interval_->finished()) return;
      interval_.reset();
    }
    sleep_check_.emplace();
    sequence_ = sequence;
    auto action = ZanInvarLoader::Get()->diagnostic_action();
    action_ = action ? action() : 0;
    interval_ = std::make_shared<ChildInterval>();
    peer_.AsyncCall(&Peer::Query).WithArgs(interval_);
  }
  void Stop(bool observed_exit = false) {
    if (interval_) Emit(interval_->EndObservation(Now(), observed_exit));
    retired_ = true;
    widget_.Reset();
    process_.Reset();
    peer_.Reset();  // posts destruction to the Mojo sequence
  }
  bool retired() const { return retired_; }

 private:
  void Emit(Change change) {
    if (change == Change::kNone) return;
    ZanDiagEvent e{};
    e.kind = kind_;
    e.phase = change == Change::kResponded ? 2 : change == Change::kExited ? 5 : 4;
    e.action = action_;
    e.utc_ms = interval_->utc_ms();
    e.sequence = sequence_;
    e.duration_us = interval_->duration_us();
    peer_.AsyncCall(&Peer::Record).WithArgs(ZanInvarLoader::Get()->child_event(), e);
  }
  base::SequenceBound<Peer> peer_;
  const uint32_t kind_;
  base::ScopedObservation<content::RenderWidgetHost, content::RenderWidgetHostObserver> widget_{this};
  base::ScopedObservation<content::RenderProcessHost, content::RenderProcessHostObserver> process_{this};
  std::optional<base::ElapsedNoSleepTimer> sleep_check_;
  std::shared_ptr<ChildInterval> interval_;
  uint64_t sequence_ = 0;
  uint32_t action_ = 0;
  bool retired_ = false;
};

class Monitor : public content::BrowserChildProcessObserver {
 public:
  void Active(bool active) {
    if (timer_.IsRunning() == active) return;
    if (active) {
      Add(this);
      timer_.Start(FROM_HERE, base::Seconds(1), this, &Monitor::Tick);
    } else {
      timer_.Stop();
      Remove(this);
      for (auto& [id, target] : targets_) target->Stop();
      targets_.clear();
    }
  }
  void BrowserChildProcessCrashed(const content::ChildProcessData& data,
      const content::ChildProcessTerminationInfo&) override { Exited(data); }
  void BrowserChildProcessKilled(const content::ChildProcessData& data,
      const content::ChildProcessTerminationInfo&) override { Exited(data); }
  void BrowserChildProcessExitedNormally(const content::ChildProcessData& data,
      const content::ChildProcessTerminationInfo&) override { Exited(data); }

 private:
  void Exited(const content::ChildProcessData& data) {
    auto it = targets_.find(data.GetChildProcessId());
    if (it != targets_.end()) it->second->Stop(true);
  }
  void Tick() {
    std::set<Id> present;
    for (content::BrowserChildProcessHostIterator it(content::PROCESS_TYPE_GPU);
         !it.Done(); ++it) {
      if (!it.GetProcess().IsValid()) continue;
      Id id = it.GetData().GetChildProcessId();
      present.insert(id);
      auto& target = targets_[id];
      if (!target || target->retired())
        target = std::make_unique<Target>(BindGpuMain(runner_, it.GetHost()), nullptr);
      target->Visit(++sequence_);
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
            base::SequenceBound<Peer>(runner_, std::move(pipe)), widget);
      }
      target->Visit(++sequence_);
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
  base::RepeatingTimer timer_;
  uint64_t sequence_ = base::RandUint64() >> 1;
};
}  // namespace

void SetChildMonitoringActive(bool active) {
  static base::NoDestructor<Monitor> monitor;
  monitor->Active(active);
}
}  // namespace zan
