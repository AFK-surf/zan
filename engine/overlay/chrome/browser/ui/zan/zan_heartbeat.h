#ifndef CHROME_BROWSER_UI_ZAN_ZAN_HEARTBEAT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_HEARTBEAT_H_

#include <memory>
#include "base/scoped_observation.h"
#include "ui/views/widget/widget_observer.h"

namespace zan {
void SetChildMonitoringActive(bool active);
void WakeChildMonitoring();
// One observer per browser window. All active windows share a single probe.
class HeartbeatWindow : public views::WidgetObserver {
 public:
  static std::unique_ptr<HeartbeatWindow> Observe(views::Widget* widget);
  ~HeartbeatWindow() override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetDestroying(views::Widget* widget) override;

 private:
  explicit HeartbeatWindow(views::Widget* widget);
  base::ScopedObservation<views::Widget, views::WidgetObserver> observation_{
      this};
  bool active_ = false;
};
}  // namespace zan
#endif
