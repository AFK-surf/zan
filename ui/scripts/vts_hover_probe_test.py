#!/usr/bin/env python3
"""Compiles the production `ZanVtsHelper` event and timer methods directly from
`engine/patches/0004-sidebar-and-frame.patch` under BOTH Cocoa (`IS_MAC=1`) and Aura
(`IS_MAC=0`) builds and verifies:
  1. Left-edge page-inset trigger works identically when window origin != (0, 0) on
     both Cocoa (window-local root_location -> ConvertPointFromWidget) and Aura
     (screen-space root_location -> ConvertPointFromScreen).
  2. Turning `IsExpandOnHoverEnabled()` OFF suppresses BOTH hover timer arming
     and timer-fired expansion (`off == 0`).
  3. Exit poll routes collapse through `try_collapse_cb_` (`UpdateExpandOnHoverState(false)`),
     so active M159 locks (`keep_current_state_lock_count_ > 0`) prevent collapse
     and keep the exit poll running until unlocked.
"""
import pathlib
import tempfile

import chromium_test_stubs as stubs
from cpp_host_harness import REPO_ROOT as ROOT, compile_and_run, upto, with_probes
from patch_sources import patch_source

VTS = "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc"
LAYOUT = "chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.cc"


def extract_helper_methods() -> str:
    patch = patch_source(VTS)
    start = patch.index("  void ResetHoverTimers(", patch.index("class ZanVtsHelper"))
    end = patch.index("  raw_ptr<VerticalTabStripRegionView>", start)
    return (
        patch[start:end]
        .replace(" override", "")
        .replace(" private:", " public:")
        .replace("const zan::ZanShellView*", "const ShellCardView*")
    )


HARNESS = r'''
#include <cassert>
#include <cstdio>
#include <optional>
#include "chrome/browser/ui/zan/zan_fullscreen_sidebar.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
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
  int window_cap = 1 << 20;
  int origin_x = 100;
  int width() const { return 1000; }
  int height() const { return 800; }
  gfx::Rect GetBoundsInScreen() const { return gfx::Rect{origin_x, 0, width(), height()}; }
  bool fullscreen = false;
  bool browser_widget() const { return true; }
  bool IsFullscreen() const { return fullscreen; }
  bool GetIsNormalType() const { return true; }
  int browser() const { return 1; }
};

namespace views {
class View {
 public:
  void InvalidateLayout() {}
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
bool CanFloatSidebarInFullscreen(int) { return true; }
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
  bool transient_popover = false;
  int shadow_room_dip_ = 0;
  gfx::Rect bounds{100, 8, 240, 784};
  bool GetVisible() const { return visible; }
  bool HasOpenSidebarTransientPopover() const { return transient_popover; }
  int shadow_room_dip() const { return shadow_room_dip_; }
  gfx::Rect GetBoundsInScreen() const { return bounds; }
};

struct Vts {
  Widget w;
  ShellCardView card;
  bool has_card = true;
  bool right_side = false;
  int collapsed_w = 0;
  int y_pos = 40;
  int h_pos = 760;
  gfx::Rect bounds_in_screen{100, 0, 240, 800};
  Widget* GetWidget() { return &w; }
  int ZanCollapsedWidthDip() const { return collapsed_w; }
  bool IsZanRailInPlaceActive() const { return false; }
  bool IsZanRightSideActive() const { return right_side; }
  int y() const { return y_pos; }
  int height() const { return h_pos; }
  gfx::Rect GetBoundsInScreen() const { return bounds_in_screen; }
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

ELIGIBILITY

struct Harness {
  struct Handle {
    bool captured = false;
    bool is_resizing() const { return captured; }
    bool GetVisible() const { return false; }
    gfx::Rect GetBoundsInScreen() const { return {0, 0, 0, 0}; }
  } handle;
  Handle* resize_area_ = &handle;
  const bool* flyout_active = nullptr;
  int space_color = 0x87a3b2;
  std::optional<int> handle_color;
  int color_updates = 0;
  void ApplyFrameColor() {
    ++color_updates;
    handle_color = flyout_active && *flyout_active ? std::nullopt : std::optional(space_color);
  }
  Browser b;
  zan::SidebarWindowMode fullscreen_mode_ = zan::SidebarWindowMode::kWindowed;
  struct Dismiss { Harness* h; void Run(bool) { h->expanded = false; } } dismiss_hover_cb_{this};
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
  bool suppress_rail_hover_until_exit_ = false;
  void StartFlyoutExitPoll() {
    flyout_exit_timer_.Start(0, 0, 0);
    poll_stopped = false;
  }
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
  //    Windowed (maximized=false): x=-2 mousemove never expands; x=7 expands immediately, x=8/9 stay on the page;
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
  h.OnEvent({{8, 300}, 0});
  h.OnEvent({{9, 300}, 0});
  assert(h.expand_calls == before_win && !h.expanded);
  h.OnEvent({{7, 300}, 0});
#else
  h.OnEvent({{98, 300}, 0});
  h.OnEvent({{108, 300}, 0});
  h.OnEvent({{109, 300}, 0});
  assert(h.expand_calls == before_win && !h.expanded);
  h.OnEvent({{107, 300}, 0});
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
  h.v.card.bounds = gfx::Rect{104, 4, 232, 792};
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

  // Maximized mode uses a 8 DIP trigger strip [0, 8) matching the exact
  // non-content inset border (zero webpage overlap), rejecting x=8/9 and kMouseExited:
  h.v.w.maximized = true;
  const int before_max = h.expand_calls;
#if TEST_IS_MAC
  h.OnEvent({{9, 300}, 0});
  h.OnEvent({{8, 300}, 0});
  h.OnEvent({{-2, 300}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_max && !h.expanded);
  h.OnEvent({{7, 300}, 0});
#else
  h.OnEvent({{109, 300}, 0});
  h.OnEvent({{108, 300}, 0});
  h.OnEvent({{98, 300}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_max && !h.expanded);
  h.OnEvent({{107, 300}, 0});
#endif
  assert(h.expand_calls == before_max + 1 && h.expanded);

  // Captured pointer can leave both the VTS and the browser for longer than
  // the exit debounce. Releasing it re-enables the normal exit timer.
  h.expanded = true;
  h.handle.captured = true;
  display::Screen::Get()->p = {900, 900};
  base::now = 1000;
  h.CheckFlyoutExit();
  base::now = 1400;
  h.CheckFlyoutExit();
  assert(h.expanded);
  h.handle.captured = false;
  h.CheckFlyoutExit();
  base::now = 1700;
  h.CheckFlyoutExit();
  assert(!h.expanded);
  // Moving cursor into top caption reservation (e.g. reserved_top=32 -> card y=[36, 796))
  // collapses flyout cleanly after 150ms in BOTH windowed & maximized:
  h.v.card.bounds = gfx::Rect{104, 36, 232, 760};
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
  // Inside actual laid-out card (y=36..795), leading 4 DIP gap (x=100, y=100),
  // or the 4 DIP floating margin right above / below the card stays expanded:
  h.v.w.maximized = false;
  for (gfx::Point p : {gfx::Point{220, 40}, gfx::Point{100, 100},
                       gfx::Point{220, 32}, gfx::Point{220, 799}}) {
    h.expanded = true;
    h.outside_since_.reset();
    display::Screen::Get()->p = p;
    base::now = 2000;
    h.CheckFlyoutExit();
    base::now = 2300;
    h.CheckFlyoutExit();
    assert(h.expanded);
  }
  h.v.card.bounds = gfx::Rect{104, 4, 232, 792};

  // Win11 0.3.6 (maximized, card top at y=4): the pointer thrown at the
  // screen top on its way to the card's first-row buttons rests in the 4 DIP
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

  // Fullscreen omits the webpage inset -> tight 4 DIP trigger [0, 4), rejecting x=4/5:
  h.v.w.maximized = false;
  h.b.fullscreen = h.v.w.fullscreen = true;
  h.s.collapsed = false;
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
  h.b.fullscreen = h.v.w.fullscreen = false;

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

  // 6b. Right-side LTR leading-edge trigger (C15) + top toolbar band exclusion:
  //     with collapsed_w == 0 and vts.y_pos == 40, left edge never reveals,
  //     top-right toolbar band [0, 40) never reveals (protects Windows close
  //     button / macOS top-right controls), and right edge at y >= 40 reveals.
  h.v.right_side = true;
  h.v.collapsed_w = 0;
  h.v.y_pos = 40;
  h.expanded = false;
  h.s.collapsed = true;
  h.s.expand_on_hover = true;
  const int before_right = h.expand_calls;
  const int rx = BUILDFLAG(IS_MAC) ? 0 : 100;
  h.OnEvent({{rx + 1, 300}, 0});
  assert(h.expand_calls == before_right && !h.expanded);
  h.OnEvent({{rx + 996, 15}, 0});
  h.OnEvent({{rx + 996, 39}, 0});
  h.OnEvent({{rx + 1002, 20}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_right && !h.expanded);
  h.OnEvent({{rx + 996, 40}, 0});
  assert(h.expand_calls == before_right + 1 && h.expanded);
  h.expanded = false;
  h.OnEvent({{rx + 1002, 40}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_right + 2 && h.expanded);
  // N7: dwell re-check (`TriggerFlyoutIfStillInEdge`) also honors the top
  // toolbar exclusion band on right-side.
  h.expanded = false;
  display::Screen::Get()->p = {100 + 996, 15};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == before_right + 2 && !h.expanded);
  display::Screen::Get()->p = {100 + 996, 40};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == before_right + 3 && h.expanded);
  h.v.right_side = false;
  h.expanded = false;

  // 7. PDR-008 collapsed 52 DIP rail hover trigger (Cocoa & Aura):
  //    - Top exclusion (macOS 44 DIP / Windows 80 DIP below toolbar y=40) never arms dwell.
  //    - Hovering tab list [0, 52) arms 120ms dwell without instant 0ms jump.
  //    - Mouse-down cancels pending dwell immediately (quick click works cleanly).
  //    - Open transient popover (`...` menu) blocks arming and firing.
  //    - ResetHoverTimers(true) suppresses bounce-back until cursor leaves the rail.
  h.expanded = false;
  h.v.collapsed_w = zan::kCollapsedIconRailWidthDip;
  h.v.y_pos = 40;
  h.v.h_pos = 760;
  h.edge_hover_timer_.Stop();
  h.suppress_rail_hover_until_exit_ = false;
  const int before_rail = h.expand_calls;
  const int top_excl = zan::CollapsedRailTopExclusionDip(BUILDFLAG(IS_MAC));
  const int ox = BUILDFLAG(IS_MAC) ? 0 : 100;
  // On top toolbar & fixed top buttons -> never arms.
  h.OnEvent({{ox + 26, 20}, 0});
  assert(!h.edge_hover_timer_.IsRunning() && !h.expanded);
  h.OnEvent({{ox + 26, 40 + top_excl - 1}, 0});
  assert(!h.edge_hover_timer_.IsRunning() && !h.expanded);
  // Enter rail tab list -> arms 120ms dwell, no instant jump.
  h.OnEvent({{ox + 26, 40 + top_excl}, 0});
  assert(h.edge_hover_timer_.IsRunning() && h.expand_calls == before_rail && !h.expanded);
  // Mouse-down immediately cancels pending dwell.
  h.OnEvent({{ox + 26, 40 + top_excl}, ui::EF_LEFT_MOUSE_BUTTON, ui::EventType::kMousePressed});
  assert(!h.edge_hover_timer_.IsRunning() && h.expand_calls == before_rail);
  // Open transient menu blocks arming & firing.
  h.v.card.transient_popover = true;
  h.OnEvent({{ox + 26, 40 + top_excl + 20}, 0});
  assert(!h.edge_hover_timer_.IsRunning());
  display::Screen::Get()->p = {100 + 26, 40 + top_excl + 20};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == before_rail && !h.expanded);
  h.v.card.transient_popover = false;
  // Collapse bounce suppression holds until cursor leaves rail.
  h.ResetHoverTimers(/*suppress_rail_hover=*/true);
  h.OnEvent({{ox + 26, 40 + top_excl + 20}, 0});
  assert(!h.edge_hover_timer_.IsRunning());
  h.OnEvent({{ox + 80, 40 + top_excl + 20}, 0});  // leave rail -> clears latch
  h.OnEvent({{ox + 26, 40 + top_excl + 20}, 0});  // re-enter -> arms dwell
  assert(h.edge_hover_timer_.IsRunning());
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == before_rail + 1 && h.expanded);
  h.expanded = false;
  h.v.collapsed_w = 0;

  // S40 / S41: Hover keep-alive trims the 40 DIP shadow room from the
  // page-facing edge on BOTH left and right sides so moving into the shadow
  // band leaves the keep-alive zone and collapses the hover card.
  for (bool right_side : {false, true}) {
    h.v.right_side = right_side;
    h.v.card.shadow_room_dip_ = zan::kRailInPlaceShadowRoomDip;
    // Left surface [100, 384) => card [100, 344), shadow band [344, 384).
    // Right surface [816, 1100) => shadow band [816, 856), card [856, 1100).
    h.v.bounds_in_screen = right_side ? gfx::Rect{812, 40, 288, 760}
                                      : gfx::Rect{100, 40, 288, 760};
    h.v.card.bounds = right_side ? gfx::Rect{816, 40, 284, 760}
                                 : gfx::Rect{100, 40, 284, 760};
    const gfx::Point on_card =
        right_side ? gfx::Point{1060, 300} : gfx::Point{140, 300};
    const gfx::Point in_shadow_band =
        right_side ? gfx::Point{836, 300} : gfx::Point{364, 300};
    h.expanded = true;
    h.outside_since_.reset();
    display::Screen::Get()->p = on_card;
    assert(h.IsCursorInKeepAliveZone());
    display::Screen::Get()->p = in_shadow_band;
    assert(!h.IsCursorInKeepAliveZone());
    base::now = 4000;
    h.CheckFlyoutExit();
    base::now = 4200;
    h.CheckFlyoutExit();
    assert(!h.expanded);
  }
  h.v.bounds_in_screen = gfx::Rect{100, 0, 240, 800};
  h.v.right_side = false;
  h.v.card.shadow_room_dip_ = 0;

  return 0;
}
'''

# The toggle replay has a second state-controller mock with the same interface.
_patch = patch_source(VTS)
_gate_start = _patch.index("bool ZanSidebarCanFloat(")
_gate = _patch[_gate_start:_patch.index("\n}", _gate_start) + 2]
HARNESS = HARNESS.replace("ELIGIBILITY", "template<class StateT>\n" +
                          _gate.replace("BrowserView*", "Browser*").replace(
                              "tabs::VerticalTabStripStateController*", "StateT*"))



def sidebar_backdrop_probe(src: str) -> str:
    statement = upto(src, '#if BUILDFLAG(IS_WIN)\n  snap.Set("windowTranslucent",', '#else')
    return r'''
  bool Translucent(bool browser_) const {
    struct Snapshot {
      bool value = false;
      void Set(const char*, bool v) { value = v; }
    } snap;
    auto IsWindowBackdropTranslucent = [](bool enabled) { return enabled; };
''' + statement + r'''#endif
    return snap.value;
  }
'''


WIN_FLYOUT_TYPES = r'''
namespace base {
template<class Sig> using RepeatingCallback = std::function<Sig>;
using RepeatingClosure = std::function<void()>;
''' + stubs.BASE_NO_DESTRUCTOR + r'''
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
constexpr int RGN_DIFF = 4;
constexpr int ERROR = 0;
constexpr int SW_HIDE = 0;
constexpr UINT SWP_NOSIZE = 0x0001;
constexpr UINT SWP_NOMOVE = 0x0002;
constexpr UINT SWP_NOZORDER = 0x0004;
constexpr UINT SWP_NOACTIVATE = 0x0010;
constexpr UINT SWP_SHOWWINDOW = 0x0040;
constexpr UINT GW_HWNDPREV = 3;
constexpr DWORD EVENT_OBJECT_SHOW = 0x8002;
constexpr DWORD EVENT_OBJECT_REORDER = 0x8004;
constexpr DWORD WINEVENT_OUTOFCONTEXT = 0x0000;
constexpr LONG OBJID_WINDOW = 0;
constexpr LONG OBJID_CLIENT = -4;
constexpr LONG CHILDID_SELF = 0;
static HWND const HWND_TOP = reinterpret_cast<HWND>(0);
static HWND const HWND_MESSAGE = reinterpret_cast<HWND>(0xDEAD);
'''


WIN_FLYOUT_HOST = r'''
constexpr int kZanEmptyNtpHostViewId = 701;
std::map<std::pair<HWND, std::wstring>, HWND> props;
void SetPropW(HWND h, const wchar_t* name, HWND value) {
  props[{h, name}] = value;
}
HWND GetPropW(HWND h, const wchar_t* name) {
  assert(h);  // Never query a null parent.
  auto it = props.find({h, name});
  return it == props.end() ? nullptr : it->second;
}
void RemovePropW(HWND h, const wchar_t* name) { props.erase({h, name}); }

struct MockRoot {
  gfx::Rect bounds{0, 0, 1000, 800};
  gfx::Rect GetLocalBounds() const { return bounds; }
};
struct views_Widget {
  HWND hwnd = nullptr;
  MockRoot root{};
  bool active = true;
  bool fullscreen = false;
  bool IsActive() const { return active; }
  bool IsFullscreen() const { return fullscreen; }
  MockRoot* GetRootView() { return &root; }
};
struct RECT { int left, top, right, bottom; };
static RECT native_client{0, 0, 1000, 800};
BOOL GetClientRect(HWND, RECT* r) { *r = native_client; return TRUE; }

namespace views {
using Widget = views_Widget;
class NativeViewHost {
 public:
  Widget* widget = nullptr;
  bool drawn = true;
  gfx::Rect bounds;
  int id = 0;
  int GetID() const { return id; }
  bool GetVisible() const { return drawn; }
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
'''


def run_child_hwnd_serializer_probe(td: pathlib.Path) -> None:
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
    rgn_part = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_win_flyout_region.h").read_text(encoding="utf-8")
    rgn_part += win_src[win_src.index("struct FlyoutRgnState"):win_src.index("std::map<uintptr_t, ForwardedChildKeyTracker>")]
    pos_part = win_src[win_src.rindex("void PositionChildHwnd(views::NativeViewHost* host,"):win_src.index("void SyncInvarNativeViewBoundsPlatform")]
    legacy = patch_source("content/browser/renderer_host/legacy_render_widget_host_win.cc")
    renderer_move = upto(legacy, "  HWND parent = GetParent();", "  if (!ref)")
    detach_part = win_src[win_src.index("void DetachInvarNativeViewPlatform("):win_src.index("void FocusInvarNativeViewPlatform(")]
    probe = stubs.STD_INCLUDES + r'''#include <cmath>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"
using UINT32 = uint32_t;
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

''' + WIN_FLYOUT_TYPES + r'''
constexpr DWORD EVENT_OBJECT_HIDE = 0x8003;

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
''' + WIN_FLYOUT_HOST + r'''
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
UINT mock_dpi = 96;
UINT GetDpiForWindow(HWND) { return mock_dpi; }
namespace display::win {
struct ScreenWin {
  float GetScaleFactorForHWND(HWND h) { return GetDpiForWindow(h) / 96.0f; }
  gfx::Rect DIPToClientRect(HWND, const gfx::Rect& rect) {
    const double scale = mock_dpi / 96.0;
    const int x = std::floor(rect.x() * scale);
    const int y = std::floor(rect.y() * scale);
    const int right = std::ceil((rect.x() + rect.width()) * scale);
    const int bottom = std::ceil((rect.y() + rect.height()) * scale);
    return gfx::Rect(x, y, right - x, bottom - y);
  }
};
ScreenWin* GetScreenWin() { static ScreenWin screen; return &screen; }
}  // namespace display::win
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
  if (!(flags & SWP_NOZORDER) && after != HWND_TOP) {
    assert(flags & SWP_NOACTIVATE);
    auto& order = g_zorder[GetParent(h)];
    ZOrderRemove(GetParent(h), h);
    auto pos = std::find(order.begin(), order.end(), after);
    assert(pos != order.end());
    order.insert(pos + 1, h);
  }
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

struct Renderer {
  HWND child;
  HWND hwnd() const { return child; }
  HWND GetParent() const { return ::GetParent(child); }
  void SetBounds(const gfx::Rect& bounds_in_pixel) {
    constexpr UINT SWP_NOREDRAW = 8;
''' + renderer_move + r'''
  }
};

namespace zan {
class WinNativeSurfaceHandle {
 public:
  static WinNativeSurfaceHandle FromRaw(void* raw) { return WinNativeSurfaceHandle(raw); }
  bool is_null() const { return raw_ == nullptr; }
  bool is_remote() const { return false; }
  int32_t remote_surface_id() const { return 0; }
  void* local_raw_handle() const { return raw_; }
  HWND local_hwnd() const { return static_cast<HWND>(raw_); }
 private:
  explicit WinNativeSurfaceHandle(void* raw) : raw_(raw) {}
  void* raw_ = nullptr;
};
inline bool IsWinRemoteNativeHandle(const void*) { return false; }
inline int32_t WinRemoteSurfaceIdFromHandle(const void*) { return 0; }
inline bool AttachWinRemoteSurfaceView(views::NativeViewHost*, int32_t, bool) { return false; }
inline void SyncWinRemoteSurfaceBounds(views::NativeViewHost*, int32_t) {}
inline void DetachWinRemoteSurfaceView(views::NativeViewHost*, int32_t) {}
inline void SetWinRemoteBlurCallback(int32_t, base::RepeatingClosure) {}
inline void SetWinRemoteTopResizePassthroughDip(int32_t, int) {}
inline void SetWinRemotePopupShortcutTarget(int32_t, base::RepeatingCallback<void*()>) {}
void NotifyMemberWindowRaisedPlatform(void* host_hwnd_ptr);
namespace {
bool IsHostFlushToVisualRightEdge(views::NativeViewHost*) {
  return base::i18n::IsRTL();
}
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
  // An 800-DIP root may end on the 1199th physical pixel rather than
  // the 1200th. Record the *actual* SetWindowPos rect under a mirrored layout.
  for (const bool rtl : {false, true}) {
    mock_dpi = 144;
    native_client = {0,0,1499,1199};
    base::i18n::g_is_rtl = rtl;
    hostA.bounds = gfx::Rect(rtl ? 764 : 4, 4, 232, 792);
    PositionChildHwnd(&hostA, childA, 12, 12, true, false);
    const auto& observed = g_wins[childA];
    assert(observed.y == 6 && native_client.bottom - (observed.y + observed.h) == 6);
    assert((rtl ? native_client.right - (observed.x + observed.w) : observed.x) == 6);
  }
  mock_dpi = 96;
  native_client = {0,0,1000,800};
  base::i18n::g_is_rtl = false;
  hostA.bounds = gfx::Rect(0,0,240,600);
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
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
  PositionChildHwnd(&hostA, childA, 12, 12, true, true);
  assert(GetPropW(parent, kFlyoutProperty) == childA);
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
  assert(!GetPropW(parent, kFlyoutProperty));
  // Even a stale registration with no cached placement must be cleared.
  SetPropW(parent, kFlyoutProperty, childA);
  // First docked sync after cap MUST clear the lingering native clip region:
  hostA.bounds = gfx::Rect(0, 0, 340, 600);
  PositionChildHwnd(&hostA, childA, 0, 0, false, false);
  assert(!g_wins[childA].has_rgn);
  assert(!GetPropW(parent, kFlyoutProperty));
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
  assert(AttachInvarNativeViewPlatform(&hostA, childA, true, 0x1111, false));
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
  // Exercise the actual M160 SetBounds before ANY queued WinEvent runs.
  Renderer renderer{rwh};
  const int prior_raises = g_wins[childA].raise_count;
  renderer.SetBounds(gfx::Rect(12, 12, 1200, 800));
  assert(g_wins[rwh].x == 12 && GetWindow(rwh, GW_HWNDPREV) == childA);
  assert(g_wins[childA].raise_count == prior_raises);

  // Open the Little Zan dropdown over a page, then let the renderer move.
  PositionChildHwnd(&hostA, childA, 0, 0, true, true, false, 41, 138);
  assert(GetPropW(parent, L"Zan.FlyoutSidebar") == childA);
  assert(g_wins[childA].has_rgn && g_wins[childA].raise_count == prior_raises + 1);
  renderer.SetBounds(gfx::Rect(0, 41, 900, 600));
  assert(GetWindow(rwh, GW_HWNDPREV) == childA);
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);

  // Same parent, newly attached NTP. No reveal on attach, and neither the
  // first rounded show nor a later re-raise puts the page above the sidebar.
  HWND page = reinterpret_cast<HWND>(0x4001);
  g_wins[page] = MockWin{true, HWND_MESSAGE, false, 0, 0, 0, 0, false, 0};
  views::NativeViewHost ntp{&w, true, gfx::Rect(8, 8, 900, 600), kZanEmptyNtpHostViewId};
  assert(AttachInvarNativeViewPlatform(&ntp, page, true, 0, false));
  assert(!g_wins[page].visible);
  PositionChildHwnd(&ntp, page, 12, 12, true);
  assert(g_wins[page].visible && g_wins[page].has_rgn);
  assert(GetWindow(page, GW_HWNDPREV) == childA);
  assert(!ChildHwndStates().at(reinterpret_cast<uintptr_t>(page)).applied.flyout);
  RaiseFlyoutAboveSiblingsPlatform(&hostA);
  assert(GetWindow(page, GW_HWNDPREV) == childA && g_wins[page].raise_count == 0);
  PositionChildHwnd(&ntp, page, 0, 0, false, true);
  assert(!g_wins[page].has_rgn && GetWindow(page, GW_HWNDPREV) == childA);
  DetachInvarNativeViewPlatform(&ntp, page);

  // An unrelated sibling can still reorder asynchronously and must recover.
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
  assert(props.empty());
  renderer.SetBounds(gfx::Rect(8, 8, 900, 600));
  assert(GetWindow(rwh, GW_HWNDPREV) == nullptr);
  SetParent(rwh, nullptr);
  renderer.SetBounds(gfx::Rect(12, 12, 900, 600));
  assert(g_wins[rwh].x == 12);
  SetParent(rwh, parent);

  // Changing widget without Detach, and re-attaching to the old widget,
  // must both revoke the previous parent's property.
  HWND other = reinterpret_cast<HWND>(0x5001);
  g_wins[other] = g_wins[parent];
  views::Widget other_widget{other};
  PositionChildHwnd(&hostA, childA, 12, 12, true);
  assert(GetPropW(parent, kFlyoutProperty) == childA);
  SetParent(childA, other);
  hostA.widget = &other_widget;
  PositionChildHwnd(&hostA, childA, 12, 12, true);
  assert(!GetPropW(parent, kFlyoutProperty));
  assert(GetPropW(other, kFlyoutProperty) == childA);
  hostA.widget = &w;
  assert(AttachInvarNativeViewPlatform(&hostA, childA, true, 0, false));
  assert(props.empty());
  // Re-expanding then detaching also tears down the hook cleanly:
  PositionChildHwnd(&hostA, childA, 12, 12, true, false);
  assert(g_hook_proc != nullptr);
  DetachInvarNativeViewPlatform(&hostA, childA);
  assert(g_hook_proc == nullptr);
  assert(g_hook_installs == g_hook_uninstalls && props.empty());

  DetachInvarNativeViewPlatform(&hostB, childB);
  assert(ChildHwndStates().empty() && HostMemberZEpochs().empty() && ChildInputConfigs().empty());

  // SetWindowSubclass failure MUST fail Attach, erase ChildInputConfigs, and restore prev parent:
  g_wins[childA].parent = reinterpret_cast<HWND>(0x9999);
  g_fail_set_window_subclass = true;
  assert(!AttachInvarNativeViewPlatform(&hostA, childA, true, 0x1111, false));
  assert(ChildInputConfigs().empty());
  assert(g_wins[childA].parent == reinterpret_cast<HWND>(0x9999));
  g_fail_set_window_subclass = false;
  return 0;
}
'''
    compile_and_run(probe, "child_hwnd_serializer_probe", tmp_dir=td)


