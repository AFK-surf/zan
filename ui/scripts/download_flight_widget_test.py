#!/usr/bin/env python3
"""Compiles zan_download_flight_widget.cc as it is over the drag card test's
mock Chromium headers and fake Invar (Mock host), with ASan/UBSan, for macOS and
Windows: one popup and one surface per flight, shown before its path is pushed,
both gone when the flight's time is up, when the window goes, and when the
popup's own native window does. The Library button that comes out while the
sidebar is away: its stay, its hover, its press, and no longer than its window's
place."""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run
from drag_card_widget_test import MAIN as CARD_MAIN, MOCKS as CARD_MOCKS

MOCKS = dict(CARD_MOCKS)
loader = "chrome/browser/ui/zan/zan_invar_loader.h"
MOCKS[loader] = (
    MOCKS[loader]
    .replace('name == "drag_card"', 'name == "download_flight"')
    .replace("return this == Get(); }", "return g_has_cap; }\n  uint32_t capabilities() const { return g_has_cap ? ~0u : 0u; }")
    .replace("class ZanInvarLoader {", "inline bool g_has_cap = true;\nclass ZanInvarLoader {", 1)
)
MOCKS["base/time/time.h"] = r'''#pragma once
#include <cstdint>
namespace base {
struct TimeDelta { int64_t ms; auto operator<=>(const TimeDelta&) const = default; };
inline TimeDelta Milliseconds(int64_t ms) { return {ms}; }
struct TimeTicks {
  static inline int64_t now = 1000;
  int64_t ms = 0;
  static TimeTicks Now() { return {now}; }
  TimeDelta operator-(TimeTicks o) const { return {ms - o.ms}; }
};
}  // namespace base
'''
MOCKS["base/timer/timer.h"] = r'''#pragma once
#include <functional>
#include "base/time/time.h"
namespace base {
struct OneShotTimer {
  static inline OneShotTimer* last = nullptr;
  std::function<void()> f;
  int64_t ms = 0;
  ~OneShotTimer() { if (last == this) last = nullptr; }
  template <typename F> void Start(int, TimeDelta d, F fn) { f = fn; ms = d.ms; last = this; }
  void Stop() { f = nullptr; }
  void Fire() { auto g = std::move(f); f = nullptr; if (g) g(); }
};
}  // namespace base
'''
MOCKS["base/functional/bind.h"] += r'''
namespace base {
template <typename C>
auto BindOnce(void (C::*m)(), WeakPtr<C> w) { return [m, w] { if (w) (w.get()->*m)(); }; }
}  // namespace base
'''
MOCKS["base/task/sequenced_task_runner.h"] = r'''#pragma once
#include <memory>
namespace base {
struct SequencedTaskRunner {
  static inline int deleted_soon = 0;
  static SequencedTaskRunner* GetCurrentDefault() { static SequencedTaskRunner r; return &r; }
  template <typename T> void DeleteSoon(int, std::unique_ptr<T> p) { ++deleted_soon; later = std::shared_ptr<T>(std::move(p)); }
  std::shared_ptr<void> later;
};
}  // namespace base
'''
MOCKS["base/location.h"] = "#pragma once\n#undef FROM_HERE\n#define FROM_HERE 0\n"

