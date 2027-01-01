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
#define BUILDFLAG_IS_WIN 0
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
  static void ConvertPointToScreen(Browser* b, gfx::Point* p) { p->X += b->origin_x; }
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
  int width_dip = 240;
  bool animating_size = false;
  int y_pos = 40;
  int h_pos = 760;
  gfx::Rect bounds_in_screen{100, 0, 240, 800};
  Widget* GetWidget() { return &w; }
  int width() const { return width_dip; }
  bool IsZanAnimatingSize() const { return animating_size; }
  int ZanCollapsedWidthDip() const { return collapsed_w; } bool replaces_native_tabs_ = true; bool ReplacesNativeTabs() const { return replaces_native_tabs_; }
  bool IsZanRailInPlaceActive() const { return false; } bool IsZanTopToolbarSpanActive() const { return false; }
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
  const int ox = BUILDFLAG(IS_MAC) ? 0 : 100;
  // 1. Zen 0ms immediate reveal on physical left edge (x=1 inside window at origin_x=100):
  //    Cocoa delivers widget-local (1, 300); Aura delivers screen (101, 300).
  h.OnEvent({{ox + 1, 300}, 0});
  assert(h.expand_calls == 1 && h.expanded);
  assert(!h.edge_hover_timer_.IsRunning());

  // Dragging across edge (mouse button held) must NEVER expand:
  h.expanded = false;
  h.OnEvent({{ox + 1, 300}, ui::EF_LEFT_MOUSE_BUTTON});
  assert(h.expand_calls == 1 && !h.expanded);

  // 2. User explicitly disables Expand on hover -> neither OnEvent nor TriggerFlyout expands.
  h.s.expand_on_hover = false;
  h.OnEvent({{ox + 1, 300}, 0});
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
  h.OnEvent({{ox - 2, 300}, 0});
  h.OnEvent({{ox + 8, 300}, 0});
  h.OnEvent({{ox + 9, 300}, 0});
  assert(h.expand_calls == before_win && !h.expanded);
  h.OnEvent({{ox + 7, 300}, 0});
  assert(h.expand_calls == before_win + 1 && h.expanded);

  // Fast flick exiting left edge in windowed mode -> kMouseExited reveals!
  // Native Cocoa/Win32 kMouseExited carries flags==0 even while dragging out,
  // so Widget::IsMouseButtonDown() (AppKit pressedMouseButtons / Aura Env)
  // authoritatively suppresses drag-out without homemade button-cache drift
  // (including macOS Control+LeftClick logical-right vs physical-left release).
  h.expanded = false;
  h.v.w.mouse_button_down = true;
  h.OnEvent({{ox - 2, 300}, 0, ui::EventType::kMouseExited});  // native flags==0 drag-out!
  assert(!h.expanded);
  h.v.w.mouse_button_down = false;
  h.OnEvent({{ox - 2, 5}, 0, ui::EventType::kMouseExited});
  h.OnEvent({{ox - 2, 795}, 0, ui::EventType::kMouseExited});
  assert(!h.expanded);
  h.OnEvent({{ox - 2, 300}, 0, ui::EventType::kMouseExited});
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
  h.OnEvent({{ox + 9, 300}, 0});
  h.OnEvent({{ox + 8, 300}, 0});
  h.OnEvent({{ox - 2, 300}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_max && !h.expanded);
  h.OnEvent({{ox + 7, 300}, 0});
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
  h.OnEvent({{ox + 5, 300}, 0});
  h.OnEvent({{ox + 4, 300}, 0});
  assert(h.expand_calls == before_fs && !h.expanded);
  h.OnEvent({{ox + 3, 300}, 0});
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
  h.OnEvent({{ox + 1, 300}, 0});
  assert(h.expand_calls == before_rtl && !h.expanded);
  h.OnEvent({{ox + 992, 300}, 0});
  assert(h.expand_calls == before_rtl + 1 && h.expanded);
  h.expanded = false;
  h.OnEvent({{ox + 1002, 300}, 0, ui::EventType::kMouseExited});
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
  h.OnEvent({{ox + 1, 300}, 0});
  assert(h.expand_calls == before_right && !h.expanded);
  h.OnEvent({{ox + 996, 15}, 0});
  h.OnEvent({{ox + 996, 39}, 0});
  h.OnEvent({{ox + 1002, 20}, 0, ui::EventType::kMouseExited});
  assert(h.expand_calls == before_right && !h.expanded);
  h.OnEvent({{ox + 996, 40}, 0});
  assert(h.expand_calls == before_right + 1 && h.expanded);
  h.expanded = false;
  h.OnEvent({{ox + 1002, 40}, 0, ui::EventType::kMouseExited});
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

  // Issue #1854 fail-open: stale is_expanded_on_hover_==true while collapsed,
  // idle (!IsAnimatingSize()), and visually at 0 DIP must self-heal on edge hover.
  h.s.collapsed = true;
  h.s.expand_on_hover = true;
  h.v.collapsed_w = 0;
  h.expanded = true;
  h.v.width_dip = 240;
  h.v.animating_size = false;
  const int before_stale = h.expand_calls;
  h.OnEvent({{ox + 1, 300}, 0});
  assert(h.expand_calls == before_stale);  // genuinely expanded: no re-trigger
  h.v.width_dip = 0;
  h.v.animating_size = true;
  h.OnEvent({{ox + 1, 300}, 0});
  assert(h.expand_calls == before_stale);  // mid-animation: no re-trigger
  h.v.animating_size = false;
  h.OnEvent({{ox + 1, 300}, 0});
  assert(h.expand_calls == before_stale + 1 && h.expanded);
  display::Screen::Get()->p = {101, 300};
  h.TriggerFlyoutIfStillInEdge();
  assert(h.expand_calls == before_stale + 2 && h.expanded);
  h.v.width_dip = 240;
  h.expanded = false;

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
  int resize_passthrough_dip_ = 0; void SetResizePassthroughDip(int d) { resize_passthrough_dip_ = d > 0 ? d : 0; }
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
  bool trailing_side = false; int inner_passthrough = 0;
  void SetTrailingSide(bool t) { trailing_side = t; } void SetInnerPassthroughDip(int d) { inner_passthrough = d; }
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
  int ZanCollapsedWidthDip() const { return collapsed_w; } bool replaces_native_tabs_ = true; bool ReplacesNativeTabs() const { return replaces_native_tabs_; }
  bool IsZanRailInPlaceActive() const { return shell.IsRailInPlaceActive(); } bool IsZanTopToolbarSpanActive() const { return false; }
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
  int width() const { return region_w; }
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
    r.force_collapse_lock_count_ = 0;

    // Issue #1854 (a): RequestCollapse(true) from open 0-DIP flyout must clear
    // is_expanded_on_hover_ so OnCollapseStateChanged with should_expand==true
    // does not deadlock at 0 DIP with flyout_exit_timer_ stopped.
    scene.OpenFlyout();
    ZanVtsHelpers()[&r]->StartFlyoutExitPoll();
    assert(r.is_expanded_on_hover_ && ZanVtsHelpers()[&r]->flyout_exit_timer_.IsRunning());
    r.pointer_on_hidden_collapse_button = false;
    r.RequestCollapse(/*collapse=*/true);
    assert(!r.is_expanded_on_hover_ && !ZanVtsHelpers()[&r]->flyout_exit_timer_.IsRunning());
    r.pointer_in_region = true;
    const int timers_before = r.native_expand_timer_starts;
    r.EndMotion();
    r.region_w = 0;
    assert(r.state.collapsed && !r.is_expanded_on_hover_ &&
           r.native_expand_timer_starts == timers_before + 1);
    r.pointer_in_region = false;
    // Issue #1854 (b): fail-open self-heal in try_expand_cb_ when stale
    // is_expanded_on_hover_==true coincides with idle 0-DIP collapsed state.
    r.is_expanded_on_hover_ = true;
    r.region_w = 0;
    const int reveals_before_heal = r.reveals;
    kLeadingEdgeReveal(&r);
    assert(r.reveals == reveals_before_heal + 1 && r.is_expanded_on_hover_);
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
        assert(handle.x() == r.shell.rect.x() + r.shell.rect.width() - 3 && handle.width() == 8 && r.shell.resize_passthrough_dip_ == 3);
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
    assert(r.resize_area_->visible && r.resize_area_->rect.x() == 240 &&
           r.resize_area_->rect.width() == 8 && r.shell.resize_passthrough_dip_ == 4);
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
    assert(r.resize_area_->visible && r.resize_area_->rect.x() == 240 &&
           r.resize_area_->rect.width() == 8 && r.shell.resize_passthrough_dip_ == 4);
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
    //    (b) Pin/Unpin transient lock handoff and fullscreen release.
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
    //    (f) Fallback (ReplacesNativeTabs() == false) hides shell and resets bounds to gfx::Rect().
    r.replaces_native_tabs_ = false; r.Layout();
    assert(!r.shell.visible && r.shell.rect.width() == gfx::Rect().width() &&
           !r.shell.flyout_active && !r.shell.docking_flyout && !r.shell.collapsed_rail_active_);
    r.replaces_native_tabs_ = true;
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
           r.resize_area_->rect.width() == 8 && r.shell.resize_passthrough_dip_ == 4);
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
    assert(r.resize_area_->visible && r.resize_area_->rect.x() == zan::kRailInPlaceShadowRoomDip && r.resize_area_->rect.width() == 8);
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
    return v && v == g_remote_input_view;
  }

  views::Widget* widget_ = nullptr;
  views::FocusManager* focus_ = nullptr;
  StateController* state_controller_ = nullptr;
  BrowserWindowInterface* browser_ = nullptr;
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
    ZanRemoteInputViewWin tex;
    g_remote_input_view = &tex;
    tex.focused = true;
    focus.focused = &tex;
    focus.on_clear = [&] { tex.focused = false; };

    ZanShellView shell;
    shell.widget_ = &widget;
    shell.focus_ = &focus;
    shell.state_controller_ = &state;
    shell.browser_ = &host_browser;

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
    ZanRemoteInputViewWin tex;
    g_remote_input_view = &tex;
    tex.focused = true;
    focus.focused = &tex;

    ZanShellView shell;
    shell.widget_ = &widget;
    shell.focus_ = &focus;
    shell.state_controller_ = &state;
    shell.browser_ = &browser;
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
    ZanRemoteInputViewWin tex;
    g_remote_input_view = &tex;
    views::View other_control;
    tex.focused = true;
    focus.focused = &tex;

    auto shell = std::make_unique<ZanShellView>();
    shell->widget_ = &widget;
    shell->focus_ = &focus;
    shell->state_controller_ = &state;
    shell->browser_ = &browser;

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
    ZanRemoteInputViewWin tex;
    g_remote_input_view = &tex;
    tex.focused = true;
    focus.focused = &tex;
    focus.on_clear = [&] { tex.focused = false; };

    ZanShellView shell;
    shell.widget_ = &widget;
    shell.focus_ = &focus;
    shell.state_controller_ = &state;
    shell.browser_ = &browser;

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
    ZanRemoteInputViewWin tex;
    g_remote_input_view = &tex;
    tex.focused = true;
    focus.focused = &tex;

    auto shell = std::make_unique<ZanShellView>();
    shell->widget_ = &widget;
    shell->focus_ = &focus;
    shell->state_controller_ = &state;
    shell->browser_ = &browser;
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