def run_input_subclass_probe(td: pathlib.Path) -> None:
    win_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc").read_text(encoding="utf-8")
    body = win_src[win_src.index("struct ChildInputConfig"):win_src.rindex("void PositionChildHwnd(views::NativeViewHost* host,")]
    probe = stubs.STD_INCLUDES + r'''
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"

namespace base {
template<class Sig> struct RepeatingCallback : std::function<Sig> {
  using std::function<Sig>::function;
  auto Run() const { return (*this)(); }
};
struct RepeatingClosure {
  std::function<void()> fn;
  explicit operator bool() const { return static_cast<bool>(fn); }
  void Run() const { fn(); }
};
''' + stubs.BASE_NO_DESTRUCTOR + r'''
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
bool IsChild(HWND, HWND to) { return to == reinterpret_cast<HWND>(0x2003); }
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
constexpr UINT WM_NCHITTEST = 0x0084;
constexpr UINT WM_MOUSEACTIVATE = 0x0021;
constexpr UINT WM_SETFOCUS = 0x0007;
constexpr UINT WM_KILLFOCUS = 0x0008;
constexpr UINT WM_KEYDOWN = 0x0100;
constexpr UINT WM_KEYUP = 0x0101;
constexpr UINT WM_SYSKEYDOWN = 0x0104;
constexpr UINT WM_SYSKEYUP = 0x0105;
constexpr UINT WM_SYSCHAR = 0x0106;
constexpr UINT WM_LBUTTONDOWN = 0x0201;
constexpr UINT WM_RBUTTONDOWN = 0x0204;
constexpr UINT WM_MBUTTONDOWN=0x207, WM_XBUTTONDOWN=0x20b, WM_CANCELMODE=0x1f;
constexpr UINT WM_POINTERDOWN=0x246, WM_POINTERUP=0x247, WM_POINTERCAPTURECHANGED=0x24c;
using UINT32=uint32_t;
#define GET_POINTERID_WPARAM(w) ((w)&0xffff)
constexpr LRESULT MA_ACTIVATE = 1;
constexpr LRESULT MA_ACTIVATEANDEAT = 2;
constexpr LRESULT MA_NOACTIVATE = 3;
constexpr LRESULT MA_NOACTIVATEANDEAT = 4;
constexpr LRESULT HTTRANSPARENT = -1;
constexpr UINT GA_ROOT = 2;
constexpr int GWL_STYLE = -16;
constexpr long WS_THICKFRAME = 0x00040000L;
struct POINT { long x; long y; };
inline int GET_X_LPARAM(LPARAM lp) { return static_cast<int>(static_cast<short>(lp & 0xffff)); }
inline int GET_Y_LPARAM(LPARAM lp) { return static_cast<int>(static_cast<short>((lp >> 16) & 0xffff)); }
inline BOOL ScreenToClient(HWND, POINT*) { return 1; }
inline UINT GetDpiForWindow(HWND) { return 96; }
inline int MulDiv(int n, int num, int den) { return (n * num + den / 2) / den; }
inline BOOL IsZoomed(HWND) { return 0; }
inline long GetWindowLongW(HWND, int) { return WS_THICKFRAME; }
constexpr int VK_CONTROL = 0x11;
constexpr int VK_MENU = 0x12;
constexpr int VK_SHIFT = 0x10;

static HWND g_parent = reinterpret_cast<HWND>(0x100);
static LRESULT g_def_return = MA_ACTIVATE;
static int g_remove_calls = 0;
HWND GetAncestor(HWND, UINT) { return g_parent; }
HWND GetParent(HWND) { return g_parent; }
BOOL IsWindow(HWND h) { return h != nullptr; }
SHORT GetKeyState(int) { return 0; }
LRESULT SendMessageW(HWND, UINT, WPARAM, LPARAM) { return 0; }
using SUBCLASSPROC = LRESULT (*)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
BOOL RemoveWindowSubclass(HWND, SUBCLASSPROC, UINT_PTR) { ++g_remove_calls; return 1; }
LRESULT DefSubclassProc(HWND, UINT, WPARAM, LPARAM) { return g_def_return; }

namespace zan {
bool InvarNativeViewHasFocusPlatform(void*) { return false; }
''' + body + r'''
}  // namespace zan

int main() {
  using namespace zan;
  HWND overlay_hwnd = reinterpret_cast<HWND>(0x2001);
  HWND sidebar_hwnd = reinterpret_cast<HWND>(0x2002);
  ChildInputConfigs()[reinterpret_cast<uintptr_t>(overlay_hwnd)] =
      ChildInputConfig{.forward_shortcuts=false, .vsync_surface_key=0xCAFE};
  ChildInputConfigs()[reinterpret_cast<uintptr_t>(sidebar_hwnd)] =
      ChildInputConfig{.forward_shortcuts=true, .vsync_surface_key=0xBEEF};

  // WM_MOUSEACTIVATE turns MA_ACTIVATEANDEAT -> MA_ACTIVATE while strictly
  //    preserving MA_NOACTIVATEANDEAT and MA_NOACTIVATE so a non-activating
  //    parent is never activated by Invar's button-down SetFocus.
  g_def_return = MA_ACTIVATEANDEAT;
  assert(ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_MOUSEACTIVATE, 0, 0, kZanInvarShortcutSubclassId, 0) == MA_ACTIVATE);
  g_def_return = MA_NOACTIVATEANDEAT;
  assert(ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_MOUSEACTIVATE, 0, 0, kZanInvarShortcutSubclassId, 0) == MA_NOACTIVATEANDEAT);
  g_def_return = MA_NOACTIVATE;
  assert(ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_MOUSEACTIVATE, 0, 0, kZanInvarShortcutSubclassId, 0) == MA_NOACTIVATE);

  // WM_NCDESTROY cleans up ChildInputConfigs cleanly.
  ZanInvarShortcutSubclassProc(overlay_hwnd, WM_NCDESTROY, 0, 0, kZanInvarShortcutSubclassId, 0);
  ZanInvarShortcutSubclassProc(sidebar_hwnd, WM_NCDESTROY, 0, 0, kZanInvarShortcutSubclassId, 0);
  assert(ChildInputConfigs().empty() && g_remove_calls == 2);
  return 0;
}
'''
    compile_and_run(with_probes(probe, present=make_flyout_present_now_probe()),
                    "input_subclass_probe", tmp_dir=td)


