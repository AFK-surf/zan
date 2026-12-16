#!/usr/bin/env python3
"""ZanPeekRailButton and PeekRailHost, taken from zan_peek_widget.cc as they
are, over a mock views::LabelButton that calls them in M160's order
(ButtonController: a press's state change before NotifyClick, Space clicking
on release and Enter on press, a key's auto-repeat, views' own synthesized
click, View::HandleAccessibleAction's press and release), with ASan/UBSan
(Mock host): a press acts once, only on what showed all along."""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice

SRC = (ZAN_DIR / "zan_peek_widget.cc").read_text(encoding="utf-8")


def take(start: str, end: str = "\n}\n") -> str:
    return extract_slice(SRC, start, end, include_end=True)


PRELUDE = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/memory/weak_ptr.h"
#include "chrome/browser/ui/zan/zan_peek_rail_policy.h"

#define METADATA_HEADER(a, b)
using SkColor = uint32_t;
constexpr SkColor SK_ColorWHITE = 0xFFFFFFFF;
constexpr SkColor SkColorSetA(SkColor c, unsigned a) { return (c & 0xFFFFFF) | (a << 24); }
template <class T> struct raw_ref {
  T* p;
  raw_ref(T& t) : p(&t) {}
  T& operator*() const { return *p; }
  T* operator->() const { return p; }
};
namespace ax::mojom { enum class Action { kDoDefault, kFocus }; }
namespace ui {
enum class EventType { kMousePressed, kMouseReleased, kKeyPressed, kGestureTapDown, kGestureTap,
                       kGestureTapCancel, kGestureEnd };
constexpr int EF_NONE = 0, EF_IS_SYNTHESIZED = 1 << 0, EF_IS_REPEAT = 1 << 1;
enum KeyboardCode { VKEY_SPACE = 32, VKEY_RETURN = 13, VKEY_A = 65 };
struct KeyEvent;
struct Event {
  EventType t;
  int f = EF_NONE;
  explicit Event(EventType type, int flags = EF_NONE) : t(type), f(flags) {}
  virtual ~Event() = default;
  EventType type() const { return t; }
  int flags() const { return f; }
  bool IsKeyEvent() const { return t == EventType::kKeyPressed; }
  bool IsGestureEvent() const { return t >= EventType::kGestureTapDown; }
  const KeyEvent* AsKeyEvent() const;
};
struct KeyEvent : Event {
  KeyboardCode code;
  bool released = false;
  KeyEvent(EventType type, KeyboardCode c, int flags) : Event(type, flags), code(c) {}
  KeyboardCode key_code() const { return code; }
  bool is_repeat() const { return f & EF_IS_REPEAT; }
};
inline const KeyEvent* Event::AsKeyEvent() const { return static_cast<const KeyEvent*>(this); }
struct MouseEvent : Event { using Event::Event; };
struct GestureEvent : Event { using Event::Event; };
struct AXActionData { ax::mojom::Action action; };
struct ImageModel { static ImageModel FromVectorIcon(...) { return {}; } };
}  // namespace ui
namespace gfx {
struct VectorIcon {};
struct Size { int w = 34, h = 34; bool IsEmpty() const { return w <= 0 || h <= 0; } };
struct Insets { explicit Insets(int) {} };
enum HorizontalAlignment { ALIGN_LEFT };
enum ElideBehavior { NO_ELIDE };
struct Font { enum FontStyle { NORMAL }; enum class Weight { MEDIUM }; };
struct FontList {
  int GetFontSize() const { return 13; }
  FontList Derive(int, int, Font::Weight) const { return {}; }
};
}  // namespace gfx
namespace views {
struct InkDropHost {
  enum class InkDropMode { OFF, ON, ON_NO_GESTURE_HANDLER };
  InkDropMode mode = InkDropMode::ON;
  void SetMode(InkDropMode m) { mode = m; }
};
struct InkDrop {
  static InkDropHost* Get(class View* v);
};
struct Background {};
struct Border { bool has_rim = false; };
inline std::unique_ptr<Border> CreateEmptyBorder(gfx::Insets) { return std::make_unique<Border>(Border{false}); }
inline std::unique_ptr<Border> CreateRoundedRectBorder(int, float, SkColor) { return std::make_unique<Border>(Border{true}); }
inline std::unique_ptr<Border> CreatePaddedBorder(std::unique_ptr<Border> b, gfx::Insets) { return b; }
inline std::unique_ptr<Background> CreateRoundedRectBackground(SkColor, float) { return std::make_unique<Background>(); }
struct Label {
  void SetFontList(const gfx::FontList&) {}
  void SetElideBehavior(gfx::ElideBehavior) {}
  void SetAutoColorReadabilityEnabled(bool) {}
};
struct ViewAccessibility { void SetName(std::u16string) {} };
class View {
 public:
  virtual ~View() = default;
  View* parent() const { return parent_; }
  bool GetCanProcessEventsWithinSubtree() const { return takes_events_; }
  bool GetVisible() const { return visible_; }
  bool IsDrawn() const { return visible_ && (!parent_ || parent_->visible_); }
  bool GetEnabled() const { return enabled_; }
  bool GetEnabledInViewsSubtree() const { return enabled_ && (!parent_ || parent_->enabled_); }
  gfx::Size size() const { return size_; }
  bool HasFocus() const { return focused_; }
  ViewAccessibility& GetViewAccessibility() { return ax_; }
  virtual bool HandleAccessibleAction(const ui::AXActionData&) {
    // View's: a press and a release made of it (views' own, at its center).
    ++g_view_presses;
    return true;
  }
  View* parent_ = nullptr;
  bool takes_events_ = true, visible_ = true, enabled_ = true, focused_ = false;
  gfx::Size size_;
  ViewAccessibility ax_;
  InkDropHost ink_drop_;
  static inline int g_view_presses = 0;
};
inline InkDropHost* InkDrop::Get(View* v) { return v ? &v->ink_drop_ : nullptr; }
class LabelButton : public View {
 public:
  using PressedCallback = std::function<void()>;
  enum ButtonState { STATE_NORMAL, STATE_HOVERED, STATE_PRESSED, STATE_DISABLED };
  enum class KeyClickAction { kNone, kOnKeyPress, kOnKeyRelease };
  explicit LabelButton(PressedCallback cb) : cb_(std::move(cb)) {}
  ButtonState GetState() const { return state_; }
  void SetState(ButtonState s) {
    const ButtonState old = state_;
    state_ = s;
    if (old != s) StateChanged(old);
  }
  virtual void StateChanged(ButtonState) {}
  virtual void OnFocus() { focused_ = true; }
  virtual void OnBlur() { focused_ = false; }
  virtual bool OnMousePressed(const ui::MouseEvent&) { SetState(STATE_PRESSED); return true; }
  virtual void OnMouseCaptureLost() { SetState(STATE_NORMAL); }
  virtual void OnGestureEvent(ui::GestureEvent* e) {
    if (e->type() == ui::EventType::kGestureTap) { SetState(STATE_NORMAL); NotifyClick(*e); }
  }
  KeyClickAction GetKeyClickActionForEvent(const ui::KeyEvent& e) {
    return e.key_code() == ui::VKEY_SPACE ? KeyClickAction::kOnKeyRelease
         : e.key_code() == ui::VKEY_RETURN ? KeyClickAction::kOnKeyPress : KeyClickAction::kNone;
  }
  virtual bool OnKeyPressed(const ui::KeyEvent& e) {
    switch (GetKeyClickActionForEvent(e)) {
      case KeyClickAction::kOnKeyRelease:
        if (!e.is_repeat()) SetState(STATE_PRESSED);
        return true;
      case KeyClickAction::kOnKeyPress:
        SetState(STATE_NORMAL);
        NotifyClick(e);
        return true;
      case KeyClickAction::kNone:
        return false;
    }
    return false;
  }
  bool OnKeyReleased(const ui::KeyEvent& e) {
    if (state_ != STATE_PRESSED || GetKeyClickActionForEvent(e) != KeyClickAction::kOnKeyRelease) return false;
    SetState(STATE_NORMAL);
    NotifyClick(e);
    return true;
  }
  void OnMouseReleased(bool inside) {
    if (inside && state_ == STATE_PRESSED) { SetState(STATE_HOVERED); NotifyClick(ui::MouseEvent(ui::EventType::kMouseReleased)); }
    else { SetState(STATE_NORMAL); OnClickCanceled(ui::MouseEvent(ui::EventType::kMouseReleased)); }
  }
  // ButtonController::NotifyClick(): views' own click, a synthesized Space.
  void ControllerNotifyClick() {
    NotifyClick(ui::KeyEvent(ui::EventType::kKeyPressed, ui::VKEY_SPACE, ui::EF_IS_SYNTHESIZED));
  }
  virtual void OnClickCanceled(const ui::Event&) {}
  virtual void VisibilityChanged(View*, bool) {}
  virtual void OnEnabledChanged() {}
  virtual void NotifyClick(const ui::Event&) { if (cb_) cb_(); }
  void SetVisible(bool v) { if (v != visible_) { visible_ = v; VisibilityChanged(this, v); } }
  void SetEnabled(bool e) { if (e != enabled_) { enabled_ = e; OnEnabledChanged(); } }
  void SetName(std::u16string_view) {}
  void SetBorder(std::unique_ptr<Border> b) { border_ = std::move(b); }
  void SetHorizontalAlignment(gfx::HorizontalAlignment) {}
  Label* label() { return &label_; }
  void SetTooltipText(std::u16string) {}
  void SetImageModel(ButtonState, ui::ImageModel) {}
  void SetBackground(std::unique_ptr<Background>) {}
  void SetText(std::u16string_view) {}
  void SetEnabledTextColors(SkColor) {}
  void SetImageLabelSpacing(int) {}
  void SetInstallFocusRingOnFocus(bool) {}
  PressedCallback cb_;
  ButtonState state_ = STATE_NORMAL;
  Label label_;
  std::unique_ptr<Border> border_;
};
inline void InstallPillHighlightPathGenerator(View*) {}
}  // namespace views
namespace zan {
namespace pm {
constexpr int kRailButtonSize = 34, kRailIconSize = 16;
}
'''

MAIN = r'''
// The root, as far as its buttons see it.
struct Root : views::View, PeekRailHost {
  PeekRailMode mode;
  bool drawing = false;
  int syncs = 0;
  const PeekRailMode& RailMode() const override { return mode; }
  bool RailDrawing() const override { return drawing; }
  void RailChanged() override { ++syncs; mode.Sync(drawing); }
};

static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "PEEK_RAIL_BUTTON_FAIL: %s\n", what); std::exit(1); }
}

