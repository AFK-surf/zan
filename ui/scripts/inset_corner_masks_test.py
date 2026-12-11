#!/usr/bin/env python3
"""Offline C++20 regression test for Zan Aura inset corner AA masks & MCV V3 helpers.

Compiles and executes three production layers under `-std=c++20 -Wall -Wextra -Werror`:
  1. `zan_inset_corner_policy.h`:
     - Single-pane vs Split View vs Fullscreen vs custom image theme vs non-Aura enablement.
     - Visual (10 DIP) vs Aura hardware clip (8 DIP) separation at 45 deg (0.828 DIP / 1.24 px @ 150%)
       and x=8 (0.202 DIP / 0.303 px @ 150%), plus non-Aura fallback keeping full 10 DIP.
     - Standard 8 DIP gutter (11x11 tiles), top-toolbar-visible (`container.y == 0`) bleed clamp,
       narrow container radius clamp & zero tile overlap, RTL horizontal mirroring.
  2. Real production `zan_inset_corner_masks.cc`:
     - 4 compact LAYER_TEXTURED click-through a11y-invisible tiles, LTR & RTL `OnPaint`,
       idempotent repaint skip, Space switch `SetColor`, and `Detach()`.
  3. Real extracted `multi_contents_view.cc` V3 anonymous-namespace helpers from `apply-patches.mjs`:
     - Compiles cleanly against M159 `MultiContentsView` class layout (no undeclared `kSplitViewContentRoundedCorners`).
     - Custom image theme (`LAYER_TEXTURED`) + opaque Space color returns `std::nullopt` (`mask=0`).
     - Per-pane transparent `SetBackgroundVisible(false)` is preserved when exiting inset/fullscreen.
     - `RenderViewReady()` after `ContentsWebView::UpdateBackgroundColor()` synchronously restores Space backdrop.
     - Split View disables extra AA mask and preserves `split_radii` untouched.
"""

import os
import pathlib
import platform
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
MASKS_CC = ZAN_DIR / "zan_inset_corner_masks.cc"
MASKS_H = ZAN_DIR / "zan_inset_corner_masks.h"
BUILD_GN = ZAN_DIR / "BUILD.gn"
APPLY_PATCHES = ROOT / "engine/scripts/apply-patches.mjs"

POLICY_HARNESS = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "zan_empty_tab_policy.h"
#include "zan_inset_corner_policy.h"