def run_toggle_sidebar_probe(td: pathlib.Path, hover: str) -> None:
    """Replay the Win11 0.3.6 recording against production code extracted from
    `engine/patches/0004-sidebar-and-frame.patch`: the `RequestCollapse()` hook, the leading-edge reveal,
    the `Layout()` shell block (with the production helper methods) and the
    parent layout's flyout width block with its helpers. Upstream code those
    call into is transcribed from Chromium M159/M160 (identical in both):
    `UpdateExpandOnHoverState()`, the region-width sum + monotonic clamp, and
    the animation controller's values (`gfx::Tween` Bezier constants, start-at-
    old-value scaling, auto-return-to-default), stepped at real frame times.
      1) Clicking the Zan toggle to collapse arms upstream's collapse-button
         latch. The pointer resting there must not bounce the sidebar back open
         when the collapse ends; moving to the leading edge must reveal the
         flyout, and the flyout must then survive the pointer crossing the
         hidden button's bounds.
      2) Docking an open flyout (pin): on every frame of the parent layout's
         real width sequence (it holds the flyout width, then moves to the
         docked width) the shell fills the region from x = 0, for docked widths
         wider and narrower than the flyout, and from a flyout that is still
         revealing or already sliding away. Collapsing, expanding from 0 DIP
         and a collapse reversed mid-way still slide."""
    apply_src = patch_source(VTS, LAYOUT)

    # the sidebar patch carries RequestCollapse from its signature (8 lines of context for this file)
    request_collapse_head = upto(apply_src, "void VerticalTabStripRegionView::RequestCollapse(bool collapse) {",
                                 "  const auto motion =").rstrip("\n")
    animate_rail_in_place_block = upto(
        apply_src,
        "  if (zan::IsShellEnabled() && IsZanRailInPlaceActive()) {\n"
        "    // Hover only runs while collapsed;",
        "\n  if (expand) {",
    )
    transient_open_block = upto(
        apply_src,
        "void VerticalTabStripRegionView::SyncZanRailTransientLock() {",
        "\nvoid VerticalTabStripRegionView::RequestCollapse(bool collapse) {",
    )
    reveal_tail = "self->AnimateExpandOnHover(/*expand=*/true);\n            }"
    reveal_end = apply_src.index(reveal_tail) + len(reveal_tail)
    edge_reveal = apply_src[apply_src.rindex("[](VerticalTabStripRegionView* self) {", 0, reveal_end):reveal_end]
    dismiss_start = apply_src.index("[](VerticalTabStripRegionView* self, bool windowed) {", reveal_end)
    dismiss_end = apply_src.index("        }, base::Unretained(this)));", dismiss_start) + len("        }")
    dismiss_hover = apply_src[dismiss_start:dismiss_end]

    layout_block = upto(apply_src, "void VerticalTabStripRegionView::LayoutZanSidebar(int allocated_width) {\n",
                        "\n}\n\ngfx::Size VerticalTabStripRegionView::GetMinimumSize() const {", False)
    is_right_active_block = upto(
        apply_src,
        "bool VerticalTabStripRegionView::IsZanRightSideActive() const {",
        "\nvoid VerticalTabStripRegionView::SetZanRightSideActive(",
    )
    sidebar_push_block = upto(
        apply_src,
        "int VerticalTabStripRegionView::ZanSidebarPushForLayout(",
        "\nvoid VerticalTabStripRegionView::SetZanClaimedGapDip(",
    )
    legacy_handle_x_stmt = upto(
        apply_src,
        "    const int handle_x =\n",
        "\n    resize_area_->SetBoundsRect(gfx::Rect(handle_x,",
    )
    floating_drag_target_stmt = upto(
        apply_src,
        "      const int target = zan::ComputeSidebarResizeTargetWidthDip(",
        "\n      int requested =",
    )
    docked_drag_target_stmt = upto(
        apply_src,
        "  const int proposed_width = zan::ComputeSidebarResizeTargetWidthDip(",
        "\n  if (done_resizing)",
    )

    layout_block = layout_block.replace("    if (floating_geometry || (state_controller_->IsCollapsed() && collapsed_w == 0)) {\n      shadow_frame_->SetBoundsRect(zan_shell->bounds());\n      zan_shell->UpdateFlyoutShadowClip(shadow_frame());\n    }", "")
    s1 = apply_src.index("struct ZanFlyoutCurveState")
    curve_state = apply_src[s1:apply_src.index("DEFINE_UI_CLASS_PROPERTY_TYPE", s1)]
    s2 = apply_src.index("double InvertZanShortExpandTween")
    curve_helpers = apply_src[s2:apply_src.index("\n\n// The opacity of the vertical tab strip background", s2)]
    width_block = upto(apply_src, "      ZanFlyoutCurveState* zan_curve_state = nullptr;", "\n\n      int vertical_tab_strip_width =\n")
    prelude = HARNESS[:HARNESS.index("int main() {")].replace("METHODS", extract_helper_methods()).replace(
        "ZanVtsHelper::", "Harness::")
    dock_target = upto(apply_src, "        const int target_width = zan::IsShellEnabled()",
                       "\n        if (last_vertical_tab_strip_width_ > target_width) {")
    focus_keeps_expanded_block = upto(
        apply_src,
        "  const views::View* focused_view =",
        "\n  const bool should_expand =",
    )
    animate_focus_release_block = upto(
        apply_src,
        "  if (zan::IsShellEnabled()) {\n    if (auto* shell = static_cast<zan::ZanShellView*>(",
        "\n  if (auto it = ZanVtsHelpers().find(this);",
    )
    probe = prelude + stubs.STD_INCLUDES + r"""#include <array>
#include <cmath>
#include <cstddef>
#include "chrome/browser/ui/zan/zan_sidebar_push_policy.h"

struct ProbeLogSink {
  template <class T>
  ProbeLogSink& operator<<(const T&) { return *this; }
};
#define VLOG(level) ProbeLogSink()

namespace base {
inline int ClampRound(double v) { return static_cast<int>(std::lround(v)); }
}  // namespace base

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
  enum Type { ACCEL_80_DECEL_20, EASE_IN_OUT_EMPHASIZED };
  static double CalculateValue(Type type, double x) {
    if (type == ACCEL_80_DECEL_20) {
      return SolveCubicBezier(0.8, 0.0, 0.8, 1.0, x);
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
  bool animator_running = false;
  double width = 0.0;        // kTabStripWidth
  double hover_width = 0.0;  // kTabStripHoverWidth
  double width0 = 0.0;
  double hover0 = 0.0;

  static BrowserAnimationController* From(int) { return &Get(); }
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
    animator_running = true;
    width0 = width;
    hover0 = hover_width;
  }
  // Exact Chromium M159 GroupData::OnClear() + GroupData::Reset() semantics:
  // Clear() stops animator_ and clears motion + values; Reset() only calls
  // OnCancel() (stopping animator_) when current_motion_ != target_motion,
  // then OnAnimationEnded() clears motion without stopping animator_.
  bool Clear(int) {
    const bool had = motion != 0;
    animator_running = false;
    motion = 0;
    width = 0.0;
    hover_width = 0.0;
    width0 = 0.0;
    hover0 = 0.0;
    return had;
  }
  std::function<void()> on_reset;
  void Reset(int, int target_motion) {
    if (on_reset) on_reset();
    if (motion != target_motion) {
      animator_running = false;
      motion = target_motion;
      width0 = width;
      hover0 = hover_width;
    }
    Advance(duration_ms());
    motion = 0;
  }
  // Exact Chromium M159 AnimationProgressed() -> UpdateCurrentValues():
  // CHECK(current_motion_) crashes if animator_ is still ticking with motion == 0.
  void Tick(double elapsed_ms) {
    if (!animator_running) return;
    assert(motion != 0 && "CHECK(current_motion_): animator still ticking after same-motion Reset");
    Advance(elapsed_ms);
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
    animator_running = false;
  }
};

namespace zan {
struct ZanShellView {
  bool visible = false;
  bool flyout_active = false;
  bool docking_flyout = false;
  bool collapsed_rail_active_ = false;
  bool saw_translucent_while_docking = false;
  gfx::Rect rect{0, 0, 0, 0};
  bool dom_fullscreen = false;
  int GetFlyoutWindowInset() const { return dom_fullscreen ? 0 : 4; }
  int reserved_top_caption_height() const { return 0; }
  bool flyout_layout_active() const { return flyout_active; }
  bool docking_flyout_active() const { return docking_flyout; }
  bool collapsed_rail_active() const { return collapsed_rail_active_; }
  bool rail_in_place = false;
  bool right_side = false;
  zan::RailInPlaceMotionState rail_motion_state =
      zan::RailInPlaceMotionState::kIdle;
  bool IsRailInPlaceActive() const { return rail_in_place; }
  bool IsRightSideActive() const { return rail_in_place && right_side; }
  zan::RailInPlaceMotionState rail_in_place_motion_state() const {
    return rail_motion_state;
  }
  void OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent ev) {
    rail_motion_state =
        zan::StepRailInPlaceMotionState(rail_motion_state, ev);
  }
  bool sized_in_pass = false;
  int flag_after_size_count = 0;
  void NoteFlagChange() {
    if (sized_in_pass) ++flag_after_size_count;
  }
  void SetCollapsedRailActive(bool a) {
    if (collapsed_rail_active_ != a) NoteFlagChange();
    collapsed_rail_active_ = a;
  }
  bool GetVisible() const { return visible; }
  void RecordSnapshotCheck() {
    // Mirrors shell_frame.pion: surface_translucent = window_translucent && !flyout_active && !docking_flyout.
    // Must never observe translucent (!flyout_active && !docking_flyout) while an animation is still docking.
    const auto& ctrl = BrowserAnimationController::Get();
    if (ctrl.motion != 0 && ctrl.hover_width > 0.0 && !flyout_active && !docking_flyout) {
      saw_translucent_while_docking = true;
    }
  }
  void SetFlyoutLayoutActive(bool a, void*) {
    if (flyout_active != a) {
      NoteFlagChange();
      flyout_active = a;
      RecordSnapshotCheck();
    }
  }
  void SetDockingFlyoutActive(bool a, void* = nullptr) {
    if (docking_flyout != a) {
      NoteFlagChange();
      docking_flyout = a;
      RecordSnapshotCheck();
    }
  }
  bool SurfaceTranslucent(bool window_translucent) const {
    return window_translucent && !flyout_active && !docking_flyout;
  }
  int trailing_seam_inset = 0;
  void SetTrailingSeamInsetDip(int v) {
    trailing_seam_inset = v;
    sized_in_pass = false;
  }
  // (no panel pushes the page in these probes: sidebar_push_test replays that)
  int push_docked = 0;
  int requested_push_dip = 0;
  bool push_active = false;
  void SetSidebarPushLaidOut(int v) { push_docked = v; }
  bool sidebar_push_active() const { return push_active; }
  int sidebar_push_shown_dip() const { return requested_push_dip; }
  void SetFlyoutCornerRadii(int, int) {}
  int laid_out_expanded_surface_w = 0;
  int resting_gap_dip_ = 0;
  int shadow_room_dip_ = 0;
  int set_resting_gap_calls = 0;
  void SetLaidOutExpandedSurfaceWidthDip(int w) {
    laid_out_expanded_surface_w = w;
  }
  int laid_out_expanded_surface_width_dip() const {
    return laid_out_expanded_surface_w;
  }
  void SetRestingGapDip(int g) {
    ++set_resting_gap_calls;
    if (resting_gap_dip_ != g) {
      resting_gap_dip_ = g;
      laid_out_expanded_surface_w = 0;
    }
  }
  int resting_gap_dip() const { return resting_gap_dip_; }
  void SetShadowRoomDip(int s) { shadow_room_dip_ = s > 0 ? s : 0; }
  int shadow_room_dip() const { return shadow_room_dip_; }
  void SetVisible(bool v) {
    if (v && !visible) sized_in_pass = true;
    visible = v;
  }
  void SetBoundsRect(gfx::Rect r) {
    if (r.width() != rect.width() || r.x() != rect.x() ||
        r.height() != rect.height()) {
      sized_in_pass = true;
    }
    rect = r;
  }
  bool keep_flyout_open_for_focus = true;
  bool transient_popover_open = false;
  int cancel_focus_release_calls = 0;
  int release_focus_calls = 0;
  int dismiss_transient_calls = 0;
  bool ShouldKeepFlyoutOpenForFocus(const views::View*) const {
    return keep_flyout_open_for_focus;
  }
  bool HasOpenSidebarTransientPopover() const {
    return transient_popover_open;
  }
  void DismissSidebarTransientPopovers() {
    ++dismiss_transient_calls;
    transient_popover_open = false;
  }
  void ScheduleDismissSidebarTransientPopovers() {
    if (transient_popover_open) {
      ++dismiss_transient_calls;
      transient_popover_open = false;
    }
  }
  void CancelFlyoutPassiveFocusRelease() { ++cancel_focus_release_calls; }
  void ReleaseFlyoutPassiveFocus() { ++release_focus_calls; }
};
constexpr int kZanSidebarResizeStripGripViewId = 9991;
struct SidebarResizeGrip {
  bool trailing_side = false;
  void SetTrailingSide(bool t) { trailing_side = t; }
};
}  // namespace zan
namespace views {
template <typename T>
T* AsViewClass(void* p) {
  return static_cast<T*>(p);
}
}  // namespace views

""" + curve_state + r"""
constexpr int kZanFlyoutCurveStateKey = 7;

namespace {
""" + curve_helpers + r"""
}  // namespace

struct HiddenView {
  gfx::Rect rect;
  bool visible = false;
  zan::SidebarResizeGrip grip;
  void SetBoundsRect(gfx::Rect r) { rect = r; }
  void SetVisible(bool v) { visible = v; }
  void* GetViewByID(int id) {
    return id == zan::kZanSidebarResizeStripGripViewId ? &grip : nullptr;
  }
};

struct StateController {
  bool collapsed = false;
  bool hover_pref = true;
  bool ShouldDisplayVerticalTabs() const { return true; }
  bool IsCollapsed() const { return collapsed; }
  bool IsExpandOnHoverEnabled() const { return hover_pref; }
};

struct FocusManager {
  const views::View* focused = nullptr;
  const views::View* GetFocusedView() const { return focused; }
};

class VerticalTabStripRegionView;
std::map<VerticalTabStripRegionView*, std::unique_ptr<Harness>>&
ZanVtsHelpers() {
  static std::map<VerticalTabStripRegionView*, std::unique_ptr<Harness>> map;
  return map;
}

class VerticalTabStripRegionView : public views::View {
 public:
  void RequestCollapse(bool collapse);  // production head + StartDockedMotion()
  void SyncZanRailTransientLock();      // production transient sync hook
  void OnZanRailTransientOpenChanged(bool open);  // production transient hook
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
    if (keep_expanded_lock_count_ > 0) {
      if (!is_expanded_on_hover_) {
        AnimateExpandOnHover(/*expand=*/true);
      }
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
""" + focus_keeps_expanded_block + r"""
    const bool should_expand =
        !suppress_expand_on_hover_ &&
        state_controller_->IsExpandOnHoverEnabled() &&
        (hovered.value_or(IsMouseHovered()) || focus_keeps_expanded ||
         transient_keeps_expanded);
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
  void OnCollapseStateChanged() {
    resize_area_width_ = state.collapsed || BrowserAnimationController::Get().motion == TabStripAnimations::kCollapse ? 2 : 5;
    UpdateExpandOnHoverState();
  }
  void OnMouseMoved() { UpdateExpandOnHoverState(true); }
  void AnimateExpandOnHover(bool expand) {
    is_expanded_on_hover_ = expand;
""" + animate_focus_release_block + animate_rail_in_place_block + r"""
    ++(expand ? reveals : hides);
    BrowserAnimationController::Get().Start(
        expand ? TabStripAnimations::kExpandOnHover
               : TabStripAnimations::kCollapseOnHover);
  }
  // Tail of RequestCollapse(): start the docked motion. kExpand reports
  // "expanded" to the state controller when it starts.
  void StartDockedMotion(bool collapse) {
    BrowserAnimationController::Get().Start(
        collapse ? TabStripAnimations::kCollapse : TabStripAnimations::kExpand);
    if (!collapse) state.collapsed = false;
    OnCollapseStateChanged();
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
  // CalculatePreferredSize() as patched for the Zan shell (0 or 52 DIP collapsed),
  // then CalculateHorizontalLayout()'s cap by the window's remaining width.
  int DockedWidth() const {
    const auto& controller = BrowserAnimationController::Get();
    const double w = collapsed_w + std::max(0, docked_w - collapsed_w) * controller.width;
    const int preferred = static_cast<int>(
        controller.motion == TabStripAnimations::kExpand ? std::floor(w) : std::ceil(w));
    return std::min(preferred, browser.window_cap);
  }
  int ZanCollapsedWidthDip() const { return collapsed_w; }
  bool IsZanRailInPlaceActive() const { return shell.IsRailInPlaceActive(); }
  bool IsZanRightSideActive() const;
  int ZanSidebarPushForLayout(int client_width, int strip_width, bool docked) const;
  int LegacyHandleXDip(int handle_w) const {
""" + legacy_handle_x_stmt + r"""
    return handle_x;
  }
  int FloatingResizeTargetDip(int origin_val, int resize_amount) const {
    const std::optional<int> origin = origin_val;
""" + floating_drag_target_stmt + r"""
    return target;
  }
  int DockedResizeTargetDip(int start_val, int resize_amount) const {
    const std::optional<int> starting_width_on_resize_ = start_val;
""" + docked_drag_target_stmt + r"""
    return proposed_width;
  }
  views::View* parent() { return nullptr; }

  void* shadow_frame() { return nullptr; }
  bool tab_strip_view() const { return true; }
  bool empty_tab = false;
  bool empty_tab_expand_lock_ = false;
  bool ShouldHoldZanEmptyTabLock(bool collapsed) const {
    return collapsed && empty_tab;
  }
  void SyncZanEmptyTabLock() {
    if (ShouldHoldZanEmptyTabLock(state_controller_->IsCollapsed()) &&
        !is_expanded_on_hover_) {
      AnimateExpandOnHover(/*expand=*/true);
    }
  }
  struct CollapsedCallback {
    StateController* state = nullptr;
    void Run(bool collapsed) const { state->collapsed = collapsed; }
  } update_state_controller_collapsed_callback_{&state};
  std::optional<int> expand_on_hover_start_time_;
  // --- Model plumbing ------------------------------------------------------
  bool IsCollapseButtonHovered() const { return pointer_on_hidden_collapse_button; }
  bool IsMouseHovered() const { return pointer_in_region; }
  void ResetExpandOnHoverTimers() {}
  bool IsAnimatingSize() const { return BrowserAnimationController::Get().motion != 0; }
  Browser* browser_view() { return &browser; }
  const Browser* browser_view() const { return &browser; }
  Widget* GetWidget() { return &widget; }
  FocusManager* GetFocusManager() { return &focus_manager; }
  bool Contains(const views::View* view) const { return view != nullptr; }
  const zan::ZanShellView* GetViewByID(int id) const {
    return id == zan::kZanShellViewId ? &shell : nullptr;
  }
  zan::ZanShellView* GetViewByID(int id) {
    return id == zan::kZanShellViewId ? &shell : nullptr;
  }
  gfx::Rect bounds() const { return gfx::Rect{0, 0, region_w, 800}; }
  gfx::Size GetMinimumSize() const { return gfx::Size{collapsed_w, 0}; }
  int uncollapsed_width() const { return docked_w; }
  ZanFlyoutCurveState* GetProperty(int) { return curve.get(); }
  ZanFlyoutCurveState* SetProperty(int, std::unique_ptr<ZanFlyoutCurveState> v) {
    curve = std::move(v);
    return curve.get();
  }

  enum class ExpandOnHoverLockType { kKeepExpanded };
  struct ExpandOnHoverLock {
    VerticalTabStripRegionView* owner = nullptr;
    explicit ExpandOnHoverLock(VerticalTabStripRegionView* o) : owner(o) {
      ++owner->keep_expanded_lock_count_;
      owner->UpdateExpandOnHoverState();
    }
    ~ExpandOnHoverLock() {
      if (owner) {
        --owner->keep_expanded_lock_count_;
        owner->UpdateExpandOnHoverState();
      }
    }
  };
  std::unique_ptr<ExpandOnHoverLock> GetExpandOnHoverLock(
      ExpandOnHoverLockType) {
    return std::make_unique<ExpandOnHoverLock>(this);
  }

  struct { bool collapsed = false; } target_collapse_state_;
  bool suppress_expand_on_hover_ = false;
  bool is_expanded_on_hover_ = false;
  int force_collapse_lock_count_ = 0;
  int keep_current_state_lock_count_ = 0;
  int keep_expanded_lock_count_ = 0;
  std::unique_ptr<ExpandOnHoverLock> rail_transient_expand_lock_;
  bool zan_rail_transient_open_ = false;
  int resize_area_width_ = 5;
  int zan_claimed_gap_dip_ = 0;
  int zan_resting_gap_dip_ = 0;  // (as in split view, unless a scene claims it)
  double zan_dock_progress_ = 1.0;
  std::optional<int> zan_slide_from_x_;
  int zan_sidebar_push_dip_ = 0;
  StateController state;
  StateController* state_controller_ = &state;
  bool ShouldShowResizeArea() const { return true; }
  HiddenView hidden;
  HiddenView* top_button_container_ = &hidden;
  HiddenView* content_area_view_ = &hidden;
  HiddenView* resize_area_ = &hidden;
  Browser browser;
  Widget widget;
  FocusManager focus_manager;
  zan::ZanShellView shell;
  std::unique_ptr<ZanFlyoutCurveState> curve;

  bool pointer_on_hidden_collapse_button = false;
  bool pointer_in_region = false;
  int native_expand_timer_starts = 0;
  int reveals = 0;
  int hides = 0;
  int region_w = 0;
  int docked_w = 240;
  int collapsed_w = 0;
  int& window_cap = browser.window_cap;
};

""" + is_right_active_block + r"""
""" + sidebar_push_block + r"""
""" + transient_open_block + r"""
""" + request_collapse_head + r"""
  StartDockedMotion(collapse);
}

void VerticalTabStripRegionView::Layout() {
  const int kResizeAreaWidth = 5;
  const int allocated_width = std::min(window_cap, docked_w);
""" + layout_block + r"""
}

// BrowserViewTabbedLayoutImpl::CalculateProposedLayout(), vertical tab strip
// width: production flyout width block, then upstream's sum and monotonic
// clamp (browser_view_tabbed_layout_impl.cc, M159 == M160).
struct ParentLayout {
  struct Data { bool window_state = false; } data;
  const Data* layout_data_ = &data;
  bool is_fullscreen(bool state) const { return state; }
  struct Views {
    VerticalTabStripRegionView* vertical_tab_strip_region_view = nullptr;
    Browser* browser_view = nullptr;
  } v;
  const Views& views() const { return v; }
  mutable int last_vertical_tab_strip_width_ = 0;

  int Width() const {
    const auto& controller = BrowserAnimationController::Get();
    const struct {
      int current_motion;
      double expand_on_hover_width;
      double tab_strip_width;
    } vertical_tab_strip_animation{controller.motion, controller.hover_width, controller.width};
    const struct {
      int vertical_tab_strip_width;
      int zan_expanded_width;
    } horizontal_layout{v.vertical_tab_strip_region_view->DockedWidth(),
        std::min(v.vertical_tab_strip_region_view->window_cap, v.vertical_tab_strip_region_view->docked_w)};
    constexpr bool zan_rail_in_place = false;
""" + width_block + r"""

    int vertical_tab_strip_width =
        horizontal_layout.vertical_tab_strip_width +
        vertical_tab_strip_hover_width;

    // The overall width during an expand must change monotonically.
    if (vertical_tab_strip_animation.current_motion ==
        TabStripAnimations::kExpand) {
""" + dock_target + r"""
      if (last_vertical_tab_strip_width_ > target_width) {
        vertical_tab_strip_width =
            std::clamp(vertical_tab_strip_width, target_width,
                       last_vertical_tab_strip_width_);
      } else {
        vertical_tab_strip_width =
            std::clamp(vertical_tab_strip_width,
                       last_vertical_tab_strip_width_, target_width);
      }
    }
    if (zan::IsShellEnabled() || vertical_tab_strip_animation.current_motion != TabStripAnimations::kExpand) {
      last_vertical_tab_strip_width_ = vertical_tab_strip_width;
    }
    v.vertical_tab_strip_region_view->zan_dock_progress_ = zan_dock_progress;
    return vertical_tab_strip_width;
  }
};

namespace {

const auto kLeadingEdgeReveal = """ + edge_reveal + r""";
const auto kDismissHover = """ + dismiss_hover + r""";

struct Scene {
  explicit Scene(int docked_w, PlatformMotion platform = kFlyover) {
    BrowserAnimationController::Get() = BrowserAnimationController{};
    BrowserAnimationController::Get().platform = platform;
    r.docked_w = docked_w;
    parent.v.vertical_tab_strip_region_view = &r;
    parent.v.browser_view = &r.browser;
    ZanVtsHelpers()[&r] = std::make_unique<Harness>();
    ZanVtsHelpers()[&r]->flyout_active = &r.shell.flyout_active;
  }
  ~Scene() { ZanVtsHelpers().erase(&r); }

  // One BrowserView layout pass: parent width, then the region's own layout.
  int LayoutFrame() {
    r.region_w = parent.Width();
    // The gap goes to the region at rest only, as ZanClaimedGapForLayout().
    r.zan_claimed_gap_dip_ =
        r.IsAnimatingSize() || r.state.collapsed ? 0 : r.zan_resting_gap_dip_;
    r.region_w += r.zan_claimed_gap_dip_;
    r.Layout();
    return r.region_w;
  }
  // Toggle Sidebar as the user reaches it (Zan toggle, shortcut, palette).
  void ToggleSidebar(bool collapse) { r.RequestCollapse(collapse); }
  // Runs the current motion at `hz`: the frame at t = 0, every vsync after
  // it and (unless stopped early) the ended frame. Returns (scaled progress,
  // region width) per frame; `each_frame` runs right after each layout.
  std::vector<std::pair<double, int>> Play(
      double hz,
      double stop_at_ms = -1.0,
      const std::function<void()>& each_frame = [] {}) {
    auto& controller = BrowserAnimationController::Get();
    std::vector<std::pair<double, int>> frames;
    const double duration = controller.duration_ms();
    for (int k = 0;; ++k) {
      const double t = k * 1000.0 / hz;
      if (t >= duration || (stop_at_ms >= 0.0 && t > stop_at_ms)) {
        break;
      }
      const double s = controller.Advance(t);
      frames.emplace_back(s, LayoutFrame());
      each_frame();
    }
    if (stop_at_ms < 0.0) {
      r.EndMotion();
      frames.emplace_back(1.0, LayoutFrame());
      each_frame();
    }
    return frames;
  }
  void OpenFlyout() {
    r.state.collapsed = true;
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
  ParentLayout parent;
};

}  // namespace

int main() {
  // 0) Claimed docked seam (8 DIP transferred from MCV to VTS):
  //    region=[0,248), handle=4 DIP, shell=[0,244), resize_area=[244,248),
  //    disjoint & adjacent, resize_area_.right() == card_left (248),
  //    trailingSeamInset == 9; steady-state repeat layout does zero extra work.
  {
    Scene scene(400);
    auto& r = scene.r;
    r.docked_w = 240;
    r.zan_claimed_gap_dip_ = zan::kPageFrameInsetDip;
    r.region_w = r.docked_w + r.zan_claimed_gap_dip_;
    r.Layout();
    const int handle_w = zan::ComputeDockedSidebarHandleWidthDip(
        r.resize_area_width_, r.zan_claimed_gap_dip_);
    const gfx::Rect resize_rect{r.region_w - handle_w, 0, handle_w, 800};
    assert(r.shell.visible && !r.shell.flyout_active);
    assert(r.shell.rect.x() == 0 && r.shell.rect.width() == 244);
    assert(resize_rect.x() == 244 && resize_rect.width() == 4);
    assert(r.shell.rect.x() + r.shell.rect.width() == resize_rect.x());
    assert(resize_rect.x() + resize_rect.width() == r.docked_w + zan::kPageFrameInsetDip);
    assert(r.shell.trailing_seam_inset == 9);
    // Unclaimed restores exact 5 DIP handle ([0,235) shell, [235,240) resize_area_).
    r.zan_claimed_gap_dip_ = 0;
    r.region_w = r.docked_w;
    r.Layout();
    assert(r.shell.rect.width() == 235 && r.shell.trailing_seam_inset == 0);
  }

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
    assert(r.region_w == r.docked_w + zan::kFlyoutWindowInsetDip + 6 && r.shell.flyout_active);
    // The flyout is open; the pointer crosses the strip of the hidden button
    // that the card does not cover (mouse-move on the region). A latch still
    // armed would collapse the flyout right here.
    r.pointer_on_hidden_collapse_button = true;
    r.pointer_in_region = true;
    r.OnMouseMoved();
    assert(r.is_expanded_on_hover_ && r.hides == 0);

    r.is_expanded_on_hover_ = false;
    r.shell.dom_fullscreen = true;
    kLeadingEdgeReveal(&r);
    assert(r.reveals == 1 && !r.is_expanded_on_hover_);
    r.shell.dom_fullscreen = false;

    // Real upstream locks still veto the reveal.
    r.is_expanded_on_hover_ = false;
    r.force_collapse_lock_count_ = 1;
    kLeadingEdgeReveal(&r);
    assert(r.reveals == 1 && !r.is_expanded_on_hover_);
  }

  // 2) Docking an open flyout, at 60 Hz and 240 Hz, flyover (Windows/Linux:
  //    300 ms ACCEL_80_DECEL_20) and continuous (macOS: 400 ms emphasized).
  for (const PlatformMotion platform : {kFlyover, kContinuous}) {
    for (const double hz : {60.0, 240.0}) {
      for (const int docked_w : {400, 320, 241, 240, 200, 159, 126}) {
        Scene scene(docked_w, platform);
        auto& r = scene.r;
        scene.OpenFlyout();
        assert(r.region_w == r.docked_w + zan::kFlyoutWindowInsetDip + 6 && r.shell.flyout_active);
        assert(r.shell.rect.x() == zan::kFlyoutWindowInsetDip && r.shell.rect.y() == 4 &&
               r.shell.rect.width() == docked_w + 1 && r.shell.rect.height() == 792);
        const auto handle = r.resize_area_->rect;
        assert(handle.x() == r.shell.rect.x() + r.shell.rect.width() && handle.width() == 5);
        assert(handle.y() == r.shell.rect.y() && handle.height() == r.shell.rect.height());

        // Pin (recording 00:29.99, docked width 400 DIP).
        // Row width uses actual flyout_layout_active (8 DIP right pad when floating,
        // 2 DIP when pinned) so a premature/delayed flyout_active flip is caught as
        // a 385 -> 379 -> 385 DIP row jump.
        const auto actual_row_w = [&] {
          return r.shell.rect.width() - 8 - (r.shell.flyout_active ? 8 : 2);
        };
        const int row_before_pin = actual_row_w();
        assert(row_before_pin == docked_w - 5 - 8 - 2);
        scene.ToggleSidebar(/*collapse=*/false);
        const int outer = r.region_w;
        int prev_w = outer;
        int largest_step = 0;
        bool saw_docking_flyout = false;
        const auto frames = scene.Play(hz, -1.0, [&] {
          const auto& ctrl = BrowserAnimationController::Get();
          if (ctrl.motion != 0 && ctrl.hover_width > 0.0) {
            saw_docking_flyout = true;
            // Layout stays pinned (flyout_active=false -> constant 385 DIP row
            // width), while orthogonal docking_flyout keeps backdrop opaque.
            assert(!r.shell.flyout_active);
            assert(r.shell.docking_flyout);
            assert(!r.shell.SurfaceTranslucent(/*window_translucent=*/true));
          }
          assert(actual_row_w() == row_before_pin);
          assert(r.region_w >= r.DockedWidth());  // never uncovers the page edge
          assert(r.region_w <= prev_w);
          largest_step = std::max(largest_step, prev_w - r.region_w);
          prev_w = r.region_w;
        });
        assert(saw_docking_flyout);
        assert(!r.shell.saw_translucent_while_docking);
        assert(!r.shell.flyout_active && !r.shell.docking_flyout);
        assert(r.shell.SurfaceTranslucent(/*window_translucent=*/true));
        assert(actual_row_w() == row_before_pin);
        assert(frames.size() >= 3 && frames.front().second == outer &&
               frames.back().second == docked_w);
        if (docked_w == 400) std::printf("pin width 400 hz %.0f platform %d: %d -> %d, max step %d DIP\n", hz, platform.long_show_ms, outer, docked_w, largest_step);
        assert(largest_step <= 4);
        assert(scene.LayoutFrame() == docked_w);  // settled
        scene.ExpectFilled();

        // Collapsing the docked sidebar still slides it off the leading edge,
        // with the region equal to the docked width that remains.
        // (Upstream rounds the docked width up while collapsing and down while
        // expanding, and its clamp holds a reversed first frame: <= 1 DIP.)
        const auto expect_slide = [&] {
          assert(r.region_w - r.DockedWidth() >= 0 &&
                 r.region_w - r.DockedWidth() <= 1);
          const int handle = 5;  // (as docked, whichever way it slides)
          assert(r.shell.visible == (r.region_w > handle));
          if (r.shell.visible) {
            const int parent_width = std::max(docked_w, r.region_w) - handle;
            assert(r.shell.rect.width() == parent_width);
            assert(r.shell.rect.x() == r.region_w - handle - parent_width);
          }
        };
        scene.ToggleSidebar(/*collapse=*/true);
        scene.Play(hz, 100.0, expect_slide);
        // Reversed mid-way (no flyout involved): continuous, region == docked.
        const int at_reversal = r.region_w;
        scene.ToggleSidebar(/*collapse=*/false);
        const auto reversed = scene.Play(hz, -1.0, expect_slide);
        assert(std::abs(reversed.front().second - at_reversal) <= 1);
        assert(reversed.back().second == docked_w);

        // Collapse fully, then expand from 0 DIP: still the slide-in.
        scene.ToggleSidebar(/*collapse=*/true);
        scene.Play(hz);
        assert(r.region_w == 0 && !r.shell.visible);
        scene.ToggleSidebar(/*collapse=*/false);
        scene.Play(hz, 150.0, expect_slide);
      }
    }
  }

  // Recompute the available width at every layout, including the final frame
  // without an active motion. A window resize itself may change it immediately.
  for (const auto platform : {kFlyover, kContinuous}) {
    for (const double hz : {60.0, 240.0}) {
      for (const bool shrink_mid_animation : {false, true}) {
        Scene scene(400, platform);
        auto& r = scene.r;
        r.window_cap = shrink_mid_animation ? 400 : 260;
        scene.OpenFlyout();
        assert(r.region_w == r.window_cap + zan::kFlyoutWindowInsetDip + 6);
        assert(r.shell.rect.width() == r.window_cap + 1);
        scene.ToggleSidebar(false);
        int previous_outer = r.region_w;
        int previous_row = r.shell.rect.width() - 8 - 8;
        int frame = 0;
        int max_outer_step = 0, max_row_step = 0;
        scene.Play(hz, -1.0, [&] {
          // Frame five is the first layout that sees the new window size.
          if (!(shrink_mid_animation && frame == 5)) {
            max_outer_step = std::max(max_outer_step, std::abs(r.region_w - previous_outer));
            max_row_step = std::max(max_row_step, std::abs(r.shell.rect.width() - 8 - 2 - previous_row));
          }
          assert(r.region_w >= r.window_cap && r.region_w <= r.window_cap + zan::kFlyoutWindowInsetDip + 6);
          assert(r.shell.rect.width() >= r.window_cap - 5 &&
                 r.shell.rect.width() <= r.window_cap + 1);
          previous_outer = r.region_w;
          previous_row = r.shell.rect.width() - 8 - 2;
          if (++frame == 5 && shrink_mid_animation) r.window_cap = 260;
        });
        assert(r.region_w == 260 && r.shell.rect.width() == 255);
        assert(max_outer_step <= 4 && max_row_step == 0);
        r.window_cap = 400;
        assert(scene.LayoutFrame() == 400 && r.shell.rect.width() == 395);
        std::printf("cap pin: %dms %.0fHz shrink-at-5=%d frames=%d max outer/row=%d/%d\n",
                    platform.long_show_ms, hz, shrink_mid_animation, frame,
                    max_outer_step, max_row_step);
      }
    }
  }

  {
    Scene scene(300);
    auto& helper = *ZanVtsHelpers().at(&scene.r);
    scene.OpenFlyout();
    assert(helper.color_updates && !helper.handle_color);
    scene.r.AnimateExpandOnHover(false);
    scene.Play(60.0);
    assert(!scene.r.shell.visible);
    const int previous_updates = helper.color_updates;
    scene.ToggleSidebar(false);
    scene.Play(60.0);
    assert(helper.color_updates > previous_updates && helper.handle_color == helper.space_color);
  }

  // 2a) With the gap beside the page card claimed at rest, a collapse and an
  //     expand only move the rows: their width and their distance from the
  //     card are the docked ones on every frame, both ends included. A pinned
  //     flyout, whose rows are narrower, reaches the docked width in steps.
  for (const PlatformMotion platform : {kFlyover, kContinuous}) {
    for (const double hz : {60.0, 120.0, 240.0}) {
      for (const int docked_w : {400, 320, 240, 126}) {
        for (const int cap : {260, 400}) {
          Scene scene(docked_w, platform);
          auto& r = scene.r;
          r.window_cap = cap;
          r.zan_resting_gap_dip_ = zan::kPageFrameInsetDip;
          const int shown_w = std::min(cap, docked_w);
          // model.pion: the content keeps clear what it does not reach into.
          const auto row_right = [&] {
            return r.shell.rect.x() + r.shell.rect.width() -
                   std::max(0, r.shell.trailing_seam_inset - 7) - (r.shell.flyout_active ? 8 : 2);
          };
          const auto row_w = [&] { return row_right() - r.shell.rect.x() - 8; };
          const auto card_left = [&] {
            return r.region_w + zan::kPageFrameInsetDip - r.zan_claimed_gap_dip_;
          };
          auto& ctrl = BrowserAnimationController::Get();
          ctrl.Reset(TabStripAnimations::kVerticalTabStrip, TabStripAnimations::kExpand);
          scene.LayoutFrame();
          const int docked_row_w = row_w();
          assert(docked_row_w == shown_w - 8 && card_left() - row_right() == 8);
          int shown = 0;
          const auto expect_moved_whole = [&] {
            assert(r.shell.visible == (r.region_w > 0));  // (never gone with a row still in sight)
            if (!r.shell.visible) {
              return;
            }
            ++shown;
            assert(row_w() == docked_row_w);
            assert(card_left() - row_right() == 8);
          };
          for (int round = 0; round < 2; ++round) {
            scene.ToggleSidebar(/*collapse=*/true);
            scene.Play(hz, -1.0, expect_moved_whole);
            assert(r.region_w == 0 && !r.shell.visible);
            scene.ToggleSidebar(/*collapse=*/false);
            scene.Play(hz, -1.0, expect_moved_whole);
            assert(r.region_w == shown_w + 8 && r.shell.trailing_seam_inset == 9);
          }
          assert(shown > 20);
          // Turned back half-way.
          scene.ToggleSidebar(/*collapse=*/true);
          scene.Play(hz, 100.0, expect_moved_whole);
          scene.ToggleSidebar(/*collapse=*/false);
          scene.Play(hz, -1.0, expect_moved_whole);

          // Pinned at rest (-1) and at any moment of the reveal, played out
          // and turned back into a collapse on the way.
          for (int pin_at_ms = -1; pin_at_ms <= 260; pin_at_ms += pin_at_ms < 0 ? 11 : 10) {
            for (const double back_at_ms : {-1.0, 20.0, 60.0, 110.0}) {
              scene.ToggleSidebar(/*collapse=*/true);
              scene.Play(hz);
              kLeadingEdgeReveal(&r);
              scene.Play(hz, pin_at_ms);
              if (!r.shell.visible) {
                ctrl.Reset(TabStripAnimations::kVerticalTabStrip, TabStripAnimations::kExpand);
                r.is_expanded_on_hover_ = false;
                scene.LayoutFrame();
                continue;
              }
              const int overshoot =
                  std::max(0, r.region_w - (shown_w + zan::kFlyoutWindowInsetDip + 6));
              int right = row_right(), width = row_w(), frame = 0;
              // The rows take up the way the card's leading edge gives back
              // (4 at most), and beyond that grow 3 over the whole pin.
              int margin = std::clamp(r.shell.rect.x(), 0, 4);
              const auto expect_no_step = [&](int most) {
                const int now = std::clamp(r.shell.rect.x(), 0, 4);
                const int grown = row_w() - width - std::max(0, margin - now);
                assert(row_right() <= 0 || (grown >= -1 && grown <= most));  // (or not in sight yet)
                margin = now;
                width = row_w();
              };
              scene.ToggleSidebar(/*collapse=*/false);
              scene.Play(hz, back_at_ms, [&] {
                if (!r.shell.visible) return;
                if (frame++ == 0) {  // no time has passed: where the card was
                  assert(right <= 0 || std::abs(row_right() - right) <= 1 + overshoot);
                  assert(row_w() == width);
                  margin = std::clamp(r.shell.rect.x(), 0, 4);
                } else {
                  assert(row_right() >= right && row_w() >= width);
                }
                expect_no_step(hz < 100 ? 3 : 2);
                right = row_right();
              });
              if (back_at_ms < 0) {
                assert(row_w() == docked_row_w && card_left() - row_right() == 8);
                continue;
              }
              scene.ToggleSidebar(/*collapse=*/true);
              scene.Play(hz, -1.0, [&] {
                if (!r.shell.visible) return;
                expect_no_step(hz < 100 ? 3 : 2);
              });
              assert(!r.shell.visible);
              scene.ToggleSidebar(/*collapse=*/false);
              scene.Play(hz);
            }
          }
        }
      }
    }
  }

  // 2b) Pin while the flyout is still revealing, and (shortcut) while it is
  //     already sliding away: the shell fills the region on every frame.
  for (const bool sliding_away : {false, true}) {
    Scene scene(400);
    auto& r = scene.r;
    if (sliding_away) {
      scene.OpenFlyout();
      r.AnimateExpandOnHover(/*expand=*/false);
    } else {
      r.state.collapsed = true;
      kLeadingEdgeReveal(&r);
    }
    const int on_screen = scene.Play(60.0, 50.0).back().second;
    assert(on_screen > 0 && on_screen < 400 + zan::kFlyoutWindowInsetDip + 6);
    assert(r.is_expanded_on_hover_ == !sliding_away);
    scene.ToggleSidebar(/*collapse=*/false);
    const auto frames = scene.Play(60.0, -1.0, [&] { assert(r.shell.rect.width() == r.docked_w - 5); });
    assert(frames.back().second == 400);
  }

  // 2c) The same pin at any moment of the reveal or the slide away, on a
  //     window too narrow for the preferred width or not: the first pinned
  //     frame (no time has passed) draws the rows where the floating frame
  //     before it did, and from there the rows and the frame only move out.
  for (const PlatformMotion platform : {kFlyover, kContinuous}) {
    for (const double hz : {60.0, 240.0}) {
      for (const int cap : {260, 400}) {
        for (const bool sliding_away : {false, true}) {
          // Every 240 Hz frame of the motion, which takes in every 60 Hz
          // one: 8 frames at 60 Hz is where the 400/260 reveal has just
          // brought the whole card on screen (266 DIP shown).
          for (int tick = 1; tick <= 96; ++tick) {
            const double at_ms = tick * 1000.0 / 240.0;
            Scene scene(400, platform);
            auto& r = scene.r;
            r.window_cap = cap;
            if (sliding_away) {
              scene.OpenFlyout();
              r.AnimateExpandOnHover(/*expand=*/false);
            } else {
              r.state.collapsed = true;
              kLeadingEdgeReveal(&r);
            }
            // The floating card is 6 DIP wider and pads its rows 6 DIP more.
            const auto row_right = [&] {
              const int w = r.shell.rect.width();
              return r.shell.rect.x() + w - (w == cap + 1 ? 8 : 2);
            };
            scene.Play(hz, at_ms);
            if (!r.shell.visible) continue;  // already slid away: a plain expand
            const int row_before = row_right();
            const int outer_before = r.region_w;
            scene.ToggleSidebar(/*collapse=*/false);
            int frame = 0, row_prev = row_before, outer_prev = outer_before;
            int first_row_step = 0;
            // A card wholly on screen only gives up its margin; one still
            // part-way out keeps coming.
            bool from_outside = false;
            scene.Play(hz, -1.0, [&] {
              // A sliver thinner than the resize strip draws no card yet.
              if (!r.shell.visible) {
                assert(r.region_w <= 5 && r.region_w >= outer_prev - 6);
                ++frame;
                outer_prev = r.region_w;
                return;
              }
              assert(r.shell.rect.width() == cap - 5);
              if (frame++ == 0) {
                first_row_step = row_right() - row_before;
                // Zen's reveal overshoots the open card by a few DIP near its
                // end; a pin there settles that overshoot at once.
                const int overshoot =
                    std::max(0, outer_before - (cap + zan::kFlyoutWindowInsetDip + 6));
                assert(first_row_step <= 1 && first_row_step >= -1 - overshoot);
                assert(r.region_w <= outer_before && r.region_w >= outer_before - 6);
                from_outside = r.region_w > cap;
              } else if (from_outside) {
                assert(row_right() <= row_prev && row_right() >= cap - 5 - 2);
                assert(r.region_w <= outer_prev && r.region_w >= cap);
              } else {
                assert(row_right() >= row_prev);
                assert(r.region_w >= outer_prev);
              }
              row_prev = row_right();
              outer_prev = r.region_w;
            });
            assert(frame >= 3 && r.region_w == cap && row_right() == cap - 5 - 2);
            if (cap == 260 && tick == 12 && platform.long_show_ms == kFlyover.long_show_ms)
              std::printf("mid-slide pin: cap 260 %.0fHz %s at 50ms: row %d -> %d, frame %d -> first pinned\n",
                          hz, sliding_away ? "sliding away" : "revealing", row_before,
                          row_before + first_row_step, outer_before);
          }
        }
      }
    }
  }

  // 3) P0 regression: empty-tab RequestCollapse(true) and dismiss_hover_cb
  //    must clear a running same-motion animation before Reset() so Chromium
  //    M159's animator_ is stopped and the next vsync never hits CHECK(current_motion_).
  {
    Scene scene(240);
    auto& r = scene.r;
    auto& ctrl = BrowserAnimationController::Get();
    r.empty_tab = true;
    ctrl.Reset(TabStripAnimations::kVerticalTabStrip, TabStripAnimations::kExpand);
    assert(!ctrl.animator_running && ctrl.width == 1.0 && ctrl.hover_width == 0.0);

    r.RequestCollapse(/*collapse=*/true);
    assert(r.state.collapsed && r.is_expanded_on_hover_);
    assert(!ctrl.animator_running && ctrl.motion == 0);
    assert(ctrl.hover_width == 1.0 && ctrl.width == 0.0);
    // Simulate next vsync 16 ms later: must not hit CHECK(current_motion_).
    ctrl.Tick(16.0);
  }
  {
    Scene scene(240);
    auto& r = scene.r;
    auto& ctrl = BrowserAnimationController::Get();
    scene.OpenFlyout();
    r.AnimateExpandOnHover(/*expand=*/false);
    assert(ctrl.motion == TabStripAnimations::kCollapseOnHover && ctrl.animator_running);

    kDismissHover(&r, /*windowed=*/true);
    assert(!ctrl.animator_running && ctrl.motion == 0);
    ctrl.Tick(16.0);
  }
  // 4) P1 edge case: re-collapse mid-dock keeps row width constant (400->385 DIP)
  //    and backdrop opaque while hover width > 0, then clears cleanly once collapsed.
  {
    Scene scene(400);
    auto& r = scene.r;
    scene.OpenFlyout();
    assert(r.shell.flyout_active && !r.shell.docking_flyout);
    const int expected_row = r.shell.rect.width() - 8 - 8;
    assert(expected_row == 385);
    scene.ToggleSidebar(/*collapse=*/false);
    scene.Play(60.0, 60.0, [&] {
      const auto& ctrl = BrowserAnimationController::Get();
      if (ctrl.motion != 0 && ctrl.hover_width > 0.0) {
        assert(!r.shell.flyout_active && r.shell.docking_flyout);
        assert(!r.shell.SurfaceTranslucent(true));
        assert(r.shell.rect.width() - 8 - 2 == expected_row);
      }
    });
    scene.ToggleSidebar(/*collapse=*/true);
    scene.Play(60.0, -1.0, [&] {
      const auto& ctrl = BrowserAnimationController::Get();
      if (r.shell.visible && ctrl.motion != 0 && ctrl.hover_width > 0.0) {
        assert(!r.shell.flyout_active && r.shell.docking_flyout);
        assert(!r.shell.SurfaceTranslucent(true));
        assert(r.shell.rect.width() - 8 - 2 == expected_row);
      }
    });
    assert(!r.shell.saw_translucent_while_docking);
    assert(r.state.collapsed && !r.shell.visible && !r.shell.flyout_active && !r.shell.docking_flyout);
  }
  // 5) Windows hover-flyout focus arbitration: passive click focus must retract
  //    on pointer exit and schedule passive-focus release; active focus (inline
  //    text edit or transient menu) keeps the flyout open; re-expanding cancels
  //    any pending release.
  {
    Scene scene(240);
    auto& r = scene.r;
    scene.OpenFlyout();
    assert(r.shell.cancel_focus_release_calls == 1);
    r.focus_manager.focused = &r;

    // Active focus (text edit / transient menu): pointer exit must keep flyout open.
    r.shell.keep_flyout_open_for_focus = true;
    r.pointer_in_region = false;
    r.UpdateExpandOnHoverState(/*hovered=*/false);
    assert(r.is_expanded_on_hover_ && r.shell.release_focus_calls == 0);

    // Passive click focus: pointer exit retracts and schedules focus release.
    r.shell.keep_flyout_open_for_focus = false;
    r.UpdateExpandOnHoverState(/*hovered=*/false);
    assert(!r.is_expanded_on_hover_ && r.shell.release_focus_calls == 1);

    // Re-expanding cancels any pending async focus release.
    r.AnimateExpandOnHover(/*expand=*/true);
    assert(r.is_expanded_on_hover_ && r.shell.cancel_focus_release_calls == 2);
  }
  // 6) PDR-008 Model Y: resting 52 DIP rail -> hover flyout (250 DIP) ->
  //    pin handoff (250 -> 240 DIP, zero row jump) -> collapse back to 52 DIP ->
  //    hover reveal & retract (hands back 52 DIP rail only at retraction end).
  {
    Scene scene(240);
    auto& r = scene.r;
    r.collapsed_w = zan::kCollapsedIconRailWidthDip;
    // Collapse from 240 -> 52 DIP:
    scene.ToggleSidebar(/*collapse=*/true);
    scene.Play(60.0, -1.0, [&] {
      if (BrowserAnimationController::Get().motion != 0) {
        assert(!r.shell.collapsed_rail_active_);
      }
    });
    assert(r.state.collapsed && r.region_w == 52);
    assert(r.shell.visible && r.shell.collapsed_rail_active_ && !r.shell.flyout_active);
    assert(r.shell.rect.x() == 0 && r.shell.rect.width() == 52);
    // Hover reveal from 52 -> 250 DIP:
    kLeadingEdgeReveal(&r);
    scene.Play(60.0, -1.0, [&] {
      assert(!r.shell.collapsed_rail_active_);
    });
    assert(r.is_expanded_on_hover_ && r.region_w == 250 && r.shell.flyout_active);
    assert(!r.shell.collapsed_rail_active_ && r.shell.rect.width() == 241);
    // S37b: inactive users never receive shadowRoom on hover, and P1-1 order
    // invariant holds (presentation flags published before SetBoundsRect/Show).
    assert(r.shell.shadow_room_dip() == 0);
    assert(r.shell.flag_after_size_count == 0);
    const int flyout_row_w = r.shell.rect.width() - 8 - 8;
    // Pin handoff from 250 -> 240 DIP keeps row width stationary:
    scene.ToggleSidebar(/*collapse=*/false);
    scene.Play(60.0, -1.0, [&] {
      if (BrowserAnimationController::Get().motion != 0 && r.shell.docking_flyout) {
        assert(r.shell.rect.width() - 8 - 2 == flyout_row_w);
        // G7: inactive users must stay on the legacy handle path (hidden during
        // docking_flyout) rather than entering the rail-in-place handle branch.
        assert(!r.resize_area_->visible);
      }
    });
    assert(!r.state.collapsed && r.region_w == 240);
    assert(!r.shell.flyout_active && !r.shell.collapsed_rail_active_);
    // G8: inactive path must not call SetRestingGapDip even when resting gap
    // changes (kills mutation removing `if (rail_in_place)` guard).
    r.zan_resting_gap_dip_ = 8;
    r.Layout();
    assert(r.shell.set_resting_gap_calls == 0 && r.shell.resting_gap_dip() == 0);
    r.zan_resting_gap_dip_ = 0;
    // Collapse back to 52 DIP, hover reveal, then retract to 52 DIP:
    scene.ToggleSidebar(/*collapse=*/true);
    scene.Play(60.0);
    assert(r.region_w == 52 && r.shell.collapsed_rail_active_);
    kLeadingEdgeReveal(&r);
    scene.Play(60.0);
    assert(r.region_w == 250 && r.shell.flyout_active && !r.shell.collapsed_rail_active_);
    r.AnimateExpandOnHover(/*expand=*/false);
    scene.Play(60.0, -1.0, [&] {
      if (BrowserAnimationController::Get().motion != 0) {
        assert(!r.shell.collapsed_rail_active_ && r.shell.flyout_active);
      }
    });
    assert(r.region_w == 52 && r.shell.visible &&
           r.shell.collapsed_rail_active_ && !r.shell.flyout_active &&
           r.shell.rect.x() == 0 && r.shell.rect.width() == 52);
  }
  // PDR-011 rail-in-place variant: verify LayoutZanSidebar, RequestCollapse,
  // AnimateExpandOnHover, empty-tab unpin, 4 DIP gap parity, P2-2 handle hide,
  // P2-3 laid-out width, and P2-4 transient lock sync.
  {
    BrowserAnimationController::Get() = BrowserAnimationController{};
    VerticalTabStripRegionView r;
    r.collapsed_w = 52;
    r.docked_w = 240;
    r.zan_resting_gap_dip_ = 8;
    r.shell.rail_in_place = true;
    r.state.collapsed = true;
    // Production sets resize_area_width_ = 2 when collapsed (not 5).
    r.OnCollapseStateChanged();
    assert(r.resize_area_width_ == 2);
    // 1. Rest in rail (52 DIP): visible at x=0, w=52, resize handle hidden,
    //    trailingSeamInset == 9 (invariant with pinned/hover/animating/hidden
    //    even with production resize_area_width_ == 2), and pre-hover
    //    sidebarExpandedWidth == 244 (using resting_gap_dip_ == 8).
    r.region_w = 52;
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 0 && r.shell.rect.y() == 0 &&
           r.shell.rect.width() == 52 && r.shell.collapsed_rail_active_);
    assert(!r.resize_area_->visible);
    assert(r.shell.trailing_seam_inset == 9);
    assert(r.shell.resting_gap_dip() == 8);
    assert(zan::ComputeRailInPlaceExpandedSurfaceWidthDip(
               true, r.shell.laid_out_expanded_surface_width_dip(), r.docked_w,
               5, r.shell.resting_gap_dip()) == 244);
    // 1b. Hidden state (region_w == 0, !shell.visible) with resize_area_width_ == 2
    //     keeps trailingSeamInset == 9 (kills F6) and clears shadowRoom to 0
    //     (kills S31).
    r.shell.SetShadowRoomDip(zan::kRailInPlaceShadowRoomDip);
    r.region_w = 0;
    r.Layout();
    assert(!r.shell.visible && r.shell.trailing_seam_inset == 9 &&
           r.shell.shadow_room_dip() == 0);
    r.region_w = 52;
    r.Layout();
    assert(r.shell.visible && r.shell.trailing_seam_inset == 9);
    // 2. Hover via production AnimateExpandOnHover(true): Chromium animation
    //    bypassed (motion==0), surface expanded by +40 DIP shadowRoom (244 + 40
    //    = 284), while laid_out_expanded_surface_width_dip stays 244, handle
    //    stays at x=244..248, and sidebarDocking is false.
    const int kExpectedExpandedW = zan::ComputeRailInPlaceExpandedSurfaceWidthDip(
        true, 0, r.docked_w, /*base_handle=*/5, r.zan_resting_gap_dip_);
    assert(kExpectedExpandedW == 244);
    r.AnimateExpandOnHover(/*expand=*/true);
    assert(BrowserAnimationController::Get().motion == 0);
    assert(r.is_expanded_on_hover_);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kIdle);
    r.region_w = r.docked_w + r.zan_resting_gap_dip_ +
                 zan::kRailInPlaceShadowRoomDip;
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 0 && r.shell.rect.y() == 0 &&
           r.shell.rect.width() ==
               kExpectedExpandedW + zan::kRailInPlaceShadowRoomDip &&
           r.shell.shadow_room_dip() == zan::kRailInPlaceShadowRoomDip &&
           r.shell.flyout_active && !r.shell.docking_flyout &&
           !r.shell.collapsed_rail_active_);
    assert(r.shell.laid_out_expanded_surface_width_dip() == kExpectedExpandedW);
    assert(r.shell.trailing_seam_inset == 9);
    assert(r.resize_area_->visible && r.resize_area_->rect.x() == 244 &&
           r.resize_area_->rect.width() == 4);
    // Hover exit via production AnimateExpandOnHover(false): enters
    // kCollapsingToRail, sets sidebarDocking=true (webpage behind shrinking
    // card), keeps shadowRoom=40 & surface 284, hides resize handle (P2-2).
    r.AnimateExpandOnHover(/*expand=*/false);
    assert(BrowserAnimationController::Get().motion == 0);
    assert(!r.is_expanded_on_hover_);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kCollapsingToRail);
    r.Layout();
    assert(r.shell.rect.width() ==
           kExpectedExpandedW + zan::kRailInPlaceShadowRoomDip);
    assert(r.shell.shadow_room_dip() == zan::kRailInPlaceShadowRoomDip);
    // Ruling B: legacy docking_flyout stays false under rail-in-place;
    // BuildSnapshot computes sidebarDocking directly from motion state.
    assert(!r.shell.docking_flyout &&
           zan::IsRailInPlaceSidebarDocking(
               true, r.shell.docking_flyout, r.shell.rail_motion_state) &&
           r.shell.collapsed_rail_active_ && !r.shell.flyout_active);
    assert(r.shell.trailing_seam_inset == 9);
    assert(!r.resize_area_->visible);
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledRail);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kIdle);
    r.region_w = 52;
    r.Layout();
    assert(!r.shell.docking_flyout && r.shell.shadow_room_dip() == 0 &&
           r.shell.rect.width() == 52);
    // 3. Pin from rail via RequestCollapse(false): Chromium width animation is
    //    bypassed with Reset(kExpand) so DockedWidth() is 240 (NOT collapsed 52!),
    //    Run(false) MUST run before Reset(kExpand) (L3), sidebarDocking=true
    //    and shadowRoom=40 (surface 284, card 244) during kPinningPending,
    //    resize handle hidden (P2-2).
    std::optional<bool> reset_saw_collapsed;
    BrowserAnimationController::Get().on_reset = [&]() {
      reset_saw_collapsed = r.state.collapsed;
    };
    r.RequestCollapse(/*collapse=*/false);
    r.OnCollapseStateChanged();
    assert(r.resize_area_width_ == 5);
    assert(reset_saw_collapsed.has_value() && !*reset_saw_collapsed);
    assert(BrowserAnimationController::Get().motion == 0);
    assert(!r.state.collapsed && !r.is_expanded_on_hover_);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kPinningPending);
    assert(r.DockedWidth() == 240);
    r.region_w = r.DockedWidth() + r.zan_resting_gap_dip_ +
                 zan::kRailInPlaceShadowRoomDip;
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 0 && r.shell.rect.y() == 0 &&
           r.shell.rect.width() ==
               kExpectedExpandedW + zan::kRailInPlaceShadowRoomDip &&
           r.shell.shadow_room_dip() == zan::kRailInPlaceShadowRoomDip &&
           !r.shell.flyout_active && !r.shell.docking_flyout &&
           zan::IsRailInPlaceSidebarDocking(
               true, r.shell.docking_flyout, r.shell.rail_motion_state));
    assert(r.shell.laid_out_expanded_surface_width_dip() == kExpectedExpandedW);
    assert(r.shell.trailing_seam_inset == 9);
    assert(!r.resize_area_->visible);
    // 4. Settled pinned: shadowRoom drops to 0, sidebarDocking flips to false
    //    on the same frame, surface shrinks to 244, handle visible at x=244..248.
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledPinned);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kIdle);
    r.region_w = r.DockedWidth() + r.zan_resting_gap_dip_;
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 0 && r.shell.rect.y() == 0 &&
           r.shell.rect.width() == kExpectedExpandedW &&
           r.shell.shadow_room_dip() == 0 && !r.shell.docking_flyout);
    assert(r.shell.trailing_seam_inset == 9);
    assert(r.resize_area_->visible && r.resize_area_->rect.x() == 244 &&
           r.resize_area_->rect.width() == 4);
    // 4b. Pinned + Library push (176 DIP): shell widens to 420 DIP, while both
    //     sidebarPushLaidOut and laid_out_expanded_surface_width_dip stay at
    //     the pre-push expanded surface width (244 DIP, not 420).
    r.shell.push_active = true;
    r.zan_sidebar_push_dip_ = 176;
    r.region_w = r.DockedWidth() + r.zan_resting_gap_dip_ + r.zan_sidebar_push_dip_;
    r.Layout();
    assert(r.shell.rect.width() == kExpectedExpandedW + 176);
    assert(r.shell.push_docked == kExpectedExpandedW);
    assert(r.shell.laid_out_expanded_surface_width_dip() == kExpectedExpandedW);
    r.shell.push_active = false;
    r.zan_sidebar_push_dip_ = 0;
    r.region_w = r.DockedWidth() + r.zan_resting_gap_dip_;
    r.Layout();
    assert(r.shell.laid_out_expanded_surface_width_dip() == kExpectedExpandedW);
    r.docked_w = 320;
    assert(r.DockedWidth() == 320);
    r.docked_w = 240;
    r.RequestCollapse(/*collapse=*/false);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kIdle);
    // 5. Unpin via RequestCollapse(true): Run(true) runs before Reset(kCollapse)
    //    (L3), enters kUnpinningPending (284 surface, sidebarDocking=true).
    reset_saw_collapsed.reset();
    r.RequestCollapse(/*collapse=*/true);
    r.OnCollapseStateChanged();
    assert(r.resize_area_width_ == 2);
    assert(reset_saw_collapsed.has_value() && *reset_saw_collapsed);
    assert(BrowserAnimationController::Get().motion == 0);
    assert(r.state.collapsed && r.DockedWidth() == 52);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kUnpinningPending);
    r.region_w = r.docked_w + r.zan_resting_gap_dip_ +
                 zan::kRailInPlaceShadowRoomDip;
    r.Layout();
    assert(r.shell.visible && r.shell.collapsed_rail_active_ &&
           !r.shell.flyout_active && !r.shell.docking_flyout &&
           zan::IsRailInPlaceSidebarDocking(
               true, r.shell.docking_flyout, r.shell.rail_motion_state) &&
           r.shell.shadow_room_dip() == zan::kRailInPlaceShadowRoomDip &&
           r.shell.rect.x() == 0 &&
           r.shell.rect.width() ==
               kExpectedExpandedW + zan::kRailInPlaceShadowRoomDip);
    assert(r.shell.laid_out_expanded_surface_width_dip() == kExpectedExpandedW);
    assert(r.shell.trailing_seam_inset == 9);
    assert(!r.resize_area_->visible);
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledDocking);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kCollapsingToRail);
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledRail);
    assert(r.shell.rail_motion_state == zan::RailInPlaceMotionState::kIdle);
    // 6. B.3 + P2-4 via kKeepExpanded lock:
    //    (a) With "Expand Sidebar on Hover" OFF, opening transient popover from
    //        resting rail expands card and holds it even when pointer leaves
    //        (UpdateExpandOnHoverState(false)), until explicitly closed.
    r.region_w = 52;
    r.Layout();
    assert(!r.is_expanded_on_hover_ && r.shell.collapsed_rail_active_ &&
           !r.shell.docking_flyout && r.shell.shadow_room_dip() == 0);
    r.state.hover_pref = false;
    r.OnZanRailTransientOpenChanged(/*open=*/true);
    assert(r.is_expanded_on_hover_ && BrowserAnimationController::Get().motion == 0);
    r.region_w = r.docked_w + r.zan_resting_gap_dip_ +
                 zan::kRailInPlaceShadowRoomDip;
    r.Layout();
    assert(r.shell.visible && r.shell.flyout_active &&
           !r.shell.docking_flyout && !r.shell.collapsed_rail_active_ &&
           r.shell.shadow_room_dip() == zan::kRailInPlaceShadowRoomDip &&
           r.shell.rect.width() ==
               kExpectedExpandedW + zan::kRailInPlaceShadowRoomDip);
    r.UpdateExpandOnHoverState(/*hovered=*/false);
    assert(r.is_expanded_on_hover_);
    r.OnZanRailTransientOpenChanged(/*open=*/false);
    assert(!r.is_expanded_on_hover_);
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledRail);
    //    (b) P2-4 (Checklist #7) + L2:
    //        - collapsed + Library open (lock held) -> Pin (`RequestCollapse(false)`)
    //          releases `rail_transient_expand_lock_` immediately (kills L2).
    //        - pinned + Library open -> Unpin (`RequestCollapse(true)`) acquires
    //          lock immediately so Library stays open as a floating card;
    //          disabling rail-in-place (e.g. fullscreen) releases lock on layout.
    r.OnZanRailTransientOpenChanged(/*open=*/true);
    assert(r.rail_transient_expand_lock_ && r.is_expanded_on_hover_);
    r.RequestCollapse(/*collapse=*/false);
    assert(!r.state.collapsed && !r.rail_transient_expand_lock_);
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledPinned);
    r.RequestCollapse(/*collapse=*/true);
    assert(r.state.collapsed && r.rail_transient_expand_lock_ &&
           r.is_expanded_on_hover_);
    r.shell.rail_in_place = false;  // simulates entering fullscreen
    r.Layout();
    assert(!r.rail_transient_expand_lock_);
    r.OnZanRailTransientOpenChanged(/*open=*/false);
    r.shell.rail_in_place = true;
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledRail);
    //    (c) With "Expand Sidebar on Hover" ON and pointer on card, closing
    //        transient popover keeps card open until pointer leaves.
    r.state.hover_pref = true;
    r.pointer_in_region = true;
    r.OnZanRailTransientOpenChanged(/*open=*/true);
    assert(r.is_expanded_on_hover_);
    r.OnZanRailTransientOpenChanged(/*open=*/false);
    assert(r.is_expanded_on_hover_);
    r.pointer_in_region = false;
    r.UpdateExpandOnHoverState(/*hovered=*/false);
    assert(!r.is_expanded_on_hover_);
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledRail);
    //    (d) With force-collapse lock held (e.g. omnibox popup open), B.3 does
    //        NOT expand.
    r.force_collapse_lock_count_ = 1;
    r.OnZanRailTransientOpenChanged(/*open=*/true);
    assert(!r.is_expanded_on_hover_);
    r.OnZanRailTransientOpenChanged(/*open=*/false);
    r.force_collapse_lock_count_ = 0;
    //    (e) When rail-in-place is INACTIVE, B.3 is a complete no-op.
    r.shell.rail_in_place = false;
    r.OnZanRailTransientOpenChanged(/*open=*/true);
    assert(!r.is_expanded_on_hover_ && !r.rail_transient_expand_lock_);
    r.OnZanRailTransientOpenChanged(/*open=*/false);
    r.shell.rail_in_place = true;
    // 7. Empty-tab unpin goes directly into floating without rail bounce.
    r.RequestCollapse(/*collapse=*/false);
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledPinned);
    r.empty_tab = true;
    r.RequestCollapse(/*collapse=*/true);
    assert(r.state.collapsed && r.is_expanded_on_hover_);
    r.region_w = r.docked_w + r.zan_resting_gap_dip_;
    r.Layout();
    assert(r.shell.visible && r.shell.flyout_active && !r.shell.collapsed_rail_active_);

    // 8. Right-side rail-in-place mirror: settled pinned places the 4 DIP
    //    resize handle on the inner-left edge [0, 4) and the 244 DIP shell
    //    surface on [4, 248); idle hover card keeps the same 244 DIP width at
    //    x=4 with handle at [0, 4); collapsing animation & resting rail hide
    //    the handle, and resting rail keeps 48 DIP at x=0.
    r.empty_tab = false;
    r.docked_w = 240;
    r.shell.right_side = true;
    r.RequestCollapse(/*collapse=*/false);
    r.OnCollapseStateChanged();
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledPinned);
    r.region_w = r.docked_w + r.zan_resting_gap_dip_;  // 248
    r.zan_claimed_gap_dip_ = r.zan_resting_gap_dip_;   // 8
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 4 && r.shell.rect.width() == 244 &&
           r.shell.shadow_room_dip() == 0 && !r.shell.docking_flyout);
    assert(r.resize_area_->visible && r.resize_area_->rect.x() == 0 &&
           r.resize_area_->rect.width() == 4);
    assert(r.resize_area_->grip.trailing_side);
    assert(r.shell.trailing_seam_inset == 9);
    // C16, C20, C21, C22, C23: right-side wiring on IsZanRightSideActive,
    // legacy Layout() handle_x, ZanSidebarPushForLayout clamp, and resize drag.
    assert(r.IsZanRightSideActive());
    assert(r.LegacyHandleXDip(5) == 0);
    r.shell.requested_push_dip = 176;
    assert(r.ZanSidebarPushForLayout(1280, 248, true) == 0);
    assert(r.FloatingResizeTargetDip(240, -60) == 300);
    assert(r.DockedResizeTargetDip(240, -60) == 300);
    // Hover card on right: surface expands to 284 DIP (244 card + 40 shadow
    // room on page-facing left edge) at x=4, handle at [40, 44) (same window x
    // as settled pinned [0, 4)), laid_out_expanded_surface_width_dip stays 244.
    r.RequestCollapse(/*collapse=*/true);
    r.OnCollapseStateChanged();
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledRail);
    r.AnimateExpandOnHover(/*expand=*/true);
    r.region_w = r.docked_w + r.zan_resting_gap_dip_ +
                 zan::kRailInPlaceShadowRoomDip;
    r.zan_claimed_gap_dip_ = 0;
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 4 &&
           r.shell.rect.width() == 244 + zan::kRailInPlaceShadowRoomDip &&
           r.shell.shadow_room_dip() == zan::kRailInPlaceShadowRoomDip &&
           !r.shell.docking_flyout &&
           r.shell.laid_out_expanded_surface_width_dip() == 244);
    assert(r.resize_area_->visible &&
           r.resize_area_->rect.x() == zan::kRailInPlaceShadowRoomDip &&
           r.resize_area_->rect.width() == 4);
    assert(r.resize_area_->grip.trailing_side);
    assert(r.shell.trailing_seam_inset == 9);
    // C16, C20, C21, C22, C23: right-side wiring on IsZanRightSideActive,
    // legacy Layout() handle_x, ZanSidebarPushForLayout clamp, and resize drag.
    assert(r.IsZanRightSideActive());
    assert(r.LegacyHandleXDip(5) == 0);
    r.shell.requested_push_dip = 176;
    assert(r.ZanSidebarPushForLayout(1280, 248, true) == 0);
    assert(r.FloatingResizeTargetDip(240, -60) == 300);
    assert(r.DockedResizeTargetDip(240, -60) == 300);
    // Collapsing animation on right: handle hidden, sidebarDocking=true
    // (computed in BuildSnapshot, legacy docking_flyout stays false),
    // surface stays 284 (shadowRoom=40) at x=4.
    r.AnimateExpandOnHover(/*expand=*/false);
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 4 &&
           r.shell.rect.width() == 244 + zan::kRailInPlaceShadowRoomDip &&
           r.shell.shadow_room_dip() == zan::kRailInPlaceShadowRoomDip &&
           !r.shell.docking_flyout &&
           zan::IsRailInPlaceSidebarDocking(
               true, r.shell.docking_flyout, r.shell.rail_motion_state) &&
           r.shell.collapsed_rail_active_);
    assert(!r.resize_area_->visible);
    // Resting rail on right: 48 DIP at x=0, shadowRoom=0, sidebarDocking=false,
    // handle hidden.
    r.shell.OnRailInPlaceMotionEvent(zan::RailInPlaceMotionEvent::kUiSettledRail);
    r.region_w = 48;
    r.Layout();
    assert(r.shell.visible && r.shell.rect.x() == 0 && r.shell.rect.width() == 48 &&
           r.shell.shadow_room_dip() == 0 && !r.shell.docking_flyout);
    assert(r.shell.flag_after_size_count == 0);
    assert(!r.resize_area_->visible);
    assert(r.shell.trailing_seam_inset == 9);
    r.shell.right_side = false;
    assert(!r.IsZanRightSideActive());
    assert(r.LegacyHandleXDip(5) == r.region_w - 5);
    assert(r.ZanSidebarPushForLayout(1280, 248, true) > 0);
    assert(r.FloatingResizeTargetDip(240, 60) == 300);
    assert(r.DockedResizeTargetDip(240, 60) == 300);
    r.shell.requested_push_dip = 0;
  }
  return 0;
}
"""
    # Use separate mock state for hover and toggle even though both target Aura.
    start = hover.index("namespace gfx {")
    aura = (hover[:start] + "namespace aura { namespace zan { using namespace ::zan; }\n"
            + hover[start:].replace("int main() {", "int Run() {")
            + "\n}  // namespace aura\n#undef BUILDFLAG\n#undef BUILDFLAG_IS_MAC\n#undef FROM_HERE\n")
    compile_and_run(
        with_probes(probe, aura=aura),
        "toggle_sidebar_probe", tmp_dir=td, defines=["TEST_IS_MAC=0"],
    )


