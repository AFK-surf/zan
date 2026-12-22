#ifndef CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_TOPBAR_CLIP_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_TOPBAR_CLIP_H_

#include <memory>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace zan {

// Compositor-only top clip controller for visible ContentsContainerViews under
// a revealed translucent Windows compact header using ui::Layer::SetClipRect
// (zero WebContents reflow, zero layer reparenting, zero child transform).
class ZanCompactTopbarWebClip : public views::ViewObserver {
 public:
  using ContainerCornersCallback =
      base::RepeatingCallback<void(views::View*, const gfx::RoundedCornersF&)>;

  struct Target {
    raw_ptr<views::View> container = nullptr;
    gfx::RoundedCornersF visual_radii;
    gfx::RoundedCornersF restore_radii;
  };

  ZanCompactTopbarWebClip();
  ZanCompactTopbarWebClip(const ZanCompactTopbarWebClip&) = delete;
  ZanCompactTopbarWebClip& operator=(const ZanCompactTopbarWebClip&) = delete;
  ~ZanCompactTopbarWebClip() override;

  void SetContainerCornersCallback(ContainerCornersCallback cb);
  void Sync(int topbar_bottom_dip,
            bool is_translucent_theme,
            bool split_drop_preview_active,
            const std::vector<Target>& targets);
  void TearDown();
  bool IsSuppressingContainerCorners(const views::View* container) const;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewLayerBoundsSet(views::View* observed_view) override;
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* starting_view,
                               bool visible) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  struct Slot {
    raw_ptr<views::View> container = nullptr;
    gfx::RoundedCornersF visual_radii;
    gfx::RoundedCornersF restore_radii;
    gfx::Rect prev_clip_rect;
    bool prev_masks_to_bounds = false;
    gfx::RoundedCornersF prev_rounded_corners;
    bool prev_is_fast_rounded_corner = false;
    bool clip_active = false;
    bool owns_container_layer = false;
  };

  Slot* FindSlot(const views::View* container) const;
  void ApplySlot(Slot* slot);
  void TearDownSlot(Slot* slot, bool restore_corners);

  ContainerCornersCallback set_container_corners_cb_;
  std::vector<std::unique_ptr<Slot>> slots_;
  int topbar_bottom_dip_ = 0;
  bool is_translucent_theme_ = false;
  bool split_drop_preview_active_ = false;
  bool updating_layers_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_TOPBAR_CLIP_H_
