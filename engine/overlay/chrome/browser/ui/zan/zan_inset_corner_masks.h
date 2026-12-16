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

// Lightweight click-through, a11y-invisible empty-window canvas card painted
// in the exact active inset rect of MultiContentsView while the active tab is
// the invisible empty-window placeholder (and Route D is not hiding the Host).
// On Aura solid frames, ZanInsetCornerMasks sits above it to draw the smooth
// 10 DIP AA corners and 0 3px 8px shadow; on macOS or custom image themes it
// paints its own 10 DIP anti-aliased rounded surface.
class ZanEmptyCanvasView : public views::View {
  METADATA_HEADER(ZanEmptyCanvasView, views::View)

 public:
  ZanEmptyCanvasView();
  ZanEmptyCanvasView(const ZanEmptyCanvasView&) = delete;
  ZanEmptyCanvasView& operator=(const ZanEmptyCanvasView&) = delete;
  ~ZanEmptyCanvasView() override = default;

  void UpdatePaintState(SkColor surface_color,
                        float visual_radius,
                        bool use_aa_corner_mask,
                        SkColor shadow_frame_color = SK_ColorTRANSPARENT);
  void SetFrameTheme(std::optional<FrameThemeSpec> theme);
  void SchedulePaintIfTextured();
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
  void SetCardRectInView(const InsetRect& card_in_view);

  SkColor surface_color() const { return surface_color_; }
  float visual_radius() const { return visual_radius_; }
  bool use_aa_corner_mask() const { return use_aa_corner_mask_; }
  const InsetRect& card_in_view() const { return card_in_view_; }

  void OnPaint(gfx::Canvas* canvas) override;

 private:
  std::optional<FrameThemeSpec> theme_;
  gfx::Point last_paint_origin_;
  gfx::Size last_paint_window_size_;
  bool has_painted_theme_ = false;
  SkColor surface_color_ = SK_ColorTRANSPARENT;
  SkColor shadow_frame_color_ = SK_ColorTRANSPARENT;
  InsetRect card_in_view_{};
  float visual_radius_ = kZanInsetCornerRadius;
  bool use_aa_corner_mask_ = false;
};

// Manages the 8 LAYER_TEXTURED pieces drawn around the single active web pane
// of MultiContentsView (above the pane, below LensOverlay): 4 corner tiles that
// paint the frame colour outside the card's rounded corner, and 4 gutter strips
// between them. All 8 carry the card shadow. They are click-through, invisible
// to accessibility, and repaint only on resize or Space/theme colour change.
//
// The pieces watch both the active ContentsWebView and the optional
// ZanEmptyCanvasView: they paint whenever either is visible (real page or
// empty-window canvas card) and paint nothing when both are hidden (e.g.
// Route D member Profile active over the Host).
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

  // Observes the empty-window canvas card so corner masks and card shadow stay
  // active when the empty canvas card is shown in place of a hidden placeholder
  // ContentsWebView, and hide when both are hidden (Route D).
  void SetEmptyCanvasView(views::View* empty_canvas);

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
  // Corners first (InsetCorner order), then edges (InsetEdge order).
  std::array<raw_ptr<ZanCornerMaskView>, kPieceCount> pieces_{};
};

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
  void OnViewIsDeleting(views::View* observed_view) override;

  // The card's page was hidden or shown (empty window).
  void OnCardContentChanged();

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
