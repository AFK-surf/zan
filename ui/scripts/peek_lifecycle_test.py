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
     at once, a close ends at once; a close cannot start before the arc or
     without a compositor; a full open and close step to the end, landing and
     finishing once; dropping the motion puts the pages behind back.
Evidence tier: Mock host (source taken from production, Chromium mocked).
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_peek_widget.cc").read_text(encoding="utf-8")


def take(start: str, end: str = "\n}\n") -> str:
    i = SRC.index(start)
    return SRC[i : SRC.index(end, i) + len(end)]


LIFE = r"""
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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
template <class... A> int BindOnce(A&&...) { return 0; }
struct OneShotTimer {
  bool started = false;
  template <class... A> void Start(A&&...) { started = true; }
  void Stop() { started = false; }
};
}  // namespace base
namespace gfx {
struct Point { int x_ = 0, y_ = 0; int x() const { return x_; } int y() const { return y_; } };
struct Size { int w = 0, h = 0; };
struct SizeF {};
struct PointF { float x = 0, y = 0; explicit PointF(const Point& p) : x(p.x_), y(p.y_) {} };
struct Rect {
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  explicit Rect(Size s) : w_(s.w), h_(s.h) {}
  int x() const { return x_; } int y() const { return y_; } int width() const { return w_; }
  int height() const { return h_; }
  Size size() const { return {w_, h_}; }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  void Offset(int dx, int dy) { x_ += dx; y_ += dy; }
  void Intersect(const Rect& o) {
    const int l = std::max(x_, o.x_), t = std::max(y_, o.y_);
    const int r = std::min(x_ + w_, o.x_ + o.w_), b = std::min(y_ + h_, o.y_ + o.h_);
    *this = r > l && b > t ? Rect(l, t, r - l, b - t) : Rect();
  }
};
struct RectF {
  float x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  RectF() = default;
  RectF(float x, float y, float w, float h) : x_(x), y_(y), w_(w), h_(h) {}
  RectF(const PointF& p, const SizeF&) : x_(p.x), y_(p.y) {}
  explicit RectF(const Rect& r) : x_(r.x_), y_(r.y_), w_(r.w_), h_(r.h_) {}
  float x() const { return x_; } float y() const { return y_; }
  bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  void Intersect(const RectF& o) {
    const float l = std::max(x_, o.x_), t = std::max(y_, o.y_);
    const float r = std::min(x_ + w_, o.x_ + o.w_), b = std::min(y_ + h_, o.y_ + o.h_);
    *this = r > l && b > t ? RectF(l, t, r - l, b - t) : RectF();
  }
};
inline Rect ToEnclosingRect(const RectF& r) {
  const int l = int(std::floor(r.x_)), t = int(std::floor(r.y_));
  return Rect(l, t, int(std::ceil(r.x_ + r.w_)) - l, int(std::ceil(r.y_ + r.h_)) - t);
}
struct ImageSkia { bool null = true; bool isNull() const { return null; } };
struct Animation { static bool PrefersReducedMotion() { return g_reduced; } };
}  // namespace gfx
struct SkBitmap { bool pixels = false; void reset() { pixels = false; } };
static gfx::Rect g_subset;
static int g_subsets = 0;
static gfx::ImageSkia CopySubset(const SkBitmap&, float, const gfx::Rect& dip) {
  ++g_subsets;
  g_subset = dip;
  return gfx::ImageSkia{dip.IsEmpty()};
}
namespace base {
struct Value {
  enum Kind { kNone, kList, kDouble, kInt } kind = kNone;
  double d = 0;
  std::vector<Value> list;
  bool is_list() const { return kind == kList; }
  const std::vector<Value>& GetList() const { return list; }
  bool is_double() const { return kind == kDouble; }
  bool is_int() const { return kind == kInt; }
  double GetDouble() const { return d; }
};
}  // namespace base
namespace ui { struct Layer; }
namespace content {
struct WebContents {
  std::string name;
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
struct View {};
struct Widget {
  std::string name;
  bool visible = true;
  bool closed = false;
  bool has_compositor = true;
  bool IsVisible() const { return visible; }
  bool IsClosed() const { return closed; }
  void* GetCompositor() const { return has_compositor ? const_cast<Widget*>(this) : nullptr; }
  View* GetRootView() { return nullptr; }
  gfx::Rect GetClientAreaBoundsInScreen() const { return gfx::Rect(0, 0, 0, 700); }
  void Hide() {
    if (g_destroying) ++g_hidden_while_destroying;
    visible = false;
  }
};
struct WebView {
  content::WebContents* shown = nullptr;
  int focus_requests = 0;
  void SetWebContents(content::WebContents* c) { shown = c; }
  void RequestFocus() { ++focus_requests; }
};
}  // namespace views
static views::WebView* FindWebView(views::View*, content::WebContents*) { return nullptr; }
static ui::Layer* PageLayer(views::WebView*) { return nullptr; }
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
  std::optional<gfx::RectF> arc_from;
  bool arc_preview = false;
  void StartArc(const gfx::RectF& origin, gfx::ImageSkia preview) { arc_from = origin; arc_preview = !preview.isNull(); }
  void ReleaseLayers() { ++released; moves = false; g_log.push_back("release " + name); }
  void ClearCloseConfirmation() { ++confirmations_cleared; }
  void SetCanProcessEventsWithinSubtree(bool can) { takes_events = can; }
  views::WebView* web_view() { return &view; }
  bool can_animate_close() const { return moves; }
  bool BeginClose(uint64_t generation) { closing_for = generation; return close_starts; }
  void BeginOpen(const std::vector<ui::Layer*>&, bool, int, bool reduced) {
    if (reduced || lands_at_once) landed_cb();
  }
  void Settle() { ++settled; if (landed_cb) landed_cb(); }
  int width() const { return 1000; }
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

class ZanPeekWidget {
 public:
  struct Opening;
  struct Closing;
  enum class ClosingEnd { kHide, kTornDown, kOwnerGone };
  enum class CloseKind { kMoving, kAtOnce, kTornDown };
  void EndMotionsBeforeOpen(bool shown);
  void DidOpen(bool was_shown, std::optional<gfx::Point> anchor_in_screen);
  void StartOpeningArc(uint64_t generation);
  void BeginOpening(std::optional<gfx::Point> anchor_in_screen);
  void OnLandingDeadline(uint64_t generation);
  void OnLanded(uint64_t generation);
  void CancelOpening();
  std::unique_ptr<content::WebContents> TakeContents(bool detach_view = true, bool cancel_dialogs = true);
  bool Close();
  bool CloseInternal(CloseKind kind);
  void FinishClosing(uint64_t generation, ClosingEnd end = ClosingEnd::kHide);
  void OnWidgetDestroying(views::Widget* widget);
  bool IsOpen() const { return contents_ && widget_ && widget_->IsVisible(); }

  std::unique_ptr<views::Widget> widget_;
  std::unique_ptr<content::WebContents> contents_;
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
  base::OneShotTimer opening_deadline_;
  std::unique_ptr<int> afterglow_;
  uint64_t afterglow_generation_ = 0;
  base::OneShotTimer afterglow_deadline_;
  std::unique_ptr<Closing> closing_;
  uint64_t closing_generation_ = 0;
  base::OneShotTimer closing_deadline_;
  std::optional<uint64_t> closing_open_generation_;
  Observations widget_observations_;
  std::vector<std::unique_ptr<views::Widget>> pending_widgets_;
  std::vector<std::unique_ptr<content::WebContents>> pending_contents_;
  int notified = 0;
  int posted_deletes = 0;
  int shown_and_focused = 0;
  int dialog_cancels = 0;
  int collects = 0;
  std::function<void()> on_cancel_dialogs;
  std::function<void()> on_notify;
  std::function<void()> on_show;

  struct { int GetWeakPtr() { return 0; } } weak_factory_;
  views::Widget* GetBrowserWidget() const { return nullptr; }
  std::vector<content::WebContents*> GetVisiblePanes() const { return {}; }
  void CollectOrigin(uint64_t, std::optional<gfx::Point>, const std::vector<content::WebContents*>&) { ++collects; }
  void ShowAndFocus() {
    ++shown_and_focused;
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
};
"""

