"""Exercise the Windows overlay frame on a single reused HWND."""
from pathlib import Path

from cpp_host_harness import compile_and_run, extract_slice

source = Path(__file__).resolve().parents[2] / "engine/overlay/chrome/browser/ui/zan/zan_overlay_widget.cc"
apply_corners = extract_slice(
    source.read_text(encoding="utf-8"), "void ZanOverlayWidget::ApplyWindowCorners()", "\n}", include_end=True
)

compile_and_run(r"""
#include <cassert>
#include <cstdint>
#include <memory>

#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
using zan::ShouldUseFloatingWindowStyle;

#define BUILDFLAG(flag) flag
#define IS_WIN 1
using COLORREF = uint32_t;
constexpr COLORREF DWMWA_COLOR_NONE = 0xfffffffe;
constexpr COLORREF DWMWA_COLOR_DEFAULT = 0xffffffff;
enum DWM_WINDOW_CORNER_PREFERENCE { DWMWCP_DEFAULT, DWMWCP_DONOTROUND, DWMWCP_ROUND };
enum DWMWINDOWATTRIBUTE { DWMWA_WINDOW_CORNER_PREFERENCE, DWMWA_BORDER_COLOR };

namespace views {
struct Widget {
  bool maximized = false, fullscreen = false;
  bool IsMaximized() const { return maximized; }
  bool IsFullscreen() const { return fullscreen; }
  DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DEFAULT;
  COLORREF border = DWMWA_COLOR_DEFAULT;
};
Widget* HWNDForWidget(Widget* widget) { return widget; }
}

using HWND = views::Widget*;
void DwmSetWindowAttribute(HWND hwnd, DWMWINDOWATTRIBUTE attr,
                           const void* value, unsigned size) {
  if (attr == DWMWA_WINDOW_CORNER_PREFERENCE) {
    assert(size == sizeof(hwnd->corners));
    hwnd->corners = *static_cast<const DWM_WINDOW_CORNER_PREFERENCE*>(value);
  } else {
    assert(attr == DWMWA_BORDER_COLOR && size == sizeof(hwnd->border));
    hwnd->border = *static_cast<const COLORREF*>(value);
  }
}

struct ZanOverlayWidget {
  views::Widget browser;
  views::Widget* GetBrowserWidget() { return &browser; }
  std::unique_ptr<views::Widget> widget_ = std::make_unique<views::Widget>();
  struct { int generation; } popup_owner_{};
  bool floating_boost = false;
  bool mru_switcher = false;
  bool stage_ = false;
  bool IsFloatingBoost() const { return floating_boost; }
  bool IsMruSwitcher() const { return popup_owner_.generation == 0 && !stage_ && mru_switcher; }
  void ApplyWindowCorners();
};
""" + apply_corners + r"""

int main() {
  ZanOverlayWidget overlay;
  auto check = [&](int generation, DWM_WINDOW_CORNER_PREFERENCE corners,
                   COLORREF border) {
    overlay.popup_owner_.generation = generation;
    overlay.ApplyWindowCorners();
    assert(overlay.widget_->corners == corners);
    assert(overlay.widget_->border == border);
  };
  check(0, DWMWCP_ROUND, DWMWA_COLOR_DEFAULT);
  check(1, DWMWCP_DONOTROUND, DWMWA_COLOR_NONE);
  check(0, DWMWCP_ROUND, DWMWA_COLOR_DEFAULT);
  overlay.browser.maximized = true;
  check(2, DWMWCP_DONOTROUND, DWMWA_COLOR_NONE);
  check(0, DWMWCP_DONOTROUND, DWMWA_COLOR_DEFAULT);
  overlay.browser.maximized = false;
  overlay.browser.fullscreen = true;
  check(3, DWMWCP_DONOTROUND, DWMWA_COLOR_NONE);
  check(0, DWMWCP_DONOTROUND, DWMWA_COLOR_DEFAULT);
  overlay.browser.fullscreen = false;
  overlay.floating_boost = true;
  check(0, DWMWCP_DONOTROUND, DWMWA_COLOR_NONE);
  overlay.floating_boost = false;
  check(0, DWMWCP_ROUND, DWMWA_COLOR_DEFAULT);
  overlay.mru_switcher = true;
  check(0, DWMWCP_DONOTROUND, DWMWA_COLOR_NONE);
  overlay.mru_switcher = false;
  check(0, DWMWCP_ROUND, DWMWA_COLOR_DEFAULT);
  overlay.stage_ = true;
  check(0, DWMWCP_DONOTROUND, DWMWA_COLOR_NONE);
  overlay.stage_ = false;
  check(0, DWMWCP_ROUND, DWMWA_COLOR_DEFAULT);
}
""", "overlay_win_frame")
