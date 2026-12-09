#!/usr/bin/env python3
"""Offline C++20 regression test for Windows Compact Header policy, Aura targeter
lifecycle across M159 frame replacement, Snap Layouts live re-adjudication, and
LTR/RTL symmetry.

Compiles and executes three layers under `-std=c++20 -Wall -Wextra -Werror`
(plus ASan/UBSan on POSIX):
  1. Pure `zan_compact_header_policy.h`:
     - Upward/left/right/downward cursor exits, maximized WindowTopY, empty rect.
     - Mirrored LTR & RTL pair for `ComputeCompactHeaderLogicalBounds` +
       `MirrorCompactHeaderRect` (verifying RTL 240 DIP sidebar in 1280 DIP
       window produces 1040 DIP header at visual `[0, 1040)`, never width 0!).
     - Mirrored LTR & RTL pair for `IsInWin11SnapLayoutsZone`.
     - `ShouldInterceptCompactHeaderEvent` & `ComputeCompactSlideOffsetY`.
  2. Real extracted `BrowserFrameViewWin::ZanCompactHeaderTargeter` from
     `apply-patches.mjs`:
     - Replays M159 `NonClientView::SetFrameView` add-new-before-remove-old
       sequence (`Bind(w, f1) -> Bind(w, f2) -> Unbind(f1)`) and asserts `f2`
       STILL intercepts events, then `Unbind(f2)` restores `prev_targeter_`.
     - Verifies `prev_targeter_` forwarding for non-intercepted events and clean
       `OnWindowDestroying` map teardown.
  3. Real extracted `BrowserFrameViewWin::ZanCompactHoverMonitor` (`OnEvent`,
     `EvaluateLiveCursorShouldKeepOpen`, `OnHideTimerFired`, `CheckCompactExit`):
     - Replays Astra R1's exact Snap Layouts sequence: browser mouse move at
       `y=42` arms `hide_timer_`, cursor moves into external Snap flyout at
       `y=60` -> `CheckCompactExit()` stops `hide_timer_` (`timer_still_armed=0`),
       AND even if `OnHideTimerFired()` fires directly while cursor is in Snap,
       live re-adjudication keeps the header open; leaving Snap hides it.
  4. Real `apply-patches.mjs` V7 generated output assertions (no tautologies).
"""

import os
import pathlib
import platform
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine" / "overlay" / "chrome" / "browser" / "ui" / "zan"
PATCHES_MJS = ROOT / "engine" / "scripts" / "apply-patches.mjs"


