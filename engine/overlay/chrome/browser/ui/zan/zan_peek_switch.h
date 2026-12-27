#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_SWITCH_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_SWITCH_H_

#include <array>
#include <memory>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/compositor/compositor_animation_observer.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/views/view.h"

namespace content {
class WebContents;
}  // namespace content

namespace views {
class ImageView;
}  // namespace views

namespace zan {

// A page going between Peek and a pane of the Split View (ZanPeekWidget): two
// pages change places, one of them between two windows, both laid out anew. Each
// is seen as a picture of itself that travels, till it is drawn where it goes.
// The page of Peek, and the one behind it:
using PeekPictures = std::array<gfx::ImageSkia, 2>;
// Whether `page` is (or is about to be) played by the system's engine, over its own (blank) one.
bool InDrmContainer(content::WebContents* page);
// Pictures of two pages as they are on screen; one that could not be taken is
// empty, and both with one in the DRM container. Runs `taken` later, once.
void TakePeekPictures(content::WebContents* peek,
                      content::WebContents* behind,
                      base::OnceCallback<void(PeekPictures)> taken);

// A page's picture at its own size, at the top of its view and cut to it; what
// the view has beyond is the page's own color. A picture of the page laid out
// for the width the view goes to takes its place on the way, content on
// content.
class PeekPictureView : public views::View {
  METADATA_HEADER(PeekPictureView, views::View)

 public:
  PeekPictureView();
  ~PeekPictureView() override;

  void SetPicture(const gfx::ImageSkia& picture);
  void SetNext(const gfx::ImageSkia& picture);
  // `move` of the way to `width` gone, `next` of the old picture replaced.
  void Place(double move, double next, int width);

 private:
  views::ImageView* AddImage();

  raw_ptr<views::ImageView> image_;
  raw_ptr<views::ImageView> next_;
  // Where the old picture's content is in the next one, and how far from its
  // own left edge that begins.
  int place_ = 0;
  int margin_ = 0;
};

// Whether pages have been drawn since this was made (as they were laid out).
class PeekPagesDrawn {
 public:
  PeekPagesDrawn(content::WebContents* a, content::WebContents* b);
  ~PeekPagesDrawn();
  bool drawn() const { return waiting_ <= 0; }

 private:
  void OnDrawn(bool) { --waiting_; }

  int waiting_ = 0;
  base::WeakPtrFactory<PeekPagesDrawn> weak_factory_{this};
};

// Time (ms) on a compositor's frames, a late one counted as a short one. The
// callback may destroy this. The compositor gone: a last call, past any end.
class PeekClock : public ui::CompositorAnimationObserver {
 public:
  PeekClock(ui::Compositor* compositor,
            base::RepeatingCallback<void(double)> step);
  ~PeekClock() override;

  double now() const { return now_; }

  // ui::CompositorAnimationObserver:
  void OnAnimationStep(base::TimeTicks timestamp) override;
  void OnCompositingShuttingDown(ui::Compositor* compositor) override;

 private:
  raw_ptr<ui::Compositor> compositor_;
  base::RepeatingCallback<void(double)> step_;
  base::TimeTicks last_;
  double now_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_SWITCH_H_