namespace {

int g_assertions = 0;

void check(bool cond, const char* msg) {
  ++g_assertions;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

bool RectsOverlap(const zan::InsetRect& a, const zan::InsetRect& b) {
  if (a.empty() || b.empty()) return false;
  return a.x < b.right() && b.x < a.right() &&
         a.y < b.bottom() && b.y < a.bottom();
}

}  // namespace

int main() {
  // 1. Policy enablement matrix (single-pane non-fullscreen Aura with solid bg only)
  check(zan::ShouldUseInsetCornerMask(true, true, false, false, true, true),
        "Aura single-pane normal non-fullscreen with solid frame color enables mask");
  check(!zan::ShouldUseInsetCornerMask(true, true, false, true, true, true),
        "Split View disables extra corner mask (Chromium ContentsContainerOutline handles it)");
  check(!zan::ShouldUseInsetCornerMask(true, true, false, false, true, false),
        "Non-Aura (macOS) disables extra corner mask");
  check(!zan::ShouldUseInsetCornerMask(true, true, true, false, true, true),
        "Fullscreen disables corner mask");
  check(!zan::ShouldUseInsetCornerMask(true, false, false, false, true, true),
        "Non-normal popup/app window disables corner mask");
  check(!zan::ShouldUseInsetCornerMask(true, true, false, false, false, true),
        "Custom image theme (no solid color) disables corner mask");
  check(!zan::ShouldUseInsetCornerMask(false, true, false, false, true, true),
        "Disabled zan shell disables corner mask");

  // 2. Hardware clip radius
  check(zan::ComputeHardwareClipRadius(10.0f, true) == 8.0f,
        "Aura single-pane clip radius shrinks by 2 DIP to 8 DIP");
  check(zan::ComputeHardwareClipRadius(10.0f, false) == 10.0f,
        "Fallback without AA mask preserves full 10 DIP clip");
  check(zan::ComputeHardwareClipRadius(0.0f, true) == 0.0f,
        "Zero visual radius maps to zero clip");

  // 3. Geometric arc separation between R10 visual mask and R8 hardware clip:
  // Diagonal (45 deg): 0.8284 DIP (1.2426 px @ 150%); at x=8: 0.2020 DIP (0.303 px @ 150%).
  const double diag_gap = 2.0 * (std::sqrt(2.0) - 1.0);
  check(std::fabs(diag_gap - 0.828427) < 0.001, "45-deg gap is ~0.828 DIP");
  check(diag_gap * 1.5 > 1.24, "45-deg gap at 150% DPI exceeds 1.24 px");
  const double x8_gap = 10.0 - std::sqrt(100.0 - 4.0);
  check(std::fabs(x8_gap - 0.202041) < 0.001, "x=8 gap is ~0.202 DIP");

  // 4. Standard 8 DIP gutter on all 4 sides (hidden top toolbar)
  const zan::InsetRect host{0, 0, 1016, 816};
  const zan::InsetRect container{8, 8, 1000, 800};
  const auto tiles = zan::ComputeCornerMaskTiles(host, container, 10.0f, true);
  for (int i = 0; i < 4; ++i) {
    check(tiles[i].visible, "All 4 corner tiles visible in standard inset");
    check(tiles[i].bounds_in_host.w == 11 && tiles[i].bounds_in_host.h == 11,
          "Standard tile is compact 11x11 DIP (1 DIP bleed + 10 DIP radius)");
    check(tiles[i].bounds_in_host.x >= host.x &&
              tiles[i].bounds_in_host.y >= host.y &&
              tiles[i].bounds_in_host.right() <= host.right() &&
              tiles[i].bounds_in_host.bottom() <= host.bottom(),
          "Tile strictly inside host bounds");
    check(tiles[i].radius == 10.0f, "Tile visual radius is 10 DIP");
  }
  check(tiles[0].bounds_in_host == (zan::InsetRect{7, 7, 11, 11}),
        "TopLeft bounds exact");
  check(tiles[0].container_in_tile == (zan::InsetRect{1, 1, 1000, 800}),
        "TopLeft container offset exact");
  check(tiles[1].bounds_in_host == (zan::InsetRect{998, 7, 11, 11}),
        "TopRight bounds exact");
  check(tiles[2].bounds_in_host == (zan::InsetRect{7, 798, 11, 11}),
        "BottomLeft bounds exact");
  check(tiles[3].bounds_in_host == (zan::InsetRect{998, 798, 11, 11}),
        "BottomRight bounds exact");

  // 5. Top toolbar visible (zan_top_inset == 0 -> container.y == 0)
  const zan::InsetRect container_no_top{8, 0, 1000, 808};
  const auto tiles_no_top =
      zan::ComputeCornerMaskTiles(host, container_no_top, 10.0f, true);
  check(tiles_no_top[0].bounds_in_host == (zan::InsetRect{7, 0, 11, 10}),
        "TopLeft top bleed clamped to 0 when container.y == 0");
  check(tiles_no_top[0].container_in_tile.y == 0,
        "TopLeft container y offset is 0 when top bleed clamped");
  check(tiles_no_top[1].bounds_in_host == (zan::InsetRect{998, 0, 11, 10}),
        "TopRight top bleed clamped to 0 when container.y == 0");
  check(tiles_no_top[2].bounds_in_host == (zan::InsetRect{7, 798, 11, 11}),
        "BottomLeft keeps 1 DIP bottom bleed");

  // 6. Narrow container clamps radius and prevents tile overlap
  const zan::InsetRect tiny_host{0, 0, 26, 24};
  const zan::InsetRect tiny_container{6, 6, 14, 12};
  const auto tiny_tiles =
      zan::ComputeCornerMaskTiles(tiny_host, tiny_container, 10.0f, true);
  for (int i = 0; i < 4; ++i) {
    check(tiny_tiles[i].visible, "Tiny tile visible");
    check(tiny_tiles[i].radius == 6.0f,
          "Tiny container clamps radius to min(w,h)/2 == 6.0");
    for (int j = i + 1; j < 4; ++j) {
      check(!RectsOverlap(tiny_tiles[i].bounds_in_host,
                          tiny_tiles[j].bounds_in_host),
            "Opposite corner tiles never overlap even in narrow container");
    }
  }

  // 7. Disabled / empty inputs produce zero visible tiles
  const auto disabled_tiles =
      zan::ComputeCornerMaskTiles(host, container, 10.0f, false);
  for (int i = 0; i < 4; ++i) {
    check(!disabled_tiles[i].visible, "Disabled mask hides all tiles");
  }

  // 8. RTL paint mirroring invariant
  for (int i = 0; i < 4; ++i) {
    const auto& tb = tiles[i].bounds_in_host;
    const auto ltr = zan::MirrorContainerInTileForPaint(
        tb.w, tiles[i].container_in_tile, /*is_rtl=*/false);
    check(ltr == tiles[i].container_in_tile, "LTR mirror is identity");
    const auto rtl = zan::MirrorContainerInTileForPaint(
        tb.w, tiles[i].container_in_tile, /*is_rtl=*/true);
    const int expected_rel_x = (host.w - container.right()) - (host.w - tb.right());
    check(rtl.x == expected_rel_x && rtl.y == tiles[i].container_in_tile.y &&
              rtl.w == container.w && rtl.h == container.h,
          "RTL mirrored container_in_tile matches Views child mirroring");
  }

  // 9. Outer-corner spandrel geometry (zero inner straight edges at 150% DPI!)
  for (bool is_rtl : {false, true}) {
    for (int i = 0; i < 4; ++i) {
      const auto logical_c = static_cast<zan::InsetCorner>(i);
      const auto phys_c = zan::MirrorInsetCornerForPaint(logical_c, is_rtl);
      const auto& tb = tiles[i].bounds_in_host;
      const auto pc = zan::MirrorContainerInTileForPaint(
          tb.w, tiles[i].container_in_tile, is_rtl);
      const auto sp = zan::ComputeCornerSpandrelSpec(phys_c, tb.w, tb.h, pc, 10.0f);
      check(sp.oval_size == 20.0f && sp.sweep_angle_deg == -90.0f,
            "Spandrel arc is 90-deg counter-clockwise quarter circle of R=10");
      // Outer corner MUST bleed strictly outside [0, tb.w] x [0, tb.h] by >= 2 DIP
      const bool on_left = (phys_c == zan::InsetCorner::kTopLeft ||
                            phys_c == zan::InsetCorner::kBottomLeft);
      const bool on_top = (phys_c == zan::InsetCorner::kTopLeft ||
                           phys_c == zan::InsetCorner::kTopRight);
      check(on_left ? (sp.outer_x <= -2.0f) : (sp.outer_x >= tb.w + 2.0f),
            "Spandrel horizontal outer edge bleeds outside tile");
      check(on_top ? (sp.outer_y <= -2.0f) : (sp.outer_y >= tb.h + 2.0f),
            "Spandrel vertical outer edge bleeds outside tile");
      // Verify ZERO straight edge lies along the tile's inner webpage boundary:
      // pre_arc and post_arc endpoints stay outside the webpage rect on outer edges.
      check(sp.pre_arc_x == sp.outer_x || sp.pre_arc_y == sp.outer_y,
            "pre_arc lies strictly on outer bleed edge");
      check(sp.post_arc_x == sp.outer_x || sp.post_arc_y == sp.outer_y,
            "post_arc lies strictly on outer bleed edge");
    }
  }

  std::printf("INSET_CORNER_MASKS_POLICY_PASS assertions=%d\n", g_assertions);
  return 0;
}
"""

STUB_HEADERS = {
    "base/i18n/rtl.h": """
#pragma once
namespace base::i18n {
inline bool g_is_rtl = false;
inline bool IsRTL() { return g_is_rtl; }
}
""",
    "base/memory/raw_ptr.h": """
#pragma once
template <typename T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {}
  raw_ptr& operator=(T* p) { ptr_ = p; return *this; }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  operator T*() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }
 private:
  T* ptr_ = nullptr;
};
""",
    "third_party/skia/include/core/SkColor.h": """