MOCKS["base/task/sequenced_task_runner.h"] = MOCKS["base/task/sequenced_task_runner.h"].replace(
    "  std::shared_ptr<void> later;",
    "  std::shared_ptr<void> later;\n  static inline std::function<void()> posted;\n"
    "  template <typename F> void PostTask(int, F f) { posted = f; }",
).replace("#include <memory>", "#include <functional>\n#include <memory>")
MOCKS["base/functional/callback.h"] = MOCKS["base/functional/callback.h"].replace(
    "  void Run() const { f(); }", "  bool is_null() const { return !f; }\n  void Run() const { f(); }", 1
)
MOCKS["base/memory/weak_ptr.h"] = MOCKS["base/memory/weak_ptr.h"].replace(
    "  T* get() const", "  T* operator->() const { return p_; }\n  T* get() const"
)
MOCKS["ui/events/event.h"] = r'''#pragma once
#include "ui/gfx/geometry/point.h"
namespace ui {
struct MouseEvent {
  bool left = true;
  gfx::Point at;
  bool IsOnlyLeftMouseButton() const { return left; }
  gfx::Point location() const { return at; }
};
}  // namespace ui
'''
MOCKS["ui/base/cursor/mojom/cursor_type.mojom-shared.h"] = (
    "#pragma once\nnamespace ui::mojom { enum class CursorType { kPointer, kHand }; }\n"
)
MOCKS["ui/base/cursor/cursor.h"] = r'''#pragma once
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
namespace ui {
struct Cursor {
  explicit Cursor(mojom::CursorType t) : type(t) {}
  mojom::CursorType type;
};
}  // namespace ui
'''
MOCKS["ui/views/controls/native/native_view_host.h"] = r'''#pragma once
#include "ui/base/cursor/cursor.h"
#include "ui/events/event.h"
namespace views {
class View {
 public:
  virtual ~View() = default;
  virtual ui::Cursor GetCursor(const ui::MouseEvent&) { return ui::Cursor(ui::mojom::CursorType::kPointer); }
  virtual void OnMouseEntered(const ui::MouseEvent&) {}
  virtual void OnMouseMoved(const ui::MouseEvent&) {}
  virtual void OnMouseExited(const ui::MouseEvent&) {}
  virtual bool OnMousePressed(const ui::MouseEvent&) { return false; }
  virtual void OnMouseReleased(const ui::MouseEvent&) {}
  bool HitTestPoint(gfx::Point p) const { return p.x() >= 0 && p.y() >= 0 && p.x() < 60 && p.y() < 60; }
};
class NativeViewHost : public View {};
}  // namespace views
'''
MOCKS["ui/views/widget/widget_observer.h"] = MOCKS["ui/views/widget/widget_observer.h"].replace(
    "#pragma once\n", '#pragma once\n#include "ui/gfx/geometry/rect.h"\n'
).replace(
    "  virtual void OnWidgetDestroying(Widget*) {}",
    "  virtual void OnWidgetDestroying(Widget*) {}\n  virtual void OnWidgetBoundsChanged(Widget*, const gfx::Rect&) {}",
)
MOCKS["ui/views/widget/widget.h"] = (
    MOCKS["ui/views/widget/widget.h"]
    .replace("void Init(InitParams) {", "void Init(InitParams p) { accepts = p.accept_events; bounds = p.bounds;")
    .replace("  bool shown = false,", "  bool accepts = false, shown = false,")
)
MOCKS["chrome/browser/ui/zan/zan_invar_sidebar.h"] = MOCKS["chrome/browser/ui/zan/zan_invar_sidebar.h"].replace(
    "}  // namespace zan",
    "bool AttachInvarNativeViewPlatform(views::NativeViewHost* host, void* view, bool, unsigned long long);\n"
    "void DetachInvarNativeViewPlatform(views::NativeViewHost* host, void* view);\n}  // namespace zan",
)

MOCKS["chrome/browser/ui/zan/zan_switches.h"] = (
    "#pragma once\nnamespace zan {\ninline bool g_flight_on = true;\n"
    "inline bool IsDownloadFlightEnabled() { return g_flight_on; }\n}  // namespace zan\n"
)

FAKES = CARD_MAIN[: CARD_MAIN.index("static base::DictValue Card(")].replace(
    "zan_drag_card_widget.h", "zan_download_flight_widget.h"
).replace("DRAG_CARD_WIDGET_FAIL", "DOWNLOAD_FLIGHT_WIDGET_FAIL")

