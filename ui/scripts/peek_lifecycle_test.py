#!/usr/bin/env python3
"""Peek's life, opening to closed (Mock host): the production
`ZanPeekWidget::Opening` / `Closing`, `DidOpen()`, `BeginOpening()`,
`OnLanded()`, `CancelOpening()`, `TakeContents()`, `Close()` /
`CloseInternal()`, `FinishClosing()` and `OnWidgetDestroying()` taken from
zan_peek_widget.cc as they are and run against a mock host (-Wall -Wextra
-Werror, ASan/UBSan on macOS and Linux; the mock's input lock holds its page
weakly, as M160's does):
  1. An open goes through opening to landed at once, input given back once; a
     second or stale landing does nothing; an in-place open is not a new one.
  2. A close: Peek closed at once, its page held muted and taking no input,
     its root no longer taking events nor confirming, only till the close
     ends (here at once); then queued, input back, layers back synchronously.
  3. Close() again from a dialog callback: closed once, dialogs cancelled once.
  4. An in-place Open from a dialog callback: that close stops (returning
     whether Peek is closed), the Peek untouched; a later Close() closes it.
  5. Another Peek by the time the dialogs are cancelled, or its widget
     replaced with no open: left alone; a later Close() of the new one works.
  6. A Peek opened again in NotifyStateChanged() after a close closes later.
  7. Closing A then opening B: A's layers are back before B opens; A's late
     close or landing ends do nothing to B.
  8. A page handed to the tab strip mid-opening: its input given back as
     TakeContents() returns it (before the tab shows); the close then holds no
     page and mutes nothing. Every close here ends at once.
  9. Torn down natively: the open Peek's widget, or a closing one's, is never
     Hide()-n while being destroyed; the close ends at once. A stale deadline,
     and the owner going (nothing posted), do nothing more.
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


HARNESS = r"""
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
template <class T> using raw_ptr = T*;
static std::vector<std::string> g_log;
static bool g_destroying = false;  // inside a widget's native destruction
static int g_hidden_while_destroying = 0;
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
namespace content {
struct WebContents {
  std::string name;
  bool muted = false;
  void* delegate = nullptr;
  std::shared_ptr<int> locks = std::make_shared<int>(0);
  int ignoring() const { return *locks; }
  // Holds its page weakly (M160 binds its destruction callback to a WeakPtr).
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
  [[nodiscard]] ScopedIgnoreInputEvents IgnoreInputEvents(std::optional<int>) { return ScopedIgnoreInputEvents(this); }
};
}  // namespace content
static void InvalidatePeekLinkArming(content::WebContents*) {}
namespace views {
struct Widget {
  std::string name;
  bool visible = true;
  bool IsVisible() const { return visible; }
  void Hide() {
    if (g_destroying) ++g_hidden_while_destroying;
    visible = false;
  }
};
struct WebView {
  content::WebContents* shown = nullptr;
  void SetWebContents(content::WebContents* c) { shown = c; }
};
}  // namespace views
struct ZanPeekRootView {
  std::string name;
  int released = 0;
  bool takes_events = true;
  int confirmations_cleared = 0;
  views::WebView view;
  void ReleaseLayers() { ++released; g_log.push_back("release " + name); }
  void ClearCloseConfirmation() { ++confirmations_cleared; }
  void SetCanProcessEventsWithinSubtree(bool can) { takes_events = can; }
  views::WebView* web_view() { return &view; }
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
  void DidOpen(bool was_shown);
  void BeginOpening();
  void OnLanded(uint64_t generation);
  void CancelOpening();
  std::unique_ptr<content::WebContents> TakeContents(bool detach_view = true, bool cancel_dialogs = true);
  bool Close();
  bool CloseInternal(bool torn_down);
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
  std::function<void()> on_cancel_dialogs;
  std::function<void()> on_notify;