struct Rig {
  Root root;
  int acted = 0;
  gfx::VectorIcon icon;
  std::unique_ptr<ZanPeekRailButton> b;
  explicit Rig(bool invar) {
    b = std::make_unique<ZanPeekRailButton>([this] { ++acted; }, icon, u"Close", root.GetRailWeakPtr());
    b->parent_ = &root;
    if (invar) {
      root.mode.OnAttached();
      root.drawing = true;
      root.mode.OnDrawn();
      root.mode.Sync(true);
    }
  }
  void Click() { b->OnMousePressed(ui::MouseEvent(ui::EventType::kMousePressed)); b->OnMouseReleased(true); }
  void Key(ui::KeyboardCode k, int flags = ui::EF_NONE) { b->OnKeyPressed(ui::KeyEvent(ui::EventType::kKeyPressed, k, flags)); }
  void KeyUp(ui::KeyboardCode k) { b->OnKeyReleased(ui::KeyEvent(ui::EventType::kKeyPressed, k, ui::EF_NONE)); }
  void Tap() {
    ui::GestureEvent down(ui::EventType::kGestureTapDown), tap(ui::EventType::kGestureTap), end(ui::EventType::kGestureEnd);
    b->OnGestureEvent(&down); b->OnGestureEvent(&tap); b->OnGestureEvent(&end);
  }
};

