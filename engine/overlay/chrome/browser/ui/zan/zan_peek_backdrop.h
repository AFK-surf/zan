#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_BACKDROP_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_BACKDROP_H_

#include <memory>
#include <vector>

#include "base/memory/weak_ptr.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/view_tracker.h"

namespace ui {
class Layer;
}  // namespace ui

namespace views {
class View;
}  // namespace views

namespace zan {

// The pages behind an open Peek: they turn see-through and shrink a little as
// one, over the window's own frame (its colour, gradient or glass), instead of
// being covered by a veil.
//
// `pages` is the MultiContentsView. The layers of everything in it but the
// frame it paints are put under one plain ui::Layer, which alone is scaled and
// faded. That layer belongs to no View, so page layout, hit testing and
// WebContents::GetContainerBounds() never see the scale.
//
// Destroyed: the layers are back in place, in their order; one its view has
// replaced meanwhile (a theme change) takes the old one's place. The layers `pages`
// and its panes had to be given for this are kept (others may have put theirs
// under them by then); they draw nothing of their own.
class ZanPeekBackdrop {
 public:
  explicit ZanPeekBackdrop(views::View* pages);
  ZanPeekBackdrop(const ZanPeekBackdrop&) = delete;
  ZanPeekBackdrop& operator=(const ZanPeekBackdrop&) = delete;
  ~ZanPeekBackdrop();

  // `progress`: 0 the pages as they are, 1 fully receded, about
  // `center_in_screen`. `shown`: how much of them is seen (their picture is
  // over them, else).
  void Set(double progress, const gfx::Point& center_in_screen,
           double shown = 1);

 private:
  views::ViewTracker pages_;
  // The card's shadow in the sidebar's strip: outside `pages`, it fades alone.
  views::ViewTracker side_shadow_;
  std::unique_ptr<ui::Layer> group_;

  // A layer's place, held by its view where it is a child view's.
  struct Slot {
    std::unique_ptr<views::ViewTracker> view;
    base::WeakPtr<ui::Layer> layer;
  };
  std::vector<Slot> order_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_BACKDROP_H_
