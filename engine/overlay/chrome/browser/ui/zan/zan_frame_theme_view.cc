#include "chrome/browser/ui/zan/zan_frame_theme_view.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "base/no_destructor.h"
#include "build/build_config.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
#include "cc/paint/paint_image.h"
#include "cc/paint/paint_shader.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkMatrix.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkTileMode.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

// Converts a premultiplied 0xAARRGGBB pixel buffer (BGRA byte order on
// little-endian hosts) into an immutable SkBitmap via SkPixmap::writePixels
// (zero raw-pointer indexing, zero private Skia APIs).
cc::PaintImage BuildPaintImageFromPremulArgb(
    const std::vector<uint32_t>& argb_pixels,
    int width,
    int height) {
  const SkImageInfo info = SkImageInfo::Make(
      width, height, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
  SkBitmap bitmap;
  bitmap.allocPixels(info);
  bitmap.writePixels(
      SkPixmap(info, argb_pixels.data(),
               static_cast<size_t>(width) * sizeof(uint32_t)),
      0, 0);
  bitmap.setImmutable();
  return cc::PaintImage::CreateFromBitmap(std::move(bitmap));
}

// Process-wide cache for immutable gradient and grain PaintImages.
// Keeps a 4-slot LRU for custom gradients so multi-window setups with distinct
// Space themes do not thrash; grain tiles are generated once lazily.
class FrameThemeImageCache {
 public:
  static FrameThemeImageCache& Get() {
    static base::NoDestructor<FrameThemeImageCache> cache;
    return *cache;
  }

  const cc::PaintImage& GetPaperGradient(bool dark) {
    cc::PaintImage& slot = dark ? paper_grad_dark_ : paper_grad_light_;
    if (!slot) {
      FrameThemeSpec spec;
      spec.paper = true;
      spec.dark = dark;
      slot = BuildPaintImageFromPremulArgb(
          RenderFrameThemeGradientArgb(spec, kFrameThemeGradientWidth,
                                       kFrameThemeGradientHeight),
          kFrameThemeGradientWidth, kFrameThemeGradientHeight);
    }
    return slot;
  }

  const cc::PaintImage& GetCustomGradient(const FrameThemeSpec& spec) {
    size_t lru_idx = 0;
    for (size_t i = 0; i < custom_grads_.size(); ++i) {
      auto& entry = custom_grads_[i];
      if (entry.image && entry.stop_count == spec.stop_count &&
          entry.stops == spec.stops) {
        entry.stamp = ++lru_clock_;
        return entry.image;
      }
      if (!entry.image || entry.stamp < custom_grads_[lru_idx].stamp) {
        lru_idx = i;
      }
    }
    auto& victim = custom_grads_[lru_idx];
    victim.stops = spec.stops;
    victim.stop_count = spec.stop_count;
    victim.stamp = ++lru_clock_;
    victim.image = BuildPaintImageFromPremulArgb(
        RenderFrameThemeGradientArgb(spec, kFrameThemeGradientWidth,
                                     kFrameThemeGradientHeight),
        kFrameThemeGradientWidth, kFrameThemeGradientHeight);
    return victim.image;
  }

  const cc::PaintImage& GetPaperGrain() {
    if (!paper_grain_) {
      paper_grain_ = BuildPaintImageFromPremulArgb(
          GeneratePaperGrainTileArgb(), kPaperGrainPixels, kPaperGrainPixels);
    }
    return paper_grain_;
  }

  const cc::PaintImage& GetCustomGrain() {
    if (!custom_grain_) {
      custom_grain_ = BuildPaintImageFromPremulArgb(
          GenerateCustomGrainTileArgb(), kCustomGrainPixels,
          kCustomGrainPixels);
    }
    return custom_grain_;
  }

 private:
  struct CustomGradSlot {
    std::array<uint32_t, kMaxFrameThemeStops> stops{};
    uint8_t stop_count = 0;
    uint64_t stamp = 0;
    cc::PaintImage image;
  };

  cc::PaintImage paper_grad_light_;
  cc::PaintImage paper_grad_dark_;
  std::array<CustomGradSlot, 4> custom_grads_{};
  uint64_t lru_clock_ = 0;
  cc::PaintImage paper_grain_;
  cc::PaintImage custom_grain_;
};

class ZanFrameThemeBackground : public views::Background {
 public:
  explicit ZanFrameThemeBackground(const FrameThemeSpec& spec) : spec_(spec) {}
  ZanFrameThemeBackground(const ZanFrameThemeBackground&) = delete;
  ZanFrameThemeBackground& operator=(const ZanFrameThemeBackground&) = delete;
  ~ZanFrameThemeBackground() override = default;

  void Paint(gfx::Canvas* canvas, views::View* view) const override {
    if (!canvas || !view) {
      return;
    }
    gfx::Point origin;
    gfx::Size win_size;
    GetViewWindowCoordinates(view, &origin, &win_size);
    PaintZanFrameTheme(canvas, spec_, origin, win_size, view->GetLocalBounds());
  }

 private:
  FrameThemeSpec spec_;
};

}  // namespace