LIFE_MAIN = r"""
static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "PEEK_LIFECYCLE_FAIL: %s\n", what); std::exit(1); }
}

// What Open() and EnsureWidget() do around DidOpen().
static content::WebContents* Open(ZanPeekWidget& p, ZanPeekRootView& root, const char* name, bool moves = false) {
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
    root.name = name;
    root.moves = moves;
    root.lands_at_once = !moves;
    root.landed_cb = [&p] {
      if (p.opening_) p.OnLanded(p.opening_->generation);
    };
  }
  content::WebContents* page = p.contents_.get();
  p.web_view_->SetWebContents(page);
  p.DidOpen(shown, gfx::Point{10, 10});
  return page;
}

int main() {
  {  // 1. an opening: at once without motion; with motion, when it lands or by its deadline
    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A");
    Check(p.open_generation_ == 1 && p.landing_generation_ == 1 && !p.opening_ && page->ignoring() == 0 &&
          !p.landing_deadline_.started && page->focused && root.view.focus_requests == 1 && p.collects == 0,
          "landed at once, input and focus back, nothing collected");
    p.OnLanded(1);
    p.OnLanded(0);
    Check(page->ignoring() == 0 && root.view.focus_requests == 1, "a second or stale landing does nothing");
    Open(p, root, "A");
    Check(p.open_generation_ == 2 && p.landing_generation_ == 1, "an in-place open is a new open, not a new opening");

    ZanPeekWidget q; ZanPeekRootView r;
    content::WebContents* page_q = Open(q, r, "Q", /*moves=*/true);
    Check(q.opening_ && page_q->ignoring() == 1 && q.landing_deadline_.started && q.collects == 1 && !page_q->focused,
          "moving: the page locked till it lands, the clicked element collected");
    q.OnLandingDeadline(q.landing_generation_ - 1);
    Check(q.opening_ && r.settled == 0, "a stale deadline does nothing");
    q.OnLandingDeadline(q.landing_generation_);
    Check(!q.opening_ && r.settled == 1 && page_q->ignoring() == 0 && page_q->focused && !q.landing_deadline_.started,
          "the deadline: the card settles, the page unlocked and focused");
  }
  {  // 1b. closed while being shown (re-entrantly): no opening left behind
    ZanPeekWidget p; ZanPeekRootView root;
    p.on_show = [&] { p.Close(); };
    content::WebContents* page = Open(p, root, "A");
    Check(!p.widget_ && !p.opening_ && p.landing_generation_ == 0 && !p.landing_deadline_.started && page->ignoring() == 0,
          "nothing opening once closed in ShowAndFocus()");
  }
  {  // 2. a close that moves back, ended by its motion (its generation)
    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A", /*moves=*/true);
    p.OnLanded(p.landing_generation_);
    views::Widget* widget = p.widget_.get();
    Check(p.Close(), "closes");
    Check(!p.widget_ && !p.contents_ && !p.root_view_ && p.closing_ && root.closing_for == p.closing_generation_ &&
          p.closing_deadline_.started, "closed at once, its card moving back, its deadline set");
    Check(root.view.shown == page && page->muted && page->ignoring() == 1 && !root.takes_events &&
          root.confirmations_cleared == 1 && widget->IsVisible(), "the page shown, muted, locked; the root inert");
    p.FinishClosing(p.closing_generation_ - 1);
    Check(p.closing_ != nullptr, "a stale end does nothing");
    p.FinishClosing(p.closing_generation_);  // its motion ended (posted)
    Check(!p.closing_ && root.released == 1 && root.view.shown == nullptr && !widget->IsVisible() &&
          p.pending_widgets_.size() == 1 && p.pending_contents_.size() == 1 && page->ignoring() == 0 &&
          !p.closing_deadline_.started && p.posted_deletes == 1 && p.dialog_cancels == 1,
          "ended: layers back, widget hidden and queued, page queued unlocked");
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
    Check(g_log.size() == 3 && g_log[1] == "release A" && g_log[2] == "open B" && !p.closing_,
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
    std::unique_ptr<content::WebContents> adopted = p.TakeContents();  // Open as Tab / Split View
    Check(adopted->ignoring() == 0 && !p.opening_ && !p.landing_deadline_.started && !p.opening_deadline_.started,
          "its input back as it is handed over, before the tab shows");
    Check(p.Close(), "closes");
    Check(!p.closing_ && p.pending_widgets_.size() == 1 && !p.pending_widgets_[0]->IsVisible() &&
          p.pending_contents_.empty() && root.released == 1 && root.closing_for == 0 && !adopted->muted &&
          adopted->ignoring() == 0, "at once, no page held, nothing moved, the adopted page neither muted nor locked");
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
  {  // 12. where the card grows from: the element in its page only, else the point, else the middle
    auto list = [](std::vector<double> v) {
      base::Value l;
      l.kind = base::Value::kList;
      for (double d : v) { base::Value x; x.kind = base::Value::kDouble; x.d = d; l.list.push_back(x); }
      return l;
    };
    Check(RectFromScript(list({1, 2, 3, 4})).has_value(), "a rect");
    Check(!RectFromScript(list({NAN, 2, 3, 4})) && !RectFromScript(list({1, INFINITY, 3, 4})) &&
          !RectFromScript(list({1, 2, -INFINITY, 4})) && !RectFromScript(list({1, 2, 3, NAN})) &&
          !RectFromScript(list({1e9, 2, 3, 4})) && !RectFromScript(list({1, 2, 0, 4})) &&
          !RectFromScript(list({1, 2, 3})) && !RectFromScript(base::Value()),
          "nothing not finite, huge, empty or malformed");
    ZanPeekWidget p; ZanPeekRootView root;
    Open(p, root, "A", /*moves=*/true);
    const uint64_t gen = p.opening_->generation;
    p.opening_->anchor = gfx::Point{40, 50};
    p.opening_->pane = gfx::Rect(100, 100, 300, 200);
    p.opening_->element = gfx::RectF(380, 250, 100, 100);  // partly outside its page
    p.opening_->picture.pixels = true;
    p.opening_->picture_scale = 2;
    p.StartOpeningArc(gen);
    Check(root.arc_from && root.arc_from->x() == 380 && root.arc_from->w_ == 20 && root.arc_from->h_ == 50 &&
          g_subset.x() == 280 && g_subset.y() == 150 && g_subset.width() == 20 && g_subset.height() == 50 &&
          !p.opening_->picture.pixels, "clipped to its page, the picture's part copied, the whole page let go");
    ZanPeekWidget q; ZanPeekRootView r;
    Open(q, r, "B", /*moves=*/true);
    q.opening_->anchor = gfx::Point{40, 50};
    q.opening_->pane = gfx::Rect(100, 100, 300, 200);
    q.opening_->element = gfx::RectF(900, 900, 10, 10);  // outside its page
    const int subsets = g_subsets;
    q.StartOpeningArc(q.opening_->generation);
    Check(r.arc_from && r.arc_from->x() == 40 && r.arc_from->y_ == 50 && g_subsets == subsets && !r.arc_preview,
          "outside its page: from the point, no picture");
    q.StartOpeningArc(q.opening_->generation - 1);
  }
  {  // the mock's lock holds its page weakly
    auto page = std::make_unique<content::WebContents>();
    std::optional<content::WebContents::ScopedIgnoreInputEvents> lock;
    lock.emplace(page->IgnoreInputEvents(std::nullopt));
    page.reset();
    lock.reset();
  }
  std::printf("peek_lifecycle_test (life): PASS\n");
  return 0;
}
"""

