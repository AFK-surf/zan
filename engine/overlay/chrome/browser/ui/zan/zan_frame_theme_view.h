#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FRAME_THEME_VIEW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FRAME_THEME_VIEW_H_

#include <memory>

#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/background.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace gfx {
class Canvas;
class RoundedCornersF;
}  // namespace gfx

namespace zan {

// Computes a view's origin in its Widget root view coordinate space and the
// Widget root view's logical DIP size. Falls back cleanly when unattached.
void GetViewWindowCoordinates(const views::View* view,
                              gfx::Point* out_origin_in_window,
                              gfx::Size* out_window_size);

// Paints the full-window Space background (gradient + phase-aligned grain)
// clipped to `paint_rect` in the current canvas coordinate space, where
// `origin_in_window` is the canvas origin in full-window DIP coordinates and
// `window_size` is the full window DIP size.
// Reuses cached immutable gradient/grain PaintImages, rebuilding only when
// theme stops change.
void PaintZanFrameTheme(gfx::Canvas* canvas,
                        const FrameThemeSpec& spec,
                        const gfx::Point& origin_in_window,
                        const gfx::Size& window_size,
                        const gfx::Rect& paint_rect);

// Creates a lightweight views::Background that paints the given full-window
// Space theme aligned to the Widget root view.
std::unique_ptr<views::Background> CreateZanFrameThemeBackground(
    const FrameThemeSpec& spec);

// Click-through, a11y-invisible Space backdrop. MultiContentsView uses it
// behind web panes for textured frames and under the empty NTP for all themes.
class ZanFrameBackdropView : public views::View, public views::ViewObserver {
  METADATA_HEADER(ZanFrameBackdropView, views::View)

 public:
  ZanFrameBackdropView();
  ZanFrameBackdropView(const ZanFrameBackdropView&) = delete;
  ZanFrameBackdropView& operator=(const ZanFrameBackdropView&) = delete;
  ~ZanFrameBackdropView() override;

  void SetTheme(const FrameThemeSpec& spec);
  void SetRoundedCorners(const gfx::RoundedCornersF& corners);
  void SchedulePaintIfGeometryChanged();
  const FrameThemeSpec& theme() const { return theme_; }

  // views::View:
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void ViewHierarchyChanged(
      const views::ViewHierarchyChangedDetails& details) override;
  void OnPaint(gfx::Canvas* canvas) override;
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  void SyncParentObservation();

  base::ScopedObservation<views::View, views::ViewObserver>
      parent_observation_{this};
  FrameThemeSpec theme_{};
  float corner_ul_ = 0.0f;
  float corner_ur_ = 0.0f;
  float corner_lr_ = 0.0f;
  float corner_ll_ = 0.0f;
  bool corners_continuous_ = false;
  gfx::Point last_paint_origin_;
  gfx::Size last_paint_window_size_;
  bool has_painted_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FRAME_THEME_VIEW_H_