void GetViewWindowCoordinates(const views::View* view,
                              gfx::Point* out_origin_in_window,
                              gfx::Size* out_window_size) {
  if (!view) {
    *out_origin_in_window = gfx::Point();
    *out_window_size = gfx::Size();
    return;
  }
  const views::Widget* widget = view->GetWidget();
  const views::View* root = widget ? widget->GetRootView() : nullptr;
  if (!root || root->size().IsEmpty()) {
    *out_origin_in_window = gfx::Point();
    *out_window_size = view->size();
    return;
  }
  gfx::Point origin;
  // Textures are rasterized once and then moved by the compositor. Sample
  // their resting position, never a transient slide transform on any layer.
  for (const views::View* cur = view; cur != root; cur = cur->parent()) {
    if (!cur->parent()) {
      // The view can be detached from the root during widget teardown.
      *out_origin_in_window = gfx::Point();
      *out_window_size = view->size();
      return;
    }
    origin.Offset(cur->GetMirroredX(), cur->y());
  }
  *out_origin_in_window = origin;
  *out_window_size = root->size();
}

void PaintZanFrameTheme(gfx::Canvas* canvas,
                        const FrameThemeSpec& spec,
                        const gfx::Point& origin_in_window,
                        const gfx::Size& window_size,
                        const gfx::Rect& paint_rect) {
  if (!canvas || paint_rect.IsEmpty()) {
    return;
  }
  cc::PaintCanvas* sk_canvas = canvas->sk_canvas();
  const SkRect dst_rect = SkRect::MakeXYWH(
      static_cast<SkScalar>(paint_rect.x()),
      static_cast<SkScalar>(paint_rect.y()),
      static_cast<SkScalar>(paint_rect.width()),
      static_cast<SkScalar>(paint_rect.height()));

#if BUILDFLAG(IS_WIN)
  constexpr bool kIsWindowsFrameTheme = true;
#else
  constexpr bool kIsWindowsFrameTheme = false;
#endif

  const float win_w = static_cast<float>(
      std::max(1, window_size.width() > 0 ? window_size.width()
                                          : paint_rect.width()));
  const float win_h = static_cast<float>(
      std::max(1, window_size.height() > 0 ? window_size.height()
                                           : paint_rect.height()));

  // Keep normal frame/sidebar filtering unchanged at kLow; enable kMedium
  // only for forced-opaque translucent fallback surfaces (compact topbar and
  // its bottom cutouts) to smooth gradient/grain sampling over web content.
  const cc::PaintFlags::FilterQuality filter_quality =
      spec.translucent_surface_fallback
          ? cc::PaintFlags::FilterQuality::kMedium
          : cc::PaintFlags::FilterQuality::kLow;

  FrameThemeImageCache& cache = FrameThemeImageCache::Get();
  const auto paint_light_paper_overlay = [&](float overlay_alpha) {
    if (overlay_alpha <= 0.0f) {
      return;
    }
    SkMatrix grad_matrix;
    grad_matrix.setScaleTranslate(
        win_w / static_cast<float>(kFrameThemeGradientWidth),
        win_h / static_cast<float>(kFrameThemeGradientHeight),
        static_cast<float>(-origin_in_window.x()),
        static_cast<float>(-origin_in_window.y()));
    cc::PaintFlags flags;
    flags.setStyle(cc::PaintFlags::kFill_Style);
    flags.setFilterQuality(filter_quality);
    flags.setAlphaf(overlay_alpha);
    flags.setShader(cc::PaintShader::MakeImage(
        cache.GetPaperGradient(false), SkTileMode::kClamp, SkTileMode::kClamp,
        &grad_matrix));
    sk_canvas->drawRect(dst_rect, flags);
  };

  // Translucent Paper lets the native OS backdrop shine through: clear on
  // macOS light vibrancy, subtle Paper gradient tint on Windows 11 light
  // Acrylic (preventing dark-wallpaper 8px top seam and warm-to-cold dock
  // jump), and 40% black scrim in dark mode (matching Zen).
  if (spec.IsTranslucent() && spec.paper) {
    switch (ResolveTranslucentPaperPaintMode(spec.dark, kIsWindowsFrameTheme)) {
      case TranslucentPaperPaintMode::kClear:
        return;
      case TranslucentPaperPaintMode::kDarkScrim: {
        cc::PaintFlags flags;
        flags.setStyle(cc::PaintFlags::kFill_Style);
        flags.setColor(static_cast<SkColor>(kDarkPaperTranslucentScrimArgb));
        sk_canvas->drawRect(dst_rect, flags);
        return;
      }
      case TranslucentPaperPaintMode::kPaperGradient:
        paint_light_paper_overlay(static_cast<float>(
            ResolveTranslucentPaperOverlayAlpha(spec, kIsWindowsFrameTheme)));
        return;
    }
  }

  // Forced-opaque fallback for surfaces converted from translucent Acrylic
  // (e.g. ZanCompactTopbarView floating over web ContentsWebView without
  // reflow): because the bar must stay strictly opaque
  // (alpha == 1.0) and cannot pass through live desktop DWM Acrylic directly,
  // lay down a neutral Win11 frosted backdrop base first, then apply the same
  // 0.35 light Paper tint / 40% dark scrim as the sidebar with no coarse
  // Paper grain.
  if (!spec.IsTranslucent() && spec.translucent_surface_fallback) {
    cc::PaintFlags backdrop;
    backdrop.setStyle(cc::PaintFlags::kFill_Style);
    backdrop.setColor(
        static_cast<SkColor>(ResolveForcedOpaqueBackdropBaseArgb(spec.dark)));
    sk_canvas->drawRect(dst_rect, backdrop);
    if (spec.paper) {
      switch (
          ResolveTranslucentPaperPaintMode(spec.dark, kIsWindowsFrameTheme)) {
        case TranslucentPaperPaintMode::kClear:
          break;
        case TranslucentPaperPaintMode::kDarkScrim: {
          cc::PaintFlags flags;
          flags.setStyle(cc::PaintFlags::kFill_Style);
          flags.setColor(static_cast<SkColor>(kDarkPaperTranslucentScrimArgb));
          sk_canvas->drawRect(dst_rect, flags);
          break;
        }
        case TranslucentPaperPaintMode::kPaperGradient:
          paint_light_paper_overlay(static_cast<float>(
              ResolveForcedOpaquePaperOverlayAlpha(spec, kIsWindowsFrameTheme)));
          break;
      }
      return;
    }
  }

  const float base_alpha =
      (spec.IsTranslucent() || spec.translucent_surface_fallback)
          ? static_cast<float>(Clamp01(spec.alpha))
          : 1.0f;

  // 1. Base gradient or solid fill in full-window coordinates.
  if (base_alpha > 0.0f) {
    if (spec.HasGradient()) {
      const cc::PaintImage& grad_img =
          spec.paper ? cache.GetPaperGradient(spec.dark)
                     : cache.GetCustomGradient(spec);
      SkMatrix grad_matrix;
      grad_matrix.setScaleTranslate(
          win_w / static_cast<float>(kFrameThemeGradientWidth),
          win_h / static_cast<float>(kFrameThemeGradientHeight),
          static_cast<float>(-origin_in_window.x()),
          static_cast<float>(-origin_in_window.y()));
      cc::PaintFlags flags;
      flags.setStyle(cc::PaintFlags::kFill_Style);
      flags.setFilterQuality(filter_quality);
      if (base_alpha < 1.0f) {
        flags.setAlphaf(base_alpha);
      }
      flags.setShader(cc::PaintShader::MakeImage(
          grad_img, SkTileMode::kClamp, SkTileMode::kClamp, &grad_matrix));
      sk_canvas->drawRect(dst_rect, flags);
    } else {
      cc::PaintFlags flags;
      flags.setStyle(cc::PaintFlags::kFill_Style);
      flags.setColor(static_cast<SkColor>(spec.solid_argb));
      if (base_alpha < 1.0f) {
        flags.setAlphaf(base_alpha);
      }
      sk_canvas->drawRect(dst_rect, flags);
    }
  }

  // 2. Phase-aligned repeating grain texture in full-window coordinates.
  if (spec.paper && ShouldPaintPaperGrain(spec)) {
    const float scale =
        static_cast<float>(kPaperGrainTileDip / kPaperGrainPixels);
    SkMatrix grain_matrix;
    grain_matrix.setScaleTranslate(scale, scale,
                                   static_cast<float>(-origin_in_window.x()),
                                   static_cast<float>(-origin_in_window.y()));
    cc::PaintFlags grain_flags;
    grain_flags.setStyle(cc::PaintFlags::kFill_Style);
    grain_flags.setFilterQuality(filter_quality);
    grain_flags.setShader(cc::PaintShader::MakeImage(
        cache.GetPaperGrain(), SkTileMode::kRepeat, SkTileMode::kRepeat,
        &grain_matrix));
    sk_canvas->drawRect(dst_rect, grain_flags);
  } else if (spec.HasCustomGrain()) {
    const float scale =
        static_cast<float>(kCustomGrainTileDip / kCustomGrainPixels);
    SkMatrix grain_matrix;
    grain_matrix.setScaleTranslate(scale, scale,
                                   static_cast<float>(-origin_in_window.x()),
                                   static_cast<float>(-origin_in_window.y()));
    cc::PaintFlags grain_flags;
    grain_flags.setStyle(cc::PaintFlags::kFill_Style);
    grain_flags.setFilterQuality(filter_quality);
    grain_flags.setAlphaf(
        static_cast<float>(Clamp01(spec.grain) * kCustomGrainMaxAlpha));
    grain_flags.setShader(cc::PaintShader::MakeImage(
        cache.GetCustomGrain(), SkTileMode::kRepeat, SkTileMode::kRepeat,
        &grain_matrix));
    sk_canvas->drawRect(dst_rect, grain_flags);
  }

  // 3. Crossfade the Paper overlay during light Space<->Paper swipes so
  //    crossing 0.999 / 0.001 has no jump:
  //    - Translucent frame on Windows: subtle Paper gradient tint (0.35 * pa).
  //    - Forced-opaque translucent fallback (ZanCompactTopbarView / cutout):
  //      same smooth 0.35 * pa Paper gradient tint over the opaque backdrop
  //      base without Paper grain.
  //    - Explicitly opaque surfaces: full Paper gradient + grain over the
  //      100%-opaque base fill.
  if (spec.IsTranslucent()) {
    if constexpr (kIsWindowsFrameTheme) {
      const double overlay_alpha =
          ResolveTranslucentPaperOverlayAlpha(spec, kIsWindowsFrameTheme);
      if (overlay_alpha > 0.0) {
        paint_light_paper_overlay(static_cast<float>(overlay_alpha));
      }
    }
  } else if (spec.translucent_surface_fallback) {
    if constexpr (kIsWindowsFrameTheme) {
      const double overlay_alpha =
          ResolveForcedOpaquePaperOverlayAlpha(spec, kIsWindowsFrameTheme);
      if (overlay_alpha > 0.0) {
        paint_light_paper_overlay(static_cast<float>(overlay_alpha));
      }
    }
  } else if (const double opaque_paper_alpha =
                 ResolveOpaquePaperOverlayAlpha(spec);
             opaque_paper_alpha > 0.0) {
    const float pa = static_cast<float>(opaque_paper_alpha);
    paint_light_paper_overlay(pa);
    if (ShouldPaintPaperGrain(spec)) {
      const float scale =
          static_cast<float>(kPaperGrainTileDip / kPaperGrainPixels);
      SkMatrix grain_matrix;
      grain_matrix.setScaleTranslate(scale, scale,
                                     static_cast<float>(-origin_in_window.x()),
                                     static_cast<float>(-origin_in_window.y()));
      cc::PaintFlags grain_flags;
      grain_flags.setStyle(cc::PaintFlags::kFill_Style);
      grain_flags.setFilterQuality(filter_quality);
      grain_flags.setAlphaf(pa);
      grain_flags.setShader(cc::PaintShader::MakeImage(
          cache.GetPaperGrain(), SkTileMode::kRepeat, SkTileMode::kRepeat,
          &grain_matrix));
      sk_canvas->drawRect(dst_rect, grain_flags);
    }
  }
}