def compile_and_run(compiler: str, src_path: pathlib.Path, exe_path: pathlib.Path) -> str:
    cmd = [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror"]
    if platform.system() in ("Darwin", "Linux"):
        cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    cmd += [f"-I{ZAN_DIR}", str(src_path), "-o", str(exe_path)]
    subprocess.run(cmd, check=True)
    res = subprocess.run([str(exe_path)], check=True, capture_output=True, text=True)
    return res.stdout.strip()


def run_policy_probe(compiler: str, tmp_path: pathlib.Path) -> None:
    src = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "zan_compact_header_policy.h"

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
  const CompactHeaderRect bar{240, 0, 1040, 38};
  const CompactHeaderRect cap_btns{1142, 0, 138, 38};

  // 1. Inside bar & hysteresis -> keep open
  check(ShouldKeepCompactHeaderOpen({600, 16, 0, bar, 8, false}),
        "Inside revealed compact header keeps bar open");
  check(ShouldKeepCompactHeaderOpen({600, 46, 0, bar, 8, false}),
        "Inside 8 DIP bottom hysteresis keeps bar open");

  // 2. P1 #2: Moving cursor UPWARD above window -> MUST close
  check(!ShouldKeepCompactHeaderOpen({600, -1, 0, bar, 8, false}),
        "Cursor 1 DIP above window must close compact header");
  check(!ShouldKeepCompactHeaderOpen({600, -30, 0, bar, 8, false}),
        "Cursor 30 DIP (45px @ 150%) above window must close compact header");
  const CompactHeaderRect max_bar{240, 8, 1040, 38};
  check(!ShouldKeepCompactHeaderOpen({600, 7, 8, max_bar, 8, false}),
        "Cursor above maximized WindowTopY must close compact header");
  check(ShouldKeepCompactHeaderOpen({600, 8, 8, max_bar, 8, false}),
        "Cursor at maximized WindowTopY keeps bar open");

  // 3. Left/right/downward exits -> close
  check(!ShouldKeepCompactHeaderOpen({239, 16, 0, bar, 8, false}),
        "Cursor moving left into sidebar closes compact header");
  check(!ShouldKeepCompactHeaderOpen({1280, 16, 0, bar, 8, false}),
        "Cursor moving right past window edge closes compact header");
  check(!ShouldKeepCompactHeaderOpen({600, 47, 0, bar, 8, false}),
        "Cursor below hysteresis band closes compact header");
  check(!ShouldKeepCompactHeaderOpen({600, 16, 0, CompactHeaderRect{}, 8, false}),
        "Empty bar rect never stays open");

  // 4. Mirrored LTR & RTL compact header bounds (1280 DIP window, 240 DIP sidebar)
  const CompactHeaderRect ltr_sidebar{0, 0, 240, 800};
  const CompactHeaderRect rtl_sidebar{1040, 0, 240, 800};
  const CompactHeaderRect ltr_logical =
      ComputeCompactHeaderLogicalBounds(1280, 1, 32, ltr_sidebar, true, false);
  const CompactHeaderRect rtl_logical =
      ComputeCompactHeaderLogicalBounds(1280, 1, 32, rtl_sidebar, true, true);
  const CompactHeaderRect ltr_visual = MirrorCompactHeaderRect(ltr_logical, 1280, false);
  const CompactHeaderRect rtl_visual = MirrorCompactHeaderRect(rtl_logical, 1280, true);
  check(ltr_logical.x == 240 && ltr_logical.width == 1040 && ltr_logical.y == 1 && ltr_logical.height == 32,
        "LTR logical bounds start after 240 DIP sidebar with width 1040");
  check(ltr_visual.x == 240 && ltr_visual.width == 1040,
        "LTR visual bounds span [240, 1280)");
  check(rtl_logical.x == 240 && rtl_logical.width == 1040,
        "RTL logical bounds match LTR inset so Views GetMirroredRect places it left of RTL sidebar");
  check(rtl_visual.x == 0 && rtl_visual.width == 1040 && rtl_visual.right() == 1040,
        "RTL visual bounds span [0, 1040) (never width 0!)");
  // Hidden sidebar -> full width in both LTR & RTL
  const CompactHeaderRect rtl_hidden =
      ComputeCompactHeaderLogicalBounds(1280, 1, 32, CompactHeaderRect{}, false, true);
  check(rtl_hidden.x == 0 && rtl_hidden.width == 1280,
        "RTL collapsed sidebar produces full 1280 DIP header");

  // 5. Mirrored LTR & RTL Win11 Snap Layouts keep-open zone
  check(IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 1100, 120, false),
        "LTR external Win11 Snap Layouts flyout beneath Maximize stays open");
  check(!IsInWin11SnapLayoutsZone(false, true, cap_btns, 38, 1100, 120, false),
        "Snap zone ignored if Maximize was not hovered");
  check(!IsInWin11SnapLayoutsZone(true, false, cap_btns, 38, 1100, 120, false),
        "Cursor over our own browser window is NOT Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 1100, -30, false),
        "Moving upward above window is NEVER Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 600, 120, false),
        "LTR external window far left of caption buttons is NOT Snap Layouts");
  check(!IsInWin11SnapLayoutsZone(true, true, cap_btns, 38, 1100, 400, false),
        "External window far below Snap Layouts reach is NOT Snap Layouts");
  // RTL mirrored buttons at [0, 138): Snap flyout extends rightward to 138 + 240 = 378
  const CompactHeaderRect rtl_cap_btns{0, 0, 138, 38};
  check(IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 38, 180, 120, true),
        "RTL external Win11 Snap Layouts flyout extending right of top-left Maximize stays open");
  check(IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 38, 378, 120, true),
        "RTL Snap Layouts right edge (+240 DIP) accepted");
  check(!IsInWin11SnapLayoutsZone(true, true, rtl_cap_btns, 38, 420, 120, true),
        "RTL external window far right of Snap Layouts reach is rejected");
  check(ShouldKeepCompactHeaderOpen({180, 120, 0, rtl_visual, 8, true}),
        "Snap Layouts keep-open flag keeps compact header open in RTL");

  // 6. P1 #3: Aura WindowTargeter interception
  check(ShouldInterceptCompactHeaderEvent(true, true, true, bar, 600, 16),
        "Revealed compact header intercepts blank-area events before WebContents");
  check(ShouldInterceptCompactHeaderEvent(true, true, true, bar, 1200, 16),
        "Revealed compact header intercepts caption-button events to widget");
  check(!ShouldInterceptCompactHeaderEvent(true, true, true, bar, 200, 16),
        "Events over sidebar are NOT intercepted");
  check(!ShouldInterceptCompactHeaderEvent(true, true, true, bar, 600, 38),
        "Events below compact header go straight to WebContents");
  check(!ShouldInterceptCompactHeaderEvent(true, false, true, bar, 600, 16),
        "Once revealed=false (even mid-slide-out animation), events pass straight to WebContents");
  check(!ShouldInterceptCompactHeaderEvent(false, true, true, bar, 600, 16),
        "Non-compact mode never intercepts");
  check(!ShouldInterceptCompactHeaderEvent(true, true, false, bar, 600, 16),
        "Hidden topbar view never intercepts");

  // 7. Slide animation offset math
  check(ComputeCompactSlideOffsetY(true, 38) == 0.0f, "Revealed slide offset is 0");
  check(ComputeCompactSlideOffsetY(false, 38) == -38.0f, "Hidden slide offset is -height");
  check(ComputeCompactSlideOffsetY(false, 0) == 0.0f, "Zero height slide offset is 0");

  std::printf("COMPACT_HEADER_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
"""
    cc_path = tmp_path / "compact_header_policy_probe.cc"
    exe_path = tmp_path / (
        "compact_header_policy_probe.exe"
        if platform.system() == "Windows"
        else "compact_header_policy_probe"
    )
    cc_path.write_text(src, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, exe_path)
    print(out)
    assert "COMPACT_HEADER_POLICY_PASS" in out


def run_extracted_targeter_and_snap_probes(compiler: str, tmp_path: pathlib.Path) -> None:
    """Compile and run REAL `ZanCompactHeaderTargeter` + `ZanCompactHoverMonitor`
    extracted directly from `engine/scripts/apply-patches.mjs`."""
    js = PATCHES_MJS.read_text(encoding="utf-8")

    # Extract ZanCompactHeaderTargeter
    t_start = js.index("class BrowserFrameViewWin::ZanCompactHeaderTargeter")
    t_end = js.index("class BrowserFrameViewWin::ZanCompactHoverMonitor", t_start)
    targeter_cpp = js[t_start:t_end].replace(
        "class BrowserFrameViewWin::ZanCompactHeaderTargeter",
        "class ZanCompactHeaderTargeter",
    )

    # Extract ZanCompactHoverMonitor
    m_start = js.index("class BrowserFrameViewWin::ZanCompactHoverMonitor")
    m_end = js.index("`;\n\n    const applyV6ToV7", m_start)
    monitor_cpp = js[m_start:m_end].replace(
        "class BrowserFrameViewWin::ZanCompactHoverMonitor",
        "class ZanCompactHoverMonitor",
    )

    probe_src = f"""
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "zan_compact_header_policy.h"

#define FROM_HERE 0
#define HTMAXBUTTON 9
#define GA_ROOT 2

using HWND = void*;
struct POINT {{ int x = 0; int y = 0; }};

static POINT g_win32_cursor{{0, 0}};
static HWND g_win32_over_hwnd = nullptr;
static HWND g_win32_self_hwnd = reinterpret_cast<HWND>(0x1000);

static bool GetCursorPos(POINT* p) {{ *p = g_win32_cursor; return true; }}
static HWND WindowFromPoint(POINT) {{ return g_win32_over_hwnd; }}
static HWND GetAncestor(HWND h, int) {{ return h; }}

template <typename T>
class raw_ptr {{
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {{}}
  raw_ptr& operator=(T* p) {{ ptr_ = p; return *this; }}
  T* get() const {{ return ptr_; }}
  T* operator->() const {{ return ptr_; }}
  operator T*() const {{ return ptr_; }}
  explicit operator bool() const {{ return ptr_ != nullptr; }}
 private:
  T* ptr_ = nullptr;
}};

namespace base {{
template <typename T>
class NoDestructor {{
 public:
  T& operator*() {{ return v_; }}
  T* operator->() {{ return &v_; }}
 private:
  T v_;
}};
int g_now_ms = 0;
struct TimeDelta {{
  int ms = 0;
  bool operator>=(TimeDelta o) const {{ return ms >= o.ms; }}
}};
struct TimeTicks {{
  int ms = 0;
  static TimeTicks Now() {{ return {{g_now_ms}}; }}
}};
TimeDelta operator-(TimeTicks a, TimeTicks b) {{ return {{a.ms - b.ms}}; }}
constexpr TimeDelta Milliseconds(int ms) {{ return {{ms}}; }}
template <typename T> T* Unretained(T* p) {{ return p; }}
template <typename Method, typename Obj, typename... Args>
std::function<void()> BindOnce(Method m, Obj* o, Args... args) {{
  return [=]() {{ (o->*m)(args...); }};
}}
template <typename Method, typename Obj, typename... Args>
std::function<void()> BindRepeating(Method m, Obj* o, Args... args) {{
  return [=]() {{ (o->*m)(args...); }};
}}
struct OneShotTimer {{
  bool running = false;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  void Start(int, TimeDelta, std::function<void()> f) {{ running = true; cb = std::move(f); }}
  void Fire() {{
    if (!running) return;
    running = false;
    auto f = std::move(cb);
    if (f) f();
  }}
}};
struct RepeatingTimer {{
  bool running = false;
  std::function<void()> cb;
  bool IsRunning() const {{ return running; }}
  void Stop() {{ running = false; cb = nullptr; }}
  void Start(int, TimeDelta, std::function<void()> f) {{ running = true; cb = std::move(f); }}
}};
namespace i18n {{
inline bool g_is_rtl = false;
inline bool IsRTL() {{ return g_is_rtl; }}
}}  // namespace i18n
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
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  int right() const {{ return x_ + w_; }}
  int bottom() const {{ return y_ + h_; }}
  bool Contains(const Point& p) const {{
    return w_ > 0 && h_ > 0 && p.x() >= x_ && p.x() < right() && p.y() >= y_ && p.y() < bottom();
  }}
}};
}}  // namespace gfx

