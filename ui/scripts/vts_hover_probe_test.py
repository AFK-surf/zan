#!/usr/bin/env python3
"""Compiles the production `ZanVtsHelper` event and timer methods directly from
`engine/scripts/apply-patches.mjs` under BOTH Cocoa (`IS_MAC=1`) and Aura
(`IS_MAC=0`) builds and verifies:
  1. Left-edge 2 DIP trigger works identically when window origin != (0, 0) on
     both Cocoa (window-local root_location -> ConvertPointFromWidget) and Aura
     (screen-space root_location -> ConvertPointFromScreen).
  2. Turning `IsExpandOnHoverEnabled()` OFF suppresses BOTH hover timer arming
     and timer-fired expansion (`off == 0`).
  3. Exit poll routes collapse through `try_collapse_cb_` (`UpdateExpandOnHoverState(false)`),
     so active M159 locks (`keep_current_state_lock_count_ > 0`) prevent collapse
     and keep the exit poll running until unlocked.
"""
import os
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
CXX = os.environ.get("CXX", "clang++")


def extract_helper_methods() -> str:
    patch = (ROOT / "engine/scripts/apply-patches.mjs").read_text(encoding="utf-8")
    start = patch.index("  void ResetHoverTimers(", patch.index("class ZanVtsHelper"))
    end = patch.index("  raw_ptr<VerticalTabStripRegionView>", start)
    return patch[start:end].replace(" override", "").replace(" private:", " public:")