#pragma once
#include <cstdint>
using SkColor = uint32_t;
using SkScalar = float;
inline constexpr uint8_t SK_AlphaOPAQUE = 0xFF;
inline constexpr SkColor SK_ColorTRANSPARENT = 0x00000000;
inline constexpr uint8_t SkColorGetA(SkColor c) { return (c >> 24) & 0xFF; }
""",
    "third_party/skia/include/core/SkRect.h": """
#pragma once
#include "third_party/skia/include/core/SkColor.h"
struct SkRect {
  SkScalar x = 0, y = 0, w = 0, h = 0;
  static SkRect MakeWH(SkScalar w, SkScalar h) { return {0, 0, w, h}; }
  static SkRect MakeXYWH(SkScalar x, SkScalar y, SkScalar w, SkScalar h) {
    return {x, y, w, h};
  }
};
""",
    "third_party/skia/include/core/SkRRect.h": """
#pragma once
#include "third_party/skia/include/core/SkRect.h"
struct SkRRect {
  SkRect rect{};
  SkScalar rx = 0, ry = 0;
  static SkRRect MakeRectXY(const SkRect& r, SkScalar rx, SkScalar ry) {
    return {r, rx, ry};
  }
};
""",
    "third_party/skia/include/core/SkPath.h": """
#pragma once
#include <utility>
#include <vector>
#include "third_party/skia/include/core/SkRect.h"
enum class SkPathFillType { kWinding, kEvenOdd };
struct SkPath {
  SkPathFillType fill_type = SkPathFillType::kWinding;
  std::vector<std::pair<SkScalar, SkScalar>> points;
  SkRect arc_oval{};
  SkScalar arc_start_deg = 0.0f;
  SkScalar arc_sweep_deg = 0.0f;
  bool has_arc = false;
  bool closed = false;
  bool has_rect = false;
  bool has_rrect = false;
};
""",
    "third_party/skia/include/core/SkPathBuilder.h": """
#pragma once
#include "third_party/skia/include/core/SkPath.h"
class SkPathBuilder {
 public:
  void setFillType(SkPathFillType t) { path_.fill_type = t; }
  void moveTo(SkScalar x, SkScalar y) { path_.points.emplace_back(x, y); }
  void lineTo(SkScalar x, SkScalar y) { path_.points.emplace_back(x, y); }
  void arcTo(const SkRect& oval, SkScalar start, SkScalar sweep, bool) {
    path_.arc_oval = oval;
    path_.arc_start_deg = start;
    path_.arc_sweep_deg = sweep;
    path_.has_arc = true;
  }
  void close() { path_.closed = true; }
  SkPath detach() { return path_; }
 private:
  SkPath path_{};
};
""",
    "cc/paint/paint_flags.h": """
#pragma once
#include "third_party/skia/include/core/SkColor.h"
namespace cc {
class PaintFlags {
 public:
  enum Style { kFill_Style, kStroke_Style };
  void setAntiAlias(bool aa) { aa_ = aa; }
  void setStyle(Style s) { style_ = s; }
  void setColor(SkColor c) { color_ = c; }
  bool aa_ = false;
  Style style_ = kStroke_Style;
  SkColor color_ = 0;
};
}
""",
    "ui/base/metadata/metadata_header_macros.h": """
#pragma once
#define METADATA_HEADER(cls, base)
""",
    "ui/base/metadata/metadata_impl_macros.h": """
#pragma once
#define BEGIN_METADATA(cls)
#define END_METADATA
""",
    "ui/compositor/layer.h": """
#pragma once
namespace ui {
enum LayerType { LAYER_TEXTURED, LAYER_SOLID_COLOR };
class Layer {
 public:
  LayerType type_ = LAYER_TEXTURED;
  bool fills_opaquely_ = true;
  void SetFillsBoundsOpaquely(bool v) { fills_opaquely_ = v; }
};
}
""",
    "ui/gfx/geometry/rect.h": """
#pragma once
namespace gfx {
class Rect {
 public:
  constexpr Rect() = default;
  constexpr Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  constexpr int x() const { return x_; }
  constexpr int y() const { return y_; }
  constexpr int width() const { return w_; }
  constexpr int height() const { return h_; }
  constexpr bool operator==(const Rect&) const = default;
 private:
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
};
}
""",
    "ui/gfx/canvas.h": """
#pragma once
#include <vector>
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkPath.h"
namespace gfx {
struct DrawCall {
  SkPath path;
  cc::PaintFlags flags;
};
class Canvas {
 public:
  void DrawPath(const SkPath& p, const cc::PaintFlags& f) {
    calls_.push_back({p, f});
  }
  std::vector<DrawCall> calls_;
};
}
""",
    "ui/views/accessibility/view_accessibility.h": """
#pragma once
namespace views {
class ViewAccessibility {
 public:
  void SetIsInvisible(bool v) { invisible_ = v; }
  bool invisible_ = false;
};
}
""",
    "ui/views/view.h": """
#pragma once
#include <memory>
#include <vector>
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/accessibility/view_accessibility.h"
namespace views {
class View {
 public:
  virtual ~View() = default;
  template <typename T>
  T* AddChildView(std::unique_ptr<T> v) {
    T* raw = v.get();
    children_.push_back(std::move(v));
    return raw;
  }
  void SetPaintToLayer(ui::LayerType t = ui::LAYER_TEXTURED) {
    layer_ = std::make_unique<ui::Layer>();
    layer_->type_ = t;
  }
  ui::Layer* layer() { return layer_.get(); }
  void SetCanProcessEventsWithinSubtree(bool v) { can_process_events_ = v; }
  bool GetCanProcessEventsWithinSubtree() const { return can_process_events_; }
  void SetVisible(bool v) { visible_ = v; }
  bool GetVisible() const { return visible_; }
  void SetBoundsRect(const gfx::Rect& r) { bounds_ = r; }
  int width() const { return bounds_.width(); }
  int height() const { return bounds_.height(); }
  void SchedulePaint() { ++paint_count_; }
  ViewAccessibility& GetViewAccessibility() { return a11y_; }
  virtual void OnPaint(gfx::Canvas* /*canvas*/) {}

  std::vector<std::unique_ptr<View>> children_;
  std::unique_ptr<ui::Layer> layer_;
  bool can_process_events_ = true;
  bool visible_ = true;
  gfx::Rect bounds_{};
  int paint_count_ = 0;
  ViewAccessibility a11y_{};
};
}
""",
    "ui/views/layout/proposed_layout.h": """