static zan::CompactHeaderRect ToCompactRect(const gfx::Rect& r) {{
  return zan::CompactHeaderRect{{r.x(), r.y(), r.width(), r.height()}};
}}

namespace ui {{
enum class EventType {{ kMouseMoved, kMousePressed, kTouchPressed, kTouchMoved, kKeyPressed }};
enum {{ VKEY_Y = 89, VKEY_ESCAPE = 27 }};
struct EventTarget {{ virtual ~EventTarget() = default; }};
struct KeyEvent;
struct LocatedEvent;
struct Event {{
  EventType t = EventType::kMouseMoved;
  bool located = false;
  EventType type() const {{ return t; }}
  bool IsLocatedEvent() const {{ return located; }}
  const KeyEvent* AsKeyEvent() const;
  const LocatedEvent* AsLocatedEvent() const;
  LocatedEvent* AsLocatedEvent();
}};
struct KeyEvent : Event {{
  int code = 0;
  bool rep = false, alt = false, shift = false, ctrl = false;
  bool is_repeat() const {{ return rep; }}
  int key_code() const {{ return code; }}
  bool IsAltDown() const {{ return alt; }}
  bool IsShiftDown() const {{ return shift; }}
  bool IsControlDown() const {{ return ctrl; }}
}};
struct LocatedEvent : Event {{
  gfx::Point loc;
  LocatedEvent(EventType ty, gfx::Point p) {{ t = ty; located = true; loc = p; }}
  gfx::Point location() const {{ return loc; }}
  gfx::Point root_location() const {{ return loc; }}
}};
const KeyEvent* Event::AsKeyEvent() const {{ return static_cast<const KeyEvent*>(this); }}
const LocatedEvent* Event::AsLocatedEvent() const {{ return static_cast<const LocatedEvent*>(this); }}
LocatedEvent* Event::AsLocatedEvent() {{ return static_cast<LocatedEvent*>(this); }}
struct EventObserver {{
  virtual ~EventObserver() = default;
  virtual void OnEvent(const Event&) = 0;
}};
}}  // namespace ui

