"""Run the layout's push code on stub rectangles, and hold the host's wiring of a sidebar panel's push to one policy."""
from pathlib import Path

from cpp_host_harness import compile_and_run, extract_slice
from patch_sources import patch_source

ROOT = Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"

layout = patch_source("chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.cc")
push = extract_slice(layout, "zan_sidebar_push =\n", "unclipped_contents_region.Offset(dx, 0);\n      }", include_end=True)
# (after the strip took its own width from the client area, before the strip and anything beside it are placed)
assert layout.index("params.InsetHorizontal(zan_rail_inset") < layout.index(push)
assert layout.index(push) < layout.index("layout.AddChild(views().vertical_tab_strip_region_view")
assert "SetZanSidebarPushDip(\n        zan_sidebar_push);" in layout

compile_and_run(r"""
#include <cassert>

#include "chrome/browser/ui/zan/zan_sidebar_push_policy.h"

namespace gfx {
struct Rect {
  int x_, y_, w_, h_;
  int x() const { return x_; }
  int width() const { return w_; }
  int right() const { return x_ + w_; }
  void set_x(int x) { x_ = x; }
  void set_width(int w) { w_ = w; }
  void Offset(int dx, int dy) { x_ += dx; y_ += dy; }
};
}
struct Params { gfx::Rect visual_client_area; };
struct Region {
  int asked;
  int ZanSidebarPushForLayout(int client, int strip, bool docked) const {
    return zan::ClampSidebarPushDip(asked, client, strip, docked);
  }
};
struct Views { Region* vertical_tab_strip_region_view; };
Region region;
Views views() { return {&region}; }

struct Laid { gfx::Rect strip, page; int push; };
Laid Lay(int client_w, int strip_w, int asked, bool zan_on_right, bool zan_expanded_settled, bool zan_rail_below_toolbar) {
  region.asked = asked;
  const Params browser_params{{0, 0, client_w, 800}};
  // (as the layout leaves them: the strip at its side, the rest of the client area beside it)
  gfx::Rect vertical_tab_strip_bounds{zan_on_right ? client_w - strip_w : 0, 0, strip_w, 800};
  Params params{{zan_on_right ? 0 : strip_w, 0, client_w - strip_w, 800}};
  gfx::Rect unclipped_contents_region = params.visual_client_area;
  int zan_sidebar_push = 0;
  """ + push + r"""
  assert(unclipped_contents_region.x() == params.visual_client_area.x());
  return {vertical_tab_strip_bounds, params.visual_client_area, zan_sidebar_push};
}

int main() {
  for (bool right : {false, true}) {
    // Nothing asked, or a sidebar not docked at rest: the layout is Chromium's own.
    struct Case { int asked; bool settled, below; };
    for (const Case c : {Case{0, true, false}, Case{176, false, false}, Case{176, true, true}}) {
      const Laid l = Lay(1440, 240, c.asked, right, c.settled, c.below);
      assert(l.push == 0 && l.strip.width() == 240 && l.page.width() == 1200);
      assert(l.strip.x() == (right ? 1200 : 0) && l.page.x() == (right ? 0 : 240));
    }
    // Asked: the strip is that much wider, the page as wide as it was and moved by as much, its far side past the
    // window's edge; the two still meet.
    for (int asked : {1, 176, 900, 5000}) {
      const Laid l = Lay(1440, 240, asked, right, true, false);
      assert(l.push == (asked < 1152 ? asked : 1152));
      assert(l.strip.width() == 240 + l.push && l.page.width() == 1200);
      if (right) {
        assert(l.strip.right() == 1440 && l.page.right() == l.strip.x() && l.page.x() == -l.push);
        assert(l.page.right() >= zan::kSidebarPushMinPageVisibleDip);
      } else {
        assert(l.strip.x() == 0 && l.page.x() == l.strip.right() && l.page.right() == 1440 + l.push);
        assert(1440 - l.page.x() >= zan::kSidebarPushMinPageVisibleDip);
      }
    }
  }
}
""", "sidebar_push")

# The strip says how far, by the one policy, never for a floating card or a member window; it keeps its own width
# against a drag while the push shows, and tells the shell how wide it is without the push before sizing it.
region = patch_source("chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc")
ask = extract_slice(region, "int VerticalTabStripRegionView::ZanSidebarPushForLayout(", "\n}\n")
assert "zan::ClampSidebarPushDip(" in ask and "sidebar_push_shown_dip()" in ask
assert "!is_expanded_on_hover_" in ask and "!zan::IsMemberBrowser(" in ask
resize = extract_slice(region, "void VerticalTabStripRegionView::OnResize(", "FloatingOrigin()")
assert "sidebar_push_active()" in resize and "return;" in resize.split("sidebar_push_active()")[1]
laid = extract_slice(region, "void VerticalTabStripRegionView::LayoutZanSidebar(", "\n}\n")
assert laid.index("SetSidebarPushLaidOut(0);") < laid.index("zan_shell->SetSidebarPushLaidOut(\n")
said = laid.index("zan_shell->SetSidebarPushLaidOut(\n")
assert "shell_layout.w - zan_sidebar_push_dip_" in laid[said:] and "!floating_geometry" in laid[said:]
assert said < laid.index("zan_shell->SetBoundsRect(gfx::Rect(shell_layout.x")

# The shell view moves by the policy's own state and lays the window out again on every step; the sidebar takes the
# ask, says the capability and, while a push shows, the docked width.
shell = (ZAN / "zan_shell_view.cc").read_text(encoding="utf-8")
set_push = extract_slice(shell, "void ZanShellView::SetSidebarPush(", "\n}\n")
assert "sidebar_push_.Retarget(" in set_push and "sidebar_push_slide_.Show();" in set_push and "InvalidateLayout();" in set_push
step = extract_slice(shell, "void ZanShellView::AnimationProgressed(", "\n}\n")
assert "InvalidateLayout();" in step
assert "base::Milliseconds(kSidebarPushSlideMs)" in shell
said_once = extract_slice(shell, "void ZanShellView::SetSidebarPushLaidOut(", "\n}\n")
assert "sidebar_push_docked_width_dip_ == safe" in said_once and "PushSnapshot();" in said_once
sidebar = (ZAN / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
invoke = extract_slice(sidebar, 'if (method == "setSidebarPush") {', 'if (method == "setSidebarMode") {')
assert 'params.FindInt("extra")' in invoke and "*extra < 0" in invoke and "shell_view_->SetSidebarPush(*extra);" in invoke
assert 'caps.Set("sidebarPushV1", true);' in sidebar
assert 'snap.Set("sidebarPushDocked",' in sidebar
print("sidebar_push_test: ok")
