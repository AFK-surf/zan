#!/usr/bin/env python3
"""Collapsing the sidebar with pinned tabs must never divide by zero (Windows x86-64 #DE crash).

1. Compiles pinned Chromium's `PinnedTabContainerViewVerticalLayout::CalculateProposedLayout` from both sides of its
   hunk in `engine/patches/0004-sidebar-and-frame.patch` (the hunk carries the whole function, `git diff -W`):
   the pinned pre-image divides by a zero `children_on_row` at a 4 DIP collapsing width, the patched one stays
   non-negative over every width 0..240, child count 0..10, split or not, in every collapse state, and keeps the
   pinned result wherever the pre-image neither divided by zero nor gave a negative width (widths under the 12 DIP
   padding).
2. Compiles the patched `VerticalTabStripRegionView::CalculateProposedLayout` short-circuit: when Zan replaces the
   native tabs (shell or member browser) the native children are hidden with empty bounds and never measured;
   otherwise the native layout still runs.
"""
import re

from cpp_host_harness import compile_and_run, extract_braced, upto
from patch_sources import ROOT, patch_source

PINNED = "chrome/browser/ui/views/tabs/common/pinned_tab_container_view_vertical_layout.cc"
VTS = "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc"
SIG = "PinnedTabContainerViewVerticalLayout::CalculateProposedLayout("
DIVISION = "std::floor(available_width / children_on_row)"


def pinned_sides():
    """(pre-image, post-image) of the pinned layout's hunk in the sidebar patch."""
    patch = (ROOT / "engine/patches/0004-sidebar-and-frame.patch").read_text(encoding="utf-8")
    block = next(b for b in re.split(r"^(?=diff --git )", patch, flags=re.M)
                 if b.startswith(f"diff --git a/{PINNED} b/{PINNED}\n"))
    hunks = re.split(r"^@@ [^\n]*@@[^\n]*\n", block, flags=re.M)[1:]
    assert len(hunks) == 1, "the pinned layout patch must stay one whole-function hunk (git diff -W)"
    lines = hunks[0].splitlines(True)
    old = "".join(line[1:] for line in lines if line[:1] in (" ", "-"))
    new = "".join(line[1:] for line in lines if line[:1] in (" ", "+"))
    assert new == patch_source(PINNED)
    return old, new


def instrumented(source, name):
    """The function as `<name>`, its one division routed through Div() so a zero divisor is counted, not raised."""
    body = "views::ProposedLayout " + extract_braced(source, SIG)
    assert body.count(DIVISION) == 1, "the extra-space division moved"
    body = body.replace(DIVISION, "std::floor(Div(available_width, children_on_row))")
    return body.replace(SIG, f"PinnedTabContainerViewVerticalLayout::{name}(", 1)