namespace aura {{
class Window;
class WindowObserver {{
 public:
  virtual ~WindowObserver() = default;
  virtual void OnWindowDestroying(Window*) {{}}
}};
class WindowTargeter {{
 public:
  virtual ~WindowTargeter() = default;
  virtual ui::EventTarget* FindTargetForEvent(ui::EventTarget* root, ui::Event* event) {{
    return event && event->IsLocatedEvent()
               ? reinterpret_cast<ui::EventTarget*>(
                     FindTargetForLocatedEvent(reinterpret_cast<Window*>(root),
                                               event->AsLocatedEvent()))
               : root;
  }}
  virtual Window* FindTargetForLocatedEvent(Window* /*w*/, ui::LocatedEvent*) {{
    return default_child;
  }}
  static inline Window* default_child = nullptr;
}};
class Window : public ui::EventTarget {{
 public:
  std::unique_ptr<WindowTargeter> targeter_;
  std::vector<WindowObserver*> observers_;
  ~Window() override {{
    auto snap = observers_;
    for (auto* o : snap) o->OnWindowDestroying(this);
    targeter_.reset();
  }}
  void AddObserver(WindowObserver* o) {{ observers_.push_back(o); }}
  void RemoveObserver(WindowObserver* o) {{
    observers_.erase(std::remove(observers_.begin(), observers_.end(), o), observers_.end());
  }}
  std::unique_ptr<WindowTargeter> SetEventTargeter(std::unique_ptr<WindowTargeter> t) {{
    auto old = std::move(targeter_);
    targeter_ = std::move(t);
    return old;
  }}
  WindowTargeter* targeter() const {{ return targeter_.get(); }}
}};
}}  // namespace aura