HARNESS = r'''
#include <cassert>
#include <cstdio>
#include <optional>
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#define BUILDFLAG(X) BUILDFLAG_##X
#define BUILDFLAG_IS_MAC TEST_IS_MAC
#define FROM_HERE 0

namespace gfx {
struct Point {
  int X = 0;
  int Y = 0;
  int x() const { return X; }
  int y() const { return Y; }
};
}  // namespace gfx

namespace base {
int now = 0;
namespace i18n {
inline bool g_is_rtl = false;
inline bool IsRTL() { return g_is_rtl; }
}  // namespace i18n
struct TimeTicks {
  int t = 0;
  static TimeTicks Now() { return {now}; }
};
int operator-(TimeTicks a, TimeTicks b) { return a.t - b.t; }
int Milliseconds(int v) { return v; }
template <class T> T* Unretained(T* v) { return v; }
template <class A, class B> int BindOnce(A, B) { return 0; }
}  // namespace base

namespace ui {
enum {
  EF_LEFT_MOUSE_BUTTON = 1,
  EF_RIGHT_MOUSE_BUTTON = 2,
  EF_MIDDLE_MOUSE_BUTTON = 4,
};
struct Event {
  gfx::Point p;
  int fl = 0;
  int flags() const { return fl; }
  bool IsLocatedEvent() const { return true; }
  const Event* AsLocatedEvent() const { return this; }
  gfx::Point root_location() const { return p; }
};
}  // namespace ui

struct Browser {
  int origin_x = 100;
  int width() const { return 1000; }
  int height() const { return 800; }
  int browser() const { return 1; }
};

namespace views {
struct View {
  static void ConvertPointFromScreen(Browser* b, gfx::Point* p) { p->X -= b->origin_x; }
  static void ConvertPointFromWidget(Browser* /*b*/, gfx::Point* /*p*/) {}
};
}  // namespace views

namespace display {
struct Screen {
  gfx::Point p;
  static Screen* Get() {
    static Screen s;
    return &s;
  }
  gfx::Point GetCursorScreenPoint() const { return p; }
};
}  // namespace display

namespace zan {
bool IsShellEnabled() { return true; }
bool IsMemberBrowser(int) { return false; }
}  // namespace zan

struct Widget {
  bool active = true;
  bool maximized = false;
  bool fullscreen = false;
  bool ShouldPaintAsActive() const { return active; }
  bool IsMaximized() const { return maximized; }
  bool IsFullscreen() const { return fullscreen; }
};

struct Vts {
  Widget w;
  Widget* GetWidget() { return &w; }
  struct Bounds {
    bool Contains(gfx::Point p) const { return p.x() >= 100 && p.x() < 340; }
  };
  Bounds GetBoundsInScreen() const { return {}; }
};

struct State {
  bool collapsed = true;
  bool expand_on_hover = true;
  bool IsCollapsed() const { return collapsed; }
  bool IsExpandOnHoverEnabled() const { return expand_on_hover; }
};

struct Timer {
  bool on = false;
  bool IsRunning() const { return on; }
  void Stop() { on = false; }
  void Start(int, int, int) { on = true; }
};

struct Harness {
  Browser b;
  Browser* browser_view_ = &b;
  Vts v;
  Vts* vts_ = &v;
  State s;
  State* state_controller_ = &s;
  bool expanded = false;
  bool lock_keep_state = false;
  int expand_calls = 0;
  int collapse_calls = 0;
  bool poll_stopped = false;

  struct IsExpandedCb {
    Harness* h;
    bool Run() const { return h->expanded; }
  } is_expanded_cb_{this};

  struct TryExpandCb {
    Harness* h;
    void Run() const {
      ++h->expand_calls;
      h->expanded = true;
    }
  } try_expand_cb_{this};

  struct TryCollapseCb {
    Harness* h;
    void Run() const {
      ++h->collapse_calls;
      if (!h->lock_keep_state) {
        h->expanded = false;
      }
    }
  } try_collapse_cb_{this};

  Timer edge_hover_timer_;
  Timer flyout_exit_timer_;
  std::optional<base::TimeTicks> outside_since_;
  void StopFlyoutExitPoll() {
    flyout_exit_timer_.Stop();
    poll_stopped = true;
    outside_since_.reset();
  }

  METHODS
};

int main() {
  Harness h;
  // 1. Physical left edge (x=1 inside window at origin_x=100):
  //    Cocoa delivers widget-local (1, 300); Aura delivers screen (101, 300).
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, 0});
#else
  h.OnEvent({{101, 300}, 0});
#endif
  assert(h.edge_hover_timer_.IsRunning());

  // Dragging across edge (mouse button held) must stop timer.
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, ui::EF_LEFT_MOUSE_BUTTON});
#else
  h.OnEvent({{101, 300}, ui::EF_LEFT_MOUSE_BUTTON});
#endif
  assert(!h.edge_hover_timer_.IsRunning());

  // 2. User explicitly disables Expand on hover -> neither OnEvent nor timer expands.
  h.s.expand_on_hover = false;
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, 0});
#else
  h.OnEvent({{101, 300}, 0});
#endif
  assert(!h.edge_hover_timer_.IsRunning());
  display::Screen::Get()->p = {101, 300};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 0 && !h.expanded);

  // Re-enable -> timer fire expands cleanly.
  h.s.expand_on_hover = true;
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 1 && h.expanded);

  // 3. M159 KeepCurrentState lock (e.g. link drag): CheckFlyoutExit routes
  //    through try_collapse_cb_ -> stays expanded and keeps poll alive!
  h.lock_keep_state = true;
  h.poll_stopped = false;
  display::Screen::Get()->p = {500, 300};
  base::now = 0;
  h.CheckFlyoutExit();
  base::now = 200;
  h.CheckFlyoutExit();
  assert(h.collapse_calls == 1);
  assert(h.expanded);
  assert(!h.poll_stopped);

  // Unlock -> next exit window collapses cleanly and stops poll.
  h.lock_keep_state = false;
  base::now = 300;
  h.CheckFlyoutExit();
  base::now = 500;
  h.CheckFlyoutExit();
  assert(h.collapse_calls == 2);
  assert(!h.expanded);
  assert(h.poll_stopped);

  // 4. Explicit RequestCollapse calls ResetHoverTimers -> cancels BOTH edge
  //    hover timer and flyout exit timer + outside_since_ immediately.
  h.edge_hover_timer_.Start(0, 0, 0);
  h.flyout_exit_timer_.Start(0, 0, 0);
  h.outside_since_ = base::TimeTicks{600};
  h.ResetHoverTimers();
  assert(!h.edge_hover_timer_.IsRunning());
  assert(!h.flyout_exit_timer_.IsRunning());
  assert(!h.outside_since_.has_value());

  // 5. Windowed mode vs maximized mode leading-edge hover trigger:
  //    Windowed (maximized=false) must enter inner [0, 10) strip to arm (x=-2
  //    alone never arms!), then moving onto Win32 HTLEFT border (x=-2) while
  //    armed MUST keep the 60ms dwell timer alive and expand; moving to x=-5
  //    or pressing a button cancels.
  h.expanded = false;
  h.s.collapsed = true;
  h.s.expand_on_hover = true;
  h.v.w.maximized = false;
  h.v.w.fullscreen = false;
  h.edge_hover_timer_.Stop();
#if TEST_IS_MAC
  h.OnEvent({{-2, 300}, 0});
#else
  h.OnEvent({{98, 300}, 0});
#endif
  assert(!h.edge_hover_timer_.IsRunning());
#if TEST_IS_MAC
  h.OnEvent({{9, 300}, 0});
#else
  h.OnEvent({{109, 300}, 0});
#endif
  assert(h.edge_hover_timer_.IsRunning());
  // Second OnEvent at x=-2 (outer slop) while armed keeps dwell timer alive:
#if TEST_IS_MAC
  h.OnEvent({{-2, 300}, 0});
#else
  h.OnEvent({{98, 300}, 0});
#endif
  assert(h.edge_hover_timer_.IsRunning());
  display::Screen::Get()->p = {98, 300};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 2 && h.expanded);
  // Dragging in outer slop or moving to x=-5 cancels an armed timer:
  h.expanded = false;
#if TEST_IS_MAC
  h.OnEvent({{9, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
  h.OnEvent({{-2, 300}, ui::EF_LEFT_MOUSE_BUTTON});
  assert(!h.edge_hover_timer_.IsRunning());
  h.OnEvent({{9, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
  h.OnEvent({{-5, 300}, 0});
  assert(!h.edge_hover_timer_.IsRunning());
#else
  h.OnEvent({{109, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
  h.OnEvent({{98, 300}, ui::EF_LEFT_MOUSE_BUTTON});
  assert(!h.edge_hover_timer_.IsRunning());
  h.OnEvent({{109, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
  h.OnEvent({{95, 300}, 0});
  assert(!h.edge_hover_timer_.IsRunning());
#endif
  display::Screen::Get()->p = {95, 300};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 2 && !h.expanded);
  // Maximized mode tightens strip back to 4 DIP and disallows outer slop even when armed:
  h.v.w.maximized = true;
#if TEST_IS_MAC
  h.OnEvent({{9, 300}, 0});
#else
  h.OnEvent({{109, 300}, 0});
#endif
  assert(!h.edge_hover_timer_.IsRunning());
#if TEST_IS_MAC
  h.OnEvent({{3, 300}, 0});
#else
  h.OnEvent({{103, 300}, 0});
#endif
  assert(h.edge_hover_timer_.IsRunning());
#if TEST_IS_MAC
  h.OnEvent({{-1, 300}, 0});
#else
  h.OnEvent({{99, 300}, 0});
#endif
  assert(!h.edge_hover_timer_.IsRunning());
  display::Screen::Get()->p = {99, 300};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 2 && !h.expanded);
  h.v.w.maximized = false;

  // 6. RTL leading-edge trigger: x=1 on left does NOT trigger; x=992 on right
  //    arms in windowed mode, second move to outer border x=1002 stays armed and expands!
  base::i18n::g_is_rtl = true;
  h.expanded = false;
  h.s.collapsed = true;
  h.s.expand_on_hover = true;
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, 0});
  assert(!h.edge_hover_timer_.IsRunning());
  h.OnEvent({{992, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
  h.OnEvent({{1002, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
#else
  h.OnEvent({{101, 300}, 0});
  assert(!h.edge_hover_timer_.IsRunning());
  h.OnEvent({{1092, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
  h.OnEvent({{1102, 300}, 0});
  assert(h.edge_hover_timer_.IsRunning());
#endif
  display::Screen::Get()->p = {1102, 300};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 3 && h.expanded);
  base::i18n::g_is_rtl = false;

  return 0;
}
'''


def run_flyout_region_probe(td: pathlib.Path, sanitize: list[str]) -> None:
    """Compile and execute production `SyncChildFlyoutRegion` from `zan_invar_view_win.cc`
    against a Win32 GDI mock verifying:
      1) Asymmetric top/bottom trailing radii (LTR & RTL) produce distinct top/bottom
         rounded region calls without GDI leaks;
      2) Failed unclip (`SetWindowRgn(child, nullptr, TRUE) == 0`) keeps cache dirty so
         the next sync retries and clears cleanly."""
    win_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc").read_text(encoding="utf-8")
    body = win_src[win_src.index("struct FlyoutRgnState"):win_src.index("void PositionChildHwnd")]
    probe = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <vector>

namespace base {
template <typename T>
class NoDestructor {
 public:
  T& operator*() { return val_; }
 private:
  T val_;
};
}  // namespace base

using HWND = void*;
using BOOL = int;
constexpr BOOL TRUE = 1;
constexpr int RGN_AND = 1;
constexpr int RGN_OR = 2;
constexpr int ERROR = 0;