def make_flyout_present_now_probe() -> str:
    """Compile and execute production `QueryWinFlyoutPresentStatePlatform`,
    `PrepareHiddenFlyoutChildHwndPlatform`, `SyncInvarNativeViewBoundsPlatform`,
    `PositionChildHwnd` (`zan_invar_view_win.cc`) together with production
    `ZanInvarSidebar::OnHostBoundsChanged` and `ZanInvarSidebar::OnComposed`
    (`zan_invar_sidebar.cc`) against a Win32 + Loader mock verifying:
      1) First hidden -> visible hover flyout sizes while still hidden, calls
         `present_now(surface_id_)` ONCE outside `in_flight` and before
         `SWP_SHOWWINDOW`, then shows and raises;
      2) Already-visible flyout translation/resize calls `present_now` 0 times;
      3) Hide -> second reveal calls `present_now` again;
      4) Docked / texture host / minimized parent skip `present_now`;
      5) `OnComposed()` outside `present_now` never calls `present_now`;
      6) `OnComposed()` inside `present_now` defers region+show until outer
         `OnHostBoundsChanged()` finishes `present_now`;
      7) Re-entrant `OnHostBoundsChanged()` during `present_now` or during
         `PositionChildHwnd` `in_flight` skips `present_now`;
      8) Old DLL (`present_now == nullptr`) degrades cleanly without crashing;
      9) Dirty legacy snapshot flushes before `present_now`;
     10) Destroying `ZanInvarSidebar` (`WeakPtr`) during `present_now` exits
         cleanly with zero UAF under ASan/UBSan."""
    win_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc").read_text(encoding="utf-8")
    sidebar_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc").read_text(encoding="utf-8")
    rgn_part = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_win_flyout_region.h").read_text(encoding="utf-8")
    rgn_part += win_src[win_src.index("struct FlyoutRgnState"):win_src.index("std::map<uintptr_t, ForwardedChildKeyTracker>")]
    pos_part = win_src[win_src.rindex("void PositionChildHwnd(views::NativeViewHost* host,"):win_src.index("bool MountPeekRailViewPlatform(")]
    ntp_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_empty_ntp_controller.cc").read_text(encoding="utf-8")
    sidebar_header = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.h").read_text(encoding="utf-8")
    sync_decl = upto(sidebar_header, "bool AttachInvarNativeViewPlatform(", "void DetachInvarNativeViewPlatform(")
    ntp_methods = upto(ntp_src, "int EmptyPageCardRadiusDip(", "ZanEmptyNtpController::ZanEmptyNtpController(")
    ntp_methods += upto(ntp_src, "bool ZanEmptyNtpController::IsShowing()", "void ZanEmptyNtpController::PushSnapshot(")
    ntp_methods += upto(ntp_src, "bool ZanEmptyNtpController::IsShowingLegacyHwnd()", "bool ZanEmptyNtpController::AttachTexture()")
    ntp_methods += upto(ntp_src, "void ZanEmptyNtpController::OnTextureHalted()", "void ZanEmptyNtpController::SyncLegacyHwndObstruction(")
    ntp_methods += upto(ntp_src, "void ZanEmptyNtpController::SyncMount()", "// static")
    shell_src = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc").read_text(encoding="utf-8")
    mount_callback = upto(shell_src, "[](base::WeakPtr<ZanShellView> self, bool mounted)", ",\n          weak_factory_.GetWeakPtr()")
    detach = upto(win_src, "void DetachInvarNativeViewPlatform(", "void FocusInvarNativeViewPlatform(")
    on_bounds = sidebar_src[sidebar_src.index("void ZanInvarSidebar::OnHostBoundsChanged()"):sidebar_src.index("void ZanInvarSidebar::SetFlyoutCornerRadii(")]
    on_composed = sidebar_src[sidebar_src.index("void ZanInvarSidebar::OnComposed(bool composed)"):sidebar_src.index("// static\nbase::DictValue ZanInvarSidebar::BuildOverlayPayloadDict(")]

    probe = stubs.STD_INCLUDES + r'''#include <cmath>

#define BUILDFLAG(X) BUILDFLAG_##X
#define BUILDFLAG_IS_WIN 1

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"
using UINT32 = uint32_t;
#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"

#include <math.h>
namespace present {
namespace zan { using namespace ::zan; }
''' + WIN_FLYOUT_TYPES + r'''
namespace gfx {
struct RoundedCornersF {
  explicit RoundedCornersF(float value) : radius(value) {}
  float radius;
};
}
namespace base {
struct Location {};
struct DictValue {
  DictValue Clone() const { return {}; }
  void Set(const char*, int) {}
};
std::optional<std::string> WriteJson(const DictValue&) { return "{}"; }
template <class F, class T>
std::function<void()> BindOnce(F, T) { return [] {}; }
template <class Fn, class... Args>
auto BindRepeating(Fn, Args...) { return [] {}; }
struct SingleThreadTaskRunner {
  static SingleThreadTaskRunner* GetCurrentDefault() {
    static SingleThreadTaskRunner runner;
    return &runner;
  }
  void PostTask(Location, std::function<void()>) {}
};
''' + stubs.BASE_WEAK_PTR + r'''
}  // namespace base
#ifndef FROM_HERE
#define FROM_HERE base::Location{}
#endif

struct MockRgn { bool coverage = false; };
using HRGN = MockRgn*;

struct MockWin {
  bool valid = true;
  HWND parent = nullptr;
  bool visible = false;
  bool iconic = false;
  int x = 0, y = 0, w = 0, h = 0;
  bool has_rgn = false;
  int raise_count = 0;
};

static std::map<HWND, MockWin> g_wins;
''' + WIN_FLYOUT_HOST + r'''
static std::vector<std::string> g_events;
static int g_set_window_pos_calls = 0;
static std::function<void(HWND)> g_on_show_hide;
static std::function<void(HWND, UINT)> g_on_set_window_pos;

BOOL IsIconic(HWND h) { auto it = g_wins.find(h); return it != g_wins.end() && it->second.valid && it->second.iconic ? TRUE : FALSE; }
HWND GetWindow(HWND, UINT) { return nullptr; }
HWND SetParent(HWND h, HWND p) { auto prev = g_wins[h].parent; g_wins[h].parent = p; return prev; }
DWORD GetCurrentProcessId() { return 4242; }
using WINEVENTPROC = void (*)(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
HWINEVENTHOOK SetWinEventHook(DWORD, DWORD, HMODULE, WINEVENTPROC, DWORD, DWORD, DWORD) { return reinterpret_cast<HWINEVENTHOOK>(1); }
BOOL UnhookWinEvent(HWINEVENTHOOK) { return TRUE; }
UINT GetDpiForWindow(HWND) { return 96; }
namespace display::win {
struct ScreenWin {
  float GetScaleFactorForHWND(HWND h) { return GetDpiForWindow(h) / 96.0f; }
  gfx::Rect DIPToClientRect(HWND, const gfx::Rect& rect) { return rect; }
};
ScreenWin* GetScreenWin() { static ScreenWin s; return &s; }
}  // namespace display::win
void SetLastError(int) {}
int GetLastError() { return 0; }
BOOL SetWindowSubclass(HWND, void*, UINT_PTR, uintptr_t) { return TRUE; }
BOOL RemoveWindowSubclass(HWND, void*, UINT_PTR) { return TRUE; }
static void* ZanInvarShortcutSubclassProc = nullptr;
constexpr UINT_PTR kZanInvarShortcutSubclassId = 1;
std::map<uintptr_t, int>& ForwardedChildKeys() { static std::map<uintptr_t, int> m; return m; }

int SetWindowRgn(HWND h, HRGN r, BOOL) {
  if (!IsWindow(h)) return 0;
  g_wins[h].has_rgn = (r != nullptr);
  if (r) delete r;
  return 1;
}

BOOL ShowWindow(HWND h, int cmd) {
  if (!IsWindow(h)) return FALSE;
  if (cmd == SW_HIDE) {
    g_events.push_back("hide");
    if (g_on_show_hide) {
      auto cb = std::move(g_on_show_hide);
      g_on_show_hide = nullptr;
      cb(h);
    }
  }
  if (!IsWindow(h)) return FALSE;
  g_wins[h].visible = (cmd != SW_HIDE);
  return TRUE;
}

BOOL SetWindowPos(HWND h, HWND after, int x, int y, int w, int ht, UINT flags) {
  ++g_set_window_pos_calls;
  if (!IsWindow(h)) return FALSE;
  if (flags & SWP_SHOWWINDOW) {
    g_events.push_back("show");
  } else if (!(flags & SWP_NOMOVE) || !(flags & SWP_NOSIZE)) {
    g_events.push_back(g_wins[h].visible ? "move" : "size_hidden");
  }
  if (g_on_set_window_pos) {
    auto cb = std::move(g_on_set_window_pos);
    g_on_set_window_pos = nullptr;
    cb(h, flags);
  }
  if (!IsWindow(h)) return FALSE;
  if (!(flags & SWP_NOMOVE)) { g_wins[h].x = x; g_wins[h].y = y; }
  if (!(flags & SWP_NOSIZE)) { g_wins[h].w = w; g_wins[h].h = ht; }
  if (flags & SWP_SHOWWINDOW) g_wins[h].visible = true;
  if (!(flags & SWP_NOZORDER) && after == HWND_TOP) g_wins[h].raise_count++;
  return TRUE;
}

namespace zan {
class WinNativeSurfaceHandle {
 public:
  static WinNativeSurfaceHandle FromRaw(void* raw) { return WinNativeSurfaceHandle(raw); }
  bool is_null() const { return raw_ == nullptr; }
  bool is_remote() const { return false; }
  int32_t remote_surface_id() const { return 0; }
  void* local_raw_handle() const { return raw_; }
  HWND local_hwnd() const { return static_cast<HWND>(raw_); }
 private:
  explicit WinNativeSurfaceHandle(void* raw) : raw_(raw) {}
  void* raw_ = nullptr;
};
inline bool IsWinRemoteNativeHandle(const void*) { return false; }
inline int32_t WinRemoteSurfaceIdFromHandle(const void*) { return 0; }
inline bool AttachWinRemoteSurfaceView(views::NativeViewHost*, int32_t, bool) { return false; }
inline void SyncWinRemoteSurfaceBounds(views::NativeViewHost*, int32_t) {}
inline void DetachWinRemoteSurfaceView(views::NativeViewHost*, int32_t) {}
inline void SetWinRemoteBlurCallback(int32_t, base::RepeatingClosure) {}
inline void SetWinRemoteTopResizePassthroughDip(int32_t, int) {}
inline void SetWinRemotePopupShortcutTarget(int32_t, base::RepeatingCallback<void*()>) {}
inline bool IsWinRemoteSurfaceVisible(views::NativeViewHost*, int32_t) { return false; }
inline void SyncRemoteLayer(auto...) {}
inline void SyncRemoteSidebarLayer(auto...) {}
struct WinFlyoutPresentProbeState {
  bool host_drawn_and_non_empty = false;
  bool parent_visible_and_not_iconic = false;
  bool child_currently_visible = false;
  bool hwnd_sync_in_flight = false;
};
void NotifyMemberWindowRaisedPlatform(void* host_hwnd_ptr);
namespace {
bool IsHostFlushToVisualRightEdge(views::NativeViewHost*) {
  return base::i18n::IsRTL();
}
''' + rgn_part + '\n' + pos_part + sync_decl + detach + r'''

struct ZanWinVsyncPump {
  int kicks = 0;
  static ZanWinVsyncPump* Get() { static ZanWinVsyncPump p; return &p; }
  void Kick(uint64_t) { ++kicks; }
  void RegisterSurface(uint64_t, views::Widget*) {}
  void UnregisterSurface(uint64_t) {}
};
struct ZanShellView {
  struct Sidebar {
    std::function<void()> snapshot;
    void PushSnapshotToEmptyNtp() { if (snapshot) snapshot(); }
  } sidebar;
  Sidebar* invar_sidebar_ = &sidebar;
  std::function<void()> sync;
  void SyncWinFlyoutTextureHost() { sync(); }
  bool IsRightSideActive() const { return false; }
  bool using_tex = false;
  bool IsUsingTextureHost() const { return using_tex; }
};
struct ZanInvarLoader {
  bool loaded = true;
  bool text_support = true;
  bool HasTextureTextInputSupport() const { return text_support; }
  HWND view = nullptr;
  bool export_present_now = true;
  bool export_present_now_ex = false;
  bool export_clear_visual = false;
  bool export_set_bounds = true;
  int present_now_calls = 0;
  int present_now_ex_calls = 0;
  uint32_t last_present_now_ex_flags = 0;
  int clear_visual_calls = 0;
  int set_bounds_calls = 0;
  int32_t last_set_bounds_sid = 0;
  int32_t last_set_bounds_x = 0;
  int32_t last_set_bounds_y = 0;
  int32_t last_set_bounds_w = 0;
  int32_t last_set_bounds_h = 0;
  int32_t clear_visual_rc = 1;
  int32_t present_now_rc = 1;
  int32_t set_bounds_rc = 1;
  std::function<void(int32_t)> on_present_now;
  std::function<void(int32_t, int32_t, int32_t, int32_t, int32_t)> on_set_bounds;

  static ZanInvarLoader* ForSidebar() { return Get(); }
  static ZanInvarLoader* ForSurface(const char*) { return Get(); }
  static ZanInvarLoader* RemoteIfLoaded() { return nullptr; }
  static ZanInvarLoader* Get() { static ZanInvarLoader l; return &l; }
  bool is_loaded() const { return loaded; }
  bool EnsureLoaded() const { return loaded; }
  bool HasCapability(uint32_t cap) const { return cap == ZAN_INVAR_CAP_EMPTY_NTP; }
  zan_invar_attach_fn attach() const {
    return [](const char*, uint32_t, int32_t, const ZanInvarHostVtable*, void*) { return 2; };
  }
  zan_invar_detach_fn detach() const { return [](int32_t) {}; }
  zan_invar_push_snapshot_fn push_snapshot() const {
    return [](int32_t, const char*, uint32_t) {};
  }
  static void* NativeViewImpl(int32_t) { return Get()->view; }
  static int32_t PresentNowImpl(int32_t sid) {
    auto* self = Get();
    ++self->present_now_calls;
    g_events.push_back("present_now");
    if (self->on_present_now) {
      auto cb = std::move(self->on_present_now);
      self->on_present_now = nullptr;
      cb(sid);
    }
    return self->present_now_rc;
  }
  static int32_t PresentNowExImpl(int32_t sid, uint32_t flags) {
    auto* self = Get();
    ++self->present_now_ex_calls;
    self->last_present_now_ex_flags = flags;
    g_events.push_back("present_now_ex");
    if (self->on_present_now) {
      auto cb = std::move(self->on_present_now);
      self->on_present_now = nullptr;
      cb(sid);
    }
    return self->present_now_rc;
  }
  static int32_t ClearVisualImpl(int32_t) {
    auto* self = Get();
    ++self->clear_visual_calls;
    g_events.push_back("clear_visual");
    return self->clear_visual_rc;
  }
  static int32_t SetBoundsImpl(int32_t sid, int32_t x, int32_t y, int32_t w, int32_t h) {
    auto* self = Get();
    ++self->set_bounds_calls;
    self->last_set_bounds_sid = sid;
    self->last_set_bounds_x = x;
    self->last_set_bounds_y = y;
    self->last_set_bounds_w = w;
    self->last_set_bounds_h = h;
    g_events.push_back("set_bounds");
    if (self->on_set_bounds) {
      auto cb = std::move(self->on_set_bounds);
      self->on_set_bounds = nullptr;
      cb(sid, x, y, w, h);
    }
    if (self->set_bounds_rc != 0 && self->view && IsWindow(self->view)) {
      g_wins[self->view].x = x;
      g_wins[self->view].y = y;
      g_wins[self->view].w = w;
      g_wins[self->view].h = h;
    }
    return self->set_bounds_rc;
  }
  zan_invar_native_view_fn native_view() const { return &NativeViewImpl; }
  zan_invar_present_now_fn present_now() const {
    return export_present_now ? &PresentNowImpl : nullptr;
  }
  zan_invar_present_now_ex_fn present_now_ex() const {
    return export_present_now_ex ? &PresentNowExImpl : nullptr;
  }
  zan_invar_clear_visual_fn clear_visual() const {
    return export_clear_visual ? &ClearVisualImpl : nullptr;
  }
  zan_invar_set_bounds_fn set_bounds() const {
    return export_set_bounds ? &SetBoundsImpl : nullptr;
  }
};

struct ZanInvarSidebar {
  ZanShellView* shell_view_ = nullptr;
  views::NativeViewHost* host_view_ = nullptr;
  int32_t surface_id_ = 1;
  bool composited_corners_ = true;
  std::optional<bool> composed_;
  bool in_composed_ = false;
  bool attached_to_host_view_ = true;
  bool in_flyout_present_now_ = false;
  bool legacy_snapshot_dirty_ = false;
  bool flyout_visual_cleared_ = false;
  bool flyout_active_ = true;
  int flyout_top_corner_radius_dip_ = 12;
  int flyout_bottom_corner_radius_dip_ = 12;
  int snapshot_pushes_ = 0;
  std::function<void()> on_push_snapshot_;
  ZanSnapshotGate snapshot_gate_;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};

  bool FlyoutActive() const { return flyout_active_; }
  static ZanInvarLoader* SurfaceLoader() { return ZanInvarLoader::ForSidebar(); }
  void PushSnapshot() {
    ++snapshot_pushes_;
    g_events.push_back("push_snapshot");
    if (on_push_snapshot_) {
      auto cb = std::move(on_push_snapshot_);
      on_push_snapshot_ = nullptr;
      cb();
    }
  }
  void NotifyDrmBoundsChanged() {}
  void OnHostBoundsChanged();
  void OnComposed(bool composed);
''' + sidebar_backdrop_probe(sidebar_src) + r'''
};

bool IsInvarUiEnabled() { return true; }
void SetEmptyNtpMountedForView(void*, bool) {}
void FocusInvarNativeViewPlatform(views::NativeViewHost* host, void* view) {
  assert(host->GetWidget()->IsActive() && IsWindowVisible(view));
  g_events.push_back("focus");
}
bool InvarNativeViewHasFocusPlatform(void*) { return false; }
struct CallbackListSubscriptionStub {};
template <class Fn>
CallbackListSubscriptionStub RegisterWinRemoteFallbackCallback(Fn) { return {}; }
struct ZanEmptyNtpController {
  ZanInvarLoader* owner_ = nullptr;
  CallbackListSubscriptionStub remote_fallback_sub_;
  bool remounting_after_fallback_ = false;
  bool fallback_had_focus_ = false;
  void OnWinRemoteFallback();
  struct Clip {
    gfx::Rect bounds;
    float radius = -1;
    bool fast = false;
    bool visible = true;
    Clip* layer() { return this; }
    void SetBoundsRect(gfx::Rect rect) { bounds = rect; }
    void SetVisible(bool value) { visible = value; }
    void SetRoundedCornerRadius(gfx::RoundedCornersF value) { radius = value.radius; }
    void SetIsFastRoundedCorner(bool value) { fast = value; }
  };
  struct Texture {
    gfx::Rect bounds;
    Clip container;
    Clip* parent() { return &container; }
    std::string snapshot;
    bool frame = false;
    int focus_count = 0;
    bool has_committed_frame() const { return frame; }
    void RequestFocus() { ++focus_count; }
    bool recovering = false;
    bool is_attached() const { return !recovering; }
    bool is_recovering() const { return recovering; }
    void SetBoundsRect(gfx::Rect rect) { bounds = rect; }
    void PushSnapshot(const std::string& json) { snapshot = json; }
  };
  std::unique_ptr<Texture> texture_view_;
  bool texture_fallback_ = false;
  bool IsShowing() const;
  bool IsShowingLegacyHwnd() const;
  bool FocusFromShortcut();
  void OnTextureHalted();
  void OnTextureFrameChanged();
  bool AttachTexture() {
    texture_view_ = std::make_unique<Texture>();
    SyncBounds();
    return true;
  }
  void RemoveTexture(bool) { texture_view_.reset(); }
  bool legacy_obstruction_active_ = false;
  void SyncLegacyHwndObstruction(bool active) { legacy_obstruction_active_ = active; }
  std::unique_ptr<views::NativeViewHost> host_;
  uintptr_t native_view_ = 0;
  int surface_id_ = -1;
  int focus_seq_ = 0;
  void* multi_contents_view_ = nullptr;
  bool pending_initial_focus_ = false;
  bool preparing_reveal_ = false;
  std::optional<base::DictValue> cached_snapshot_;
  struct Callback {
    std::function<void(bool)> fn;
    explicit operator bool() const { return !!fn; }
    void Run(bool mounted) const { auto cb = fn; cb(mounted); }
  } mount_changed_;
  static void OnInvokeThunk(void*, uint64_t, const char*, uint32_t, const char*, uint32_t) {}
  std::string last_pushed_;
  base::WeakPtrFactory<ZanEmptyNtpController> weak_factory_{this};
  base::WeakPtrFactory<ZanEmptyNtpController> alive_weak_{this};
  bool OwnsView() const;
  bool CanPushSnapshot() const;
  void SyncMount();
  bool Unmount(bool host_is_deleting = false);
  void PushCachedSnapshotLocked(bool force_push);
  void SyncBounds();
};

''' + ntp_methods + '\n' + on_bounds + '\n' + on_composed + r'''
}  // namespace zan

int Run() {
  using namespace zan;
  HWND parent = reinterpret_cast<HWND>(0x1000);
  HWND child = reinterpret_cast<HWND>(0x2001);
  g_wins[parent] = MockWin{true, nullptr, true, false, 0, 0, 1200, 800, false, 0};
  g_wins[child] = MockWin{true, parent, false, false, 0, 0, 0, 0, false, 0};
  views::Widget w{parent};
  views::NativeViewHost host{&w, false, gfx::Rect(0, 0, 0, 0)};
  ZanShellView shell;
  auto* loader = ZanInvarLoader::Get();
  loader->view = child;

  {
    ZanInvarSidebar first;
    assert(first.Translucent(true));
    first.OnComposed(false);
    assert(!first.Translucent(true));
    first.OnComposed(true);
    assert(first.Translucent(true) && !first.Translucent(false));
    first.OnComposed(false);
    assert(!first.Translucent(true));
  }

  auto sidebar = std::make_unique<ZanInvarSidebar>();
  sidebar->shell_view_ = &shell;
  sidebar->host_view_ = &host;

  // Establish initial hidden state.
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible && loader->present_now_calls == 0);

  // 1) First hidden -> visible hover flyout: dirty snapshot flushes BEFORE
  //    present_now, child is sized while still hidden via Invar `set_bounds`
  //    (zero direct `SetWindowPos` on `child` during prepare), present_now runs
  //    outside in_flight, THEN PositionChildHwnd shows & raises.
  g_events.clear();
  g_set_window_pos_calls = 0;
  sidebar->legacy_snapshot_dirty_ = true;
  host.drawn = true;
  host.bounds = gfx::Rect(4, 4, 232, 792);
  loader->on_present_now = [&](int32_t sid) {
    assert(sid == 1);
    assert(!g_wins[child].visible);
    assert(g_set_window_pos_calls == 0);
    assert(loader->set_bounds_calls == 1);
    assert(loader->last_set_bounds_sid == 1 && loader->last_set_bounds_x == 4 &&
           loader->last_set_bounds_y == 4 && loader->last_set_bounds_w == 232 &&
           loader->last_set_bounds_h == 792);
    assert(g_wins[child].w == 232 && g_wins[child].h == 792);
    auto it = ChildHwndStates().find(reinterpret_cast<uintptr_t>(child));
    assert(it == ChildHwndStates().end() || !it->second.in_flight);
  };
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 1);
  assert(g_wins[child].visible && g_wins[child].w == 232);
  assert(!sidebar->legacy_snapshot_dirty_);
  assert((g_events == std::vector<std::string>{"push_snapshot", "set_bounds", "present_now", "show"}));

  // 2) Already-visible flyout sliding across frames -> 0 extra present_now calls.
  host.bounds = gfx::Rect(10, 4, 232, 792);
  sidebar->OnHostBoundsChanged();
  host.bounds = gfx::Rect(20, 4, 232, 792);
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 1);

  // 3) Hide -> second reveal calls present_now again (total 2); OnComposed
  //    firing synchronously INSIDE present_now updates composed_ without
  //    prematurely showing, and outer OnHostBoundsChanged finishes show with
  //    coverage=true.
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  g_events.clear();
  host.drawn = true;
  host.bounds = gfx::Rect(4, 4, 232, 792);
  loader->on_present_now = [&](int32_t) {
    sidebar->OnComposed(true);
    // Must still be hidden mid-present_now!
    assert(!g_wins[child].visible);
    // Re-entrant OnHostBoundsChanged during present_now must also be skipped!
    sidebar->OnHostBoundsChanged();
    assert(!g_wins[child].visible);
    assert(loader->present_now_calls == 2);
  };
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 2);
  assert(sidebar->composed_ == true);
  assert(g_wins[child].visible);
  assert(ChildFlyoutRegions()[reinterpret_cast<uintptr_t>(child)].coverage == true);
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now", "show"}));

  // 4) OnComposed outside present_now never triggers present_now (even if
  //    child is hidden and SetWindowPos re-enters OnHostBoundsChanged).
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  host.drawn = true;
  g_on_set_window_pos = [&](HWND, UINT) {
    assert(sidebar->in_composed_);
    sidebar->OnHostBoundsChanged();
  };
  sidebar->OnComposed(false);
  assert(loader->present_now_calls == 2);
  assert(!sidebar->in_composed_);

  // 5) Re-entrant OnHostBoundsChanged during PositionChildHwnd ShowWindow(SW_HIDE)
  //    sees st.in_flight == true -> skips present_now and converges cleanly!
  host.drawn = false;
  g_on_show_hide = [&](HWND) {
    host.drawn = true;
    host.bounds = gfx::Rect(4, 4, 232, 792);
    sidebar->OnHostBoundsChanged();
  };
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 2);
  assert(g_wins[child].visible);

  // 6) Docked, texture host, minimized parent, and old DLL all skip present_now.
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  // Docked:
  sidebar->flyout_active_ = false;
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(g_wins[child].visible && loader->present_now_calls == 2);
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  sidebar->flyout_active_ = true;
  // Texture host:
  shell.using_tex = true;
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 2);
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  shell.using_tex = false;
  // Minimized parent:
  g_wins[parent].iconic = true;
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 2);
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  g_wins[parent].iconic = false;
  // Old DLL (present_now == nullptr):
  loader->export_present_now = false;
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(g_wins[child].visible && loader->present_now_calls == 2);
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  loader->export_present_now = true;

  // 7) PushSnapshot() re-entering OnHostBoundsChanged() must NOT re-enter
  //    present_now or prematurely show; outer OnHostBoundsChanged() still
  //    completes a single present_now and reveals cleanly.
  g_events.clear();
  sidebar->legacy_snapshot_dirty_ = true;
  sidebar->on_push_snapshot_ = [&]() {
    assert(sidebar->in_flyout_present_now_);
    sidebar->OnHostBoundsChanged();
    assert(!g_wins[child].visible);
    assert(loader->present_now_calls == 2);
  };
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 3);
  assert(g_wins[child].visible);
  assert(!sidebar->in_flyout_present_now_);
  assert((g_events == std::vector<std::string>{"push_snapshot", "set_bounds", "present_now", "show"}));

  // 8) Destroying ZanInvarSidebar synchronously inside PushSnapshot() returns
  //    cleanly with 0 present_now calls and zero UAF (ASan/UBSan).
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  sidebar->legacy_snapshot_dirty_ = true;
  sidebar->on_push_snapshot_ = [&]() {
    sidebar.reset();
  };
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(sidebar == nullptr && loader->present_now_calls == 3);

  // 9) Destroying ZanInvarSidebar synchronously inside PrepareHiddenFlyoutChildHwndPlatform
  //    (`set_bounds` invalidating child so Prepare returns false) exits cleanly
  //    with 0 extra present_now calls and zero UAF (ASan/UBSan).
  sidebar = std::make_unique<ZanInvarSidebar>();
  sidebar->shell_view_ = &shell;
  sidebar->host_view_ = &host;
  host.drawn = true;
  g_set_window_pos_calls = 0;
  loader->on_set_bounds = [&](int32_t sid, int32_t, int32_t, int32_t, int32_t) {
    assert(sid == 1);
    assert(g_set_window_pos_calls == 0);
    g_wins[child].valid = false;
    sidebar.reset();
  };
  sidebar->OnHostBoundsChanged();
  assert(sidebar == nullptr && loader->present_now_calls == 3);
  g_wins[child].valid = true;

  // 10) Destroying ZanInvarSidebar synchronously inside present_now returns
  //     cleanly with zero UAF (verified under ASan/UBSan).
  sidebar = std::make_unique<ZanInvarSidebar>();
  sidebar->shell_view_ = &shell;
  sidebar->host_view_ = &host;
  host.drawn = true;
  loader->on_present_now = [&](int32_t) {
    sidebar.reset();
  };
  sidebar->OnHostBoundsChanged();
  assert(sidebar == nullptr && loader->present_now_calls == 4);

  // 11) When present_now_ex and clear_visual are exported and flyout_visual_cleared_
  //     is true (e.g. fresh surface or cleared on prior hide): flyout reveal uses
  //     present_now_ex(sid, ZAN_INVAR_PRESENT_NO_DWM_FLUSH) and resets the flag;
  //     subsequent flyout hide calls clear_visual(sid) and arms the flag again.
  sidebar = std::make_unique<ZanInvarSidebar>();
  sidebar->shell_view_ = &shell;
  sidebar->host_view_ = &host;
  sidebar->flyout_visual_cleared_ = true;
  loader->export_present_now_ex = true;
  loader->export_clear_visual = true;
  loader->clear_visual_rc = 1;
  loader->present_now_calls = 0;
  loader->present_now_ex_calls = 0;
  loader->clear_visual_calls = 0;
  g_wins[child].visible = false;
  g_events.clear();
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_ex_calls == 1 && loader->present_now_calls == 0);
  assert(loader->last_present_now_ex_flags == ZAN_INVAR_PRESENT_NO_DWM_FLUSH);
  assert(!sidebar->flyout_visual_cleared_);
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now_ex", "show"}));
  assert(g_wins[child].visible);
  g_events.clear();
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  assert(loader->clear_visual_calls == 1 && sidebar->flyout_visual_cleared_);
  assert((g_events == std::vector<std::string>{"hide", "clear_visual"}));

  // 12) If clear_visual() returns 0 (e.g. INVAR_NO_DCOMP=1), flyout_visual_cleared_
  //     becomes false and the next reveal falls back to legacy present_now().
  g_events.clear();
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_ex_calls == 2 && g_wins[child].visible);
  loader->clear_visual_rc = 0;
  g_events.clear();
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  assert(loader->clear_visual_calls == 2 && !sidebar->flyout_visual_cleared_);
  g_events.clear();
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(loader->present_now_calls == 1 && loader->present_now_ex_calls == 2);
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now", "show"}));
  assert(g_wins[child].visible);
  loader->clear_visual_rc = 1;

  // 13) Docked-mode hide (flyout_active_ == false) must NOT call clear_visual()
  //     and keeps flyout_visual_cleared_ == false.
  sidebar->flyout_active_ = false;
  g_events.clear();
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  assert(loader->clear_visual_calls == 2 && !sidebar->flyout_visual_cleared_);
  sidebar->flyout_active_ = true;

  // 14) Re-entrant show during hide (post_probe.child_currently_visible == true)
  //     must NOT call clear_visual() and must force flyout_visual_cleared_ = false.
  host.drawn = true;
  sidebar->OnHostBoundsChanged();
  assert(g_wins[child].visible);
  g_events.clear();
  g_on_show_hide = [&](HWND h) {
    if (h == child) {
      host.drawn = true;
      sidebar->OnHostBoundsChanged();
    }
  };
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  g_on_show_hide = nullptr;
  assert(g_wins[child].visible);
  assert(loader->clear_visual_calls == 2 && !sidebar->flyout_visual_cleared_);

  // 15) Legacy DLL fallback (`set_bounds == nullptr`): pre-show prepare falls
  //     back cleanly to direct `SetWindowPos` without regression.
  host.drawn = false;
  sidebar->OnHostBoundsChanged();
  assert(!g_wins[child].visible);
  loader->export_set_bounds = false;
  loader->export_present_now_ex = false;
  loader->export_clear_visual = false;
  const int set_bounds_before_legacy = loader->set_bounds_calls;
  const int present_now_before_legacy = loader->present_now_calls;
  g_events.clear();
  host.drawn = true;
  host.bounds = gfx::Rect(4, 4, 232, 792);
  sidebar->OnHostBoundsChanged();
  assert(loader->set_bounds_calls == set_bounds_before_legacy);
  assert(loader->present_now_calls == present_now_before_legacy + 1);
  assert(g_wins[child].visible && g_wins[child].w == 232 && g_wins[child].h == 792);
  assert((g_events == std::vector<std::string>{"size_hidden", "present_now", "show"}));
  loader->export_set_bounds = true;

  // Empty page: wait for data and final dimensions before the very first show.
  HWND page = reinterpret_cast<HWND>(0x4001);
  g_wins[page] = MockWin{true, HWND_MESSAGE, false, false, 0, 0, 0, 0, false, 0};
  loader->view = page;
  loader->export_present_now_ex = true;
  auto ntp = std::make_unique<ZanEmptyNtpController>();
  base::WeakPtrFactory<ZanShellView> weak_shell(&shell);
  auto on_mount = ''' + mount_callback + r''';
  std::vector<bool> mounts;
  shell.sync = [&] {
    // Run through the shell callback with no intervening layout.
    assert((ntp->surface_id_ > 0) == (ntp->native_view_ != 0));
    mounts.push_back(ntp->OwnsView());
  };
  ntp->mount_changed_.fn = [&](bool mounted) {
    on_mount(weak_shell.GetWeakPtr(), mounted);
  };
  auto snapshot = [&] {
    ntp->cached_snapshot_.emplace();
    ntp->PushCachedSnapshotLocked(false);
  };
  shell.sidebar.snapshot = snapshot;
  ntp->host_ = std::make_unique<views::NativeViewHost>();
  ntp->host_->widget = &w;
  ntp->host_->id = kZanEmptyNtpHostViewId;
  g_events.clear();
  ntp->SyncMount();
  assert(ntp->texture_view_ && !ntp->native_view_ && ntp->OwnsView());
  assert(ntp->texture_view_->snapshot == "{}" && !ntp->legacy_obstruction_active_);
  auto* texture = ntp->texture_view_.get();
  auto* clip = texture->parent();
  auto check_clip = [&](int h, int radius) {
    ntp->host_->bounds = gfx::Rect(8, 8, 900, h);
    ntp->SyncBounds();
    assert(texture == ntp->texture_view_.get() && g_events.empty());
    assert(clip->bounds.y() == 0 && clip->bounds.height() == h);
    assert(clip->bounds.width() == 900 && clip->visible == (h > 0));
    assert(clip->radius == radius && clip->fast == (radius > 0));
    assert(texture->bounds.width() == 900 && texture->bounds.height() == h);
    assert(texture->bounds.y() == 0 && texture->bounds.x() == 0);
  };
  check_clip(600, 10);
  check_clip(24, 10);
  w.fullscreen = true;
  check_clip(600, 0);
  w.fullscreen = false;
  check_clip(600, 10);
  assert(!ntp->IsShowingLegacyHwnd() && ntp->FocusFromShortcut());
  assert(ntp->focus_seq_ == 1 && ntp->pending_initial_focus_);
  ntp->OnTextureFrameChanged();
  assert(ntp->texture_view_->focus_count == 0);
  ntp->texture_view_->frame = true;
  ntp->OnTextureFrameChanged();
  ntp->OnTextureFrameChanged();
  assert(ntp->texture_view_->focus_count == 1 && !ntp->pending_initial_focus_);
  ntp->texture_view_->recovering = true;
  ntp->texture_view_->snapshot.clear();
  ntp->SyncMount();
  ntp->PushCachedSnapshotLocked(true);
  assert(!ntp->OwnsView() && ntp->texture_view_->snapshot == "{}");
  ntp->OnTextureHalted();
  assert(!ntp->texture_view_ && ntp->texture_fallback_ &&
         ntp->IsShowingLegacyHwnd() && ntp->legacy_obstruction_active_);
  assert((mounts == std::vector<bool>{true, false, true}));
  ntp->OnTextureFrameChanged();
  ntp->Unmount();
  assert(!ntp->IsShowingLegacyHwnd() && !ntp->legacy_obstruction_active_);
  mounts.clear();
  g_events.clear();
  ntp->texture_fallback_ = false;
  ntp->host_->bounds = gfx::Rect();
  loader->text_support = false;
  ntp->SyncMount();  // snapshot now, bounds later
  // No previous placement and empty bounds select kHide, never show/focus.
  assert(g_events == std::vector<std::string>{"hide"});
  assert(!g_wins[page].visible && ntp->pending_initial_focus_);
  assert(mounts == std::vector<bool>{true});
  loader->on_set_bounds = [&](int32_t, int32_t, int32_t, int32_t, int32_t) {
    ntp->SyncBounds();
    assert(g_events == std::vector<std::string>{"set_bounds"});
  };
  loader->on_present_now = [&](int32_t) {
    ntp->SyncBounds();
    assert(!g_wins[page].visible);
    assert((g_events == std::vector<std::string>{"set_bounds", "present_now_ex"}));
  };
  ntp->host_->bounds = gfx::Rect(8, 8, 900, 600);
  g_events.clear();
  ntp->SyncBounds();
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now_ex", "show", "focus"}));
  assert(loader->last_present_now_ex_flags == ZAN_INVAR_PRESENT_NO_DWM_FLUSH);
  assert(g_wins[page].visible && g_wins[page].has_rgn && g_wins[page].w == 900);
  g_events.clear();
  ntp->SyncBounds();
  assert(g_events.empty());
  const auto page_key = reinterpret_cast<uintptr_t>(page);
  // The empty page is a card: its windowed child is cut to the card's corners.
  assert(ChildFlyoutRegions().at(page_key).top_radius_px > 0);
  assert(ChildFlyoutRegions().at(page_key).bottom_radius_px ==
         ChildFlyoutRegions().at(page_key).top_radius_px);
  w.fullscreen = true;
  ntp->SyncBounds();
  assert(!g_wins[page].has_rgn && !ChildFlyoutRegions().contains(page_key));
  w.fullscreen = false;
  ntp->SyncBounds();
  assert(g_wins[page].has_rgn && g_wins[page].y == 8 && g_wins[page].h == 600);
  ntp->host_->drawn = false;
  ntp->SyncMount();  // Unmount must synchronously notify the shell after clearing IDs.
  assert(!g_wins[page].visible && (mounts == std::vector<bool>{true, false}));
  ntp->Unmount();
  assert(mounts.size() == 2);
  assert(!g_wins[page].has_rgn && !ChildFlyoutRegions().contains(page_key));

  ntp->host_->drawn = true;
  shell.sidebar.snapshot = nullptr;  // bounds now, snapshot later
  g_events.clear();
  ntp->SyncMount();
  ntp->SyncBounds();
  assert(g_events.empty() && ntp->pending_initial_focus_);
  snapshot();
  ntp->SyncBounds();
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now_ex", "show", "focus"}));
  ntp->Unmount();
  assert((mounts == std::vector<bool>{true, false, true, false}));

  // An inactive widget must not steal focus on a later resize.
  ntp->SyncMount();
  w.active = false;
  g_events.clear();
  snapshot();
  w.active = true;
  ntp->SyncBounds();
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now_ex", "show"}));
  ntp->Unmount(true);
  assert(mounts.size() == 5);  // no notification while host is deleting

  // A nested Unmount invalidates the caller. Its next mount must still work.
  ntp->SyncMount();
  loader->on_present_now = [&](int32_t) { ntp->Unmount(); };
  g_events.clear();
  snapshot();
  assert(!g_wins[page].visible && !ntp->preparing_reveal_ && !ntp->pending_initial_focus_);
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now_ex", "hide"}));
  ntp->SyncMount();
  loader->on_present_now = [&](int32_t) { ntp.reset(); };
  g_events.clear();
  snapshot();
  assert(!ntp && !g_wins[page].visible);
  assert((g_events == std::vector<std::string>{"set_bounds", "present_now_ex"}));
  return 0;
}
}  // namespace present
#undef BUILDFLAG
#undef BUILDFLAG_IS_WIN
#undef CALLBACK
#undef CHROME_BROWSER_UI_ZAN_ZAN_WIN_FLYOUT_REGION_H_
'''
    return probe


