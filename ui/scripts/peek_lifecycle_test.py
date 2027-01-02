#!/usr/bin/env python3
"""Peek's life and motion (Mock host), production source taken from
zan_peek_widget.cc as it is and run against mocks (-Wall -Wextra -Werror,
ASan/UBSan on macOS and Linux; the mock input lock holds its page weakly, as
M160's does).

Life: `Opening` / `Closing`, `DidOpen()`, `BeginOpening()`,
`OnLandingDeadline()`, `OnLanded()`, `CancelOpening()`, `TakeContents()`,
`Close()` / `CloseInternal()`, `FinishClosing()`, `OnWidgetDestroying()`:
  1. An opening lands once (at once without motion), its input given back and
     the page focused; stale landings do nothing; an in-place open is not a
     new opening; the landing deadline settles a card that never drew.
  2. A close: Peek closed at once, its page held muted and taking no input,
     its root no longer taking events nor confirming; ended at once when
     nothing moves, else when its motion ends (its generation) or the
     deadline; queued after, input back, layers back synchronously.
  3. Close() again from a dialog callback: closed once, dialogs cancelled once.
  4. An in-place Open from a dialog callback stops that close; later closes
     work. 5. Another Peek, or another widget, by then: left alone.
  6. A Peek opened again in NotifyStateChanged() after a close closes later.
  7. Closing A then opening B: A's layers back before B opens (A's motion
     cut short); A's late ends do nothing to B.
  8. A page handed to the tab strip mid-opening: its input back as
     TakeContents() returns it; the close then holds no page, moves nothing.
  9. No motion back when the widget is closed or hidden, reduced motion is
     on, there is no compositor, or the close cannot start: ended at once.
 10. Torn down natively (the Peek widget, a closing one) or the browser window
     going: ended at once, never moving; never Hide() inside a destruction;
     the owner going posts nothing.

Motion: `PeekLayerTouch` and `PeekMotion`, with the real
zan_peek_motion_policy.h:
 11. A page touched is put back exactly as found (closing A then opening B:
     B reads the page's own values); a touch never compounds; a layer gone
     first is left alone.
 12. No compositor, the compositor going, reduced motion: an opening lands
     at once, a close ends at once. A late frame slows the motion down.
 13. The card waits for its window to be on screen (or a deadline).
Evidence tier: Mock host (source taken from production, Chromium mocked).
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice
from chromium_test_stubs import STD_INCLUDES

SRC = (ZAN_DIR / "zan_peek_widget.cc").read_text(encoding="utf-8")


def take(start: str, end: str = "\n}\n") -> str:
    return extract_slice(SRC, start, end, include_end=True)


LIFE = r"""
#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"
#include "chrome/browser/ui/zan/zan_peek_policy.h"
namespace pm = zan::peek_motion;
using zan::kStandaloneKey0; using zan::kStandaloneKeyAdd; using zan::kStandaloneKeyC; using zan::kStandaloneKeyD;
using zan::kStandaloneKeyEscape; using zan::kStandaloneKeyF; using zan::kStandaloneKeyF5; using zan::kStandaloneKeyF12;
using zan::kStandaloneKeyI; using zan::kStandaloneKeyJ; using zan::kStandaloneKeyL; using zan::kStandaloneKeyLeft; using zan::kStandaloneKeyNumpad0;
using zan::kStandaloneKeyO; using zan::kStandaloneKeyOem4; using zan::kStandaloneKeyOem6; using zan::kStandaloneKeyOemMinus;
using zan::kStandaloneKeyOemPlus; using zan::kStandaloneKeyP; using zan::kStandaloneKeyR; using zan::kStandaloneKeyRight;
using zan::kStandaloneKeyS; using zan::kStandaloneKeySubtract; using zan::kStandaloneKeyW;
using zan::ResolveStandaloneShortcut; using zan::StandaloneShortcutAction;
""" + STD_INCLUDES + r"""#include <cmath>

#define FROM_HERE 0
#define BUILDFLAG(x) 0
template <class T> using raw_ptr = T*;
static std::vector<std::string> g_log;
static bool g_destroying = false;  // inside a widget's native destruction
static int g_hidden_while_destroying = 0;
static bool g_reduced = false;
namespace base {
template <class T> struct AutoReset {
  template <class U> AutoReset(T* p, U&& v) : p_(p), old_(std::move(*p)) { *p = std::forward<U>(v); }
  ~AutoReset() { *p_ = std::move(old_); }
  T* p_;
  T old_;
};
template <class T> struct WeakPtr {
  T* ptr = nullptr;
  std::shared_ptr<bool> alive;
  explicit operator bool() const { return ptr && alive && *alive; }
  T* operator->() const { return ptr; }
};
template <class T> struct WeakPtrFactory {
  T* owner = nullptr;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  explicit WeakPtrFactory(T* o) : owner(o) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() { return {owner, alive}; }
};
template <class T, class... MethodArgs, class... BoundArgs>
std::function<void()> BindOnce(void (T::*method)(MethodArgs...),
                               WeakPtr<T> self,
                               BoundArgs... args) {
  return [method, self, args...]() {
    if (self) {
      (self.ptr->*method)(args...);
    }
  };
}
template <class Fn, class... Args>
std::function<void()> BindOnce(Fn fn, Args... args) {
  return [fn = std::move(fn), args...]() mutable { fn(std::move(args)...); };
}
static std::vector<std::function<void()>> g_posted_tasks;
static std::vector<std::function<void()>> g_delayed_tasks;
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() {
    static SequencedTaskRunner r;
    return &r;
  }
  void PostTask(int, std::function<void()> cb) {
    g_posted_tasks.push_back(std::move(cb));
  }
  void PostDelayedTask(int, std::function<void()> cb, int) {
    g_delayed_tasks.push_back(std::move(cb));
  }
};
struct OneShotTimer {
  bool started = false;
  template <class... A> void Start(A&&...) { started = true; }
  void Stop() { started = false; }
};
}  // namespace base
namespace gfx {
struct Vector2d { int x = 0, y = 0; };
struct Point {
  int x_ = 0, y_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
  Point operator-(const Vector2d& v) const { return {x_ - v.x, y_ - v.y}; }
};
struct Size { int w = 0, h = 0; };
struct Rect {
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  explicit Rect(Size s) : w_(s.w), h_(s.h) {}
  int x() const { return x_; } int y() const { return y_; } int width() const { return w_; }
  int height() const { return h_; }
  Size size() const { return {w_, h_}; }
  Vector2d OffsetFromOrigin() const { return {x_, y_}; }
  bool Contains(Point p) const {
    return p.x() >= x_ && p.x() < x_ + w_ && p.y() >= y_ && p.y() < y_ + h_;
  }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
};
struct Animation { static bool PrefersReducedMotion() { return g_reduced; } };
}  // namespace gfx
namespace ui {
struct Layer;
enum KeyboardCode {
  VKEY_UNKNOWN = 0, VKEY_ESCAPE = 0x1B, VKEY_LEFT = 0x25, VKEY_RIGHT = 0x27, VKEY_0 = 0x30,
  VKEY_C = 0x43, VKEY_D = 0x44, VKEY_F = 0x46, VKEY_I = 0x49, VKEY_J = 0x4A, VKEY_L = 0x4C,
  VKEY_O = 0x4F, VKEY_P = 0x50, VKEY_R = 0x52, VKEY_S = 0x53, VKEY_W = 0x57, VKEY_NUMPAD0 = 0x60,
  VKEY_ADD = 0x6B, VKEY_SUBTRACT = 0x6D, VKEY_F5 = 0x74, VKEY_F12 = 0x7B,
  VKEY_OEM_PLUS = 0xBB, VKEY_OEM_MINUS = 0xBD, VKEY_OEM_4 = 0xDB, VKEY_OEM_6 = 0xDD,
};
constexpr int EF_NONE = 0;
constexpr int EF_SHIFT_DOWN = 1 << 0;
constexpr int EF_CONTROL_DOWN = 1 << 1;
constexpr int EF_PLATFORM_ACCELERATOR = EF_CONTROL_DOWN;
constexpr int EF_ALT_DOWN = 1 << 2;
constexpr int EF_COMMAND_DOWN = 1 << 3;
constexpr int EF_IS_REPEAT = 1 << 4;
struct Accelerator {
  KeyboardCode code = VKEY_UNKNOWN;
  int mods = EF_NONE;
  Accelerator() = default;
  Accelerator(KeyboardCode c, int m, bool r = false)
      : code(c), mods(m | (r ? EF_IS_REPEAT : 0)) {}
  static int MaskOutKeyEventFlags(int flags) {
    return flags & (EF_SHIFT_DOWN | EF_CONTROL_DOWN | EF_ALT_DOWN | EF_COMMAND_DOWN);
  }
  KeyboardCode key_code() const { return code; }
  int modifiers() const { return mods; }
  bool IsRepeat() const { return (mods & EF_IS_REPEAT) != 0; }
  bool operator==(const Accelerator& o) const {
    return code == o.code &&
           MaskOutKeyEventFlags(mods) == MaskOutKeyEventFlags(o.mods);
  }
};
struct AcceleratorTarget {
  virtual ~AcceleratorTarget() = default;
  virtual bool CanHandleAccelerators() const = 0;
  virtual bool AcceleratorPressed(const Accelerator&) = 0;
};
struct AcceleratorManager {
  enum HandlerPriority { kNormalPriority, kHighPriority };
};
}  // namespace ui
namespace blink {
struct WebInputEvent {
  enum class Type { kRawKeyDown, kKeyDown, kKeyUp };
};
}  // namespace blink
namespace input {
struct NativeWebKeyboardEvent {
  blink::WebInputEvent::Type type = blink::WebInputEvent::Type::kRawKeyDown;
  ui::Accelerator accel;
  blink::WebInputEvent::Type GetType() const { return type; }
};
}  // namespace input
namespace ui {
inline Accelerator GetAcceleratorFromNativeWebKeyboardEvent(
    const input::NativeWebKeyboardEvent& e) {
  return e.accel;
}
}  // namespace ui
namespace content {
enum PageZoom { PAGE_ZOOM_OUT = -1, PAGE_ZOOM_RESET = 0, PAGE_ZOOM_IN = 1 };
enum class KeyboardEventProcessingResult { NOT_HANDLED, HANDLED };
struct WebContents {
  std::string name;
  bool listener = false;
  int dispatches = 0;
  bool editable_focused = false;
  bool IsFocusedElementEditable() const { return editable_focused; }
  bool NeedToFireBeforeUnload() const { return listener; }
  void DispatchBeforeUnload(bool auto_cancel) {
    if (auto_cancel) std::abort();
    ++dispatches;
  }
  bool muted = false;
  bool focused = false;
  void* delegate = nullptr;
  std::shared_ptr<int> locks = std::make_shared<int>(0);
  int ignoring() const { return *locks; }
  class ScopedIgnoreInputEvents {
   public:
    explicit ScopedIgnoreInputEvents(WebContents* c) : locks_(c->locks) { ++*c->locks; }
    ScopedIgnoreInputEvents(ScopedIgnoreInputEvents&& o) = default;
    ScopedIgnoreInputEvents& operator=(ScopedIgnoreInputEvents&&) = default;
    ~ScopedIgnoreInputEvents() { if (auto l = locks_.lock()) --*l; }
   private:
    std::weak_ptr<int> locks_;
  };
  void SetAudioMuted(bool m) { muted = m; }
  void SetDelegate(void* d) { delegate = d; }
  void Focus() { focused = true; }
  [[nodiscard]] ScopedIgnoreInputEvents IgnoreInputEvents(std::optional<int>) { return ScopedIgnoreInputEvents(this); }
};
}  // namespace content
static void InvalidatePeekLinkArming(content::WebContents*) {}
namespace views {
struct FocusManager {
  struct Entry {
    ui::Accelerator accel;
    ui::AcceleratorManager::HandlerPriority priority;
    ui::AcceleratorTarget* target;
  };
  std::vector<Entry> entries;
  void RegisterAccelerator(const ui::Accelerator& a,
                           ui::AcceleratorManager::HandlerPriority p,
                           ui::AcceleratorTarget* t) {
    entries.push_back({a, p, t});
  }
  void UnregisterAccelerators(ui::AcceleratorTarget* t) {
    std::erase_if(entries, [t](const Entry& e) { return e.target == t; });
  }
  bool HasPriorityHandler(const ui::Accelerator& a) const {
    for (const auto& e : entries) {
      if (e.accel == a && e.priority == ui::AcceleratorManager::kHighPriority &&
          e.target->CanHandleAccelerators()) {
        return true;
      }
    }
    return false;
  }
  bool ProcessAccelerator(const ui::Accelerator& a) {
    for (const auto& e : entries) {
      if (e.accel == a && e.target->CanHandleAccelerators()) {
        return e.target->AcceleratorPressed(a);
      }
    }
    return false;
  }
};
struct View {};
struct Widget {
  std::string name;
  bool visible = true;
  bool active = true;
  bool closed = false;
  bool has_compositor = true;
  int activations = 0;
  float opacity = 1.0f;
  gfx::Rect bounds{100, 50, 1000, 700};
  FocusManager focus_manager;
  bool IsVisible() const { return visible; }
  bool IsActive() const { return active; }
  bool IsClosed() const { return closed; }
  void Activate() { active = true; ++activations; }
  FocusManager* GetFocusManager() { return &focus_manager; }
  void* GetCompositor() const { return has_compositor ? const_cast<Widget*>(this) : nullptr; }
  View* GetRootView() { return nullptr; }
  gfx::Rect GetClientAreaBoundsInScreen() const { return gfx::Rect(0, 0, 0, 700); }
  gfx::Rect GetWindowBoundsInScreen() const { return bounds; }
  void SetOpacity(float o) { opacity = o; g_log.push_back("opacity0 " + name); }
  void Hide() {
    if (g_destroying) ++g_hidden_while_destroying;
    visible = false;
    g_log.push_back("hide " + name);
  }
};
struct WebView {
  content::WebContents* shown = nullptr;
  int focus_requests = 0;
  int layouts = 0;
  WebView* holder() { return this; }
  void InvalidateLayout() { ++layouts; }
  void SetWebContents(content::WebContents* c) {
    shown = c;
    if (!c) g_log.push_back("detach_wc");
  }
  void RequestFocus() { ++focus_requests; }
};
}  // namespace views
// The root's motion as far as Peek's life sees it.
struct ZanPeekRootView {
  std::string name;
  int released = 0;
  bool takes_events = true;
  int confirmations_cleared = 0;
  bool lands_at_once = true;   // no compositor, no frames: as PeekMotion does
  bool moves = false;          // a motion it can move back
  bool close_starts = true;    // BeginClose() starts it
  uint64_t closing_for = 0;
  int settled = 0;
  std::function<void()> landed_cb;  // as EnsureWidget binds callbacks.landed
  views::WebView view;
  int arc_starts = 0;
  int root_focus_requests = 0;
  std::optional<gfx::Point> arc_anchor;
  void RequestFocus() { ++root_focus_requests; }
  bool editing = false;  // its address
  bool composing = false;
  bool ComposingAddress() const { return editing && composing; }
  bool StopEditing(bool) { return std::exchange(editing, false); }
  bool header = true; bool has_header() const { return header; } void UpdateHeader(content::WebContents&, bool) {}
  void StartArc(std::optional<gfx::Point> anchor) { ++arc_starts; arc_anchor = anchor; }
  int pages_released = 0;
  void ReleasePages() { ++pages_released; }
  void ReleaseLayers() { ++released; moves = false; g_log.push_back("release " + name); }
  bool switching = false; int abandoned = 0; uint64_t held_for = 0;  // between Peek and Split View
  void AbandonSwitch() { if (std::exchange(switching, false)) ++abandoned; }
  bool HoldForSwitch(uint64_t generation) { held_for = generation; return switching; }
  @FINAL_CARD@
  @AWAITING_FRAME@
  void SetCanProcessEventsWithinSubtree(bool can) { takes_events = can; }
  views::WebView* web_view() { return &view; }
  bool can_animate_close() const { return moves; }
  bool BeginClose(uint64_t generation) { closing_for = generation; return close_starts; }
  void BeginOpen(bool reduced) {
    if (reduced || lands_at_once) landed_cb();
  }
  void Settle() { ++settled; if (landed_cb) landed_cb(); }
  int width() const { return 800; }
  int height() const { return 700; }
};
struct Observations {
  std::vector<void*> sources;
  void RemoveObservation(void* s) { std::erase(sources, s); }
  bool IsObservingSource(void* s) const {
    for (void* x : sources) if (x == s) return true;
    return false;
  }
};
constexpr int kMotionDeadline = 1000;
constexpr int kDeactivationSettleDelay = 120;