#pragma once
#include <vector>
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view.h"
namespace views {
struct ChildLayout {
  View* child_view = nullptr;
  bool visible = false;
  gfx::Rect bounds{};
  ChildLayout(View* v, bool vis, const gfx::Rect& b)
      : child_view(v), visible(vis), bounds(b) {}
};
struct ProposedLayout {
  using ChildLayoutList = std::vector<ChildLayout>;
  ChildLayoutList child_layouts;
  const ChildLayout* GetLayoutFor(const View* v) const {
    for (const auto& c : child_layouts) {
      if (c.child_view == v) return &c;
    }
    return nullptr;
  }
};
}
""",
}

RUNTIME_HARNESS = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "base/i18n/rtl.h"
#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"
#include "ui/gfx/canvas.h"
#include "ui/views/layout/proposed_layout.h"
#include "ui/views/view.h"

namespace {
int g_checks = 0;
void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "RUNTIME FAIL: " << msg << "\n";
    std::exit(1);
  }
}
}  // namespace

int main() {
  views::View host;
  views::View active_pane;
  zan::ZanInsetCornerMasks masks;
  masks.AttachToHost(&host);
  check(host.children_.size() == 4, "AttachToHost adds 4 compact corner mask views");
  for (const auto& child : host.children_) {
    check(child->layer() && child->layer()->type_ == ui::LAYER_TEXTURED,
          "Each corner tile uses LAYER_TEXTURED");
    check(!child->layer()->fills_opaquely_, "Each corner tile is translucent");
    check(!child->GetCanProcessEventsWithinSubtree(), "Each corner tile is click-through");
    check(child->GetViewAccessibility().invisible_, "Each corner tile is hidden from a11y");
    check(!child->GetVisible(), "Each corner tile starts hidden");
  }

  // 1. Single-pane layout + SyncFromAppliedLayout + OnPaint (LTR)
  views::ProposedLayout layout;
  const gfx::Rect host_rect(0, 0, 1012, 812);
  const gfx::Rect pane0(6, 6, 1000, 800);
  layout.child_layouts.emplace_back(&active_pane, true, pane0);
  masks.PopulateChildLayouts(host_rect, /*enabled=*/true, 10.0f,
                             /*active_visible=*/true, pane0,
                             &layout.child_layouts);
  check(layout.child_layouts.size() == 5, "1 pane + 4 corner tile layouts");
  constexpr SkColor kSpaceBg = 0xFFF1EFEC;
  masks.SyncFromAppliedLayout(layout, &active_pane, true, 10.0f, kSpaceBg);

  for (const auto& cl : layout.child_layouts) {
    cl.child_view->SetVisible(cl.visible);
    cl.child_view->SetBoundsRect(cl.bounds);
  }
  for (size_t i = 0; i < 4; ++i) {
    check(host.children_[i]->GetVisible(), "Corner tile visible");
    check(host.children_[i]->paint_count_ == 1, "Initial SyncFromAppliedLayout schedules paint");
    gfx::Canvas canvas;
    base::i18n::g_is_rtl = false;
    host.children_[i]->OnPaint(&canvas);
    check(canvas.calls_.size() == 1, "Visible corner emits 1 SkPath draw call");
    const auto& call = canvas.calls_[0];
    check(call.path.fill_type == SkPathFillType::kWinding, "Winding outer spandrel fill");
    check(call.path.has_arc && call.path.closed && !call.path.has_rect && !call.path.has_rrect,
          "Pure outer spandrel uses arcTo+close with zero inner full-tile rect");
    check(call.flags.aa_ && call.flags.style_ == cc::PaintFlags::kFill_Style, "AA fill enabled");
    check(call.flags.color_ == kSpaceBg, "Corner mask paints exact Space frame color");
    check(call.path.arc_oval.w == 20.0f && call.path.arc_oval.h == 20.0f &&
              call.path.arc_sweep_deg == -90.0f,
          "Spandrel arc oval diameter matches 2 * 10 DIP with -90 deg sweep");
  }

  // 2. Idempotent SyncFromAppliedLayout does NOT schedule redundant repaints.
  masks.SyncFromAppliedLayout(layout, &active_pane, true, 10.0f, kSpaceBg);
  check(host.children_[0]->paint_count_ == 1, "Unchanged paint state skips SchedulePaint");

  // 3. Space switch SetColor repaints visible tiles.
  constexpr SkColor kDarkSpace = 0xFF1A1D24;
  masks.SetColor(kDarkSpace);
  check(host.children_[0]->paint_count_ == 2, "SetColor repaints visible corner");

  // 4. RTL paint path mirrors corner orientation (TopLeft -> physical TopRight, start 0 deg).
  gfx::Canvas rtl_canvas;
  base::i18n::g_is_rtl = true;
  host.children_[0]->OnPaint(&rtl_canvas);
  check(rtl_canvas.calls_.size() == 1, "RTL corner paints");
  check(rtl_canvas.calls_[0].path.arc_start_deg == 0.0f &&
            rtl_canvas.calls_[0].path.arc_oval.x == -10.0f,
        "RTL mirrors TopLeft tile to physical TopRight corner at x=10 (oval [-10, 10])");
  base::i18n::g_is_rtl = false;

  // 5. Disabled (e.g. Split View / Fullscreen / image theme) hides all 4 tiles.
  views::ProposedLayout off_layout;
  off_layout.child_layouts.emplace_back(&active_pane, true, pane0);
  masks.PopulateChildLayouts(host_rect, /*enabled=*/false, 10.0f, true, pane0,
                             &off_layout.child_layouts);
  for (const auto& cl : off_layout.child_layouts) {
    cl.child_view->SetVisible(cl.visible);
    cl.child_view->SetBoundsRect(cl.bounds);
  }
  for (size_t i = 0; i < 4; ++i) {
    check(!host.children_[i]->GetVisible(), "Disabled mask hides all 4 tiles");
  }

  // 6. Detach clears raw pointers safely.
  masks.Detach();
  masks.SetColor(0xFF000000);

  std::printf("INSET_CORNER_MASKS_RUNTIME_PASS checks=%d\n", g_checks);
  return 0;
}
"""


