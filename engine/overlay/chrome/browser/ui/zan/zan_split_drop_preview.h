#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DROP_PREVIEW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DROP_PREVIEW_H_

#include <memory>
#include <optional>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_split_drop_preview_policy.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_animation_observer.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace zan {

class ZanInsetCornerMasks;

// Threaded compositor-driven Arc-parity Split View drop preview controller
// owned by MultiContentsView's Zan state.
//
// Zero per-frame UI main-thread work:
// - Active page clipping uses a 3-layer hierarchy (`outer_clip_layer_` static
//   rounded clip with a single RenderSurface -> `slide_clip_layer_` threaded
//   TranslateX with fast rounded clip -> `active_container_->layer()` threaded
//   counter-TranslateX, with `active_container_`'s inner NativeViewHost radii
//   temporarily cleared so `cc`'s GetMaskFilterInfoPair applies both moving
//   and stationary rounded corners on every frame).
// - Left and right placeholder cards are sized once to the target 50% split
//   pane rect (single rasterization, matching `page_radii_` continuous curve)
//   and slide/fade via threaded TRANSFORM + OPACITY inside a static clip view.
// - Redundant drag updates with unchanged target/geometry return immediately
//   without touching any layers.
class ZanSplitDropPreviewController : public ui::LayerAnimationObserver,
                                      public views::ViewObserver {
 public:
  using SetContainerCornersCallback =
      base::RepeatingCallback<void(views::View*, const gfx::RoundedCornersF&)>;
  using ActiveChangedCallback = base::RepeatingCallback<void(bool)>;

  ZanSplitDropPreviewController();
  ZanSplitDropPreviewController(const ZanSplitDropPreviewController&) = delete;
  ZanSplitDropPreviewController& operator=(
      const ZanSplitDropPreviewController&) = delete;
  ~ZanSplitDropPreviewController() override;

  void AttachToHost(views::View* host,
                    ZanInsetCornerMasks* corner_masks,
                    SetContainerCornersCallback set_container_corners_cb = {});
  void SetActiveChangedCallback(ActiveChangedCallback cb) {
    active_changed_cb_ = std::move(cb);
  }
  void Detach();

  void SetTarget(SplitDropPreviewTarget target,
                 bool suppress_animation,
                 views::View* active_container,
                 const gfx::Rect& active_rect,
                 int split_gap_dip,
                 const gfx::RoundedCornersF& page_radii,
                 const gfx::RoundedCornersF& restore_container_radii,
                 std::optional<SkColor> frame_color);

  void SetFrameColor(std::optional<SkColor> frame_color);

  // Synchronously clears preview state, hides placeholders, and tears down
  // temporary clip layers (used on drop commit / entering real Split View).
  void ResetImmediate();

  bool IsActive() const {
    return current_target_ != SplitDropPreviewTarget::kNone ||
           layers_attached_;
  }

  // Returns true while preview temporarily clears `container`'s inner
  // NativeViewHost rounded corners so `slide_clip_layer_` and
  // `outer_clip_layer_` own the rounded clip on all four corners.
  bool IsSuppressingContainerCorners(const views::View* container) const {
    return layers_attached_ && container && container == active_container_;
  }

  // ui::LayerAnimationObserver:
  void OnLayerAnimationEnded(ui::LayerAnimationSequence* sequence) override;
  void OnLayerAnimationAborted(ui::LayerAnimationSequence* sequence) override {}
  void OnLayerAnimationScheduled(
      ui::LayerAnimationSequence* sequence) override {}

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  bool EnsureLayersAttached();
  void TearDownLayers();
  void HidePlaceholders();
  void NotifyActiveChanged(bool active);
  void SyncPlaceholderGeometry(const SplitDropPreviewGeometry& geom,
                               bool reset_transforms);
  void ApplyTargetsImmediate(const SplitDropPreviewLayerTargets& targets);
  void AnimateTransition(const SplitDropPreviewTransitionPlan& plan,
                         bool tear_down_on_complete);
  void FinishPendingTeardown();
  void SetCornerMasksSuppressed(bool suppressed);
  void ApplyPlaceholderStyle(std::optional<SkColor> frame_color);
  static bool ShouldAnimate();

  raw_ptr<views::View> host_ = nullptr;
  raw_ptr<views::View> placeholder_clip_view_ = nullptr;
  raw_ptr<views::View> left_placeholder_ = nullptr;
  raw_ptr<views::View> right_placeholder_ = nullptr;
  raw_ptr<ZanInsetCornerMasks> corner_masks_ = nullptr;
  raw_ptr<views::View> active_container_ = nullptr;
  SetContainerCornersCallback set_container_corners_cb_;
  ActiveChangedCallback active_changed_cb_;

  std::unique_ptr<ui::Layer> outer_clip_layer_;
  std::unique_ptr<ui::Layer> render_surface_sentinel_;
  std::unique_ptr<ui::Layer> slide_clip_layer_;
  raw_ptr<ui::Layer> original_parent_layer_ = nullptr;

  SplitDropPreviewTarget current_target_ = SplitDropPreviewTarget::kNone;
  SplitDropPreviewGeometry cached_geom_;
  gfx::Rect active_rect_;
  gfx::Point base_layer_origin_;
  int split_gap_dip_ = kSplitDropPreviewDefaultGapDip;
  gfx::RoundedCornersF page_radii_;
  gfx::RoundedCornersF restore_container_radii_;
  gfx::RoundedCornersF last_style_radii_;

  bool layers_attached_ = false;
  bool owns_container_layer_ = false;
  bool corner_masks_suppressed_ = false;
  bool pending_teardown_ = false;
  bool style_applied_ = false;
  bool notified_active_ = false;
  std::optional<SkColor> last_frame_color_;

  base::ScopedObservation<views::View, views::ViewObserver> host_observation_{
      this};
  base::ScopedObservation<views::View, views::ViewObserver>
      container_observation_{this};
  base::WeakPtrFactory<ZanSplitDropPreviewController> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DROP_PREVIEW_H_