std::unique_ptr<views::Background> CreateZanFrameThemeBackground(
    const FrameThemeSpec& spec) {
  return std::make_unique<ZanFrameThemeBackground>(spec);
}

ZanFrameBackdropView::ZanFrameBackdropView() {
  SetPaintToLayer(ui::LAYER_TEXTURED);
  layer()->SetFillsBoundsOpaquely(true);
  SetCanProcessEventsWithinSubtree(false);
  SetVisible(false);
  GetViewAccessibility().SetIsInvisible(true);
}

ZanFrameBackdropView::~ZanFrameBackdropView() = default;

void ZanFrameBackdropView::AddedToWidget() {
  SyncParentObservation();
  SchedulePaintIfGeometryChanged();
}

void ZanFrameBackdropView::RemovedFromWidget() {
  parent_observation_.Reset();
}

void ZanFrameBackdropView::ViewHierarchyChanged(
    const views::ViewHierarchyChangedDetails& details) {
  if (details.child == this) {
    SyncParentObservation();
  }
}

void ZanFrameBackdropView::OnViewBoundsChanged(views::View* observed_view) {
  if (parent_observation_.IsObservingSource(observed_view)) {
    SchedulePaintIfGeometryChanged();
  }
}

void ZanFrameBackdropView::OnViewIsDeleting(views::View* observed_view) {
  if (parent_observation_.IsObservingSource(observed_view)) {
    parent_observation_.Reset();
  }
}

