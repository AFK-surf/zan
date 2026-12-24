#!/usr/bin/env python3
"""Lifecycle of a dragged Split View pane: however the drag ends, both panes' layers are as they were, the sidebar no
longer draws the pane as its own, and `finished` is told once.

Compiles and runs the REAL zan_pane_drag.{h,cc} (all but the shadow's painting) and the split header's EndPaneDrag over
mock views, layers and frames, under ASan/UBSan. Evidence tier: Mock host (no Chromium).
"""

from __future__ import annotations

import re

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced


def source(name: str) -> str:
    text = (ZAN_DIR / name).read_text(encoding="utf-8")
    return re.sub(r"^#(include|ifndef|define|endif).*$", "", text, flags=re.M)


STUBS = r"""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>
#define FROM_HERE 0
namespace base {
@BASE@
template <class S, class O>
class ScopedMultiSourceObservation {
 public:
  explicit ScopedMultiSourceObservation(O* o) : o_(o) {}
  ~ScopedMultiSourceObservation() { RemoveAllObservations(); }
  void AddObservation(S* s) { s->AddObserver(o_); all_.insert(s); }
  void RemoveObservation(S* s) { assert(all_.erase(s)); s->RemoveObserver(o_); }
  void RemoveAllObservations() { while (!all_.empty()) RemoveObservation(*all_.begin()); }
 private:
  O* o_;
  std::set<S*> all_;
};
struct TimeDelta { double ms = 0; double InMillisecondsF() const { return ms; } };
inline TimeDelta Milliseconds(double ms) { return {ms}; }
struct TimeTicks {
  double ms = 0;
  static double now;
  static TimeTicks Now() { return {now}; }
  TimeDelta operator-(TimeTicks o) const { return {ms - o.ms}; }
  TimeTicks& operator-=(TimeDelta d) { ms -= d.ms; return *this; }
};
double TimeTicks::now = 1000;
template <class Sig> class OnceCallback;
template <class R, class... A>
class OnceCallback<R(A...)> {
 public:
  OnceCallback() = default;
  template <class F> requires(!std::is_same_v<std::decay_t<F>, OnceCallback>) OnceCallback(F f) : f_(std::move(f)) {}
  OnceCallback(OnceCallback&& o) : f_(std::exchange(o.f_, nullptr)) {}
  OnceCallback& operator=(OnceCallback&& o) { f_ = std::exchange(o.f_, nullptr); return *this; }
  explicit operator bool() const { return !!f_; }
  R Run(A... a) && { return std::exchange(f_, nullptr)(a...); }
 private:
  std::function<R(A...)> f_;
};
template <class Sig> using RepeatingCallback = OnceCallback<Sig>;
template <class R, class... A> struct Repeating;
std::vector<std::function<void()>>& Tasks() { static std::vector<std::function<void()>> t; return t; }
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() { static SequencedTaskRunner r; return &r; }
  void PostTask(int, std::function<void()> f) { Tasks().push_back(std::move(f)); }
};
template <class T> std::function<void()> BindOnce(void (T::*m)(), WeakPtr<T> w) {
  return [m, w] { if (w) (w.operator->()->*m)(); };
}
inline std::function<void()> BindOnce(OnceCallback<void(bool)> cb, bool v) {
  auto held = std::make_shared<OnceCallback<void(bool)>>(std::move(cb));
  return [held, v] { std::move(*held).Run(v); };
}
void RunTasks() { while (!Tasks().empty()) { auto t = std::move(Tasks()); Tasks().clear(); for (auto& f : t) f(); } }
}  // namespace base
@RAW@
namespace gfx {
struct Point { int px = 0, py = 0; Point() = default; Point(int x, int y) : px(x), py(y) {} int x() const { return px; } int y() const { return py; } bool operator==(const Point&) const = default; };
struct Size { int w = 0, h = 0; };
struct Rect { int rx = 0, ry = 0, w = 0, h = 0; int x() const { return rx; } int y() const { return ry; } int width() const { return w; } int height() const { return h; } };
struct Transform {
  std::vector<double> ops;
  void Translate(double x, double y) { ops.push_back(x); ops.push_back(y); }
  void Rotate(double a) { ops.push_back(a); }
  void Scale(double x, double y) { ops.push_back(x); ops.push_back(y); }
  bool IsIdentity() const { return ops.empty(); }
};
struct Animation { static bool PrefersReducedMotion() { return false; } };
}  // namespace gfx
namespace ui {
class Layer; class Compositor;
enum LayerType { LAYER_TEXTURED };
enum class EventType { kKeyPressed };
enum { VKEY_ESCAPE = 27 };
struct KeyEvent { int code; int key_code() const { return code; } };
struct Event { KeyEvent key; bool IsKeyEvent() const { return true; } const KeyEvent* AsKeyEvent() const { return &key; } };
struct EventObserver { virtual void OnEvent(const Event&) = 0; virtual ~EventObserver() = default; };
struct CompositorAnimationObserver { virtual void OnAnimationStep(base::TimeTicks) = 0; virtual void OnCompositingShuttingDown(Compositor*) = 0; void set_check_active_duration(bool) {} virtual ~CompositorAnimationObserver() = default; };
struct LayerObserver { virtual void LayerDestroyed(Layer*) {} virtual ~LayerObserver() = default; };
class Compositor {
 public:
  void AddAnimationObserver(CompositorAnimationObserver* o) { all.insert(o); }
  void RemoveAnimationObserver(CompositorAnimationObserver* o) { all.erase(o); }
  void Frame() { auto copy = all; for (auto* o : copy) if (all.contains(o)) o->OnAnimationStep(base::TimeTicks::Now()); }
  std::set<CompositorAnimationObserver*> all;
};
Compositor g_compositor;
class Layer {
 public:
  ~Layer() { auto copy = seen; for (auto* o : copy) o->LayerDestroyed(this); assert(seen.empty()); assert(locks == 0); }
  void AddObserver(LayerObserver* o) { seen.insert(o); }
  void RemoveObserver(LayerObserver* o) { seen.erase(o); }
  Compositor* GetCompositor() { return &g_compositor; }
  Layer* parent() { return &top(); }
  static Layer& top() { static Layer* l = new Layer; return *l; }
  void StackAtTop(Layer*) {} void StackAtBottom(Layer*) {} void Add(Layer*) {}
  void SetFillsBoundsOpaquely(bool) {}
  void SetTransform(const gfx::Transform& t) { transform_ = t; }
  const gfx::Transform& transform() const { return transform_; }
  void SetOpacity(float o) { opacity_ = o; }
  float opacity() const { return opacity_; }
  int locks = 0;
 private:
  std::set<LayerObserver*> seen;
  gfx::Transform transform_;
  float opacity_ = 1;
};
struct ScopedCacheRenderSurfaceLock { explicit ScopedCacheRenderSurfaceLock(Layer* l) : l(l) { ++l->locks; } ~ScopedCacheRenderSurfaceLock() { --l->locks; } Layer* l; };
}  // namespace ui
gfx::Point g_cursor;
namespace display { struct Screen { static Screen* Get() { static Screen s; return &s; } gfx::Point GetCursorScreenPoint() { return g_cursor; } }; }
namespace views {
class View; class Widget;
struct ViewObserver { virtual void OnViewBoundsChanged(View*) {} virtual void OnViewIsDeleting(View*) {} virtual ~ViewObserver() = default; };
struct WidgetObserver { virtual void OnWidgetActivationChanged(Widget*, bool) {} virtual void OnWidgetVisibilityChanged(Widget*, bool) {} virtual void OnWidgetDestroying(Widget*) {} virtual ~WidgetObserver() = default; };
template <class O> struct Seen {
  std::set<O*> all;
  void AddObserver(O* o) { all.insert(o); }
  void RemoveObserver(O* o) { all.erase(o); }
  template <class F> void Tell(F f) { auto copy = all; for (auto* o : copy) if (all.contains(o)) f(o); }
};
class Widget : public Seen<WidgetObserver> { public: int GetNativeWindow() { return 0; } };
class View : public Seen<ViewObserver> {
 public:
  View(View* p, Widget* w, gfx::Rect r) : parent_(p), widget_(w), r_(r) {}
  ~View() { Tell([this](ViewObserver* o) { o->OnViewIsDeleting(this); }); assert(all.empty()); }
  View* parent() { return parent_; }
  Widget* GetWidget() { return widget_; }
  gfx::Rect GetMirroredBounds() const { return r_; }
  gfx::Size size() const { return {r_.w, r_.h}; }
  int GetMirroredXInView(int x) const { return x; }
  static void ConvertPointFromScreen(View*, gfx::Point*) {}
  ui::Layer* layer() { return layer_.get(); }
  void SetPaintToLayer(ui::LayerType) { layer_ = std::make_unique<ui::Layer>(); }
  void DestroyLayer() { auto gone = std::move(layer_); }
 private:
  View* parent_; Widget* widget_; gfx::Rect r_;
  std::unique_ptr<ui::Layer> layer_;
};
class EventMonitor { public: static std::unique_ptr<EventMonitor> CreateApplicationMonitor(ui::EventObserver*, int, std::vector<ui::EventType>) { return std::make_unique<EventMonitor>(); } };
}  // namespace views
"""