static void RunPostedTasks() {
  auto tasks = std::move(base::g_posted_tasks);
  base::g_posted_tasks.clear();
  for (auto& cb : tasks) cb();
}

static void RunDelayedTasks() {
  auto tasks = std::move(base::g_delayed_tasks);
  base::g_delayed_tasks.clear();
  for (auto& cb : tasks) cb();
}

static int g_preview_resets = 0;
static void UpdateMultiContentsDropTarget(const void*, std::nullopt_t, bool suppress_animation) {
  g_preview_resets += suppress_animation;
}

struct ZanToastWidget {
  int dismiss_calls = 0;
  void Dismiss() { ++dismiss_calls; }
};

class ZanPeekWidget : public ui::AcceleratorTarget {
 public:
  const void* browser_ = nullptr;
  struct Opening;
  struct Closing;
  struct Switch {}; std::unique_ptr<Switch> switch_;
  enum class ClosingEnd { kHide, kTornDown, kOwnerGone };
  enum class CloseKind { kMoving, kAtOnce, kTornDown, kSwitch };
  void EndMotionsBeforeOpen(bool shown);
  void DidOpen(bool was_shown,
               std::optional<gfx::Point> anchor_in_screen,
               bool reassert_focus = false);
  void BeginOpening(std::optional<gfx::Point> anchor_in_screen);
  void OnLandingDeadline(uint64_t generation);
  void OnLanded(uint64_t generation);
  void CancelOpening();
  void RegisterAcceleratorsOn(views::Widget* target, bool include_window_commands);
  void UnregisterAcceleratorsFrom(views::Widget* target);
  void ReassertFocusIfBrowserTookIt(uint64_t generation);
  void CloseIfFocusMovedToBrowser(uint64_t generation);
  void OnWidgetActivationChanged(views::Widget* widget, bool active);
  bool CanHandleAccelerators() const override;
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;
  content::KeyboardEventProcessingResult PreHandleKeyboardEvent(
      content::WebContents* source,
      const input::NativeWebKeyboardEvent& event);
  std::unique_ptr<content::WebContents> TakeContents(bool detach_view = true, bool cancel_dialogs = true, bool for_promote = false);
  bool beforeunload_pending_ = false;
  bool RequestClose();
  void OnEscape();
  void BeforeUnloadFired(content::WebContents*, bool, bool*);
  void UpdateControls(); void PromoteWithoutHeader(); bool CanPromoteToSplit() const { return true; }
  bool Close();
  bool CloseInternal(CloseKind kind);
  void FinishClosing(uint64_t generation, ClosingEnd end = ClosingEnd::kHide); void FinishClosingOverPages(uint64_t generation) { FinishClosing(generation); }
  void OnWidgetDestroying(views::Widget* widget);
  bool IsOpen() const { return contents_ && widget_ && widget_->IsVisible(); }
  bool PromoteToTab(bool activate = true) {
    (void)activate;
    ++promoted_tab_calls;
    return Close();
  }

  std::unique_ptr<views::Widget> widget_;
  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<ZanToastWidget> toast_;
  std::unique_ptr<int> page_observer_;
  ZanPeekRootView* root_view_ = nullptr;
  views::WebView* web_view_ = nullptr;
  views::Widget* browser_widget_ = nullptr;
  std::unique_ptr<int> paint_as_active_lock_;
  int open_page_dialogs_ = 0;
  uint64_t contents_generation_ = 0;
  uint64_t open_generation_ = 0;
  std::unique_ptr<Opening> opening_;
  uint64_t landing_generation_ = 0;
  base::OneShotTimer landing_deadline_;
  std::unique_ptr<int> afterglow_;
  uint64_t afterglow_generation_ = 0;
  base::OneShotTimer afterglow_deadline_;
  std::unique_ptr<Closing> closing_;
  uint64_t closing_generation_ = 0;
  base::OneShotTimer closing_deadline_;
  std::optional<uint64_t> closing_open_generation_;
  Observations widget_observations_;
  struct { void Reset() {} } zoom_observation_;
  std::vector<std::unique_ptr<views::Widget>> pending_widgets_;
  std::vector<std::unique_ptr<content::WebContents>> pending_contents_;
  int notified = 0;
  int posted_deletes = 0;
  int shown_and_focused = 0;
  int shown_focus_contents_calls = 0;
  int promoted_tab_calls = 0;
  int promoted_split_calls = 0;
  int copy_url_calls = 0;
  int reload_calls = 0;
  int reload_bypass_calls = 0;
  int history_back_calls = 0;
  int history_forward_calls = 0;
  int zoom_in_calls = 0;
  int zoom_out_calls = 0;
  int zoom_reset_calls = 0;
  int dialog_cancels = 0;
  int standalone_detaches = 0;
  bool modal_dialog_active = false;
  std::function<void()> on_cancel_dialogs;
  std::function<void()> on_notify;
  std::function<void()> on_show;

  base::WeakPtrFactory<ZanPeekWidget> weak_factory_{this};
  views::Widget* GetBrowserWidget() const { return browser_widget_; }
  std::vector<content::WebContents*> GetVisiblePanes() const { return {}; }
  void PromoteFromButton(bool split) {
    if (split) {
      ++promoted_split_calls;
    } else {
      ++promoted_tab_calls;
    }
    Close();
  }
  void ShowAndFocus(bool focus_contents = true) {
    ++shown_and_focused;
    if (focus_contents && !opening_) {
      ++shown_focus_contents_calls;
      if (web_view_) web_view_->RequestFocus();
      if (contents_) contents_->Focus();
    } else if (root_view_) {
      root_view_->RequestFocus();
    }
    if (on_show) {
      auto f = std::exchange(on_show, nullptr);
      f();
    }
  }
  void NotifyStateChanged() {
    ++notified;
    if (on_notify) {
      auto f = std::exchange(on_notify, nullptr);
      f();
    }
  }
  void PostDeletePending() { ++posted_deletes; }
  void CancelPageDialogs() {  // as the real one: nothing without a page
    if (!contents_) return;
    ++dialog_cancels;
    if (on_cancel_dialogs) {
      auto f = std::exchange(on_cancel_dialogs, nullptr);
      f();
    }
  }
  void DetachStandaloneHost(bool /*for_promote*/ = false) { ++standalone_detaches; }
  bool HasActiveStandaloneModalDialog() const { return modal_dialog_active; }
  void CopyCurrentUrl() { ++copy_url_calls; }
  void ReloadPage(bool bypass) { if (bypass) ++reload_bypass_calls; else ++reload_calls; }
  void GoHistory(int step) { if (step < 0) ++history_back_calls; else if (step > 0) ++history_forward_calls; }
  void ZoomPage(content::PageZoom z) {
    if (z == content::PAGE_ZOOM_IN) ++zoom_in_calls;
    else if (z == content::PAGE_ZOOM_OUT) ++zoom_out_calls;
    else ++zoom_reset_calls;
  }
  void FindInPage() {} void PrintPage() {} void SavePage() {} void OpenDevTools(bool) {}
  void OnPageDialogClosed();
};
"""

LIFE_MAIN = r"""
static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "PEEK_LIFECYCLE_FAIL: %s\n", what); std::exit(1); }
}