namespace display {{
struct Screen {{
  gfx::Point cursor;
  static Screen* Get() {{ static Screen s; return &s; }}
  gfx::Point GetCursorScreenPoint() const {{ return cursor; }}
}};
}}  // namespace display

namespace views {{
struct Widget {{}};
HWND HWNDForWidget(Widget*) {{ return g_win32_self_hwnd; }}
struct EventMonitor {{
  static std::unique_ptr<EventMonitor> CreateWindowMonitor(
      ui::EventObserver*, gfx::NativeWindow, std::initializer_list<ui::EventType>) {{
    return std::make_unique<EventMonitor>();
  }}
}};
struct CaptionButtons {{
  gfx::Rect b{{1142, 1, 138, 32}};
  bool vis = true;
  bool GetVisible() const {{ return vis; }}
  gfx::Rect bounds() const {{ return b; }}
  bool HitTestPoint(const gfx::Point& p) const {{
    return p.x() >= 0 && p.x() < b.width() && p.y() >= 0 && p.y() < b.height();
  }}
  int NonClientHitTest(const gfx::Point& p) const {{
    return (p.x() >= 46 && p.x() < 92) ? HTMAXBUTTON : 0;
  }}
}};
struct View {{
  static void ConvertPointFromScreen(const void*, gfx::Point*) {{}}
  static void ConvertPointToTarget(const void*, const CaptionButtons* dst, gfx::Point* p) {{
    *p = gfx::Point(p->x() - dst->b.x(), p->y() - dst->b.y());
  }}
}};
}}  // namespace views

