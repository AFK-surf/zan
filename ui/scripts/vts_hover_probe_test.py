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
import hashlib
import os
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
CXX = os.environ.get("CXX", "clang++")
EXE_EXT = ".exe" if os.name == "nt" else ""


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
struct Rect {
  int X = 100, Y = 0, W = 240, H = 800;
  int x() const { return X; }
  int y() const { return Y; }
  int width() const { return W; }
  int height() const { return H; }
  bool Contains(Point p) const {
    return p.x() >= X && p.x() < X + W && p.y() >= Y && p.y() < Y + H;
  }
};
inline Rect IntersectRects(const Rect& a, const Rect& b) {
  const int l = a.x() > b.x() ? a.x() : b.x();
  const int t = a.y() > b.y() ? a.y() : b.y();
  const int r = (a.x() + a.width()) < (b.x() + b.width()) ? (a.x() + a.width()) : (b.x() + b.width());
  const int bt = (a.y() + a.height()) < (b.y() + b.height()) ? (a.y() + a.height()) : (b.y() + b.height());
  return (r > l && bt > t) ? Rect{l, t, r - l, bt - t} : Rect{0, 0, 0, 0};
}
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
enum class EventType {
  kMouseEntered,
  kMouseMoved,
  kMouseDragged,
  kMouseExited,
  kMousePressed,
  kMouseReleased,
};
enum {
  EF_LEFT_MOUSE_BUTTON = 1,
  EF_RIGHT_MOUSE_BUTTON = 2,
  EF_MIDDLE_MOUSE_BUTTON = 4,
};
struct Event {
  gfx::Point p;
  int fl = 0;
  EventType ev_type = EventType::kMouseMoved;
  int changed = 0;
  int flags() const { return fl; }
  EventType type() const { return ev_type; }
  bool IsLocatedEvent() const { return true; }
  bool IsMouseEvent() const { return true; }
  const Event* AsLocatedEvent() const { return this; }
  const Event* AsMouseEvent() const { return this; }
  int changed_button_flags() const { return changed; }
  gfx::Point root_location() const { return p; }
};
}  // namespace ui

struct Browser {
  int origin_x = 100;
  int width() const { return 1000; }
  int height() const { return 800; }
  gfx::Rect GetBoundsInScreen() const { return gfx::Rect{origin_x, 0, width(), height()}; }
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
inline constexpr int kZanShellViewId = 0x5A414E01;
bool IsShellEnabled() { return true; }
bool IsMemberBrowser(int) { return false; }
}  // namespace zan

struct Widget {
  bool active = true;
  bool maximized = false;
  bool fullscreen = false;
  bool mouse_button_down = false;
  bool ShouldPaintAsActive() const { return active; }
  bool IsMaximized() const { return maximized; }
  bool IsFullscreen() const { return fullscreen; }
  bool IsMouseButtonDown() const { return mouse_button_down; }
};

struct ShellCardView {
  bool visible = true;
  gfx::Rect bounds{100, 8, 240, 784};
  bool GetVisible() const { return visible; }
  gfx::Rect GetBoundsInScreen() const { return bounds; }
};

struct Vts {
  Widget w;
  ShellCardView card;
  bool has_card = true;
  Widget* GetWidget() { return &w; }
  gfx::Rect GetBoundsInScreen() const { return gfx::Rect{100, 0, 240, 800}; }
  const ShellCardView* GetViewByID(int id) const {
    return (has_card && id == zan::kZanShellViewId) ? &card : nullptr;
  }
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
  // 1. Zen 0ms immediate reveal on physical left edge (x=1 inside window at origin_x=100):
  //    Cocoa delivers widget-local (1, 300); Aura delivers screen (101, 300).
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, 0});
#else
  h.OnEvent({{101, 300}, 0});
#endif
  assert(h.expand_calls == 1 && h.expanded);
  assert(!h.edge_hover_timer_.IsRunning());

  // Dragging across edge (mouse button held) must NEVER expand:
  h.expanded = false;
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, ui::EF_LEFT_MOUSE_BUTTON});
#else
  h.OnEvent({{101, 300}, ui::EF_LEFT_MOUSE_BUTTON});
#endif
  assert(h.expand_calls == 1 && !h.expanded);

  // 2. User explicitly disables Expand on hover -> neither OnEvent nor TriggerFlyout expands.
  h.s.expand_on_hover = false;
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, 0});
#else
  h.OnEvent({{101, 300}, 0});
#endif
  assert(h.expand_calls == 1 && !h.expanded);
  display::Screen::Get()->p = {101, 300};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 1 && !h.expanded);

  // Re-enable -> TriggerFlyoutIfStillInEdge expands cleanly.
  h.s.expand_on_hover = true;
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == 2 && h.expanded);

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
  //    Windowed (maximized=false): x=-2 mousemove never expands; x=9 expands immediately;
  //    kMouseExited crossing left edge (x=-2) also reveals immediately (Zen _getCrossedEdge parity),
  //    unless mouse button is held or window is maximized!
  h.expanded = false;
  h.s.collapsed = true;
  h.s.expand_on_hover = true;
  h.v.w.maximized = false;
  h.v.w.fullscreen = false;
  const int before_win = h.expand_calls;
#if TEST_IS_MAC
  h.OnEvent({{-2, 300}, 0});
  assert(h.expand_calls == before_win && !h.expanded);
  h.OnEvent({{9, 300}, 0});
#else
  h.OnEvent({{98, 300}, 0});
  assert(h.expand_calls == before_win && !h.expanded);
  h.OnEvent({{109, 300}, 0});
#endif
  assert(h.expand_calls == before_win + 1 && h.expanded);

  // Fast flick exiting left edge in windowed mode -> kMouseExited reveals!
  // Native Cocoa/Win32 kMouseExited carries flags==0 even while dragging out,
  // so Widget::IsMouseButtonDown() (AppKit pressedMouseButtons / Aura Env)
  // authoritatively suppresses drag-out without homemade button-cache drift
  // (including macOS Control+LeftClick logical-right vs physical-left release).
  h.expanded = false;
  h.v.w.mouse_button_down = true;
#if TEST_IS_MAC
  h.OnEvent({{-2, 300}, 0, ui::EventType::kMouseExited});  // native flags==0 drag-out!
  assert(!h.expanded);
  // Release all buttons (including after macOS Ctrl+Click) -> Widget reports false:
  h.v.w.mouse_button_down = false;
  h.OnEvent({{-2, 5}, 0, ui::EventType::kMouseExited});
  h.OnEvent({{-2, 795}, 0, ui::EventType::kMouseExited});
  assert(!h.expanded);
  h.OnEvent({{-2, 300}, 0, ui::EventType::kMouseExited});
#else
  h.OnEvent({{98, 300}, 0, ui::EventType::kMouseExited});  // native flags==0 drag-out!
  assert(!h.expanded);
  h.v.w.mouse_button_down = false;
  h.OnEvent({{98, 5}, 0, ui::EventType::kMouseExited});
  h.OnEvent({{98, 795}, 0, ui::EventType::kMouseExited});
  assert(!h.expanded);
  h.OnEvent({{98, 300}, 0, ui::EventType::kMouseExited});
#endif
  assert(h.expand_calls == before_win + 2 && h.expanded);

  // Windowed outside-left 120 DIP keep-alive keeps flyout open at x=origin_x-80,
  // while x=origin_x-130 collapses cleanly after 150ms:
  h.v.card.bounds = gfx::Rect{108, 8, 232, 784};
  h.outside_since_.reset();
  display::Screen::Get()->p = {20, 300};  // origin_x(100) - 80
  base::now = 700;
  h.CheckFlyoutExit();
  base::now = 950;
  h.CheckFlyoutExit();
  assert(h.expanded);
  display::Screen::Get()->p = {-30, 300};  // origin_x(100) - 130
  base::now = 1000;
  h.CheckFlyoutExit();
  base::now = 1150;
  h.CheckFlyoutExit();
  assert(!h.expanded);

  // Maximized mode uses a 6 DIP trigger strip [0, 6) matching the exact
  // non-content inset border (zero webpage overlap), rejecting x=6/9 and kMouseExited:
  h.v.w.maximized = true;
  const int before_max = h.expand_calls;
