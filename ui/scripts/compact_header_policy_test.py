#!/usr/bin/env python3
"""Offline C++20 regression test for Windows Zen-style Compact Topbar policy and
controller state machine.

Compiles and executes two probes under `-std=c++20 -Wall -Wextra -Werror`
(plus ASan/UBSan on POSIX):
  1. Pure `zan_compact_header_policy.h`:
     - Exact Zen constants (8 -> 34 DIP, 26 DIP travel, 200ms reveal/hide delay,
       150ms CSS cubic-bezier(0.42, 0, 0.58, 1) ease-in-out, 150 DIP overshoot).
     - Mid-flight CSS reversal shortening (`CompactCurtainAnimation`).
     - Full-width web-area bounds & trigger band across restored/maximized,
       LTR/RTL, docked sidebar vs floating flyout vs collapsed sidebar.
     - Hard geometry invariants across all 240Hz steps & Split View:
       0px web bounds/origin shift, clip bottom == card bottom,
       visible_card.top == edge_y, caption clip == edge_y - visible_top,
       web_intercept protects all clipped pixels even during kHiding.
     - Static 34 DIP controls strip reservation & Win11 Snap Layouts keep-open.
  2. Real production `zan_compact_topbar_controller.cc` state machine:
     - 200ms cancelable reveal delay (quick pass-through produces 0 animation).
     - 150ms cubic-bezier opening & closing on BeginMainFrame timestamps.
     - 200ms cancelable hide delay & mid-flight reversal shortening.
     - 150 DIP outside-window top overshoot (requires prior top-edge crossing
       on active window) + Win11 Snap Layouts keep-open + Alt+Shift+Y / Esc /
       Touch 16 DIP / Reduced Motion / inactive window dismissal.
"""

import concurrent.futures
import pathlib
import tempfile

from cpp_host_harness import (
    ZAN_DIR,
    compile_and_run as _compile_and_run,
    cxx_compiler,
)

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]


def compile_and_run(compiler: str, src_path: pathlib.Path, exe_path: pathlib.Path) -> str:
    return _compile_and_run(
        src_path.read_text(encoding="utf-8"),
        exe_path.name,
        tmp_dir=exe_path.parent,
        include_overlay=True,
        include_dirs=[ZAN_DIR],
        capture_output=True,
        cxx=compiler,
    ).strip()


def run_policy_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    src = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
// Simulate Windows headers without NOMINMAX to verify zero min/max macro clashes.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "zan_compact_header_policy.h"
#undef min
#undef max

static int g_checks = 0;
static void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

