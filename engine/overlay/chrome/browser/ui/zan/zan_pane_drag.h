#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_H_

#include <memory>
#include <optional>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_pane_drag_policy.h"
#include "ui/compositor/compositor_animation_observer.h"
#include "ui/compositor/layer_observer.h"
#include "ui/compositor/scoped_layer_request.h"
#include "ui/events/event_observer.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget_observer.h"

namespace ui {
class Layer;
}
namespace views {
class EventMonitor;
class Widget;
}

namespace zan {

// A Split View pane dragged by its header's grip (Arc's). The live pane is
// drawn as a card held by the pointer and its sibling slides over as they
// trade places, both by layer transforms alone: neither page is laid out
// again, whatever the drag comes to. Over the sidebar the pane is the
// sidebar's to draw (as a tab row), and it is told where the pointer is.
class ZanPaneDrag : public ui::CompositorAnimationObserver,
                    public ui::EventObserver,
                    public ui::LayerObserver,
                    public views::ViewObserver,
                    public views::WidgetObserver {
 public:
  enum class Phase { kMove, kLeave, kDrop };
  struct Callbacks {
    Callbacks();
    Callbacks(Callbacks&&);
    ~Callbacks();

    // Whether the sidebar takes a pane at this screen point.
    base::RepeatingCallback<bool(const gfx::Point&)> over_sidebar;
    base::RepeatingCallback<void(Phase, const gfx::Point&)> tell_sidebar;
    // Over, every layer as it was: whether the panes are to trade places for
    // good. Told once; may destroy this.
    base::OnceCallback<void(bool trade)> finished;
  };

  // `grab`: where the pane is held, in its own terms.
  ZanPaneDrag(views::View* held,
              views::View* sibling,
              const gfx::Point& grab,
              float corner_radius,
              Callbacks callbacks);
  ZanPaneDrag(const ZanPaneDrag&) = delete;
  ZanPaneDrag& operator=(const ZanPaneDrag&) = delete;
  ~ZanPaneDrag() override;

  // False when the panes cannot be drawn so; nothing is changed then.
  bool Start();
  void Release();
  void Cancel();
  // The sidebar's answer to kDrop, or, unasked, that it called the drag off
  // itself or does not take the pane.
  void OnSidebarAnswer(pane_drag::Answer answer);
  // Whether the sidebar still draws the pane as its own: ended from elsewhere,
  // it has to be told.
  bool sidebar_holds() const { return sidebar_holds_; }

  // ui::CompositorAnimationObserver:
  void OnAnimationStep(base::TimeTicks timestamp) override;
  void OnCompositingShuttingDown(ui::Compositor* compositor) override;
  // ui::EventObserver:
  void OnEvent(const ui::Event& event) override;
  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* view) override;
  void OnViewIsDeleting(views::View* view) override;
  // ui::LayerObserver:
  void LayerDestroyed(ui::Layer* layer) override;
  // views::WidgetObserver:
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnWidgetDestroying(views::Widget* widget) override;

 private:
  class CardShadow;
  enum class State { kIdle, kCarried, kInSidebar, kAwaitingSidebar, kSettling };

  // What the pane and its sibling had before the drag.
  struct Pane {
    raw_ptr<views::View> view;
    bool owns_layer = false;
    float opacity = 1.0f;
  };

  bool TakeLayer(Pane& pane);
  void GiveLayerBack(Pane& pane);
  void Tell(Phase phase, const gfx::Point& screen);
  void SetPose(const pane_drag::Pose& pose);
  void SetTraded(bool traded, base::TimeTicks now);
  void SlideSibling(base::TimeTicks now);
  void ShowHeld(bool shown);
  void Settle(bool traded);
  // Ends at once, layers given back. `Settled` tells `finished` within the same
  // task, so no frame shows the panes back where they were before they trade.
  void Settled();
  void Abort();
  void TearDown();
  gfx::Point ScreenPoint() const;
  pane_drag::Point ToParent(const gfx::Point& screen) const;

  Pane held_;
  Pane sibling_;
  const gfx::Point grab_;
  const float corner_radius_;
  Callbacks callbacks_;

  State state_ = State::kIdle;
  pane_drag::Rect held_rect_;
  pane_drag::Rect sibling_rect_;
  pane_drag::Trade trade_;
  pane_drag::Swing swing_;
  pane_drag::Pose pose_;
  pane_drag::Pose settle_from_;
  bool traded_ = false;
  bool sidebar_holds_ = false;
  // Until the pointer is out of the sidebar again.
  bool sidebar_refused_ = false;
  double slide_from_ = 0;
  double slide_ = 0;
  gfx::Point told_;
  double pointer_x_ = 0;
  // Unset until the first frame.
  std::optional<base::TimeTicks> last_step_;
  base::TimeTicks lifted_at_;
  base::TimeTicks slide_at_;
  base::TimeTicks state_at_;

  raw_ptr<ui::Compositor> compositor_ = nullptr;
  std::unique_ptr<CardShadow> shadow_;
  std::unique_ptr<ui::ScopedCacheRenderSurfaceLock> one_surface_;
  std::unique_ptr<views::EventMonitor> keys_;
  base::ScopedMultiSourceObservation<views::View, views::ViewObserver> views_{
      this};
  base::ScopedMultiSourceObservation<ui::Layer, ui::LayerObserver> layers_{
      this};
  base::ScopedObservation<views::Widget, views::WidgetObserver> window_{this};
  base::WeakPtrFactory<ZanPaneDrag> weak_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_H_