#if TEST_IS_MAC
  h.OnEvent({{9, 300}, 0});
  h.OnEvent({{6, 300}, 0});
  h.OnEvent({{-2, 300}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_max && !h.expanded);
  h.OnEvent({{5, 300}, 0});
#else
  h.OnEvent({{109, 300}, 0});
  h.OnEvent({{106, 300}, 0});
  h.OnEvent({{98, 300}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_max && !h.expanded);
  h.OnEvent({{105, 300}, 0});
#endif
  assert(h.expand_calls == before_max + 1 && h.expanded);

  // Moving cursor into top caption reservation (e.g. reserved_top=32 -> card y=[40, 792))
  // collapses flyout cleanly after 150ms in BOTH windowed & maximized:
  h.v.card.bounds = gfx::Rect{108, 40, 232, 752};
  for (bool is_max : {false, true}) {
    h.v.w.maximized = is_max;
    for (int y_margin : {4, 20, 31}) {
      h.expanded = true;
      h.outside_since_.reset();
      display::Screen::Get()->p = {220, y_margin};
      base::now = 2000;
      h.CheckFlyoutExit();
      base::now = 2150;
      h.CheckFlyoutExit();
      assert(!h.expanded);
    }
  }
  // Inside actual laid-out card (y=40..791), leading 8 DIP gap (x=100, y=100),
  // or the 8 DIP floating margin right above / below the card stays expanded:
  h.v.w.maximized = false;
  for (gfx::Point p : {gfx::Point{220, 40}, gfx::Point{100, 100},
                       gfx::Point{220, 32}, gfx::Point{220, 796}}) {
    h.expanded = true;
    h.outside_since_.reset();
    display::Screen::Get()->p = p;
    base::now = 2000;
    h.CheckFlyoutExit();
    base::now = 2300;
    h.CheckFlyoutExit();
    assert(h.expanded);
  }
  h.v.card.bounds = gfx::Rect{108, 8, 232, 784};

  // Win11 0.3.6 (maximized, card top at y=8): the pointer thrown at the
  // screen top on its way to the card's first-row buttons rests in the 8 DIP
  // floating margin above the card. The exit poll (and upstream's mouse-exit
  // path, which asks the same question) must keep the flyout open there, in
  // the top-leading corner and along the bottom margin, but not past the
  // card's trailing edge.
  for (bool is_max : {false, true}) {
    h.v.w.maximized = is_max;
    const int before_margin = h.collapse_calls;
    for (gfx::Point p : {gfx::Point{326, 0}, gfx::Point{326, 7},
                         gfx::Point{100, 0}, gfx::Point{326, 799}}) {
      h.expanded = true;
      h.outside_since_.reset();
      display::Screen::Get()->p = p;
      assert(h.IsCursorInKeepAliveZone());
      base::now = 3000;
      h.CheckFlyoutExit();
      base::now = 3200;
      h.CheckFlyoutExit();
      assert(h.expanded && h.collapse_calls == before_margin);
    }
    h.outside_since_.reset();
    display::Screen::Get()->p = {340, 0};
    assert(!h.IsCursorInKeepAliveZone());
    base::now = 3400;
    h.CheckFlyoutExit();
    base::now = 3600;
    h.CheckFlyoutExit();
    assert(!h.expanded && h.collapse_calls == before_margin + 1);
  }
  h.v.w.maximized = false;
  h.expanded = false;

  // Fullscreen omits 6 DIP webpage inset -> tight 4 DIP trigger [0, 4), rejecting x=4/5:
  h.v.w.maximized = false;
  h.v.w.fullscreen = true;
  const int before_fs = h.expand_calls;
#if TEST_IS_MAC
  h.OnEvent({{5, 300}, 0});
  h.OnEvent({{4, 300}, 0});
  assert(h.expand_calls == before_fs && !h.expanded);
  h.OnEvent({{3, 300}, 0});
#else
  h.OnEvent({{105, 300}, 0});
  h.OnEvent({{104, 300}, 0});
  assert(h.expand_calls == before_fs && !h.expanded);
  h.OnEvent({{103, 300}, 0});
#endif
  assert(h.expand_calls == before_fs + 1 && h.expanded);
  h.expanded = false;
  h.v.w.fullscreen = false;

  // 6. RTL leading-edge trigger: x=1 on left does NOT trigger; x=992 on right
  //    reveals immediately in windowed mode, and kMouseExited at x=1002 also reveals!
  base::i18n::g_is_rtl = true;
  h.expanded = false;
  h.s.collapsed = true;
  h.s.expand_on_hover = true;
  const int before_rtl = h.expand_calls;
#if TEST_IS_MAC
  h.OnEvent({{1, 300}, 0});
  assert(h.expand_calls == before_rtl && !h.expanded);
  h.OnEvent({{992, 300}, 0});
  assert(h.expand_calls == before_rtl + 1 && h.expanded);
  h.expanded = false;
  h.OnEvent({{1002, 300}, 0, ui::EventType::kMouseExited});
#else
  h.OnEvent({{101, 300}, 0});
  assert(h.expand_calls == before_rtl && !h.expanded);
  h.OnEvent({{1092, 300}, 0});
  assert(h.expand_calls == before_rtl + 1 && h.expanded);
  h.expanded = false;
  h.OnEvent({{1102, 300}, 0, ui::EventType::kMouseExited});
#endif
  assert(h.expand_calls == before_rtl + 2 && h.expanded);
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
int SetWindowRgn(HWND /*child*/, HRGN rgn, BOOL /*redraw*/) {
  ++g_set_rgn_calls;
  if (rgn == nullptr && g_fail_next_unclip > 0) {
    --g_fail_next_unclip;
    return 0;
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
  SyncChildFlyoutRegion(child, 360, 1000, 18, 9, /*is_rtl=*/false);
  assert(g_set_rgn_calls == 1 && g_window_rgn != nullptr);
  assert(g_round_radii.size() == 2 && g_round_radii[0].first == 18 && g_round_radii[1].first == 9);

  // Cache hit: identical asymmetric state does not recreate HRGN.
  SyncChildFlyoutRegion(child, 360, 1000, 18, 9, /*is_rtl=*/false);
  assert(g_set_rgn_calls == 1);

  // Changing bottom radius alone invalidates cache and updates HRGN.
  g_round_radii.clear();
  SyncChildFlyoutRegion(child, 360, 1000, 18, 18, /*is_rtl=*/false);
  assert(g_set_rgn_calls == 2 && g_round_radii.size() == 2 && g_round_radii[1].first == 18);

  // RTL asymmetric top=18px, bottom=0px (only top rounded -> 1 roundrect call + 1 rect call):
  g_round_radii.clear();
  SyncChildFlyoutRegion(child, 360, 1000, 18, 0, /*is_rtl=*/true);
  assert(g_set_rgn_calls == 3 && g_round_radii.size() == 1 && g_round_radii[0].first == 18);

  // Failed unclip retains cache so the next call retries and succeeds:
  g_fail_next_unclip = 1;
  SyncChildFlyoutRegion(child, 360, 1000, 0, 0, /*is_rtl=*/true);
  assert(g_set_rgn_calls == 4 && g_window_rgn != nullptr);
  SyncChildFlyoutRegion(child, 360, 1000, 0, 0, /*is_rtl=*/true);
  assert(g_set_rgn_calls == 5 && g_window_rgn == nullptr);

  // Every allocated HRGN must be cleanly deleted (zero GDI leaks).
  for (MockRgn* g : g_rgns) {
    assert(g->deleted);
    delete g;
  }
  return 0;
}
'''
    src = td / "flyout_region_probe.cc"
    exe = td / f"flyout_region_probe{EXE_EXT}"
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

    layout_anchor = "// ZAN_VTS_ZERO_DIP_SINGLE_REFLOW_V2"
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
    exe = td / f"post_layout_radii_probe{EXE_EXT}"
    src.write_text(probe, encoding="utf-8")
    subprocess.run(
        [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", *sanitize, "-I", str(ROOT / "engine/overlay"), str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)


def run_child_hwnd_serializer_probe(td: pathlib.Path, sanitize: list[str]) -> None:
    """Compile and execute production `SyncChildFlyoutRegion`, `PositionChildHwnd`,
    `NotifyMemberWindowRaisedPlatform`, and `DetachInvarNativeViewPlatform` from
    `zan_invar_view_win.cc` against a Win32 Mock host verifying all 7 re-entrancy cases:
      1) Re-expand during ShowWindow(SW_HIDE) -> native visible=1, cache visible=1;
      2) Nested resize 240 -> 320 during SetWindowPos -> native w=320, cache w=320;
      3) Cross-HWND independence: A in-flight while B hides & re-expands -> A=1/1, B=1/1;
      4) 5 consecutive resizes converge in one call (325/325); >16 cap invalidates cache
         so subsequent sync applies latest width cleanly;
      5) Docking unclip (SetWindowRgn(nullptr)) re-entrantly re-expands rounded flyout ->
         native rounded=1, cache rounded=1;
      6) Re-entrant Detach during SetWindowRgn and SetWindowPos -> 0 dangling iterators
         and 0 leaked ChildFlyoutRegions / ChildHwndStates entries;
      7) NotifyMemberWindowRaisedPlatform while flyout is in-flight queues force_raise."""
    win_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc").read_text(encoding="utf-8")
    rgn_part = win_src[win_src.index("struct FlyoutRgnState"):win_src.index("std::map<uintptr_t, ForwardedChildKeyTracker>")]
    pos_part = win_src[win_src.rindex("void PositionChildHwnd(views::NativeViewHost* host,"):win_src.index("void SyncInvarNativeViewBoundsPlatform")]
    detach_part = win_src[win_src.index("void DetachInvarNativeViewPlatform("):win_src.index("void FocusInvarNativeViewPlatform(")]
    probe = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <vector>

#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace base {
template <typename T>
class NoDestructor {
 public:
  T& operator*() { return val_; }
 private:
  T val_;
};
namespace i18n {
static bool g_is_rtl = false;
bool IsRTL() { return g_is_rtl; }
}  // namespace i18n
}  // namespace base

namespace gfx {
class Rect {
 public:
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
 private:
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
};
}  // namespace gfx

using HWND = void*;
using HWINEVENTHOOK = void*;
using HMODULE = void*;
using BOOL = int;
using UINT = unsigned int;
using DWORD = unsigned long;
using LONG = long;
using UINT_PTR = uintptr_t;
#define CALLBACK
constexpr BOOL TRUE = 1;
constexpr BOOL FALSE = 0;
constexpr int RGN_AND = 1;
constexpr int RGN_OR = 2;
constexpr int ERROR = 0;
constexpr int SW_HIDE = 0;
constexpr UINT SWP_NOSIZE = 0x0001;
constexpr UINT SWP_NOMOVE = 0x0002;
constexpr UINT SWP_NOZORDER = 0x0004;
constexpr UINT SWP_NOACTIVATE = 0x0010;
constexpr UINT SWP_SHOWWINDOW = 0x0040;
constexpr UINT GW_HWNDPREV = 3;
constexpr DWORD EVENT_OBJECT_SHOW = 0x8002;
constexpr DWORD EVENT_OBJECT_HIDE = 0x8003;
constexpr DWORD EVENT_OBJECT_REORDER = 0x8004;
constexpr DWORD WINEVENT_OUTOFCONTEXT = 0x0000;
constexpr LONG OBJID_WINDOW = 0;
constexpr LONG OBJID_CLIENT = -4;
constexpr LONG CHILDID_SELF = 0;
static HWND const HWND_TOP = reinterpret_cast<HWND>(0);
static HWND const HWND_MESSAGE = reinterpret_cast<HWND>(0xDEAD);

struct MockRgn { bool deleted = false; bool owned = false; };
using HRGN = MockRgn*;

struct MockWin {
  bool valid = true;
  HWND parent = nullptr;
  bool visible = false;
  int x = 0, y = 0, w = 0, h = 0;
  bool has_rgn = false;
  int raise_count = 0;
};

static std::map<HWND, MockWin> g_wins;
static std::map<HWND, std::vector<HWND>> g_zorder;
using WINEVENTPROC = void (*)(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
static WINEVENTPROC g_hook_proc = nullptr;
static int g_hook_installs = 0;
static int g_hook_uninstalls = 0;
static bool g_dispatch_reorder_on_raise = false;
static std::function<void(HWND)> g_on_show_hide;
static std::function<void(HWND, int)> g_on_set_window_pos;
static std::function<void(HWND, HRGN)> g_on_set_window_rgn;
static bool g_fail_next_unclip = false;
static int g_unclip_attempts = 0;

struct views_Widget { HWND hwnd = nullptr; };
namespace views {
using Widget = views_Widget;
class NativeViewHost {
 public:
  Widget* widget = nullptr;
  bool drawn = true;
  gfx::Rect bounds;
  Widget* GetWidget() const { return widget; }
  bool IsDrawn() const { return drawn; }
  gfx::Rect GetLocalBounds() const { return bounds; }
  gfx::Rect ConvertRectToWidget(const gfx::Rect& r) const { return r; }
};
HWND HWNDForWidget(Widget* w) { return w ? w->hwnd : nullptr; }
}  // namespace views

HRGN CreateRectRgn(int, int, int, int) { return new MockRgn(); }
HRGN CreateRoundRectRgn(int, int, int, int, int, int) { return new MockRgn(); }
int CombineRgn(HRGN, HRGN, HRGN, int) { return 1; }
BOOL DeleteObject(HRGN r) { delete r; return TRUE; }
BOOL IsWindow(HWND h) { auto it = g_wins.find(h); return it != g_wins.end() && it->second.valid ? TRUE : FALSE; }
BOOL IsWindowVisible(HWND h) { auto it = g_wins.find(h); return it != g_wins.end() && it->second.valid && it->second.visible ? TRUE : FALSE; }
HWND GetParent(HWND h) { auto it = g_wins.find(h); return it != g_wins.end() ? it->second.parent : nullptr; }
void ZOrderRemove(HWND parent, HWND child) {
  auto it = g_zorder.find(parent);
  if (it == g_zorder.end()) return;
  auto& vec = it->second;
  vec.erase(std::remove(vec.begin(), vec.end(), child), vec.end());
}
void ZOrderMoveTop(HWND parent, HWND child) {
  if (!parent) return;
  auto& vec = g_zorder[parent];
  vec.erase(std::remove(vec.begin(), vec.end(), child), vec.end());
  vec.insert(vec.begin(), child);
}
HWND GetWindow(HWND h, UINT cmd) {
  if (cmd != GW_HWNDPREV) return nullptr;
  HWND p = GetParent(h);
  auto it = g_zorder.find(p);
  if (it == g_zorder.end()) return nullptr;
  const auto& vec = it->second;
  for (size_t i = 0; i < vec.size(); ++i) {
    if (vec[i] == h) return i > 0 ? vec[i - 1] : nullptr;
  }
  return nullptr;
}
HWND SetParent(HWND h, HWND p) {
  auto prev = g_wins[h].parent;
  if (prev != p) {
    ZOrderRemove(prev, h);
    g_wins[h].parent = p;
    ZOrderMoveTop(p, h);
  }
  return prev;
}
DWORD GetCurrentProcessId() { return 4242; }
HWINEVENTHOOK SetWinEventHook(DWORD, DWORD, HMODULE, WINEVENTPROC proc, DWORD, DWORD, DWORD) {
  g_hook_proc = proc;
  ++g_hook_installs;
  return reinterpret_cast<HWINEVENTHOOK>(static_cast<uintptr_t>(g_hook_installs));
}
BOOL UnhookWinEvent(HWINEVENTHOOK) {
  g_hook_proc = nullptr;
  ++g_hook_uninstalls;
  return TRUE;
}
UINT GetDpiForWindow(HWND) { return 96; }
void SetLastError(int) {}
int GetLastError() { return 0; }
bool g_fail_set_window_subclass = false;
BOOL SetWindowSubclass(HWND, void*, UINT_PTR, uintptr_t) {
  return g_fail_set_window_subclass ? FALSE : TRUE;
}
BOOL RemoveWindowSubclass(HWND, void*, UINT_PTR) { return TRUE; }
static void* ZanInvarShortcutSubclassProc = nullptr;
constexpr UINT_PTR kZanInvarShortcutSubclassId = 1;
std::map<uintptr_t, int>& ForwardedChildKeys() { static std::map<uintptr_t, int> m; return m; }

int SetWindowRgn(HWND h, HRGN r, BOOL) {
  if (!IsWindow(h)) return 0;
  if (r == nullptr) {
    ++g_unclip_attempts;
    if (g_fail_next_unclip) {
      g_fail_next_unclip = false;
      return 0;
    }
  }
  if (g_on_set_window_rgn) {
    auto cb = std::move(g_on_set_window_rgn);
    g_on_set_window_rgn = nullptr;
    cb(h, r);
  }
  if (!IsWindow(h)) return 0;
  g_wins[h].has_rgn = (r != nullptr);
  if (r) delete r;
  return 1;
}

BOOL ShowWindow(HWND h, int cmd) {
  if (!IsWindow(h)) return FALSE;
  if (cmd == SW_HIDE && g_on_show_hide) {
    auto cb = std::move(g_on_show_hide);
    g_on_show_hide = nullptr;
    cb(h);
  }
  if (!IsWindow(h)) return FALSE;
  g_wins[h].visible = (cmd != SW_HIDE);
  return TRUE;
}

BOOL SetWindowPos(HWND h, HWND after, int x, int y, int w, int ht, UINT flags) {
  if (!IsWindow(h)) return FALSE;
  if (g_on_set_window_pos) {
    auto cb = std::move(g_on_set_window_pos);
    g_on_set_window_pos = nullptr;
    cb(h, w);
  }
  if (!IsWindow(h)) return FALSE;
  if (!(flags & SWP_NOMOVE)) { g_wins[h].x = x; g_wins[h].y = y; }
  if (!(flags & SWP_NOSIZE)) { g_wins[h].w = w; g_wins[h].h = ht; }
  if (flags & SWP_SHOWWINDOW) g_wins[h].visible = true;
  if (!(flags & SWP_NOZORDER) && after == HWND_TOP) {
    g_wins[h].raise_count++;
    ZOrderMoveTop(GetParent(h), h);
    if (g_dispatch_reorder_on_raise && g_hook_proc) {
      g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_REORDER,
                  GetParent(h), OBJID_WINDOW, CHILDID_SELF, 0, 0);
    }
  }
  return TRUE;
}

namespace zan {
void NotifyMemberWindowRaisedPlatform(void* host_hwnd_ptr);
namespace {
''' + rgn_part + '\n' + pos_part + '\n' + detach_part + r'''
}  // namespace zan

int main() {
  using namespace zan;
  HWND parent = reinterpret_cast<HWND>(0x1000);
  HWND childA = reinterpret_cast<HWND>(0x2001);
  HWND childB = reinterpret_cast<HWND>(0x2002);
  g_wins[parent] = MockWin{true, nullptr, true, 0, 0, 1200, 800, false, 0};
  g_wins[childA] = MockWin{true, parent, false, 0, 0, 0, 0, false, 0};
  g_wins[childB] = MockWin{true, parent, false, 0, 0, 0, 0, false, 0};
  views::Widget w{parent};
  views::NativeViewHost hostA{&w, true, gfx::Rect(0, 0, 240, 600)};
  views::NativeViewHost hostB{&w, true, gfx::Rect(0, 0, 240, 600)};

  // Case 1: Re-expand during ShowWindow(SW_HIDE) -> native visible=1, cache visible=1.
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_wins[childA].visible && g_wins[childA].has_rgn);
  hostA.drawn = false;
  g_on_show_hide = [&](HWND h) {
    assert(h == childA);
    hostA.drawn = true;
    hostA.bounds = gfx::Rect(0, 0, 240, 600);
    PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  };
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(g_wins[childA].visible);
  assert(ChildHwndStates()[reinterpret_cast<uintptr_t>(childA)].applied.visible);
  // Repeating identical layout keeps it visible:
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_wins[childA].visible);

  // Case 2: Nested resize 240 -> 320 during SetWindowPos -> native 320, cache 320.
  hostA.bounds = gfx::Rect(0, 0, 260, 600);
  g_on_set_window_pos = [&](HWND h, int w_arg) {
    assert(h == childA && w_arg == 260);
    hostA.bounds = gfx::Rect(0, 0, 320, 600);
    PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  };
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_wins[childA].w == 320);
  assert(ChildHwndStates()[reinterpret_cast<uintptr_t>(childA)].applied.w == 320);

  // Case 3: Cross-HWND independence (A in-flight while B hides & re-expands) -> A=1/1, B=1/1.
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  assert(g_wins[childB].visible);
  hostA.bounds = gfx::Rect(0, 0, 280, 600);
  g_on_set_window_pos = [&](HWND h, int) {
    if (h != childA) return;
    hostB.drawn = false;
    g_on_show_hide = [&](HWND hb) {
      assert(hb == childB);
      hostB.drawn = true;
      hostB.bounds = gfx::Rect(0, 0, 240, 600);
      PositionChildHwnd(&hostB, childB, 12, 12, true, false);
    };
    PositionChildHwnd(&hostB, childB, 0, 0, false, false);
  };
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_wins[childA].visible && ChildHwndStates()[reinterpret_cast<uintptr_t>(childA)].applied.visible);
  assert(g_wins[childB].visible && ChildHwndStates()[reinterpret_cast<uintptr_t>(childB)].applied.visible);
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  assert(g_wins[childB].visible);

  // Case 4a: 5 consecutive nested resizes converge cleanly in one call (325/325).
  int chain = 0;
  std::function<void(HWND, int)> chain_cb;
  chain_cb = [&](HWND h, int) {
    if (h == childA && chain < 5) {
      ++chain;
      hostA.bounds = gfx::Rect(0, 0, 320 + chain, 600);
      g_on_set_window_pos = chain_cb;
      PositionChildHwnd(&hostA, childA, 12, 12, true, false);
    }
  };
  hostA.bounds = gfx::Rect(0, 0, 320, 600);
  g_on_set_window_pos = chain_cb;
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_wins[childA].w == 325);
  assert(ChildHwndStates()[reinterpret_cast<uintptr_t>(childA)].applied.w == 325);

  // Case 4b: Exceeding kMaxChildSyncPasses (16) poisons caches so next docked
  // sync still clears the native clip region AND next resize applies 340!
  int storm = 0;
  std::function<void(HWND, int)> storm_cb;
  storm_cb = [&](HWND h, int) {
    if (h == childA && storm < 20) {
      ++storm;
      hostA.bounds = gfx::Rect(0, 0, 320 + storm, 600);
      g_on_set_window_pos = storm_cb;
      PositionChildHwnd(&hostA, childA, 12, 12, true, false);
    }
  };
  hostA.bounds = gfx::Rect(0, 0, 320, 600);
  g_on_set_window_pos = storm_cb;
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  g_on_set_window_pos = nullptr;
  assert(!ChildHwndStates()[reinterpret_cast<uintptr_t>(childA)].has_applied);
  // First docked sync after cap MUST clear the lingering native clip region:
  hostA.bounds = gfx::Rect(0, 0, 340, 600);
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(!g_wins[childA].has_rgn);
  assert(g_wins[childA].w == 340 && ChildHwndStates()[reinterpret_cast<uintptr_t>(childA)].applied.w == 340);
  // Re-expanding back to rounded flyout restores clip region cleanly:
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_wins[childA].has_rgn);

  // Case 5: Docking unclip (SetWindowRgn(nullptr)) re-entrantly re-expands with rounded corners.
  assert(g_wins[childA].has_rgn);
  g_on_set_window_rgn = [&](HWND h, HRGN r) {
    assert(h == childA && r == nullptr);
    PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  };
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(g_wins[childA].has_rgn);
  assert(ChildFlyoutRegions().contains(reinterpret_cast<uintptr_t>(childA)));

  // Case 6: Re-entrant Detach during SetWindowRgn leaves 0 stale entries & 0 crashes.
  g_on_set_window_rgn = [&](HWND h, HRGN) {
    DetachInvarNativeViewPlatform(&hostA, h);
  };
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(!ChildHwndStates().contains(reinterpret_cast<uintptr_t>(childA)));
  assert(!ChildFlyoutRegions().contains(reinterpret_cast<uintptr_t>(childA)));

  // Case 7a: NotifyMemberWindowRaisedPlatform while B is resizing 240 -> 260
  // raises B AND preserves requested width 260 (never rolls back to 240)!
  const int before_raises = g_wins[childB].raise_count;
  hostB.bounds = gfx::Rect(0, 0, 260, 600);
  g_on_set_window_pos = [&](HWND h, int) {
    assert(h == childB);
    NotifyMemberWindowRaisedPlatform(parent);
  };
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  assert(g_wins[childB].raise_count > before_raises);
  assert(g_wins[childB].w == 260);
  assert(ChildHwndStates()[reinterpret_cast<uintptr_t>(childB)].applied.w == 260);

  // Case 7b: NotifyMemberWindowRaisedPlatform while B is hiding MUST keep B hidden!
  hostB.drawn = false;
  g_on_show_hide = [&](HWND h) {
    assert(h == childB);
    NotifyMemberWindowRaisedPlatform(parent);
  };
  PositionChildHwnd(&hostB, childB, 0, 0, false, false);
  assert(!g_wins[childB].visible);
  assert(!ChildHwndStates()[reinterpret_cast<uintptr_t>(childB)].applied.visible);

  // Case 8: Two flyouts on same parent; raising first docks second -> second gets 0 raises!
  g_wins[childA] = MockWin{true, parent, false, 0, 0, 0, 0, false, 0};
  hostA.drawn = true;
  hostA.bounds = gfx::Rect(0, 0, 240, 600);
  hostB.drawn = true;
  hostB.bounds = gfx::Rect(0, 0, 240, 600);
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  const int b_raises_before_dock = g_wins[childB].raise_count;
  g_on_set_window_pos = [&](HWND h, int) {
    if (h == childA) {
      PositionChildHwnd(&hostB, childB, 0, 0, false, false);
    }
  };
  NotifyMemberWindowRaisedPlatform(parent);
  assert(g_wins[childB].raise_count == b_raises_before_dock);

  // Case 9: Both orderings of (member raise, dock) during in-flight resize produce 0 extra HWND_TOP!
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  const int r_before_1 = g_wins[childB].raise_count;
  hostB.bounds = gfx::Rect(0, 0, 260, 600);
  g_on_set_window_pos = [&](HWND h, int) {
    if (h == childB) {
      NotifyMemberWindowRaisedPlatform(parent);
      PositionChildHwnd(&hostB, childB, 0, 0, false, false);
    }
  };
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  assert(g_wins[childB].w == 260 && !g_wins[childB].has_rgn);
  assert(!ChildHwndStates()[reinterpret_cast<uintptr_t>(childB)].applied.flyout);
  assert(g_wins[childB].raise_count == r_before_1);
  // Reverse ordering (dock then member raise):
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  const int r_before_2 = g_wins[childB].raise_count;
  hostB.bounds = gfx::Rect(0, 0, 270, 600);
  g_on_set_window_pos = [&](HWND h, int) {
    if (h == childB) {
      PositionChildHwnd(&hostB, childB, 0, 0, false, false);
      NotifyMemberWindowRaisedPlatform(parent);
    }
  };
  PositionChildHwnd(&hostB, childB, 12, 12, true, false);
  assert(g_wins[childB].w == 270 && !g_wins[childB].has_rgn);
  assert(!ChildHwndStates()[reinterpret_cast<uintptr_t>(childB)].applied.flyout);
  assert(g_wins[childB].raise_count == r_before_2);

  // Case 10: Detach during non-null SetWindowRgn -> re-Attach when first
  // SetWindowRgn(nullptr) returns 0 -> subsequent docked sync retries and unclips!
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  g_on_set_window_rgn = [&](HWND h, HRGN r) {
    assert(r != nullptr && h == childA);
    DetachInvarNativeViewPlatform(&hostA, h);
  };
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(GetParent(childA) == HWND_MESSAGE && g_wins[childA].has_rgn);
  g_fail_next_unclip = true;
  g_unclip_attempts = 0;
  assert(AttachInvarNativeViewPlatform(&hostA, childA, true, 0x1111));
  assert(GetParent(childA) == parent);
  assert(g_unclip_attempts == 1 && g_wins[childA].has_rgn);
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(g_unclip_attempts == 2 && !g_wins[childA].has_rgn);
  // Third docked sync is now a no-op (no redundant SetWindowRgn):
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(g_unclip_attempts == 2 && !g_wins[childA].has_rgn);

  // Case 11: WinEvent hook lifecycle + late LegacyRenderWidgetHostHWND::SetBounds
  // reorder recovery + loop-free termination (EVEN when SetWindowPos itself fires
  // synchronous EVENT_OBJECT_REORDER!).
  HWND rwh = reinterpret_cast<HWND>(0x3001);
  g_wins[rwh] = MockWin{true, parent, true, 0, 0, 1200, 800, false, 0};
  ZOrderMoveTop(parent, childA);
  ZOrderMoveTop(parent, rwh);
  assert(g_hook_proc == nullptr);  // docked -> no hook installed
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_hook_proc != nullptr);  // flyout -> hook installed
  assert(GetWindow(childA, GW_HWNDPREV) == nullptr);  // childA on top of rwh
  // Simulate late M159 LegacyRenderWidgetHostHWND::SetBounds placing rwh above childA
  // 500ms after tab switch (with identical snapshot & zero sidebar calls):
  g_dispatch_reorder_on_raise = true;
  const int raises_before_late = g_wins[childA].raise_count;
  ZOrderMoveTop(parent, rwh);
  assert(GetWindow(childA, GW_HWNDPREV) == rwh);
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_REORDER,
              parent, OBJID_WINDOW, CHILDID_SELF, 0, 0);
  // Flyout MUST be back on top AND raise_count incremented by EXACTLY 1 (0 loop!):
  assert(GetWindow(childA, GW_HWNDPREV) == nullptr);
  assert(g_wins[childA].raise_count == raises_before_late + 1);
  // Second identical EVENT_OBJECT_REORDER while already on top -> 0 extra raises:
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_REORDER,
              parent, OBJID_WINDOW, CHILDID_SELF, 0, 0);
  assert(g_wins[childA].raise_count == raises_before_late + 1);
  // Parent EVENT_OBJECT_REORDER with OBJID_CLIENT (Windows child Z-order reorder):
  ZOrderMoveTop(parent, rwh);
  assert(GetWindow(childA, GW_HWNDPREV) == rwh);
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_REORDER,
              parent, OBJID_CLIENT, CHILDID_SELF, 0, 0);
  assert(GetWindow(childA, GW_HWNDPREV) == nullptr);
  assert(g_wins[childA].raise_count == raises_before_late + 2);
  // Second identical OBJID_CLIENT reorder while already on top -> 0 extra raises:
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_REORDER,
              parent, OBJID_CLIENT, CHILDID_SELF, 0, 0);
  assert(g_wins[childA].raise_count == raises_before_late + 2);
  // Simulate late EVENT_OBJECT_SHOW on newly shown sibling renderer above childA:
  ZOrderMoveTop(parent, rwh);
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_SHOW,
              rwh, OBJID_WINDOW, CHILDID_SELF, 0, 0);
  assert(GetWindow(childA, GW_HWNDPREV) == nullptr);
  assert(g_wins[childA].raise_count == raises_before_late + 3);
  // EVENT_OBJECT_SHOW with OBJID_CLIENT is ignored (SHOW only accepts OBJID_WINDOW):
  ZOrderMoveTop(parent, rwh);
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_SHOW,
              rwh, OBJID_CLIENT, CHILDID_SELF, 0, 0);
  assert(g_wins[childA].raise_count == raises_before_late + 3);
  // EVENT_OBJECT_HIDE is ignored (0 extra raises):
  g_hook_proc(reinterpret_cast<HWINEVENTHOOK>(1), EVENT_OBJECT_HIDE,
              rwh, OBJID_WINDOW, CHILDID_SELF, 0, 0);
  assert(g_wins[childA].raise_count == raises_before_late + 3);
  // Simulate OnTabStripModelChanged immediate RaiseFlyoutAboveSiblingsPlatform:
  RaiseFlyoutAboveSiblingsPlatform(&hostA);
  assert(GetWindow(childA, GW_HWNDPREV) == nullptr);
  assert(g_wins[childA].raise_count == raises_before_late + 4);
  g_dispatch_reorder_on_raise = false;
  // Docking tears down the WinEvent hook immediately:
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(g_hook_proc == nullptr);
  // Re-expanding then detaching also tears down the hook cleanly:
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_hook_proc != nullptr);
  DetachInvarNativeViewPlatform(&hostA, childA);
  assert(g_hook_proc == nullptr);
  assert(g_hook_installs == g_hook_uninstalls);

  DetachInvarNativeViewPlatform(&hostB, childB);
  assert(ChildHwndStates().empty() && HostMemberZEpochs().empty() && ChildInputConfigs().empty());

  // SetWindowSubclass failure MUST fail Attach, erase ChildInputConfigs, and restore prev parent:
  g_wins[childA].parent = reinterpret_cast<HWND>(0x9999);
  g_fail_set_window_subclass = true;
  assert(!AttachInvarNativeViewPlatform(&hostA, childA, true, 0x1111));
  assert(ChildInputConfigs().empty());
  assert(g_wins[childA].parent == reinterpret_cast<HWND>(0x9999));
  g_fail_set_window_subclass = false;
  return 0;
}
'''
    src = td / "child_hwnd_serializer_probe.cc"
    exe = td / f"child_hwnd_serializer_probe{EXE_EXT}"
    src.write_text(probe, encoding="utf-8")
    subprocess.run(
        [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", *sanitize, "-I", str(ROOT / "engine/overlay"), str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)


def run_input_subclass_probe(td: pathlib.Path, sanitize: list[str]) -> None:
    """Compile and execute production `ZanInvarShortcutSubclassProc` from
    `zan_invar_view_win.cc` verifying:
      1) Overlay (`forward_shortcuts=false`, `vsync_surface_key!=0`) kicks
         ZanWinVsyncPump on WM_MOUSEWHEEL/WM_MOUSEMOVE throttled at 100ms
         without forwarding WM_KEYDOWN to parent;
      2) Sidebar (`forward_shortcuts=true`, `vsync_surface_key!=0`) kicks
         ZanWinVsyncPump AND forwards Ctrl+K WM_KEYDOWN to parent;
      3) WM_MOUSEACTIVATE turns MA_ACTIVATEANDEAT -> MA_ACTIVATE and
         MA_NOACTIVATEANDEAT -> MA_NOACTIVATE while preserving MA_NOACTIVATE;
      4) WM_NCDESTROY cleans up ChildInputConfigs and removes subclass."""
    win_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc").read_text(encoding="utf-8")
    body = win_src[win_src.index("struct ChildInputConfig"):win_src.rindex("void PositionChildHwnd(views::NativeViewHost* host,")]
    probe = r'''
#include <cassert>
#include <cstdint>
#include <map>
#include <vector>

#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace base {
template <typename T>
class NoDestructor {
 public:
  T& operator*() { return val_; }
 private:
  T val_;
};
struct TimeDelta {
  int64_t ms = 0;
  int64_t InMilliseconds() const { return ms; }
};
struct TimeTicks {
  int64_t ms = 0;
  static int64_t g_now_ms;
  static TimeTicks Now() { return TimeTicks{g_now_ms}; }
  TimeDelta operator-(const TimeTicks& o) const { return TimeDelta{ms - o.ms}; }
};
int64_t TimeTicks::g_now_ms = 1000;
}  // namespace base

namespace zan {
struct ZanWinVsyncPump {
  std::vector<uint64_t> kicks;
  static ZanWinVsyncPump* Get() {
    static ZanWinVsyncPump inst;
    return &inst;
  }
  void Kick(uint64_t key) { kicks.push_back(key); }
};
}  // namespace zan

using HWND = void*;
using UINT = unsigned int;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using LRESULT = intptr_t;
using UINT_PTR = uintptr_t;
using DWORD_PTR = uintptr_t;
using BOOL = int;
using SHORT = short;
#define CALLBACK

constexpr UINT WM_NCDESTROY = 0x0082;
constexpr UINT WM_MOUSEACTIVATE = 0x0021;
constexpr UINT WM_KILLFOCUS = 0x0008;
constexpr UINT WM_KEYDOWN = 0x0100;
constexpr UINT WM_KEYUP = 0x0101;
constexpr UINT WM_SYSKEYDOWN = 0x0104;
constexpr UINT WM_SYSKEYUP = 0x0105;
constexpr UINT WM_SYSCHAR = 0x0106;
constexpr UINT WM_MOUSEMOVE = 0x0200;
constexpr UINT WM_LBUTTONDOWN = 0x0201;
constexpr UINT WM_MOUSEWHEEL = 0x020A;
constexpr UINT WM_PAINT = 0x000F;
constexpr LRESULT MA_ACTIVATE = 1;
constexpr LRESULT MA_ACTIVATEANDEAT = 2;
constexpr LRESULT MA_NOACTIVATE = 3;
constexpr LRESULT MA_NOACTIVATEANDEAT = 4;
constexpr UINT GA_ROOT = 2;
constexpr int VK_CONTROL = 0x11;
constexpr int VK_MENU = 0x12;
constexpr int VK_SHIFT = 0x10;

static HWND g_parent = reinterpret_cast<HWND>(0x100);
static LRESULT g_def_return = MA_ACTIVATE;
static int g_send_calls = 0;
static int g_remove_calls = 0;
static bool g_ctrl_down = false;

HWND GetAncestor(HWND, UINT) { return g_parent; }
HWND GetParent(HWND) { return g_parent; }
BOOL IsWindow(HWND h) { return h != nullptr; }
SHORT GetKeyState(int vk) { return (vk == VK_CONTROL && g_ctrl_down) ? static_cast<SHORT>(0x8000) : 0; }
LRESULT SendMessageW(HWND, UINT, WPARAM, LPARAM) { ++g_send_calls; return 0; }
using SUBCLASSPROC = LRESULT (*)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
BOOL RemoveWindowSubclass(HWND, SUBCLASSPROC, UINT_PTR) { ++g_remove_calls; return 1; }
LRESULT DefSubclassProc(HWND, UINT, WPARAM, LPARAM) { return g_def_return; }

namespace zan {
''' + body + r'''
}  // namespace zan

int main() {
  using namespace zan;
  HWND overlay_hwnd = reinterpret_cast<HWND>(0x2001);
  HWND sidebar_hwnd = reinterpret_cast<HWND>(0x2002);
  ChildInputConfigs()[reinterpret_cast<uintptr_t>(overlay_hwnd)] =
      ChildInputConfig{/*forward_shortcuts=*/false, /*vsync_surface_key=*/0xCAFE, -1};
  ChildInputConfigs()[reinterpret_cast<uintptr_t>(sidebar_hwnd)] =
      ChildInputConfig{/*forward_shortcuts=*/true, /*vsync_surface_key=*/0xBEEF, -1};

  // 1. Overlay WM_MOUSEWHEEL kicks pump once per 100ms; WM_PAINT does not kick.
  auto* pump = ZanWinVsyncPump::Get();
  base::TimeTicks::g_now_ms = 1000;
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_PAINT, 0, 0, kZanInvarShortcutSubclassId, 0);
  assert(pump->kicks.empty());
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_MOUSEWHEEL, 0, 0, kZanInvarShortcutSubclassId, 0);
  assert(pump->kicks.size() == 1 && pump->kicks.back() == 0xCAFE);
  base::TimeTicks::g_now_ms = 1050;
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_MOUSEWHEEL, 0, 0, kZanInvarShortcutSubclassId, 0);
  assert(pump->kicks.size() == 1);  // throttled within 100ms
  base::TimeTicks::g_now_ms = 1100;
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_MOUSEMOVE, 0, 0, kZanInvarShortcutSubclassId, 0);
  assert(pump->kicks.size() == 2 && pump->kicks.back() == 0xCAFE);
  base::TimeTicks::g_now_ms = 1200;
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_LBUTTONDOWN, 0, 0, kZanInvarShortcutSubclassId, 0);
  assert(pump->kicks.size() == 3 && pump->kicks.back() == 0xCAFE);

  // 2. Overlay does NOT forward Ctrl+K; Sidebar DOES forward Ctrl+K and kicks pump.
  g_ctrl_down = true;
  g_send_calls = 0;
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_KEYDOWN, 'K', 0, kZanInvarShortcutSubclassId, 0);
  assert(g_send_calls == 0);
  base::TimeTicks::g_now_ms = 1250;
  ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_KEYDOWN, 'K', 0, kZanInvarShortcutSubclassId, 0);
  assert(g_send_calls == 1);
  assert(pump->kicks.size() == 4 && pump->kicks.back() == 0xBEEF);

  // 3. WM_MOUSEACTIVATE turns MA_ACTIVATEANDEAT -> MA_ACTIVATE while strictly
  //    preserving MA_NOACTIVATEANDEAT and MA_NOACTIVATE so a non-activating
  //    parent is never activated by Invar's button-down SetFocus.
  g_def_return = MA_ACTIVATEANDEAT;
  assert(ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_MOUSEACTIVATE, 0, 0, kZanInvarShortcutSubclassId, 0) == MA_ACTIVATE);
  g_def_return = MA_NOACTIVATEANDEAT;
  assert(ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_MOUSEACTIVATE, 0, 0, kZanInvarShortcutSubclassId, 0) == MA_NOACTIVATEANDEAT);
  g_def_return = MA_NOACTIVATE;
  assert(ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_MOUSEACTIVATE, 0, 0, kZanInvarShortcutSubclassId, 0) == MA_NOACTIVATE);

  // 4. WM_NCDESTROY cleans up ChildInputConfigs cleanly.
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_NCDESTROY, 0, 0, kZanInvarShortcutSubclassId, 0);
  ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_NCDESTROY, 0, 0, kZanInvarShortcutSubclassId, 0);
  assert(ChildInputConfigs().empty() && g_remove_calls == 2);
  return 0;
}
'''
    src = td / "input_subclass_probe.cc"
    exe = td / f"input_subclass_probe{EXE_EXT}"
    src.write_text(probe, encoding="utf-8")
    subprocess.run(
        [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", *sanitize, "-I", str(ROOT / "engine/overlay"), str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)


def run_zen_curve_continuity_probe(td: pathlib.Path, sanitize: list[str]) -> None:
    """Directly compiles the production `ZanFlyoutCurveState` + `ComputeZanHoverWidthFactor`
    helpers extracted from `engine/scripts/apply-patches.mjs` and verifies:
      1) Uninterrupted reveal hits Zen's ~1.0109 peak at t=0.73 and settles to 1.0;
      2) Uninterrupted hide finishes by 150ms (u=0.75 of 200ms) with zero overshoot;
      3) Mid-flight reversal (expand->collapse and collapse->expand) across raw in
         (0, 1) has <1e-9 first-frame discontinuity AND strictly monotonic progress
         toward the new target (catching regressions that anchor to raw_hover_width);
      4) Compiles warning-free under -Wunsafe-buffer-usage -Werror on Clang."""
    apply_src = (ROOT / "engine/scripts/apply-patches.mjs").read_text(encoding="utf-8")
    s1 = apply_src.index("struct ZanFlyoutCurveState")
    e1 = apply_src.index("DEFINE_UI_CLASS_PROPERTY_TYPE", s1)
    struct_def = apply_src[s1:e1]
    s2 = apply_src.index("double InvertZanShortExpandTween")
    e2 = apply_src.index("}`,\n      \"tabbed_layout:zen_flyout_curve_helpers\"", s2) + 1
    helpers = apply_src[s2:e2]
    probe = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdio>

namespace gfx {
struct Tween {
  enum Type { EASE_IN_OUT_EMPHASIZED };
  static double CalculateValue(Type, double t) {
    // Asymmetric emphasized ease approximating M159's three-point Bezier.
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    return t < 0.35 ? 2.8 * t * t : 1.0 - std::pow(1.0 - t, 3.0) * 1.65;
  }
};
}  // namespace gfx

namespace browser_animations {
constexpr gfx::Tween::Type kShortExpandTween = gfx::Tween::EASE_IN_OUT_EMPHASIZED;
constexpr int kShortExpandHideMs = 200;
}  // namespace browser_animations
''' + struct_def + helpers + r'''
int main() {
  ZanFlyoutCurveState open_st, close_st;
  double peak = 0.0;
  for (int i = 0; i <= 100; ++i) {
    const double u = i / 100.0;
    const double raw = gfx::Tween::CalculateValue(browser_animations::kShortExpandTween, u);
    const double f = ComputeZanHoverWidthFactor(raw, true, false, &open_st);
    if (f > peak) peak = f;
  }
  assert(peak > 1.008 && peak < 1.015);
  assert(ComputeZanHoverWidthFactor(1.0, false, false, &open_st) == 1.0);

  for (int i = 0; i <= 100; ++i) {
    const double u = i / 100.0;
    const double raw = 1.0 - gfx::Tween::CalculateValue(browser_animations::kShortExpandTween, u);
    const double f = ComputeZanHoverWidthFactor(raw, false, true, &close_st);
    assert(f <= 1.0001 && f >= -0.0001);
    if (i >= 75) assert(f <= 0.005);
  }
  assert(ComputeZanHoverWidthFactor(0.0, false, false, &close_st) == 0.0);

  // Mid-flight reversals across interior raw values:
  // 0.000000 DIP first-frame discontinuity + subsequent frames move strictly toward target!
  for (double raw : {0.1, 0.25, 0.5, 0.75, 0.9}) {
    ZanFlyoutCurveState st;
    const double f_open = ComputeZanHoverWidthFactor(raw, true, false, &st);
    const double f_rev_close_0 = ComputeZanHoverWidthFactor(raw, false, true, &st);
    assert(std::fabs(f_open - f_rev_close_0) < 1e-9);
    const double next_close_raw = raw * 0.7;
    const double f_rev_close_1 = ComputeZanHoverWidthFactor(next_close_raw, false, true, &st);
    assert(f_rev_close_1 < f_rev_close_0 && f_rev_close_1 > 0.0);

    const double f_rev_open_0 = ComputeZanHoverWidthFactor(next_close_raw, true, false, &st);
    assert(std::fabs(f_rev_close_1 - f_rev_open_0) < 1e-9);
    const double next_open_raw = next_close_raw + (1.0 - next_close_raw) * 0.3;
    const double f_rev_open_1 = ComputeZanHoverWidthFactor(next_open_raw, true, false, &st);
    assert(f_rev_open_1 > f_rev_open_0);
  }
  return 0;
}
'''
    src = td / "zen_curve_continuity_probe.cc"
    exe = td / f"zen_curve_continuity_probe{EXE_EXT}"
    src.write_text(probe, encoding="utf-8")
    ver = subprocess.run([CXX, "--version"], capture_output=True, text=True).stdout.lower()
    extra_warn = ["-Wunsafe-buffer-usage"] if "clang" in ver else []
    subprocess.run(
        [CXX, "-std=c++20", "-Wall", "-Wextra", *extra_warn, "-Werror", *sanitize, str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)


MAIN_TABBED_LAYOUT = ROOT / "ui/scripts/vts_hover_probe_test.main_tabbed_layout.txt"
MAIN_TABBED_LAYOUT_SHA256 = "c2c94cf152da1e5d1ff2474d9884b0bc0ce28778575e6f27da2f83c12850588d"

PARENT_LAYOUT = r"""namespace @@NS@@ {

@@CURVE_STATE@@
constexpr int kZanFlyoutCurveStateKey = 7;

namespace {
@@CURVE_HELPERS@@
}  // namespace

// The strip as the parent layout reaches it, with this layout's curve state.
struct Strip {
  VerticalTabStripRegionView* r = nullptr;
  std::unique_ptr<ZanFlyoutCurveState> curve;
  gfx::Size GetPreferredSize() const { return r->GetPreferredSize(); }
  gfx::Size GetMinimumSize() const { return r->GetMinimumSize(); }
  int uncollapsed_width() const { return r->uncollapsed_width(); }
  const zan::ZanShellView* GetViewByID(int id) const { return r->GetViewByID(id); }
  ZanFlyoutCurveState* GetProperty(int) { return curve.get(); }
  ZanFlyoutCurveState* SetProperty(int, std::unique_ptr<ZanFlyoutCurveState> v) {
    curve = std::move(v);
    return curve.get();
  }
};

// browser_view_tabbed_layout_impl.cc: CalculateHorizontalLayout(),
// DoPreLayoutComputations() and the vertical tab strip's width in
// CalculateProposedLayout(), transcribed from Chromium (M159 == M160) around
// the texts named in run_toggle_sidebar_probe().
struct ParentLayout {
  struct Views {
    RawPtr<Strip> vertical_tab_strip_region_view;
  } v;
  const Views& views() const { return v; }
  Strip strip;
  const World* world = nullptr;
  int last_vertical_tab_strip_width_ = 0;

  struct HorizontalLayout {
    VerticalTabStripCollapsedState vertical_tab_strip_collapsed_state =
        VerticalTabStripCollapsedState::kExpanded;
    int vertical_tab_strip_width = 0;
    int min_content_width = 0;
    int side_panel_padding = 0;
  };
  struct OrganizerPanelAnimation {
    double reveal_amount = 0.0;
    OrganizerPanelLocation location = OrganizerPanelLocation::kNone;
  };
  struct VerticalTabStripAnimation {
    int current_motion = 0;
    double expand_on_hover_width = 0.0;
    double tab_strip_width = 0.0;
    bool is_expanding_or_collapsing() const {
      return current_motion == TabStripAnimations::kExpand ||
             current_motion == TabStripAnimations::kCollapse;
    }
  };
  struct TransientLayoutData {
    BrowserLayoutParams revised_params;
    TabStripType tab_strip_type = TabStripType::kVertical;
    HorizontalLayout horizontal_layout;
    OrganizerPanelAnimation organizer_panel_animation;
    VerticalTabStripAnimation vertical_tab_strip_animation;
@@TRANSIENT_FIELDS@@
  };
  std::unique_ptr<TransientLayoutData> layout_data_;

  int GetMinimumGrabHandlePadding() const { return 34; }
  VerticalTabStripCollapsedState GetVerticalTabStripCollapsedState() const {
    const int motion = BrowserAnimationController::Get().motion;
    if (motion == TabStripAnimations::kCollapse) {
      return VerticalTabStripCollapsedState::kCollapsing;
    }
    if (motion == TabStripAnimations::kExpand) {
      return VerticalTabStripCollapsedState::kExpanding;
    }
    return strip.r->state.collapsed ? VerticalTabStripCollapsedState::kCollapsed
                                    : VerticalTabStripCollapsedState::kExpanded;
  }
  OrganizerPanelAnimation CalculateOrganizerPanelAnimation() const {
    OrganizerPanelAnimation anim;
    anim.reveal_amount = world->organizer_reveal;
    if (anim.reveal_amount > 0.0) {
      anim.location = OrganizerPanelLocation::kVerticalTabStrip;
    }
    return anim;
  }
  VerticalTabStripAnimation CalculateVerticalTabStripAnimation() {
    const auto& controller = BrowserAnimationController::Get();
    return VerticalTabStripAnimation{controller.motion, controller.hover_width, controller.width};
  }

  HorizontalLayout CalculateHorizontalLayout(BrowserLayoutParams& params) const {
    HorizontalLayout layout;
    layout.min_content_width = world->contents_container_minimum_width;
    const int toolbar_minimum_width = world->toolbar_minimum_width;
    int min_vertical_tab_strip_width = 0;
    int preferred_vertical_tab_strip_width = 0;
    if (layout_data_->tab_strip_type == TabStripType::kVertical) {
      const auto* const vertical_tab_strip =
          views().vertical_tab_strip_region_view.get();
@@READ_PREFERRED@@
      layout.vertical_tab_strip_collapsed_state =
          GetVerticalTabStripCollapsedState();
      if (layout.vertical_tab_strip_collapsed_state ==
          VerticalTabStripCollapsedState::kCollapsed) {
        // Collapsed tab strip always gets its preferred size.
        min_vertical_tab_strip_width = preferred_vertical_tab_strip_width;
        IncreasePaddingToMinimum(params, GetMinimumGrabHandlePadding());
      } else {
        if (layout.vertical_tab_strip_collapsed_state ==
            VerticalTabStripCollapsedState::kExpanded) {
          min_vertical_tab_strip_width = std::max(
              vertical_tab_strip->GetMinimumSize().width(),
              base::ClampCeil(
                  params.leading_exclusion.ContentWithPadding().width()));
          if (layout_data_->organizer_panel_animation.location ==
              OrganizerPanelLocation::kVerticalTabStrip) {
            min_vertical_tab_strip_width =
                std::max(min_vertical_tab_strip_width,
                         organizer_panel::kOrganizerPanelMinWidth -
                             organizer_panel::kOrganizerPanelMinOverlap);
          }
        } else {
          min_vertical_tab_strip_width =
              vertical_tab_strip->GetMinimumSize().width();
        }
        // Account for grab handle. This has to be done after the minimum size
        // calculation.
        IncreasePaddingToMinimum(params, GetMinimumGrabHandlePadding());
        const int remainder =
            params.visual_client_area.width() - toolbar_minimum_width -
            base::ClampCeil(
                params.trailing_exclusion.ContentWithPadding().width());
        preferred_vertical_tab_strip_width =
            std::max(min_vertical_tab_strip_width,
                     std::min(remainder, preferred_vertical_tab_strip_width));
      }
    }
    int min_side_panel_width = 0;
    if (world->side_panel_visible) {
      min_side_panel_width = world->side_panel_minimum_width;
      layout.side_panel_padding = world->side_panel_inset;
    }
    layout.vertical_tab_strip_width = min_vertical_tab_strip_width;
    int remaining = params.visual_client_area.width() - layout.min_content_width -
                    layout.side_panel_padding - min_vertical_tab_strip_width -
                    min_side_panel_width;
    if (remaining > 0) {
      const int vertical_tab_strip_flex_amount =
          std::min(remaining, preferred_vertical_tab_strip_width -
                                  min_vertical_tab_strip_width);
      layout.vertical_tab_strip_width += vertical_tab_strip_flex_amount;
    }
    return layout;
  }

  void DoPreLayoutComputations(const BrowserLayoutParams& params) {
    layout_data_ = std::make_unique<TransientLayoutData>();
    layout_data_->revised_params = params;
    layout_data_->organizer_panel_animation = CalculateOrganizerPanelAnimation();
    layout_data_->horizontal_layout =
        CalculateHorizontalLayout(layout_data_->revised_params);
@@PRE_LAYOUT@@
  }

  int docked() const { return layout_data_->horizontal_layout.vertical_tab_strip_width; }

  int Width() {
    DoPreLayoutComputations(world->window);
    const VerticalTabStripAnimation& vertical_tab_strip_animation =
        layout_data_->vertical_tab_strip_animation;
    const HorizontalLayout& horizontal_layout = layout_data_->horizontal_layout;
@@WIDTH_BLOCK@@

      int vertical_tab_strip_width =
          horizontal_layout.vertical_tab_strip_width +
          vertical_tab_strip_hover_width;

      // The overall width during an expand must change monotonically.
      if (vertical_tab_strip_animation.current_motion ==
          TabStripAnimations::kExpand) {
@@CLAMP_TARGET@@
          vertical_tab_strip_width =
              std::clamp(vertical_tab_strip_width, target_width,
                         last_vertical_tab_strip_width_);
        } else {
          vertical_tab_strip_width =
              std::clamp(vertical_tab_strip_width,
                         last_vertical_tab_strip_width_, target_width);
        }
      } else {
        last_vertical_tab_strip_width_ = vertical_tab_strip_width;
      }
    // Whatever allocates again in this pass sees the strip's own sizes.
    BrowserLayoutParams again = world->window;
    assert(CalculateHorizontalLayout(again).vertical_tab_strip_width ==
           horizontal_layout.vertical_tab_strip_width);
    return vertical_tab_strip_width;
  }

  // Width this allocation gives the docked part on the last frame of an
  // expand in this window, asked of the strip's real sizes at that point.
  int LastExpandFrameWidth() {
    auto& controller = BrowserAnimationController::Get();
    const BrowserAnimationController saved_controller = controller;
    controller.motion = TabStripAnimations::kExpand;
    controller.width = 1.0;
    DoPreLayoutComputations(world->window);
    const int width = docked();
    controller = saved_controller;
    return width;
  }
};

}  // namespace @@NS@@
"""


def run_toggle_sidebar_probe(td: pathlib.Path, sanitize: list[str]) -> None:
    """Lays out the same frames twice - with the parent-layout text of this
    tree's `apply-patches.mjs` and with main's - and compares them.

    Main's text is `vts_hover_probe_test.main_tabbed_layout.txt`: the
    `browser_view_tabbed_layout_impl.cc` patch call of `apply-patches.mjs` at
    main 836ca69 (blob 20ba072e, lines 4848-5080), byte for byte (SHA-256
    checked here). Both sides run inside one transcription of the upstream code
    around them (Chromium M159 == M160): `CalculateHorizontalLayout()`,
    `DoPreLayoutComputations()`, the region-width sum and its monotonic clamp,
    `UpdateExpandOnHoverState()`, the strip's size queries, the animation
    controller's values (`gfx::Tween` Bezier constants, start-at-old-value
    scaling, return-to-default) stepped at real frame times, the organizer
    panel hidden 250 ms after a collapse starts, and a side panel that stays
    visible until its close motion ends. Where this tree patches upstream text
    main leaves alone, main's side gets the patch's `from` text, which is
    upstream's.
      1) Clicking the Zan toggle to collapse arms upstream's collapse-button
         latch. The pointer resting there must not bounce the sidebar back open
         when the collapse ends; moving to the leading edge must reveal the
         flyout, and the flyout must then survive the pointer crossing the
         hidden button's bounds.
      2) The recorded case: docking a fully open flyout (pin) in a window that
         gives the docked part its whole saved width.
      3) That dock, toggled again at any frame, three and four times: a
         straight line in the motion's progress from the width on screen to the
         saved width (or to 0), less than 1 DIP off it and never a step back,
         with the shell filling the region while it expands. Whether a dock is
         that case is decided by the test from the scene (flyout fully open, no
         organizer panel showing, main's allocation would give the docked part
         its whole saved width on the last frame of an expand), not read back
         from the code under test.
      4) Every frame of everything else is equal to main's, width and shell:
         tight windows, a flyout still revealing or already hiding, plain
         collapse / expand / reversal, member browsers, an embedded organizer
         panel, and a side panel, organizer panel, window size, fullscreen,
         scale factor, caption area or saved width changing under the motion.
         Under such a change a dock of case 3 is no longer a line; it still
         covers the docked part, moves only as far as the docked part and the
         band do, ends on the docked part alone, and its step onto the settled
         layout is never larger than main's.
      5) The reviewed counterexamples by value."""
    apply_src = (ROOT / "engine/scripts/apply-patches.mjs").read_text(encoding="utf-8")
    main_bytes = MAIN_TABBED_LAYOUT.read_bytes()
    assert hashlib.sha256(main_bytes).hexdigest() == MAIN_TABBED_LAYOUT_SHA256
    main_src = main_bytes.decode("utf-8")

    label = '"vts:v5_request_collapse_reset_hover_timers"'
    rc_start = apply_src.rindex(
        "`void VerticalTabStripRegionView::RequestCollapse(bool collapse) {", 0, apply_src.index(label)) + 1
    request_collapse_head = apply_src[rc_start:apply_src.index("`", rc_start)]

    reveal_tail = "self->AnimateExpandOnHover(/*expand=*/true);\n            }"
    reveal_end = apply_src.index(reveal_tail) + len(reveal_tail)
    edge_reveal = apply_src[apply_src.rindex("[](VerticalTabStripRegionView* self) {", 0, reveal_end):reveal_end]

    layout_anchor = "    const v5LayoutBlock = `"
    layout_start = apply_src.index(layout_anchor) + len(layout_anchor)
    layout_block = apply_src[layout_start:apply_src.index("\n\n  resize_area_->SetBoundsRect(", layout_start)]

    def patch_args(label: str) -> tuple[str, str]:
        """The (`from`, `to`) texts of this tree's replaceOnce() call labelled `label`."""
        end = apply_src.index('`,\n      "' + label + '"')
        to_start = apply_src.rindex("`", 0, end) + 1
        from_end = apply_src.rindex("`,\n", 0, to_start)
        return apply_src[apply_src.rindex("`", 0, from_end) + 1:from_end], apply_src[to_start:end]

    def parent_layout(ns: str, src: str, side: int) -> str:
        """`PARENT_LAYOUT` with the curve state, helpers and width block of `src`
        and side `side` (0 upstream's text, 1 this tree's) of the other patches."""
        s1 = src.index("struct ZanFlyoutCurveState")
        s2 = src.index("double InvertZanShortExpandTween")
        width_end = src.index("`,\n      \"tabbed_layout:zen_hover_width_factor\"")
        fields = {
            "NS": ns,
            "CURVE_STATE": src[s1:src.index("DEFINE_UI_CLASS_PROPERTY_TYPE", s1)],
            "CURVE_HELPERS": src[s2:src.index("}`,\n      \"tabbed_layout:zen_flyout_curve_helpers\"", s2) + 1],
            "WIDTH_BLOCK": src[src.rindex("`      ZanFlyoutCurveState* zan_curve_state = nullptr;", 0, width_end) + 1:width_end],
            "TRANSIENT_FIELDS": patch_args("tabbed_layout:zan_query_flag")[side],
            "READ_PREFERRED": patch_args("tabbed_layout:zan_query_preferred")[side],
            "PRE_LAYOUT": patch_args("tabbed_layout:zan_dock_band")[side],
            "CLAMP_TARGET": patch_args("tabbed_layout:zan_clamp_target")[side],
        }
        out = PARENT_LAYOUT
        for name, text in fields.items():
            assert out.count("@@" + name + "@@") >= 1
            out = out.replace("@@" + name + "@@", text)
        assert "@@" not in out
        return out

    prelude = HARNESS[:HARNESS.index("int main() {")].replace("METHODS", extract_helper_methods()).replace(
        "ZanVtsHelper::", "Harness::")
    probe = prelude + r"""
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

struct ProbeLogSink {
  template <class T>
  ProbeLogSink& operator<<(const T&) { return *this; }
};
#define VLOG(level) ProbeLogSink()

namespace base {
inline int ClampRound(double v) { return static_cast<int>(std::lround(v)); }
inline int ClampCeil(double v) { return static_cast<int>(std::ceil(v)); }
}  // namespace base

// chrome/browser/ui/tabs/organizer/organizer_panel_utils.h.
namespace organizer_panel {
inline constexpr int kOrganizerPanelMinWidth = 240;
inline constexpr int kOrganizerPanelMinOverlap = 20;
}  // namespace organizer_panel

namespace gfx {
struct Size {
  int w = 0;
  int h = 0;
  int width() const { return w; }
};

// ui/gfx/geometry/cubic_bezier.cc: y at the parameter where x(t) == x.
inline double SolveCubicBezier(double p1x, double p1y, double p2x, double p2y, double x) {
  if (x <= 0.0) return 0.0;
  if (x >= 1.0) return 1.0;
  auto coord = [](double a, double b, double t) {
    const double mt = 1.0 - t;
    return 3.0 * mt * mt * t * a + 3.0 * mt * t * t * b + t * t * t;
  };
  double lo = 0.0, hi = 1.0;
  for (int i = 0; i < 60; ++i) {
    const double mid = 0.5 * (lo + hi);
    (coord(p1x, p2x, mid) < x ? lo : hi) = mid;
  }
  return coord(p1y, p2y, 0.5 * (lo + hi));
}

// ui/gfx/animation/tween.cc + ui/gfx/geometry/three_point_cubic_bezier.cc.
struct Tween {
  enum Type { ACCEL_80_DECEL_20, EASE_IN_OUT_EMPHASIZED, FAST_OUT_SLOW_IN };
  static double CalculateValue(Type type, double x) {
    if (type == ACCEL_80_DECEL_20) {
      return SolveCubicBezier(0.8, 0.0, 0.8, 1.0, x);
    }
    if (type == FAST_OUT_SLOW_IN) {
      return SolveCubicBezier(0.4, 0.0, 0.2, 1.0, x);
    }
    constexpr double mx = 0.166666, my = 0.4;
    if (x < mx) {
      return SolveCubicBezier(0.05 / mx, 0.0 / my, 0.133333 / mx, 0.06 / my, x / mx) * my;
    }
    return SolveCubicBezier((0.208333 - mx) / (1 - mx), (0.82 - my) / (1 - my),
                            (0.25 - mx) / (1 - mx), (1.0 - my) / (1 - my),
                            (x - mx) / (1 - mx)) * (1 - my) + my;
  }
};
}  // namespace gfx

// chrome/browser/ui/views/animations/common_animation_values.{h,cc}.
namespace browser_animations {
constexpr gfx::Tween::Type kShortExpandTween = gfx::Tween::EASE_IN_OUT_EMPHASIZED;
constexpr int kShortExpandShowMs = 250;
constexpr int kShortExpandHideMs = 200;
}  // namespace browser_animations

struct PlatformMotion {
  int long_show_ms;
  int long_hide_ms;
  gfx::Tween::Type long_tween;
};
// kClipAndSingleReflow (Windows, Linux) vs continuous resize (macOS).
constexpr PlatformMotion kFlyover{300, 250, gfx::Tween::ACCEL_80_DECEL_20};
constexpr PlatformMotion kContinuous{400, 350, gfx::Tween::EASE_IN_OUT_EMPHASIZED};

namespace tabs {
inline constexpr int kVerticalTabStripDefaultUncollapsedWidth = 240;
inline constexpr int kVerticalTabStripUncollapsedMinWidth = 126;
}  // namespace tabs

struct TabStripAnimations {
  static constexpr int kVerticalTabStrip = 1;
  static constexpr int kExpand = 1;
  static constexpr int kCollapse = 2;
  static constexpr int kExpandOnHover = 3;
  static constexpr int kCollapseOnHover = 4;
  static constexpr int kTabStripWidth = 1;
  static constexpr int kTabStripHoverWidth = 2;
};

// BrowserAnimationController for the kVerticalTabStrip group
// (browser_animation_controller.cc + tab_strip_animations.cc): a motion's
// scaled progress is its tween of elapsed / duration; kTabStripWidth and
// kTabStripHoverWidth animate linearly in that progress, start at their old
// value, and a sequence the motion does not name returns to its default (0).
struct BrowserAnimationController {
  PlatformMotion platform = kFlyover;
  int motion = 0;
  double width = 0.0;        // kTabStripWidth
  double hover_width = 0.0;  // kTabStripHoverWidth
  double width0 = 0.0;
  double hover0 = 0.0;

  static const BrowserAnimationController* From(int) { return &Get(); }
  static BrowserAnimationController& Get() {
    static BrowserAnimationController c;
    return c;
  }
  int GetCurrentMotion(int) const { return motion; }
  std::optional<double> GetCurrentValue(int, int sequence) const {
    return sequence == TabStripAnimations::kTabStripWidth ? width : hover_width;
  }

  int duration_ms() const {
    switch (motion) {
      case TabStripAnimations::kExpand: return platform.long_show_ms;
      case TabStripAnimations::kCollapse: return platform.long_hide_ms;
      case TabStripAnimations::kExpandOnHover: return browser_animations::kShortExpandShowMs;
      default: return browser_animations::kShortExpandHideMs;
    }
  }
  void Start(int new_motion) {
    motion = new_motion;
    width0 = width;
    hover0 = hover_width;
  }
  // Returns the motion's scaled progress.
  double Advance(double elapsed_ms) {
    const double u = std::clamp(elapsed_ms / duration_ms(), 0.0, 1.0);
    const bool is_long = motion == TabStripAnimations::kExpand ||
                         motion == TabStripAnimations::kCollapse;
    const double s = gfx::Tween::CalculateValue(
        is_long ? platform.long_tween : browser_animations::kShortExpandTween, u);
    width = motion == TabStripAnimations::kExpand ? 1.0 - (1.0 - width0) * (1.0 - s)
                                                  : width0 * (1.0 - s);
    hover_width = motion == TabStripAnimations::kExpandOnHover
                      ? 1.0 - (1.0 - hover0) * (1.0 - s)
                      : hover0 * (1.0 - s);
    return s;
  }
  void End() {
    Advance(duration_ms());
    motion = 0;
  }
};

namespace zan {
struct ZanShellView {
  bool visible = false;
  bool flyout_active = false;
  gfx::Rect rect{0, 0, 0, 0};
  int reserved_top_caption_height() const { return 0; }
  void SetFlyoutLayoutActive(bool a) { flyout_active = a; }
  void SetFlyoutCornerRadii(int, int) {}
  void SetVisible(bool v) { visible = v; }
  void SetBoundsRect(gfx::Rect r) { rect = r; }
};
}  // namespace zan

struct HiddenView {
  void SetVisible(bool) {}
};

struct StateController {
  bool collapsed = false;
  bool ShouldDisplayVerticalTabs() const { return true; }
  bool IsCollapsed() const { return collapsed; }
  bool IsExpandOnHoverEnabled() const { return true; }
};

struct FocusManager {
  const void* focused = nullptr;
  const void* GetFocusedView() const { return focused; }
};

class VerticalTabStripRegionView;
std::map<VerticalTabStripRegionView*, std::unique_ptr<Harness>>&
ZanVtsHelpers() {
  static std::map<VerticalTabStripRegionView*, std::unique_ptr<Harness>> map;
  return map;
}

class VerticalTabStripRegionView {
 public:
  void RequestCollapse(bool collapse);  // production head + StartDockedMotion()
  void Layout();                        // production shell block

  // --- Upstream (vertical_tab_strip_region_view.cc, M159 == M160) ---------
  void UpdateExpandOnHoverState(std::optional<bool> hovered = std::nullopt) {
    if (!state_controller_->ShouldDisplayVerticalTabs() ||
        !state_controller_->IsCollapsed()) {
      ResetExpandOnHoverTimers();
      is_expanded_on_hover_ = false;
      return;
    }
    if (suppress_expand_on_hover_ && !IsCollapseButtonHovered()) {
      suppress_expand_on_hover_ = false;
    }
    if (force_collapse_lock_count_ > 0) {
      if (is_expanded_on_hover_) {
        AnimateExpandOnHover(/*expand=*/false);
      }
      return;
    }
    if (keep_current_state_lock_count_ > 0) {
      ResetExpandOnHoverTimers();
      return;
    }
    if (GetWidget() && !GetWidget()->ShouldPaintAsActive()) {
      if (is_expanded_on_hover_) {
        AnimateExpandOnHover(/*expand=*/false);
      } else {
        ResetExpandOnHoverTimers();
      }
      return;
    }
    const bool should_expand =
        !suppress_expand_on_hover_ &&
        state_controller_->IsExpandOnHoverEnabled() &&
        (hovered.value_or(IsMouseHovered()) ||
         (GetFocusManager() && Contains(GetFocusManager()->GetFocusedView())));
    if (!should_expand) {
      if (is_expanded_on_hover_ && keep_current_state_lock_count_ == 0) {
        AnimateExpandOnHover(/*expand=*/false);
      } else {
        ResetExpandOnHoverTimers();
      }
      return;
    }
    if (is_expanded_on_hover_) {
      return;
    }
    // CalculateMouseVelocityForExpandOnHover(): starts the heuristic timer
    // that expands a resting pointer after 50 ms.
    ++native_expand_timer_starts;
  }
  void OnCollapseStateChanged() { UpdateExpandOnHoverState(); }
  void OnMouseMoved() { UpdateExpandOnHoverState(true); }
  void AnimateExpandOnHover(bool expand) {
    is_expanded_on_hover_ = expand;
    ++(expand ? reveals : hides);
    BrowserAnimationController::Get().Start(
        expand ? TabStripAnimations::kExpandOnHover
               : TabStripAnimations::kCollapseOnHover);
    if (!expand && on_collapse_motion_started) {
      on_collapse_motion_started();
    }
  }
  // Tail of RequestCollapse(): start the docked motion. kExpand reports
  // "expanded" to the state controller when it starts.
  void StartDockedMotion(bool collapse) {
    BrowserAnimationController::Get().Start(
        collapse ? TabStripAnimations::kCollapse : TabStripAnimations::kExpand);
    if (!collapse) {
      state.collapsed = false;
      OnCollapseStateChanged();
    } else if (on_collapse_motion_started) {
      on_collapse_motion_started();
    }
  }
  // OnAnimationProgressed(kEnded): kCollapse reports "collapsed".
  void EndMotion() {
    auto& controller = BrowserAnimationController::Get();
    const bool collapsed_now = controller.motion == TabStripAnimations::kCollapse;
    controller.End();
    if (collapsed_now) {
      state.collapsed = true;
      OnCollapseStateChanged();
    }
  }
  // CalculatePreferredSize() / GetMinimumSize() as patched for the Zan shell
  // (0 DIP collapsed; a member browser's strip has no size).
  gfx::Size GetPreferredSize() const {
    if (member) {
      return gfx::Size{0, 0};
    }
    const auto& controller = BrowserAnimationController::Get();
    const double w = docked_w * controller.width;
    return gfx::Size{static_cast<int>(controller.motion == TabStripAnimations::kExpand
                                          ? std::floor(w)
                                          : std::ceil(w)),
                     0};
  }
  gfx::Size GetMinimumSize() const {
    return gfx::Size{(member || state.collapsed || IsAnimatingSize())
                         ? 0
                         : tabs::kVerticalTabStripUncollapsedMinWidth,
                     0};
  }

  // --- Model plumbing ------------------------------------------------------
  bool IsCollapseButtonHovered() const { return pointer_on_hidden_collapse_button; }
  bool IsMouseHovered() const { return pointer_in_region; }
  void ResetExpandOnHoverTimers() {}
  bool IsAnimatingSize() const { return BrowserAnimationController::Get().motion != 0; }
  Browser* browser_view() { return &browser; }
  Widget* GetWidget() { return &widget; }
  FocusManager* GetFocusManager() { return &focus_manager; }
  bool Contains(const void* view) const { return view != nullptr; }
  zan::ZanShellView* GetViewByID(int id) const {
    return (!member && id == zan::kZanShellViewId) ? &shell : nullptr;
  }
  gfx::Rect bounds() const { return gfx::Rect{0, 0, region_w, 800}; }
  int uncollapsed_width() const { return docked_w; }

  struct { bool collapsed = false; } target_collapse_state_;
  bool suppress_expand_on_hover_ = false;
  bool is_expanded_on_hover_ = false;
  int force_collapse_lock_count_ = 0;
  int keep_current_state_lock_count_ = 0;
  int resize_area_width_ = 5;
  StateController state;
  StateController* state_controller_ = &state;
  HiddenView hidden;
  HiddenView* top_button_container_ = &hidden;
  HiddenView* content_area_view_ = &hidden;
  HiddenView* resize_area_ = &hidden;
  Browser browser;
  Widget widget;
  FocusManager focus_manager;
  mutable zan::ZanShellView shell;
  std::function<void()> on_collapse_motion_started;
  bool member = false;

  bool pointer_on_hidden_collapse_button = false;
  bool pointer_in_region = false;
  int native_expand_timer_starts = 0;
  int reveals = 0;
  int hides = 0;
  int region_w = 0;
  int docked_w = 240;
};


""" + request_collapse_head + r"""
  StartDockedMotion(collapse);
}

void VerticalTabStripRegionView::Layout() {
""" + layout_block + r"""
}

// --- Shared by both parent layouts -------------------------------------------
enum class VerticalTabStripCollapsedState { kCollapsed, kCollapsing, kExpanding, kExpanded };
enum class OrganizerPanelLocation { kNone, kVerticalTabStrip };
enum class TabStripType { kVertical };
struct SidePanelContentAnimation {};

struct BrowserLayoutParams {
  struct Extent {
    float w = 0;
    float width() const { return w; }
  };
  struct Area {
    int w = 2000;
    int width() const { return w; }
  } visual_client_area;
  struct Exclusion {
    Extent content;
    float horizontal_padding = 0;
    Extent ContentWithPadding() const {
      return Extent{content.w + std::max(0.f, horizontal_padding)};
    }
  } leading_exclusion, trailing_exclusion;
};

// Increases the leading or trailing exclusion padding to `minimum`.
void IncreasePaddingToMinimum(BrowserLayoutParams& params, int minimum) {
  if (params.trailing_exclusion.content.width() > 0.0) {
    params.trailing_exclusion.horizontal_padding =
        std::max(params.trailing_exclusion.horizontal_padding,
                 static_cast<float>(minimum));
  } else if (params.leading_exclusion.content.width() > 0.0) {
    params.leading_exclusion.horizontal_padding =
        std::max(params.leading_exclusion.horizontal_padding,
                 static_cast<float>(minimum));
  }
}

template <class T>
struct RawPtr {
  T* p = nullptr;
  T* get() const { return p; }
  T* operator->() const { return p; }
};

// Everything outside the strip that the allocation reads. One instance feeds
// both layouts.
struct World {
  BrowserLayoutParams window;
  int toolbar_minimum_width = 24;
  int contents_container_minimum_width = 200;
  // Contents-height side panel: SidePanel::GetMinimumSize() is constant, and
  // the panel is visible from the start of its open motion to the end of its
  // close motion (side_panel.cc OnAnimationProgressed(kEnded)).
  bool side_panel_visible = false;
  int side_panel_minimum_width = 360;
  int side_panel_inset = 8;
  // OrganizerPanelAnimations::kVisibleWidth of a panel embedded in the strip.
  double organizer_reveal = 0.0;
};

""" + parent_layout("change", apply_src, 1) + "\n" + parent_layout("main_text", main_src, 0) + r"""
namespace {

const auto kLeadingEdgeReveal = """ + edge_reveal + r""";

struct Shell {
  bool visible = false;
  bool flyout = false;
  gfx::Rect rect{0, 0, 0, 0};
  bool operator==(const Shell& o) const {
    return visible == o.visible && flyout == o.flyout && rect.x() == o.rect.x() &&
           rect.y() == o.rect.y() && rect.width() == o.rect.width() &&
           rect.height() == o.rect.height();
  }
};

// One BrowserView layout pass, laid out by this change (`w`, `shell`) and by
// main's text (`w_main`, `shell_main`) from the same inputs.
struct Frame {
  double now = 0.0;
  double s = 0.0;  // scaled progress of the current motion
  int motion = 0;
  double p = 0.0;  // kTabStripWidth
  double h = 0.0;  // kTabStripHoverWidth
  int w = 0;
  int w_main = 0;
  int docked = 0;
  int docked_main = 0;
  Shell shell;
  Shell shell_main;
  bool docked_motion() const {
    return motion == TabStripAnimations::kExpand || motion == TabStripAnimations::kCollapse;
  }
};

struct Scene {
  // Starts docked and settled, in a window that can give the strip
  // `allocatable` DIP beside the page's 200 DIP minimum (trailing caption
  // buttons, 140 DIP).
  explicit Scene(int saved_w, PlatformMotion platform = kFlyover, int allocatable = 1500) {
    BrowserAnimationController::Get() = BrowserAnimationController{};
    BrowserAnimationController::Get().platform = platform;
    BrowserAnimationController::Get().width = 1.0;
    r.docked_w = saved_w;
    change.strip.r = main.strip.r = &r;
    change.v.vertical_tab_strip_region_view.p = &change.strip;
    main.v.vertical_tab_strip_region_view.p = &main.strip;
    change.world = main.world = &world;
    world.window.trailing_exclusion.content.w = 140;
    SetAllocatable(allocatable);
    ZanVtsHelpers()[&r] = std::make_unique<Harness>();
    // organizer_panel_controller.cc OnVerticalTabStripAnimation(): kCollapse
    // and kCollapseOnHover hide the panel when they start (kHideInVerticalTabs,
    // 250 ms).
    r.on_collapse_motion_started = [this] {
      if (world.organizer_reveal > 0.0 && organizer_hide_t0 < 0.0) {
        organizer_hide_t0 = now;
      }
    };
  }
  ~Scene() { ZanVtsHelpers().erase(&r); }

  void SetAllocatable(int allocatable) {
    world.window.visual_client_area.w =
        allocatable + world.contents_container_minimum_width +
        (world.side_panel_visible ? world.side_panel_minimum_width + world.side_panel_inset : 0);
  }
  // The toolbar's minimum width, not the page's, limits the strip.
  void BindByToolbar(int allocatable) {
    world.window.visual_client_area.w = allocatable + 1000;
    world.contents_container_minimum_width = 0;
    world.toolbar_minimum_width =
        1000 - (world.window.trailing_exclusion.content.w > 0 ? 140 + 34 : 0);
  }
  void ShowOrganizer() {
    world.organizer_reveal = 1.0;
    organizer_hide_t0 = -1.0;
  }
  void At(double at_ms, std::function<void(Scene&)> change_world) {
    schedule.emplace_back(at_ms, std::move(change_world));
  }
  void ApplyWorld() {
    if (organizer_hide_t0 >= 0.0) {
      const double u = (now - organizer_hide_t0) / 250.0;
      world.organizer_reveal =
          u >= 1.0 ? 0.0 : 1.0 - gfx::Tween::CalculateValue(gfx::Tween::FAST_OUT_SLOW_IN, u);
    }
    for (auto& [at_ms, change_world] : schedule) {
      if (change_world && now >= at_ms) {
        change_world(*this);
        change_world = nullptr;
      }
    }
  }

  // One BrowserView layout pass in both layouts: parent width, then the
  // region's own layout (main's first, so the region is left as this change
  // lays it out).
  int LayoutFrame() {
    ApplyWorld();
    const auto& controller = BrowserAnimationController::Get();
    Frame f;
    f.now = now;
    f.s = scaled;
    f.motion = controller.motion;
    f.p = controller.width;
    f.h = controller.hover_width;
    f.w_main = main.Width();
    f.docked_main = main.docked();
    r.region_w = f.w_main;
    r.Layout();
    f.shell_main = Shell{r.shell.visible, r.shell.flyout_active, r.shell.rect};
    f.w = change.Width();
    f.docked = change.docked();
    r.region_w = f.w;
    r.Layout();
    f.shell = Shell{r.shell.visible, r.shell.flyout_active, r.shell.rect};
    // The settled-and-expanded query never leaks into the frame's allocation.
    assert(f.docked == f.docked_main);
    last = f;
    if (on_frame) {
      on_frame(f);
    }
    return f.w;
  }
  // Toggle Sidebar as the user reaches it (Zan toggle, shortcut, palette).
  void ToggleSidebar(bool collapse) {
    ApplyWorld();
    const auto& controller = BrowserAnimationController::Get();
    if (controller.motion != TabStripAnimations::kExpand &&
        controller.motion != TabStripAnimations::kCollapse) {
      // A docked motion begins. What this change is expected to do with it,
      // from the scene alone: the whole band only for a fully open flyout
      // docked with no organizer panel showing in a window where main's
      // allocation would give the docked part its whole saved width.
      expect_whole_band = !collapse && controller.hover_width == 1.0 &&
                          controller.width == 0.0 && world.organizer_reveal == 0.0 &&
                          main.LastExpandFrameWidth() == r.docked_w;
    }
    r.RequestCollapse(collapse);
  }
  // Runs the current motion at `hz`: the frame at `first_ms`, every vsync
  // after it and (unless stopped early) the 100% frame delivered while the
  // motion is still set, then the settled frame. Returns (scaled progress,
  // region width) per frame; `each_frame` runs right after each layout.
  std::vector<std::pair<double, int>> Play(
      double hz,
      double stop_at_ms = -1.0,
      const std::function<void()>& each_frame = [] {},
      double first_ms = 0.0) {
    auto& controller = BrowserAnimationController::Get();
    std::vector<std::pair<double, int>> frames;
    const double duration = controller.duration_ms();
    const double t0 = now;
    for (int k = 0;; ++k) {
      const double t = first_ms + k * 1000.0 / hz;
      if (t >= duration || (stop_at_ms >= 0.0 && t > stop_at_ms)) {
        break;
      }
      now = t0 + t;
      scaled = controller.Advance(t);
      frames.emplace_back(scaled, LayoutFrame());
      each_frame();
    }
    if (stop_at_ms < 0.0) {
      now = t0 + duration;
      scaled = controller.Advance(duration);
      frames.emplace_back(1.0, LayoutFrame());
      each_frame();
      r.EndMotion();
      frames.emplace_back(1.0, LayoutFrame());
      each_frame();
    }
    return frames;
  }
  void StartCollapsed() {
    r.state.collapsed = true;
    BrowserAnimationController::Get().width = 0.0;
    LayoutFrame();
  }
  void OpenFlyout() {
    StartCollapsed();
    kLeadingEdgeReveal(&r);
    assert(r.is_expanded_on_hover_);
    Play(60.0);
  }
  void ExpectFilled() const {
    assert(r.shell.visible && !r.shell.flyout_active);
    assert(r.shell.rect.x() == 0 && r.shell.rect.y() == 0);
    assert(r.shell.rect.width() == r.region_w - r.resize_area_width_);
    assert(r.shell.rect.height() == 800);
  }

  VerticalTabStripRegionView r;
  World world;
  change::ParentLayout change;
  main_text::ParentLayout main;
  double now = 0.0;
  double scaled = 0.0;
  double organizer_hide_t0 = -1.0;
  std::vector<std::pair<double, std::function<void(Scene&)>>> schedule;
  bool expect_whole_band = false;
  Frame last;
  std::function<void(const Frame&)> on_frame;
};

// --- Scenarios ----------------------------------------------------------------
enum class Start { kPinOpen, kPinRevealing, kPinHiding, kCollapse, kExpandHidden };
enum class Window { kPlain, kToolbarBound, kLeadingCaption };
enum class Disturb {
  kNone,
  kSidePanelOpens,
  kSidePanelCloses,   // visible from the start, gone at `at_ms`
  kOrganizerOpens,
  kWindowNarrows,     // to 180 DIP allocatable
  kWindowWidens,      // to ample
  kDragNarrower,      // 12 DIP narrower on every frame from `at_ms`
  kDragWider,
  kFullscreen,        // caption areas go away, client area grows
  kDpiChange,         // every DIP length of the window x 0.8
  kLeadingCaption,    // caption buttons move to the leading side (120 DIP)
  kSavedWidth,        // the saved width changes to 300 DIP
};

struct Scenario {
  PlatformMotion platform = kFlyover;
  double hz = 60.0;
  int saved_w = 400;
  int allocatable = 1500;
  Window window = Window::kPlain;
  bool organizer = false;  // embedded panel showing at the start
  bool member = false;
  Start start = Start::kPinOpen;
  std::vector<int> plan;   // frame at which each following toggle lands
  Disturb disturb = Disturb::kNone;
  double at_ms = 0.0;      // after the first toggle
  double first_ms = 0.0;   // first layout pass after each toggle
};

struct Outcome {
  bool whole_band = false;     // expected (and verified) for the docked motion
  int frames = 0;
  int frames_equal_to_main = 0;
  int frames_differing = 0;
  int max_step = 0;            // largest move between neighbouring frames
  int max_step_main = 0;
  int end_step = 0;            // last animated frame -> settled frame
  int end_step_main = 0;
  std::vector<int> widths;
  std::vector<int> widths_main;
};

// A failed expectation inside Run() names the scenario and the frame.
const Scenario* g_scenario = nullptr;
const Frame* g_frame = nullptr;
[[noreturn]] void Fail(const char* what, int line) {
  std::fprintf(stderr, "toggle_sidebar_probe.cc:%d: %s\n", line, what);
  if (const Scenario* sc = g_scenario) {
    std::fprintf(stderr,
                 "  scenario: motion %d ms, %.0f Hz, saved %d, allocatable %d, window %d, "
                 "organizer %d, member %d, start %d, disturbance %d at %.1f ms, first frame %.1f ms, plan",
                 sc->platform.long_show_ms, sc->hz, sc->saved_w, sc->allocatable,
                 static_cast<int>(sc->window), sc->organizer, sc->member,
                 static_cast<int>(sc->start), static_cast<int>(sc->disturb), sc->at_ms, sc->first_ms);
    for (const int k : sc->plan) {
      std::fprintf(stderr, " %d", k);
    }
    std::fprintf(stderr, "\n");
  }
  if (const Frame* f = g_frame) {
    std::fprintf(stderr,
                 "  frame: t %.1f ms, motion %d, s %.4f, width seq %.4f, hover seq %.4f, "
                 "region %d (main %d), docked %d, shell x %d w %d (main x %d w %d)\n",
                 f->now, f->motion, f->s, f->p, f->h, f->w, f->w_main, f->docked,
                 f->shell.rect.x(), f->shell.rect.width(), f->shell_main.rect.x(),
                 f->shell_main.rect.width());
  }
  std::abort();
}
#define EXPECT(cond) ((cond) ? void() : Fail(#cond, __LINE__))

void ApplyDisturbance(Scene& scene, const Scenario& sc, double t0) {
  const double at = t0 + sc.at_ms;
  switch (sc.disturb) {
    case Disturb::kNone:
    case Disturb::kSidePanelCloses:
      break;
    case Disturb::kSidePanelOpens:
      scene.At(at, [](Scene& s) { s.world.side_panel_visible = true; });
      break;
    case Disturb::kOrganizerOpens:
      scene.At(at, [](Scene& s) { s.ShowOrganizer(); });
      break;
    case Disturb::kWindowNarrows:
      scene.At(at, [](Scene& s) { s.SetAllocatable(180); });
      break;
    case Disturb::kWindowWidens:
      scene.At(at, [](Scene& s) { s.SetAllocatable(1500); });
      break;
    case Disturb::kDragNarrower:
    case Disturb::kDragWider:
      for (int k = 0; k * 1000.0 / sc.hz < 1200.0; ++k) {
        const int step = sc.disturb == Disturb::kDragNarrower ? -12 : 12;
        scene.At(at + k * 1000.0 / sc.hz, [step](Scene& s) {
          s.world.window.visual_client_area.w =
              std::max(300, s.world.window.visual_client_area.w + step);
        });
      }
      break;
    case Disturb::kFullscreen:
      scene.At(at, [](Scene& s) {
        s.world.window.trailing_exclusion.content.w = 0;
        s.world.window.leading_exclusion.content.w = 0;
        s.world.window.visual_client_area.w += 160;
      });
      break;
    case Disturb::kDpiChange:
      scene.At(at, [](Scene& s) {
        s.world.window.visual_client_area.w = s.world.window.visual_client_area.w * 4 / 5;
        s.world.window.trailing_exclusion.content.w *= 0.8f;
        s.world.window.leading_exclusion.content.w *= 0.8f;
      });
      break;
    case Disturb::kLeadingCaption:
      scene.At(at, [](Scene& s) {
        s.world.window.trailing_exclusion.content.w = 0;
        s.world.window.leading_exclusion.content.w = 120;
      });
      break;
    case Disturb::kSavedWidth:
      scene.At(at, [](Scene& s) { s.r.docked_w = 300; });
      break;
  }
}

// Plays `sc` and checks every frame against main's text.
Outcome Run(const Scenario& sc) {
  g_scenario = &sc;
  g_frame = nullptr;
  Scene scene(sc.saved_w, sc.platform, sc.allocatable);
  auto& r = scene.r;
  auto& controller = BrowserAnimationController::Get();
  r.member = sc.member;
  switch (sc.window) {
    case Window::kPlain:
      break;
    case Window::kToolbarBound:
      scene.BindByToolbar(sc.allocatable);
      break;
    case Window::kLeadingCaption:
      scene.world.window.trailing_exclusion.content.w = 0;
      scene.world.window.leading_exclusion.content.w = 120;
      break;
  }
  if (sc.disturb == Disturb::kSidePanelCloses) {
    // The window keeps its size: the panel's 368 DIP come out of what the
    // strip can get until the panel goes.
    scene.world.side_panel_visible = true;
  }

  Outcome out;
  bool in_segment = false;
  bool whole_band = false;
  bool segment_seen = false;
  bool has_prev = false;
  Frame prev;
  double leg_from = 0.0;
  int leg_motion = 0;
  const bool disturbed = sc.disturb != Disturb::kNone;
  scene.on_frame = [&](const Frame& f) {
    g_frame = &f;
    ++out.frames;
    if (f.docked_motion() && !in_segment) {
      in_segment = true;
      segment_seen = true;
      whole_band = scene.expect_whole_band;
      out.whole_band = whole_band;
      leg_motion = 0;
    } else if (!f.docked_motion() && in_segment) {
      in_segment = false;
      // The strip has settled: both layouts are upstream's again. The last
      // animated frame of the whole-band motion was the docked part alone
      // (main's own allocation), with nothing held on top of it.
      EXPECT(f.w == f.w_main && f.shell == f.shell_main);
      EXPECT(!whole_band || prev.w == prev.docked);
      out.end_step = std::abs(f.w - prev.w);
      out.end_step_main = std::abs(f.w_main - prev.w_main);
      whole_band = false;
    }
    if (!(in_segment && whole_band)) {
      // Outside the one motion this change is for: main's text, frame by
      // frame, to the DIP.
      EXPECT(f.w == f.w_main);
      EXPECT(f.shell == f.shell_main);
      ++out.frames_equal_to_main;
    } else {
      out.frames_differing += f.w != f.w_main;
      EXPECT(f.w >= f.docked);  // covers the page's edge
      if (f.motion != leg_motion || f.s < prev.s) {
        // A toggle: the new motion starts from the width on screen (its
        // first layout pass may come after its first instant).
        leg_motion = f.motion;
        const double to = f.motion == TabStripAnimations::kExpand ? r.docked_w : 0.0;
        leg_from = (r.docked_w * f.p + 240.0 * f.h - to * f.s) / (1.0 - f.s);
        EXPECT(f.s > 0.0 || !has_prev || std::abs(f.w - prev.w) <= 1);
        EXPECT(disturbed || !has_prev || std::fabs(leg_from - prev.w) < 1.0);
      }
      if (!disturbed) {
        // A straight line in the motion's progress from the width on screen
        // to the saved width (kExpand) or to 0 (kCollapse), rounded once
        // (never below the docked part, which upstream rounds up while
        // collapsing): less than 1 DIP off the line, and never a step back.
        const double to = f.motion == TabStripAnimations::kExpand ? r.docked_w : 0.0;
        const double line = leg_from + (to - leg_from) * f.s;
        EXPECT(std::fabs(f.w - line) < 1.0);
        EXPECT(f.s == 0.0 || (to >= leg_from ? f.w >= prev.w : f.w <= prev.w));
        if (f.motion == TabStripAnimations::kExpand) {
          scene.ExpectFilled();
        }
      } else if (has_prev && prev.docked_motion()) {
        // Whatever else changes, the region moves by what the docked part
        // (main's own allocation, identical in both) and the band move.
        EXPECT(std::abs(f.w - prev.w) <=
               std::abs(f.docked - prev.docked) +
                   static_cast<int>(std::ceil(240.0 * std::fabs(f.h - prev.h))) + 2);
      }
    }
    if (has_prev && segment_seen) {
      out.max_step = std::max(out.max_step, std::abs(f.w - prev.w));
      out.max_step_main = std::max(out.max_step_main, std::abs(f.w_main - prev.w_main));
    }
    if (segment_seen) {
      out.widths.push_back(f.w);
      out.widths_main.push_back(f.w_main);
    }
    prev = f;
    has_prev = true;
  };

  // Put the strip in its starting state.
  if (sc.organizer) {
    scene.ShowOrganizer();
  }
  bool collapse = false;
  switch (sc.start) {
    case Start::kPinOpen:
      scene.OpenFlyout();
      if (sc.organizer) {
        scene.ShowOrganizer();
      }
      scene.LayoutFrame();
      break;
    case Start::kPinRevealing:
      scene.StartCollapsed();
      kLeadingEdgeReveal(&r);
      scene.Play(60.0, 50.0);
      break;
    case Start::kPinHiding:
      scene.OpenFlyout();
      if (sc.organizer) {
        scene.ShowOrganizer();
      }
      scene.LayoutFrame();
      r.AnimateExpandOnHover(/*expand=*/false);
      scene.Play(60.0, 17.0);
      break;
    case Start::kCollapse:
      scene.LayoutFrame();
      collapse = true;
      break;
    case Start::kExpandHidden:
      scene.StartCollapsed();
      break;
  }

  ApplyDisturbance(scene, sc, scene.now);
  scene.ToggleSidebar(collapse);
  for (size_t leg = 0;; ++leg) {
    if (leg == sc.plan.size()) {
      scene.Play(sc.hz, -1.0, [] {}, sc.first_ms);
      break;
    }
    const double stop_ms =
        std::min(sc.plan[leg] * 1000.0 / sc.hz, controller.duration_ms() - 1.0);
    scene.Play(sc.hz, std::max(stop_ms, sc.first_ms), [] {}, sc.first_ms);
    collapse = !collapse;
    scene.ToggleSidebar(collapse);
  }
  // Settled, and it stays there. (Not part of `out.widths`: checked with the
  // frame observer off.)
  const int settled_w = scene.last.w;
  scene.on_frame = nullptr;
  EXPECT(scene.LayoutFrame() == settled_w && scene.last.w_main == settled_w);
  g_scenario = nullptr;
  g_frame = nullptr;
  return out;
}

}  // namespace

int main() {
  // 1) Collapse-button hover latch.
  {
    Scene scene(400);
    auto& r = scene.r;
    // Without the Zan helper (not in a widget / shell disabled) nothing here
    // touches upstream's latch.
    ZanVtsHelpers().erase(&r);
    r.pointer_on_hidden_collapse_button = true;
    r.RequestCollapse(true);
    assert(r.suppress_expand_on_hover_);
    r.EndMotion();
    r.pointer_on_hidden_collapse_button = false;
    r.UpdateExpandOnHoverState();
    assert(!r.suppress_expand_on_hover_ && r.state.collapsed);
    r.RequestCollapse(false);
    r.EndMotion();
    ZanVtsHelpers()[&r] = std::make_unique<Harness>();
    scene.LayoutFrame();
    scene.ExpectFilled();
    assert(r.region_w == 400);

    // Recording 00:30.96: click the Zan toggle while docked. The hidden
    // upstream collapse button lies under it, so upstream sees it hovered and
    // arms its latch; keyboard focus is inside the sidebar (worst case).
    r.pointer_on_hidden_collapse_button = true;
    r.focus_manager.focused = &r;
    scene.ToggleSidebar(/*collapse=*/true);
    assert(r.suppress_expand_on_hover_);
    // The pointer rests there while the collapse plays and ends
    // (SetCollapsed -> OnCollapseStateChanged -> UpdateExpandOnHoverState):
    // upstream's own expand must stay suppressed, or the sidebar bounces back.
    scene.Play(60.0);
    assert(r.state.collapsed && r.region_w == 0 && !r.shell.visible);
    assert(r.native_expand_timer_starts == 0 && r.reveals == 0 &&
           !r.is_expanded_on_hover_);

    // 00:31.26 - 00:36.9: the pointer leaves the button and touches the
    // leading edge seven times. The 0 DIP region gets no mouse event, so
    // upstream never re-checks its latch; the edge reveal must still open the
    // flyout, and release the latch.
    r.pointer_on_hidden_collapse_button = false;
    kLeadingEdgeReveal(&r);
    assert(r.reveals == 1 && r.is_expanded_on_hover_ && !r.suppress_expand_on_hover_);
    scene.Play(60.0);
    assert(r.region_w == 240 && r.shell.flyout_active);
    // The flyout is open; the pointer crosses the strip of the hidden button
    // that the card does not cover (mouse-move on the region). A latch still
    // armed would collapse the flyout right here.
    r.pointer_on_hidden_collapse_button = true;
    r.pointer_in_region = true;
    r.OnMouseMoved();
    assert(r.is_expanded_on_hover_ && r.hides == 0);

    // Real upstream locks still veto the reveal.
    r.is_expanded_on_hover_ = false;
    r.force_collapse_lock_count_ = 1;
    kLeadingEdgeReveal(&r);
    assert(r.reveals == 1 && !r.is_expanded_on_hover_);
  }

  const PlatformMotion kPlatforms[] = {kFlyover, kContinuous};
  long runs = 0, frames = 0, frames_equal = 0, band_runs = 0;

  // 2) The recorded case (docking a fully open flyout, saved width 400, a
  //    window with room for it; flyover motion, 60 Hz). 0.3.6 held 240 DIP for
  //    ~206 ms and then moved 54 DIP in one frame; main still does.
  {
    const Outcome o = Run(Scenario{});
    assert(o.whole_band && o.frames_differing > 0);
    assert(o.widths.front() == 240 && o.widths.back() == 400);
    assert(o.max_step <= 23 && o.max_step_main >= 50);
    assert(o.end_step == 0 && o.end_step_main == 0);
    assert(o.widths[12] >= 290 && o.widths_main[12] == 240);  // 200 ms in
  }

  // 3) Docking a fully open flyout, undisturbed, toggled again at any frame
  //    (also three and four toggles in a row): every frame is on the straight
  //    line Run() checks, wherever the window gives the docked part its whole
  //    saved width; everywhere else every frame equals main's.
  for (const PlatformMotion platform : kPlatforms) {
    for (const double hz : {20.0, 60.0, 240.0}) {
      const int frames_per_motion = static_cast<int>(platform.long_show_ms * hz / 1000.0);
      const int stride = hz > 100.0 ? 12 : 1;
      for (const int saved_w : {400, 320, 241, 240, 200, 126}) {
        for (const int allocatable : {100, 180, 240, 300, 400, 1500}) {
          for (const Window window : {Window::kPlain, Window::kToolbarBound, Window::kLeadingCaption}) {
            for (const bool organizer : {false, true}) {
              Scenario sc;
              sc.platform = platform;
              sc.hz = hz;
              sc.saved_w = saved_w;
              sc.allocatable = allocatable;
              sc.window = window;
              sc.organizer = organizer;
              // Every frame in the plain window; three of them elsewhere.
              const bool every_frame = window == Window::kPlain && !organizer;
              std::vector<std::vector<int>> plans = {
                  {}, {1}, {frames_per_motion / 2}, {frames_per_motion - 1}};
              for (int k = 0; every_frame && k < frames_per_motion; k += stride) {
                plans.push_back({k});
                if (k % 3 == 0) {
                  plans.push_back({k, 1});
                  plans.push_back({k, frames_per_motion / 3, k});
                }
              }
              for (const auto& plan : plans) {
                sc.plan = plan;
                const Outcome o = Run(sc);
                // In scope exactly where the docked part gets its whole saved
                // width and no organizer panel shows.
                assert(o.whole_band == (!organizer && saved_w <= allocatable));
                ++runs;
                frames += o.frames;
                frames_equal += o.frames_equal_to_main;
                band_runs += o.whole_band;
                if (o.whole_band && plan.empty()) {
                  assert(o.widths.front() == 240 && o.widths.back() == saved_w);
                  assert(o.end_step == 0);
                }
              }
            }
          }
        }
      }
    }
  }

  // 4) Everything that is not that motion equals main's text on every frame
  //    (asserted inside Run()): docking a flyout that is still revealing or
  //    already hiding, plain collapse / expand / reversal, member browsers,
  //    an embedded organizer panel (hidden by upstream when a collapse
  //    starts), and each input that can change under a motion.
  const Disturb kDisturbances[] = {
      Disturb::kNone,          Disturb::kSidePanelOpens, Disturb::kSidePanelCloses,
      Disturb::kOrganizerOpens, Disturb::kWindowNarrows,  Disturb::kWindowWidens,
      Disturb::kDragNarrower,  Disturb::kDragWider,      Disturb::kFullscreen,
      Disturb::kDpiChange,     Disturb::kLeadingCaption, Disturb::kSavedWidth};
  struct Worst {
    int excess = 0;  // over main's largest step in the same sequence
    int step = 0;
    int twin = 0;    // the same dock with nothing changing under it
    int main_step = 0;
    int runs = 0;
    int runs_over_main = 0;
    int runs_over_twin = 0;
    Scenario sc;
  };
  std::map<int, Worst> worst;
  for (const PlatformMotion platform : kPlatforms) {
    for (const double hz : {20.0, 60.0, 240.0}) {
      const int frames_per_motion = static_cast<int>(platform.long_show_ms * hz / 1000.0);
      // The full grid at 60 Hz on the flyover motion; the rest sample it.
      const bool full = hz == 60.0 && platform.long_show_ms == kFlyover.long_show_ms;
      const std::vector<double> times =
          full ? std::vector<double>{0.0, 60.0, 150.0, 200.0, 290.0} : std::vector<double>{150.0};
      std::vector<std::vector<int>> plans = {{}, {frames_per_motion / 2, frames_per_motion / 4}};
      if (full) {
        plans.push_back({frames_per_motion / 6});
        plans.push_back({frames_per_motion * 2 / 3});
      }
      for (const int saved_w : {400, 200}) {
        for (const int allocatable : {180, 548, 1500}) {
          for (const bool organizer : {false, true}) {
            for (const bool member : {false, true}) {
              for (const Start start : {Start::kPinOpen, Start::kPinRevealing, Start::kPinHiding,
                                        Start::kCollapse, Start::kExpandHidden}) {
                if (member && (!full || start == Start::kPinRevealing || start == Start::kPinHiding)) {
                  continue;
                }
                for (const auto& plan : plans) {
                  Scenario twin;
                  twin.platform = platform;
                  twin.hz = hz;
                  twin.saved_w = saved_w;
                  twin.allocatable = allocatable;
                  twin.organizer = organizer;
                  twin.member = member;
                  twin.start = start;
                  twin.plan = plan;
                  const Outcome undisturbed = Run(twin);
                  for (const Disturb disturb : kDisturbances) {
                    for (const double at_ms : times) {
                      if (disturb == Disturb::kNone && at_ms != times.front()) {
                        continue;
                      }
                      Scenario sc = twin;
                      sc.disturb = disturb;
                      sc.at_ms = at_ms;
                      const Outcome o = Run(sc);
                      ++runs;
                      frames += o.frames;
                      frames_equal += o.frames_equal_to_main;
                      band_runs += o.whole_band;
                      assert(!member || !o.whole_band);
                      // The step onto the settled layout is never larger than
                      // main's.
                      assert(o.end_step <= o.end_step_main);
                      if (o.whole_band && full) {
                        const int excess = o.max_step - o.max_step_main;
                        Worst& w = worst[static_cast<int>(disturb)];
                        ++w.runs;
                        w.runs_over_main += excess > 0;
                        w.runs_over_twin += o.max_step > undisturbed.max_step;
                        if (excess > w.excess) {
                          w.excess = excess;
                          w.step = o.max_step;
                          w.twin = undisturbed.max_step;
                          w.main_step = o.max_step_main;
                          w.sc = sc;
                        }
                      }
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  // 4b) A window dragged while the dock plays, staying wide enough for the
  //     saved width: no frame differs from the undisturbed dock.
  for (const Disturb drag : {Disturb::kDragNarrower, Disturb::kDragWider}) {
    for (const double hz : {60.0, 240.0}) {
      Scenario sc;
      sc.hz = hz;
      sc.allocatable = 1500;
      const Outcome undisturbed = Run(sc);
      sc.disturb = drag;
      const Outcome o = Run(sc);
      assert(o.whole_band && o.widths == undisturbed.widths);
    }
  }

  // 4c) The first layout pass after the toggle comes late (20 Hz, 50 ms in):
  //     the decision does not depend on seeing the motion's first instant.
  {
    Scenario sc;
    sc.hz = 20.0;
    sc.first_ms = 50.0;
    const Outcome o = Run(sc);
    assert(o.whole_band && o.frames_differing > 0 && o.widths.back() == 400);
    sc.start = Start::kPinHiding;
    assert(!Run(sc).whole_band);
  }

  // 4d) The choice ends with the motion: a whole-band dock, then the window
  //     shrinks, the sidebar is collapsed and its flyout docked again. The
  //     second dock is main's on every frame.
  {
    Scene scene(400);
    auto& r = scene.r;
    bool docking = false;
    int differing = 0;
    scene.on_frame = [&](const Frame& f) {
      differing += f.w != f.w_main;
      assert(docking || (f.w == f.w_main && f.shell == f.shell_main));
    };
    scene.OpenFlyout();
    docking = true;
    scene.ToggleSidebar(/*collapse=*/false);
    scene.Play(60.0);
    docking = false;
    assert(differing > 0 && r.region_w == 400);
    scene.SetAllocatable(180);
    scene.LayoutFrame();
    scene.ToggleSidebar(/*collapse=*/true);
    scene.Play(60.0);
    kLeadingEdgeReveal(&r);
    scene.Play(60.0);
    assert(r.region_w == 240);
    scene.ToggleSidebar(/*collapse=*/false);
    assert(!scene.expect_whole_band);
    scene.Play(60.0);
    assert(r.region_w == 180);
  }

  // 4e) The choice is cleared by a layout pass with no docked motion. The worst
  //     case if a build never ran one between two docked motions: a whole-band
  //     dock ends (its 100% frame is laid out, the motion is cleared, nothing
  //     is laid out), the sidebar is collapsed at once and expanded again
  //     part-way. The second motion inherits the choice. No flyout shows in
  //     it, so its region stays within 1 DIP of main's (the docked part
  //     rounded to nearest instead of down while expanding, upstream's clamp
  //     not applied) and the shell with it, equal while collapsing, and equal
  //     once settled.
  {
    int worst = 0;
    for (const PlatformMotion platform : kPlatforms) {
      for (const double hz : {60.0, 240.0}) {
        for (const int saved_w : {400, 320, 241, 240, 200, 126}) {
          const int frames_per_motion = static_cast<int>(platform.long_hide_ms * hz / 1000.0);
          for (int k = 0; k < frames_per_motion; k += hz > 100.0 ? 5 : 1) {
            Scene scene(saved_w, platform);
            auto& r = scene.r;
            auto& controller = BrowserAnimationController::Get();
            // Runs the current motion through its 100% frame and clears it,
            // with no layout pass after that.
            const auto play_without_settled_layout = [&] {
              const double duration = controller.duration_ms();
              const double t0 = scene.now;
              for (int i = 0; i * 1000.0 / hz < duration; ++i) {
                scene.now = t0 + i * 1000.0 / hz;
                scene.scaled = controller.Advance(i * 1000.0 / hz);
                scene.LayoutFrame();
              }
              scene.now = t0 + duration;
              scene.scaled = controller.Advance(duration);
              scene.LayoutFrame();
              r.EndMotion();
            };
            bool second_motion = false;
            scene.on_frame = [&](const Frame& f) {
              if (!second_motion) {
                return;
              }
              const int off = std::abs(f.w - f.w_main);
              worst = std::max(worst, off);
              assert(off <= 1);
              assert(f.motion != TabStripAnimations::kCollapse || off == 0);
              if (f.shell.visible && f.shell_main.visible) {
                assert(std::abs(f.shell.rect.x() - f.shell_main.rect.x()) <= 1 &&
                       std::abs(f.shell.rect.width() - f.shell_main.rect.width()) <= 1);
              } else {
                // The shell shows from a 6 DIP region on (5 DIP are the resize
                // area): one side may show its first DIP a frame early.
                assert(f.shell.visible == f.shell_main.visible ||
                       (std::min(f.w, f.w_main) == 5 && std::max(f.w, f.w_main) == 6));
              }
            };
            scene.OpenFlyout();
            scene.ToggleSidebar(/*collapse=*/false);
            assert(scene.expect_whole_band);
            play_without_settled_layout();
            assert(scene.last.w == saved_w && scene.last.motion == TabStripAnimations::kExpand);
            second_motion = true;
            scene.ToggleSidebar(/*collapse=*/true);
            scene.Play(hz, k * 1000.0 / hz);
            scene.ToggleSidebar(/*collapse=*/false);
            play_without_settled_layout();
            // The first layout pass with no docked motion: main's again.
            scene.LayoutFrame();
            assert(scene.last.w == scene.last.w_main && scene.last.shell == scene.last.shell_main);
            assert(scene.last.w == saved_w);
          }
        }
      }
    }
    assert(worst == 1);
  }

  // 5) Reviewed cases by value.
  // R1: dock, toggle again at 216.7 ms (flyover) / at the fourth frame
  // (continuous). A per-motion formula went 319 -> 219 and 304 -> 208.
  for (const auto& [platform, frame, on_screen] :
       {std::tuple{kFlyover, 13, 319}, std::tuple{kContinuous, 4, 304}}) {
    Scenario sc;
    sc.platform = platform;
    sc.plan = {frame};
    const Outcome o = Run(sc);
    assert(o.whole_band);
    assert(o.widths[frame] == on_screen && o.widths[frame + 1] == on_screen);
    assert(o.widths.back() == 0);
  }
  // R2: an embedded organizer panel, docked strip (saved 400), collapse, expand
  // again 50 ms later; upstream hides the panel 250 ms after the collapse began.
  // The revision under review went 216 -> 150 when the panel was gone.
  for (const int allocatable : {100, 150, 180}) {
    for (const double hz : {60.0, 240.0}) {
      Scenario sc;
      sc.hz = hz;
      sc.allocatable = allocatable;
      sc.organizer = true;
      sc.start = Start::kCollapse;
      sc.plan = {static_cast<int>(hz * 0.05)};
      const Outcome o = Run(sc);
      assert(!o.whole_band && o.frames == o.frames_equal_to_main);
      assert(o.max_step == o.max_step_main);
      if (allocatable == 150 && hz == 60.0) {
        assert(o.widths[15] == 150 && o.widths[16] == 150);  // 233.3 and 250 ms
      }
    }
  }
  // R2: the same panel over an open flyout that starts to hide; dock it
  // 16.7 ms later (216 -> 174 in the revision under review, 213 -> 213 on main).
  for (const int allocatable : {100, 150, 180}) {
    Scenario sc;
    sc.allocatable = allocatable;
    sc.organizer = true;
    sc.start = Start::kPinHiding;
    const Outcome o = Run(sc);
    assert(!o.whole_band && o.frames == o.frames_equal_to_main);
    if (allocatable == 150) {
      assert(o.widths[13] == 213 && o.widths[14] == 213);  // 233.3 and 250 ms
    }
  }
  // R2: a contents side panel finishes closing 200 ms into the dock. Client
  // width 748 throughout: 180 DIP for the strip while the panel is there, 548
  // after (216 -> 303 in the revision under review, 240 -> 240 on main).
  for (const double hz : {60.0, 240.0}) {
    Scenario sc;
    sc.hz = hz;
    sc.allocatable = 548;
    sc.disturb = Disturb::kSidePanelCloses;
    sc.at_ms = 200.0;
    Scene probe(400, kFlyover, 548);
    assert(probe.world.window.visual_client_area.w == 748);
    const Outcome o = Run(sc);
    assert(!o.whole_band && o.frames == o.frames_equal_to_main);
    const size_t at = static_cast<size_t>(hz * 0.2);
    assert(o.widths[at - 1] == 240 && o.widths[at] == 240 && o.widths[at + 1] == 240);
  }
  // R2: with no flyout, expanding is main's to the DIP (no floor/round
  // difference, and no early widening where the settled minimum exceeds what
  // the window gives: allocatable 100, region 100 until the strip settles at
  // 126).
  {
    Scenario sc;
    sc.allocatable = 100;
    sc.start = Start::kExpandHidden;
    const Outcome o = Run(sc);
    assert(!o.whole_band && o.frames == o.frames_equal_to_main);
    assert(o.widths[o.widths.size() - 2] == 100 && o.widths.back() == 126);
  }
  // R2: a member browser with an embedded organizer panel, expanded with no
  // flyout: 0 DIP on every animated frame, as on main (0 / 55 / 110 / 165 /
  // 220 in the revision under review).
  {
    Scenario sc;
    sc.allocatable = 180;
    sc.organizer = true;
    sc.member = true;
    sc.start = Start::kExpandHidden;
    const Outcome o = Run(sc);
    assert(!o.whole_band && o.frames == o.frames_equal_to_main);
    for (size_t i = 0; i + 1 < o.widths.size(); ++i) {
      assert(o.widths[i] == 0);
    }
  }

  std::printf("toggle_sidebar: %ld runs, %ld frames laid out by this change and by main's text; "
              "%ld frames required equal to main, %ld runs on the whole band\n",
              runs, frames, frames_equal, band_runs);
  // Not asserted (flyover motion, 60 Hz): how far a whole-band dock moves in
  // one frame when another input changes under it, against main in the same
  // sequence. It is wider than main's region when the docked part is cut, and
  // when a second toggle collapses it, so it has further to go.
  static const char* const kNames[] = {"none", "side panel opens", "side panel closes",
                                       "organizer opens", "window narrows", "window widens",
                                       "drag narrower", "drag wider", "fullscreen",
                                       "dpi change", "leading caption", "saved width"};
  for (const auto& [kind, w] : worst) {
    std::printf("  whole-band dock, %s: %d runs; largest step over the same dock undisturbed in %d, "
                "over main's in %d; worst against main %d vs %d (undisturbed %d) "
                "[saved %d, allocatable %d, at %.0f ms, %zu more toggles]\n",
                kNames[kind], w.runs, w.runs_over_twin, w.runs_over_main, w.step, w.main_step, w.twin,
                w.sc.saved_w, w.sc.allocatable, w.sc.at_ms, w.sc.plan.size());
  }
  return 0;
}
"""
    src = td / "toggle_sidebar_probe.cc"
    exe = td / f"toggle_sidebar_probe{EXE_EXT}"
    src.write_text(probe, encoding="utf-8")
    subprocess.run(
        [CXX, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", *sanitize, "-DTEST_IS_MAC=0", "-I",
         str(ROOT / "engine/overlay"), str(src), "-o", str(exe)],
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
            exe = td_path / f"probe_{label}{EXE_EXT}"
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
        run_child_hwnd_serializer_probe(td_path, sanitize)
        run_input_subclass_probe(td_path, sanitize)
        run_zen_curve_continuity_probe(td_path, sanitize)
        run_toggle_sidebar_probe(td_path, sanitize)
    print("VTS_HOVER_PROBE_TEST_PASS (mac_cocoa + win_aura, hover_off, drag_reject, lock_arbitration, asymmetric_flyout_rgn, post_layout_radii, child_hwnd_serializer, input_subclass, zen_curve_continuity, toggle_sidebar)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
