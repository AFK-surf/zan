#include "chrome/browser/ui/zan/zan_heartbeat.h"
#include <utility>
#include "base/command_line.h"
#include "base/no_destructor.h"
#include "base/power_monitor/power_monitor.h"
#include "base/power_monitor/power_observer.h"
#include "base/threading/thread.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_ui_probe.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {
struct Monitor : public base::PowerSuspendObserver {
  Monitor() {
    suspended = base::PowerMonitor::GetInstance()
                    ->AddPowerSuspendObserverAndReturnSuspendedState(this);
  }
  void OnSuspend() override {
    suspended = true;
    Sync();
  }
  void OnResume() override {
    suspended = false;
    Sync();
  }
  bool suspended = false;
  base::Thread worker{"Zan UI heartbeat"};
  base::OnceClosure cancel;
  int active = 0;
  void Change(bool foreground) {
    active += foreground ? 1 : -1;
    Sync();
  }
  void Sync() {
    if (!active || suspended) {
      if (cancel)
        std::move(cancel).Run();
      return;
    }
    if (cancel)
      return;
    if (!worker.IsRunning() && !worker.Start())
      return;
    auto* loader = ZanInvarLoader::Get();
    cancel = StartUiHeartbeat(worker.task_runner(), loader->diagnostic_event(),
                              loader->diagnostic_action());
  }
};
Monitor& GetMonitor() {
  static base::NoDestructor<Monitor> monitor;
  return *monitor;
}
}  // namespace

std::unique_ptr<HeartbeatWindow> HeartbeatWindow::Observe(
    views::Widget* widget) {
  if (!widget || !ZanInvarLoader::Get()->diagnostic_event() ||
      base::CommandLine::ForCurrentProcess()->HasSwitch(
          "zan-disable-ui-heartbeat"))
    return nullptr;
  return std::unique_ptr<HeartbeatWindow>(new HeartbeatWindow(widget));
}
HeartbeatWindow::HeartbeatWindow(views::Widget* widget) {
  observation_.Observe(widget);
  OnWidgetActivationChanged(widget, widget->IsActive());
}
HeartbeatWindow::~HeartbeatWindow() {
  if (active_)
    GetMonitor().Change(false);
}
void HeartbeatWindow::OnWidgetActivationChanged(views::Widget*, bool active) {
  if (active != active_) {
    active_ = active;
    GetMonitor().Change(active);
  }
}
void HeartbeatWindow::OnWidgetDestroying(views::Widget* widget) {
  OnWidgetActivationChanged(widget, false);
  observation_.Reset();
}
}  // namespace zan
