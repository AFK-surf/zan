#ifndef CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_TOPBAR_CONTROLLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_TOPBAR_CONTROLLER_H_

#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "ui/compositor/compositor_animation_observer.h"
#include "ui/events/event_observer.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/native_widget_types.h"

namespace ui { class Compositor; }
namespace views { class EventMonitor; class View; class Widget; }

namespace zan {

class ZanCompactTopbarController : public ui::EventObserver,
                                   public ui::CompositorAnimationObserver {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    virtual views::View* GetFrameView() = 0;
    virtual views::Widget* GetFrameWidget() = 0;
    virtual bool IsCompactTopbarMode() const = 0;
    virtual bool IsFrameMaximized() const = 0;
    virtual int GetFrameWindowTopY() const = 0;
    virtual CompactHeaderRect GetCompactBarVisualRect() const = 0;
    virtual CompactHeaderRect GetCaptionButtonsVisualRect() const = 0;
    virtual bool IsPointOnMaximizeButton(const gfx::Point& pt_in_frame) const = 0;
    virtual void OnCompactGeometryUpdated(const CompactFrameGeometry& geom) = 0;
  };

  explicit ZanCompactTopbarController(Delegate* delegate);
  ZanCompactTopbarController(const ZanCompactTopbarController&) = delete;
  ZanCompactTopbarController& operator=(const ZanCompactTopbarController&) = delete;
  ~ZanCompactTopbarController() override;

  void Start(gfx::NativeWindow native_window);
  void Stop();
  void SyncModeAndLayout();
  void OnWindowActivationChanged(bool active);
  void ResetImmediate();

  CompactTopbarState state() const { return state_; }
  double progress() const { return progress_; }
  const CompactFrameGeometry& geometry() const { return geometry_; }

  void OnEvent(const ui::Event& event) override;
  void OnAnimationStep(base::TimeTicks timestamp) override;
  void OnCompositingShuttingDown(ui::Compositor* compositor) override;

 private:
  static double NowMs();
  static bool ShouldAnimate();
  void StartRevealDelay();
  void OnRevealDelayFired();
  void StartHideDelay();
  void OnHideDelayFired();
  void BeginRevealAnimation(CompactRevealSource source, bool immediate);
  void BeginHideAnimation(bool immediate);
  void FinishHiddenState();
  void AttachCompositorObserver();
  void DetachCompositorObserver();
  void StartExitPoll();
  void StopExitPoll();
  void CheckExitPoll();
  void PushGeometry(bool force = false);
  void UpdateMaxButtonHoverState(const gfx::Point& pt_in_frame);
  gfx::Point GetLiveCursorInFrame(bool* out_on_external_window = nullptr) const;
  bool EvaluateLiveCursorKeepOpen(bool* out_on_trigger = nullptr) const;
  bool IsMouseButtonDown(const ui::Event* event = nullptr) const;
  bool IsNativeDragOrCaptureActive() const;

  raw_ptr<Delegate> delegate_;
  std::unique_ptr<views::EventMonitor> monitor_;
  raw_ptr<ui::Compositor> compositor_ = nullptr;
  CompactTopbarState state_ = CompactTopbarState::kHidden;
  CompactRevealSource reveal_source_ = CompactRevealSource::kNone;
  CompactCurtainAnimation animation_;
  CompactFrameGeometry geometry_;
  double progress_ = 0.0;
  bool crossed_top_edge_ = false;
  bool last_hovered_max_button_ = false;
  bool suppress_hover_until_exit_ = false;
  bool suppress_touch_move_reveal_ = false;
  bool has_pushed_geometry_ = false;
  base::OneShotTimer reveal_delay_timer_;
  base::OneShotTimer hide_delay_timer_;
  base::RepeatingTimer exit_poll_timer_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_TOPBAR_CONTROLLER_H_
