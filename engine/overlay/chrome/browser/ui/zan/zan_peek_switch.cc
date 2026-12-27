#include "chrome/browser/ui/zan/zan_peek_switch.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/task/bind_post_task.h"
#include "chrome/browser/ui/zan/zan_drm_tab_helper.h"
#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/image/image_skia_rep.h"
#include "ui/views/controls/image_view.h"

namespace zan {

namespace {

constexpr base::TimeDelta kPictureTimeout = base::Milliseconds(200);

// Runs its callback with what was taken as the last picture lets go of it.
class Taking : public base::RefCounted<Taking> {
 public:
  explicit Taking(base::OnceCallback<void(PeekPictures)> taken)
      : taken_(std::move(taken)) {}

  void Take(size_t i, content::WebContents* page) {
    content::RenderWidgetHostView* view =
        page ? page->GetRenderWidgetHostView() : nullptr;
    if (!view || !view->IsSurfaceAvailableForCopy() ||
        view->GetViewBounds().IsEmpty()) {
      return;
    }
    view->CopyFromSurface(
        gfx::Rect(), gfx::Size(), kPictureTimeout,
        base::BindPostTaskToCurrentDefault(base::BindOnce(
            &Taking::OnTaken, base::WrapRefCounted(this), i,
            view->GetViewBounds().width())));
  }

 private:
  friend class base::RefCounted<Taking>;
  ~Taking() { std::move(taken_).Run(std::move(pictures_)); }

  void OnTaken(size_t i, int width,
               const content::CopyFromSurfaceResult& result) {
    if (result.has_value() && !result->bitmap.drawsNothing()) {
      pictures_.at(i) = gfx::ImageSkia(gfx::ImageSkiaRep(
          result->bitmap, static_cast<float>(result->bitmap.width()) / width));
    }
  }

