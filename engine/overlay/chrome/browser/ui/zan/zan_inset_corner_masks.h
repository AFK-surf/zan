#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_

#include <array>
#include <cstddef>
#include <optional>

#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/layout/proposed_layout.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace zan {

class ZanCornerMaskView;

// Manages the 8 LAYER_TEXTURED pieces drawn around the single active web pane
// of MultiContentsView (above the pane on Aura, below ContentsContainerView on
// macOS so CoreAnimation clips the shadow cleanly): 4 corner tiles and
// 4 gutter strips between them. All 8 carry the card shadow; on Aura the corner
// tiles also paint the frame colour outside the card's rounded corner. They are
// click-through, invisible to accessibility, and repaint only on resize or
// Space/theme colour change.
//
// Observe all three card surfaces so visibility changes also update the
// shadow and bar cutout without waiting for layout.
class ZanInsetCornerMasks : public views::ViewObserver {
 public:
  static constexpr size_t kCornerCount = 4;
  static constexpr size_t kEdgeCount = 4;
  static constexpr size_t kPieceCount = kCornerCount + kEdgeCount;

  ZanInsetCornerMasks();
  ZanInsetCornerMasks(const ZanInsetCornerMasks&) = delete;
  ZanInsetCornerMasks& operator=(const ZanInsetCornerMasks&) = delete;
  ~ZanInsetCornerMasks() override;

  // Adds the 8 child views to `host`. On Aura, must be called in
  // MultiContentsView's constructor after contents_container_views_ and before
  // lens_overlay_view_ so corner masks sit above web panes. On macOS, call it
  // before contents_container_views_ (after frame_backdrop) so native CALayer
  // continuous corners clip the shadow directly.
  // `masks_corners`: the corner tiles also repaint the frame outside the
  // card's rounded corner (Aura); otherwise every piece is shadow alone.
  void AttachToHost(views::View* host, bool masks_corners);

  void SetEmptyViews(views::View* empty_canvas, views::View* empty_ntp_host);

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

  // Updates full-window Space theme (Paper/gradient + grain) so Aura corner
  // masks paint seamlessly over textured frames without solid corner patches.
  void SetFrameTheme(std::optional<FrameThemeSpec> theme);
  void SchedulePaintIfTextured();

  // Temporarily hides corner/shadow layers (including side shadow &
  // bar cutout) during compositor-driven split drop preview without
  // triggering layout or repaint.
  void SetPreviewSuppressed(bool suppressed);

  // Clears raw child pointers before MultiContentsView destruction.
  void Detach();

  // views::ViewObserver:
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* starting_view,
                               bool visible) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  void RefreshContentHidden();
  void SetContentHidden(bool hidden);

  base::ScopedObservation<views::View, views::ViewObserver>
      web_view_observation_{this};
  base::ScopedObservation<views::View, views::ViewObserver>
      empty_canvas_observation_{this};
  base::ScopedObservation<views::View, views::ViewObserver>
      empty_ntp_observation_{this};
  // Corners first (InsetCorner order), then edges (InsetEdge order).
  std::array<raw_ptr<ZanCornerMaskView>, kPieceCount> pieces_{};
};

// Adds the card's shadow to `strip`, a view that lies against the card's side
// outside MultiContentsView (the sidebar's resize strip beside the card while
// the docked sidebar claims the frame gap). The returned child is owned by
// `strip`, is left out of its layout, and shows only while the card is drawn
// and touches the strip.
views::View* AddCardSideShadow(views::View* strip);

// Redraws the web card's top edge under a bar that slides over it, so the card
// keeps its rounded corners and its shadow where it now meets the bar: two
// corner tiles and the top shadow strip between them. They are children of the
// bar, the tiles hanging below its bottom edge outside its bounds: they move
// with the bar's layer transform, and the bar's bounds and hit-testing are
// unchanged. Where the
// card is, and whether it has corner tiles at all, is read from the card's own
// top corner tiles.
class ZanBarCardCutout : public views::ViewObserver {
 public:
  static constexpr size_t kPieceCount = 3;
  static constexpr size_t kCardTileCount = 2;

  ZanBarCardCutout();
  ZanBarCardCutout(const ZanBarCardCutout&) = delete;
  ZanBarCardCutout& operator=(const ZanBarCardCutout&) = delete;
  ~ZanBarCardCutout() override;

  void AttachToBar(views::View* bar);

  // Call after the bar's bounds or colour change. Card changes are observed.
  void Sync(SkColor frame_color,
            std::optional<FrameThemeSpec> theme = std::nullopt);

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewLayerBoundsSet(views::View* observed_view) override;
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* starting_view,
                               bool visible) override;
  void OnViewRemovedFromWidget(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // The card's page was hidden or shown (empty window).
  void OnCardContentChanged();

  // Temporarily hides bar cutout layers during split drop preview.
  void OnPreviewSuppressedChanged(bool suppressed);

 private:
  void Watch(views::View* top_left, views::View* top_right);
  void Place();

  raw_ptr<views::View> bar_ = nullptr;
  // Left tile, right tile, top strip.
  std::array<raw_ptr<ZanCornerMaskView>, kPieceCount> pieces_{};
  std::array<raw_ptr<views::View>, kCardTileCount> card_tiles_{};
  SkColor color_ = SK_ColorTRANSPARENT;
  std::optional<FrameThemeSpec> theme_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_MASKS_H_
