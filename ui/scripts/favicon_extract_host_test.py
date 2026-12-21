#!/usr/bin/env python3
"""Offline C++20 regression test for Retina/HiDPI favicon extraction & Lanczos3 downscaling."""
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced

TAB_META = (ZAN_DIR / "zan_tab_meta.cc").read_text(encoding="utf-8")

EXTRACT_FN = extract_braced(TAB_META, "SkBitmap ExtractBestFaviconBitmap(const gfx::Image& image)")
RESIZE_FN = extract_braced(TAB_META, "SkBitmap ResizeFaviconBitmapForPush(const SkBitmap& bitmap)")
PUSH_FN = extract_braced(TAB_META, "bool PushFaviconBitmapIfChanged(")

assert "RESIZE_BOX" not in PUSH_FN, "PushFaviconBitmapIfChanged must not use RESIZE_BOX"
assert "RESIZE_LANCZOS3" in PUSH_FN, "PushFaviconBitmapIfChanged must use RESIZE_LANCZOS3"

HARNESS = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <set>
#include <vector>

#include "chrome/browser/ui/zan/zan_favicon_policy.h"

class SkBitmap {
 public:
  SkBitmap() = default;
  SkBitmap(int w, int h, uint32_t tag = 0) : w_(w), h_(h), tag_(tag) {}
  bool drawsNothing() const { return w_ <= 0 || h_ <= 0; }
  bool isNull() const { return drawsNothing(); }
  int width() const { return w_; }
  int height() const { return h_; }
  uint32_t tag() const { return tag_; }

 private:
  int w_ = 0;
  int h_ = 0;
  uint32_t tag_ = 0;
};

namespace skia {
struct ImageOperations {
  enum ResizeMethod {
    RESIZE_GOOD,
    RESIZE_BETTER,
    RESIZE_BEST,
    RESIZE_BOX,
    RESIZE_HAMMING1,
    RESIZE_LANCZOS3,
  };
  static int resize_calls;
  static ResizeMethod last_method;
  static SkBitmap Resize(const SkBitmap& src, ResizeMethod method, int w, int h) {
    ++resize_calls;
    last_method = method;
    return SkBitmap(w, h, src.tag());
  }
};
int ImageOperations::resize_calls = 0;
ImageOperations::ResizeMethod ImageOperations::last_method = ImageOperations::RESIZE_GOOD;
}  // namespace skia

namespace ui {
std::vector<float> g_supported_scales = {1.0f, 2.0f};
}  // namespace ui

namespace gfx {

class ImageSkiaRep {
 public:
  ImageSkiaRep() = default;
  ImageSkiaRep(const SkBitmap& bmp, float scale) : bmp_(bmp), scale_(scale) {}
  bool is_null() const { return bmp_.drawsNothing(); }
  const SkBitmap& GetBitmap() const { return bmp_; }
  float scale() const { return scale_; }

 private:
  SkBitmap bmp_;
  float scale_ = 0.0f;
};

// Mirrors Chromium M159 ui/gfx/image/image_generic.cc PNGImageSource::GetImageForScale:
// returns exact scale match; else highest available scale if all < requested;
// else smallest available scale > requested. Never upscales a 1x bitmap.
class PNGImageSource {
 public:
  void AddRep(const ImageSkiaRep& rep) { reps_.insert(rep); }

  ImageSkiaRep GetImageForScale(float scale) const {
    if (reps_.empty()) return ImageSkiaRep();
    const ImageSkiaRep* rep = nullptr;
    for (const auto& r : reps_) {
      if (r.scale() == scale) return r;
      if (!rep || rep->scale() < r.scale()) rep = &r;
      if (rep->scale() >= scale) break;
    }
    return rep ? *rep : ImageSkiaRep();
  }