# (a real RepeatingCallback runs as an lvalue; the once callback above only as an rvalue)
REPEATING = r"""
template <class Sig> class RepeatingCallback;
template <class R, class... A>
class RepeatingCallback<R(A...)> {
 public:
  RepeatingCallback() = default;
  template <class F> requires(!std::is_same_v<std::decay_t<F>, RepeatingCallback>) RepeatingCallback(F f) : f_(std::move(f)) {}
  R Run(A... a) const { return f_(a...); }
 private:
  std::function<R(A...)> f_;
};
"""

SHADOW = r"""class ZanPaneDrag::CardShadow {
 public:
  CardShadow(const gfx::Size&, float) {}
  ui::Layer* layer() { return &layer_; }
 private:
  ui::Layer layer_;
};
"""

TESTS = r"""
namespace zan {
int g_browser;
int g_curtain_held = 0;
void HoldCompactCurtainForBrowser(int*, bool hold) { g_curtain_held = hold; }

// The split header around the drag: the real EndPaneDrag, the rest as little as it needs.
struct Header {
  static std::vector<Header*>& LiveHeaders() { static std::vector<Header*> all; return all; }
  Header() { LiveHeaders().push_back(this); }
  ~Header() { std::erase(LiveHeaders(), this); }
  int* browser() const { return &g_browser; }
  void SetCarried(bool on) { carried_ = on; }
  void TellSidebar(ZanPaneDrag::Phase p, const gfx::Point&) { told.push_back(p); }
  @END@
  std::unique_ptr<ZanPaneDrag> drag_;
  bool carried_ = false;
  std::vector<ZanPaneDrag::Phase> told;
};

using Phase = ZanPaneDrag::Phase;
struct Scene {
  views::Widget window;
  views::View root{nullptr, &window, {0, 0, 1000, 700}};
  std::unique_ptr<views::View> left = std::make_unique<views::View>(&root, &window, gfx::Rect{200, 0, 400, 700});
  std::unique_ptr<views::View> right = std::make_unique<views::View>(&root, &window, gfx::Rect{600, 0, 400, 700});
  Header a, b;
  int finished = 0;
  bool traded = false;

  void Begin() {
    g_cursor = {210, 10};
    ZanPaneDrag::Callbacks c;
    c.over_sidebar = [](const gfx::Point& p) { return p.x() < 200; };
    c.tell_sidebar = [this](Phase p, const gfx::Point& at) { a.TellSidebar(p, at); };
    c.finished = [this](bool t) { ++finished; traded = t; a.EndPaneDrag(); };
    HoldCompactCurtainForBrowser(&g_browser, true);
    a.SetCarried(true);
    b.SetCarried(true);
    a.drag_ = std::make_unique<ZanPaneDrag>(left.get(), right.get(), gfx::Point(10, 10), 8.0f, std::move(c));
    assert(a.drag_->Start());
    Frames(20);
    assert(left->layer() && !left->layer()->transform().IsIdentity());
  }
  void Frames(int n) {
    for (; n > 0; --n) { base::TimeTicks::now += 16; ui::g_compositor.Frame(); base::RunTasks(); }
  }
  void IntoSidebar() {
    g_cursor = {50, 200};
    Frames(3);
    assert(a.told == std::vector<Phase>{Phase::kMove});
    assert(left->layer()->opacity() == 0.0f);
  }
  // Every end comes to this. (told once at most: `finished` was run, or the header ended it itself)
  void Over(const char* how) {
    base::RunTasks();
    std::printf("%s\n", how);
    assert(!a.drag_ && !a.carried_ && !b.carried_ && g_curtain_held == 0);
    assert(finished <= 1);
    for (auto* v : {left.get(), right.get()}) assert(!v || !v->layer());
    assert(ui::g_compositor.all.empty() && window.all.empty() && base::Tasks().empty());
    assert(a.told.empty() || a.told.back() != Phase::kMove);
  }
};

void Run() {
  { Scene s; s.Begin(); g_cursor = {900, 100}; s.Frames(30); s.a.drag_->Release(); s.Frames(40); assert(s.finished == 1 && s.traded); s.Over("past the middle: traded"); }
  { Scene s; s.Begin(); s.a.drag_->Release(); s.Frames(40); assert(s.finished == 1 && !s.traded); s.Over("let go where it was"); }
  { Scene s; s.Begin(); s.IntoSidebar(); g_cursor = {300, 200}; s.Frames(2); assert(s.a.told.back() == Phase::kLeave && s.left->layer()->opacity() == 1.0f); s.a.drag_->Release(); s.Frames(40); s.Over("in and out of the sidebar"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.a.drag_->Release(); assert(s.a.told.back() == Phase::kDrop); s.a.drag_->OnSidebarAnswer(pane_drag::Answer::kLeaves); s.a.EndPaneDrag(); assert(s.a.told.size() == 2); s.Over("let go in the sidebar: it leaves, told nothing more"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.a.drag_->Release(); s.Frames(80); assert(s.finished == 1); s.Over("the sidebar never answers"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.a.drag_->OnSidebarAnswer(pane_drag::Answer::kStays); s.Frames(40); assert(s.a.told.size() == 1); s.a.told.clear(); s.Over("called off by the sidebar itself"); }
  // The Library over the rows: refused, it is carried on and never vanishes, not asked again till out and back in.
  { Scene s; s.Begin(); g_cursor = {50, 200}; s.Frames(1); assert(s.a.told.size() == 1 && s.left->layer()->opacity() == 1.0f);
    s.a.drag_->OnSidebarAnswer(pane_drag::Answer::kRefused); g_cursor = {60, 210}; s.Frames(10); assert(s.a.told.size() == 1 && s.left->layer()->opacity() == 1.0f);
    g_cursor = {900, 100}; s.Frames(30); g_cursor = {50, 200}; s.Frames(3); assert(s.a.told.size() == 2 && s.left->layer()->opacity() == 0.0f);
    s.a.drag_->OnSidebarAnswer(pane_drag::Answer::kRefused); assert(s.left->layer()->opacity() == 1.0f); g_cursor = {900, 100}; s.Frames(30);
    s.a.drag_->Release(); s.Frames(40); assert(s.finished == 1 && s.traded); s.a.told.clear(); s.Over("refused by a covered sidebar: carried on, and traded"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.a.drag_->Release(); s.a.drag_->OnSidebarAnswer(pane_drag::Answer::kRefused); s.Frames(40); assert(s.finished == 1 && !s.traded); s.Over("let go as the Library came over"); }
  // Over the sidebar when something else ends it: the sidebar is told.
  { Scene s; s.Begin(); s.IntoSidebar(); s.a.EndPaneDrag(); assert(s.a.told.back() == Phase::kLeave); s.Over("its tab changed"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.b.EndPaneDrag(); assert(s.a.told.back() == Phase::kLeave); s.Over("its sibling's tab changed"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.left->Tell([&](views::ViewObserver* o) { o->OnViewBoundsChanged(s.left.get()); }); s.Over("the window resized"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.right.reset(); s.Over("its sibling deleted"); }
  { Scene s; s.Begin(); s.left.reset(); s.Over("the pane deleted"); }
  // The person goes elsewhere: no release ever comes.
  { Scene s; s.Begin(); s.IntoSidebar(); s.window.Tell([&](views::WidgetObserver* o) { o->OnWidgetActivationChanged(&s.window, false); }); s.Frames(40); assert(s.finished == 1 && !s.traded); s.Over("another window taken up"); }
  { Scene s; s.Begin(); s.IntoSidebar(); s.window.Tell([&](views::WidgetObserver* o) { o->OnWidgetVisibilityChanged(&s.window, false); }); s.Over("the window hidden, no frame after"); }
  { Scene s; s.Begin(); s.window.Tell([&](views::WidgetObserver* o) { o->OnWidgetDestroying(&s.window); }); s.Over("the window closed"); }
  // A pane that has a layer of its own keeps it, as it was; taken away meanwhile, nothing draws on it.
  { Scene s; s.left->SetPaintToLayer(ui::LAYER_TEXTURED); s.left->layer()->SetOpacity(0.5f); s.Begin(); s.IntoSidebar(); s.a.EndPaneDrag(); assert(s.left->layer()->opacity() == 0.5f && s.left->layer()->transform().IsIdentity()); s.left->DestroyLayer(); s.Over("a layer lent"); }
  { Scene s; s.left->SetPaintToLayer(ui::LAYER_TEXTURED); s.Begin(); s.left->DestroyLayer(); s.Frames(3); s.Over("a lent layer destroyed"); }
  { Scene s; s.Begin(); s.a.EndPaneDrag(); s.b.EndPaneDrag(); s.a.EndPaneDrag(); s.Over("ended twice"); }
}
}  // namespace zan
int main() { zan::Run(); std::puts("PANE_DRAG_HOST_CPP_OK"); }
"""