def run_flyout_passive_focus_probe(td: pathlib.Path) -> None:
    """Compile and execute the real production `ZanShellView` Windows flyout
    passive-focus methods (`ShouldKeepFlyoutOpenForFocus`,
    `CancelFlyoutPassiveFocusRelease`, `ReleaseFlyoutPassiveFocus`,
    `CompleteReleaseFlyoutPassiveFocus`) directly from `zan_shell_view.cc`
    together with `zan_win_layout_policy.h`."""
    shell_src = (
        ROOT / "engine" / "overlay" / "chrome" / "browser" / "ui" / "zan"
        / "zan_shell_view.cc"
    ).read_text(encoding="utf-8")
    methods = upto(
        shell_src,
        "bool ZanShellView::ShouldKeepFlyoutOpenForFocus(",
        "\nBEGIN_METADATA(ZanShellView)",
    )
    probe = r'''
#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#define BUILDFLAG(X) BUILDFLAG_##X
#define BUILDFLAG_IS_WIN 1
#define FROM_HERE 0

namespace ui {
enum TextInputType {
  TEXT_INPUT_TYPE_NONE = 0,
  TEXT_INPUT_TYPE_TEXT = 1,
};
}  // namespace ui

namespace base {
struct TaskQueue {
  std::vector<std::function<void()>> tasks;
  void PostTask(int, std::function<void()> cb) { tasks.push_back(std::move(cb)); }
  void RunAll() {
    while (!tasks.empty()) {
      auto next = std::move(tasks);
      tasks.clear();
      for (auto& fn : next) fn();
    }
  }
};

struct SingleThreadTaskRunner {
  static TaskQueue* GetCurrentDefault() {
    static TaskQueue q;
    return &q;
  }
};

template <class T>
struct WeakPtr {
  std::shared_ptr<bool> alive;
  T* ptr = nullptr;
  explicit operator bool() const { return alive && *alive && ptr != nullptr; }
  T* get() const { return (*this) ? ptr : nullptr; }
};

template <class T>
struct WeakPtrFactory {
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  T* ptr = nullptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() const { return WeakPtr<T>{alive, ptr}; }
};

template <class C, class... Args>
std::function<void()> BindOnce(void (C::*fn)(Args...), WeakPtr<C> self, Args... args) {
  return [fn, self, args...]() {
    if (self) (self.get()->*fn)(args...);
  };
}
}  // namespace base

namespace content {
struct WebContents {
  int focus_calls = 0;
  void Focus() { ++focus_calls; }
};
}  // namespace content

struct TabStripModel {
  content::WebContents* active = nullptr;
  content::WebContents* GetActiveWebContents() const { return active; }
};

struct BrowserWindowInterface {
  TabStripModel model;
  TabStripModel* GetTabStripModel() { return &model; }
};

namespace views {
struct View {
  bool focused = false;
  bool HasFocus() const { return focused; }
};

struct FocusManager {
  const View* focused = nullptr;
  int clear_calls = 0;
  std::function<void()> on_clear;
  const View* GetFocusedView() const { return focused; }
  void ClearFocus() {
    ++clear_calls;
    focused = nullptr;
    if (on_clear) on_clear();
  }
};

struct Widget {
  bool closed = false;
  bool active = true;
  bool fullscreen = false;
  bool IsClosed() const { return closed; }
  bool IsActive() const { return active; }
  bool IsFullscreen() const { return fullscreen; }
};

struct EventMonitor {};
}  // namespace views

namespace zan {
struct StateController {
  bool collapsed = true;
  bool IsCollapsed() const { return collapsed; }
};

struct ZanInvarTextureViewWin : views::View {
  ui::TextInputType text_input_type = ui::TEXT_INPUT_TYPE_NONE;
  bool composition = false;
  ui::TextInputType GetTextInputType() const { return text_input_type; }
  bool HasCompositionText() const { return composition; }
};

struct ZanOverlayWidget {
  bool showing = false;
  bool sidebar_popup = false;
  bool active = false;
  int dismiss_calls = 0;
  bool IsShowing() const { return showing; }
  bool HasOpenSidebarPopup() const { return sidebar_popup; }
  bool HasPendingOrPresentedSidebarPopup() const { return sidebar_popup; }
  bool IsActive() const { return active; }
  void DismissPopup() {
    ++dismiss_calls;
    sidebar_popup = false;
  }
};

struct ZanRemoteInputViewWin : views::View {
  ui::TextInputType text_input_type = ui::TEXT_INPUT_TYPE_NONE;
  bool composition = false;
  ui::TextInputType GetTextInputType() const { return text_input_type; }
  bool HasCompositionText() const { return composition; }
};

static const ZanRemoteInputViewWin* g_remote_input_view = nullptr;
bool IsWinRemoteInputView(const views::View* v) {
  return v != nullptr && v == g_remote_input_view;
}
bool WinRemoteInputViewHasActiveTextInput(const views::View* v) {
  return IsWinRemoteInputView(v) &&
         (g_remote_input_view->GetTextInputType() != ui::TEXT_INPUT_TYPE_NONE ||
          g_remote_input_view->HasCompositionText());
}
static std::vector<views::Widget*> g_reclaimed_widgets;
static bool g_reclaim_succeeds = true;
bool ReclaimBrowserHostFocusPlatform(views::Widget* w) {
  g_reclaimed_widgets.push_back(w);
  return g_reclaim_succeeds && w != nullptr;
}

struct ZanWindowGroup {
  BrowserWindowInterface* active = nullptr;
  views::Widget* active_widget = nullptr;
  BrowserWindowInterface* active_member() const { return active; }
  views::Widget* GetActiveMemberWidget() const { return active_widget; }
};

struct ZanWindowGroupManager {
  static ZanWindowGroupManager* instance;
  ZanWindowGroup* group = nullptr;
  static ZanWindowGroupManager* GetInstance() { return instance; }
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface*) const { return group; }
};
ZanWindowGroupManager* ZanWindowGroupManager::instance = nullptr;

class ZanShellView {
 public:
  bool ShouldKeepFlyoutOpenForFocus(const views::View* focused_view) const;
  bool HasOpenSidebarTransientPopover() const;
  bool HasDismissableSidebarTransientPopover() const;
  void CancelFlyoutPassiveFocusRelease();
  void ScheduleDismissSidebarTransientPopovers();
  void CompleteDismissSidebarTransientPopovers(uint64_t generation);
  void ReleaseFlyoutPassiveFocus();
  void CompleteReleaseFlyoutPassiveFocus(uint64_t generation);
  void DismissSidebarTransientPopovers() {
    ++dismiss_calls;
    sidebar_transient_open_ = false;
    sidebar_press_monitor_.reset();
    if (overlay_) overlay_->DismissPopup();
    if (on_dismiss) on_dismiss();
  }

  views::Widget* GetWidget() const { return widget_; }
  views::FocusManager* GetFocusManager() const { return focus_; }
  bool Contains(const views::View* v) const {
    return v && (v == invar_texture_view_ || v == g_remote_input_view);
  }

  views::Widget* widget_ = nullptr;
  views::FocusManager* focus_ = nullptr;
  StateController* state_controller_ = nullptr;
  BrowserWindowInterface* browser_ = nullptr;
  ZanInvarTextureViewWin* invar_texture_view_ = nullptr;
  std::unique_ptr<views::EventMonitor> sidebar_press_monitor_;
  std::unique_ptr<ZanOverlayWidget> overlay_;
  bool sidebar_transient_open_ = false;
  uint64_t flyout_focus_release_gen_ = 0;
  int dismiss_calls = 0;
  std::function<void()> on_dismiss;
  base::WeakPtrFactory<ZanShellView> weak_factory_{this};
};

''' + methods + r'''

}  // namespace zan

int main() {
  using namespace zan;
  auto* queue = base::SingleThreadTaskRunner::GetCurrentDefault();

  // 1) Passive click focus: async release clears focus and focuses active
  //    webpage (or active ZanWindowGroup member).
  {
    views::Widget widget;
    views::FocusManager focus;
    StateController state;
    BrowserWindowInterface host_browser;
    BrowserWindowInterface member_browser;
    content::WebContents host_wc;
    content::WebContents member_wc;
    host_browser.model.active = &host_wc;
    member_browser.model.active = &member_wc;
    ZanInvarTextureViewWin tex;
    tex.focused = true;
    focus.focused = &tex;
    focus.on_clear = [&] { tex.focused = false; };

    ZanShellView shell;
    shell.widget_ = &widget;
    shell.focus_ = &focus;
    shell.state_controller_ = &state;
    shell.browser_ = &host_browser;
    shell.invar_texture_view_ = &tex;

    assert(!shell.ShouldKeepFlyoutOpenForFocus(&tex));
    shell.ReleaseFlyoutPassiveFocus();
    // Must be async (does not run ClearFocus synchronously inside AnimateExpandOnHover).
    assert(focus.clear_calls == 0 && host_wc.focus_calls == 0 && queue->tasks.size() == 1);
    queue->RunAll();
    assert(focus.clear_calls == 1 && host_wc.focus_calls == 1 && member_wc.focus_calls == 0);

    // Grouped window: routes focus to active member's WebContents.
    ZanWindowGroup group{&member_browser};
    ZanWindowGroupManager mgr{&group};
    ZanWindowGroupManager::instance = &mgr;
    tex.focused = true;
    focus.focused = &tex;
    shell.ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 2 && host_wc.focus_calls == 1 && member_wc.focus_calls == 1);
    ZanWindowGroupManager::instance = nullptr;
  }

  // 2) Transient menu (Alt+F / F10 Zan Menu inline or popup overlay) and
  //    active text edit / IME composition keep flyout open and do not release.
  {
    views::Widget widget;
    views::FocusManager focus;
    StateController state;
    BrowserWindowInterface browser;
    content::WebContents wc;
    browser.model.active = &wc;
    ZanInvarTextureViewWin tex;
    tex.focused = true;
    focus.focused = &tex;

    ZanShellView shell;
    shell.widget_ = &widget;
    shell.focus_ = &focus;
    shell.state_controller_ = &state;
    shell.browser_ = &browser;
    shell.invar_texture_view_ = &tex;
    shell.overlay_ = std::make_unique<ZanOverlayWidget>();

    // Inline transient menu via SetSidebarTransientOpen(true) flag.
    shell.sidebar_transient_open_ = true;
    assert(shell.HasOpenSidebarTransientPopover());
    assert(shell.ShouldKeepFlyoutOpenForFocus(&tex));
    shell.ReleaseFlyoutPassiveFocus();
    assert(queue->tasks.empty());
    shell.sidebar_transient_open_ = false;
    assert(!shell.HasOpenSidebarTransientPopover());

    // Inline transient menu via active EventMonitor.
    shell.sidebar_press_monitor_ = std::make_unique<views::EventMonitor>();
    assert(shell.HasOpenSidebarTransientPopover());
    assert(shell.ShouldKeepFlyoutOpenForFocus(&tex));
    shell.sidebar_press_monitor_.reset();
    assert(!shell.HasOpenSidebarTransientPopover());

    // Non-activating popup menu overlay keeps focus open, without triggering
    // sidebar-scoped transient popover keep-open when collapsed.
    shell.overlay_->showing = true;
    assert(!shell.HasOpenSidebarTransientPopover());
    assert(shell.ShouldKeepFlyoutOpenForFocus(&tex));
    shell.overlay_->showing = false;

    // Sidebar-owned host popup DOES keep flyout open independent of focus.
    shell.overlay_->sidebar_popup = true;
    assert(shell.HasOpenSidebarTransientPopover());
    assert(shell.ShouldKeepFlyoutOpenForFocus(&tex));
    shell.overlay_->sidebar_popup = false;
    assert(!shell.HasOpenSidebarTransientPopover());

    // Active text edit & IME composition.
    tex.text_input_type = ui::TEXT_INPUT_TYPE_TEXT;
    assert(shell.ShouldKeepFlyoutOpenForFocus(&tex));
    tex.text_input_type = ui::TEXT_INPUT_TYPE_NONE;
    tex.composition = true;
    assert(shell.ShouldKeepFlyoutOpenForFocus(&tex));
    tex.composition = false;

    // Once transient/text ends, passive focus retracts normally.
    assert(!shell.ShouldKeepFlyoutOpenForFocus(&tex));
    shell.ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 1 && wc.focus_calls == 1);
  }

  // 3) Re-entrant ClearFocus() side effects:
  //    a) Callback moves focus to another control -> must NOT steal focus to webpage.
  //    b) Callback closes or deactivates widget -> must NOT focus webpage.
  //    c) Callback destroys ZanShellView -> WeakPtr catches destruction, 0 UAF.
  {
    views::Widget widget;
    views::FocusManager focus;
    StateController state;
    BrowserWindowInterface browser;
    content::WebContents wc;
    browser.model.active = &wc;
    ZanInvarTextureViewWin tex;
    views::View other_control;
    tex.focused = true;
    focus.focused = &tex;

    auto shell = std::make_unique<ZanShellView>();
    shell->widget_ = &widget;
    shell->focus_ = &focus;
    shell->state_controller_ = &state;
    shell->browser_ = &browser;
    shell->invar_texture_view_ = &tex;

    // (a) OnBlur moves focus to another control.
    focus.on_clear = [&] {
      tex.focused = false;
      focus.focused = &other_control;
    };
    shell->ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 1 && focus.focused == &other_control && wc.focus_calls == 0);

    // (b) OnBlur deactivates or closes widget.
    tex.focused = true;
    focus.focused = &tex;
    focus.on_clear = [&] {
      tex.focused = false;
      widget.active = false;
    };
    shell->ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 2 && wc.focus_calls == 0);

    widget.active = true;
    tex.focused = true;
    focus.focused = &tex;
    focus.on_clear = [&] {
      tex.focused = false;
      widget.closed = true;
    };
    shell->ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 3 && wc.focus_calls == 0);

    // (c) OnBlur destroys ZanShellView synchronously inside ClearFocus().
    widget.closed = false;
    tex.focused = true;
    focus.focused = &tex;
    focus.on_clear = [&] {
      tex.focused = false;
      shell.reset();
    };
    shell->ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(!shell && focus.clear_calls == 4 && wc.focus_calls == 0);
  }

  // 4) Stale async release cancellation:
  //    a) Re-expanding calls CancelFlyoutPassiveFocusRelease -> stale task no-ops.
  //    b) Pinning in windowed mode (collapsed=false, fullscreen=false) -> no-ops.
  //    c) Fullscreen flyout (collapsed=false, fullscreen=true) -> still releases.
  {
    views::Widget widget;
    views::FocusManager focus;
    StateController state;
    BrowserWindowInterface browser;
    content::WebContents wc;
    browser.model.active = &wc;
    ZanInvarTextureViewWin tex;
    tex.focused = true;
    focus.focused = &tex;
    focus.on_clear = [&] { tex.focused = false; };

    ZanShellView shell;
    shell.widget_ = &widget;
    shell.focus_ = &focus;
    shell.state_controller_ = &state;
    shell.browser_ = &browser;
    shell.invar_texture_view_ = &tex;

    // (a) Re-expand cancels stale generation.
    shell.ReleaseFlyoutPassiveFocus();
    shell.CancelFlyoutPassiveFocusRelease();
    queue->RunAll();
    assert(focus.clear_calls == 0 && wc.focus_calls == 0 && tex.focused);

    // (b) Windowed pin cancels release.
    shell.ReleaseFlyoutPassiveFocus();
    state.collapsed = false;
    widget.fullscreen = false;
    queue->RunAll();
    assert(focus.clear_calls == 0 && wc.focus_calls == 0 && tex.focused);

    // (c) Fullscreen flyout still releases passive focus even when collapsed==false.
    widget.fullscreen = true;
    shell.ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 1 && wc.focus_calls == 1 && !tex.focused);
  }

  // 4b) Remote Host symmetry (ZanRemoteInputViewWin) + Route D member reclaim:
  //     a) Passive remote input view releases flyout focus & reclaims Route D member widget.
  //     b) Active IME / composition in remote input view keeps flyout open (no clear/focus).
  //     c) Failed ReclaimBrowserHostFocusPlatform aborts without focusing WebContents.
  {
    views::Widget host_widget, member_widget;
    views::FocusManager focus;
    StateController state;
    BrowserWindowInterface host_browser, member_browser;
    content::WebContents host_wc, member_wc;
    host_browser.model.active = &host_wc;
    member_browser.model.active = &member_wc;
    ZanWindowGroup group;
    group.active = &member_browser;
    group.active_widget = &member_widget;
    ZanWindowGroupManager mgr;
    mgr.group = &group;
    ZanWindowGroupManager::instance = &mgr;

    ZanRemoteInputViewWin remote;
    g_remote_input_view = &remote;
    focus.focused = &remote;
    focus.on_clear = [&] { remote.focused = false; };
    remote.focused = true;

    ZanShellView shell;
    shell.widget_ = &host_widget;
    shell.focus_ = &focus;
    shell.state_controller_ = &state;
    shell.browser_ = &host_browser;

    // Active IME composition in Remote Host sidebar keeps flyout open.
    remote.composition = true;
    assert(shell.ShouldKeepFlyoutOpenForFocus(&remote));
    g_reclaimed_widgets.clear();
    shell.ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 0 && member_wc.focus_calls == 0 &&
           g_reclaimed_widgets.empty());

    // Passive Remote Host sidebar releases focus & reclaims Route D member widget.
    remote.composition = false;
    assert(!shell.ShouldKeepFlyoutOpenForFocus(&remote));
    shell.ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 1 && member_wc.focus_calls == 1 &&
           host_wc.focus_calls == 0);
    assert(g_reclaimed_widgets.size() == 1 &&
           g_reclaimed_widgets[0] == &member_widget);

    // Failed Win32 reclaim aborts cleanly without focusing member_wc.
    focus.focused = &remote;
    remote.focused = true;
    g_reclaim_succeeds = false;
    g_reclaimed_widgets.clear();
    shell.ReleaseFlyoutPassiveFocus();
    queue->RunAll();
    assert(focus.clear_calls == 2 && member_wc.focus_calls == 1 &&
           g_reclaimed_widgets.size() == 1);

    g_reclaim_succeeds = true;
    g_remote_input_view = nullptr;
    ZanWindowGroupManager::instance = nullptr;
  }

  // 5) Scheduled transient dismiss on forced collapse:
  //    a) Async only; CancelFlyoutPassiveFocusRelease cancels stale dismiss.
  //    b) Synchronous destruction of ZanShellView inside dismiss -> 0 UAF.
  {
    views::Widget widget;
    views::FocusManager focus;
    StateController state;
    BrowserWindowInterface browser;
    content::WebContents wc;
    browser.model.active = &wc;
    ZanInvarTextureViewWin tex;
    tex.focused = true;
    focus.focused = &tex;

    auto shell = std::make_unique<ZanShellView>();
    shell->widget_ = &widget;
    shell->focus_ = &focus;
    shell->state_controller_ = &state;
    shell->browser_ = &browser;
    shell->invar_texture_view_ = &tex;
    shell->overlay_ = std::make_unique<ZanOverlayWidget>();

    // (a) Re-expand cancels stale dismiss.
    shell->sidebar_transient_open_ = true;
    shell->ScheduleDismissSidebarTransientPopovers();
    assert(shell->dismiss_calls == 0 && queue->tasks.size() == 1);
    shell->CancelFlyoutPassiveFocusRelease();
    queue->RunAll();
    assert(shell->dismiss_calls == 0 && shell->sidebar_transient_open_);

    // (b) Dismiss synchronously destroys ZanShellView -> WeakPtr prevents UAF.
    shell->on_dismiss = [&] { shell.reset(); };
    shell->ScheduleDismissSidebarTransientPopovers();
    assert(queue->tasks.size() == 1);
    queue->RunAll();
    assert(!shell);
  }
  return 0;
}
'''
    compile_and_run(probe, "probe_flyout_passive_focus", tmp_dir=td)