  base::OnceCallback<void(PeekPictures)> taken_;
  PeekPictures pictures_;
};

// (a copy that shares them: image_reps() is a copy itself)
SkBitmap PixelsOf(const gfx::ImageSkia& picture) {
  return picture.isNull() ? SkBitmap()
                          : picture.image_reps().front().GetBitmap();
}

bool Readable(const SkBitmap& pixels) {
  return !pixels.drawsNothing() && pixels.colorType() == kN32_SkColorType;
}
// How light a page `width` wide is at a point. (Raw: getColor() converts.)
auto LightOf(const SkBitmap& pixels, int width) {
  const float scale = static_cast<float>(pixels.width()) / width;
  return [pixels, scale](int x, int y) -> int {
    const uint32_t pixel = *pixels.getAddr32(
        (std::min)(static_cast<int>(x * scale), pixels.width() - 1),
        (std::min)(static_cast<int>(y * scale), pixels.height() - 1));
    return (pixel >> 8) & 0xFF;  // (green, whichever end red is at)
  };
}

}  // namespace

bool InDrmContainer(content::WebContents* page) {
  const auto* drm = page ? ZanDrmTabHelper::FromWebContents(page) : nullptr;
  return drm && (drm->snapshot().in_container || drm->snapshot().activating);
}

void TakePeekPictures(content::WebContents* peek,
                      content::WebContents* behind,
                      base::OnceCallback<void(PeekPictures)> taken) {
  // (never run in this call, even with nothing to take)
  auto taking = base::MakeRefCounted<Taking>(
      base::BindPostTaskToCurrentDefault(std::move(taken)));
  if (!InDrmContainer(peek) && !InDrmContainer(behind)) {
    taking->Take(0, peek);
    taking->Take(1, behind);
  }
}

PeekPictureView::PeekPictureView() {
  SetPaintToLayer(ui::LAYER_SOLID_COLOR);
  layer()->SetFillsBoundsOpaquely(false);
  layer()->SetMasksToBounds(true);
  SetCanProcessEventsWithinSubtree(false);
  image_ = AddImage();
  next_ = AddImage();
}

PeekPictureView::~PeekPictureView() = default;

views::ImageView* PeekPictureView::AddImage() {
  auto* image = AddChildView(std::make_unique<views::ImageView>());
  image->SetPaintToLayer();
  image->layer()->SetFillsBoundsOpaquely(false);
  return image;
}

void PeekPictureView::SetPicture(const gfx::ImageSkia& picture) {
  image_->SetImage(ui::ImageModel::FromImageSkia(picture));
  image_->SetBoundsRect(gfx::Rect(picture.size()));
  // (its left edge: what a page lies on, mostly)
  const SkBitmap pixels = PixelsOf(picture);
  layer()->AsSolidColor()->SetColor(
      pixels.drawsNothing() ? SkColors::kTransparent
                            : pixels.getColor4f(0, pixels.height() / 2));
  margin_ = Readable(pixels)
                ? peek_motion::LeftMargin(LightOf(pixels, picture.width()),
                                          picture.width(), picture.height())
                : 0;
  SetNext({});
}

void PeekPictureView::SetNext(const gfx::ImageSkia& picture) {
  next_->SetImage(ui::ImageModel::FromImageSkia(picture));
  next_->SetBoundsRect(gfx::Rect(picture.size()));
  next_->layer()->SetOpacity(0);
  const gfx::ImageSkia old = image_->GetImage();
  place_ = (picture.width() - old.width()) / 2;
  const SkBitmap from = PixelsOf(old), to = PixelsOf(picture);
  if (!Readable(from) || !Readable(to)) {
    return;
  }
  const int height = (std::min)(old.height(), picture.height());
  const auto a = LightOf(from, old.width());
  const auto b = LightOf(to, picture.width());
  place_ = old.width() <= picture.width()
               ? peek_motion::PlaceInWider(a, old.width(), b, picture.width(),
                                           height)
               : -peek_motion::PlaceInWider(b, picture.width(), a, old.width(),
                                            height);
}

void PeekPictureView::Place(double move, double next, int width) {
  const double seen = next_->size().IsEmpty() ? 0 : next;
  const auto at = peek_motion::PlacePictures(
      move, seen, peek_motion::GuessPlace(image_->width(), width, margin_),
      place_);
  image_->layer()->SetTransform(
      gfx::Transform::MakeTranslation(static_cast<float>(at.old_x), 0));
  next_->layer()->SetTransform(
      gfx::Transform::MakeTranslation(static_cast<float>(at.next_x), 0));
  next_->layer()->SetOpacity(static_cast<float>(seen));
  // (whole under the next one till that hides it: neither pales on the way)
  image_->layer()->SetOpacity(seen < 1 ? 1 : 0);
}

BEGIN_METADATA(PeekPictureView)
END_METADATA

PeekPagesDrawn::PeekPagesDrawn(content::WebContents* a,
                               content::WebContents* b) {
  for (content::WebContents* page : {a, b}) {
    if (page && page->GetPrimaryMainFrame()->IsRenderFrameLive()) {
      ++waiting_;
      page->GetPrimaryMainFrame()->InsertVisualStateCallback(base::BindOnce(
          &PeekPagesDrawn::OnDrawn, weak_factory_.GetWeakPtr()));
    }
  }
}

PeekPagesDrawn::~PeekPagesDrawn() = default;

PeekClock::PeekClock(ui::Compositor* compositor,
                     base::RepeatingCallback<void(double)> step)
    : compositor_(compositor), step_(std::move(step)) {
  compositor_->AddAnimationObserver(this);
}

PeekClock::~PeekClock() {
  if (compositor_) {
    compositor_->RemoveAnimationObserver(this);
  }
}

void PeekClock::OnAnimationStep(base::TimeTicks timestamp) {
  if (!last_.is_null()) {
    now_ += std::clamp((timestamp - last_).InMillisecondsF(), 0.0,
                       peek_motion::kSwitchStepMs);
  }
  last_ = timestamp;
  auto step = step_;  // (it may destroy this)
  step.Run(now_);
}

void PeekClock::OnCompositingShuttingDown(ui::Compositor* compositor) {
  compositor_->RemoveAnimationObserver(this);
  compositor_ = nullptr;
  auto step = step_;
  step.Run(1e9);
}

}  // namespace zan