  struct { int GetWeakPtr() { return 0; } } weak_factory_;
  std::function<void()> on_show;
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

MAIN = r"""
static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "PEEK_LIFECYCLE_FAIL: %s\n", what); std::exit(1); }
}

// What Open() does around DidOpen(): a close still under way ended, the page made and its widget shown.
static content::WebContents* Open(ZanPeekWidget& p, ZanPeekRootView& root, const char* name) {
  p.FinishClosing(p.closing_generation_);
  g_log.push_back(std::string("open ") + name);
  const bool shown = p.widget_ != nullptr;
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
  }
  content::WebContents* page = p.contents_.get();
  p.web_view_->SetWebContents(page);
  p.DidOpen(shown);
  return page;
}

// An opening still under way (as when its motion runs).
static void HoldOpening(ZanPeekWidget& p) {
  p.opening_ = std::make_unique<ZanPeekWidget::Opening>();
  p.opening_->generation = ++p.landing_generation_;
  p.opening_->no_input.emplace(p.contents_->IgnoreInputEvents(std::nullopt));
  p.landing_deadline_.started = true;
}

int main() {
  {  // 1. opening lands at once, once
    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A");
    Check(p.open_generation_ == 1 && p.landing_generation_ == 1 && !p.opening_ && page->ignoring() == 0 &&
          !p.landing_deadline_.started, "landed at once, input back");
    p.OnLanded(1);
    p.OnLanded(0);
    Check(page->ignoring() == 0 && !p.opening_, "a second or stale landing does nothing");
    Open(p, root, "A");
    Check(p.open_generation_ == 2 && p.landing_generation_ == 1, "an in-place open is a new open, not a new opening");
  }
  {  // 1b. closed while being shown (re-entrantly): no opening left behind
    ZanPeekWidget p; ZanPeekRootView root;
    p.on_show = [&] { p.Close(); };
    content::WebContents* page = Open(p, root, "A");
    Check(!p.widget_ && !p.opening_ && p.landing_generation_ == 0 && !p.landing_deadline_.started && page->ignoring() == 0,
          "nothing opening once closed in ShowAndFocus()");
  }
  {  // 2. a close
    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A");
    views::Widget* widget = p.widget_.get();
    Check(p.Close(), "closes");
    Check(!p.widget_ && !p.contents_ && !p.root_view_ && !p.web_view_ && !p.closing_, "closed and ended at once");
    Check(root.released == 1 && root.view.shown == nullptr && !root.takes_events && root.confirmations_cleared == 1,
          "layers back, page detached, root taking no events, no confirmation left");
    Check(p.pending_widgets_.size() == 1 && p.pending_widgets_[0].get() == widget && !widget->IsVisible() &&
          !p.widget_observations_.IsObservingSource(widget), "widget hidden, unobserved, queued");
    Check(p.pending_contents_.size() == 1 && page->muted && page->ignoring() == 0 && page->delegate == nullptr,
          "the discarded page queued muted, its input lock let go");
    Check(!p.closing_deadline_.started && p.posted_deletes == 1 && p.dialog_cancels == 1, "one deletion, dialogs once");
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
      inner = p.Close();  // refused: that Peek's close is under way
      p.pending_widgets_.push_back(std::move(p.widget_));  // A torn down by another path
      p.pending_contents_.push_back(std::move(p.contents_));
      p.root_view_ = nullptr;
      p.web_view_ = nullptr;
      page_b = Open(p, b, "B");
    };
    Check(!p.Close() && !inner, "that close stops (Peek open: B)");
    Check(p.widget_ && p.widget_->name == "B" && p.widget_->IsVisible() && p.contents_.get() == page_b &&
          p.root_view_ == &b && b.released == 0 && !page_b->muted && page_b->ignoring() == 0 && !p.closing_,
          "the new Peek left alone");
    Check(!page_a->muted && p.closing_generation_ == 0, "nothing of A's close went on");
    Check(p.Close() && b.released == 1, "B closes later as any");
  }
  {  // 5c. a dialog callback opening the Peek on another page and closing that: not swallowed
    ZanPeekWidget p; ZanPeekRootView root;
    Open(p, root, "A");
    bool closed_new = false;
    p.on_cancel_dialogs = [&] {
      Open(p, root, "A2");  // a new open generation
      closed_new = p.Close();
    };
    Check(p.Close() && closed_new && !p.widget_ && root.released == 1 && p.closing_generation_ == 1,
          "the newer open's close goes through; the first stops; closed once");
  }
  {  // 5b. its widget replaced (torn down natively and made again) with no open in between
    ZanPeekWidget p; ZanPeekRootView a;
    Open(p, a, "A");
    views::Widget* fresh = nullptr;
    p.on_cancel_dialogs = [&] {
      p.pending_widgets_.push_back(std::move(p.widget_));
      p.widget_ = std::make_unique<views::Widget>();
      fresh = p.widget_.get();
    };
    Check(!p.Close(), "that close stops");
    Check(p.widget_.get() == fresh && fresh->IsVisible() && p.contents_ && !p.closing_ && a.released == 0,
          "a widget it did not begin with is left alone");
  }
  {  // 6. opened again from NotifyStateChanged() after a close, then closed
    ZanPeekWidget p; ZanPeekRootView a, b;
    Open(p, a, "A");
    p.on_notify = [&] { Open(p, b, "B"); };
    Check(p.Close() && p.widget_ && p.widget_->name == "B", "A closed, B open");
    Check(p.Close() && !p.widget_ && b.released == 1, "B's close not taken for A's");
  }
  {  // 6b. ... and closed again within that same NotifyStateChanged()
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
  {  // 7. close A then open B; late ends of A's
    g_log.clear();
    ZanPeekWidget p; ZanPeekRootView a, b;
    Open(p, a, "A");
    p.Close();
    const uint64_t a_close = p.closing_generation_;
    content::WebContents* page_b = Open(p, b, "B");
    Check(g_log.size() == 3 && g_log[1] == "release A" && g_log[2] == "open B", "A's layers back before B opens");
    p.FinishClosing(a_close);
    p.OnLanded(1);
    Check(p.widget_ && p.widget_->IsVisible() && p.contents_.get() == page_b && b.released == 0 &&
          !page_b->muted && page_b->ignoring() == 0, "B untouched by A's late ends");
  }
  {  // 8. a page handed to the tab strip mid-opening
    ZanPeekWidget p; ZanPeekRootView root;
    Open(p, root, "A");
    HoldOpening(p);
    p.OnLanded(p.landing_generation_ - 1);
    Check(p.opening_ && p.contents_->ignoring() == 1, "a stale landing leaves the opening under way");
    std::unique_ptr<content::WebContents> adopted = p.TakeContents();  // Open as Tab / Split View
    Check(adopted->ignoring() == 0 && !p.opening_ && !p.landing_deadline_.started,
          "its input back as it is handed over, before the tab shows");
    Check(p.Close(), "closes");
    Check(!p.closing_ && p.pending_widgets_.size() == 1 && !p.pending_widgets_[0]->IsVisible() &&
          p.pending_contents_.empty() && root.released == 1 && !adopted->muted && adopted->ignoring() == 0,
          "hidden at once, no page held, the adopted page neither muted nor locked");
  }
  {  // 9. torn down natively
    ZanPeekWidget p; ZanPeekRootView root;
    content::WebContents* page = Open(p, root, "A");
    HoldOpening(p);
    g_destroying = true;
    p.OnWidgetDestroying(p.widget_.get());  // the open Peek's widget
    g_destroying = false;
    Check(g_hidden_while_destroying == 0 && !p.widget_ && !p.closing_ && root.released == 1 &&
          p.pending_widgets_.size() == 1 && page->ignoring() == 0 && !p.opening_,
          "the open Peek ends at once, its widget never hidden while destroyed");

    ZanPeekWidget q; ZanPeekRootView r;
    content::WebContents* page_q = Open(q, r, "Q");
    q.closing_ = std::make_unique<ZanPeekWidget::Closing>();  // a close still under way
    q.closing_->contents = std::move(q.contents_);
    q.closing_->no_input.emplace(page_q->IgnoreInputEvents(std::nullopt));
    q.closing_->widget = std::move(q.widget_);
    q.closing_->root = &r;
    q.closing_generation_ = 7;
    q.FinishClosing(6);
    Check(q.closing_ && r.released == 0 && page_q->ignoring() == 1, "a stale end leaves the close under way");
    g_destroying = true;
    q.OnWidgetDestroying(q.closing_->widget.get());
    g_destroying = false;
    Check(g_hidden_while_destroying == 0 && !q.closing_ && r.released == 1 && page_q->ignoring() == 0 &&
          q.pending_contents_.size() == 1 && q.pending_widgets_[0]->IsVisible(),
          "a closing widget destroyed natively: the close ends, never hidden");
    q.FinishClosing(7);
    Check(r.released == 1 && q.pending_widgets_.size() == 1, "its deadline after: nothing");

    ZanPeekWidget o; ZanPeekRootView ro;
    Open(o, ro, "O");
    o.closing_ = std::make_unique<ZanPeekWidget::Closing>();
    o.closing_->widget = std::move(o.widget_);
    o.closing_->root = &ro;
    o.closing_generation_ = 3;
    const int posted = o.posted_deletes;
    o.FinishClosing(3, ZanPeekWidget::ClosingEnd::kOwnerGone);
    Check(!o.closing_ && o.posted_deletes == posted && o.pending_widgets_[0]->IsVisible(),
          "the owner going: nothing posted, nothing hidden");
  }
  {  // the mock's lock holds its page weakly: a page gone first leaves nothing to undo
    auto page = std::make_unique<content::WebContents>();
    std::optional<content::WebContents::ScopedIgnoreInputEvents> lock;
    lock.emplace(page->IgnoreInputEvents(std::nullopt));
    page.reset();
    lock.reset();
  }
  std::printf("peek_lifecycle_test: PASS\n");
  return 0;
}
"""


def main() -> int:
    code = (
        HARNESS
        + take("struct ZanPeekWidget::Opening {", "\n};\n")
        + take("struct ZanPeekWidget::Closing {", "\n};\n")
        + take("void ZanPeekWidget::DidOpen(bool was_shown) {")
        + take("void ZanPeekWidget::BeginOpening() {")
        + take("void ZanPeekWidget::OnLanded(uint64_t generation) {")
        + take("void ZanPeekWidget::CancelOpening() {")
        + take("std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents(")
        + take("bool ZanPeekWidget::Close() {")
        + take("bool ZanPeekWidget::CloseInternal(bool torn_down) {")
        + take("void ZanPeekWidget::FinishClosing(uint64_t generation, ClosingEnd end) {")
        + take("void ZanPeekWidget::OnWidgetDestroying(views::Widget* widget) {")
        + MAIN
    )
    cxx = os.environ.get("CXX", "clang++")
    flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter"]
    if sys.platform in ("darwin", "linux"):
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "peek_lifecycle.cc"
        src.write_text(code, encoding="utf-8")
        out = Path(tmp) / "peek_lifecycle"
        subprocess.run([cxx, *flags, str(src), "-o", str(out)], check=True)
        subprocess.run([str(out)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
