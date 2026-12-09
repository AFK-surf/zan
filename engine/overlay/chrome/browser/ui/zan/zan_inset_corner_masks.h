#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_

#include <array>
#include <cstddef>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/layout/proposed_layout.h"

namespace views {
class View;
}  // namespace views

namespace zan {

class ZanCornerMaskView;

// Manages 4 compact LAYER_TEXTURED Skia anti-aliased corner-mask views
// attached as children of MultiContentsView (above the single active web pane
// and below LensOverlay). Each tile is ~11x11 DIP (~1.1 KB VRAM at 150% DPI),
// click-through, invisible to accessibility, and only repaints on resize or
// Space/theme color change.
class ZanInsetCornerMasks {
 public:
  static constexpr size_t kCornerCount = 4;

  ZanInsetCornerMasks();
  ZanInsetCornerMasks(const ZanInsetCornerMasks&) = delete;
  ZanInsetCornerMasks& operator=(const ZanInsetCornerMasks&) = delete;
  ~ZanInsetCornerMasks();

  // Adds the 4 corner-mask child views to `host`. Must be called in
  // MultiContentsView's constructor after contents_container_views_ and before
  // lens_overlay_view_ so z-order sits above web panes and below LensOverlay.
  void AttachToHost(views::View* host);

  // Side-effect-free layout helper for MultiContentsView::CalculateProposedLayout.
  void PopulateChildLayouts(
      const gfx::Rect& host_bounds,
      bool enabled,
      float visual_radius,
      bool active_visible,
      const gfx::Rect& active_bounds,
      views::ProposedLayout::ChildLayoutList* child_layouts) const;

  // Updates paint geometry and color from the real ProposedLayout being applied
  // in MultiContentsView::BeforeApplyLayout.
  void SyncFromAppliedLayout(const views::ProposedLayout& layout,
                             const views::View* active_container,
                             bool enabled,
                             float visual_radius,
                             SkColor frame_color);

  // Updates mask color (e.g. on Space switch or theme change) without forcing a
  // full layout pass.
  void SetColor(SkColor frame_color);

  // Clears raw child pointers before MultiContentsView destruction.
  void Detach();

 private:
  std::array<raw_ptr<ZanCornerMaskView>, kCornerCount> tiles_{};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_