int main() {
  using namespace zan;

  // 1. Exact Zen constants.
  static_assert(kZanCompactIdleHeightDip == 8);
  static_assert(kZanCompactOpenHeightDip == 34);
  static_assert(kZanCompactCurtainTravelDip == 26);
  static_assert(kZanCompactRevealDelayMs == 200);
  static_assert(kZanCompactHideDelayMs == 200);
  static_assert(kZanCompactAnimDurationMs == 150);
  static_assert(kZanCompactOvershootTopDip == 150);
  static_assert(kZanCompactOvershootHorizontalSlopDip == 7);

  // 2. Exact CSS cubic-bezier(0.42, 0, 0.58, 1) ease-in-out curve.
  check(EvalCompactEaseInOut(-0.5) == 0.0 && EvalCompactEaseInOut(0.0) == 0.0,
        "EaseInOut clamps <= 0 to 0");
  check(EvalCompactEaseInOut(1.0) == 1.0 && EvalCompactEaseInOut(1.5) == 1.0,
        "EaseInOut clamps >= 1 to 1");
  check(std::fabs(EvalCompactEaseInOut(0.5) - 0.5) < 1e-6,
        "EaseInOut(0.5) == 0.5");
  double prev = 0.0;
  for (int i = 1; i <= 100; ++i) {
    const double t = static_cast<double>(i) / 100.0;
    const double v = EvalCompactEaseInOut(t);
    check(v >= prev, "EaseInOut is monotonically increasing");
    const double sym = EvalCompactEaseInOut(1.0 - t);
    check(std::fabs((v + sym) - 1.0) < 1e-6, "EaseInOut is symmetric around 0.5");
    prev = v;
  }
  // CSS cubic-bezier(0.42, 0, 0.58, 1) starts slower than linear at t=0.25 (~0.129).
  check(EvalCompactEaseInOut(0.25) > 0.12 && EvalCompactEaseInOut(0.25) < 0.14,
        "EaseInOut(0.25) matches CSS cubic-bezier(0.42, 0, 0.58, 1)");

  // 3. Single-timeline animation with mid-flight CSS reversal shortening.
  CompactCurtainAnimation anim;
  anim.Start(1000.0, 0.0, 1.0, false);
  check(anim.active && std::fabs(anim.duration_ms - 150.0) < 1e-6,
        "Full reveal duration is 150ms");
  auto s_mid = anim.Sample(1075.0);
  check(!s_mid.finished && std::fabs(s_mid.progress - 0.5) < 1e-6,
        "Halfway through 150ms reveal is 0.5");
  // Reverse mid-flight from 0.5 back to 0.0: duration shortens to 75ms.
  anim.Start(1075.0, s_mid.progress, 0.0, false);
  check(anim.active && std::fabs(anim.duration_ms - 75.0) < 1e-6,
        "Mid-flight reversal from 0.5 shortens duration to 75ms");
  auto s_rev0 = anim.Sample(1075.0);
  check(std::fabs(s_rev0.progress - 0.5) < 1e-6,
        "Mid-flight reversal starts continuously at 0.5 without jump");
  auto s_rev_mid = anim.Sample(1112.5);
  check(!s_rev_mid.finished && std::fabs(s_rev_mid.progress - 0.25) < 1e-6,
        "Mid-flight reversal halfway reaches 0.25");
  auto s_rev_end = anim.Sample(1150.0);
  check(s_rev_end.finished && s_rev_end.progress == 0.0,
        "Mid-flight reversal finishes cleanly at 0.0");
  // Reduced Motion immediate snap.
  anim.Start(2000.0, 0.0, 1.0, true);
  check(!anim.active && anim.Sample(2000.0).progress == 1.0 &&
            anim.Sample(2000.0).finished,
        "Immediate snap settles directly at endpoint");

  // 4. Full-width web-area logical bounds + LTR/RTL symmetry.
  static_assert(ComputeCompactVisibleTopY(1, false) == 0);
  static_assert(ComputeCompactVisibleTopY(0, false) == 0);
  static_assert(ComputeCompactVisibleTopY(8, true) == 8);
  const CompactHeaderRect ltr_sidebar{0, 0, 240, 800};
  const CompactHeaderRect rtl_sidebar{1040, 0, 240, 800};
  const CompactHeaderRect ltr_logical = ComputeCompactTopbarLogicalBounds(
      1280, 0, ltr_sidebar, true, false);
  const CompactHeaderRect rtl_logical = ComputeCompactTopbarLogicalBounds(
      1280, 0, rtl_sidebar, true, true);
  const CompactHeaderRect ltr_visual = MirrorCompactHeaderRect(ltr_logical, 1280, false);
  const CompactHeaderRect rtl_visual = MirrorCompactHeaderRect(rtl_logical, 1280, true);
  check(ltr_logical == (CompactHeaderRect{240, 0, 1040, 34}),
        "LTR docked sidebar leaves full web width [240, 1280) x 34");
  check(ltr_visual == (CompactHeaderRect{240, 0, 1040, 34}),
        "LTR visual matches logical");
  check(rtl_logical == (CompactHeaderRect{240, 0, 1040, 34}),
        "RTL logical mirrors cleanly via Views GetMirroredRect");
  check(rtl_visual == (CompactHeaderRect{0, 0, 1040, 34}),
        "RTL visual spans [0, 1040) to the left of the trailing sidebar");
  // Floating flyout does NOT shrink the full-width topbar.
  const CompactHeaderRect flyout_card{4, 4, 232, 792};
  const CompactHeaderRect flyout_bar = ComputeCompactTopbarLogicalBounds(
      1280, 0, ltr_sidebar, true, false, flyout_card);
  check(flyout_bar == (CompactHeaderRect{0, 0, 1280, 34}),
        "Floating flyout keeps full window width [0, 1280)");
  // Collapsed/no sidebar spans full window width.
  check(ComputeCompactTopbarLogicalBounds(1280, 8, {}, false, false) ==
            (CompactHeaderRect{0, 8, 1280, 34}),
        "Maximized collapsed sidebar spans [0, 1280) at y=8..42");

  // 5. Full-width 8 DIP top trigger band & Zen 150 DIP outside-window overshoot.
  for (bool maximized : {false, true}) {
    const int win_top = maximized ? 8 : 1;
    const int vis_top = ComputeCompactVisibleTopY(win_top, maximized);
    const CompactHeaderRect bar{240, vis_top, 1040, 34};
    const CompactHeaderRect trig = ComputeCompactRevealTriggerRect(bar, vis_top);
    check(trig == (CompactHeaderRect{240, vis_top, 1040, 8}),
          "Trigger spans full web width x 8 DIP");
    // Top-center and top-left of web area both trigger (NOT capsule-only).
    check(ShouldRevealCompactHeaderOnMouseHover(240, vis_top, vis_top, bar, false),
          "Leading edge of web area triggers reveal");
    check(ShouldRevealCompactHeaderOnMouseHover(700, vis_top + 7, vis_top, bar, false),
          "Top-center of web area triggers reveal");
    check(!ShouldRevealCompactHeaderOnMouseHover(700, vis_top + 8, vis_top, bar, false),
          "y == vis_top + 8 is below 8 DIP trigger band");
    check(!ShouldRevealCompactHeaderOnMouseHover(239, vis_top, vis_top, bar, false),
          "Over docked sidebar does not trigger topbar");
    check(!ShouldRevealCompactHeaderOnMouseHover(700, vis_top, vis_top, bar, true),
          "Mouse button held suppresses hover reveal");

    // Outside-window top overshoot (150 DIP above vis_top, 7 DIP initial slop).
    check(ShouldArmCompactTopOvershoot(233, vis_top - 1, vis_top, bar, false, true),
          "Initial exit honors 7 DIP leading slop");
    check(!ShouldArmCompactTopOvershoot(232, vis_top - 1, vis_top, bar, false, true),
          "8 DIP outside trigger does not arm overshoot");
    check(!ShouldArmCompactTopOvershoot(700, vis_top - 1, vis_top, bar, false, false),
          "Inactive window never arms overshoot");
    check(ShouldKeepCompactOutsideTopOvershoot(true, true, 10, vis_top - 150, vis_top, 1280),
          "Armed overshoot keeps open up to 150 DIP across full window width");
    check(!ShouldKeepCompactOutsideTopOvershoot(true, true, 10, vis_top - 151, vis_top, 1280),
          "151 DIP above window exits overshoot");
    check(!ShouldKeepCompactOutsideTopOvershoot(false, true, 700, vis_top - 10, vis_top, 1280),
          "Without crossing top edge, cursor above window never activates overshoot");
    check(!ShouldKeepCompactOutsideTopOvershoot(true, false, 700, vis_top - 10, vis_top, 1280),
          "Window deactivation cancels overshoot");
  }

  // 6. Hard geometry invariants across 36 frames (240Hz) + Split View.
  const CompactHeaderRect card_orig{240, 8, 1032, 784};
  const CompactHeaderRect split_a{240, 8, 512, 784};
  const CompactHeaderRect split_b{760, 8, 512, 784};
  const CompactHeaderRect full_bar{240, 0, 1040, 34};
  for (int step = 0; step <= 36; ++step) {
    const double p = EvalCompactEaseInOut(static_cast<double>(step) / 36.0);
    const CompactTopbarState st =
        step == 0 ? CompactTopbarState::kHidden
                  : (step == 36 ? CompactTopbarState::kVisible
                                : CompactTopbarState::kRevealing);
    const CompactFrameGeometry geom =
        ComputeCompactFrameGeometry(0, full_bar, p, st);
    const CompactCardClip clip = ComputeCompactCardClip(geom.edge_y, card_orig);
    const CompactCardClip ca = ComputeCompactCardClip(geom.edge_y, split_a);
    const CompactCardClip cb = ComputeCompactCardClip(geom.edge_y, split_b);

    // Web card bounds/origin never change; clip bottom == card bottom; shadow/caption lockstep.
    check(clip.clip_local.bottom() == card_orig.height,
          "CCV clip bottom stays anchored to card height");
    check(clip.visible_card_in_frame.bottom() == card_orig.bottom(),
          "Visible card bottom never shifts");
    check(clip.visible_card_in_frame.y == geom.edge_y,
          "Visible card top equals exact curtain edge_y");
    if (geom.bar_visible) {
      check(geom.caption_clip_local.bottom() == geom.edge_y - geom.visible_top_y,
            "Caption clip bottom equals exact exposed titlebar height");
      check(geom.web_intercept_visual == geom.revealed_bar_visual,
            "web_intercept_visual matches revealed_bar_visual whenever bar is open");
    } else {
      check(geom.caption_clip_local.IsEmpty() &&
                geom.revealed_bar_visual.IsEmpty() &&
                geom.web_intercept_visual.IsEmpty() &&
                !geom.buttons_interactive && geom.caption_opacity == 0.0f,
            "Zero-travel frame keeps clip/intercept empty and buttons non-interactive");
    }
    check(ca.visible_card_in_frame.y == cb.visible_card_in_frame.y &&
              ca.visible_card_in_frame.y == geom.edge_y,
          "Split View panes share exact edge_y");
    if (step == 0) {
      check(geom.edge_y == 8 && clip.cut == 0 && !geom.bar_visible &&
                !geom.buttons_interactive && geom.web_intercept_visual.IsEmpty(),
            "Hidden state has cut=0, bar hidden, no intercept");
    }
    if (step == 36) {
      check(geom.edge_y == 34 && clip.cut == 26 && geom.bar_visible &&
                geom.buttons_interactive &&
                geom.web_intercept_visual == full_bar,
            "Visible state has cut=26, edge_y=34, full bar intercept");
    }
  }
  // Hiding mid-flight STILL protects clipped web pixels while disabling buttons.
  const CompactFrameGeometry hiding_mid =
      ComputeCompactFrameGeometry(0, full_bar, 0.5, CompactTopbarState::kHiding);
  check(hiding_mid.edge_y == 21 && hiding_mid.bar_visible &&
            !hiding_mid.buttons_interactive &&
            hiding_mid.web_intercept_visual == (CompactHeaderRect{240, 0, 1040, 21}),
        "kHiding at 50% blocks clicks on clipped web [0, 21) while buttons are non-interactive");
  // First frame of kRevealing at progress==0 must NEVER expose interactive buttons.
  const CompactFrameGeometry reveal_zero =
      ComputeCompactFrameGeometry(0, full_bar, 0.0, CompactTopbarState::kRevealing);
  check(!reveal_zero.bar_visible && !reveal_zero.buttons_interactive &&
            reveal_zero.revealed_bar_visual.IsEmpty() &&
            reveal_zero.web_intercept_visual.IsEmpty() &&
            reveal_zero.caption_opacity == 0.0f,
        "kRevealing at progress==0 keeps bar hidden and buttons non-interactive");
  // Early reveal (progress==0.25) intercepts clipped pixels but keeps buttons disabled.
  const CompactFrameGeometry reveal_early =
      ComputeCompactFrameGeometry(0, full_bar, 0.25, CompactTopbarState::kRevealing);
  check(reveal_early.bar_visible && !reveal_early.buttons_interactive &&
            reveal_early.web_intercept_visual == reveal_early.revealed_bar_visual &&
            !reveal_early.web_intercept_visual.IsEmpty(),
        "kRevealing at progress==0.25 intercepts clipped pixels without enabling buttons");
  // RevealPending (200ms hover delay) exposes 0px and intercepts 0px.
  const CompactFrameGeometry pending =
      ComputeCompactFrameGeometry(0, full_bar, 0.0, CompactTopbarState::kRevealPending);
  check(pending.edge_y == 8 && !pending.bar_visible &&
            !pending.buttons_interactive && pending.web_intercept_visual.IsEmpty(),
        "kRevealPending keeps bar invisible and non-intercepting");
  // Tiny card fully clipped by curtain.
  const CompactCardClip tiny = ComputeCompactCardClip(34, {240, 8, 100, 20});
  check(tiny.fully_clipped && tiny.cut == 20, "Card shorter than cut reports fully_clipped");
  // Split header fade-out removes 6 DIP sliver before progress == 1.0.
  check(ComputeCompactSplitHeaderOpacity(0.0) == 1.0f &&
            ComputeCompactSplitHeaderOpacity(0.25) == 0.5f &&
            ComputeCompactSplitHeaderOpacity(0.5) == 0.0f &&
            ComputeCompactSplitHeaderOpacity(1.0) == 0.0f,
        "Split header fades smoothly to 0 by midpoint");

  // 7. Static strip reservation, Snap Layouts, and top toolbar caption height.
  check(!ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                             false, false),
        "Normal web page uses Zen curtain, not static strip");
  check(ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                            true, false) &&
            ShouldReserveStaticWinControlsStrip(true, true, false, false, false, false,
                                                false, true),
        "Legacy HWND / Route D reserve static 34 DIP strip");
  check(!ShouldReserveStaticWinControlsStrip(true, true, true, false, false, false,
                                             true, true) &&
            !ShouldReserveStaticWinControlsStrip(true, true, false, true, false, false,
                                                 true, true),
        "Toolbar visible or fullscreen disables static strip");
  const CompactHeaderRect ltr_cap{1142, 0, 138, 34};
  const CompactHeaderRect rtl_cap{0, 0, 138, 34};
  check(IsInWin11SnapLayoutsZone(true, true, ltr_cap, 34, 1000, 120, false) &&
            !IsInWin11SnapLayoutsZone(false, true, ltr_cap, 34, 1000, 120, false) &&
            !IsInWin11SnapLayoutsZone(true, false, ltr_cap, 34, 1000, 120, false) &&
            IsInWin11SnapLayoutsZone(true, true, rtl_cap, 34, 280, 120, true),
        "Win11 Snap Layouts keep-open works in LTR and RTL");
  check(ComputeTopToolbarCaptionHeight(0, 1) == 39 &&
            ComputeTopToolbarCaptionHeight(8, 8) == 40,
        "Top toolbar caption height stays aligned");

  std::printf("POLICY_PROBE_PASS checks=%d\n", g_checks);
  return 0;
}
"""
    src_path = tmp_path / "policy_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "policy_probe")
    assert "POLICY_PROBE_PASS checks=" in out, out


def run_controller_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compiles and runs the REAL zan_compact_topbar_controller.cc state machine."""
    ctrl_cc = (ZAN_DIR / "zan_compact_topbar_controller.cc").read_text(encoding="utf-8")
    body_start = ctrl_cc.index("namespace zan {")
    ctrl_body = ctrl_cc[body_start:]

    src = f"""
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#include "zan_compact_header_policy.h"

#define FROM_HERE 0
struct POINT {{ long x = 0; long y = 0; }};
using HWND = void*;
inline constexpr int GA_ROOT = 2;

namespace mock_win {{
inline POINT g_cursor{{0, 0}};
inline HWND g_self_hwnd = reinterpret_cast<HWND>(0x1001);
inline HWND g_over_hwnd = reinterpret_cast<HWND>(0x1001);
inline HWND g_capture_hwnd = nullptr;
}}  // namespace mock_win

inline int GetCursorPos(POINT* p) {{ *p = mock_win::g_cursor; return 1; }}
inline int ScreenToClient(HWND, POINT*) {{ return 1; }}
inline HWND WindowFromPoint(POINT) {{ return mock_win::g_over_hwnd; }}
inline HWND GetAncestor(HWND h, int) {{ return h; }}
inline HWND GetCapture() {{ return mock_win::g_capture_hwnd; }}

namespace base {{
template <class T> struct raw_ptr {{
  T* p = nullptr;
  raw_ptr() = default;
  raw_ptr(T* ptr) : p(ptr) {{}}
  raw_ptr(std::nullptr_t) : p(nullptr) {{}}
  T* get() const {{ return p; }}
  T* operator->() const {{ return p; }}
  operator T*() const {{ return p; }}
  explicit operator bool() const {{ return p != nullptr; }}
}};
namespace i18n {{
inline bool g_rtl = false;
inline bool IsRTL() {{ return g_rtl; }}
}}  // namespace i18n
struct TimeDelta {{
  double ms = 0.0;
  double InMillisecondsF() const {{ return ms; }}
}};
inline constexpr TimeDelta Milliseconds(int ms) {{ return TimeDelta{{static_cast<double>(ms)}}; }}
struct TimeTicks {{
  double ms = 0.0;
  static inline double g_now_ms = 1000.0;
  static TimeTicks Now() {{ return TimeTicks{{g_now_ms}}; }}
}};
inline TimeDelta operator-(TimeTicks a, TimeTicks b) {{ return TimeDelta{{a.ms - b.ms}}; }}

template <class F, class Obj>
auto BindOnce(F fn, Obj* obj) {{
  return [fn, obj]() {{ (obj->*fn)(); }};
}}
template <class F, class Obj>
auto BindRepeating(F fn, Obj* obj) {{
  return [fn, obj]() {{ (obj->*fn)(); }};
}}
template <class T> T* Unretained(T* p) {{ return p; }}

struct OneShotTimer {{
  bool running = false;
  double due_ms = 0.0;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  void Start(int, TimeDelta d, std::function<void()> f) {{
    running = true;
    due_ms = TimeTicks::g_now_ms + d.ms;
    cb = std::move(f);
  }}
  void FireIfDue() {{
    if (running && TimeTicks::g_now_ms >= due_ms) {{
      auto f = std::move(cb);
      running = false;
      if (f) f();
    }}
  }}
}};
struct RepeatingTimer {{
  bool running = false;
  double period_ms = 50.0;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  void Start(int, TimeDelta d, std::function<void()> f) {{
    running = true;
    period_ms = d.ms;
    cb = std::move(f);
  }}
  void Tick() {{
    if (running && cb) cb();
  }}
}};
}}  // namespace base

namespace gfx {{
using NativeWindow = void*;
struct Point {{
  int x_ = 0, y_ = 0;
  Point() = default;
  Point(int x, int y) : x_(x), y_(y) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
}};
struct Animation {{
  static inline bool g_rich = true;
  static inline bool g_reduced = false;
  static bool ShouldRenderRichAnimation() {{ return g_rich; }}
  static bool PrefersReducedMotion() {{ return g_reduced; }}
}};
}}  // namespace gfx

namespace ui {{
enum class EventType {{
  kMouseEntered, kMouseMoved, kMousePressed, kMouseExited,
  kTouchPressed, kTouchMoved, kKeyPressed,
}};
enum {{
  EF_LEFT_MOUSE_BUTTON = 1,
  EF_RIGHT_MOUSE_BUTTON = 2,
  EF_MIDDLE_MOUSE_BUTTON = 4,
}};
enum KeyboardCode {{ VKEY_Y = 89, VKEY_ESCAPE = 27 }};

struct KeyEvent;
struct LocatedEvent;
struct Event {{
  EventType t = EventType::kMouseMoved;
  int fl = 0;
  gfx::Point loc;
  bool located = true;
  KeyboardCode kc = VKEY_Y;
  bool repeat = false, alt = false, shift = false, ctrl = false;
  EventType type() const {{ return t; }}
  int flags() const {{ return fl; }}
  bool IsLocatedEvent() const {{ return located; }}
  const KeyEvent* AsKeyEvent() const;
  const LocatedEvent* AsLocatedEvent() const;
}};
struct KeyEvent : Event {{
  bool is_repeat() const {{ return repeat; }}
  KeyboardCode key_code() const {{ return kc; }}
  bool IsAltDown() const {{ return alt; }}
  bool IsShiftDown() const {{ return shift; }}
  bool IsControlDown() const {{ return ctrl; }}
}};
struct LocatedEvent : Event {{
  gfx::Point root_location() const {{ return loc; }}
}};
inline const KeyEvent* Event::AsKeyEvent() const {{ return static_cast<const KeyEvent*>(this); }}
inline const LocatedEvent* Event::AsLocatedEvent() const {{ return static_cast<const LocatedEvent*>(this); }}

struct EventObserver {{
  virtual ~EventObserver() = default;
  virtual void OnEvent(const Event& event) = 0;
}};

struct Compositor;
struct CompositorAnimationObserver {{
  virtual ~CompositorAnimationObserver() = default;
  virtual void OnAnimationStep(base::TimeTicks timestamp) = 0;
  virtual void OnCompositingShuttingDown(Compositor* compositor) = 0;
}};
struct Compositor {{
  std::vector<CompositorAnimationObserver*> observers;
  void AddAnimationObserver(CompositorAnimationObserver* o) {{ observers.push_back(o); }}
  void RemoveAnimationObserver(CompositorAnimationObserver* o) {{
    std::erase(observers, o);
  }}
  void Step(double ms) {{
    base::TimeTicks::g_now_ms = ms;
    auto copy = observers;
    for (auto* o : copy) o->OnAnimationStep(base::TimeTicks{{ms}});
  }}
}};
}}  // namespace ui

namespace display {{
struct Screen {{
  static Screen* Get() {{ static Screen s; return &s; }}
  gfx::Point GetCursorScreenPoint() const {{
    return gfx::Point(mock_win::g_cursor.x, mock_win::g_cursor.y);
  }}
}};
namespace win {{
struct ScreenWin {{
  gfx::Point ClientToDIPPoint(HWND, const gfx::Point& p) const {{ return p; }}
}};
inline ScreenWin* GetScreenWin() {{ static ScreenWin s; return &s; }}
}}  // namespace win
}}  // namespace display

namespace views {{
struct EventMonitor {{
  static std::unique_ptr<EventMonitor> CreateWindowMonitor(
      ui::EventObserver*, gfx::NativeWindow, std::initializer_list<ui::EventType>) {{
    return std::make_unique<EventMonitor>();
  }}
}};
struct View {{
  int w = 1280;
  int width() const {{ return w; }}
  static void ConvertPointFromScreen(const View*, gfx::Point*) {{}}
  static void ConvertPointFromWidget(const View*, gfx::Point*) {{}}
}};
struct Widget {{
  bool active = true;
  bool mouse_down = false;
  bool capture = false;
  ui::Compositor comp;
  ui::Compositor* comp_ptr = &comp;
  bool IsActive() const {{ return active; }}
  bool IsMouseButtonDown() const {{ return mouse_down; }}
  bool HasCapture() const {{ return capture; }}
  ui::Compositor* GetCompositor() {{ return comp_ptr; }}
}};
inline HWND HWNDForWidget(Widget*) {{ return mock_win::g_self_hwnd; }}
}}  // namespace views

namespace zan {{
class ZanCompactTopbarController : public ui::EventObserver,
                                   public ui::CompositorAnimationObserver {{
 public:
  class Delegate {{
   public:
    virtual ~Delegate() = default;
    virtual views::View* GetFrameView() = 0;
    virtual views::Widget* GetFrameWidget() = 0;
    virtual bool IsCompactTopbarMode() const = 0;
    virtual bool IsFrameMaximized() const = 0;
    virtual int GetFrameWindowTopY() const = 0;
    virtual CompactHeaderRect GetCompactBarVisualRect() const = 0;
    virtual CompactHeaderRect GetCaptionButtonsVisualRect() const = 0;
    virtual bool IsPointOnMaximizeButton(const gfx::Point& pt_in_frame) const = 0;
    virtual void OnCompactGeometryUpdated(const CompactFrameGeometry& geom) = 0;
  }};
  explicit ZanCompactTopbarController(Delegate* delegate);
  ~ZanCompactTopbarController() override;
  void Start(gfx::NativeWindow native_window);
  void Stop();
  void SyncModeAndLayout();
  void OnWindowActivationChanged(bool active);
  void ResetImmediate();
  CompactTopbarState state() const {{ return state_; }}
  double progress() const {{ return progress_; }}
  const CompactFrameGeometry& geometry() const {{ return geometry_; }}
  void OnEvent(const ui::Event& event) override;
  void OnAnimationStep(base::TimeTicks timestamp) override;
  void OnCompositingShuttingDown(ui::Compositor* compositor) override;

  // Test accessors for timers.
  void FireTimers() {{ reveal_delay_timer_.FireIfDue(); hide_delay_timer_.FireIfDue(); }}
  void TickExitPoll() {{ exit_poll_timer_.Tick(); }}
  bool IsObservingCompositor() const {{ return compositor_ != nullptr; }}

 private:
  static double NowMs();
  static bool ShouldAnimate();
  void StartRevealDelay();
  void OnRevealDelayFired();
  void StartHideDelay();
  void OnHideDelayFired();
  void BeginRevealAnimation(CompactRevealSource source, bool immediate);
  void BeginHideAnimation(bool immediate);
  void FinishHiddenState();
  void AttachCompositorObserver();
  void DetachCompositorObserver();
  void StartExitPoll();
  void StopExitPoll();
  void CheckExitPoll();
  void PushGeometry(bool force = false);
  void UpdateMaxButtonHoverState(const gfx::Point& pt_in_frame);
  gfx::Point GetLiveCursorInFrame(bool* out_on_external_window = nullptr) const;
  bool EvaluateLiveCursorKeepOpen(bool* out_on_trigger = nullptr) const;
  bool IsMouseButtonDown(const ui::Event* event = nullptr) const;
  bool IsNativeDragOrCaptureActive() const;

  base::raw_ptr<Delegate> delegate_;
  std::unique_ptr<views::EventMonitor> monitor_;
  base::raw_ptr<ui::Compositor> compositor_ = nullptr;
  CompactTopbarState state_ = CompactTopbarState::kHidden;
  CompactRevealSource reveal_source_ = CompactRevealSource::kNone;
  CompactCurtainAnimation animation_;
  CompactFrameGeometry geometry_;
  double progress_ = 0.0;
  bool crossed_top_edge_ = false;
  bool last_hovered_max_button_ = false;
  bool suppress_hover_until_exit_ = false;
  bool suppress_touch_move_reveal_ = false;
  bool has_pushed_geometry_ = false;
  base::OneShotTimer reveal_delay_timer_;
  base::OneShotTimer hide_delay_timer_;
  base::RepeatingTimer exit_poll_timer_;
}};
}}  // namespace zan

{ctrl_body}

struct MockDelegate : zan::ZanCompactTopbarController::Delegate {{
  views::View frame;
  views::Widget widget;
  bool compact = true;
  bool maximized = false;
  int win_top_y = 1;
  zan::CompactHeaderRect bar{{240, 0, 1040, 34}};
  zan::CompactHeaderRect cap{{1142, 0, 138, 34}};
  zan::CompactFrameGeometry last_geom;
  int geom_updates = 0;

  views::View* GetFrameView() override {{ return &frame; }}
  views::Widget* GetFrameWidget() override {{ return &widget; }}
  bool IsCompactTopbarMode() const override {{ return compact; }}
  bool IsFrameMaximized() const override {{ return maximized; }}
  int GetFrameWindowTopY() const override {{ return win_top_y; }}
  zan::CompactHeaderRect GetCompactBarVisualRect() const override {{ return bar; }}
  zan::CompactHeaderRect GetCaptionButtonsVisualRect() const override {{ return cap; }}
  bool IsPointOnMaximizeButton(const gfx::Point& p) const override {{
    return p.x() >= 1188 && p.x() < 1234 && p.y() >= 1 && p.y() < 34;
  }}
  void OnCompactGeometryUpdated(const zan::CompactFrameGeometry& g) override {{
    last_geom = g;
    ++geom_updates;
  }}
}};

static int g_checks = 0;
static void check(bool cond, const char* msg) {{
  ++g_checks;
  if (!cond) {{
    std::fprintf(stderr, "FAIL: %s\\n", msg);
    std::exit(1);
  }}
}}

int main() {{
  using namespace zan;
  MockDelegate del;
  ZanCompactTopbarController ctrl(&del);
  ctrl.Start(reinterpret_cast<gfx::NativeWindow>(0x2002));
  ctrl.SyncModeAndLayout();

  auto move = [&](int x, int y) {{
    mock_win::g_cursor = {{x, y}};
    ui::Event ev;
    ev.t = ui::EventType::kMouseMoved;
    ev.loc = gfx::Point(x, y);
    ctrl.OnEvent(ev);
  }};

  // 1. Quick brush across top 8 DIP (<200ms) produces ZERO animation.
  base::TimeTicks::g_now_ms = 1000.0;
  move(600, 4);
  check(ctrl.state() == CompactTopbarState::kRevealPending && ctrl.progress() == 0.0 &&
            !ctrl.IsObservingCompositor(),
        "Entering top 8 DIP enters kRevealPending with 0 progress");
  base::TimeTicks::g_now_ms = 1100.0;
  move(600, 120);
  check(ctrl.state() == CompactTopbarState::kHidden && ctrl.progress() == 0.0,
        "Leaving before 200ms cancels reveal cleanly with zero animation");

  // 2. Sustained hover for 200ms starts 150ms cubic-bezier opening on BeginMainFrame.
  base::TimeTicks::g_now_ms = 2000.0;
  move(600, 3);
  base::TimeTicks::g_now_ms = 2200.0;
  ctrl.FireTimers();
  check(ctrl.state() == CompactTopbarState::kRevealing && ctrl.IsObservingCompositor(),
        "200ms hover delay transitions into kRevealing with compositor observer");
  del.widget.comp.Step(2275.0);
  check(ctrl.state() == CompactTopbarState::kRevealing &&
            std::fabs(ctrl.progress() - 0.5) < 1e-5 && del.last_geom.edge_y == 21,
        "Midpoint of 150ms animation reaches progress 0.5 and edge_y=21");
  del.widget.comp.Step(2350.0);
  check(ctrl.state() == CompactTopbarState::kVisible && ctrl.progress() == 1.0 &&
            del.last_geom.edge_y == 34 && !ctrl.IsObservingCompositor(),
        "End of 150ms animation settles in kVisible, edge_y=34, observer detached");

  // 3. Outside-window top overshoot (up to 150 DIP) keeps open; 151 DIP hides after 200ms.
  base::TimeTicks::g_now_ms = 2400.0;
  mock_win::g_cursor = {{600, -100}};
  {{
    ui::Event ex; ex.t = ui::EventType::kMouseExited; ex.located = false;
    ctrl.OnEvent(ex);
  }}
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kVisible,
        "Cursor 100 DIP above top edge keeps topbar open");
  mock_win::g_cursor = {{600, -151}};
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kHidePending,
        "Cursor 151 DIP above top edge arms 200ms hide delay");
  base::TimeTicks::g_now_ms = 2600.0;
  ctrl.FireTimers();
  check(ctrl.state() == CompactTopbarState::kHiding && ctrl.IsObservingCompositor(),
        "200ms hide delay enters kHiding");

  // 4. Mid-flight reversal during kHiding smoothly reverses without 200ms delay.
  del.widget.comp.Step(2675.0);
  check(ctrl.state() == CompactTopbarState::kHiding && std::fabs(ctrl.progress() - 0.5) < 1e-5,
        "kHiding reaches 0.5 at 75ms");
  move(600, 10);
  check(ctrl.state() == CompactTopbarState::kRevealing,
        "Re-entering during kHiding reverses immediately to kRevealing");
  del.widget.comp.Step(2750.0);
  check(ctrl.state() == CompactTopbarState::kVisible && ctrl.progress() == 1.0,
        "Shortened reversal completes in 75ms back to kVisible");

  // 5. Win11 Snap Layouts keep-open on external window beneath Maximize.
  move(1205, 16);
  mock_win::g_over_hwnd = reinterpret_cast<HWND>(0x9999);
  mock_win::g_cursor = {{1100, 120}};
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kVisible,
        "Hovering Maximize then moving to external Snap popup keeps topbar open");
  mock_win::g_over_hwnd = mock_win::g_self_hwnd;
  move(600, 200);
  check(ctrl.state() == CompactTopbarState::kHidePending,
        "Returning to web content arms 200ms hide delay");
  base::TimeTicks::g_now_ms = 2950.0;
  ctrl.FireTimers();
  del.widget.comp.Step(3100.0);
  check(ctrl.state() == CompactTopbarState::kHidden && ctrl.progress() == 0.0,
        "Hide completes to kHidden");

  // 6. Alt+Shift+Y skips 200ms delay & ignores stationary mouse; Esc dismisses.
  base::TimeTicks::g_now_ms = 4000.0;
  mock_win::g_cursor = {{600, 300}};
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  check(ctrl.state() == CompactTopbarState::kRevealing, "Alt+Shift+Y skips 200ms delay");
  del.widget.comp.Step(4150.0);
  ctrl.TickExitPoll();
  check(ctrl.state() == CompactTopbarState::kVisible,
        "Keyboard reveal is never dismissed by stationary mouse");
  {{
    ui::Event esc; esc.t = ui::EventType::kKeyPressed; esc.located = false;
    esc.kc = ui::VKEY_ESCAPE;
    ctrl.OnEvent(esc);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding, "Esc starts hiding");
  del.widget.comp.Step(4300.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Esc hide completes");

  // 7. Reduced Motion snaps immediately.
  gfx::Animation::g_reduced = true;
  base::TimeTicks::g_now_ms = 5000.0;
  {{
    ui::Event touch; touch.t = ui::EventType::kTouchPressed;
    touch.loc = gfx::Point(600, 12);
    ctrl.OnEvent(touch);
  }}
  check(ctrl.state() == CompactTopbarState::kVisible && ctrl.progress() == 1.0 &&
            !ctrl.IsObservingCompositor(),
        "Reduced Motion touch reveal snaps straight to kVisible with 0 observer");
  ctrl.OnWindowActivationChanged(false);
  check(ctrl.state() == CompactTopbarState::kHidden && ctrl.progress() == 0.0,
        "Deactivation dismisses immediately under Reduced Motion");
  gfx::Animation::g_reduced = false;
  del.widget.active = true;

  // 8. P2-1a: Alt+Shift+Y active hide suppresses hover reversal on 1-DIP move at y=10.
  base::TimeTicks::g_now_ms = 6000.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(6150.0);
  check(ctrl.state() == CompactTopbarState::kVisible, "Alt+Shift+Y opened topbar");
  move(600, 10);
  base::TimeTicks::g_now_ms = 6200.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding, "Alt+Shift+Y starts hiding");
  del.widget.comp.Step(6250.0);
  move(601, 10);
  check(ctrl.state() == CompactTopbarState::kHiding,
        "1-DIP move at y=10 50ms after Alt+Shift+Y hide does not reverse into reveal");
  del.widget.comp.Step(6400.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Alt+Shift+Y hide completes");
  move(600, 120);

  // 9. P2-1b: Escape + mouse exit outside window (y=-180) clears suppression on re-entry.
  base::TimeTicks::g_now_ms = 7000.0;
  move(600, 4);
  base::TimeTicks::g_now_ms = 7200.0;
  ctrl.FireTimers();
  del.widget.comp.Step(7350.0);
  check(ctrl.state() == CompactTopbarState::kVisible, "Hover opened topbar");
  {{
    ui::Event esc; esc.t = ui::EventType::kKeyPressed; esc.located = false;
    esc.kc = ui::VKEY_ESCAPE;
    ctrl.OnEvent(esc);
  }}
  del.widget.comp.Step(7500.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Escape finished hiding");
  // Still inside bar: stays suppressed until exiting trigger & bar.
  move(601, 4);
  check(ctrl.state() == CompactTopbarState::kHidden,
        "Post-Escape hover inside trigger stays suppressed");
  // Exit window far above (y=-180): clears suppression so re-entering y=4 arms reveal.
  mock_win::g_cursor = {{600, -180}};
  {{
    ui::Event ex; ex.t = ui::EventType::kMouseExited; ex.located = false;
    ctrl.OnEvent(ex);
  }}
  move(600, 4);
  check(ctrl.state() == CompactTopbarState::kRevealPending,
        "Re-entering y=4 after exiting window (y=-180) arms reveal again");
  move(600, 120);
  check(ctrl.state() == CompactTopbarState::kHidden, "Cancelled pending reveal");

  // 10. P2-1c: Mid-animation click on exposed web (y=30 when edge_y=21) dismisses topbar.
  base::TimeTicks::g_now_ms = 8000.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(8075.0);
  check(ctrl.state() == CompactTopbarState::kRevealing && del.last_geom.edge_y == 21,
        "Mid-reveal reached edge_y=21");
  // Clicking inside revealed bar (y=10) keeps revealing.
  {{
    ui::Event press; press.t = ui::EventType::kMousePressed;
    press.loc = gfx::Point(600, 10);
    ctrl.OnEvent(press);
  }}
  check(ctrl.state() == CompactTopbarState::kRevealing,
        "Click inside revealed_bar_visual (y=10 < 21) does not dismiss");
  // Clicking exposed web below edge_y (y=30 >= 21, still < full bar 34) dismisses!
  {{
    ui::Event press; press.t = ui::EventType::kMousePressed;
    press.loc = gfx::Point(600, 30);
    ctrl.OnEvent(press);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding,
        "Click on exposed web (y=30 when edge_y=21) dismisses animating topbar");
  del.widget.comp.Step(8200.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Outside-click hide completes");

  // 11. P2-2: Null compositor during mid-flight reversal detaches previous observer.
  base::TimeTicks::g_now_ms = 9000.0;
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(9075.0);
  check(ctrl.state() == CompactTopbarState::kRevealing &&
            ctrl.IsObservingCompositor() && del.widget.comp.observers.size() == 1,
        "Animating topbar holds 1 observer on active compositor");
  del.widget.comp_ptr = nullptr;
  {{
    ui::Event esc; esc.t = ui::EventType::kKeyPressed; esc.located = false;
    esc.kc = ui::VKEY_ESCAPE;
    ctrl.OnEvent(esc);
  }}
  check(ctrl.state() == CompactTopbarState::kHidden &&
            !ctrl.IsObservingCompositor() && del.widget.comp.observers.empty(),
        "Null compositor reversal snaps to kHidden AND detaches prior compositor observer");
  del.widget.comp_ptr = &del.widget.comp;

  // 12. R2 P2-1a: Esc / Alt+Shift+Y -> single top-edge kMouseExited(y=-1) ->
  //     wait outside -> kMouseEntered + kMouseMoved(y=4) for 200ms reveals again.
  for (bool use_alt_y : {{false, true}}) {{
    base::TimeTicks::g_now_ms += 1000.0;
    ctrl.ResetImmediate();
    move(600, 120);
    {{
      ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
      key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
      ctrl.OnEvent(key);
    }}
    del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
    check(ctrl.state() == CompactTopbarState::kVisible, "Opened topbar for near-exit test");
    move(600, 4);
    {{
      ui::Event dismiss; dismiss.t = ui::EventType::kKeyPressed; dismiss.located = false;
      dismiss.kc = use_alt_y ? ui::VKEY_Y : ui::VKEY_ESCAPE;
      dismiss.alt = use_alt_y; dismiss.shift = use_alt_y;
      ctrl.OnEvent(dismiss);
    }}
    del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
    check(ctrl.state() == CompactTopbarState::kHidden, "Keyboard dismiss finished hiding");
    // Single top-edge exit at y=-1 (within 150 DIP overshoot): must NOT immediately re-open,
    // AND must clear suppression so returning from above reveals after 200ms!
    mock_win::g_cursor = {{600, -1}};
    {{
      ui::Event ex; ex.t = ui::EventType::kMouseExited; ex.located = false;
      ctrl.OnEvent(ex);
    }}
    check(ctrl.state() == CompactTopbarState::kHidden,
          "Top-edge exit at y=-1 right after keyboard dismiss stays hidden");
    base::TimeTicks::g_now_ms += 300.0;
    mock_win::g_cursor = {{600, 4}};
    {{
      ui::Event en; en.t = ui::EventType::kMouseEntered; en.loc = gfx::Point(600, 4);
      ctrl.OnEvent(en);
    }}
    move(600, 4);
    check(ctrl.state() == CompactTopbarState::kRevealPending,
          "Returning from above to y=4 after near-edge exit arms reveal");
    base::TimeTicks::g_now_ms += 200.0;
    ctrl.FireTimers();
    check(ctrl.state() == CompactTopbarState::kRevealing,
          "Hovering 200ms after returning from above opens topbar");
    del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
    check(ctrl.state() == CompactTopbarState::kVisible, "Near-exit return reached kVisible");
  }}

  // 13. R2 P2-1b: Outside mouse press at y=160 dismisses WITHOUT setting hover suppression,
  //     so moving straight to y=4 next reveals normally.
  base::TimeTicks::g_now_ms += 500.0;
  {{
    ui::Event press; press.t = ui::EventType::kMousePressed;
    press.loc = gfx::Point(600, 160);
    ctrl.OnEvent(press);
  }}
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Outside press at y=160 dismissed topbar");
  move(600, 4);
  check(ctrl.state() == CompactTopbarState::kRevealPending,
        "Moving to y=4 right after outside click at y=160 arms reveal");
  base::TimeTicks::g_now_ms += 200.0;
  ctrl.FireTimers();
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
  check(ctrl.state() == CompactTopbarState::kVisible, "Post-outside-click hover opened topbar");

  // 14. R2 P2-2: Same-finger touch dismiss at y=14 (edge=13) + 8ms kTouchMoved(y=15)
  //     must stay hiding; a subsequent fresh kTouchPressed(y=10) reveals normally.
  base::TimeTicks::g_now_ms += 500.0;
  ctrl.ResetImmediate();
  {{
    ui::Event key; key.t = ui::EventType::kKeyPressed; key.located = false;
    key.kc = ui::VKEY_Y; key.alt = true; key.shift = true;
    ctrl.OnEvent(key);
  }}
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 45.0);
  check(ctrl.state() == CompactTopbarState::kRevealing && del.last_geom.edge_y < 14,
        "45ms reveal has edge_y < 14 (exposed web at y=14)");
  {{
    ui::Event tp; tp.t = ui::EventType::kTouchPressed; tp.loc = gfx::Point(600, 14);
    ctrl.OnEvent(tp);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding,
        "Touch press on exposed web at y=14 starts hiding");
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 8.0);
  {{
    ui::Event tm; tm.t = ui::EventType::kTouchMoved; tm.loc = gfx::Point(600, 15);
    ctrl.OnEvent(tm);
  }}
  check(ctrl.state() == CompactTopbarState::kHiding,
        "Same-finger kTouchMoved drift to y=15 stays hiding");
  del.widget.comp.Step(base::TimeTicks::g_now_ms + 150.0);
  check(ctrl.state() == CompactTopbarState::kHidden, "Touch-dismiss hide completes");
  {{
    ui::Event tp2; tp2.t = ui::EventType::kTouchPressed; tp2.loc = gfx::Point(600, 10);
    ctrl.OnEvent(tp2);
  }}
  check(ctrl.state() == CompactTopbarState::kRevealing,
        "Fresh kTouchPressed at y=10 opens topbar normally");

  std::printf("CONTROLLER_PROBE_PASS checks=%d\\n", g_checks);
  return 0;
}}
"""
    src_path = tmp_path / "controller_probe.cc"
    src_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, src_path, tmp_path / "controller_probe")
    assert "CONTROLLER_PROBE_PASS checks=" in out, out