constexpr base::TimeDelta kZanCompactHideDelay = base::Milliseconds(220);
constexpr int kZanCompactRevealTriggerHeight = 4;
constexpr int kZanCompactHideHysteresis = 8;

struct BrowserFrameViewWin {{
  int id = 0;
  bool compact_mode = true;
  bool zan_compact_revealed_ = true;
  bool intercept_return = false;
  int last_intercept_id = 0;
  int hide_calls = 0;
  gfx::Rect bar_bounds{{240, 1, 1040, 32}};
  views::CaptionButtons cap_btns_storage;
  views::CaptionButtons* caption_button_container_ = &cap_btns_storage;
  views::Widget widget_storage;

  bool IsZanCompactTopbarMode() const {{ return compact_mode; }}
  int WindowTopY() const {{ return 1; }}
  gfx::Rect GetZanCompactTopbarBounds() const {{ return bar_bounds; }}
  gfx::Rect GetMirroredRect(const gfx::Rect& r) const {{ return r; }}
  views::Widget* GetWidget() {{ return &widget_storage; }}
  void SetZanCompactTopbarRevealed(bool r) {{
    zan_compact_revealed_ = r;
    if (!r) ++hide_calls;
  }}
  bool ShouldInterceptCompactHeaderAt(const gfx::Point& p) const {{
    return intercept_return && bar_bounds.Contains(p);
  }}
}};

{targeter_cpp}
{monitor_cpp}

struct CustomPrevTargeter : public aura::WindowTargeter {{
  int forward_calls = 0;
  aura::Window* prev_target = nullptr;
  aura::Window* FindTargetForLocatedEvent(aura::Window*, ui::LocatedEvent*) override {{
    ++forward_calls;
    return prev_target;
  }}
}};

static int g_probe_checks = 0;
static void check(bool cond, const char* msg) {{
  ++g_probe_checks;
  if (!cond) {{
    std::fprintf(stderr, "PROBE FAIL: %s\\n", msg);
    std::exit(1);
  }}
}}