void ZanFrameBackdropView::SyncParentObservation() {
  views::View* current_parent = parent();
  if (parent_observation_.GetSource() == current_parent) {
    return;
  }
  parent_observation_.Reset();
  if (current_parent) {
    parent_observation_.Observe(current_parent);
  }
}

void ZanFrameBackdropView::SetTheme(const FrameThemeSpec& spec) {
  if (theme_ == spec) {
    return;
  }
  theme_ = spec;
  if (layer()) {
    layer()->SetFillsBoundsOpaquely(!spec.IsTranslucent());
  }
  has_painted_ = false;
  if (GetVisible()) {
    SchedulePaint();
  }
}

void ZanFrameBackdropView::SetRoundedCorners(
    const gfx::RoundedCornersF& corners) {
  const float ul = corners.upper_left();
  const float ur = corners.upper_right();
  const float lr = corners.lower_right();
  const float ll = corners.lower_left();
  const bool continuous = corners.continuous();
  if (corner_ul_ == ul && corner_ur_ == ur && corner_lr_ == lr &&
      corner_ll_ == ll && corners_continuous_ == continuous) {
    return;
  }
  corner_ul_ = ul;
  corner_ur_ = ur;
  corner_lr_ = lr;
  corner_ll_ = ll;
  corners_continuous_ = continuous;
  if (layer()) {
    layer()->SetRoundedCornerRadius(corners);
    layer()->SetIsFastRoundedCorner(ul > 0.0f || ur > 0.0f || lr > 0.0f ||
                                    ll > 0.0f);
  }
}

