#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_

#include <array>
#include <cstddef>

#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/layout/proposed_layout.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace zan {

class ZanCornerMaskView;

// Manages the 8 LAYER_TEXTURED pieces drawn around the single active web pane
// of MultiContentsView (above the pane, below LensOverlay): 4 corner tiles that
// paint the frame colour outside the card's rounded corner, and 4 gutter strips
// between them. All 8 carry the card shadow. They are click-through, invisible
// to accessibility, and repaint only on resize or Space/theme colour change.
//
// An empty window keeps its ContentsContainerView visible and hides only the
// ContentsWebView inside it, without a layout of MultiContentsView. The pieces
// therefore watch that web view themselves and paint nothing while it is
// hidden.
class ZanInsetCornerMasks : public views::ViewObserver {
 public:
  static constexpr size_t kCornerCount = 4;
  static constexpr size_t kEdgeCount = 4;
  static constexpr size_t kPieceCount = kCornerCount + kEdgeCount;

  ZanInsetCornerMasks();
  ZanInsetCornerMasks(const ZanInsetCornerMasks&) = delete;
  ZanInsetCornerMasks& operator=(const ZanInsetCornerMasks&) = delete;
  ~ZanInsetCornerMasks() override;

  // Adds the 8 child views to `host`. Must be called in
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

  // views::ViewObserver:
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* starting_view,
                               bool visible) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  void SetContentHidden(bool hidden);

  base::ScopedObservation<views::View, views::ViewObserver>
      web_view_observation_{this};
  // Corners first (InsetCorner order), then edges (InsetEdge order).
  std::array<raw_ptr<ZanCornerMaskView>, kPieceCount> pieces_{};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_
