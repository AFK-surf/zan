#!/usr/bin/env python3
"""Exercise the timer decision with both tab strip regions alive."""
from cpp_host_harness import REPO_ROOT, compile_and_run, extract_braced, extract_slice

patch = (REPO_ROOT / "engine/patches/0004-sidebar-and-frame.patch").read_text()
src = "\n".join(line[1:] for line in patch.splitlines() if line.startswith((" ", "+")))
replaced = extract_braced(src, "bool VerticalTabStripRegionView::ReplacesNativeTabs()")
consumer = extract_braced(src, "bool HasNativeTabConsumer(")
decision = extract_slice(src, "void BrowserView::UpdateLoadingAnimations(bool is_visible) {",
                         "  if (should_animate == IsLoadingAnimationRunning())")
assert src.count("HasNativeTabConsumer(this, vertical_tab_strip_region_view_.get())") == 2
assert "GetFrameView()->OnTabStripStateChanged();\n  UpdateLoadingAnimations(" in src
assert "if (selection.active_tab_changed()) {\n    if (ShouldShowWindowIcon()) {\n      UpdateLoadingAnimations(" in src

compile_and_run(r"""
#include <cassert>
struct Tab {
  bool loading;
  bool IsLoading() { return loading; }
};
struct Browser {
  bool member, needs_tabs;
  Tab* active;
  Browser* GetTabStripModel() { return this; }
  bool TabsNeedLoadingUI() { return needs_tabs; }
  Tab* GetActiveWebContents() { return active; }
};
namespace zan {
constexpr int kZanShellViewId = 42;
bool IsMemberBrowser(Browser* browser) { return browser->member; }
}
struct BrowserView;
struct VerticalTabStripRegionView {
  BrowserView* owner;
  bool shell;
  BrowserView* browser_view() const { return owner; }
  bool GetViewByID(int id) const { return id == zan::kZanShellViewId && shell; }
  bool ReplacesNativeTabs() const;
};
struct BrowserView {
  Browser* browser_;
  VerticalTabStripRegionView vertical{this, false};
  struct { VerticalTabStripRegionView* get() { return ptr; }
           VerticalTabStripRegionView* ptr; } vertical_tab_strip_region_view_{&vertical};
  bool supports, selected, icon, running;
  Browser* browser() { return browser_; }
  bool GetSupportsTabStrip() { return supports; }
  void* tab_strip_view() { return selected ? static_cast<void*>(&vertical) : this; }
  bool ShouldShowWindowIcon() { return icon; }
  void UpdateLoadingAnimations(bool);
};
""" + replaced + consumer + decision + r"""
  running = should_animate;
}
int main() {
  Tab tab{};
  Browser browser{};
  BrowserView view{};
  view.browser_ = &browser;
  for (int state = 0; state < 1024; ++state) {
    bool visible = state & 1;
    view.supports = state & 2;
    view.selected = state & 4;
    view.vertical.shell = state & 8;
    browser.member = state & 16;
    browser.needs_tabs = state & 32;
    view.icon = state & 64;
    tab.loading = state & 128;
    browser.active = (state & 256) ? &tab : nullptr;
    view.vertical_tab_strip_region_view_.ptr = (state & 512) ? &view.vertical : nullptr;
    const bool replaced = (state & 512) && view.selected && (browser.member || view.vertical.shell);
    const bool tabs = view.supports && !replaced && browser.needs_tabs;
    const bool icon = view.icon && browser.active && tab.loading;
    view.UpdateLoadingAnimations(visible);
    assert(view.running == (visible && (tabs || icon)));
    view.UpdateLoadingAnimations(false);
    assert(!view.running);
    view.UpdateLoadingAnimations(true);
    assert(view.running == (tabs || icon));
  }
}
""", "loading_consumers")