PINNED_HARNESS = r"""
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <vector>

namespace {
int g_zero_divisions = 0;
int Div(int a, int b) {
  if (b == 0) {
    ++g_zero_divisions;
    return 0;
  }
  return a / b;
}
void Check(bool ok, const char* msg, int width, int n, int split, int state) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s (width=%d children=%d split=%d state=%d)\n", msg, width, n, split, state);
    std::exit(1);
  }
}
}  // namespace

namespace gfx {
struct Point {
  int x_ = 0, y_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
};
struct Size {
  int w = 0, h = 0;
  Size() = default;
  Size(int width, int height) : w(width), h(height) {}
  int width() const { return w; }
  int height() const { return h; }
};
struct Rect {
  int x_ = 0, y_ = 0, w = 0, h = 0;
  Rect() = default;
  explicit Rect(Size s) : w(s.w), h(s.h) {}
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w; }
  int height() const { return h; }
  void set_x(int v) { x_ = v; }
  void set_y(int v) { y_ = v; }
  void set_width(int v) { w = v; }
};
}  // namespace gfx

namespace views {
struct SizeBound {
  std::optional<int> v;
  bool is_bounded() const { return v.has_value(); }
  int value() const { return *v; }
  int value_or(int d) const { return v.value_or(d); }
};
struct SizeBounds {
  SizeBound w, h;
  SizeBounds() = default;
  SizeBounds(std::optional<int> width, std::optional<int> height) : w{width}, h{height} {}
  SizeBound width() const { return w; }
  SizeBound height() const { return h; }
};
struct View {
  gfx::Size GetPreferredSize(const SizeBounds& bounds) const { return {bounds.width().value_or(0), 32}; }
};
struct ChildLayout {
  View* child_view;
  bool visible;
  gfx::Rect bounds;
  ChildLayout(View* v, bool vis, gfx::Rect b) : child_view(v), visible(vis), bounds(b) {}
};
struct ProposedLayout {
  gfx::Size host_size;
  std::vector<ChildLayout> child_layouts;
};
}  // namespace views

namespace tabs {
enum class VerticalTabStripCollapseState { kExpanded, kCollapsing, kCollapsed };
}

enum class LayoutConstant { kVerticalTabMinWidth, kVerticalTabStripHorizontalPadding };
// Pinned Chromium 160.0.8195.19 chrome/browser/ui/layout_constants.cc.
int GetLayoutConstant(LayoutConstant c) {
  return c == LayoutConstant::kVerticalTabMinWidth ? 32 : 12;
}

struct TabCollectionNode {
  enum class Type { TAB, SPLIT };
  using ChildViews = std::vector<views::View*>;
  Type type_ = Type::TAB;
  Type type() const { return type_; }
  std::vector<TabCollectionNode*> nodes;
  ChildViews views;
  const std::vector<TabCollectionNode*>& children() const { return nodes; }
  ChildViews GetDirectChildren() const { return views; }
};

struct DragData {
  bool should_hide = false;
  bool should_float = false;
  gfx::Point offset;
};

class PinnedTabContainerView {
 public:
  static constexpr int kTabPadding = 4;
  TabCollectionNode* collection_node_ = nullptr;
  tabs::VerticalTabStripCollapseState state = tabs::VerticalTabStripCollapseState::kExpanded;
  tabs::VerticalTabStripCollapseState GetTabStripCollapseState() const { return state; }
  std::optional<DragData> GetVisualDataForDraggedView(const views::View&) const { return std::nullopt; }
};

class PinnedTabContainerViewVerticalLayout {
 public:
  ::PinnedTabContainerView host;
  const ::PinnedTabContainerView& PinnedTabContainerView() const { return host; }
  views::ProposedLayout Pinned(const views::SizeBounds& size_bounds) const;
  views::ProposedLayout Patched(const views::SizeBounds& size_bounds) const;
};

PINNED_DEFINITION
PATCHED_DEFINITION

int main() {
  using State = tabs::VerticalTabStripCollapseState;
  std::vector<views::View> views(10);
  TabCollectionNode split_node{TabCollectionNode::Type::SPLIT, {}, {}};
  PinnedTabContainerViewVerticalLayout layout;
  auto setup = [&](int n, bool split, State state) -> TabCollectionNode {
    TabCollectionNode node;
    for (int i = 0; i < n; ++i) node.views.push_back(&views[i]);
    if (split && n > 0) node.nodes.push_back(&split_node);
    layout.host.state = state;
    return node;
  };

  // The crash: collapsing to 4 DIP with six pinned tabs.
  {
    TabCollectionNode node = setup(6, false, State::kCollapsing);
    layout.host.collection_node_ = &node;
    g_zero_divisions = 0;
    layout.Pinned(views::SizeBounds(4, std::nullopt));
    Check(g_zero_divisions == 1, "pinned Chromium no longer divides by zero at 4 DIP", 4, 6, 0, 1);
    std::printf("pinned Chromium, width=4 children=6 kCollapsing: available_width / children_on_row with "
                "children_on_row == 0 (x86-64 IDIV raises #DE)\n");
  }

  int samples = 0, pinned_zero = 0, pinned_negative_widths = 0, compared = 0;
  for (int width = 0; width <= 240; ++width) {
    for (int n = 0; n <= 10; ++n) {
      for (int split = 0; split <= 1; ++split) {
        for (int s = 0; s <= 2; ++s) {
          TabCollectionNode node = setup(n, split, static_cast<State>(s));
          layout.host.collection_node_ = &node;
          const views::SizeBounds bounds(width, std::nullopt);
          g_zero_divisions = 0;
          const views::ProposedLayout patched = layout.Patched(bounds);
          ++samples;
          Check(g_zero_divisions == 0, "patched layout divided by zero", width, n, split, s);
          Check(n == 0 ? (patched.host_size.width() == 0 || patched.host_size.width() == width)
                       : (patched.host_size.width() == width),
                "host width is not the bounded width", width, n, split, s);
          Check(static_cast<int>(patched.child_layouts.size()) == n, "a child was dropped", width, n, split, s);
          for (const auto& child : patched.child_layouts) {
            Check(child.visible, "a pinned tab was hidden", width, n, split, s);
            Check(child.bounds.width() >= 0, "negative child width", width, n, split, s);
          }
          const views::ProposedLayout pinned = layout.Pinned(bounds);
          if (g_zero_divisions != 0) {
            ++pinned_zero;
            Check(width > 0 && width <= 8 && n > 0 && s != 2, "pinned zero division outside the narrow collapse",
                  width, n, split, s);
            continue;
          }
          bool pinned_negative = false;
          for (const auto& child : pinned.child_layouts) pinned_negative |= child.bounds.width() < 0;
          if (pinned_negative) {
            ++pinned_negative_widths;
            Check(width > 0 && width < 12, "pinned negative width outside the padding", width, n, split, s);
            continue;
          }
          // Wherever pinned Chromium was well defined, the patch keeps its result exactly.
          Check(pinned.host_size.width() == patched.host_size.width() &&
                    pinned.host_size.height() == patched.host_size.height() &&
                    pinned.child_layouts.size() == patched.child_layouts.size(),
                "host size or child count diverged from pinned Chromium", width, n, split, s);
          for (size_t i = 0; i < pinned.child_layouts.size(); ++i) {
            const auto& a = pinned.child_layouts[i].bounds;
            const auto& b = patched.child_layouts[i].bounds;
            Check(a.x() == b.x() && a.y() == b.y() && a.width() == b.width() && a.height() == b.height(),
                  "child bounds diverged from pinned Chromium", width, n, split, s);
          }
          ++compared;
        }
      }
    }
  }

  // Regular widths: a 240 DIP expanded sidebar fits six 34 DIP tabs on one row; a 48 DIP collapsed rail stacks
  // 36 DIP tabs one per row.
  {
    TabCollectionNode node = setup(6, false, State::kExpanded);
    layout.host.collection_node_ = &node;
    const auto wide = layout.Patched(views::SizeBounds(240, std::nullopt));
    for (const auto& child : wide.child_layouts) {
      Check(child.bounds.width() == 34 && child.bounds.y() == 0, "240 DIP: six 34 DIP tabs on one row", 240, 6, 0, 0);
    }
    node = setup(6, false, State::kCollapsed);
    const auto rail = layout.Patched(views::SizeBounds(48, std::nullopt));
    for (size_t i = 0; i < rail.child_layouts.size(); ++i) {
      Check(rail.child_layouts[i].bounds.width() == 36 && rail.child_layouts[i].bounds.x() == 0 &&
                rail.child_layouts[i].bounds.y() == static_cast<int>(i) * 36,
            "48 DIP collapsed: one 36 DIP tab per row", 48, 6, 0, 2);
    }
  }
  layout.host.collection_node_ = nullptr;
  std::printf("patched: %d layouts, none divided by zero or went negative (pinned Chromium: %d zero divisions, "
              "%d negative widths); the other %d matched pinned Chromium exactly\n",
              samples, pinned_zero, pinned_negative_widths, compared);
}
"""