MOTION = r"""
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"

template <class T> using raw_ptr = T*;
namespace pm = zan::peek_motion;
constexpr float kCardRadius = 10;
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
static std::unique_ptr<PeekMotion> Make(Run& run, std::vector<ui::Layer*> behind) {
  return std::make_unique<PeekMotion>(pm::Rect{0, 0, 1000, 700}, 800, 56, behind, true, run.callbacks());
}

int main() {
  {  // 11. layers put back exactly; never compounded; a layer gone first left alone
    ui::Layer page;
    page.o = 0.8f;
    page.radii = gfx::RoundedCornersF(3);
    {
      PeekLayerTouch a(&page);
      a.Set(0.97, 0.3, true);
      a.Set(0.97, 0.3, true);
      Check(std::abs(page.t.s - 0.97) < 1e-6 && std::abs(page.o - 0.24f) < 1e-6 && page.radii.r == kCardRadius,
            "set twice: once (0.97, of what it was found as), corners rounded");
      a.Set(1, 1, false);
      Check(page.radii.r == 3, "unrounded: its own corners");
    }
    Check(page.t.s == 1 && page.o == 0.8f && page.radii.r == 3, "A gone: the page as found");
    {
      PeekLayerTouch flat(&page);
      page.radii = gfx::RoundedCornersF(5);  // its own corners changed by others meanwhile
      flat.Set(0.9, 0.5, false);
      Check(page.radii.r == 5, "never rounded: its corners never written");
    }
    Check(page.radii.r == 5, "never rounded: its corners not put back either");
    page.radii = gfx::RoundedCornersF(3);
    {
      PeekLayerTouch b(&page);
      b.Set(0.97, 0.3, true);
      Check(std::abs(page.t.s - 0.97) < 1e-6, "B reads the page's own values (no 0.97 x 0.97)");
    }
    Check(page.t.s == 1 && page.o == 0.8f, "B gone: as found");
    auto gone = std::make_unique<ui::Layer>();
    auto orphan = std::make_unique<PeekLayerTouch>(gone.get());
    gone.reset();
    orphan->Set(0.5, 0.5, true);
    orphan.reset();  // nothing touched, nothing freed twice (ASan)
  }
  {  // 12a. no compositor: lands at once; reduced motion: lands at once without a frame loop
    ui::Layer page;
    Run run;
    auto m = Make(run, {&page});
    g_now = 1000;
    m->BeginOpen(nullptr, false);
    Check(run.landed == 1 && m->landed(), "no compositor: landed at once");
    Check(!m->BeginClose(nullptr), "no compositor: a close cannot move");
    ui::Compositor c;
    Run r2;
    auto m2 = Make(r2, {});
    m2->BeginOpen(&c, true);
    Check(r2.landed == 1 && c.obs.empty(), "reduced motion: landed at once, nothing stepping");
    m.reset();
    Check(page.t.s == 1 && page.o == 1, "dropped: the page behind put back");
  }
  {  // 12b. a full open and close on a compositor
    ui::Layer page;
    ui::Compositor c;
    Run run;
    auto m = Make(run, {&page});
    g_now = 0;
    m->BeginOpen(&c, false);
    Check(!m->BeginClose(&c), "before the arc: a close cannot move (nothing shown)");
    Check(c.obs.size() == 1 && run.landed == 0, "awaiting the arc, stepping");
    m->StartArc(&c, pm::Rect{100, 100, 0, 0}, false);
    for (double t = 0; t <= 2000; t += 16) c.Frame(t);
    Check(run.landed == 1 && c.obs.empty(), "landed once, settled, stepping no more");
    Check(std::abs(page.t.s - pm::kBackgroundScale) < 1e-6, "the page behind shrunk at rest");
    Check(m->BeginClose(&c), "a close moves back");
    for (double t = 2000; t <= 4000; t += 16) c.Frame(t);
    Check(run.finished == 1 && c.obs.empty() && run.last.finished, "finished once, stepping no more");
    Check(!m->BeginClose(&c), "a finished close does not start again");
    m.reset();
    Check(page.t.s == 1 && page.o == 1, "put back as it goes");
  }
  {  // 12c. the compositor going: an opening lands, a close ends; awaiting the arc: lands too
    for (int phase = 0; phase < 3; ++phase) {
      ui::Compositor c;
      Run run;
      auto m = Make(run, {});
      g_now = 0;
      m->BeginOpen(&c, false);
      if (phase >= 1) m->StartArc(&c, pm::Rect{100, 100, 10, 10}, false);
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
    auto m = Make(run, {});
    g_now = 0;
    m->BeginOpen(&c, false);
    m->StartArc(&c, pm::Rect{100, 100, 10, 10}, false);
    for (double t = 0; t <= 2000; t += 16) c.Frame(t);
    m->BeginClose(&c);
    m->Resize(&c, pm::Rect{0, 0, 800, 600}, 700);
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
      m = std::make_unique<PeekMotion>(pm::Rect{0, 0, 1000, 700}, 800, 56, std::vector<ui::Layer*>{&page}, true, cb);
      g_now = 0;
      m->BeginOpen(&c, reduced);
      if (m) {
        m->StartArc(&c, pm::Rect{100, 100, 10, 10}, false);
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
    m = std::make_unique<PeekMotion>(pm::Rect{0, 0, 1000, 700}, 800, 56, std::vector<ui::Layer*>{}, true, cb);
    g_now = 0;
    m->BeginOpen(&c, false);
    m->StartArc(&c, pm::Rect{100, 100, 10, 10}, false);
    for (double t = 0; t <= 2000; t += 16) c.Frame(t);
    m->BeginClose(&c);
    for (double t = 2000; t <= 4000 && m; t += 16) c.Frame(t);
    Check(!m && c.obs.empty(), "destroyed by its finish: unobserved, no use after");
  }
  {  // 13. a pulse: its end, the compositor, the layer, the page going or hidden
    auto glow = [](content::WebContents* page, ui::Layer* layer, ui::Compositor* c, bool split, int* done) {
      base::OnceClosure d;
      d.f = [done] { ++*done; };
      return std::make_unique<ZanPeekWidget::Afterglow>(page, layer, c, split, std::move(d));
    };
    for (int split = 0; split < 2; ++split) {
      content::WebContents page; ui::Layer layer; ui::Compositor c; int done = 0;
      g_now = 0;
      auto a = glow(&page, &layer, &c, split, &done);
      for (double t = 0; t <= 2000; t += 16) c.Frame(t);
      RunPosted();
      Check(done == 1 && c.obs.empty(), "it ends by itself, told once, posted");
      a.reset();
      Check(layer.t.s == 1 && layer.o == 1, "the layer put back as it goes");
    }
    {
      content::WebContents page; ui::Layer layer; ui::Compositor c; int done = 0;
      auto a = glow(&page, &layer, &c, true, &done);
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
      auto a = glow(&page, layer.get(), &c, false, &done);
      layer.reset();
      for (double t = 0; t <= 2000; t += 16) c.Frame(t);
      RunPosted();
      a.reset();
      Check(done == 1, "its layer gone first: nothing touched (ASan), it still ends");
    }
    {
      auto page = std::make_unique<content::WebContents>();
      ui::Layer layer; ui::Compositor c; int done = 0;
      auto a = glow(page.get(), &layer, &c, true, &done);
      page.reset();
      Check(c.obs.empty(), "its page destroyed: stepping no more");
      RunPosted();
      Check(done == 1, "told once");
      a.reset();
      Check(layer.o == 1 && layer.t.s == 1, "the layer put back");
    }
    {
      content::WebContents page; ui::Layer layer; ui::Compositor c; int done = 0;
      auto a = glow(&page, &layer, &c, false, &done);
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


def build_and_run(code: str, name: str, extra: tuple = ()) -> None:
    cxx = os.environ.get("CXX", "clang++")
    flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
             f"-I{ROOT / 'engine/overlay'}"]
    if sys.platform in ("darwin", "linux"):
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / f"{name}.cc"
        src.write_text(code, encoding="utf-8")
        out = Path(tmp) / name
        subprocess.run([cxx, *flags, str(src), *map(str, extra), "-o", str(out)], check=True)
        subprocess.run([str(out)], check=True)


def main() -> int:
    life = (
        LIFE
        + take("struct ZanPeekWidget::Opening {", "\n};\n")
        + take("struct ZanPeekWidget::Closing {", "\n};\n")
        + take("std::optional<gfx::RectF> RectFromScript(const base::Value& value) {")
        + take("void ZanPeekWidget::EndMotionsBeforeOpen(bool shown) {")
        + take("void ZanPeekWidget::DidOpen(bool was_shown,")
        + take("void ZanPeekWidget::StartOpeningArc(uint64_t generation) {")
        + take("void ZanPeekWidget::BeginOpening(")
        + take("void ZanPeekWidget::OnLandingDeadline(uint64_t generation) {")
        + take("void ZanPeekWidget::OnLanded(uint64_t generation) {")
        + take("void ZanPeekWidget::CancelOpening() {")
        + take("std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(")
        + take("bool ZanPeekWidget::Close() {")
        + take("bool ZanPeekWidget::CloseInternal(CloseKind kind) {")
        + take("void ZanPeekWidget::FinishClosing(uint64_t generation, ClosingEnd end) {")
        + take("void ZanPeekWidget::OnWidgetDestroying(views::Widget* widget) {")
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
    build_and_run(motion, "peek_motion",
                  (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_peek_motion_policy.cc",))
    print("peek_lifecycle_test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