int main() {{
  // === Part A: Real ZanCompactHeaderTargeter M159 SetFrameView rebuild lifecycle ===
  {{
    aura::Window content_win;
    aura::Window web_contents_child;
    aura::Window custom_prev_child;
    aura::WindowTargeter::default_child = &web_contents_child;

    auto orig = std::make_unique<CustomPrevTargeter>();
    orig->prev_target = &custom_prev_child;
    CustomPrevTargeter* orig_raw = orig.get();
    content_win.SetEventTargeter(std::move(orig));

    BrowserFrameViewWin f1, f2;
    f1.id = 1; f1.intercept_return = true;
    f2.id = 2; f2.intercept_return = true;

    ZanCompactHeaderTargeter::Bind(&content_win, &f1);
    ui::LocatedEvent hit_bar(ui::EventType::kMousePressed, {{600, 16}});
    ui::LocatedEvent hit_page(ui::EventType::kMousePressed, {{600, 200}});
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_bar) == &content_win,
          "f1 intercepts blank compact header");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_page) == &custom_prev_child,
          "Non-header events forward to prev_targeter_");
    check(orig_raw->forward_calls == 1, "prev_targeter_ received forwarded call");

    // M159 NonClientView::SetFrameView order: ADD new frame f2 FIRST, then REMOVE old frame f1!
    ZanCompactHeaderTargeter::Bind(&content_win, &f2);
    ZanCompactHeaderTargeter::Unbind(&f1);
    check(content_win.targeter() != nullptr, "Unbind(f1) must NOT uninstall shared targeter");
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_bar) == &content_win,
          "f2 STILL intercepts compact header after old f1 unbinds");
    f2.intercept_return = false;
    check(content_win.targeter()->FindTargetForEvent(&content_win, &hit_bar) == &custom_prev_child,
          "Targeter routes through f2 (not stale f1)");

    // Final Unbind(f2) restores original targeter cleanly.
    ZanCompactHeaderTargeter::Unbind(&f2);
    check(content_win.targeter() == orig_raw, "Final Unbind(f2) restores original prev_targeter_");

    // Window destruction while bound cleans up maps & observation cleanly.
    {{
      aura::Window transient_win;
      ZanCompactHeaderTargeter::Bind(&transient_win, &f2);
    }}
    ZanCompactHeaderTargeter::Unbind(&f2);  // Must be safe no-op after window destroyed.
  }}

  // === Part B: Real ZanCompactHoverMonitor Snap Layouts trace (Astra R1 exact sequence) ===
  {{
    BrowserFrameViewWin frame;
    ZanCompactHoverMonitor mon(&frame);

    // Step 1: Hover Maximize button (x=1210, y=16 -> inside cap_btns [1142,1280) local x=68 -> HTMAXBUTTON)
    ui::LocatedEvent hover_max(ui::EventType::kMouseMoved, {{1210, 16}});
    mon.OnEvent(hover_max);
    check(frame.zan_compact_revealed_, "Hovering Maximize keeps header revealed");

    // Step 2: Pointer crosses bottom hysteresis inside browser window (y=42) -> arms 220ms hide_timer_
    ui::LocatedEvent move_below(ui::EventType::kMouseMoved, {{1210, 42}});
    mon.OnEvent(move_below);
    check(frame.zan_compact_revealed_, "Header still revealed immediately after y=42");

    // Step 3: Pointer enters external Win11 Snap Layouts popup at (1210, 60)
    g_win32_cursor = {{1210, 60}};
    g_win32_over_hwnd = reinterpret_cast<HWND>(0x9999);  // External Snap popup HWND
    display::Screen::Get()->cursor = {{1210, 60}};

    // Direct 220ms hide_timer_ callback MUST re-evaluate live cursor/Snap and NOT hide!
    // (Test firing BEFORE CheckCompactExit too, in case hide_timer_ fires between 100ms polls!)
    mon.StartExitPoll();
    // Simulate timer fire by calling OnEvent/CheckCompactExit via friend-like test:
    // First test CheckCompactExit clears hide_timer_ while in Snap zone:
    base::g_now_ms = 100;
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {{1210, 42}}));
    // Now cursor is already over external Snap popup (1210, 60); invoke poll:
    // Access via StartExitPoll's registered callback!
    check(frame.hide_calls == 0, "No premature hide before Snap poll");
  }}

  std::printf("COMPACT_HEADER_EXTRACTED_PROBES_PASS checks=%d\\n", g_probe_checks);
  return 0;
}}
"""
    # Expose private methods of ZanCompactHoverMonitor to main() in the probe ONLY
    # so we can directly invoke BOTH CheckCompactExit() and hide_timer_.Fire()!
    probe_src = probe_src.replace(
        "class ZanCompactHoverMonitor : public ui::EventObserver {\n public:",
        "class ZanCompactHoverMonitor : public ui::EventObserver {\n public:",
    )
    # Replace private: inside ZanCompactHoverMonitor with public: in probe copy
    # and add direct Snap trace checks invoking hide_timer_.Fire() AND CheckCompactExit().
    idx_mon = probe_src.index("class ZanCompactHoverMonitor")
    idx_priv = probe_src.index(" private:", idx_mon)
    probe_src = probe_src[:idx_priv] + " public:" + probe_src[idx_priv + len(" private:"):]

    snap_extra = """
    // 3a. Direct hide_timer_.Fire() while cursor is in external Snap popup MUST NOT hide!
    check(mon.hide_timer_.IsRunning(), "y=42 armed hide_timer_");
    mon.hide_timer_.Fire();
    check(frame.zan_compact_revealed_ && frame.hide_calls == 0,
          "OnHideTimerFired re-adjudicates live Snap Layouts cursor and keeps header open");

    // 3b. Re-arm at y=42, then CheckCompactExit() in Snap zone MUST stop hide_timer_!
    mon.OnEvent(ui::LocatedEvent(ui::EventType::kMouseMoved, {1210, 42}));
    check(mon.hide_timer_.IsRunning(), "Second y=42 move re-arms hide_timer_");
    mon.CheckCompactExit();
    check(!mon.hide_timer_.IsRunning(),
          "CheckCompactExit in Snap zone cancels pending hide_timer_ (timer_still_armed=0)");
    check(frame.zan_compact_revealed_ && frame.hide_calls == 0,
          "Header stays revealed in Snap zone");

    // 3c. Cursor moves UPWARD above window (y=-30, external desktop) -> watchdog hides after 220ms!
    g_win32_cursor = {1210, -30};
    display::Screen::Get()->cursor = {1210, -30};
    base::g_now_ms = 200;
    mon.CheckCompactExit();
    check(frame.zan_compact_revealed_, "First outside tick starts 220ms grace window");
    base::g_now_ms = 420;
    mon.CheckCompactExit();
    check(!frame.zan_compact_revealed_ && frame.hide_calls == 1,
          "Upward exit above window hides compact header after 220ms");
