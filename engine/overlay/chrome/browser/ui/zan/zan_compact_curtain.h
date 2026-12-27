#ifndef CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_CURTAIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_CURTAIN_H_

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace zan {

class ZanInsetCornerMasks;

class ZanCompactCurtain : public views::ViewObserver {
 public:
  using SetContainerCornersCallback =
      base::RepeatingCallback<void(views::View*, const gfx::RoundedCornersF&)>;

  enum class TargetKind { kContentsContainer, kEmptyCanvas, kEmptyNtpHost };

  struct Target {
    raw_ptr<views::View> view = nullptr;
    TargetKind kind = TargetKind::kContentsContainer;
    gfx::RoundedCornersF visual_radii;
    gfx::RoundedCornersF restore_radii;
  };

  ZanCompactCurtain();
  ZanCompactCurtain(const ZanCompactCurtain&) = delete;
  ZanCompactCurtain& operator=(const ZanCompactCurtain&) = delete;
  ~ZanCompactCurtain() override;

  void AttachShadowToHost(views::View* host);
  void SetHostDeps(ZanInsetCornerMasks* corner_masks,
                   views::View* split_divider,
                   SetContainerCornersCallback set_container_corners_cb);
  // The two Split View panes' shadows, hidden while the bar cuts the panes.
  void SetSplitShadows(std::array<ZanInsetCornerMasks*, 2> split_shadows);
  void SetTargets(const std::vector<Target>& targets,
                  bool is_in_split,
                  bool draw_card_shadow,
                  float shadow_radius,
                  std::optional<SkColor> frame_color);
  void UpdateEdge(bool compact_active, int edge_y_in_frame, double progress);
  void SetSplitDropPreviewActive(bool active);
  bool IsActive() const { return compact_active_ && !split_drop_preview_active_; }
  bool IsSuppressingContainerCorners(const views::View* view) const;
  void Detach();

  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewLayerBoundsSet(views::View* observed_view) override;
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* starting_view,
                               bool visible) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  struct Slot {
    raw_ptr<views::View> view = nullptr;
    raw_ptr<views::View> clipped_view = nullptr;
    TargetKind kind = TargetKind::kContentsContainer;
    gfx::RoundedCornersF visual_radii;
    gfx::RoundedCornersF restore_radii;
    bool attached = false;
    bool owns_layer = false;
    bool cleared_child_radii = false;
    bool prev_masks_to_bounds = false;
    bool prev_is_fast_rounded_corner = false;
    float prev_opacity = 1.0f;
    gfx::Rect prev_clip_rect;
    gfx::RoundedCornersF prev_rounded_corners;
    raw_ptr<views::View> split_header = nullptr;
    bool split_header_owns_layer = false;
    bool split_header_modified = false;
    float split_header_prev_opacity = 1.0f;
  };

  void ObserveView(views::View* view);
  void UnobserveView(views::View* view);
  void SetObserved(raw_ptr<views::View>& field, views::View* next);
  void QueuePendingCorner(views::View* view, const gfx::RoundedCornersF& radii);
  void CancelPendingCorner(views::View* view);
  void ClearPendingCorners();
  void FlushPendingCorners();
  void RestoreSplitHeader(Slot* slot);
  Slot* FindSlot(const views::View* view) const;
  void ApplyAll();
  void ApplySlot(Slot* slot);
  void TearDownSlot(Slot* slot, bool restore_corners);
  void TearDownAll(bool restore_corners);
  void SuppressSplitShadows(bool suppressed);
  void ApplySplitDivider();
  void ResetSplitDivider();
  void SyncShadow(const gfx::Rect* active_visible_card_in_host, int active_cut_dip);
  void UpdateNinePatchResource(float radius, SkColor frame_color);
  void SyncSideShadow(int cut_dip);

  raw_ptr<views::View> host_ = nullptr;
  raw_ptr<views::View> shadow_view_ = nullptr;
  raw_ptr<ZanInsetCornerMasks> corner_masks_ = nullptr;
  std::array<raw_ptr<ZanInsetCornerMasks>, 2> split_shadows_{};
  raw_ptr<views::View> split_divider_ = nullptr;
  SetContainerCornersCallback set_container_corners_cb_;
  std::map<views::View*, int> observed_views_;
  std::vector<std::pair<raw_ptr<views::View>, gfx::RoundedCornersF>>
      pending_corners_;
  std::vector<std::unique_ptr<Slot>> slots_;
  bool compact_active_ = false;
  bool split_drop_preview_active_ = false;
  bool is_in_split_ = false;
  bool draw_card_shadow_ = false;
  bool updating_layers_ = false;
  bool flushing_corners_ = false;
  bool divider_owns_layer_ = false;
  bool divider_modified_ = false;
  bool divider_prev_masks_to_bounds_ = false;
  float divider_prev_opacity_ = 1.0f;
  gfx::Rect divider_prev_clip_rect_;
  int edge_y_in_frame_ = kZanCompactIdleHeightDip;
  double progress_ = 0.0;
  float shadow_radius_ = 0.0f;
  std::optional<SkColor> frame_color_;
  float cached_np_radius_ = -1.0f;
  SkColor cached_np_shadow_color_ = SK_ColorTRANSPARENT;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_CURTAIN_H_