// What Open() and EnsureWidget() do around DidOpen().
static content::WebContents* Open(ZanPeekWidget& p, ZanPeekRootView& root, const char* name,
                                  bool moves = false, gfx::Point anchor = {110, 60},
                                  bool reassert_focus = false) {
  const bool shown = p.widget_ != nullptr;
  p.EndMotionsBeforeOpen(shown);
  g_log.push_back(std::string("open ") + name);
  if (!p.contents_) {
    p.contents_ = std::make_unique<content::WebContents>();
    p.contents_->name = name;
    ++p.contents_generation_;
  }
  if (!shown) {
    p.widget_ = std::make_unique<views::Widget>();
    p.widget_->name = name;
    p.widget_observations_.sources.push_back(p.widget_.get());
    p.root_view_ = &root;
    p.web_view_ = root.web_view();
    p.RegisterAcceleratorsOn(p.widget_.get(), true);
    if (p.browser_widget_) {
      p.RegisterAcceleratorsOn(p.browser_widget_, false);
    }
    root.name = name;
    root.moves = moves;
    root.lands_at_once = !moves;
    root.landed_cb = [&p] {
      if (p.opening_) p.OnLanded(p.opening_->generation);
    };
  }
  content::WebContents* page = p.contents_.get();
  p.web_view_->SetWebContents(page);
  p.DidOpen(shown, anchor, reassert_focus);
  return page;
}

