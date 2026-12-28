#pragma once

#include <cassert>
#include <cmath>
#include <limits>

#include "chrome/browser/ui/zan/zan_remote_flow.h"

inline void CheckRemoteFramePlacement() {
  auto near = [](double a, double b) { return std::abs(a - b) < 1e-6; };

  struct Size {
    int w, h;
    int width() const { return w; }
    int height() const { return h; }
  };
  struct Rect {
    int x_, y_, w_, h_;
    Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
    explicit Rect(Size s) : Rect(0, 0, s.w, s.h) {}
    int x() const { return x_; }
    int y() const { return y_; }
    int width() const { return w_; }
    int height() const { return h_; }
    bool operator==(const Rect&) const = default;
  };
  struct FakeLayer {
    Rect bounds{0, 0, 0, 0};
    void SetBounds(Rect value) { bounds = value; }
  } layer;

  zan::RemoteFramePlacement frame;
  const Size drawn{284, 780};
  frame.Sync<Rect>(true, 244, layer);
  frame.Install(Rect(drawn), drawn, Size{244, 780}, layer);
  assert(layer.bounds == Rect(-40, 0, 284, 780));
  frame.Sync<Rect>(true, 208, layer);
  assert(layer.bounds == Rect(-76, 0, 284, 780));
  frame.Sync<Rect>(false, 208, layer);
  assert(layer.bounds == Rect(drawn));

  const Rect crop(8, 10, 120, 600);
  frame.Sync<Rect>(true, 208, layer);
  frame.Install(crop, drawn, Size{208, 780}, layer);
  assert(layer.bounds == crop);
  frame.Sync<Rect>(true, 52, layer);
  assert(layer.bounds == crop);

  // ComputeRemoteFramePixelFit: integer scales 1.0 / 2.0 are identity.
  for (double s : {1.0, 2.0}) {
    const auto full_fit =
        zan::ComputeRemoteFramePixelFit(0, 0, 271, 144, s, false);
    assert(full_fit.IsIdentity() && !full_fit.HasScale() &&
           !full_fit.HasOffset());
    const auto crop_fit =
        zan::ComputeRemoteFramePixelFit(101, 51, 201, 101, s, true);
    assert(crop_fit.IsIdentity() && !crop_fit.HasScale() &&
           !crop_fit.HasOffset());
  }

  // 150% odd width: 271x144 -> 407x216 px (width 406.5 -> 407, height exact).
  {
    const auto fit =
        zan::ComputeRemoteFramePixelFit(0, 0, 271, 144, 1.5, false);
    assert(fit.HasScale() && !fit.HasOffset() && !fit.IsIdentity());
    assert(near(fit.scale_x, 407.0 / (271.0 * 1.5)));
    assert(fit.scale_y == 1.0);
    assert(near(271.0 * fit.scale_x * 1.5, 407.0));
  }

  // 150% odd height: 800x41 -> 1200x62 px (height 61.5 -> 62, width exact).
  {
    const auto fit = zan::ComputeRemoteFramePixelFit(0, 0, 800, 41, 1.5, false);
    assert(fit.HasScale() && !fit.HasOffset());
    assert(fit.scale_x == 1.0);
    assert(near(fit.scale_y, 62.0 / (41.0 * 1.5)));
    assert(near(41.0 * fit.scale_y * 1.5, 62.0));
  }

  // 125%: 269x143 -> 337x179 px.
  {
    const auto fit =
        zan::ComputeRemoteFramePixelFit(0, 0, 269, 143, 1.25, false);
    assert(fit.HasScale() && !fit.HasOffset());
    assert(near(fit.scale_x, 337.0 / (269.0 * 1.25)));
    assert(near(fit.scale_y, 179.0 / (143.0 * 1.25)));
    assert(near(269.0 * fit.scale_x * 1.25, 337.0));
    assert(near(143.0 * fit.scale_y * 1.25, 179.0));
  }

  // 175%: 271x143 -> 475x251 px.
  {
    const auto fit =
        zan::ComputeRemoteFramePixelFit(0, 0, 271, 143, 1.75, false);
    assert(fit.HasScale() && !fit.HasOffset());
    assert(near(fit.scale_x, 475.0 / (271.0 * 1.75)));
    assert(near(fit.scale_y, 251.0 / (143.0 * 1.75)));
    assert(near(271.0 * fit.scale_x * 1.75, 475.0));
    assert(near(143.0 * fit.scale_y * 1.75, 251.0));
  }

  // Cropped fractional origin (101, 51, 201, 101) @ 1.5x:
  // physical start = (151.0, 76.0), physical end = (453.0, 228.0).
  {
    const auto fit =
        zan::ComputeRemoteFramePixelFit(101, 51, 201, 101, 1.5, true);
    assert(fit.HasScale() && fit.HasOffset() && !fit.IsIdentity());
    const double px_x0 = (101.0 + fit.offset_x) * 1.5;
    const double px_y0 = (51.0 + fit.offset_y) * 1.5;
    const double px_x1 = px_x0 + 201.0 * fit.scale_x * 1.5;
    const double px_y1 = px_y0 + 101.0 * fit.scale_y * 1.5;
    assert(near(px_x0, 151.0));
    assert(near(px_y0, 76.0));
    assert(near(px_x1, 453.0));
    assert(near(px_y1, 228.0));
  }

  // Invalid / zero / negative / NaN / Inf scale and non-positive size fail-safe.
  {
    const double bad_scales[] = {
        0.0, -1.5, std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity()};
    for (double s : bad_scales) {
      assert(zan::ComputeRemoteFramePixelFit(0, 0, 271, 144, s, false)
                 .IsIdentity());
      assert(zan::ComputeRemoteFramePixelFit(101, 51, 201, 101, s, true)
                 .IsIdentity());
    }
    assert(zan::ComputeRemoteFramePixelFit(0, 0, 0, 144, 1.5, false)
               .IsIdentity());
    assert(zan::ComputeRemoteFramePixelFit(0, 0, 271, 0, 1.5, false)
               .IsIdentity());
    assert(zan::ComputeRemoteFramePixelFit(0, 0, -10, 144, 1.5, false)
               .IsIdentity());
    assert(zan::ComputeRemoteFramePixelFit(0, 0, 271, -10, 1.5, false)
               .IsIdentity());
  }

  // Install(..., scale, layer), Sync, and Reset: right-aligned odd/even width
  // transitions, left-aligned switch, cropped Sync nullopt, and Reset state.
  {
    zan::RemoteFramePlacement p;
    FakeLayer l;

    // Full frame @ 1.5x (271x144 -> 407x216), right-aligned widening 271 -> 272.
    const Size odd_sz{271, 144};
    auto fit = p.Install(Rect(odd_sz), odd_sz, odd_sz, 1.5, l);
    assert(l.bounds == Rect(0, 0, 271, 144));
    assert(near(fit.scale_x, 407.0 / (271.0 * 1.5)) && fit.scale_y == 1.0);
    assert(!fit.HasOffset());

    auto sync_wide = p.Sync<Rect>(true, 272, l);
    assert(sync_wide.has_value());
    assert(l.bounds == Rect(1, 0, 271, 144));
    assert(near((l.bounds.x() + sync_wide->offset_x) * 1.5, 1.0));
    assert(near((l.bounds.x() + sync_wide->offset_x +
                 l.bounds.width() * sync_wide->scale_x) *
                    1.5,
                408.0));

    // Right-aligned narrowing 272 -> 271 at 1.5x: left = -1.0 px, right = 407.0 px.
    const Size even_sz{272, 144};
    auto narrow_fit = p.Install(Rect(even_sz), even_sz, odd_sz, 1.5, l);
    assert(l.bounds == Rect(-1, 0, 272, 144));
    assert(narrow_fit.scale_x == 1.0 && narrow_fit.scale_y == 1.0);
    assert(near((l.bounds.x() + narrow_fit.offset_x) * 1.5, -1.0));
    assert(near((l.bounds.x() + narrow_fit.offset_x +
                 l.bounds.width() * narrow_fit.scale_x) *
                    1.5,
                407.0));

    // Right-aligned physical right edge == host_px_w across 125%, 175%, 200%.
    for (double s : {1.25, 1.75, 2.0}) {
      zan::RemoteFramePlacement rp;
      FakeLayer rl;
      rp.align_right = true;
      const Size fsz{269, 143};
      const int host_w = 274;
      const auto rfit = rp.Install(Rect(fsz), fsz, Size{host_w, 143}, s, rl);
      const int host_px_w = ZanRemotePixelExtent(0, host_w, s);
      const int frame_px_w = ZanRemotePixelExtent(0, fsz.w, s);
      const double px_left = (rl.bounds.x() + rfit.offset_x) * s;
      const double px_right = px_left + rl.bounds.width() * rfit.scale_x * s;
      assert(near(px_left, static_cast<double>(host_px_w - frame_px_w)));
      assert(near(px_right, static_cast<double>(host_px_w)));
      if (s == 2.0) {
        assert(rfit.IsIdentity());
      }
    }

    // Switching right-aligned -> left-aligned via Sync(false, ...) clears
    // offset_x and returns bounds.x() == 0 while preserving texture scale.
    p.Install(Rect(odd_sz), odd_sz, Size{272, 144}, 1.5, l);
    auto sync_left = p.Sync<Rect>(false, 272, l);
    assert(sync_left.has_value());
    assert(l.bounds == Rect(0, 0, 271, 144));
    assert(!sync_left->HasOffset());
    assert(near(sync_left->scale_x, 407.0 / (271.0 * 1.5)));

    // Cropped frame: Sync returns nullopt and never overwrites cropped bounds.
    const Size host_sz{800, 600};
    const Rect frac_crop(101, 51, 201, 101);
    auto crop_fit = p.Install(frac_crop, host_sz, host_sz, 1.5, l);
    assert(l.bounds == frac_crop && p.scale == 0.0);
    assert(near((101.0 + crop_fit.offset_x) * 1.5, 151.0));
    assert(near((51.0 + crop_fit.offset_y) * 1.5, 76.0));
    assert(!p.Sync<Rect>(true, 600, l).has_value());
    assert(l.bounds == frac_crop);

    // Reset clears width/height/scale, preserves align_right, returns identity.
    p.align_right = true;
    p.Install(Rect(odd_sz), odd_sz, Size{272, 144}, 1.5, l);
    assert(p.width == 271 && p.height == 144 && p.scale == 1.5);
    const auto reset_fit = p.Reset();
    assert(reset_fit.IsIdentity());
    assert(p.width == 0 && p.height == 0 && p.scale == 0.0 && p.align_right);
    assert(!p.Sync<Rect>(true, 272, l).has_value());
  }
}