 private:
  struct Compare {
    bool operator()(const ImageSkiaRep& a, const ImageSkiaRep& b) const {
      return a.scale() < b.scale();
    }
  };
  std::set<ImageSkiaRep, Compare> reps_;
};

// Mirrors Chromium M159 ui/gfx/image/image_skia.cc ImageSkiaStorage:
// lazy source starts with an empty image_reps_ vector until materialized via
// EnsureRepsForSupportedScales().
class ImageSkia {
 public:
  ImageSkia() = default;

  explicit ImageSkia(std::shared_ptr<PNGImageSource> source)
      : storage_(std::make_shared<Storage>()) {
    storage_->source = std::move(source);
  }

  explicit ImageSkia(std::vector<ImageSkiaRep> eager_reps)
      : storage_(std::make_shared<Storage>()) {
    storage_->reps = std::move(eager_reps);
  }

  bool isNull() const { return !storage_; }

  std::vector<ImageSkiaRep> image_reps() const {
    if (!storage_) return {};
    return storage_->reps;
  }

  void EnsureRepsForSupportedScales() const {
    if (!storage_ || !storage_->source) return;
    for (float scale : ui::g_supported_scales) {
      ImageSkiaRep rep = storage_->source->GetImageForScale(scale);
      if (rep.is_null()) continue;
      bool exists = false;
      for (const auto& existing : storage_->reps) {
        if (existing.scale() == rep.scale()) {
          exists = true;
          break;
        }
      }
      if (!exists) storage_->reps.push_back(rep);
    }
  }

  // Mirrors ImageSkiaStorage::FindRepresentation rescaling when called for a
  // scale outside ui::g_supported_scales (must never be hit by our extractor).
  ImageSkiaRep GetRepresentation(float scale) const {
    if (!storage_) return ImageSkiaRep();
    bool supported = false;
    for (float s : ui::g_supported_scales) {
      if (s == scale) {
        supported = true;
        break;
      }
    }
    if (!supported) {
      upscale_triggered = true;
    }
    EnsureRepsForSupportedScales();
    for (const auto& r : storage_->reps) {
      if (r.scale() == scale) return r;
    }
    return storage_->reps.empty() ? ImageSkiaRep() : storage_->reps.front();
  }

  static bool upscale_triggered;

 private:
  struct Storage {
    std::shared_ptr<PNGImageSource> source;
    std::vector<ImageSkiaRep> reps;
  };
  std::shared_ptr<Storage> storage_;
};

bool ImageSkia::upscale_triggered = false;

class Image {
 public:
  Image() = default;
  Image(ImageSkia skia, SkBitmap bitmap_1x)
      : skia_(std::move(skia)), bitmap_1x_(bitmap_1x), empty_(false) {}

  bool IsEmpty() const { return empty_; }
  ImageSkia AsImageSkia() const { return empty_ ? ImageSkia() : skia_; }
  SkBitmap AsBitmap() const { return empty_ ? SkBitmap() : bitmap_1x_; }

 private:
  ImageSkia skia_;
  SkBitmap bitmap_1x_;
  bool empty_ = true;
};

}  // namespace gfx

namespace zan {
""" + EXTRACT_FN + "\n\n" + RESIZE_FN + r"""
}  // namespace zan