def run_flyout_transient_popover_probe(td: pathlib.Path) -> None:
    """Compile and execute the real production `UpdateExpandOnHoverState`
    transient-popover keep-open block and `AnimateExpandOnHover` shell block
    from `0004-sidebar-and-frame.patch` together with real `PopupOwner`
    (`zan_popup.h`), real `ZanShellView` transient/dismiss methods from
    `zan_shell_view.cc`, and an exit-poll loop."""
    patch = (ROOT / "engine" / "patches" / "0004-sidebar-and-frame.patch").read_text(
        encoding="utf-8"
    )
    apply_src = "\n".join(
        ln[1:]
        for ln in patch.splitlines()
        if ln.startswith(("+", " ")) and not ln.startswith("+++ ")
    )
    expand_decision_block = upto(
        apply_src,
        "  const views::View* focused_view =",
        "\n  if (!should_expand) {",
    )
    animate_shell_block = upto(
        apply_src,
        "  if (zan::IsShellEnabled()) {\n    if (auto* shell = static_cast<zan::ZanShellView*>(",
        "\n  if (auto it = ZanVtsHelpers().find(this);",
    )
    shell_src = (
        ROOT / "engine" / "overlay" / "chrome" / "browser" / "ui" / "zan"
        / "zan_shell_view.cc"
    ).read_text(encoding="utf-8")
    dismiss_methods = upto(
        shell_src,
        "void ZanShellView::DismissSidebarTransientPopoversInternal(",
        "\nvoid ZanShellView::OnEvent(",
    )
    transient_methods = upto(
        shell_src,
        "bool ZanShellView::HasOpenSidebarTransientPopover() const {",
        "\nvoid ZanShellView::ReleaseFlyoutPassiveFocus()",
    )
    probe = r'''
#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"

#define FROM_HERE 0

namespace base {
struct TaskQueue {
  std::vector<std::function<void()>> tasks;
  void PostTask(int, std::function<void()> cb) { tasks.push_back(std::move(cb)); }
  void RunAll() {
    while (!tasks.empty()) {
      auto next = std::move(tasks);
      tasks.clear();
      for (auto& fn : next) fn();
    }
  }
};
struct SingleThreadTaskRunner {
  static TaskQueue* GetCurrentDefault() {
    static TaskQueue q;
    return &q;
  }
};
template <class T>
struct WeakPtr {
  std::shared_ptr<bool> alive;
  T* ptr = nullptr;
  explicit operator bool() const { return alive && *alive && ptr != nullptr; }
  T* get() const { return (*this) ? ptr : nullptr; }
};
template <class T>
struct WeakPtrFactory {
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  T* ptr = nullptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() const { return WeakPtr<T>{alive, ptr}; }
};
template <class C, class... Args>
std::function<void()> BindOnce(void (C::*fn)(Args...), WeakPtr<C> self, Args... args) {
  return [fn, self, args...]() {
    if (self) (self.get()->*fn)(args...);
  };
}
}  // namespace base

namespace views {
struct View {
  virtual ~View() = default;
};
struct EventMonitor {};
struct FocusManager {
  const View* focused = nullptr;
  const View* GetFocusedView() const { return focused; }
};
struct Widget {
  bool paint_as_active = true;
  bool ShouldPaintAsActive() const { return paint_as_active; }
};
}  // namespace views

namespace zan {
inline constexpr int kZanShellViewId = 42;
inline bool IsShellEnabled() { return true; }

struct ZanOverlayWidget {
  std::string window_id = "win-1";
  PopupOrigin current_origin{"win-1", "prof-1", {1, 1}, 1};
  PopupOwner popup_owner_;
  bool showing = false;
  bool active = false;
  int dismiss_popup_calls = 0;

  bool IsShowing() const { return showing; }
  bool IsActive() const { return active; }
  bool HasOpenSidebarPopup() const {
    return popup_owner_.HasSidebarPopupFor(current_origin, window_id);
  }
  bool HasPendingOrPresentedSidebarPopup() const {
    return popup_owner_.HasPendingOrPresentedSidebarPopupFor(current_origin,
                                                             window_id);
  }
  void BeginPendingPopup() {
    popup_owner_.pending_origin = current_origin;
    popup_owner_.pending_keep_open = true;
  }
  void OpenPopup(std::string id, int gen) {
    popup_owner_ = {current_origin, std::move(id), gen};
    showing = true;
    active = true;
  }
  void ClosePopup() {
    popup_owner_ = {};
    showing = false;
    active = false;
  }
  void DismissPopup() {
    ++dismiss_popup_calls;
    ClosePopup();
  }
  void OnBrowserWindowDeactivated() {
    if (popup_owner_.generation == 0) {
      popup_owner_.CancelPending();
      return;
    }
    if (!showing || active) return;
    ClosePopup();
  }
};

struct ZanInvarSidebar {
  bool open = false;
  int dismiss_calls = 0;
  std::function<void()> on_dismiss;
  void DismissTransientPopovers() {
    ++dismiss_calls;
    open = false;
    if (on_dismiss) on_dismiss();
  }
};

class ZanShellView : public views::View {
 public:
  bool keep_focus = false;
  bool sidebar_transient_open_ = false;
  uint64_t flyout_focus_release_gen_ = 0;
  std::unique_ptr<views::EventMonitor> sidebar_press_monitor_;
  std::unique_ptr<ZanOverlayWidget> overlay_ = std::make_unique<ZanOverlayWidget>();
  std::unique_ptr<ZanInvarSidebar> invar_sidebar_ = std::make_unique<ZanInvarSidebar>();
  int release_focus_calls = 0;
  base::WeakPtrFactory<ZanShellView> weak_factory_{this};

  void SetSidebarTransientOpen(bool open) {
    sidebar_transient_open_ = open;
    if (open) {
      invar_sidebar_->open = true;
      sidebar_press_monitor_ = std::make_unique<views::EventMonitor>();
    } else {
      invar_sidebar_->open = false;
      sidebar_press_monitor_.reset();
    }
  }
  bool ShouldKeepFlyoutOpenForFocus(const views::View*) const { return keep_focus; }
  void ReleaseFlyoutPassiveFocus() { ++release_focus_calls; }

  void DismissSidebarTransientPopoversInternal(bool dismiss_active_host_popup);
  void DismissSidebarTransientPopovers();
  bool HasOpenSidebarTransientPopover() const;
  bool HasDismissableSidebarTransientPopover() const;
  void CancelFlyoutPassiveFocusRelease();
  void ScheduleDismissSidebarTransientPopovers();
  void CompleteDismissSidebarTransientPopovers(uint64_t generation);
};

''' + dismiss_methods + "\n" + transient_methods + r'''

}  // namespace zan

struct StateController {
  bool collapsed = true;
  bool IsCollapsed() const { return collapsed; }
  bool IsExpandOnHoverEnabled() const { return true; }
};

struct RegionView {
  StateController state;
  StateController* state_controller_ = &state;
  views::Widget widget;
  views::FocusManager focus_mgr;
  std::unique_ptr<zan::ZanShellView> shell = std::make_unique<zan::ZanShellView>();
  views::View child_in_vts;
  views::View webpage_view;
  bool suppress_expand_on_hover_ = false;
  bool is_expanded_on_hover_ = true;
  bool mouse_hovered_ = false;
  bool exit_poll_active = true;
  int force_collapse_lock_count_ = 0;
  int keep_current_state_lock_count_ = 0;
  int hides = 0;
  int reveals = 0;
  int animations_started = 0;

  views::Widget* GetWidget() { return &widget; }
  views::FocusManager* GetFocusManager() { return &focus_mgr; }
  bool Contains(const views::View* v) const {
    return v == shell.get() || v == &child_in_vts;
  }
  views::View* GetViewByID(int id) {
    return id == zan::kZanShellViewId ? shell.get() : nullptr;
  }
  const views::View* GetViewByID(int id) const {
    return id == zan::kZanShellViewId ? shell.get() : nullptr;
  }
  bool IsMouseHovered() const { return mouse_hovered_; }
  void ResetExpandOnHoverTimers() {}

  void AnimateExpandOnHover(bool expand) {
    is_expanded_on_hover_ = expand;
    ResetExpandOnHoverTimers();
''' + animate_shell_block + r'''
    exit_poll_active = expand;
    ++(expand ? reveals : hides);
    ++animations_started;
  }

  void UpdateExpandOnHoverState(std::optional<bool> hovered = std::nullopt) {
    if (!state_controller_->IsCollapsed()) {
      ResetExpandOnHoverTimers();
      is_expanded_on_hover_ = false;
      exit_poll_active = false;
      return;
    }
    if (force_collapse_lock_count_ > 0) {
      if (is_expanded_on_hover_) {
        AnimateExpandOnHover(/*expand=*/false);
      }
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
''' + expand_decision_block + r'''
    if (!should_expand) {
      if (is_expanded_on_hover_ && keep_current_state_lock_count_ == 0) {
        AnimateExpandOnHover(/*expand=*/false);
      } else {
        ResetExpandOnHoverTimers();
      }
      return;
    }
  }

  // Simulates ZanVtsHelper::CheckFlyoutExit() firing after debounce while
  // cursor is outside the sidebar card.
  void FireExitPollOutside() {
    if (!exit_poll_active) return;
    UpdateExpandOnHoverState(/*hovered=*/false);
    if (!is_expanded_on_hover_) exit_poll_active = false;
  }
};

int main() {
  auto* queue = base::SingleThreadTaskRunner::GetCurrentDefault();

  // 1) Inline menu: open -> pointer exits -> exit poll keeps flyout open ->
  //    Esc closes menu -> next exit poll collapses flyout.
  {
    RegionView vts;
    vts.focus_mgr.focused = &vts.webpage_view;
    vts.shell->SetSidebarTransientOpen(true);
    vts.FireExitPollOutside();
    vts.FireExitPollOutside();
    assert(vts.is_expanded_on_hover_ && vts.exit_poll_active && vts.hides == 0);
    // Esc closes inline menu in Invar.
    vts.shell->SetSidebarTransientOpen(false);
    vts.FireExitPollOutside();
    assert(!vts.is_expanded_on_hover_ && !vts.exit_poll_active && vts.hides == 1);
    queue->RunAll();
  }

  // 2) Outside click dismisses inline menu -> next exit poll collapses flyout.
  {
    RegionView vts;
    vts.focus_mgr.focused = nullptr;
    vts.shell->SetSidebarTransientOpen(true);
    vts.shell->invar_sidebar_->on_dismiss = [&] {
      vts.shell->SetSidebarTransientOpen(false);
    };
    vts.FireExitPollOutside();
    assert(vts.is_expanded_on_hover_ && vts.exit_poll_active);
    vts.shell->DismissSidebarTransientPopovers();
    assert(!vts.shell->HasOpenSidebarTransientPopover());
    vts.FireExitPollOutside();
    assert(!vts.is_expanded_on_hover_ && vts.hides == 1);
    queue->RunAll();
  }

  // 3) Sidebar-owned host popup (pending -> presented -> A->B handoff -> close):
  //    pointer leaves sidebar into host popup with webpage focus -> stays open;
  //    non-popup Command Overlay (Cmd+K) does NOT keep collapsed flyout open.
  {
    RegionView vts;
    vts.focus_mgr.focused = &vts.webpage_view;
    // Command Overlay (Cmd+K) is NOT a sidebar popup.
    vts.shell->overlay_->showing = true;
    assert(!vts.shell->HasOpenSidebarTransientPopover());
    vts.FireExitPollOutside();
    assert(!vts.is_expanded_on_hover_ && vts.hides == 1);
    vts.shell->overlay_->showing = false;

    // Re-expand flyout, right-click tab -> pending popup -> presented popup A.
    vts.AnimateExpandOnHover(true);
    vts.shell->overlay_->BeginPendingPopup();
    vts.FireExitPollOutside();
    assert(vts.is_expanded_on_hover_ && vts.exit_poll_active);

    vts.shell->overlay_->OpenPopup("tab-menu-a", 1);
    // Browser deactivation caused by active host popup must NOT kill popup.
    vts.shell->DismissSidebarTransientPopoversInternal(/*dismiss_active_host_popup=*/false);
    assert(vts.shell->HasOpenSidebarTransientPopover());
    vts.FireExitPollOutside();
    assert(vts.is_expanded_on_hover_ && vts.exit_poll_active);

    // A -> B handoff: close A, arm pending B, open B.
    vts.shell->overlay_->ClosePopup();
    vts.shell->overlay_->BeginPendingPopup();
    vts.FireExitPollOutside();
    assert(vts.is_expanded_on_hover_ && vts.exit_poll_active);
    vts.shell->overlay_->OpenPopup("tab-menu-b", 2);
    vts.FireExitPollOutside();
    assert(vts.is_expanded_on_hover_ && vts.exit_poll_active);

    // User closes popup B -> next exit poll collapses flyout.
    vts.shell->overlay_->ClosePopup();
    vts.FireExitPollOutside();
    assert(!vts.is_expanded_on_hover_ && !vts.exit_poll_active);
    queue->RunAll();
  }

  // 4) Window switch (browser deactivation) & pinned <-> floating mode switch.
  {
    RegionView vts;
    vts.shell->overlay_->OpenPopup("space-menu", 3);
    // Window switches to another app -> popup loses activation & browser stops painting active.
    vts.shell->overlay_->active = false;
    vts.widget.paint_as_active = false;
    vts.UpdateExpandOnHoverState(/*hovered=*/true);
    assert(!vts.is_expanded_on_hover_);
    assert(vts.shell->overlay_->dismiss_popup_calls == 0);  // deferred, not synchronous!
    queue->RunAll();
    assert(vts.shell->overlay_->dismiss_popup_calls == 1);
    assert(!vts.shell->HasOpenSidebarTransientPopover());

    // Pinned <-> Floating mode switch.
    vts.widget.paint_as_active = true;
    vts.state.collapsed = false;
    vts.UpdateExpandOnHoverState(/*hovered=*/false);
    assert(!vts.is_expanded_on_hover_);
    vts.state.collapsed = true;
    vts.AnimateExpandOnHover(true);
    vts.shell->SetSidebarTransientOpen(true);
    vts.FireExitPollOutside();
    assert(vts.is_expanded_on_hover_);
    vts.shell->SetSidebarTransientOpen(false);
    vts.FireExitPollOutside();
    assert(!vts.is_expanded_on_hover_);
    queue->RunAll();
  }

  // 5) P1 UAF regression: forced collapse schedules dismiss AFTER AnimateExpandOnHover
  //    completes its state/animation updates; dismiss synchronously destroying
  //    BOTH RegionView (owner) and ZanShellView must produce 0 UAF under ASan/UBSan.
  {
    auto vts = std::make_unique<RegionView>();
    vts->shell->SetSidebarTransientOpen(true);
    vts->shell->overlay_->OpenPopup("tab-menu-uaf", 4);
    vts->shell->invar_sidebar_->on_dismiss = [&] {
      vts.reset();  // synchronously destroys RegionView + ZanShellView!
    };
    vts->force_collapse_lock_count_ = 1;
    vts->UpdateExpandOnHoverState(/*hovered=*/true);
    // AnimateExpandOnHover finished cleanly before dismiss ran.
    assert(vts && !vts->is_expanded_on_hover_ && vts->animations_started == 1);
    assert(queue->tasks.size() == 1);
    queue->RunAll();
    assert(!vts);
  }
  return 0;
}
'''
    compile_and_run(probe, "probe_flyout_transient_popover", tmp_dir=td)