def run_mcv_v4_helper_probe(compiler: str, tmp_path: pathlib.Path):
    """Extract and compile the REAL `v4HelpersBlock` from `apply-patches.mjs`."""
    js = APPLY_PATCHES.read_text(encoding="utf-8")
    marker = "const v4HelpersBlock = `"
    start = js.index(marker) + len(marker)
    end = js.index("`;\n\n    const applyToV5", start)
    helpers_cpp = js[start:end]

    probe_src = f"""
#define USE_AURA 1
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "zan_empty_tab_policy.h"
#include "zan_inset_corner_policy.h"

using SkColor = uint32_t;
inline constexpr uint8_t SK_AlphaOPAQUE = 0xFF;
inline constexpr SkColor SK_ColorTRANSPARENT = 0x00000000;
inline constexpr uint8_t SkColorGetA(SkColor c) {{ return (c >> 24) & 0xFF; }}

struct SkColor4f {{
  SkColor value = 0;
  float fA = 0.0f;
  static SkColor4f FromColor(SkColor c) {{
    return {{c, static_cast<float>(SkColorGetA(c)) / 255.0f}};
  }}
  SkColor toSkColor() const {{ return value; }}
}};

template <typename T>
class raw_ptr {{
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {{}}
  raw_ptr& operator=(T* p) {{ ptr_ = p; return *this; }}
  T* get() const {{ return ptr_; }}
  operator T*() const {{ return ptr_; }}
 private:
  T* ptr_ = nullptr;
}};

namespace base {{
struct RepeatingClosure {{
  std::function<void()> fn;
  RepeatingClosure() = default;
  template <typename F>
  RepeatingClosure(F f) : fn(std::move(f)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn); }}
  void Run() const {{ if (fn) fn(); }}
}};
template <typename T>
class NoDestructor {{
 public:
  T& operator*() {{ return val_; }}
  T* operator->() {{ return &val_; }}
 private:
  T val_;
}};
}}  // namespace base

namespace gfx {{
struct RoundedCornersF {{
  float r = 0.0f;
  constexpr RoundedCornersF() = default;
  constexpr explicit RoundedCornersF(float v) : r(v) {{}}
  constexpr bool operator==(const RoundedCornersF&) const = default;
}};
}}  // namespace gfx

namespace content {{
class WebContentsObserver;
class WebContents {{
 public:
  std::vector<WebContentsObserver*> observers;
  WebContentsObserver* currently_notified = nullptr;
  int self_readds = 0;
  int mutations_during_ready = 0;
  void AddObserver(WebContentsObserver* o) {{
    if (currently_notified != nullptr) {{
      ++mutations_during_ready;
      if (currently_notified == o) ++self_readds;
    }}
    observers.push_back(o);
  }}
  void RemoveObserver(WebContentsObserver* o) {{
    if (currently_notified != nullptr) {{
      ++mutations_during_ready;
    }}
    observers.erase(std::remove(observers.begin(), observers.end(), o),
                    observers.end());
  }}
  void NotifyRenderViewReady();
}};
class WebContentsObserver {{
 public:
  virtual ~WebContentsObserver() {{ Observe(nullptr); }}
  void Observe(WebContents* wc) {{
    if (wc_ == wc) return;
    if (wc_) wc_->RemoveObserver(this);
    wc_ = wc;
    if (wc_) wc_->AddObserver(this);
  }}
  WebContents* web_contents() const {{ return wc_; }}
  virtual void RenderViewReady() {{}}
  virtual void WebContentsDestroyed() {{}}
 private:
  WebContents* wc_ = nullptr;
}};
void WebContents::NotifyRenderViewReady() {{
  auto snap = observers;
  for (auto* o : snap) {{
    currently_notified = o;
    o->RenderViewReady();
    currently_notified = nullptr;
  }}
}}
}}  // namespace content

struct SolidLayer {{
  SkColor4f color = SkColor4f::FromColor(0xFFFFFFFFu);
  SkColor4f background_color() const {{ return color; }}
  void SetColor(SkColor4f c) {{ color = c; }}
}};

struct StubLayer {{
  bool textured = false;
  SolidLayer solid;
  SolidLayer* AsSolidColor() {{ return textured ? nullptr : &solid; }}
}};

namespace views {{
class View {{
 public:
  mutable StubLayer layer_storage;
  StubLayer* layer() const {{ return &layer_storage; }}
  bool has_widget = true;
  const void* GetWidget() const {{ return has_widget ? this : nullptr; }}
  int invalidate_count = 0;
  void InvalidateLayout() {{ ++invalidate_count; }}
  gfx::RoundedCornersF bg_radii;
  const gfx::RoundedCornersF& GetRoundedCorners() const {{ return bg_radii; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ bg_radii = r; }}
}};
}}  // namespace views

struct BrowserWindowInterface {{}};
struct BrowserWidget {{
  bool fullscreen = false;
  bool IsFullscreen() const {{ return fullscreen; }}
}};
struct BrowserView {{
  BrowserWindowInterface bwi;
  bool normal = true;
  BrowserWidget widget_storage;
  BrowserWidget* widget_ptr = &widget_storage;
  const BrowserWindowInterface* browser() const {{ return &bwi; }}
  BrowserWidget* browser_widget() const {{ return widget_ptr; }}
  bool GetIsNormalType() const {{ return normal; }}
  // Matches M159 BrowserView::IsFullscreen() which dereferences browser_widget_
  // unconditionally; crashes under ASan/UBSan if called before browser_widget()
  // is checked non-null.
  bool IsFullscreen() const {{ return widget_ptr->IsFullscreen(); }}
}};

struct ContentsWebView : views::View, content::WebContentsObserver {{
  bool background_visible = true;
  bool visible_ = true;
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  void SetWebContents(content::WebContents* wc) {{ Observe(wc); }}
  void SetBackgroundVisible(bool show) {{
    background_visible = show;
    layer()->solid.SetColor(SkColor4f::FromColor(show ? 0xFFFFFFFFu : 0x00000000u));
  }}
  void RenderViewReady() override {{
    layer()->solid.SetColor(
        SkColor4f::FromColor(background_visible ? 0xFFFFFFFFu : 0x00000000u));
  }}
}};

struct ContentsContainerView {{
  ContentsWebView cw;
  gfx::RoundedCornersF last_corners;
  ContentsWebView* contents_view() {{ return &cw; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ last_corners = r; }}
}};

struct MultiContentsBackgroundView : views::View {{
  gfx::RoundedCornersF bg_radii;
  const gfx::RoundedCornersF& GetRoundedCorners() const {{ return bg_radii; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ bg_radii = r; }}
}};

struct MultiContentsView : views::View {{
  static constexpr float kSplitViewContentCornerRadius = 6.0f;
  static constexpr gfx::RoundedCornersF kSplitViewContentRoundedCorners{{
      kSplitViewContentCornerRadius}};
}};

namespace zan {{
inline bool g_shell_enabled = true;
inline std::optional<uint32_t> g_space_color = 0xFF123456u;
inline int g_unregister_calls = 0;
inline const content::WebContents* g_empty_placeholder_wc = nullptr;
inline bool g_host_hidden_by_route_d = false;
bool IsShellEnabled() {{ return g_shell_enabled; }}
bool IsEmptyPlaceholderTab(const content::WebContents* wc) {{
  return wc != nullptr && wc == g_empty_placeholder_wc;
}}
bool IsHostContentHiddenByRouteD(const BrowserWindowInterface*) {{
  return g_host_hidden_by_route_d;
}}
std::optional<uint32_t> GetFrameColorForBrowser(const BrowserWindowInterface*) {{
  return g_space_color;
}}
void UnregisterFrameColorChangedCallback(const BrowserWindowInterface*, uint64_t) {{
  ++g_unregister_calls;
}}
struct ZanInsetCornerMasks {{
  SkColor last_color = 0;
  bool detached = false;
  void SetColor(SkColor c) {{ last_color = c; }}
  void Detach() {{ detached = true; }}
}};
}}  // namespace zan

{helpers_cpp}

namespace {{
int g_mcv_checks = 0;
void check(bool cond, const char* msg) {{
  ++g_mcv_checks;
  if (!cond) {{
    std::cerr << "MCV PROBE FAIL: " << msg << "\\n";
    std::exit(1);
  }}
}}
}}  // namespace

int main() {{
  MultiContentsView mcv;
  MultiContentsBackgroundView bg_storage;
  raw_ptr<MultiContentsBackgroundView> bg_ptr(&bg_storage);
  MultiContentsBackgroundView& bg = bg_storage;
  BrowserView bv;
  ContentsContainerView c0, c1;
  std::array<ContentsContainerView*, 2> containers{{&c0, &c1}};

  auto state = std::make_unique<ZanMcvState>();
  state->browser = bv.browser();
  state->frame_color_token = 42;
  state->corner_masks = std::make_unique<zan::ZanInsetCornerMasks>();
  auto sync_now = [&](bool is_in_split, bool allow_inv, bool sync_obs = true) {{
    // Pass raw_ptr<MultiContentsBackgroundView> directly — exact M159 call shape!
    SyncZanInsetFrameVisuals(
        &mcv, bg_ptr, &bv, containers, is_in_split,
        MultiContentsView::kSplitViewContentRoundedCorners,
        gfx::RoundedCornersF(0.0f), c0.contents_view(), allow_inv, sync_obs);
  }};
  for (auto& obs : state->wc_observers) {{
    obs = std::make_unique<ZanBackdropWebContentsObserver>(
        [&]() {{ sync_now(false, true, /*sync_obs=*/false); }});
  }}
  ZanMcvStates()[&mcv] = std::move(state);

  // 0. P0 regression (Win11 0.3.4-preview.3 cold-start crash): synchronous
  //    setFrameColor RPC during BrowserView construction when browser_widget()
  //    and GetWidget() are both nullptr MUST NOT dereference browser_widget_
  //    or invoke InvalidateLayout() on an unattached view.
  bv.widget_ptr = nullptr;
  mcv.has_widget = false;
  mcv.invalidate_count = 0;
  sync_now(false, true);
  check(!IsZanBrowserFullscreen(&bv),
        "Null browser_widget reports non-fullscreen without dereference");
  check(IsZanInsetActive(&bv),
        "Null browser_widget keeps normal Zan window inset active safely");
  check(bg.layer()->solid.color.value == 0xFF123456u,
        "Null browser_widget construction sync still applies Space background color");
  check(mcv.invalidate_count == 0,
        "Unattached MultiContentsView skips InvalidateLayout during construction");
  bv.widget_ptr = &bv.widget_storage;
  mcv.has_widget = true;

  // 1. Custom image theme (LAYER_TEXTURED) + opaque Space color => nullopt & mask=0
  bg.layer()->textured = true;
  auto img_color = PeekZanSolidFrameColor(&bg, &bv);
  check(!img_color.has_value(), "Image theme returns nullopt even with Space color");
  check(!ShouldUseZanCornerMask(&bv, &bg, false), "Image theme disables corner mask");
  check(ComputeZanClipCorners(&bv, &bg, false, true,
                              MultiContentsView::kSplitViewContentRoundedCorners,
                              gfx::RoundedCornersF(0.0f)) ==
            gfx::RoundedCornersF(10.0f),
        "Image theme keeps full 10 DIP hardware clip");

  // 2. Solid theme single-pane => mask=1, clip=8 DIP
  bg.layer()->textured = false;
  auto solid_color = PeekZanSolidFrameColor(&bg, &bv);
  check(solid_color.has_value() && *solid_color == 0xFF123456u,
        "Solid theme uses Space color");
  check(ShouldUseZanCornerMask(&bv, &bg, false), "Solid single-pane enables mask");
  check(ComputeZanClipCorners(&bv, &bg, false, true,
                              MultiContentsView::kSplitViewContentRoundedCorners,
                              gfx::RoundedCornersF(0.0f)) ==
            gfx::RoundedCornersF(8.0f),
        "Solid single-pane shrinks hardware clip to 8 DIP");

  // 3. Split View disables extra AA mask and preserves M159 split_radii untouched
  check(!ShouldUseZanCornerMask(&bv, &bg, true), "Split View disables AA mask");
  check(ComputeZanClipCorners(&bv, &bg, true, true,
                              MultiContentsView::kSplitViewContentRoundedCorners,
                              gfx::RoundedCornersF(0.0f)) ==
            MultiContentsView::kSplitViewContentRoundedCorners,
        "Split View preserves MultiContentsView::kSplitViewContentRoundedCorners");

  // 4. Per-pane transparent pane B preserved across enter-inset -> fullscreen exit
  c1.cw.SetBackgroundVisible(false);
  check(!c1.cw.background_visible && c1.cw.layer()->solid.color.value == 0x00000000u,
        "Pane B starts transparent");
  sync_now(false, true);
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "Opaque pane A backdrop adopts Space color");
  check(!c1.cw.background_visible && c1.cw.layer()->solid.color.value == 0x00000000u,
        "Transparent pane B stays untouched in inset mode");
  bv.widget_storage.fullscreen = true;
  sync_now(false, true);
  check(c0.cw.background_visible && c0.cw.layer()->solid.color.value == 0xFFFFFFFFu,
        "Pane A restores native white backdrop on fullscreen");
  check(!c1.cw.background_visible && c1.cw.layer()->solid.color.value == 0x00000000u,
        "Transparent pane B stays transparent on fullscreen exit");
  bv.widget_storage.fullscreen = false;

  // 5. RenderViewReady() after layout synchronously restores Space backdrop
  content::WebContents wc;
  c0.cw.SetWebContents(&wc);  // Registers ContentsWebView observer FIRST.
  sync_now(false, true);      // Registers ZanBackdropWebContentsObserver SECOND.
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "Initial sync sets Space backdrop");
  wc.NotifyRenderViewReady();  // ContentsWebView resets to white, Zan observer restores Space color.
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "RenderViewReady synchronously restores Space backdrop over white reset");
  check(wc.self_readds == 0 && wc.mutations_during_ready == 0,
        "RenderViewReady never re-adds or mutates WebContentsObserverList");

  // 5b. Astra R2 P2: same WebContents detached & re-attached between two syncs
  //     must re-register Zan observer AFTER ContentsWebView so RenderViewReady
  //     still ends with Space backdrop.
  c0.cw.SetWebContents(nullptr);
  c0.cw.SetWebContents(&wc);
  sync_now(false, true);
  check(wc.observers.front() == &c0.cw && wc.observers.back() != &c0.cw,
        "Same-WC reattach re-registers Zan observer after ContentsWebView");
  wc.NotifyRenderViewReady();
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "RenderViewReady after same-WC reattach keeps Space backdrop");
  check(wc.self_readds == 0 && wc.mutations_during_ready == 0,
        "RenderViewReady after same-WC reattach performs zero observer mutations");

  // 5c. Astra R2 P2: pane tinted in inset mode, then switched to transparent
  //     (SetBackgroundVisible(false)), then entering fullscreen OR switching
  //     to custom image theme must remain transparent (never flipped white).
  sync_now(false, true);
  c0.cw.SetBackgroundVisible(false);
  bv.widget_storage.fullscreen = true;
  sync_now(false, true);
  check(!c0.cw.background_visible && c0.cw.layer()->solid.color.value == 0u,
        "Tinted -> transparent -> fullscreen stays transparent");
  bv.widget_storage.fullscreen = false;
  bg.layer()->textured = false;
  c0.cw.SetBackgroundVisible(true);
  sync_now(false, true);
  c0.cw.SetBackgroundVisible(false);
  bg.layer()->textured = true;
  sync_now(false, true);
  check(!c0.cw.background_visible && c0.cw.layer()->solid.color.value == 0u,
        "Tinted -> transparent -> image theme stays transparent");
  bg.layer()->textured = false;
  c0.cw.SetBackgroundVisible(true);

  // 5d. P2 #4 (#D3E3FD top-left 4 DIP blue corner leak): in Zan inset mode,
  //     MultiContentsBackgroundView stays square (0 DIP) while requested_bg_radii
  //     preserves Chromium's requested 4 DIP radii and restores it on fullscreen.
  ZanMcvState* st = GetZanMcvState(&mcv);
  st->requested_bg_radii = gfx::RoundedCornersF(4.0f);
  bg.SetRoundedCorners(gfx::RoundedCornersF(4.0f));
  bv.widget_storage.fullscreen = false;
  sync_now(false, true);
  check(bg.GetRoundedCorners() == gfx::RoundedCornersF(0.0f),
        "Zan inset clears MultiContentsBackgroundView rounded corners to 0 DIP");
  check(st->requested_bg_radii == gfx::RoundedCornersF(4.0f),
        "Requested background radii preserved in ZanMcvState");
  bv.widget_storage.fullscreen = true;
  sync_now(false, true);
  check(bg.GetRoundedCorners() == gfx::RoundedCornersF(4.0f),
        "Fullscreen restores requested MultiContentsBackgroundView radii");
  bv.widget_storage.fullscreen = false;
  sync_now(false, true);
  check(bg.GetRoundedCorners() == gfx::RoundedCornersF(0.0f),
        "Exiting fullscreen re-squares MultiContentsBackgroundView");

  // 5e. Single-source-of-truth empty-state visibility + Route D Host ownership:
  // Basic hide/show + untouched null-WebContents inactive split container:
  c0.cw.SetVisible(true);
  c1.cw.SetWebContents(nullptr);
  c1.cw.SetVisible(false);
  zan::g_host_hidden_by_route_d = false;
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Empty placeholder hides visible ContentsWebView");
  check(!c1.cw.GetVisible(), "Null-WebContents inactive container stays untouched");
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(c0.cw.GetVisible(), "Exiting empty placeholder restores ContentsWebView");
  check(!c1.cw.GetVisible(), "Null-WebContents inactive container still untouched");

  // Forward order: Route D hides Host first -> Host becomes empty -> Host gets real tab:
  zan::g_host_hidden_by_route_d = true;
  c0.cw.SetVisible(false);
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Forward order: Route D hidden Host stays hidden on empty placeholder");
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Forward order: Route D hidden Host stays hidden when Host gets real tab");

  // Reverse order (R2 counterexample): Host hidden by empty gate FIRST ->
  // switch to Member -> Host receives background real tab / in-place navigation
  // while Member is still active -> Host MUST remain hidden!
  zan::g_host_hidden_by_route_d = false;
  c0.cw.SetVisible(true);
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Reverse order: empty gate hides Host first");
  // Switch to Member (SetHostContentVisible(false)):
  zan::g_host_hidden_by_route_d = true;
  // Background real tab / in-place navigation clears placeholder while Member active:
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(!c0.cw.GetVisible(),
        "Reverse order: Host MUST stay hidden while Member is active even after background real tab");

  // Switch back to Host while Host is STILL empty -> SetHostContentVisible(true)
  // skips placeholder -> subsequent real tab restores visibility immediately:
  zan::g_empty_placeholder_wc = &wc;
  zan::g_host_hidden_by_route_d = false;  // SetHostContentVisible(true) clears flag
  if (zan::ShouldShowHostWebViewOnRouteDRestore(
          c0.cw.web_contents() != nullptr,
          zan::IsEmptyPlaceholderTab(c0.cw.web_contents()))) {{
    c0.cw.SetVisible(true);
  }}
  check(!c0.cw.GetVisible(),
        "Switch back to empty Host skips SetVisible(true) on placeholder");
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Empty Host stays hidden after SyncZanInsetFrameVisuals");
  zan::g_empty_placeholder_wc = nullptr;  // User opens real tab in Host
  sync_now(false, true);
  check(c0.cw.GetVisible(), "Opening real tab in previously empty Host restores visibility");

  // Split-view second pane appearing while Member is active MUST be hidden by
  // SyncZanInsetFrameVisuals, and restored when switching back to Host:
  content::WebContents wc_split;
  zan::g_host_hidden_by_route_d = true;
  c0.cw.SetVisible(false);
  c1.cw.SetWebContents(&wc_split);
  c1.cw.SetVisible(true);  // Default views::View visible_=true on newly bound slot
  sync_now(true, true);
  check(!c0.cw.GetVisible() && !c1.cw.GetVisible(),
        "Newly populated split pane while Member is active MUST be hidden");
  // Returning to Host restores BOTH populated split panes, while skipping unbound slots:
  zan::g_host_hidden_by_route_d = false;
  sync_now(true, true);
  check(c0.cw.GetVisible() && c1.cw.GetVisible(),
        "Returning to Host restores both populated split panes");
  // Collapsing split view while Member is active leaves unbound slot hidden on restore:
  c1.cw.SetWebContents(nullptr);
  c1.cw.SetVisible(false);
  check(!zan::ShouldShowHostWebViewOnRouteDRestore(
            c1.cw.web_contents() != nullptr,
            zan::IsEmptyPlaceholderTab(c1.cw.web_contents())),
        "Route D restore skips unbound null-WebContents split slot");

  // 6. DestroyZanMcvState unregisters callback, detaches masks, and disconnects observers
  DestroyZanMcvState(&mcv);
  check(zan::g_unregister_calls == 1, "DestroyZanMcvState unregisters frame callback");
  check(GetZanMcvState(&mcv) == nullptr, "DestroyZanMcvState erases map entry");
  check(wc.observers.size() == 1, "DestroyZanMcvState unregisters WebContentsObserver");
  c0.cw.SetWebContents(nullptr);

  std::printf("MCV_V4_HELPER_PROBE_PASS checks=%d\\n", g_mcv_checks);
  return 0;
}}
"""
    mcv_src = tmp_path / "mcv_v4_probe.cc"
    mcv_exe = tmp_path / ("mcv_v4_probe.exe" if platform.system() == "Windows" else "mcv_v4_probe")
    mcv_src.write_text(probe_src, encoding="utf-8")
    cmd = [
        compiler,
        "-std=c++20",
        "-Wall",
        "-Wextra",
        "-Werror",
    ]
    if platform.system() in ("Darwin", "Linux"):
        cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    cmd += [
        f"-I{ZAN_DIR}",
        str(mcv_src),
        "-o",
        str(mcv_exe),
    ]
    subprocess.run(cmd, check=True)
    res = subprocess.run([str(mcv_exe)], check=True, capture_output=True, text=True)
    print(res.stdout.strip())