def check_m159_overlay_headers() -> None:
    """Verify no overlay source includes the removed M159 native_widget_types.h header."""
    overlay_root = REPO_ROOT / "engine/overlay"
    bad_hits: list[str] = []
    for suffix in (".h", ".cc", ".mm"):
        for path in sorted(overlay_root.rglob(f"*{suffix}")):
            if not path.is_file():
                continue
            for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                if '#include "ui/gfx/native_widget_types.h"' in line:
                    bad_hits.append(f"{path.relative_to(REPO_ROOT)}:{lineno}")
    assert not bad_hits, (
        "Chromium M159 removed ui/gfx/native_widget_types.h; "
        "use ui/gfx/native_ui_types.h instead: " + ", ".join(bad_hits)
    )



def main() -> None:
    check_m159_overlay_headers()
    compiler = cxx_compiler()
    probes = (
        run_policy_probe,
        run_controller_probe,
    )
    with tempfile.TemporaryDirectory() as td:
        tmp = pathlib.Path(td)

        def _run(probe):
            probe_dir = tmp / probe.__name__
            probe_dir.mkdir()
            probe(compiler, probe_dir)

        # Cap at 2 workers so Lane B stays within 4 CPUs alongside Lane A on Windows runners.
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            futs = [pool.submit(_run, probe) for probe in probes]
            for fut in futs:
                fut.result()
    print("COMPACT_HEADER_POLICY_TEST_PASS")


if __name__ == "__main__":
    main()