def run_pinned_layout():
    old, new = pinned_sides()
    code = (PINNED_HARNESS.replace("PINNED_DEFINITION", instrumented(old, "Pinned"))
            .replace("PATCHED_DEFINITION", instrumented(new, "Patched")))
    compile_and_run(code, "vts_pinned_collapse_layout")


VTS_HARNESS = r"""
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <vector>

namespace {
void Check(bool ok, const char* msg, int state) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s (state=%d)\n", msg, state);
    std::exit(1);
  }
}
int g_measured = 0;
int g_native = 0;
}  // namespace

namespace gfx {
struct Size {
  int w = 0, h = 0;
  Size() = default;
  Size(int width, int height) : w(width), h(height) {}
  int width() const { return w; }
  int height() const { return h; }
};
struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
  bool IsEmpty() const { return w <= 0 || h <= 0; }
};
}  // namespace gfx

namespace views {
struct SizeBound {
  std::optional<int> v;
  int value_or(int d) const { return v.value_or(d); }
};
struct SizeBounds {
  SizeBound w, h;
  SizeBound width() const { return w; }
  SizeBound height() const { return h; }
};
struct View {
  gfx::Size GetPreferredSize(const SizeBounds& = {}) const {
    ++g_measured;
    return {200, 40};
  }
};
struct ChildLayout {
  View* child_view = nullptr;
  bool visible = false;
  gfx::Rect bounds;
};
struct ProposedLayout {
  gfx::Size host_size;
  std::vector<ChildLayout> child_layouts;
};
}  // namespace views

template <class T>
struct Owned {
  T* p = nullptr;
  T* get() const { return p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};

class VerticalTabStripRegionView {
 public:
  bool replaces = false;
  views::View top, content, organizer;
  Owned<views::View> top_button_container_{&top};
  Owned<views::View> content_area_view_{&content};
  Owned<views::View> organizer_panel_view_;
  bool ReplacesNativeTabs() const { return replaces; }
  views::View* tab_strip_view() const { return const_cast<views::View*>(&content); }
  // Stands in for pinned Chromium's native layout after the short-circuit: measures and shows the native views.
  views::ProposedLayout NativeLayout(const views::SizeBounds& size_bounds) const {
    ++g_native;
    views::ProposedLayout layout;
    const gfx::Size button = top_button_container_->GetPreferredSize(size_bounds);
    const gfx::Size strip = tab_strip_view()->GetPreferredSize();
    layout.host_size = {size_bounds.width().value_or(button.width()), button.height() + strip.height()};
    layout.child_layouts.push_back({top_button_container_.get(), true, {0, 0, button.width(), button.height()}});
    layout.child_layouts.push_back({content_area_view_.get(), true, {0, button.height(), strip.width(), strip.height()}});
    return layout;
  }
  views::ProposedLayout CalculateProposedLayout(const views::SizeBounds& size_bounds) const;
};

SHORT_CIRCUIT
  return NativeLayout(size_bounds);
}

int main() {
  VerticalTabStripRegionView view;
  for (int state = 0; state < 16; ++state) {
    view.replaces = state & 1;
    view.organizer_panel_view_.p = (state & 2) ? &view.organizer : nullptr;
    const std::optional<int> width = (state & 4) ? std::optional<int>(4) : std::nullopt;
    const std::optional<int> height = (state & 8) ? std::optional<int>(800) : std::nullopt;
    g_measured = g_native = 0;
    const views::ProposedLayout layout = view.CalculateProposedLayout({{width}, {height}});
    if (view.replaces) {
      Check(g_measured == 0 && g_native == 0, "replaced native tabs were measured", state);
      Check(layout.host_size.width() == width.value_or(0) && layout.host_size.height() == height.value_or(0),
            "host size is not the given bounds", state);
      Check(layout.child_layouts.size() == ((state & 2) ? 3u : 2u), "a native child is left to the old layout", state);
      Check(layout.child_layouts[0].child_view == &view.top && layout.child_layouts[1].child_view == &view.content,
            "native children out of order", state);
      if (state & 2) Check(layout.child_layouts[2].child_view == &view.organizer, "organizer panel missing", state);
      for (const auto& child : layout.child_layouts) {
        Check(!child.visible && child.bounds.IsEmpty() && child.bounds.x == 0 && child.bounds.y == 0,
              "a replaced native child is visible or has bounds", state);
      }
    } else {
      Check(g_native == 1 && g_measured == 2, "native tabs skipped the native layout", state);
      for (const auto& child : layout.child_layouts) Check(child.visible, "native child hidden", state);
    }
  }
  std::printf("VerticalTabStripRegionView: replaced native tabs hidden and never measured in 8 states; native "
              "layout kept in 8\n");
}
"""


def run_region_short_circuit():
    src = patch_source(VTS)
    head = upto(src, "views::ProposedLayout VerticalTabStripRegionView::CalculateProposedLayout(",
                "  // Get some constants that will be used for calculations.")
    assert "if (ReplacesNativeTabs()) {" in head and head.rstrip().endswith("}"), "short-circuit moved"
    compile_and_run(VTS_HARNESS.replace("SHORT_CIRCUIT", head), "vts_region_short_circuit")


if __name__ == "__main__":
    run_pinned_layout()
    run_region_short_circuit()
    print("PASS vts_pinned_collapse_test")