def main() -> int:
    from concurrent.futures import ThreadPoolExecutor
    import os

    methods = extract_helper_methods()
    probe_code = HARNESS.replace("METHODS", methods).replace("ZanVtsHelper::", "Harness::")
    with tempfile.TemporaryDirectory(prefix="zan_vts_hover_probe_") as td:
        td_path = pathlib.Path(td)
        probes = [
            ("mac_cocoa", lambda d: compile_and_run(probe_code, "probe_mac_cocoa", tmp_dir=d, defines=["TEST_IS_MAC=1"])),
            ("child_hwnd", run_child_hwnd_serializer_probe),
            ("input_subclass_and_flyout_present", run_input_subclass_probe),
            ("toggle_sidebar", lambda d: run_toggle_sidebar_probe(d, probe_code)),
            ("flyout_passive_focus", run_flyout_passive_focus_probe),
            ("flyout_transient_popover", run_flyout_transient_popover_probe),
        ]
        workers = max(1, min(os.cpu_count() or 2, 4, len(probes)))
        with ThreadPoolExecutor(max_workers=workers) as pool:
            futs = []
            for sub, fn in probes:
                sub_dir = td_path / sub
                sub_dir.mkdir()
                futs.append(pool.submit(fn, sub_dir))
            for fut in futs:
                fut.result()
    print("VTS_HOVER_PROBE_TEST_PASS (win_aura, " + ", ".join(name for name, _ in probes) + ")")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