def build() -> str:
    cc = source("zan_pane_drag.cc")
    shadow = extract_braced(cc, "class ZanPaneDrag::CardShadow : public ui::LayerDelegate")
    cc = cc.replace(shadow + ";", SHADOW).replace(shadow, SHADOW)
    cc = re.sub(r"^constexpr (int kShadow|float kShadow|SkColor4f kShadow).*$", "", cc, flags=re.M)
    base = stubs.BASE_WEAK_PTR + stubs.BASE_SCOPED_OBSERVATION
    code = STUBS.replace("@BASE@", base).replace("@RAW@", stubs.RAW_PTR)
    code = code.replace("template <class Sig> using RepeatingCallback = OnceCallback<Sig>;\n", REPEATING)
    code = code.replace("template <class R, class... A> struct Repeating;\n", "")
    header = (ZAN_DIR / "zan_invar_split_header.cc").read_text(encoding="utf-8")
    end = extract_braced(header, "void EndPaneDrag()").replace("ZanInvarSplitHeader", "Header")
    return "\n".join((code, source("zan_pane_drag_policy.h"), source("zan_pane_drag.h"), cc, TESTS.replace("@END@", end)))


def main() -> int:
    print(compile_and_run(build(), "pane_drag_host_test", extra_flags=["-Wno-unused-parameter"], capture_output=True), end="")
    print("PANE_DRAG_HOST_TESTS_OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