def main():
    masks_cc = MASKS_CC.read_text(encoding="utf-8")
    masks_h = MASKS_H.read_text(encoding="utf-8")
    build_gn = BUILD_GN.read_text(encoding="utf-8")

    assert "SetPaintToLayer(ui::LAYER_TEXTURED);" in masks_cc
    assert "layer()->SetFillsBoundsOpaquely(false);" in masks_cc
    assert "SetCanProcessEventsWithinSubtree(false);" in masks_cc
    assert "GetViewAccessibility().SetIsInvisible(true);" in masks_cc
    assert "SkPathFillType::kWinding" in masks_cc
    assert "SkPathFillType::kEvenOdd" not in masks_cc
    assert "ComputeCornerSpandrelSpec" in masks_cc
    assert "MirrorInsetCornerForPaint" in masks_cc
    assert "flags.setAntiAlias(true);" in masks_cc
    assert "MirrorContainerInTileForPaint" in masks_cc
    assert "base::i18n::IsRTL()" in masks_cc
    assert 'source_set("zan_inset_corners")' in build_gn
    assert '"zan_inset_corner_masks.cc"' in build_gn
    assert '"zan_inset_corner_policy.h"' in build_gn
    assert "class ZanInsetCornerMasks" in masks_h

    compiler = os.environ.get("CXX", "clang++")
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = pathlib.Path(tmp)
        # 1. Policy geometry unit test
        src = tmp_path / "policy_test.cc"
        exe = tmp_path / "policy_bin"
        src.write_text(POLICY_HARNESS, encoding="utf-8")
        subprocess.run(
            [
                compiler,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{ZAN_DIR}",
                str(src),
                "-o",
                str(exe),
            ],
            check=True,
        )
        res1 = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
        print(res1.stdout.strip())

        # 2. Real production `zan_inset_corner_masks.cc`
        stub_inc = tmp_path / "stubs"
        for rel, content in STUB_HEADERS.items():
            p = stub_inc / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")
        rt_src = tmp_path / "runtime_test.cc"
        rt_exe = tmp_path / "runtime_bin"
        rt_src.write_text(RUNTIME_HARNESS, encoding="utf-8")
        subprocess.run(
            [
                compiler,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{ROOT / 'engine/overlay'}",
                f"-I{stub_inc}",
                str(MASKS_CC),
                str(rt_src),
                "-o",
                str(rt_exe),
            ],
            check=True,
        )
        res2 = subprocess.run([str(rt_exe)], check=True, capture_output=True, text=True)
        print(res2.stdout.strip())

        # 3. Real extracted `multi_contents_view.cc` V4 anonymous-namespace helpers
        run_mcv_v4_helper_probe(compiler, tmp_path)
        print("INSET_CORNER_MASKS_TEST_PASS")


if __name__ == "__main__":
    main()