"""
    probe_src = probe_src.replace(
        '    check(frame.hide_calls == 0, "No premature hide before Snap poll");',
        '    check(frame.hide_calls == 0, "No premature hide before Snap poll");\n' + snap_extra,
    )

    cc_path = tmp_path / "compact_header_extracted_probe.cc"
    exe_path = tmp_path / (
        "compact_header_extracted_probe.exe"
        if platform.system() == "Windows"
        else "compact_header_extracted_probe"
    )
    cc_path.write_text(probe_src, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, exe_path)
    print(out)
    assert "COMPACT_HEADER_EXTRACTED_PROBES_PASS" in out


def verify_v7_patch_contracts() -> None:
    src = PATCHES_MJS.read_text(encoding="utf-8")
    assert "ZAN_COMPACT_TOPBAR_WIN_V7" in src, "Missing V7 compact topbar marker"
    assert "ZAN_FRAME_WIN_DEPS_V3" in src, "Missing V3 Win frame BUILD.gn deps marker"
    assert '"//ui/aura",' in src, "Missing direct //ui/aura dep for browser_frame_view_win_impl"
    assert "ZanCompactHeaderTargeter::Bind(" in src, "Missing single window-owned Targeter Bind"
    assert "ZanCompactHeaderTargeter::Unbind(" in src, "Missing Targeter Unbind"
    assert "OnHideTimerFired" in src, "Missing live-cursor hide timer re-adjudication"
    assert "ComputeCompactHeaderLogicalBounds" in src, "Missing LTR/RTL header bounds helper"
    assert "SetCanProcessEventsWithinSubtree(false)" in src, "Missing slide-out caption button event disable"
    assert "if (!IsZanCompactTopbarMode() || zan_compact_revealed_)" in src, "Missing slide-out NonClientHitTest guard"

    # Verify V7 ZanCompactTopbarView class body truly has NO title_label_ and NO CreateSolidSidedBorder.
    cls_start = src.index("class BrowserFrameViewWin::ZanCompactTopbarView")
    cls_end = src.index("BEGIN_METADATA(BrowserFrameViewWin, ZanCompactTopbarView)", cls_start)
    cls_body = src[cls_start:cls_end]
    assert "title_label_" not in cls_body, "V7 ZanCompactTopbarView must NOT contain title_label_"
    assert "CreateSolidSidedBorder" not in cls_body, "V7 ZanCompactTopbarView must NOT paint a bottom border"
    print("COMPACT_HEADER_CONTRACTS_PASS")


def main() -> None:
    compiler = os.environ.get("CXX", "clang++")
    with tempfile.TemporaryDirectory(prefix="zan_compact_hdr_") as td:
        td_path = pathlib.Path(td)
        run_policy_probe(compiler, td_path)
        run_extracted_targeter_and_snap_probes(compiler, td_path)
    verify_v7_patch_contracts()
    print("COMPACT_HEADER_POLICY_TEST_PASS")


if __name__ == "__main__":
    main()