int main() {
  {  // stock, and Invar's while it draws: one act per click, tap or key
    for (int invar = 0; invar < 2; ++invar) {
      Rig r(invar);
      r.Click();
      r.Tap();
      r.Key(ui::VKEY_RETURN);
      r.Key(ui::VKEY_SPACE);
      r.KeyUp(ui::VKEY_SPACE);
      Check(r.acted == 4 && r.root.syncs > 0, "each acts once, the rail synced as it goes");
    }
  }
  {  // Invar's surface lost between the press and the release: that press does nothing; the next (stock) acts
    Rig r(true);
    r.b->OnMousePressed(ui::MouseEvent(ui::EventType::kMousePressed));
    r.root.drawing = false;
    r.b->OnMouseReleased(true);
    Check(r.acted == 0 && !r.root.mode.transparent(), "nothing acted on what no longer showed; stock now");
    r.Click();
    Check(r.acted == 1, "the stock button's next press acts");
  }
  {  // a key's auto-repeat: eaten, one act per press; Space held through views' own synthesized click
    Rig r(false);
    r.Key(ui::VKEY_RETURN);
    r.Key(ui::VKEY_RETURN, ui::EF_IS_REPEAT);
    r.Key(ui::VKEY_RETURN, ui::EF_IS_REPEAT);
    Check(r.acted == 1, "Enter held: once");
    r.Key(ui::VKEY_SPACE);
    r.b->ControllerNotifyClick();
    Check(r.acted == 1, "a synthesized click is no gesture");
    r.KeyUp(ui::VKEY_SPACE);
    Check(r.acted == 2, "the real Space, still armed, acts on its release");
    r.b->ControllerNotifyClick();
    Check(r.acted == 2, "nothing armed: nothing");
  }
  {  // what cancels a press: hidden, disabled, blurred, capture lost, Peek hidden (its look counted anew)
    Rig r(false);
    r.b->OnMousePressed(ui::MouseEvent(ui::EventType::kMousePressed));
    r.b->SetVisible(false);
    r.b->SetVisible(true);
    r.b->OnMouseReleased(true);
    Check(r.acted == 0, "hidden mid-press");
    r.Key(ui::VKEY_SPACE);
    r.b->OnBlur();
    r.b->state_ = views::LabelButton::STATE_PRESSED;
    r.KeyUp(ui::VKEY_SPACE);
    Check(r.acted == 0, "blurred mid-press");
    r.b->OnMousePressed(ui::MouseEvent(ui::EventType::kMousePressed));
    r.root.mode.Reset();
    r.b->OnMouseReleased(true);
    Check(r.acted == 0, "Peek hidden and shown again mid-press");
    r.b->OnMousePressed(ui::MouseEvent(ui::EventType::kMousePressed));
    r.b->CancelGesture();  // a new page
    r.b->OnMouseReleased(true);
    Check(r.acted == 0, "a new page mid-press");
    r.Click();
    Check(r.acted == 1, "a whole press after: acts");
  }
  {  // a screen reader's default action: once, never views' press, only on the Peek shown now
    Rig r(true);
    const int presses = views::View::g_view_presses;
    Check(r.b->HandleAccessibleAction({ax::mojom::Action::kDoDefault}) && r.acted == 1 &&
          views::View::g_view_presses == presses, "acts once by itself");
    r.root.drawing = false;  // Invar lost: it names the button, not a place
    r.b->HandleAccessibleAction({ax::mojom::Action::kDoDefault});
    Check(r.acted == 2, "acts whether Invar draws it or not");
    r.root.takes_events_ = false;  // the Peek closing
    r.b->HandleAccessibleAction({ax::mojom::Action::kDoDefault});
    r.root.takes_events_ = true;
    r.root.enabled_ = false;
    r.b->HandleAccessibleAction({ax::mojom::Action::kDoDefault});
    r.root.enabled_ = true;
    r.b->size_ = {0, 0};
    r.b->HandleAccessibleAction({ax::mojom::Action::kDoDefault});
    Check(r.acted == 2, "not on a closing Peek, a disabled one, nor an empty button");
    r.b->HandleAccessibleAction({ax::mojom::Action::kFocus});
    Check(views::View::g_view_presses == presses + 1, "other actions: views' as before");
  }
  {  // its root gone first (as views goes): the button calls nothing of it (ASan)
    auto root = std::make_unique<Root>();
    gfx::VectorIcon icon;
    int acted = 0;
    ZanPeekRailButton b([&] { ++acted; }, icon, u"Close", root->GetRailWeakPtr());
    root.reset();
    b.OnBlur();
    b.OnMousePressed(ui::MouseEvent(ui::EventType::kMousePressed));
    b.OnMouseReleased(true);
    Check(acted == 0, "no root: nothing acts");
  }
  {  // Disabled split button stays inert and reports kRailOff.
    Rig r(false);
    r.b->SetLook(0xD61A1A1E, 0x1AFFFFFF, 0xF5FFFFFF);
    r.b->SetEnabled(false);
    Check((r.b->flags() & kRailOff) != 0, "split disabled");
    r.Click();
    Check(!r.acted, "disabled button");
  }
  {  // SetTransparent disables InkDrop and clears stock rim; SetLook restores both
    Rig r(false);
    Check(views::InkDrop::Get(r.b.get())->mode == views::InkDropHost::InkDropMode::ON, "initial ink drop ON");
    r.b->SetLook(0xD61A1A1E, 0x1AFFFFFF, 0xF5FFFFFF);
    Check(r.b->border_ && r.b->border_->has_rim, "stock look installs 1pt hairline rim");
    r.b->SetTransparent();
    Check(views::InkDrop::Get(r.b.get())->mode == views::InkDropHost::InkDropMode::OFF &&
          r.b->border_ && !r.b->border_->has_rim, "transparent disables ink drop and clears stock rim");
    r.b->SetLook(0xE028282C, 0x24FFFFFF, 0xFFF5F5F7);
    Check(views::InkDrop::Get(r.b.get())->mode == views::InkDropHost::InkDropMode::ON &&
          r.b->border_ && r.b->border_->has_rim, "stock look restores ink drop and rim");
  }
  std::printf("peek_rail_button_test: PASS\n");
  return 0;
}
}  // namespace zan
int main() { return zan::main(); }
'''


def main() -> int:
    code = (PRELUDE
            + take("constexpr int kRailHover = 1,", ";\n")
            + take("bool TakesEvents(const views::View* view) {")
            + take("class PeekRailHost {", "\n};\n")
            + take("class ZanPeekRailButton : public views::LabelButton {", "\n};\n")
            + MAIN)
    compile_and_run(
        code,
        "peek_rail_button_test",
        extra_flags=[
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-Wno-unused-const-variable",
            "-Wno-main",
        ],
        mock_headers={
            "base/memory/weak_ptr.h": r'''#pragma once
#include <memory>
namespace base {
template <class T> struct WeakPtr {
  std::shared_ptr<bool> alive;
  T* ptr = nullptr;
  explicit operator bool() const { return alive && *alive; }
  T* operator->() const { return *this ? ptr : nullptr; }
};
template <class T> struct WeakPtrFactory {
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  T* t;
  explicit WeakPtrFactory(T* p) : t(p) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() { return {alive, t}; }
};
}  // namespace base
''',
        },
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