MAIN = '#include "chrome/browser/ui/zan/zan_switches.h"\n#include "base/task/sequenced_task_runner.h"\n' + FAKES + r'''
namespace zan {
bool AttachInvarNativeViewPlatform(views::NativeViewHost* host, void* view, bool, unsigned long long) {
  g_log.push_back("attach view");
  return host && view;
}
void DetachInvarNativeViewPlatform(views::NativeViewHost*, void* view) {
  g_log.push_back(view ? "detach view" : "let go of dock");
}
}  // namespace zan

static bool Last(const char* s) { return zan::g_log.back().find(s) != std::string::npos; }
static int Pushes() {
  int n = 0;
  for (auto& l : zan::g_log) n += l.rfind("push download_flight {\"downloadFlight\":{\"fromX\":", 0) == 0;
  return n;
}

int main() {
  const zan::DownloadFlightPlan plan{100, 80, 900, 700, {800, 200}, {450, 40}, {40, 660}, 860};
  {
    views::Widget parent;
    zan::ZanDownloadFlightWidget flight(&parent);
    Check(flight.Fly(plan, 0xE87A14FFu, 0x141414FFu), "flies");
    views::Widget* popup = views::g_last_popup;
    Check(Count("attach download_flight") == 1 && popup && popup->shown, "one surface, its popup shown");
    Check(!popup->accepts, "its popup lets the pointer through");
    Check(zan::g_last_attach_flags == (ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH),
          "takes neither the focus nor a click");
    Check(Count("sync shown") == 1 && Count("sync hidden") == 0 && Pushes() == 1 &&
              zan::g_log.back().rfind("push", 0) == 0,
          "placed once shown, then given its path");
    base::TimeTicks::now += zan::kDownloadFlightBusyMs - 1;
    Check(flight.Fly(plan, 0, 0) && Pushes() == 1, "a start while it is in the air shares it");
    Check(base::OneShotTimer::last && base::OneShotTimer::last->ms == zan::kDownloadFlightLifeMs, "its end is set");
    base::OneShotTimer::last->Fire();
    Check(Count("unmount view") == 1 && Count("detach download_flight") == 1 && views::g_popups_closed == 1,
          "over: unmounted, its id given back, its popup closed");
    Check(flight.Fly(plan, 0, 0) && Count("attach download_flight") == 2, "the next download flies again at once");
    base::TimeTicks::now += zan::kDownloadFlightBusyMs;
    Check(flight.Fly(plan, 0, 0) && Count("attach download_flight") == 3 && Count("detach download_flight") == 2,
          "one that landed makes way for the next");
#if BUILDFLAG(IS_MAC)
    Check(zan::binds == 3 && zan::unbinds == 2, "each flight's layer bound once and let go of");
#endif
  }
  Check(Count("detach download_flight") == 3 && zan::g_slots.empty(), "destroyed mid-flight: nothing left");
  {
    views::Widget parent;
    zan::ZanDownloadFlightWidget flight(&parent);
    Check(flight.Fly(plan, 0, 0), "flies");
    const int closed = views::g_popups_closed;
    views::g_last_popup->Destroying();
    Check(zan::g_slots.empty() && views::g_popups_closed == closed &&
              base::SequencedTaskRunner::deleted_soon == 1,
          "its native window gone: detached, never closed or freed inside the notice");
    Check(flight.Fly(plan, 0, 0), "the next one makes a new popup");
  }
  {
    auto parent = std::make_unique<views::Widget>();
    zan::ZanDownloadFlightWidget flight(parent.get());
    Check(flight.Fly(plan, 0, 0), "flies");
    parent.reset();
    Check(zan::g_slots.empty() && !flight.parent(), "the browser window gone: the flight with it");
    Check(!flight.Fly(plan, 0, 0) && zan::g_slots.empty(), "and none after");
  }
  {
    zan::g_has_cap = false;
    views::Widget parent;
    zan::ZanDownloadFlightWidget flight(&parent);
    const int popups = views::g_popups_inited;
    Check(!zan::ZanDownloadFlightWidget::IsAvailable() && !flight.Fly(plan, 0, 0) &&
              views::g_popups_inited == popups,
          "a library that cannot draw it: no popup");
  }
  zan::g_has_cap = true;
  zan::g_flight_on = false;
  Check(!zan::ZanDownloadFlightWidget::IsAvailable(), "switched off: not there, whatever the library can");
  zan::g_flight_on = true;
  {
    zan::g_log.clear();
    views::Widget parent;
    int opened = 0;
    zan::ZanDownloadFlightWidget dock(&parent, base::RepeatingClosure{[&] { ++opened; }});
    const gfx::Rect at{0, 760, 68, 68};
    // (the tile is 16..56 by 12..52 of it, and 12..52 across on the right)
    const ui::MouseEvent in{true, {20, 20}}, off{true, {60, 20}}, right{false, {20, 20}}, room{true, {5, 32}};
    Check(dock.Dock(at, false, 1, 2), "comes out");
    views::Widget* popup = views::g_last_popup;
    Check(popup->accepts && popup->shown && popup->bounds == at && Count("attach view") == 1 &&
              Count("attach download_flight") == 1 && Last("\"out\":true,\"hover\":false"),
          "in a popup that takes the pointer, told to slide out");
    base::OneShotTimer* timer = base::OneShotTimer::last;
    Check(timer->ms == zan::kDownloadDockStayMs, "stays a few seconds");
    views::View* tile = popup->contents.get();
    Check(tile->GetCursor(in).type == ui::mojom::CursorType::kHand, "a button's cursor");
    tile->OnMouseEntered(room);
    Check(tile->GetCursor(room).type == ui::mojom::CursorType::kPointer && !tile->OnMousePressed(room) &&
              timer->f && Last("\"hover\":false"),
          "the room around the tile is no button");
    tile->OnMouseMoved(in);
    tile->OnMouseMoved(room);
    Check(timer->f && Last("\"hover\":false"), "nor is it held from there");
    tile->OnMouseEntered(in);
    Check(!timer->f && Last("\"hover\":true"), "the pointer on it: lit, and it stays");
    Check(dock.Dock(at, false, 1, 2) && !timer->f && Count("attach download_flight") == 1,
          "another download meanwhile: the same one, still held");
    tile->OnMouseExited(in);
    Check(timer->f && timer->ms == zan::kDownloadDockLeaveMs, "the pointer gone: a moment more");
    timer->Fire();
    Check(Last("\"out\":false") && timer->ms == zan::kDownloadDockSlideMs && popup->shown, "then it slides back");
    tile->OnMouseEntered(in);
    Check(Last("\"out\":true") && !timer->f, "reached on its way: out again");
    tile->OnMouseExited(in);
    timer->Fire();
    timer->Fire();
    Check(zan::g_slots.empty() && Count("detach view") == 1 && opened == 0, "and is gone, nothing opened");

    Check(dock.Dock(at, true, 1, 2) && Last("\"atRight\":true"), "the next download brings it back");
    tile = views::g_last_popup->contents.get();
    Check(tile->OnMousePressed({true, {13, 32}}) && !tile->OnMousePressed({true, {54, 32}}), "its tile the other way round");
    Check(!tile->OnMousePressed(right), "only the left button");
    Check(tile->OnMousePressed(in), "pressed");
    tile->OnMouseReleased(off);
    Check(!base::SequencedTaskRunner::posted, "let go off it: no press");
    tile->OnMouseReleased(in);
    Check(opened == 0 && !zan::g_slots.empty(), "never inside its own event");
    base::SequencedTaskRunner::posted();
    Check(opened == 1 && zan::g_slots.empty(), "opens the Library, and goes");
    base::SequencedTaskRunner::posted();
    Check(opened == 1, "once");

    Check(dock.Dock(at, false, 1, 2), "comes out");
    dock.OnWidgetBoundsChanged(views::g_last_popup, at);
    Check(!zan::g_slots.empty(), "its own placing changes nothing");
    dock.OnWidgetBoundsChanged(&parent, at);
    Check(zan::g_slots.empty(), "the window moved or resized: gone with the place it had");
  }
  std::printf("DOWNLOAD_FLIGHT_WIDGET_TEST_OK\n");
  return 0;
}
'''


def _run_variant(win: bool) -> str:
    mocks = dict(MOCKS)
    mocks["build/build_config.h"] = (
        "#pragma once\n#define BUILDFLAG(x) BUILDFLAG_##x\n"
        f"#define BUILDFLAG_IS_WIN {int(win)}\n#define BUILDFLAG_IS_MAC {int(not win)}\n"
    )
    return compile_and_run(
        MAIN,
        "download_flight_widget_test",
        unsafe_buffer_usage=True,
        extra_sources=[ZAN_DIR / "zan_download_flight_widget.cc"],
        mock_headers=mocks,
        capture_output=True,
    )


def main() -> int:
    for win in (False, True):
        sys.stdout.write(_run_variant(win))
    return 0


if __name__ == "__main__":
    sys.exit(main())