void ZanFrameBackdropView::SchedulePaintIfGeometryChanged() {
  if (!GetVisible() || !theme_.IsTextured()) {
    return;
  }
  gfx::Point origin;
  gfx::Size win_size;
  GetViewWindowCoordinates(this, &origin, &win_size);
  const FrameThemePaintGeometry current{
      origin.x(), origin.y(), win_size.width(), win_size.height()};
  const FrameThemePaintGeometry last{
      last_paint_origin_.x(), last_paint_origin_.y(),
      last_paint_window_size_.width(), last_paint_window_size_.height()};
  if (ShouldRepaintTexturedFrameSurface(GetVisible(), theme_.IsTextured(),
                                        has_painted_, current, last)) {
    SchedulePaint();
  }
}

void ZanFrameBackdropView::OnPaint(gfx::Canvas* canvas) {
  if (!canvas || width() <= 0 || height() <= 0) {
    return;
  }
  gfx::Point origin;
  gfx::Size win_size;
  GetViewWindowCoordinates(this, &origin, &win_size);
  last_paint_origin_ = origin;
  last_paint_window_size_ = win_size;
  has_painted_ = true;
  PaintZanFrameTheme(canvas, theme_, origin, win_size, GetLocalBounds());
}

void ZanFrameBackdropView::OnBoundsChanged(
    const gfx::Rect& /*previous_bounds*/) {
  SchedulePaintIfGeometryChanged();
}

BEGIN_METADATA(ZanFrameBackdropView)
END_METADATA

}  // namespace zan
