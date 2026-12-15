#ifndef CHROME_BROWSER_UI_ZAN_ZAN_VSYNC_PUMP_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_VSYNC_PUMP_H_

#include <cstdint>
#include <map>
#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_vsync_pump_policy.h"
#include "ui/compositor/compositor_animation_observer.h"

namespace ui {
class Compositor;
}

namespace views {
class Widget;
}

namespace zan {

// Process-wide Windows single-leader Chromium BeginFrame / VSync frame pump
// driving Invar (`zan_invar_set_host_pump` + `zan_invar_tick`).
//
// Only compiled & used on Windows (`is_win` in BUILD.gn); macOS uses AppKit /
// CVDisplayLink natively and never attaches a Chromium CompositorAnimationObserver.
class ZanWinVsyncPump : public ui::CompositorAnimationObserver {
 public:
  static ZanWinVsyncPump* Get();

  ZanWinVsyncPump(const ZanWinVsyncPump&) = delete;
  ZanWinVsyncPump& operator=(const ZanWinVsyncPump&) = delete;

  // Registers or refreshes a sidebar/surface window backed by `widget`.
  // Observes both Widget visibility/destruction and Aura root Window visibility
  // so hiding/closing the active leader immediately fails over or releases
  // `host_pump_active` in 0 ms.
  void RegisterSurface(uint64_t surface_key, views::Widget* widget);
  void UnregisterSurface(uint64_t surface_key);

  // Signals UI activity (snapshot, bounds/flyout animation, user invoke) on
  // `surface_key`, arming or extending its 240Hz VSync burst lease.
  void Kick(uint64_t surface_key);

  // ui::CompositorAnimationObserver:
  void OnAnimationStep(base::TimeTicks timestamp) override;
  void OnCompositingShuttingDown(ui::Compositor* compositor) override;

 private:
  friend class base::NoDestructor<ZanWinVsyncPump>;
  class WindowTracker;

  ZanWinVsyncPump();
  ~ZanWinVsyncPump() override;

  int64_t NowMs() const;
  ui::Compositor* FindLiveCompositor(uintptr_t compositor_key) const;
  void OnSurfaceStateChanged(uint64_t surface_key,
                             ui::Compositor* compositor,
                             bool visible);
  void OnSurfaceWidgetDestroying(uint64_t surface_key);
  void OnDeadmanFired();
  void OnBurstExpiryFired();
  void ApplyPlan(const VsyncPumpPlan& plan, int64_t now_ms);
  void SetHostPumpActive(bool active);
  void DetachLeaderObserver();

  ZanVsyncPumpPolicy policy_;
  std::map<uint64_t, std::unique_ptr<WindowTracker>> trackers_;
  raw_ptr<ui::Compositor> attached_leader_ = nullptr;
  bool host_pump_active_ = false;
  uint64_t generation_ = 0;
  int64_t leader_attached_ms_ = 0;
  int64_t last_step_ms_ = -1;
  int64_t scheduled_burst_until_ms_ = 0;
  base::OneShotTimer deadman_timer_;
  base::OneShotTimer burst_expiry_timer_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_VSYNC_PUMP_H_