int main() {
  // 1. Lazy PNGImageSource with 1x (16x16) + 2x (32x32) on HiDPI ({1x, 2x}):
  //    Before the fix, image_reps() was empty so ExtractBestFaviconBitmap fell
  //    back to image.AsBitmap() (16x16). With EnsureRepsForSupportedScales(),
  //    it must materialize and return the native 2x 32x32 bitmap.
  {
    ui::g_supported_scales = {1.0f, 2.0f};
    gfx::ImageSkia::upscale_triggered = false;
    auto src = std::make_shared<gfx::PNGImageSource>();
    src->AddRep(gfx::ImageSkiaRep(SkBitmap(16, 16, 0x11u), 1.0f));
    src->AddRep(gfx::ImageSkiaRep(SkBitmap(32, 32, 0x22u), 2.0f));
    gfx::ImageSkia skia(src);
    assert(skia.image_reps().empty());  // Lazy PNGImageSource starts unmaterialized.
    gfx::Image img(skia, SkBitmap(16, 16, 0x11u));

    SkBitmap got = zan::ExtractBestFaviconBitmap(img);
    assert(got.width() == 32 && got.height() == 32);
    assert(got.tag() == 0x22u);
    assert(!gfx::ImageSkia::upscale_triggered);
  }

  // 2. Lazy PNGImageSource with ONLY 1x (16x16) on HiDPI ({1x, 2x}):
  //    Must keep native 16x16 without upscaling to blurry 32x32.
  {
    ui::g_supported_scales = {1.0f, 2.0f};
    gfx::ImageSkia::upscale_triggered = false;
    skia::ImageOperations::resize_calls = 0;
    auto src = std::make_shared<gfx::PNGImageSource>();
    src->AddRep(gfx::ImageSkiaRep(SkBitmap(16, 16, 0x11u), 1.0f));
    gfx::Image img(gfx::ImageSkia(src), SkBitmap(16, 16, 0x11u));

    SkBitmap got = zan::ExtractBestFaviconBitmap(img);
    assert(got.width() == 16 && got.height() == 16);
    assert(got.tag() == 0x11u);
    assert(!gfx::ImageSkia::upscale_triggered);
    assert(skia::ImageOperations::resize_calls == 0);
  }

  // 3. Lazy PNGImageSource on 1x-only environment ({1x}):
  //    Must never trigger an unsupported-scale upscale.
  {
    ui::g_supported_scales = {1.0f};
    gfx::ImageSkia::upscale_triggered = false;
    auto src = std::make_shared<gfx::PNGImageSource>();
    src->AddRep(gfx::ImageSkiaRep(SkBitmap(16, 16, 0x11u), 1.0f));
    gfx::Image img(gfx::ImageSkia(src), SkBitmap(16, 16, 0x11u));

    SkBitmap got = zan::ExtractBestFaviconBitmap(img);
    assert(got.width() == 16 && got.height() == 16);
    assert(!gfx::ImageSkia::upscale_triggered);
  }

  // 4. Eager multi-scale ImageSkia (e.g. extension icon ImageLoader):
  //    Picks highest scale 2x (64x64) over 1x (32x32).
  {
    ui::g_supported_scales = {1.0f, 2.0f};
    gfx::ImageSkia skia(std::vector<gfx::ImageSkiaRep>{
        gfx::ImageSkiaRep(SkBitmap(32, 32, 0x32u), 1.0f),
        gfx::ImageSkiaRep(SkBitmap(64, 64, 0x64u), 2.0f),
    });
    gfx::Image img(skia, SkBitmap(32, 32, 0x32u));

    SkBitmap got = zan::ExtractBestFaviconBitmap(img);
    assert(got.width() == 64 && got.height() == 64);
    assert(got.tag() == 0x64u);
  }

  // 5. Empty image returns empty bitmap.
  {
    gfx::Image empty;
    assert(zan::ExtractBestFaviconBitmap(empty).drawsNothing());
  }

  // 6. ResizeFaviconBitmapForPush uses RESIZE_LANCZOS3 for > 64px and skips <= 64px.
  {
    skia::ImageOperations::resize_calls = 0;
    SkBitmap keep = zan::ResizeFaviconBitmapForPush(SkBitmap(32, 32, 0x32u));
    assert(keep.width() == 32 && keep.height() == 32);
    assert(skia::ImageOperations::resize_calls == 0);

    SkBitmap down = zan::ResizeFaviconBitmapForPush(SkBitmap(128, 128, 0x77u));
    assert(down.width() == 64 && down.height() == 64);
    assert(down.tag() == 0x77u);
    assert(skia::ImageOperations::resize_calls == 1);
    assert(skia::ImageOperations::last_method == skia::ImageOperations::RESIZE_LANCZOS3);
  }

  std::cout << "FAVICON_EXTRACT_HOST_TEST_OK\n";
  return 0;
}
"""

if __name__ == "__main__":
    compile_and_run(HARNESS, "favicon_extract_host_test")