struct MockRgn {
  int id = 0;
  bool deleted = false;
  bool owned_by_window = false;
  int kind = 0;  // 1=rect, 2=roundrect
  int l = 0, t = 0, r = 0, b = 0, rw = 0, rh = 0;
};
using HRGN = MockRgn*;

static std::vector<MockRgn*> g_rgns;
static int g_next_id = 1;
static int g_set_rgn_calls = 0;
static int g_fail_next_unclip = 0;
static HRGN g_window_rgn = nullptr;
static std::vector<std::pair<int, int>> g_round_radii;

HRGN CreateRectRgn(int l, int t, int r, int b) {
  auto* g = new MockRgn{g_next_id++, false, false, 1, l, t, r, b, 0, 0};
  g_rgns.push_back(g);
  return g;
}
HRGN CreateRoundRectRgn(int l, int t, int r, int b, int w, int h) {
  auto* g = new MockRgn{g_next_id++, false, false, 2, l, t, r, b, w, h};
  g_rgns.push_back(g);
  g_round_radii.push_back({w / 2, h / 2});
  return g;
}
BOOL DeleteObject(HRGN g) {
  assert(g && !g->deleted && !g->owned_by_window);
  g->deleted = true;
  return TRUE;
}
int CombineRgn(HRGN dst, HRGN s1, HRGN s2, int /*mode*/) {
  assert(dst && s1 && s2 && !dst->deleted && !s1->deleted && !s2->deleted);
  return 1;
}
static HWND g_parent_hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x9999));
static bool g_seq_valid = true;
static std::function<void()> g_on_set_rgn_unclip;
bool IsWindow(HWND) { return true; }
HWND GetParent(HWND) { return g_parent_hwnd; }
bool IsChildPlacementSeqCurrent(uintptr_t, uint64_t) { return g_seq_valid; }
int SetWindowRgn(HWND /*child*/, HRGN rgn, BOOL /*redraw*/) {
  ++g_set_rgn_calls;
  if (rgn == nullptr && g_fail_next_unclip > 0) {
    --g_fail_next_unclip;
    return 0;
  }
  if (rgn == nullptr && g_on_set_rgn_unclip) {
    auto cb = std::move(g_on_set_rgn_unclip);
    g_on_set_rgn_unclip = nullptr;
    cb();
  }
  if (g_window_rgn) {
    g_window_rgn->owned_by_window = false;
    g_window_rgn->deleted = true;
  }
  g_window_rgn = rgn;
  if (rgn) {
    rgn->owned_by_window = true;
  }
  return 1;
}

''' + body + r'''

