#include "chrome/browser/ui/zan/zan_heartbeat.h"
#include <utility>
#include "base/command_line.h"
#include "base/no_destructor.h"
#include "base/power_monitor/power_monitor.h"
#include "base/power_monitor/power_observer.h"
#include "base/run_loop.h"
#include "base/task/current_thread.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_ui_watchdog.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {
struct Monitor : public base::PowerSuspendObserver,
                 public base::RunLoop::NestingObserver,
                 public base::CurrentThread::DestructionObserver {
  Monitor() {
    base::CurrentThread::Get().AddDestructionObserver(this);
    base::RunLoop::AddNestingObserverOnCurrentThread(this);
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
  void OnBeginNestedRunLoop() override {
    nested = true;
    Sync();
  }
  void OnExitNestedRunLoop() override {
    nested = base::RunLoop::IsNestedOnCurrentThread();
    Sync();
  }
  bool nested = base::RunLoop::IsNestedOnCurrentThread();
  bool suspended = false;
  bool closing = false;
  void WillDestroyCurrentMessageLoop() override {
    closing = true;
    Sync();
    base::PowerMonitor::GetInstance()->RemovePowerSuspendObserver(this);
    base::RunLoop::RemoveNestingObserverOnCurrentThread(this);
    base::CurrentThread::Get().RemoveDestructionObserver(this);
  }
  base::OnceClosure cancel;
  base::RepeatingClosure ui_wake;
  int active = 0;
  void Change(bool foreground) {
    active += foreground ? 1 : -1;
    Sync();
  }
  void Sync() {
    const bool foreground = active && !nested && !suspended && !closing;
    auto* loader = ZanInvarLoader::Get();
    const bool child_on = foreground && loader->child_event();
    if (loader->child_event()) SetChildMonitoringActive(foreground);
    if (!foreground || !loader->heartbeat() ||
        base::CommandLine::ForCurrentProcess()->HasSwitch(
            "zan-disable-ui-heartbeat")) {
      if (cancel) {
        ui_wake.Reset();
        std::move(cancel).Run();
      }
    } else if (!cancel) {
      cancel = StartUiHeartbeat(loader->heartbeat(),
                                loader->diagnostic_action(), nullptr, nullptr,
                                &ui_wake);
    }
    if (ui_wake || child_on) {
      loader->heartbeat_wake() = base::BindRepeating(
          [](base::RepeatingClosure wake, bool wake_child) {
            if (wake) wake.Run();
            if (wake_child) WakeChildMonitoring();
          },
          ui_wake, child_on);
    } else {
      loader->heartbeat_wake().Reset();
    }
  }
};
Monitor& GetMonitor() {
  static base::NoDestructor<Monitor> monitor;
  return *monitor;
}
}  // namespace

std::unique_ptr<HeartbeatWindow> HeartbeatWindow::Observe(
    views::Widget* widget) {
  auto* loader = ZanInvarLoader::Get();
  const bool heartbeat = loader->heartbeat() && !base::CommandLine::ForCurrentProcess()->HasSwitch("zan-disable-ui-heartbeat");
  if (!widget || (!heartbeat && !loader->child_event()))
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
