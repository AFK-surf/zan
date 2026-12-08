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
    start = patch.index("  void OnEvent(", patch.index("class ZanVtsHelper"))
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
  bool ShouldPaintAsActive() const { return active; }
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
  std::optional<base::TimeTicks> outside_since_;
  void StopFlyoutExitPoll() {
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

  return 0;
}
'''


def main() -> int:
    methods = extract_helper_methods()
    sanitize = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if sys.platform in ("darwin", "linux") else []
    with tempfile.TemporaryDirectory(prefix="zan_vts_hover_probe_") as td:
        src = pathlib.Path(td) / "probe.cc"
        src.write_text(
            HARNESS.replace("METHODS", methods).replace("ZanVtsHelper::", "Harness::"),
            encoding="utf-8",
        )
        for label, is_mac in [("mac_cocoa", 1), ("win_aura", 0)]:
            exe = pathlib.Path(td) / f"probe_{label}"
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
    print("VTS_HOVER_PROBE_TEST_PASS (mac_cocoa + win_aura, hover_off, drag_reject, lock_arbitration)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