int main() {
  HWND child = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x1234));
  // 1) LTR asymmetric top=18px, bottom=9px (e.g. 12/6 DIP @ 150% DPI):
  g_round_radii.clear();
  SyncChildFlyoutRegion(child, g_parent_hwnd, 1, 360, 1000, 18, 9, /*is_rtl=*/false);
  assert(g_set_rgn_calls == 1 && g_window_rgn != nullptr);
  assert(g_round_radii.size() == 2 && g_round_radii[0].first == 18 && g_round_radii[1].first == 9);

  // Cache hit: identical asymmetric state does not recreate HRGN.
  SyncChildFlyoutRegion(child, g_parent_hwnd, 1, 360, 1000, 18, 9, /*is_rtl=*/false);
  assert(g_set_rgn_calls == 1);

  // Changing bottom radius alone invalidates cache and updates HRGN.
  g_round_radii.clear();
  SyncChildFlyoutRegion(child, g_parent_hwnd, 1, 360, 1000, 18, 18, /*is_rtl=*/false);
  assert(g_set_rgn_calls == 2 && g_round_radii.size() == 2 && g_round_radii[1].first == 18);

  // RTL asymmetric top=18px, bottom=0px (only top rounded -> 1 roundrect call + 1 rect call):
  g_round_radii.clear();
  SyncChildFlyoutRegion(child, g_parent_hwnd, 1, 360, 1000, 18, 0, /*is_rtl=*/true);
  assert(g_set_rgn_calls == 3 && g_round_radii.size() == 1 && g_round_radii[0].first == 18);

  // Failed unclip retains cache so the next call retries and succeeds:
  g_fail_next_unclip = 1;
  SyncChildFlyoutRegion(child, g_parent_hwnd, 1, 360, 1000, 0, 0, /*is_rtl=*/true);
  assert(g_set_rgn_calls == 4 && g_window_rgn != nullptr);
  SyncChildFlyoutRegion(child, g_parent_hwnd, 1, 360, 1000, 0, 0, /*is_rtl=*/true);
  assert(g_set_rgn_calls == 5 && g_window_rgn == nullptr);

  // Re-entrant detach erasing ChildFlyoutRegions during SetWindowRgn(nullptr)
  // MUST NOT trigger iterator invalidation under ASan/UBSan:
  SyncChildFlyoutRegion(child, g_parent_hwnd, 2, 360, 1000, 18, 18, /*is_rtl=*/false);
  g_on_set_rgn_unclip = [&]() {
    ChildFlyoutRegions().erase(reinterpret_cast<uintptr_t>(child));
    g_seq_valid = false;
  };
  SyncChildFlyoutRegion(child, g_parent_hwnd, 2, 360, 1000, 0, 0, /*is_rtl=*/false);
  assert(ChildFlyoutRegions().empty());
  g_seq_valid = true;

  // Every allocated HRGN must be cleanly deleted (zero GDI leaks).
  for (MockRgn* g : g_rgns) {
    assert(g->deleted);
    delete g;
  }
  return 0;
}
'''
    src = td / "flyout_region_probe.cc"
    exe = td / "flyout_region_probe"
    src.write_text(probe, encoding="utf-8")
    subprocess.run(
        [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", *sanitize, str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)


def run_post_layout_radii_timing_probe(td: pathlib.Path, sanitize: list[str]) -> None:
    """Verify:
      1) BrowserView post-LayoutSuperclass sync gives the child HWND this exact
         frame's background radii across consecutive frames (12/6 -> 12/12 DIP)
         in LTR/RTL and suppresses M159's #D3E3FD VTS CustomCornersBackground +
         floating corners via layer opacity (0 visibility toggles / 0 layout loops
         over 120 settled frames);
      2) Extracted BrowserViewTabbedLayoutImpl pre-intersection VTS unclipped
         region fix (`ZAN_VTS_ZERO_DIP_SINGLE_REFLOW_V1`) produces 0/256 geometry
         mismatches across Win 150% DPI + Win 100% DPI (`kClipAndSingleReflow`)
         and macOS (`kRelayoutEveryFrame`) x LTR/RTL x none/trailing/leading
         SidePanel x 4 reveal levels (0, 0.5, 0.99, 1.0) x 8 VTS widths."""
    apply_src = (ROOT / "engine/scripts/apply-patches.mjs").read_text(encoding="utf-8")
    anchor = "  const v6PostLayoutBlock = `"
    start = apply_src.index(anchor) + len(anchor)
    end = apply_src.index("`;\n\n  if (out.includes(v5PostLayoutBlock))", start)
    full_v6_block = apply_src[start:end]
    split_tok = "  LayoutSuperclass<views::View>(this);\n"
    _, post_layout_snippet = full_v6_block.split(split_tok, 1)

    layout_anchor = "// ZAN_VTS_ZERO_DIP_SINGLE_REFLOW_V1"
    la_start = apply_src.index("      // Let the vertical tab strip animate out over the content.\n      if (vertical_tab_strip_animation.current_motion) {\n        clip_content_for_animation =\n            vertical_tab_strip_animation.is_expanding_or_collapsing();\n        " + layout_anchor)
    la_end = apply_src.index("      }`,", la_start) + len("      }")
    tabbed_layout_snippet = apply_src[la_start:la_end]

    probe = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <optional>
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace base::i18n {
static bool g_rtl = false;
bool IsRTL() { return g_rtl; }
}  // namespace base::i18n

namespace gfx {
struct Insets {
  int top = 0, left = 0, bottom = 0, right = 0;
  static Insets TLBR(int t, int l, int b, int r) { return {t, l, b, r}; }
};
struct Size {
  int w = 0, h = 0;
  int width() const { return w; }
  int height() const { return h; }
};
struct Rect {
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
  int right() const { return x_ + w_; }
  int bottom() const { return y_ + h_; }
  void Inset(const Insets& ins) {
    x_ += ins.left;
    y_ += ins.top;
    w_ -= (ins.left + ins.right);
    h_ -= (ins.top + ins.bottom);
  }
  void Intersect(const Rect& o) {
    int nx = std::max(x_, o.x_);
    int ny = std::max(y_, o.y_);
    int nr = std::min(right(), o.right());
    int nb = std::min(bottom(), o.bottom());
    x_ = nx;
    y_ = ny;
    w_ = std::max(0, nr - nx);
    h_ = std::max(0, nb - ny);
  }
};
}  // namespace gfx

namespace zan {
inline constexpr int kZanShellViewId = 42;
bool IsShellEnabled() { return true; }
bool IsMemberBrowser(const void*) { return false; }

class ZanShellView {
 public:
  bool flyout_layout_active() const { return active_; }
  bool GetVisible() const { return visible_; }
  void SetFlyoutLayoutActive(bool a) { active_ = a; }
  void SetFlyoutCornerRadii(int t, int b) { top_ = t; bottom_ = b; }
  bool active_ = true;
  bool visible_ = true;
  int top_ = 0;
  int bottom_ = 0;
};
}  // namespace zan

struct Corners {
  int top = 0;
  int bottom = 0;
  double upper_left() const { return base::i18n::g_rtl ? top : 0.0; }
  double upper_right() const { return base::i18n::g_rtl ? 0.0 : top; }
  double lower_left() const { return base::i18n::g_rtl ? bottom : 0.0; }
  double lower_right() const { return base::i18n::g_rtl ? 0.0 : bottom; }
};

struct CustomCornersBackground {
  Corners current;
  bool visible = true;
  void SetVisible(bool v) { visible = v; }
  std::optional<Corners> GetRoundedCornerRadii() const { return current; }
  template <typename T>
  T* AsA() { return this; }
};

struct MockLayer {
  float opacity = 1.0f;
  void SetOpacity(float o) { opacity = o; }
};

struct FloatingCornerView {
  bool visible = true;
  int visibility_changes = 0;
  MockLayer layer_;
  void SetVisible(bool v) {
    if (visible != v) {
      visible = v;
      ++visibility_changes;
    }
  }
  MockLayer* layer() { return &layer_; }
};

struct VtsView {
  CustomCornersBackground bg;
  zan::ZanShellView shell;
  int min_w = 0;
  gfx::Size GetMinimumSize() const { return {min_w, 0}; }
  CustomCornersBackground* background() { return &bg; }
  void* GetViewByID(int id) { return id == zan::kZanShellViewId ? &shell : nullptr; }
};

struct RawBrowser {
  void* get() const { return const_cast<RawBrowser*>(this); }
};

struct BrowserViewHarness {
  VtsView vts;
  VtsView* vertical_tab_strip_region_view_ = &vts;
  FloatingCornerView top_corner;
  FloatingCornerView bottom_corner;
  FloatingCornerView* vertical_tab_strip_top_corner_ = &top_corner;
  FloatingCornerView* vertical_tab_strip_bottom_corner_ = &bottom_corner;
  RawBrowser browser_;
  void RunFrame(Corners next_bg_radii) {
    top_corner.visible = true;
    bottom_corner.visible = true;
    vts.shell.SetFlyoutLayoutActive(true);
    vts.bg.current = next_bg_radii;
''' + post_layout_snippet + r'''
  }
};

struct TabbedLayoutHarness {
  struct Views {
    VtsView* vertical_tab_strip_region_view = nullptr;
  } views_;
  const Views& views() const { return views_; }
  int overlap_ = 0;
  int GetVerticalTabStripContentOverlap() const { return overlap_; }

  struct AnimState {
    bool current_motion = true;
    bool expanding_or_collapsing = true;
    bool is_expanding_or_collapsing() const { return expanding_or_collapsing; }
  };

  struct HorizLayout {
    int vertical_tab_strip_width = 0;
  };

  struct Params {
    gfx::Rect visual_client_area{0, 0, 1280, 800};
    void InsetHorizontal(int amount, bool leading) {
      if (leading) {
        visual_client_area.Inset(gfx::Insets::TLBR(0, amount, 0, 0));
      } else {
        visual_client_area.Inset(gfx::Insets::TLBR(0, 0, 0, amount));
      }
    }
  };

  gfx::Rect Simulate(int vts_w,
                     int panel_mode,  // 0=none, 1=trailing, 2=leading
                     double reveal,
                     bool clip_and_single_reflow,
                     gfx::Rect* out_unclipped) {
    Params params;
    gfx::Rect unclipped_contents_region = params.visual_client_area;
    AnimState vertical_tab_strip_animation{true, true};
    HorizLayout horizontal_layout{vts_w};
    bool clip_content_for_animation = false;
    const int inset_amount = horizontal_layout.vertical_tab_strip_width -
                             GetVerticalTabStripContentOverlap();
    params.InsetHorizontal(inset_amount, true);
''' + tabbed_layout_snippet + r'''
    // Exact M159 SidePanel + shadow_box layout (lines 1152-1177):
    const bool side_panel_is_animating = (panel_mode != 0 && reveal > 0.0 && reveal < 1.0);
    if (panel_mode != 0 && reveal > 0.0) {
      const bool side_panel_leading = (panel_mode == 2);
      const int visible_w = static_cast<int>(std::lround(320.0 * reveal));
      params.InsetHorizontal(visible_w, side_panel_leading);
      if (reveal == 1.0) {
        unclipped_contents_region.Inset(side_panel_leading
            ? gfx::Insets::TLBR(0, visible_w, 0, 0)
            : gfx::Insets::TLBR(0, 0, 0, visible_w));
      }
      const int shadow_pad = static_cast<int>(std::lround(reveal * 8.0));
      gfx::Insets shadow_insets = gfx::Insets::TLBR(
          0, side_panel_leading ? 0 : shadow_pad, 0,
          side_panel_leading ? shadow_pad : 0);
      params.visual_client_area.Inset(shadow_insets);
      if (!side_panel_is_animating) {
        unclipped_contents_region.Inset(shadow_insets);
      }
    }
    gfx::Rect contents_bounds = params.visual_client_area;
    if (clip_and_single_reflow && clip_content_for_animation) {
      contents_bounds.Intersect(unclipped_contents_region);
    }
    if (out_unclipped) *out_unclipped = unclipped_contents_region;
    return contents_bounds;
  }
};

int main() {
  // 1) BrowserView post-layout floating-corner opacity + flyout radii (LTR & RTL):
  for (bool rtl : {false, true}) {
    base::i18n::g_rtl = rtl;
    BrowserViewHarness bv;
    bv.vts.bg.current = {12, 0};
    for (Corners next : std::array<Corners, 2>{{{12, 6}, {12, 12}}}) {
      bv.RunFrame(next);
      assert(bv.vts.shell.top_ == next.top && bv.vts.shell.bottom_ == next.bottom);
      assert(bv.top_corner.layer_.opacity == 0.0f && bv.bottom_corner.layer_.opacity == 0.0f);
      assert(!bv.vts.bg.visible);
    }
    // 120 settled frames MUST NOT toggle floating corner visibility (0 layout loops).
    bv.top_corner.visibility_changes = 0;
    bv.bottom_corner.visibility_changes = 0;
    for (int f = 0; f < 120; ++f) {
      bv.RunFrame({0, 0});
    }
    assert(bv.top_corner.visibility_changes == 0 && bv.bottom_corner.visibility_changes == 0);
    bv.vts.shell.visible_ = false;
    bv.RunFrame({12, 12});
    assert(bv.vts.shell.top_ == 0 && bv.vts.shell.bottom_ == 0);
  }

  // 2) Full 256+ case BrowserViewTabbedLayoutImpl pre-intersection matrix:
  //    Win 150% DPI (overlap=1) + Win 100% DPI (overlap=0) + macOS (kRelayoutEveryFrame)
  //    x LTR/RTL x none/trailing/leading SidePanel x 4 reveal levels x 8 VTS widths.
  VtsView vts_view;
  vts_view.min_w = 0;  // Zan shell collapsed min width = 0 DIP
  int checked = 0;
  for (bool rtl : {false, true}) {
    base::i18n::g_rtl = rtl;
    for (int plat : {0, 1, 2}) {  // 0=Win 150%, 1=Win 100%, 2=macOS
      TabbedLayoutHarness h;
      h.views_.vertical_tab_strip_region_view = &vts_view;
      h.overlap_ = (plat == 0) ? 1 : 0;
      const bool clip_reflow = (plat != 2);
      for (int panel : {0, 1, 2}) {
        for (double reveal : {0.0, 0.5, 0.99, 1.0}) {
          if (panel == 0 && reveal > 0.0) continue;
          for (int vts_w : {240, 120, 56, 48, 47, 32, 4, 0}) {
            gfx::Rect unclipped;
            gfx::Rect actual = h.Simulate(vts_w, panel, reveal, clip_reflow, &unclipped);
            // Reference: exact pre-intersection contents rect (what settled layout produces).
            gfx::Rect expected = h.Simulate(vts_w, panel, reveal, /*clip_and_single_reflow=*/false, nullptr);
            assert(actual.x() == expected.x() && actual.width() == expected.width());
            if (clip_reflow && reveal == 1.0) {
              // Last motion frame (vts_w=0) target width MUST equal settled width (0 second reflow)!
              gfx::Rect settled0 = h.Simulate(0, panel, reveal, false, nullptr);
              assert(unclipped.width() == settled0.width());
            }
            if (clip_reflow && panel == 0) {
              gfx::Rect settled0 = h.Simulate(0, 0, 0.0, false, nullptr);
              assert(unclipped.width() == settled0.width());
            }
            ++checked;
          }
        }
      }
    }
  }
  assert(checked == 432);
  return 0;
}
'''
    src = td / "post_layout_radii_probe.cc"
    exe = td / "post_layout_radii_probe"
    src.write_text(probe, encoding="utf-8")
    subprocess.run(
        [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", *sanitize, "-I", str(ROOT / "engine/overlay"), str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)


def run_flyout_zorder_hook_probe(td: pathlib.Path, sanitize: list[str]) -> None:
    """Compile and execute production per-child sequence guards,
    `RaiseVisibleFlyoutsForParent`, `ZanFlyoutZOrderWinEventProc`,
    `SyncFlyoutZOrderWinEventHook`, `PositionChildHwnd` region+switch, and
    `NotifyMemberWindowRaisedPlatform` directly from `zan_invar_view_win.cc`
    against a Win32 Z-order + re-entrancy mock verifying:
      1) Active flyout installs `EVENT_OBJECT_SHOW..REORDER` hook once;
      2) Late sibling `EVENT_OBJECT_REORDER` (500ms) and `EVENT_OBJECT_SHOW`
         (650ms) raise flyout back to `HWND_TOP` with 0 recursion;
      3) Re-entrant detach, reparent, or real production inner collapse inside
         either `SyncChildFlyoutRegion` or `SetWindowPos` (both pre-show and
         post-show) NEVER resurrects visible=1 or reinstalls the hook (2/2);
      4) Two distinct HWNDs A and B laying out nestedly BOTH commit cleanly
         without cancelling each other's cache or hook;
      5) Native reparent without Zan cache mutation prevents stale epoch update
         in `NotifyMemberWindowRaisedPlatform` and 0 raises from old parent
         `EVENT_OBJECT_REORDER`."""
    win_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc").read_text(encoding="utf-8")
    commit_block = win_src[
        win_src.index("uint64_t NextChildPlacementSeq()"):
        win_src.index("std::map<uintptr_t, uint64_t>& HostMemberZEpochs()")
    ]
    hook_block = win_src[
        win_src.index("HWINEVENTHOOK& FlyoutZOrderHookHandle()"):
        win_src.index("// Track ChildHwndPlacements / PositionChildHwnd below.")
    ]
    region_and_switch_block = win_src[
        win_src.index("  if (next.visible) {\n    SyncChildFlyoutRegion("):
        win_src.index("\n}\n\n}  // namespace\n\nvoid NotifyMemberWindowRaisedPlatform")
    ]
    notify_block = win_src[
        win_src.index("void NotifyMemberWindowRaisedPlatform("):
        win_src.index("bool AttachInvarNativeViewPlatform(")
    ]
    focus_block = win_src[
        win_src.index("void FocusInvarNativeViewPlatform("):
        win_src.index("\n}  // namespace zan")
    ]
    probe = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <vector>
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

using namespace zan;
using HWND = void*;
using HWINEVENTHOOK = void*;
using DWORD = uint32_t;
using LONG = int32_t;
using BOOL = int;
using UINT = uint32_t;
using HMODULE = void*;
#define CALLBACK
constexpr BOOL TRUE = 1;
constexpr BOOL FALSE = 0;
constexpr int SW_HIDE = 0;
constexpr DWORD EVENT_OBJECT_SHOW = 0x8002u;
constexpr DWORD EVENT_OBJECT_REORDER = 0x8004u;
constexpr LONG OBJID_WINDOW = 0;
constexpr LONG OBJID_CLIENT = -4;
constexpr LONG CHILDID_SELF = 0;
constexpr DWORD WINEVENT_OUTOFCONTEXT = 0x0000u;
constexpr UINT SWP_NOMOVE = 0x0002u;
constexpr UINT SWP_NOSIZE = 0x0001u;
constexpr UINT SWP_NOZORDER = 0x0004u;
constexpr UINT SWP_NOACTIVATE = 0x0010u;
constexpr UINT SWP_SHOWWINDOW = 0x0040u;
const HWND HWND_TOP = nullptr;

using WINEVENTPROC = void(CALLBACK*)(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);

namespace base {
template <typename T>
class NoDestructor {
 public:
  T& operator*() { return val_; }
 private:
  T val_;
};
namespace i18n {
bool IsRTL() { return false; }
}
}  // namespace base

struct MockHwnd {
  int id = 0;
  bool alive = true;
  bool visible = false;
  int w = 0;
  int h = 0;
  MockHwnd* parent = nullptr;
};

static MockHwnd g_msg_only{0, true, false, 0, 0, nullptr};
static MockHwnd g_parent{1, true, true, 1200, 800, nullptr};
static MockHwnd g_parent2{4, true, true, 1200, 800, nullptr};
static MockHwnd g_flyout{2, true, false, 0, 0, &g_parent};
static MockHwnd g_flyout_b{5, true, false, 0, 0, &g_parent2};
static MockHwnd g_rwh{3, true, true, 1200, 800, &g_parent};
static HWND g_top_child = &g_flyout;
static WINEVENTPROC g_hook_proc = nullptr;
static int g_hook_installs = 0;
static int g_hook_uninstalls = 0;
static int g_raise_calls = 0;
static std::function<void()> g_on_sync_rgn;
static std::function<void()> g_on_show_hide_pre;
static std::function<void()> g_on_set_window_pos_pre_show;
static std::function<void()> g_on_set_window_pos_post_show;

struct CachedChildHwndEntry {
  uintptr_t parent_key = 0;
  zan::ChildHwndPlacement placement;
};

std::map<uintptr_t, CachedChildHwndEntry>& ChildHwndPlacements() {
  static std::map<uintptr_t, CachedChildHwndEntry> m;
  return m;
}

std::map<uintptr_t, uint64_t>& HostMemberZEpochs() {
  static std::map<uintptr_t, uint64_t> m;
  return m;
}

static HWND g_focus_hwnd = nullptr;
HWND GetFocus() { return g_focus_hwnd; }
HWND SetFocus(HWND h) { HWND prev = g_focus_hwnd; g_focus_hwnd = h; return prev; }

namespace views {
struct Widget {
  HWND hwnd = nullptr;
};
struct NativeViewHost {
  Widget* widget = nullptr;
  Widget* GetWidget() const { return widget; }
};
HWND HWNDForWidget(Widget* w) { return w ? w->hwnd : nullptr; }
}  // namespace views

BOOL IsWindow(HWND h) { return h && static_cast<MockHwnd*>(h)->alive ? TRUE : FALSE; }
BOOL IsWindowVisible(HWND h) { return h && static_cast<MockHwnd*>(h)->visible ? TRUE : FALSE; }
HWND GetParent(HWND h) { return h ? static_cast<MockHwnd*>(h)->parent : nullptr; }
HWND GetTopWindow(HWND parent) { return parent == &g_parent ? g_top_child : nullptr; }
DWORD GetCurrentProcessId() { return 1001; }
DWORD GetCurrentThreadId() { return 2002; }
BOOL ShowWindow(HWND h, int cmd) {
  if (h && cmd == SW_HIDE) {
    if (g_on_show_hide_pre) {
      auto cb = std::move(g_on_show_hide_pre);
      g_on_show_hide_pre = nullptr;
      cb();
    }
    static_cast<MockHwnd*>(h)->visible = false;
  }
  return TRUE;
}

void SyncChildFlyoutRegion(HWND, HWND, uint64_t, int, int, int, int, bool) {
  if (g_on_sync_rgn) {
    auto cb = std::move(g_on_sync_rgn);
    g_on_sync_rgn = nullptr;
    cb();
  }
}

HWINEVENTHOOK SetWinEventHook(DWORD min_ev, DWORD max_ev, HMODULE, WINEVENTPROC proc, DWORD pid, DWORD tid, DWORD flags) {
  assert(min_ev == EVENT_OBJECT_SHOW && max_ev == EVENT_OBJECT_REORDER);
  assert(pid == 1001 && tid == 2002 && flags == WINEVENT_OUTOFCONTEXT);
  g_hook_proc = proc;
  ++g_hook_installs;
  return reinterpret_cast<HWINEVENTHOOK>(0xFEED);
}

BOOL UnhookWinEvent(HWINEVENTHOOK h) {
  assert(h == reinterpret_cast<HWINEVENTHOOK>(0xFEED));
  g_hook_proc = nullptr;
  ++g_hook_uninstalls;
  return TRUE;
}

BOOL SetWindowPos(HWND h, HWND insert_after, int, int, int w, int ht, UINT flags) {
  if (g_on_set_window_pos_pre_show) {
    auto cb = std::move(g_on_set_window_pos_pre_show);
    g_on_set_window_pos_pre_show = nullptr;
    cb();
  }
  if (h && !(flags & SWP_NOSIZE)) {
    static_cast<MockHwnd*>(h)->w = w;
    static_cast<MockHwnd*>(h)->h = ht;
  }
  if (h && (flags & SWP_SHOWWINDOW)) {
    static_cast<MockHwnd*>(h)->visible = true;
  }
  if (g_on_set_window_pos_post_show) {
    auto cb = std::move(g_on_set_window_pos_post_show);
    g_on_set_window_pos_post_show = nullptr;
    cb();
    return TRUE;
  }
  if ((flags & (SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) ==
      (SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
    assert(insert_after == HWND_TOP);
    ++g_raise_calls;
    if (h && static_cast<MockHwnd*>(h)->parent == &g_parent) {
      g_top_child = h;
    }
    if (g_hook_proc && h && static_cast<MockHwnd*>(h)->parent == &g_parent) {
      g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(0xFEED), EVENT_OBJECT_REORDER,
                  &g_parent, OBJID_CLIENT, CHILDID_SELF, 2002, 1);
    }
  }
  return TRUE;
}

''' + commit_block + "\n" + hook_block + r'''

void RunProductionPosition(HWND parent,
                           HWND child,
                           const ChildHwndPlacement& next,
                           bool force_raise = false) {
  const uintptr_t key = reinterpret_cast<uintptr_t>(child);
  const uintptr_t parent_key = reinterpret_cast<uintptr_t>(parent);
  const uint64_t seq_before = NextChildPlacementSeq();
  ChildPlacementSeqs()[key] = seq_before;
  auto& placements = ChildHwndPlacements();
  auto pit = placements.find(key);
  const bool has_prev =
      pit != placements.end() && pit->second.parent_key == parent_key;
  const ChildHwndPlacement prev =
      has_prev ? pit->second.placement : ChildHwndPlacement{};
  int top_r_px = 0;
  int bottom_r_px = 0;
''' + region_and_switch_block + r'''
}

''' + notify_block + "\n" + focus_block + r'''

int main() {
  auto& placements = ChildHwndPlacements();
  const uintptr_t p2key = reinterpret_cast<uintptr_t>(&g_parent2);
  const uintptr_t fkey = reinterpret_cast<uintptr_t>(&g_flyout);
  const uintptr_t fbkey = reinterpret_cast<uintptr_t>(&g_flyout_b);
  const ChildHwndPlacement hidden{false, false, 0, 0, 0, 0, 0};
  const ChildHwndPlacement flyout_vis{true, true, 0, 0, 240, 800, 0};
  const ChildHwndPlacement docked_vis{true, false, 0, 0, 240, 800, 0};

  // 1) Docked visible sidebar does NOT install WinEventHook.
  RunProductionPosition(&g_parent, &g_flyout, docked_vis);
  assert(g_hook_installs == 0 && g_hook_proc == nullptr);

  // 2) Entering flyout installs hook once.
  RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
  RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
  assert(g_hook_installs == 1 && g_hook_proc != nullptr);

  // 3) Late LegacyRenderWidgetHostHWND::SetBounds (500ms) -> raises flyout once, 0 recursion.
  g_top_child = &g_rwh;
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(0xFEED), EVENT_OBJECT_REORDER,
              &g_parent, OBJID_CLIENT, CHILDID_SELF, 2002, 500);
  assert(g_top_child == &g_flyout && g_raise_calls == 1);

  // 4) Late EVENT_OBJECT_SHOW (650ms) on newly shown sibling renderer -> raises flyout.
  g_top_child = &g_rwh;
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(0xFEED), EVENT_OBJECT_SHOW,
              &g_rwh, OBJID_WINDOW, CHILDID_SELF, 2002, 650);
  assert(g_top_child == &g_flyout && g_raise_calls == 2);

  // 5) Re-entrant real production COLLAPSE inside SetWindowPos (both pre-show
  //    WM_WINDOWPOSCHANGING where inner takes kNone, AND post-show WM_WINDOWPOSCHANGED)
  //    2/2 repetitions MUST end with visible=0, cached visible=0, hook=0!
  for (int rep = 0; rep < 2; ++rep) {
    RunProductionPosition(&g_parent, &g_flyout, hidden);
    assert(!g_flyout.visible && g_hook_proc == nullptr);
    if (rep == 0) {
      g_on_set_window_pos_pre_show = [&]() {
        RunProductionPosition(&g_parent, &g_flyout, hidden);
      };
    } else {
      g_on_set_window_pos_post_show = [&]() {
        RunProductionPosition(&g_parent, &g_flyout, hidden);
      };
    }
    RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
    assert(!g_flyout.visible);
    assert(placements.count(fkey) == 1 && !placements[fkey].placement.visible);
    assert(g_hook_proc == nullptr);
  }

  // 6) Re-entrant real production COLLAPSE inside SyncChildFlyoutRegion:
  //    outer MUST abort before SetWindowPos; visible=0 and hook=0!
  RunProductionPosition(&g_parent, &g_flyout, hidden);
  g_on_sync_rgn = [&]() {
    RunProductionPosition(&g_parent, &g_flyout, hidden);
  };
  RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
  assert(!g_flyout.visible && !placements[fkey].placement.visible && g_hook_proc == nullptr);

  // 7) Re-entrant DETACH during SetWindowPos while child stays alive (2x):
  //    cached=0, active_hook=0, no re-install.
  for (int rep = 0; rep < 2; ++rep) {
    g_flyout.parent = &g_parent;
    RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
    const int installs_before = g_hook_installs;
    const int uninstalls_before = g_hook_uninstalls;
    g_on_set_window_pos_post_show = [&]() {
      ChildPlacementSeqs().erase(fkey);
      placements.erase(fkey);
      SyncFlyoutZOrderWinEventHook();
      g_flyout.parent = &g_msg_only;
    };
    RunProductionPosition(&g_parent, &g_flyout, {true, true, 0, 0, 260, 800, 0}, true);
    assert(placements.count(fkey) == 0 && g_hook_proc == nullptr);
    assert(g_hook_installs == installs_before && g_hook_uninstalls == uninstalls_before + 1);
  }

  // 8) Two distinct HWNDs A and B nestedly positioned: B runs during A's
  //    SetWindowPos -> BOTH A and B commit cleanly and hook stays active!
  g_flyout.parent = &g_parent;
  g_flyout_b.parent = &g_parent2;
  placements.clear();
  SyncFlyoutZOrderWinEventHook();
  g_on_set_window_pos_post_show = [&]() {
    RunProductionPosition(&g_parent2, &g_flyout_b, docked_vis);
  };
  RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
  assert(placements.count(fkey) == 1 && placements[fkey].placement.flyout);
  assert(placements.count(fbkey) == 1 && placements[fbkey].parent_key == p2key);
  assert(g_hook_proc != nullptr);

  // 9) Native reparent without Zan cache update during NotifyMemberWindowRaisedPlatform:
  //    old entry's member_z_epoch MUST stay 0, EVENT_OBJECT_REORDER on old parent
  //    performs 0 raises, AND EnsureFlyoutInvarOnTopPlatform from old host performs 0 raises!
  placements[fkey].placement.member_z_epoch = 0;
  g_top_child = &g_rwh;
  g_on_set_window_pos_post_show = [&]() {
    g_flyout.parent = &g_parent2;
  };
  NotifyMemberWindowRaisedPlatform(&g_parent);
  assert(placements[fkey].placement.member_z_epoch == 0);
  const int raises_before = g_raise_calls;
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(0xFEED), EVENT_OBJECT_REORDER,
              &g_parent, OBJID_CLIENT, CHILDID_SELF, 2002, 900);
  assert(g_raise_calls == raises_before);
  views::Widget old_host_w{&g_parent};
  views::NativeViewHost old_host{&old_host_w};
  EnsureFlyoutInvarOnTopPlatform(&old_host, &g_flyout);
  assert(g_raise_calls == raises_before);

  // 10) FocusInvarNativeViewPlatform inside SetWindowPos while expanding from
  //     hidden MUST NOT invalidate outer placement seq or re-hide the window
  //     (tested both for first-time focus and already-focused child).
  for (int rep = 0; rep < 2; ++rep) {
    g_flyout.parent = &g_parent;
    g_focus_hwnd = (rep == 0) ? nullptr : &g_flyout;
    RunProductionPosition(&g_parent, &g_flyout, hidden);
    assert(!g_flyout.visible && !placements[fkey].placement.visible);
    g_on_set_window_pos_post_show = [&]() {
      FocusInvarNativeViewPlatform(&old_host, &g_flyout);
    };
    RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
    assert(g_flyout.visible);
    assert(placements.count(fkey) == 1 && placements[fkey].placement.visible &&
           placements[fkey].placement.flyout);
    assert(g_hook_proc != nullptr);
  }

  // 11) NotifyMemberWindowRaisedPlatform running synchronously during a
  //     flyout -> docked transition MUST NOT invalidate outer docked commit or
  //     leave the WinEvent hook installed.
  g_flyout.parent = &g_parent;
  g_top_child = &g_flyout;
  RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
  assert(placements[fkey].placement.flyout && g_hook_proc != nullptr);
  g_on_set_window_pos_post_show = [&]() {
    NotifyMemberWindowRaisedPlatform(&g_parent);
  };
  RunProductionPosition(&g_parent, &g_flyout, {true, false, 0, 0, 260, 800, 0});
  assert(placements.count(fkey) == 1 && placements[fkey].placement.visible &&
         !placements[fkey].placement.flyout);
  assert(g_hook_proc == nullptr);

  // 12) Re-entrant EXPAND inside outer ShowWindow(SW_HIDE) before hide completes
  //     (PR #106 R1 P1): outer hide MUST reconcile back to latest visible=1,
  //     flyout=1, hook=1 (and subsequent sync keeps visible=1, hook=1).
  g_flyout.parent = &g_parent;
  RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
  assert(g_flyout.visible && g_hook_proc != nullptr);
  g_on_show_hide_pre = [&]() {
    RunProductionPosition(&g_parent, &g_flyout, {true, true, 0, 0, 260, 800, 0});
  };
  RunProductionPosition(&g_parent, &g_flyout, hidden);
  assert(g_flyout.visible && g_flyout.w == 260);
  assert(placements[fkey].placement.visible && placements[fkey].placement.flyout &&
         placements[fkey].placement.w == 260);
  assert(g_hook_proc != nullptr);
  RunProductionPosition(&g_parent, &g_flyout, {true, true, 0, 0, 260, 800, 0});
  assert(g_flyout.visible && g_flyout.w == 260 && g_hook_proc != nullptr);

  // 13) Nested RESIZE 240 -> 320 inside outer SetWindowPos (PR #106 R1 P2):
  //     outer 240px completion MUST reconcile native width to latest 320px!
  RunProductionPosition(&g_parent, &g_flyout, hidden);
  g_on_set_window_pos_pre_show = [&]() {
    RunProductionPosition(&g_parent, &g_flyout, {true, true, 0, 0, 320, 800, 0});
  };
  RunProductionPosition(&g_parent, &g_flyout, flyout_vis);
  assert(g_flyout.visible && g_flyout.w == 320);
  assert(placements[fkey].placement.w == 320 && g_hook_proc != nullptr);
  RunProductionPosition(&g_parent, &g_flyout, {true, true, 0, 0, 320, 800, 0});
  assert(g_flyout.visible && g_flyout.w == 320);

  return 0;
}
'''
    src = td / "flyout_zorder_hook_probe.cc"
    exe = td / "flyout_zorder_hook_probe"
    src.write_text(probe, encoding="utf-8")
    subprocess.run(
        [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", *sanitize, "-I", str(ROOT / "engine/overlay"), str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)


def main() -> int:
    methods = extract_helper_methods()
    sanitize = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if sys.platform in ("darwin", "linux") else []
    with tempfile.TemporaryDirectory(prefix="zan_vts_hover_probe_") as td:
        td_path = pathlib.Path(td)
        src = td_path / "probe.cc"
        src.write_text(
            HARNESS.replace("METHODS", methods).replace("ZanVtsHelper::", "Harness::"),
            encoding="utf-8",
        )
        for label, is_mac in [("mac_cocoa", 1), ("win_aura", 0)]:
            exe = td_path / f"probe_{label}"
            cmd = [
                CXX,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                *sanitize,
                f"-DTEST_IS_MAC={is_mac}",
                "-I",
                str(ROOT / "engine/overlay"),
                str(src),
                "-o",
                str(exe),
            ]
            subprocess.run(cmd, check=True)
            subprocess.run([str(exe)], check=True)
        run_flyout_region_probe(td_path, sanitize)
        run_post_layout_radii_timing_probe(td_path, sanitize)
        run_flyout_zorder_hook_probe(td_path, sanitize)
    print("VTS_HOVER_PROBE_TEST_PASS (mac_cocoa + win_aura, hover_off, drag_reject, lock_arbitration, asymmetric_flyout_rgn, post_layout_radii, flyout_zorder_hook)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
