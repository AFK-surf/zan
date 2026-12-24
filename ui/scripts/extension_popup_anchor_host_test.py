#!/usr/bin/env python3
"""Offline stub test compiling ZanShellView::PrepareExtensionPopupAnchor from zan_shell_view.cc.

Verifies that extension popup anchor clamping:
  1. Uses the top-level browser window's client area bounds (allowing narrow-left
     and right-docked popupV1 anchors to sit outside the sidebar strip).
  2. Converts screen-oriented clamped x via GetMirroredXWithWidthInView(rect.x, rect.w)
     for valid sizes so RTL child-view mirroring restores the exact screen coordinate,
     while keeping logical trailing x for w <= 0 || h <= 0 fallback.
  3. Falls back to the shell view's own (0, 0, width(), height()) when the top-level
     widget is absent or empty.
"""

from pathlib import Path

from cpp_host_harness import compile_and_run, extract_slice

ROOT = Path(__file__).resolve().parents[2]
SHELL_CC = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc").read_text(
    encoding="utf-8"
)
PREPARE_FN = extract_slice(
    SHELL_CC,
    "views::View* ZanShellView::PrepareExtensionPopupAnchor(",
    "\n}\n",
    include_end=True,
)

HARNESS = (
    r"""
#include <cassert>
#include <memory>

#include "chrome/browser/ui/zan/zan_extensions_policy.h"

namespace gfx {
struct Point {
  int x_ = 0;
  int y_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
};

struct Rect {
  int x_ = 0;
  int y_ = 0;
  int w_ = 0;
  int h_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  Point origin() const { return Point{x_, y_}; }
};
}  // namespace gfx

namespace zan {
class ZanShellView;
}  // namespace zan

namespace views {
class Widget {
 public:
  Widget* top_level = nullptr;
  gfx::Rect client_area;
  Widget* GetTopLevelWidget() { return top_level; }
  gfx::Rect GetClientAreaBoundsInScreen() const { return client_area; }
};

class View {
 public:
  Widget* widget = nullptr;
  const zan::ZanShellView* parent_shell = nullptr;
  int bound_x = 0;
  int bound_y = 0;
  int bound_w = 0;
  int bound_h = 0;
  int set_bounds_calls = 0;

  Widget* GetWidget() { return widget; }
  void SetBounds(int x, int y, int w, int h) {
    bound_x = x;
    bound_y = y;
    bound_w = w;
    bound_h = h;
    ++set_bounds_calls;
  }
  gfx::Rect GetBoundsInScreen() const;
};
}  // namespace views

namespace zan {

class ZanShellView {
 public:
  int width_ = 0;
  int height_ = 0;
  bool is_rtl_ = false;
  gfx::Rect bounds_in_screen_;
  std::unique_ptr<views::View> extension_popup_anchor_;

  int width() const { return width_; }
  int height() const { return height_; }
  bool is_rtl() const { return is_rtl_; }
  gfx::Rect GetBoundsInScreen() const { return bounds_in_screen_; }
  int GetMirroredXWithWidthInView(int x, int w) const {
    return is_rtl_ ? (width_ - x - w) : x;
  }

  views::View* PrepareExtensionPopupAnchor(int x, int y, int w, int h);
};

"""
    + PREPARE_FN
    + r"""
}  // namespace zan

namespace views {
gfx::Rect View::GetBoundsInScreen() const {
  assert(parent_shell != nullptr);
  const gfx::Point origin = parent_shell->GetBoundsInScreen().origin();
  const int physical_x = parent_shell->is_rtl()
                             ? (parent_shell->width() - bound_x - bound_w)
                             : bound_x;
  return gfx::Rect{origin.x() + physical_x, origin.y() + bound_y, bound_w,
                   bound_h};
}
}  // namespace views

namespace {

void AttachAnchor(zan::ZanShellView& shell, views::Widget* widget) {
  shell.extension_popup_anchor_ = std::make_unique<views::View>();
  shell.extension_popup_anchor_->widget = widget;
  shell.extension_popup_anchor_->parent_shell = &shell;
}

}  // namespace

int main() {
  using zan::ZanShellView;

  // 1. Null anchor or null widget returns nullptr cleanly.
  {
    ZanShellView shell;
    assert(shell.PrepareExtensionPopupAnchor(10, 20, 28, 28) == nullptr);
    shell.extension_popup_anchor_ = std::make_unique<views::View>();
    assert(shell.PrepareExtensionPopupAnchor(10, 20, 28, 28) == nullptr);
    assert(shell.extension_popup_anchor_->set_bounds_calls == 0);
  }

  for (const bool is_rtl : {false, true}) {
    // 2. Narrow left sidebar (width=120, client [100,1500) x [40,940),
    //    origin=(108, 72) -> min_x=-8, min_y=-32).
    {
      views::Widget top;
      top.client_area = gfx::Rect{100, 40, 1400, 900};
      views::Widget child;
      child.top_level = &top;

      ZanShellView shell;
      shell.width_ = 120;
      shell.height_ = 800;
      shell.is_rtl_ = is_rtl;
      shell.bounds_in_screen_ = gfx::Rect{108, 72, 120, 800};
      AttachAnchor(shell, &child);

      // popupV1 protruding right of narrow sidebar (x=210 > 120) and above
      // sidebar top (y=-20 inside non-zero min_y=-32).
      views::View* anchor = shell.PrepareExtensionPopupAnchor(210, -20, 28, 28);
      assert(anchor == shell.extension_popup_anchor_.get());
      gfx::Rect scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 318 && scr.y() == 52 && scr.width() == 28 &&
             scr.height() == 28);

      // Out-of-bounds right/top clamps to browser client edges [100, 1500-28] x [40, 940-28].
      shell.PrepareExtensionPopupAnchor(5000, -100, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 1472 && scr.y() == 40 && scr.width() == 28 &&
             scr.height() == 28);

      // Out-of-bounds left/bottom clamps to browser client edges.
      shell.PrepareExtensionPopupAnchor(-500, 5000, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 100 && scr.y() == 912 && scr.width() == 28 &&
             scr.height() == 28);

      // Invalid size fallback (w <= 0 || h <= 0) keeps logical trailing:
      // LTR -> right trailing (origin.x + 84 = 192), RTL -> visual left trailing (origin.x + 8 = 116).
      shell.PrepareExtensionPopupAnchor(0, 0, 0, 0);
      scr = anchor->GetBoundsInScreen();
      const int expected_fb_x = is_rtl ? (108 + 8) : (108 + 84);
      assert(scr.x() == expected_fb_x && scr.y() == 72 + 8 &&
             scr.width() == 28 && scr.height() == 28);
    }

    // 3. Right-docked sidebar (width=180, client [100,1500) x [40,940),
    //    origin=(1320, 40) -> min_x=-1220): negative x=-140 must land at
    //    screen x=1180 in BOTH LTR and RTL (never mirrored to 1612!).
    {
      views::Widget top;
      top.client_area = gfx::Rect{100, 40, 1400, 900};
      views::Widget child;
      child.top_level = &top;

      ZanShellView shell;
      shell.width_ = 180;
      shell.height_ = 800;
      shell.is_rtl_ = is_rtl;
      shell.bounds_in_screen_ = gfx::Rect{1320, 40, 180, 800};
      AttachAnchor(shell, &child);

      views::View* anchor = shell.PrepareExtensionPopupAnchor(-140, 64, 28, 28);
      assert(anchor == shell.extension_popup_anchor_.get());
      gfx::Rect scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 1180 && scr.y() == 104 && scr.width() == 28 &&
             scr.height() == 28);

      // Left edge of browser window clamps to client.x() = 100.
      shell.PrepareExtensionPopupAnchor(-2000, 64, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 100 && scr.y() == 104);

      // Right edge of browser window clamps to client.x() + 1400 - 28 = 1472.
      shell.PrepareExtensionPopupAnchor(500, 64, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 1472 && scr.y() == 104);
    }

    // 4. Negative screen origin (secondary monitor left of primary:
    //    client [-1400, -120) x [-100, 700), right sidebar origin=(-300, -68),
    //    min_x=-1100, min_y=-32).
    {
      views::Widget top;
      top.client_area = gfx::Rect{-1400, -100, 1280, 800};
      views::Widget child;
      child.top_level = &top;

      ZanShellView shell;
      shell.width_ = 180;
      shell.height_ = 740;
      shell.is_rtl_ = is_rtl;
      shell.bounds_in_screen_ = gfx::Rect{-300, -68, 180, 740};
      AttachAnchor(shell, &child);

      views::View* anchor = shell.PrepareExtensionPopupAnchor(-140, -10, 28, 28);
      assert(anchor == shell.extension_popup_anchor_.get());
      gfx::Rect scr = anchor->GetBoundsInScreen();
      assert(scr.x() == -440 && scr.y() == -78 && scr.width() == 28 &&
             scr.height() == 28);

      // Clamps to secondary monitor window left/top (-1400, -100).
      shell.PrepareExtensionPopupAnchor(-3000, -200, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == -1400 && scr.y() == -100);

      // Clamps to secondary monitor window right/bottom (-1400+1280-28=-148, -100+800-28=672).
      shell.PrepareExtensionPopupAnchor(1000, 2000, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == -148 && scr.y() == 672);
    }

    // 5. Fallback when GetTopLevelWidget() is nullptr -> clamps to (0, 0, width(), height()).
    {
      views::Widget child;
      child.top_level = nullptr;

      ZanShellView shell;
      shell.width_ = 120;
      shell.height_ = 800;
      shell.is_rtl_ = is_rtl;
      shell.bounds_in_screen_ = gfx::Rect{108, 40, 120, 800};
      AttachAnchor(shell, &child);

      views::View* anchor = shell.PrepareExtensionPopupAnchor(210, 52, 28, 28);
      assert(anchor == shell.extension_popup_anchor_.get());
      gfx::Rect scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 108 + 92 && scr.y() == 40 + 52 &&
             scr.width() == 28 && scr.height() == 28);

      shell.PrepareExtensionPopupAnchor(-140, 52, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 108 && scr.y() == 40 + 52);
    }

    // 6. Fallback when GetClientAreaBoundsInScreen().IsEmpty() -> clamps to (0, 0, width(), height()).
    {
      views::Widget top;
      top.client_area = gfx::Rect{100, 40, 0, 0};
      views::Widget child;
      child.top_level = &top;

      ZanShellView shell;
      shell.width_ = 120;
      shell.height_ = 800;
      shell.is_rtl_ = is_rtl;
      shell.bounds_in_screen_ = gfx::Rect{108, 40, 120, 800};
      AttachAnchor(shell, &child);

      views::View* anchor = shell.PrepareExtensionPopupAnchor(210, 52, 28, 28);
      assert(anchor == shell.extension_popup_anchor_.get());
      gfx::Rect scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 108 + 92 && scr.y() == 40 + 52 &&
             scr.width() == 28 && scr.height() == 28);

      shell.PrepareExtensionPopupAnchor(-140, 52, 28, 28);
      scr = anchor->GetBoundsInScreen();
      assert(scr.x() == 108 && scr.y() == 40 + 52);
    }
  }

  return 0;
}
"""
)

compile_and_run(HARNESS, "extension_popup_anchor_host")
print("extension_popup_anchor_host_test: ok")