int main() {
  {
    ZanPeekWidget p; ZanPeekRootView root;
    auto* page = Open(p, root, "listener", true);
    p.OnLanded(p.landing_generation_);
    page->listener = true;
    Check(root.view.layouts == 1, "a compositor landing refreshes the native viewport");
    Check(p.RequestClose() && p.RequestClose() && p.IsOpen() && page->dispatches == 1,
          "one in-place dispatch even on repeated close");
    bool unload = true;
    content::WebContents other;
    p.BeforeUnloadFired(&other, true, &unload);
    Check(!unload && p.IsOpen(), "another page cannot close Peek");
    p.BeforeUnloadFired(page, false, &unload);
    Check(!unload && p.IsOpen() && p.contents_.get() == page, "Stay preserves the editor");
    Check(p.RequestClose() && page->dispatches == 2, "may retry after Stay");
    p.BeforeUnloadFired(page, true, &unload);
    Check(!unload && !p.IsOpen() && p.closing_ && p.closing_->contents.get() == page,
          "silent handler or Leave animates the same page without visiting the tab strip");
    const int resets = g_preview_resets;
    Open(p, root, "next");
    Check(g_preview_resets == resets + 1, "a split preview still sliding back ends before Peek opens");
    Check(p.RequestClose() && !p.IsOpen(), "no listener closes immediately");
  }
  {  // the header lost: the page goes on as a tab, once it answered whether it may leave
    ZanPeekWidget p; ZanPeekRootView root;
    auto* page = Open(p, root, "bare", true); page->listener = true; bool unload = true;
    p.RequestClose(); root.header = false; p.UpdateControls(); RunPostedTasks();
    p.BeforeUnloadFired(page, false, &unload);
    Check(p.IsOpen(), "not moved while it is asked, nor within the call that answers"); RunPostedTasks();
    Check(!p.IsOpen() && p.promoted_tab_calls == 1, "it stays: as a tab");
  }
  {  // 1. an opening: at once without motion; with motion, when it lands or by its deadline
    ZanPeekWidget p; ZanPeekRootView root;
    const auto frame = root.AwaitingFrame();
    const auto card = pm::FinalCard(root.width(), root.height());
    Check(frame.card.x == card.x && frame.card.y == card.y && frame.card.scale == 1 &&
          frame.card_opacity == 0 && frame.content_opacity == 0 && frame.backdrop == 0 &&
          !frame.at_rest && !frame.settled && !frame.finished,
          "before opening: hidden at the final position, pages untouched, no input");
    content::WebContents* page = Open(p, root, "A");
    Check(p.open_generation_ == 1 && p.landing_generation_ == 1 && !p.opening_ && page->ignoring() == 0 &&
          !p.landing_deadline_.started && page->focused && root.view.focus_requests == 1 && root.arc_starts == 0,
          "landed at once, input and focus back, arc not started");
    p.OnLanded(1);
    p.OnLanded(0);
    Check(page->ignoring() == 0 && root.view.focus_requests == 1, "a second or stale landing does nothing");
    Open(p, root, "A");
    Check(p.open_generation_ == 2 && p.landing_generation_ == 1, "an in-place open is a new open, not a new opening");

    ZanPeekWidget q; ZanPeekRootView r;
    content::WebContents* page_q = Open(q, r, "Q", /*moves=*/true);
    Check(q.opening_ && page_q->ignoring() == 1 && q.landing_deadline_.started && r.arc_starts == 1 &&
          r.arc_anchor && r.arc_anchor->x() == 10 && r.arc_anchor->y() == 10 && !page_q->focused,
          "moving: StartArc with widget-local anchor, page locked till it lands");
    q.OnLandingDeadline(q.landing_generation_ - 1);
    Check(q.opening_ && r.settled == 0 && r.view.layouts == 0, "a stale deadline does nothing");
    q.OnLandingDeadline(q.landing_generation_);
    q.OnLanded(q.landing_generation_);
    Check(r.view.layouts == 1, "landing relayouts the native page once at the final transform");
    Check(!q.opening_ && r.settled == 1 && page_q->ignoring() == 0 && page_q->focused && !q.landing_deadline_.started,
          "the deadline: the card settles, the page unlocked and focused");
  }
  struct AnchorCase { gfx::Point point; bool inside; };
  constexpr AnchorCase edges[] = {{{100, 50}, true}, {{1099, 749}, true},
                                  {{99, 50}, false}, {{100, 49}, false},
                                  {{1100, 50}, false}, {{100, 750}, false}};
  for (auto [point, inside] : edges) {
    ZanPeekWidget p; ZanPeekRootView root;
    Open(p, root, "edge", true, point);
    Check(root.arc_starts == 1 && root.arc_anchor.has_value() == inside,
          "outside the viewport: use the card center");
    if (inside) {
      Check(root.arc_anchor->x() == point.x() - 100 && root.arc_anchor->y() == point.y() - 50,
            "inside the viewport: preserve the exact local anchor");
    }
    p.OnLanded(p.landing_generation_);
  }
  {  // 1b. closed while being shown (re-entrantly): no opening left behind
    ZanPeekWidget p; ZanPeekRootView root;
    p.on_show = [&] { p.Close(); };
    content::WebContents* page = Open(p, root, "A");
    Check(!p.widget_ && !p.opening_ && p.landing_generation_ == 0 && !p.landing_deadline_.started && page->ignoring() == 0,
          "nothing opening once closed in ShowAndFocus()");
  }
  {  // 2. a close that moves back, ended by its motion (its generation); Esc routes through RequestClose()
    ZanPeekWidget esc_peek; ZanPeekRootView esc_root;
    content::WebContents* esc_page = Open(esc_peek, esc_root, "EscEditable", /*moves=*/true);
    esc_peek.OnLanded(esc_peek.landing_generation_);
    esc_page->editable_focused = true;
    esc_root.editing = esc_root.composing = true;
    const ui::Accelerator esc(ui::VKEY_ESCAPE, ui::EF_NONE);
    Check(!esc_peek.AcceleratorPressed(esc) && esc_root.editing, "Esc is the input method's while it composes");
    esc_root.composing = false;
    Check(esc_peek.AcceleratorPressed(esc), "Esc taken");
    Check(esc_peek.IsOpen() && !esc_root.editing, "Esc leaves the address being edited first, Peek still open");
    esc_peek.OnEscape();
    Check(!esc_peek.IsOpen() && esc_peek.closing_,
          "Esc closes Peek immediately without listener even when an editable input has focus (no second confirmation)");

    ZanPeekWidget esc_bu; ZanPeekRootView esc_bu_root;
    content::WebContents* esc_bu_page = Open(esc_bu, esc_bu_root, "EscBeforeUnload", /*moves=*/true);
    esc_bu.OnLanded(esc_bu.landing_generation_);
    esc_bu_page->listener = true;
    esc_bu_page->editable_focused = true;
    esc_bu.OnEscape();
    esc_bu.OnEscape();  // repeated Esc while prompt is pending must not re-dispatch
    Check(esc_bu_page->dispatches == 1 && esc_bu.IsOpen() && esc_bu.beforeunload_pending_ &&
          !esc_bu.closing_,
          "Esc respects beforeunload with editable focus and deduplicates repeated presses");
    bool esc_unload = true;
    esc_bu.BeforeUnloadFired(esc_bu_page, false, &esc_unload);
    Check(!esc_unload && esc_bu.IsOpen() && !esc_bu.beforeunload_pending_ &&
          esc_bu.contents_.get() == esc_bu_page && !esc_bu.closing_,
          "Esc beforeunload Stay preserves the original page and clears pending state");
    esc_bu_page->editable_focused = false;
    esc_bu.OnEscape();
    esc_bu.OnEscape();
    Check(esc_bu_page->dispatches == 2 && esc_bu.IsOpen() && esc_bu.beforeunload_pending_ &&
          !esc_bu.closing_,
          "Esc respects beforeunload without editable focus too and deduplicates repeated presses");
    esc_unload = true;
    esc_bu.BeforeUnloadFired(esc_bu_page, true, &esc_unload);
    Check(!esc_unload && !esc_bu.IsOpen() && !esc_bu.beforeunload_pending_ &&
          esc_bu.closing_ && esc_bu.closing_->contents.get() == esc_bu_page,
          "Esc beforeunload Leave closes Peek cleanly with its moving close");

    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A", /*moves=*/true);
    p.OnLanded(p.landing_generation_);
    views::Widget* widget = p.widget_.get();
    Check(p.Close(), "closes");
    Check(!p.widget_ && !p.contents_ && !p.root_view_ && p.closing_ && root.closing_for == p.closing_generation_ &&
          p.closing_deadline_.started, "closed at once, its card moving back, its deadline set");
    Check(root.view.shown == page && page->muted && page->ignoring() == 1 && !root.takes_events && widget->IsVisible(), "the page shown, muted, locked; the root inert");
    p.FinishClosing(p.closing_generation_ - 1);
    Check(p.closing_ != nullptr, "a stale end does nothing");
    g_log.clear();
    p.FinishClosing(p.closing_generation_);  // its motion ended (posted)
    Check(!p.closing_ && root.released == 1 && root.view.shown == nullptr && !widget->IsVisible() &&
          widget->opacity == 0.0f &&
          p.pending_widgets_.size() == 1 && p.pending_contents_.size() == 1 && page->ignoring() == 0 &&
          !p.closing_deadline_.started && p.posted_deletes == 1 && p.dialog_cancels == 1,
          "ended: widget hidden at opacity 0, layers back, widget and page queued unlocked");
    Check(g_log.size() == 4 && g_log[0] == "opacity0 A" &&
          g_log[1] == "hide A" && g_log[2] == "release A" && g_log[3] == "detach_wc",
          "FinishClosing hides the widget at opacity 0 BEFORE releasing layers and detaching WebContents");
    Check(!p.Close(), "nothing more to close");
  }
  {  // 3. Close() again from a dialog callback
    ZanPeekWidget p; ZanPeekRootView root;
    Open(p, root, "A");
    bool inner = true;
    p.on_cancel_dialogs = [&] { inner = p.Close(); };
    Check(p.Close(), "outer close");
    Check(!inner && p.closing_generation_ == 1 && root.released == 1 && p.pending_widgets_.size() == 1 &&
          p.dialog_cancels == 1, "closed exactly once, its dialogs cancelled once");
  }
  {  // 4. an in-place open from a dialog callback; a later close
    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A");
    views::Widget* widget = p.widget_.get();
    p.on_cancel_dialogs = [&] { Open(p, root, "A"); };
    Check(!p.Close(), "that close stops: Peek still open");
    Check(p.widget_.get() == widget && widget->IsVisible() && p.contents_.get() == page && p.root_view_ == &root &&
          !p.closing_ && root.released == 0 && !page->muted && page->ignoring() == 0 && p.closing_generation_ == 0,
          "the Peek and its page left open and untouched");
    Check(p.Close() && !p.widget_ && root.released == 1, "a later close is not taken for the stopped one");
  }
  {  // 5. a new Peek by the time the dialogs are cancelled; a later close of it
    ZanPeekWidget p; ZanPeekRootView a, b;
    content::WebContents* page_a = Open(p, a, "A");
    content::WebContents* page_b = nullptr;
    bool inner = true;
    p.on_cancel_dialogs = [&] {
      inner = p.Close();
      p.pending_widgets_.push_back(std::move(p.widget_));
      p.pending_contents_.push_back(std::move(p.contents_));
      p.root_view_ = nullptr;
      p.web_view_ = nullptr;
      page_b = Open(p, b, "B");
    };
    Check(!p.Close() && !inner, "that close stops (Peek open: B)");
    Check(p.widget_ && p.widget_->name == "B" && p.contents_.get() == page_b && b.released == 0 && !page_b->muted &&
          !p.closing_, "the new Peek left alone");
    Check(!page_a->muted && p.closing_generation_ == 0, "nothing of A's close went on");
    Check(p.Close() && b.released == 1, "B closes later as any");
  }
  {  // 5b. its widget replaced with no open in between; 5c. a newer open closed in the callback
    ZanPeekWidget p; ZanPeekRootView a;
    Open(p, a, "A");
    views::Widget* fresh = nullptr;
    p.on_cancel_dialogs = [&] {
      p.pending_widgets_.push_back(std::move(p.widget_));
      p.widget_ = std::make_unique<views::Widget>();
      fresh = p.widget_.get();
    };
    Check(!p.Close() && p.widget_.get() == fresh && fresh->IsVisible() && !p.closing_ && a.released == 0,
          "a widget it did not begin with is left alone");
    ZanPeekWidget q; ZanPeekRootView r;
    Open(q, r, "A");
    bool closed_new = false;
    q.on_cancel_dialogs = [&] {
      Open(q, r, "A2");
      closed_new = q.Close();
    };
    Check(q.Close() && closed_new && !q.widget_ && r.released == 1 && q.closing_generation_ == 1,
          "the newer open's close goes through; the first stops; closed once");
  }
  {  // 6. opened again from NotifyStateChanged() after a close, and closed there too
    ZanPeekWidget p; ZanPeekRootView a, b;
    Open(p, a, "A");
    bool closed_b = false;
    p.on_notify = [&] {
      Open(p, b, "B");
      closed_b = p.Close();
    };
    Check(p.Close() && closed_b && !p.widget_ && a.released == 1 && b.released == 1,
          "B's close inside A's is not swallowed by A's guard");
  }
  {  // 7. close A (moving back) then open B: A cut short first; late ends of A's
    g_log.clear();
    ZanPeekWidget p; ZanPeekRootView a, b;
    Open(p, a, "A", /*moves=*/true);
    p.OnLanded(p.landing_generation_);
    p.Close();
    const uint64_t a_close = p.closing_generation_;
    Check(p.closing_ != nullptr, "A moving back");
    content::WebContents* page_b = Open(p, b, "B");
    auto idx = [](const std::string& s) -> int {
      for (size_t i = 0; i < g_log.size(); ++i) if (g_log[i] == s) return int(i);
      return -1;
    };
    Check(idx("release A") >= 0 && idx("open B") >= 0 && idx("release A") < idx("open B") && !p.closing_,
          "A's layers back (its motion cut short) before B opens");
    p.FinishClosing(a_close);
    p.OnLanded(1);
    p.OnLandingDeadline(1);
    Check(p.widget_ && p.widget_->IsVisible() && p.contents_.get() == page_b && b.released == 0 &&
          !page_b->muted && page_b->ignoring() == 0 && b.settled == 0, "B untouched by A's late ends");
  }
  {  // 8. a page handed to the tab strip mid-opening
    ZanPeekWidget p; ZanPeekRootView root;
    Open(p, root, "A", /*moves=*/true);
    // Open as Tab / Split View
    std::unique_ptr<content::WebContents> adopted = p.TakeContents(true, true, /*for_promote=*/true);
    Check(root.pages_released == 1, "the pages behind are back before the tab strip moves panes");
    Check(adopted->ignoring() == 0 && !p.opening_ && !p.landing_deadline_.started,
          "its input back as it is handed over, before the tab shows");
    Check(p.Close(), "closes");
    Check(!p.closing_ && p.pending_widgets_.size() == 1 && !p.pending_widgets_[0]->IsVisible() &&
          p.pending_contents_.empty() && root.released == 1 && root.closing_for == 0 && !adopted->muted &&
          adopted->ignoring() == 0, "at once, no page held, nothing moved, the adopted page neither muted nor locked");
  }
  {  // 8b. to Split View: kept without its page till the card is there; closed on its way, it closes as any
    ZanPeekWidget p, q, n; ZanPeekRootView root, r, rn;
    Open(p, root, "A", /*moves=*/true);
    p.OnLanded(p.landing_generation_); root.switching = true;
    auto pane = p.TakeContents(true, true, /*for_promote=*/true);
    Check(p.CloseInternal(ZanPeekWidget::CloseKind::kSwitch) && p.closing_ && p.closing_->widget->IsVisible() &&
          root.held_for == p.closing_generation_ && root.abandoned == 0 && p.closing_deadline_.started &&
          !p.closing_->contents && !pane->muted, "on its way, with a deadline");
    p.FinishClosing(p.closing_generation_); Check(!p.closing_ && root.released == 1, "there: over");
    Open(q, r, "Q", /*moves=*/true);
    q.OnLanded(q.landing_generation_); r.switching = true;
    q.switch_ = std::make_unique<ZanPeekWidget::Switch>();
    Check(q.Close() && !q.switch_ && r.abandoned == 1 && r.closing_for == q.closing_generation_, "closed early: moves back");
    Open(n, rn, "N"); Check(n.CloseInternal(ZanPeekWidget::CloseKind::kSwitch) && !n.closing_ && rn.released == 1, "nothing on the way: at once");
  }
  {  // 9. no motion back: closed or hidden widget, reduced motion, no compositor, a close that cannot start
    for (int c = 0; c < 5; ++c) {
      ZanPeekWidget p; ZanPeekRootView root;
      Open(p, root, "A", /*moves=*/true);
      p.OnLanded(p.landing_generation_);
      if (c == 0) p.widget_->closed = true;
      if (c == 1) p.widget_->visible = false;
      if (c == 2) g_reduced = true;
      if (c == 3) p.widget_->has_compositor = false;
      if (c == 4) root.close_starts = false;
      Check(p.Close() && !p.closing_ && root.released == 1 && p.pending_widgets_.size() == 1 &&
            p.pending_contents_[0]->ignoring() == 0, "ended at once");
      Check(c == 4 ? root.closing_for != 0 : root.closing_for == 0, "no motion started where it must not");
      g_reduced = false;
    }
  }
  {  // 10. torn down natively; the browser window going; the owner going
    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A", /*moves=*/true);
    g_destroying = true;
    p.OnWidgetDestroying(p.widget_.get());
    g_destroying = false;
    Check(g_hidden_while_destroying == 0 && !p.widget_ && !p.closing_ && root.released == 1 && root.closing_for == 0 &&
          page->ignoring() == 0 && !p.opening_, "the Peek widget torn down: at once, never moved, never hidden");

    ZanPeekWidget b; ZanPeekRootView rb;
    views::Widget browser;
    content::WebContents* page_b = Open(b, rb, "B", /*moves=*/true);
    b.OnLanded(b.landing_generation_);
    b.browser_widget_ = &browser;
    b.afterglow_ = std::make_unique<int>(1);
    const uint64_t glow_gen = b.afterglow_generation_;
    b.OnWidgetDestroying(&browser);
    Check(b.afterglow_generation_ == glow_gen + 1, "a pulse's late end or deadline is stale after");
    Check(!b.closing_ && rb.closing_for == 0 && rb.released == 1 && !b.afterglow_ && page_b->ignoring() == 0 &&
          !b.browser_widget_, "the browser window going: at once, nothing moving, the tab's pulse dropped");

    ZanPeekWidget q; ZanPeekRootView r;
    content::WebContents* page_q = Open(q, r, "Q", /*moves=*/true);
    q.OnLanded(q.landing_generation_);
    q.Close();
    Check(q.closing_ != nullptr, "moving back");
    g_destroying = true;
    q.OnWidgetDestroying(q.closing_->widget.get());
    g_destroying = false;
    Check(g_hidden_while_destroying == 0 && !q.closing_ && r.released == 1 && page_q->ignoring() == 0 &&
          q.pending_widgets_[0]->IsVisible(), "a closing widget destroyed natively: ended, never hidden");

    ZanPeekWidget o; ZanPeekRootView ro;
    Open(o, ro, "O", /*moves=*/true);
    o.OnLanded(o.landing_generation_);
    o.Close();
    const int posted = o.posted_deletes;
    o.FinishClosing(o.closing_generation_, ZanPeekWidget::ClosingEnd::kOwnerGone);
    Check(!o.closing_ && o.posted_deletes == posted && o.pending_widgets_[0]->IsVisible(),
          "the owner going: nothing posted, nothing hidden");
  }
  {  // 11. a tab still pulsing stops before a Peek opens anew, not for an in-place open
    ZanPeekWidget p; ZanPeekRootView root;
    p.afterglow_ = std::make_unique<int>(1);
    p.afterglow_deadline_.started = true;
    Open(p, root, "A");
    Check(!p.afterglow_ && p.afterglow_generation_ == 1 && !p.afterglow_deadline_.started,
          "a new Peek: the pulse stopped (its layer back) first, its generation moved on");
    p.afterglow_ = std::make_unique<int>(2);
    Open(p, root, "A");
    Check(p.afterglow_ && p.afterglow_generation_ == 1, "an in-place open leaves it");
  }
  {  // the mock's lock holds its page weakly
    auto page = std::make_unique<content::WebContents>();
    std::optional<content::WebContents::ScopedIgnoreInputEvents> lock;
    lock.emplace(page->IgnoreInputEvents(std::nullopt));
    page.reset();
    lock.reset();
  }
  {  // 14. PreHandleKeyboardEvent, kHighPriority Esc / Cmd+W / Cmd+O, opening focus & queued focus/blur callbacks
    base::g_posted_tasks.clear();
    base::g_delayed_tasks.clear();
    ZanPeekWidget p; ZanPeekRootView root;
    views::Widget browser;
    browser.name = "browser";
    browser.active = false;
    p.browser_widget_ = &browser;

    // 14a. Context-menu open (reassert_focus=true) + early focus steal during opening animation:
    // menu teardown hands activation to browser -> OnWidgetActivationChanged queues 120ms close ->
    // queued ReassertFocusIfBrowserTookIt pulls activation back to Peek with focus on root_view_ ->
    // 120ms close callback runs and sees Peek active so it does NOT dismiss Peek.
    content::WebContents* page =
        Open(p, root, "CtxMenuEarly", /*moves=*/true, {110, 60}, /*reassert_focus=*/true);
    Check(p.opening_ && page->ignoring() == 1 && !page->focused &&
          root.view.focus_requests == 0 && root.root_focus_requests == 1 &&
          base::g_posted_tasks.size() == 1,
          "context-menu opening keeps focus on root_view_ and enqueues reassert task");
    // Repeated registration is idempotent (no duplicate FocusManager entries).
    p.RegisterAcceleratorsOn(p.widget_.get(), true);
    p.RegisterAcceleratorsOn(&browser, false);
    Check(p.widget_->GetFocusManager()->entries.size() == 26 && browser.GetFocusManager()->entries.size() == 1 &&
          p.widget_->GetFocusManager()->HasPriorityHandler(ui::Accelerator(ui::VKEY_W, ui::EF_PLATFORM_ACCELERATOR)) &&
          p.widget_->GetFocusManager()->HasPriorityHandler(ui::Accelerator(ui::VKEY_O, ui::EF_PLATFORM_ACCELERATOR)),
          "high-priority standalone shortcuts on Peek widget and Esc-only fallback on browser widget (idempotent)");
    for (ui::Accelerator page_key : {ui::Accelerator(ui::VKEY_F, ui::EF_PLATFORM_ACCELERATOR),
                                     ui::Accelerator(ui::VKEY_P, ui::EF_PLATFORM_ACCELERATOR),
                                     ui::Accelerator(ui::VKEY_S, ui::EF_PLATFORM_ACCELERATOR),
                                     ui::Accelerator(ui::VKEY_F12, ui::EF_NONE),
                                     ui::Accelerator(ui::VKEY_I, ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN),
                                     ui::Accelerator(ui::VKEY_J, ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN)}) {
      Check(!p.widget_->GetFocusManager()->HasPriorityHandler(page_key) &&
            p.PreHandleKeyboardEvent(page, {blink::WebInputEvent::Type::kRawKeyDown, page_key}) == content::KeyboardEventProcessingResult::NOT_HANDLED,
            "page-level shortcuts register at kNormalPriority and do not preempt web keydown");
    }

    p.widget_->active = false;
    browser.active = true;
    p.OnWidgetActivationChanged(p.widget_.get(), false);
    Check(base::g_delayed_tasks.size() == 1, "deactivation queues 120ms settle callback");
    RunPostedTasks();
    Check(p.widget_->active && p.widget_->activations == 1 &&
          root.root_focus_requests == 2 && !page->focused,
          "queued reassert pulls activation back to Peek and keeps focus on root_view_ during opening");
    RunDelayedTasks();
    Check(p.IsOpen(), "120ms settle callback does not close Peek after early reassert");

    // Esc during opening animation closes Peek via FocusManager and cleans up accelerators.
    Check(p.widget_->GetFocusManager()->ProcessAccelerator(
              ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE)),
          "Esc closes Peek even during opening IgnoreInputEvents window");
    Check(!p.IsOpen() && p.widget_ == nullptr && browser.GetFocusManager()->entries.empty(),
          "closing unregisters accelerators from both Peek and browser widgets");

    // 14b. Context-menu open + late focus steal after landing:
    // queued ReassertFocusIfBrowserTookIt restores web_view_ & contents_ focus.
    base::g_posted_tasks.clear();
    base::g_delayed_tasks.clear();
    p.browser_widget_ = &browser;
    browser.active = false;
    page = Open(p, root, "CtxMenuLate", /*moves=*/true, {110, 60}, /*reassert_focus=*/true);
    p.OnLanded(p.landing_generation_);
    Check(!p.opening_ && page->ignoring() == 0 && page->focused && root.view.focus_requests == 1,
          "after landing, web_view_ and contents_ receive focus");
    p.widget_->active = false;
    browser.active = true;
    page->focused = false;
    RunPostedTasks();
    Check(p.widget_->active && page->focused && root.view.focus_requests == 2,
          "post-landing queued reassert restores web contents focus");

    // 14c. Context-menu open when user switched to another app (browser inactive): no focus steal.
    base::g_posted_tasks.clear();
    page = Open(p, root, "OtherApp", /*moves=*/false, {110, 60}, /*reassert_focus=*/true);
    p.widget_->active = false;
    browser.active = false;
    const int acts_before = p.widget_->activations;
    RunPostedTasks();
    Check(!p.widget_->active && p.widget_->activations == acts_before,
          "queued reassert never steals focus from another app");
    p.widget_->active = true;

    // 14d. Rapid reopen: stale 120ms CloseIfFocusMovedToBrowser(old_gen) is ignored.
    base::g_posted_tasks.clear();
    base::g_delayed_tasks.clear();
    p.widget_->active = false;
    browser.active = true;
    p.OnWidgetActivationChanged(p.widget_.get(), false);  // binds old open_generation_
    Open(p, root, "Reopened", /*moves=*/false, {110, 60}, /*reassert_focus=*/false);
    p.widget_->active = false;  // even if momentarily inactive, old generation must not close it
    RunDelayedTasks();
    Check(p.IsOpen(), "stale 120ms blur-dismiss from prior open_generation_ is ignored");

    // 14e. Shift+Click open (reassert_focus=false): never enqueues reassert; clicking back into
    // parent browser window dismisses Peek cleanly after 120ms settle delay.
    base::g_posted_tasks.clear();
    base::g_delayed_tasks.clear();
    p.Close();
    p.browser_widget_ = &browser;
    browser.active = false;
    page = Open(p, root, "ShiftClick", /*moves=*/false, {110, 60}, /*reassert_focus=*/false);
    Check(base::g_posted_tasks.empty(), "Shift+Click open does not enqueue focus reassert");
    p.widget_->active = false;
    browser.active = true;
    p.OnWidgetActivationChanged(p.widget_.get(), false);
    RunPostedTasks();
    Check(!p.widget_->active, "Shift+Click open does not steal focus when user clicks parent browser");
    RunDelayedTasks();
    Check(!p.IsOpen(), "clicking back into parent browser dismisses Shift+Click Peek after 120ms");

    // 14f. PreHandleKeyboardEvent intercepts Esc / Cmd+W / Cmd+O before page JS.
    p.browser_widget_ = &browser;
    browser.active = false;
    page = Open(p, root, "PreHandle", /*moves=*/false);
    input::NativeWebKeyboardEvent shift_esc{
        blink::WebInputEvent::Type::kRawKeyDown,
        ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_SHIFT_DOWN)};
    Check(p.PreHandleKeyboardEvent(page, shift_esc) ==
              content::KeyboardEventProcessingResult::NOT_HANDLED,
          "Shift+Esc is not intercepted");
    input::NativeWebKeyboardEvent key_up{
        blink::WebInputEvent::Type::kKeyUp,
        ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE)};
    Check(p.PreHandleKeyboardEvent(page, key_up) ==
              content::KeyboardEventProcessingResult::NOT_HANDLED,
          "KeyUp is not intercepted");

    input::NativeWebKeyboardEvent repeat_o{
        blink::WebInputEvent::Type::kRawKeyDown,
        ui::Accelerator(ui::VKEY_O, ui::EF_PLATFORM_ACCELERATOR, /*repeat=*/true)};
    Check(p.PreHandleKeyboardEvent(page, repeat_o) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.IsOpen() && p.promoted_tab_calls == 0,
          "auto-repeat Cmd/Ctrl+O is swallowed without promoting");

    input::NativeWebKeyboardEvent cmd_o{
        blink::WebInputEvent::Type::kRawKeyDown,
        ui::Accelerator(ui::VKEY_O, ui::EF_PLATFORM_ACCELERATOR)};
    Check(p.PreHandleKeyboardEvent(page, cmd_o) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          !p.IsOpen() && p.promoted_tab_calls == 1,
          "PreHandleKeyboardEvent intercepts Cmd/Ctrl+O and promotes Peek to tab");
    Check(!p.CanHandleAccelerators(), "closed Peek refuses accelerators");

    p.browser_widget_ = &browser;
    page = Open(p, root, "CmdW", /*moves=*/false);
    input::NativeWebKeyboardEvent cmd_w{
        blink::WebInputEvent::Type::kRawKeyDown,
        ui::Accelerator(ui::VKEY_W, ui::EF_PLATFORM_ACCELERATOR)};
    Check(p.PreHandleKeyboardEvent(page, cmd_w) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          !p.IsOpen(),
          "PreHandleKeyboardEvent intercepts Cmd/Ctrl+W and closes Peek");

    p.browser_widget_ = &browser;
    page = Open(p, root, "BrowserEsc", /*moves=*/false);
    Check(browser.GetFocusManager()->ProcessAccelerator(
              ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE)) &&
          !p.IsOpen(),
          "Esc on parent browser widget closes open Peek");

    p.browser_widget_ = &browser;
    page = Open(p, root, "KeyDownEsc", /*moves=*/false);
    input::NativeWebKeyboardEvent repeat_raw_esc{
        blink::WebInputEvent::Type::kRawKeyDown,
        ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE, /*repeat=*/true)};
    Check(p.PreHandleKeyboardEvent(page, repeat_raw_esc) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.IsOpen(),
          "auto-repeat kRawKeyDown Esc (with EF_IS_REPEAT in modifiers) is swallowed without closing");
    input::NativeWebKeyboardEvent repeat_esc{
        blink::WebInputEvent::Type::kKeyDown,
        ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE, /*repeat=*/true)};
    Check(p.PreHandleKeyboardEvent(page, repeat_esc) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.IsOpen(),
          "auto-repeat kKeyDown Esc is swallowed without closing");
    input::NativeWebKeyboardEvent keydown_esc{
        blink::WebInputEvent::Type::kKeyDown,
        ui::Accelerator(ui::VKEY_ESCAPE, ui::EF_NONE)};
    Check(p.PreHandleKeyboardEvent(page, keydown_esc) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          !p.IsOpen(),
          "PreHandleKeyboardEvent intercepts kKeyDown Esc and closes Peek");

    // 14g. New Peek shortcuts via PreHandleKeyboardEvent + Toast cleanup on Close.
    p.browser_widget_ = &browser;
    page = Open(p, root, "Shortcuts", /*moves=*/false);
    p.toast_ = std::make_unique<ZanToastWidget>();
    auto send_key = [&](ui::KeyboardCode code, int mods) {
      input::NativeWebKeyboardEvent ev{blink::WebInputEvent::Type::kRawKeyDown,
                                       ui::Accelerator(code, mods)};
      return p.PreHandleKeyboardEvent(page, ev);
    };
    Check(send_key(ui::VKEY_C, ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.copy_url_calls == 1 && p.IsOpen(),
          "Ctrl/Cmd+Shift+C invokes CopyCurrentUrl without closing Peek");
    Check(send_key(ui::VKEY_R, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.reload_calls == 1,
          "Ctrl/Cmd+R reloads Peek");
    Check(send_key(ui::VKEY_R, ui::EF_PLATFORM_ACCELERATOR | ui::EF_SHIFT_DOWN) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.reload_bypass_calls == 1,
          "Ctrl/Cmd+Shift+R hard reloads Peek");
    Check(send_key(ui::VKEY_F5, ui::EF_NONE) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.reload_calls == 2,
          "F5 reloads Peek on Windows/non-Mac");
    Check(send_key(ui::VKEY_F5, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.reload_bypass_calls == 2,
          "Ctrl+F5 hard reloads Peek on Windows/non-Mac");
    Check(send_key(ui::VKEY_OEM_4, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.history_back_calls == 1,
          "Ctrl/Cmd+[ goes back");
    Check(send_key(ui::VKEY_OEM_6, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.history_forward_calls == 1,
          "Ctrl/Cmd+] goes forward");
    Check(send_key(ui::VKEY_LEFT, ui::EF_ALT_DOWN) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.history_back_calls == 2,
          "Alt+Left goes back on Windows/non-Mac");
    Check(send_key(ui::VKEY_RIGHT, ui::EF_ALT_DOWN) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.history_forward_calls == 2,
          "Alt+Right goes forward on Windows/non-Mac");
    Check(send_key(ui::VKEY_OEM_PLUS, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          send_key(ui::VKEY_ADD, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.zoom_in_calls == 2,
          "Zoom in shortcuts reach ZoomPage(IN)");
    Check(send_key(ui::VKEY_OEM_MINUS, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          send_key(ui::VKEY_SUBTRACT, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.zoom_out_calls == 2,
          "Zoom out shortcuts reach ZoomPage(OUT)");
    Check(send_key(ui::VKEY_0, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          send_key(ui::VKEY_NUMPAD0, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::HANDLED &&
          p.zoom_reset_calls == 2,
          "Zoom reset shortcuts reach ZoomPage(RESET)");
    Check(send_key(ui::VKEY_L, ui::EF_PLATFORM_ACCELERATOR) ==
              content::KeyboardEventProcessingResult::NOT_HANDLED,
          "Peek does not claim Ctrl/Cmd+L (no address bar)");
    Check(p.Close() && !p.toast_, "Closing Peek dismisses and resets toast_");
  }
  {
    // Stale OnPageDialogClosed task must not steal focus when another
    // web-modal dialog B opens before the queued task runs, nor after
    // open_generation_ advances.
    ZanPeekWidget p;
    ZanPeekRootView root;
    root.name = "ModalFocus";
    views::Widget browser;
    browser.name = "Browser";
    p.browser_widget_ = &browser;
    Open(p, root, "ModalFocus", /*moves=*/false);
    base::g_posted_tasks.clear();
    const int before_focus = p.shown_and_focused;

    // Dialog A closes -> queues delayed focus restoration.
    p.open_page_dialogs_ = 0;
    p.modal_dialog_active = false;
    p.OnPageDialogClosed();
    Check(base::g_posted_tasks.size() == 1,
          "OnPageDialogClosed queues delayed focus task when idle");

    // Modal B opens before the queued task executes -> task must be ignored.
    p.modal_dialog_active = true;
    auto stale_for_modal_b = std::move(base::g_posted_tasks.back());
    base::g_posted_tasks.pop_back();
    stale_for_modal_b();
    Check(p.shown_and_focused == before_focus,
          "stale OnPageDialogClosed task must not steal focus from active modal B");

    // While modal B is active, OnPageDialogClosed must not even enqueue.
    p.OnPageDialogClosed();
    Check(base::g_posted_tasks.empty(),
          "OnPageDialogClosed does not enqueue while standalone modal is active");

    // Modal B closes -> queues task, then open_generation_ advances -> ignored.
    p.modal_dialog_active = false;
    p.OnPageDialogClosed();
    Check(base::g_posted_tasks.size() == 1,
          "OnPageDialogClosed queues task once modal B closes");
    ++p.open_generation_;
    auto stale_for_open_gen = std::move(base::g_posted_tasks.back());
    base::g_posted_tasks.pop_back();
    stale_for_open_gen();
    Check(p.shown_and_focused == before_focus,
          "stale OnPageDialogClosed task must not run after open_generation_ changes");

    // Clean close with matching generations -> restores focus once.
    p.OnPageDialogClosed();
    Check(base::g_posted_tasks.size() == 1,
          "OnPageDialogClosed queues task for current open_generation_");
    auto fresh_task = std::move(base::g_posted_tasks.back());
    base::g_posted_tasks.pop_back();
    fresh_task();
    Check(p.shown_and_focused == before_focus + 1,
          "fresh OnPageDialogClosed task restores focus when no modal is active");
  }
  std::printf("peek_lifecycle_test (life): PASS\n");
  return 0;
}
"""

MOTION = STD_INCLUDES + r"""#include <cmath>

#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"

template <class T> using raw_ptr = T*;
namespace pm = zan::peek_motion;
static double g_now = 0;
namespace base {
struct TimeDelta { double ms; double InMillisecondsF() const { return ms; } };
struct TimeTicks {
  double ms = 0;
  static TimeTicks Now() { return {g_now}; }
  TimeDelta operator-(const TimeTicks& o) const { return {ms - o.ms}; }
};
template <class Sig> struct RepeatingCallback;
template <class R, class... A> struct RepeatingCallback<R(A...)> {
  std::function<R(A...)> f;
  R Run(A... a) const { return f(a...); }
};
using RepeatingClosure = RepeatingCallback<void()>;
struct OnceClosure {  // moved from: null, as base's
  std::function<void()> f;
  OnceClosure() = default;
  OnceClosure(OnceClosure&& o) noexcept : f(std::exchange(o.f, nullptr)) {}
  OnceClosure& operator=(OnceClosure&& o) noexcept { f = std::exchange(o.f, nullptr); return *this; }
  explicit operator bool() const { return static_cast<bool>(f); }
  void Run() && { auto g = std::exchange(f, nullptr); g(); }
};
template <class T> struct WeakPtr {
  std::shared_ptr<bool> alive;
  explicit operator bool() const { return alive && *alive; }
};
template <class T> struct WeakPtrFactory {
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  explicit WeakPtrFactory(T*) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() { return {alive}; }
};
static std::vector<std::function<void()>> g_posted;
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() { static SequencedTaskRunner r; return &r; }
  void PostTask(int, OnceClosure c) { g_posted.push_back(std::move(c.f)); }
};
}  // namespace base
#define FROM_HERE 0
static void RunPosted() {
  while (!base::g_posted.empty()) {
    auto tasks = std::move(base::g_posted);
    base::g_posted.clear();
    for (auto& t : tasks) t();
  }
}
namespace content {
enum class Visibility { HIDDEN, OCCLUDED, VISIBLE };
struct WebContents;
struct WebContentsObserver {
  WebContents* observed = nullptr;
  explicit WebContentsObserver(WebContents* w);
  virtual ~WebContentsObserver();
  virtual void WebContentsDestroyed() {}
  virtual void OnVisibilityChanged(Visibility) {}
};
struct WebContents {
  std::vector<WebContentsObserver*> obs;
  void SetVisibility(Visibility v) { for (auto* o : std::vector<WebContentsObserver*>(obs)) o->OnVisibilityChanged(v); }
  ~WebContents() {
    for (auto* o : std::vector<WebContentsObserver*>(obs)) { o->WebContentsDestroyed(); o->observed = nullptr; }
  }
};
inline WebContentsObserver::WebContentsObserver(WebContents* w) : observed(w) { w->obs.push_back(this); }
inline WebContentsObserver::~WebContentsObserver() { if (observed) std::erase(observed->obs, this); }
}  // namespace content
namespace gfx {
struct Size { int w = 100, h = 100; int width() const { return w; } int height() const { return h; } };
struct PointF { PointF(float, float) {} };
struct Transform {
  double s = 1;
  static Transform MakeScale(float f) { return {f}; }
  Transform operator*(const Transform& o) const { return {s * o.s}; }
};
inline Transform TransformAboutPivot(const PointF&, const Transform& t) { return t; }
struct RoundedCornersF { float r = 0; RoundedCornersF() = default; explicit RoundedCornersF(float v) : r(v) {} };
struct Rect { Size size() const { return {}; } };
}  // namespace gfx
namespace ui {
struct Layer;
struct LayerObserver { virtual ~LayerObserver() = default; virtual void LayerDestroyed(Layer*) {} };
struct Layer {
  gfx::Transform t;
  float o = 1;
  gfx::RoundedCornersF radii;
  LayerObserver* obs = nullptr;
  const gfx::Transform& transform() const { return t; }
  float opacity() const { return o; }
  const gfx::RoundedCornersF& rounded_corner_radii() const { return radii; }
  gfx::Rect bounds() const { return {}; }
  void AddObserver(LayerObserver* l) { obs = l; }
  void RemoveObserver(LayerObserver*) { obs = nullptr; }
  void SetTransform(const gfx::Transform& v) { t = v; }
  void SetOpacity(float v) { o = v; }
  void SetRoundedCornerRadius(const gfx::RoundedCornersF& v) { radii = v; }
  ~Layer() { if (obs) obs->LayerDestroyed(this); }
};
struct Compositor;
struct CompositorAnimationObserver {
  virtual ~CompositorAnimationObserver() = default;
  virtual void OnAnimationStep(base::TimeTicks) = 0;
  virtual void OnCompositingShuttingDown(Compositor*) = 0;
};
struct Compositor {
  std::vector<CompositorAnimationObserver*> obs;
  void AddAnimationObserver(CompositorAnimationObserver* o) { obs.push_back(o); }
  void RemoveAnimationObserver(CompositorAnimationObserver* o) { std::erase(obs, o); }
  void Frame(double at) {
    g_now = at;
    for (auto* o : std::vector<CompositorAnimationObserver*>(obs)) o->OnAnimationStep({at});
  }
  void ShutDown() {
    for (auto* o : std::vector<CompositorAnimationObserver*>(obs)) o->OnCompositingShuttingDown(this);
  }
};
}  // namespace ui
"""

MOTION_MAIN = r"""
struct ZanPeekWidget { class Afterglow; };
static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "PEEK_MOTION_FAIL: %s\n", what); std::exit(1); }
}

struct Run {
  int frames = 0, landed = 0, finished = 0;
  pm::Frame last;
  PeekMotion::Callbacks callbacks() {
    PeekMotion::Callbacks c;
    c.apply.f = [this](const pm::Frame& f) { ++frames; last = f; };
    c.landed.f = [this] { ++landed; };
    c.finished.f = [this] { ++finished; };
    return c;
  }
};

@AFTERGLOW@
static std::unique_ptr<PeekMotion> Make(Run& run) {
  return std::make_unique<PeekMotion>(pm::Rect{0, 0, 1000, 700}, run.callbacks());
}

int main() {
  {  // 11. layers put back exactly; never compounded; a layer gone first left alone
    ui::Layer page;
    page.o = 0.8f;
    page.radii = gfx::RoundedCornersF(3);
    {
      PeekLayerTouch a(&page);
      a.Set(0.97, 0.3);
      a.Set(0.97, 0.3);
      Check(std::abs(page.t.s - 0.97) < 1e-6 && std::abs(page.o - 0.24f) < 1e-6 && page.radii.r == 3,
            "set twice: once (0.97, of what it was found as), corners unchanged");
      a.Set(1, 1);
      Check(page.radii.r == 3, "unrounded: its own corners");
    }
    Check(page.t.s == 1 && page.o == 0.8f && page.radii.r == 3, "A gone: the page as found");
    {
      PeekLayerTouch flat(&page);
      page.radii = gfx::RoundedCornersF(5);  // its own corners changed by others meanwhile
      flat.Set(0.9, 0.5);
      Check(page.radii.r == 5, "never rounded: its corners never written");
    }
    Check(page.radii.r == 5, "never rounded: its corners not put back either");
    page.radii = gfx::RoundedCornersF(3);
    {
      PeekLayerTouch b(&page);
      b.Set(0.97, 0.3);
      Check(std::abs(page.t.s - 0.97) < 1e-6, "B reads the page's own values (no 0.97 x 0.97)");
    }
    Check(page.t.s == 1 && page.o == 0.8f, "B gone: as found");
    auto gone = std::make_unique<ui::Layer>();
    auto orphan = std::make_unique<PeekLayerTouch>(gone.get());
    gone.reset();
    orphan->Set(0.5, 0.5);
    orphan.reset();  // nothing touched, nothing freed twice (ASan)
  }
  {  // 12a. no compositor: lands at once; reduced motion: lands at once without a frame loop
    ui::Layer page;
    Run run;
    auto m = Make(run);
    g_now = 1000;
    m->BeginOpen(nullptr, false);
    Check(run.landed == 1 && m->landed(), "no compositor: landed at once");
    Check(!m->BeginClose(nullptr), "no compositor: a close cannot move");
    ui::Compositor c;
    Run r2;
    auto m2 = Make(r2);
    m2->BeginOpen(&c, true);
    Check(r2.landed == 1 && c.obs.empty(), "reduced motion: landed at once, nothing stepping");
    m.reset();
    Check(page.t.s == 1 && page.o == 1, "dropped: the page behind put back");
  }
  {  // 12f. a frame 200 ms late moves the card on by one step, and it still lands
    ui::Compositor c;
    Run run;
    auto m = Make(run);
    g_now = 0;
    m->BeginOpen(&c, false);
    m->StartArc(&c, pm::Rect{100, 100, 220, 154});
    c.Frame(16);
    const double before = run.last.card.scale;
    g_now = 216;
    Check(m->Current().card.scale < 0.75, "asked during the stall: not ahead of the next frame");
    c.Frame(216);
    Check(run.last.card.scale > before && run.last.card.scale < 0.75 && run.landed == 0,
          "a late frame does not skip the way");
    for (double t = 232; t <= 2000; t += 16) c.Frame(t);
    Check(run.landed == 1 && run.last.at_rest, "it lands all the same");
  }
  {  // 12c. the compositor going: an opening lands, a close ends; awaiting the arc: lands too
    for (int phase = 0; phase < 3; ++phase) {
      ui::Compositor c;
      Run run;
      auto m = Make(run);
      g_now = 0;
      m->BeginOpen(&c, false);
      if (phase >= 1) m->StartArc(&c, pm::Rect{100, 100, 736, 644});
      if (phase == 2) {
        for (double t = 0; t <= 2000; t += 16) c.Frame(t);
        m->BeginClose(&c);
        c.Frame(2016);
      }
      c.ShutDown();
      Check(c.obs.empty(), "nothing left stepping");
      Check(phase == 2 ? run.finished == 1 : run.landed == 1, "the compositor going ends it at once");
    }
  }
  {  // 12d. resized mid-close: it ends; a stale compositor never stepped
    ui::Compositor c;
    Run run;
    auto m = Make(run);
    g_now = 0;
    m->BeginOpen(&c, false);
    m->StartArc(&c, pm::Rect{100, 100, 736, 644});
    for (double t = 0; t <= 2000; t += 16) c.Frame(t);
    m->BeginClose(&c);
    m->Resize(&c, pm::Rect{0, 0, 800, 600});
    Check(run.finished == 1 && c.obs.empty(), "resized mid-close: ended");
  }
  {  // 12e. its landing closing it at once (the owner let go inside the callback): nothing touched after
    for (int reduced = 0; reduced < 2; ++reduced) {
      ui::Layer page;
      ui::Compositor c;
      std::unique_ptr<PeekMotion> m;
      int landed = 0;
      PeekMotion::Callbacks cb;
      cb.apply.f = [](const pm::Frame&) {};
      cb.landed.f = [&] { ++landed; m.reset(); };
      cb.finished.f = [] {};
      m = std::make_unique<PeekMotion>(pm::Rect{0, 0, 1000, 700}, cb);
      g_now = 0;
      m->BeginOpen(&c, reduced);
      if (m) {
        m->StartArc(&c, pm::Rect{100, 100, 736, 644});
        for (double t = 0; t <= 2000 && m; t += 16) c.Frame(t);
      }
      Check(!m && landed == 1 && c.obs.empty() && page.t.s == 1 && page.o == 1,
            "destroyed by its landing: unobserved, the page put back, no use after (ASan)");
    }
    ui::Compositor c;
    std::unique_ptr<PeekMotion> m;
    PeekMotion::Callbacks cb;
    cb.apply.f = [](const pm::Frame&) {};
    cb.landed.f = [] {};
    cb.finished.f = [&] { m.reset(); };
    m = std::make_unique<PeekMotion>(pm::Rect{0, 0, 1000, 700}, cb);
    g_now = 0;
    m->BeginOpen(&c, false);
    m->StartArc(&c, pm::Rect{100, 100, 736, 644});
    for (double t = 0; t <= 2000; t += 16) c.Frame(t);
    m->BeginClose(&c);
    for (double t = 2000; t <= 4000 && m; t += 16) c.Frame(t);
    Check(!m && c.obs.empty(), "destroyed by its finish: unobserved, no use after");
  }
  {  // 13. a pulse: its end, the compositor, the layer, the page going or hidden
    auto glow = [](content::WebContents* page, ui::Layer* layer, ui::Compositor* c, int* done,
                   int* put_back = nullptr) {
      base::OnceClosure d, back;
      d.f = [done] { ++*done; };
      back.f = [layer, put_back] { if (put_back) { Check(layer->t.s == 1, "put back first"); ++*put_back; } };
      return std::make_unique<ZanPeekWidget::Afterglow>(page, layer, c, std::move(d), std::move(back));
    };
    {
      content::WebContents page; ui::Layer layer; ui::Compositor c; int done = 0, put_back = 0;
      g_now = 0;
      auto a = glow(&page, &layer, &c, &done, &put_back);
      for (double t = 0; t <= 2000; t += 16) c.Frame(t);
      RunPosted();
      Check(done == 1 && c.obs.empty(), "it ends by itself, told once, posted");
      a.reset();
      Check(layer.t.s == 1 && layer.o == 1 && put_back == 1, "the layer put back as it goes, then told");
    }
    {
      content::WebContents page; ui::Layer layer; ui::Compositor c; int done = 0;
      auto a = glow(&page, &layer, &c, &done);
      c.Frame(100);
      c.ShutDown();
      Check(c.obs.empty() && done == 0, "the compositor going: unobserved at once, told later");
      RunPosted();
      c.ShutDown();
      RunPosted();
      Check(done == 1, "told once");
    }
    {
      content::WebContents page; ui::Compositor c; int done = 0;
      auto layer = std::make_unique<ui::Layer>();
      auto a = glow(&page, layer.get(), &c, &done);
      layer.reset();
      for (double t = 0; t <= 2000; t += 16) c.Frame(t);
      RunPosted();
      a.reset();
      Check(done == 1, "its layer gone first: nothing touched (ASan), it still ends");
    }
    {
      auto page = std::make_unique<content::WebContents>();
      ui::Layer layer; ui::Compositor c; int done = 0;
      auto a = glow(page.get(), &layer, &c, &done);
      page.reset();
      Check(c.obs.empty(), "its page destroyed: stepping no more");
      RunPosted();
      Check(done == 1, "told once");
      a.reset();
      Check(layer.o == 1 && layer.t.s == 1, "the layer put back");
    }
    {
      content::WebContents page; ui::Layer layer; ui::Compositor c; int done = 0;
      auto a = glow(&page, &layer, &c, &done);
      page.SetVisibility(content::Visibility::OCCLUDED);
      Check(c.obs.size() == 1, "occluded: goes on");
      page.SetVisibility(content::Visibility::HIDDEN);
      page.SetVisibility(content::Visibility::HIDDEN);
      RunPosted();
      Check(c.obs.empty() && done == 1, "hidden: ends, told once");
    }
  }
  std::printf("peek_lifecycle_test (motion): PASS\n");
  return 0;
}
"""


DELEGATE_HARNESS = STD_INCLUDES + r"""
#include <deque>
#define FROM_HERE 0
#define BUILDFLAG(x) 0
namespace prefs {
inline constexpr char kFullscreenAllowed[] = "fullscreen.allowed";
}
namespace base {
template <class T> struct WeakPtr {
  T* ptr = nullptr;
  std::shared_ptr<bool> alive;
  explicit operator bool() const { return ptr && alive && *alive; }
  T* get() const { return ptr; }
  T* operator->() const { return ptr; }
};
template <class T> struct WeakPtrFactory {
  T* owner = nullptr;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  explicit WeakPtrFactory(T* o) : owner(o) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() { return {owner, alive}; }
};
template <class Fn, class... Args>
std::function<void()> BindOnce(Fn fn, Args... args) {
  return [fn = std::move(fn), args...]() mutable { fn(std::move(args)...); };
}
struct SequencedTaskRunner {
  std::deque<std::function<void()>> queue;
  static SequencedTaskRunner* GetCurrentDefault() {
    static SequencedTaskRunner r;
    return &r;
  }
  void PostTask(int, std::function<void()> cb) { queue.push_back(std::move(cb)); }
  void RunAll() {
    while (!queue.empty()) {
      auto cb = std::move(queue.front());
      queue.pop_front();
      cb();
    }
  }
};
}  // namespace base
struct FakePrefs {
  bool fullscreen_allowed = true;
  bool GetBoolean(const char*) const { return fullscreen_allowed; }
};
struct Profile {
  FakePrefs prefs;
  FakePrefs* GetPrefs() { return &prefs; }
  static Profile* FromBrowserContext(void* bc) { return static_cast<Profile*>(bc); }
};
namespace blink::mojom {
struct FullscreenOptions { int64_t display_id = -1; };
}
namespace content {
enum class PictureInPictureResult { kSuccess, kNotSupported };
struct GlobalRenderFrameHostId { int id = 0; };
struct RenderFrameHost;
struct WebContents;
struct WebContentsDelegate {
  virtual ~WebContentsDelegate() = default;
  virtual bool CanEnterFullscreenModeForTab(RenderFrameHost*) { return true; }
  virtual void EnterFullscreenModeForTab(RenderFrameHost*, const blink::mojom::FullscreenOptions&) {}
  virtual void ExitFullscreenModeForTab(WebContents*) {}
  virtual bool IsFullscreenForTabOrPending(const WebContents*) { return false; }
  virtual PictureInPictureResult EnterPictureInPicture(WebContents*) {
    return PictureInPictureResult::kNotSupported;
  }
  virtual void ExitPictureInPicture() {}
};
struct WebContents {
  Profile* profile = nullptr;
  WebContentsDelegate* delegate = nullptr;
  bool is_fullscreen = false;
  int exit_fullscreen_calls = 0;
  base::WeakPtrFactory<WebContents> weak{this};
  void* GetBrowserContext() const { return profile; }
  WebContentsDelegate* GetDelegate() const { return delegate; }
  bool IsFullscreen() const { return is_fullscreen; }
  base::WeakPtr<WebContents> GetWeakPtr() { return weak.GetWeakPtr(); }
  void ExitFullscreen(bool) { ++exit_fullscreen_calls; }
  static WebContents* FromRenderFrameHost(RenderFrameHost* rfh);
};
struct RenderFrameHost;
struct WeakDocumentPtr {
  RenderFrameHost* rfh = nullptr;
  std::shared_ptr<bool> doc_alive;
  RenderFrameHost* AsRenderFrameHostIfValid() const {
    return (doc_alive && *doc_alive) ? rfh : nullptr;
  }
};
struct RenderFrameHost {
  GlobalRenderFrameHostId gid{1};
  WebContents* owner = nullptr;
  bool active = true;
  std::shared_ptr<bool> doc_alive = std::make_shared<bool>(true);
  GlobalRenderFrameHostId GetGlobalId() const { return gid; }
  bool IsActive() const { return active; }
  WeakDocumentPtr GetWeakDocumentPtr() { return WeakDocumentPtr{this, doc_alive}; }
  void CommitNewDocument() {
    *doc_alive = false;
    doc_alive = std::make_shared<bool>(true);
  }
};
WebContents* WebContents::FromRenderFrameHost(RenderFrameHost* rfh) {
  return rfh ? rfh->owner : nullptr;
}
}  // namespace content
struct PictureInPictureWindowManager {
  int exit_calls = 0;
  static PictureInPictureWindowManager* GetInstance() {
    static PictureInPictureWindowManager inst;
    return &inst;
  }
  bool ExitPictureInPicture() { ++exit_calls; return true; }
};
struct FakeBrowserDelegate : content::WebContentsDelegate {
  bool allow_fullscreen = true;
  int can_enter_calls = 0;
  int enter_fs_calls = 0;
  int enter_pip_calls = 0;
  int64_t last_display_id = -1;
  bool CanEnterFullscreenModeForTab(content::RenderFrameHost*) override {
    ++can_enter_calls;
    return allow_fullscreen;
  }
  void EnterFullscreenModeForTab(content::RenderFrameHost*,
                                 const blink::mojom::FullscreenOptions& opts) override {
    ++enter_fs_calls;
    last_display_id = opts.display_id;
  }
  content::PictureInPictureResult EnterPictureInPicture(content::WebContents*) override {
    ++enter_pip_calls;
    return content::PictureInPictureResult::kSuccess;
  }
};
struct TabStripModelDelegate {
  bool editable = true;
  bool IsTabStripEditable() const { return editable; }
};
struct TabStripModel {
  bool closing = false;
  TabStripModelDelegate* del = nullptr;
  bool closing_all() const { return closing; }
  TabStripModelDelegate* delegate() const { return del; }
};
struct BrowserWindowInterface {
  TabStripModel* model = nullptr;
  TabStripModel* GetTabStripModel() const { return model; }
};
namespace views {
struct Widget {
  bool closed = false;
  bool IsClosed() const { return closed; }
};
}  // namespace views
namespace zan {
struct ZanPeekWidget : content::WebContentsDelegate {
  BrowserWindowInterface* browser_ = nullptr;
  views::Widget* host_widget_ = nullptr;
  std::unique_ptr<content::WebContents> contents_;
  bool beforeunload_pending_ = false;
  std::function<bool(bool)> on_promote;
  views::Widget* GetBrowserWidget() const { return host_widget_; }
  bool PromoteToTab(bool activate) { return on_promote ? on_promote(activate) : false; }
  bool CanEnterFullscreenModeForTab(content::RenderFrameHost* requesting_frame) override;
  void EnterFullscreenModeForTab(content::RenderFrameHost* requesting_frame,
                                 const blink::mojom::FullscreenOptions& options) override;
  void ExitFullscreenModeForTab(content::WebContents* web_contents) override;
  bool IsFullscreenForTabOrPending(const content::WebContents* web_contents) override;
  content::PictureInPictureResult EnterPictureInPicture(content::WebContents* web_contents) override;
  void ExitPictureInPicture() override;
};
@DELEGATE_METHODS@
}  // namespace zan

int main() {
  auto* runner = base::SequencedTaskRunner::GetCurrentDefault();
  TabStripModelDelegate tab_strip_delegate;
  TabStripModel tab_strip_model{false, &tab_strip_delegate};
  BrowserWindowInterface browser{&tab_strip_model};
  views::Widget host_widget;
  Profile profile;
  FakeBrowserDelegate target;
  auto make_peek = [&]() {
    zan::ZanPeekWidget p;
    p.browser_ = &browser;
    p.host_widget_ = &host_widget;
    p.contents_ = std::make_unique<content::WebContents>();
    p.contents_->profile = &profile;
    p.contents_->delegate = &p;
    return p;
  };
  // 1. CanEnterFullscreenModeForTab gates beforeunload, inactive, foreign,
  // missing/closing/uneditable tab strip, closed host widget, and pref.
  {
    auto p = make_peek();
    content::WebContents other;
    content::RenderFrameHost rfh{{1}, p.contents_.get(), true};
    content::RenderFrameHost inactive{{2}, p.contents_.get(), false};
    content::RenderFrameHost foreign{{3}, &other, true};
    assert(p.CanEnterFullscreenModeForTab(&rfh));
    assert(!p.CanEnterFullscreenModeForTab(&inactive));
    assert(!p.CanEnterFullscreenModeForTab(&foreign));
    assert(!p.IsFullscreenForTabOrPending(p.contents_.get()));
    p.beforeunload_pending_ = true;
    assert(!p.CanEnterFullscreenModeForTab(&rfh));
    p.beforeunload_pending_ = false;
    tab_strip_delegate.editable = false;
    assert(!p.CanEnterFullscreenModeForTab(&rfh));
    tab_strip_delegate.editable = true;
    tab_strip_model.closing = true;
    assert(!p.CanEnterFullscreenModeForTab(&rfh));
    tab_strip_model.closing = false;
    browser.model = nullptr;
    assert(!p.CanEnterFullscreenModeForTab(&rfh));
    browser.model = &tab_strip_model;
    host_widget.closed = true;
    assert(!p.CanEnterFullscreenModeForTab(&rfh));
    host_widget.closed = false;
    profile.prefs.fullscreen_allowed = false;
    assert(!p.CanEnterFullscreenModeForTab(&rfh));
    profile.prefs.fullscreen_allowed = true;
  }
  // 2. Promote succeeds + new_delegate allows -> forwards once.
  {
    auto p = make_peek();
    target = FakeBrowserDelegate{};
    std::unique_ptr<content::WebContents> promoted;
    content::RenderFrameHost rfh{{10}, p.contents_.get(), true};
    p.on_promote = [&](bool activate) {
      assert(activate);
      promoted = std::move(p.contents_);
      promoted->delegate = &target;
      return true;
    };
    p.EnterFullscreenModeForTab(&rfh, blink::mojom::FullscreenOptions{77});
    runner->RunAll();
    assert(target.can_enter_calls == 1 && target.enter_fs_calls == 1 &&
           target.last_display_id == 77 && promoted->exit_fullscreen_calls == 0);
  }
  // 3. Promote fails -> async ExitFullscreen(false) for original active document.
  {
    auto p = make_peek();
    content::RenderFrameHost rfh{{11}, p.contents_.get(), true};
    p.on_promote = [&](bool) { return false; };
    p.EnterFullscreenModeForTab(&rfh, blink::mojom::FullscreenOptions{});
    assert(p.contents_->exit_fullscreen_calls == 0);
    runner->RunAll();
    assert(p.contents_->exit_fullscreen_calls == 1);
  }
  // 4. WebContents destroyed during promote -> safe no-op.
  {
    auto p = make_peek();
    content::RenderFrameHost rfh{{12}, p.contents_.get(), true};
    p.on_promote = [&](bool) {
      p.contents_.reset();
      return true;
    };
    p.EnterFullscreenModeForTab(&rfh, blink::mojom::FullscreenOptions{});
    runner->RunAll();
  }
  // 5. Document navigated / frame inactive after promote -> no forward, late exit skipped.
  for (bool new_doc : {true, false}) {
    auto p = make_peek();
    target = FakeBrowserDelegate{};
    std::unique_ptr<content::WebContents> promoted;
    content::RenderFrameHost rfh{{13}, p.contents_.get(), true};
    p.on_promote = [&](bool) {
      promoted = std::move(p.contents_);
      promoted->delegate = &target;
      if (new_doc) rfh.CommitNewDocument();
      else rfh.active = false;
      return true;
    };
    p.EnterFullscreenModeForTab(&rfh, blink::mojom::FullscreenOptions{});
    runner->RunAll();
    assert(target.enter_fs_calls == 0 && promoted->exit_fullscreen_calls == 0);
  }
  // 6. New delegate null, self, or refuses CanEnter -> no forward, async ExitFullscreen.
  for (int mode : {0, 1, 2}) {
    auto p = make_peek();
    target = FakeBrowserDelegate{};
    target.allow_fullscreen = (mode != 2);
    std::unique_ptr<content::WebContents> promoted;
    content::RenderFrameHost rfh{{14}, p.contents_.get(), true};
    p.on_promote = [&](bool) {
      promoted = std::move(p.contents_);
      promoted->delegate = (mode == 0) ? nullptr : (mode == 1) ? static_cast<content::WebContentsDelegate*>(&p) : &target;
      return true;
    };
    p.EnterFullscreenModeForTab(&rfh, blink::mojom::FullscreenOptions{});
    runner->RunAll();
    assert(target.enter_fs_calls == 0 && promoted->exit_fullscreen_calls == 1);
  }
  // 7. Late async exit after same-RFH new document commit OR after a newer
  // fullscreen session started must NEVER exit the newer document/fullscreen.
  for (int race : {0, 1}) {
    auto p = make_peek();
    target = FakeBrowserDelegate{};
    target.allow_fullscreen = false;
    std::unique_ptr<content::WebContents> promoted;
    content::RenderFrameHost rfh{{15}, p.contents_.get(), true};
    p.on_promote = [&](bool) {
      promoted = std::move(p.contents_);
      promoted->delegate = &target;
      return true;
    };
    p.EnterFullscreenModeForTab(&rfh, blink::mojom::FullscreenOptions{});
    assert(runner->queue.size() == 1);
    if (race == 0) {
      promoted->is_fullscreen = true;  // newer fullscreen started before task ran
    } else {
      rfh.CommitNewDocument();  // same RFH ID committed a new document before task ran
    }
    runner->RunAll();
    assert(promoted->exit_fullscreen_calls == 0);
  }
  // 8. EnterPictureInPicture: promote & forward, fail/null/self -> kNotSupported.
  {
    auto p = make_peek();
    target = FakeBrowserDelegate{};
    std::unique_ptr<content::WebContents> promoted;
    p.on_promote = [&](bool activate) {
      assert(activate);
      promoted = std::move(p.contents_);
      promoted->delegate = &target;
      return true;
    };
    assert(p.EnterPictureInPicture(p.contents_.get()) == content::PictureInPictureResult::kSuccess);
    assert(target.enter_pip_calls == 1);
  }
  for (int mode : {0, 1, 2}) {
    auto p = make_peek();
    std::unique_ptr<content::WebContents> promoted;
    p.on_promote = [&](bool) {
      if (mode == 0) return false;
      promoted = std::move(p.contents_);
      promoted->delegate = (mode == 1) ? nullptr : static_cast<content::WebContentsDelegate*>(&p);
      return true;
    };
    assert(p.EnterPictureInPicture(p.contents_.get()) == content::PictureInPictureResult::kNotSupported);
  }
  {
    auto p = make_peek();
    p.ExitPictureInPicture();
    assert(PictureInPictureWindowManager::GetInstance()->exit_calls == 1);
  }
  std::printf("peek_lifecycle_test (delegate): PASS\n");
  return 0;
}
"""


def build_and_run(code: str, name: str, extra: tuple = ()) -> None:
    compile_and_run(
        code,
        name,
        extra_flags=["-Wno-unused-parameter"],
        extra_sources=extra,
    )


def main() -> int:
    request = take("bool ZanPeekWidget::RequestClose() {")
    assert "PromoteToTab" not in request and "CloseWebContentsAt" not in request, \
        "dismissal must not activate a tab or add it to recently closed"
    root = SRC[SRC.index("class ZanPeekRootView :"):]
    life = (
        LIFE.replace("@FINAL_CARD@", extract_braced(root, "pm::Rect Final() const"))
        .replace("@AWAITING_FRAME@", extract_braced(root, "pm::Frame AwaitingFrame() const"))
        + take("struct ZanPeekWidget::Opening {", "\n};\n")
        + take("struct ZanPeekWidget::Closing {", "\n};\n")
        + take("void ZanPeekWidget::EndMotionsBeforeOpen(bool shown) {")
        + take("void ZanPeekWidget::DidOpen(bool was_shown,")
        + take("void ZanPeekWidget::BeginOpening(")
        + take("void ZanPeekWidget::OnLandingDeadline(uint64_t generation) {")
        + take("void ZanPeekWidget::OnLanded(uint64_t generation) {")
        + take("void ZanPeekWidget::CancelOpening() {")
        + take("void ZanPeekWidget::RegisterAcceleratorsOn(")
        + take("void ZanPeekWidget::UnregisterAcceleratorsFrom(")
        + take("void ZanPeekWidget::ReassertFocusIfBrowserTookIt(")
        + take("void ZanPeekWidget::CloseIfFocusMovedToBrowser(")
        + take("void ZanPeekWidget::OnWidgetActivationChanged(")
        + take("bool ZanPeekWidget::CanHandleAccelerators() const {")
        + take("bool ZanPeekWidget::AcceleratorPressed(")
        + take("content::KeyboardEventProcessingResult ZanPeekWidget::PreHandleKeyboardEvent(")
        + take("std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(")
        + take("void ZanPeekWidget::OnEscape() {")
        + request
        + take("void ZanPeekWidget::BeforeUnloadFired(")
        + take("void ZanPeekWidget::UpdateControls() {") + take("void ZanPeekWidget::PromoteWithoutHeader() {")
        + take("bool ZanPeekWidget::Close() {")
        + take("bool ZanPeekWidget::CloseInternal(CloseKind kind) {")
        + take("void ZanPeekWidget::FinishClosing(uint64_t generation, ClosingEnd end) {")
        + take("void ZanPeekWidget::OnWidgetDestroying(views::Widget* widget) {")
        + take("void ZanPeekWidget::OnPageDialogClosed() {")
        + LIFE_MAIN
    )
    build_and_run(life, "peek_life")
    motion = (
        MOTION
        + take("double Ms(base::TimeTicks t) {")
        + take("class PeekLayerTouch : public ui::LayerObserver {", "\n};\n")
        + take("class PeekMotion : public ui::CompositorAnimationObserver {", "\n};\n")
        + MOTION_MAIN.replace("@AFTERGLOW@", take("class ZanPeekWidget::Afterglow : public ui::CompositorAnimationObserver,", "\n};\n"))
    )
    build_and_run(motion, "peek_motion", (ZAN_DIR / "zan_peek_motion_policy.cc",))
    delegate_methods = extract_slice(
        SRC,
        "bool ZanPeekWidget::CanEnterFullscreenModeForTab(",
        "void ZanPeekWidget::OnWidgetBoundsChanged(",
    )
    build_and_run(
        DELEGATE_HARNESS.replace("@DELEGATE_METHODS@", delegate_methods),
        "peek_delegate",
    )
    print("peek_lifecycle_test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
