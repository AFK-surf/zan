// Mock host: Peek's header buttons one gesture at a time, the
// events in M160's order (ButtonController: a state change syncing the rail
// before NotifyClick; OnMouseReleased not asking whether it was pressed;
// VisibilityChanged / OnBlur / OnEnabledChanged / TapCancel / GestureEnd only
// changing the state), through the proposed glue of ZanPeekRailButton:
//   OnMousePressed        Begin(kPointer) then views (Begin only on a button
//                         laid out, enabled, of the Peek shown now)
//   OnGestureEvent        TapDown: Begin(kTouch); TapCancel/End: Cancel()
//   OnKeyPressed          a click key's repeat eaten (true, nothing else);
//                         a click key's press: Begin(kKey, code) then views;
//                         a key that clicks nothing: views as before
//   OnClickCanceled, OnMouseCaptureLost, VisibilityChanged, OnEnabledChanged,
//   OnBlur, Peek or its page changed: Cancel()
//   NotifyClick           Press: Acts(kind of the event, its key)
//   HandleAccessibleAction(kDoDefault): AccessibleDefaultActs, the callback run
//                         once; views' synthesized press never made
// Beside it the frozen aa91a20 rule (act unless transparent and not drawing).

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_peek_rail_policy.h"

namespace {

using zan::PeekGesture;
using zan::PeekRailMode;
using Source = PeekGesture::Source;

constexpr int kSpace = 32, kReturn = 13, kKeyA = 65;
enum class KeyAction { kOnKeyRelease, kOnKeyPress, kNone };
KeyAction ActionFor(int key) {  // GetKeyClickActionForEvent as on a platform where Return clicks
  return key == kSpace ? KeyAction::kOnKeyRelease : key == kReturn ? KeyAction::kOnKeyPress : KeyAction::kNone;
}

struct Button {
  Button(bool proposed, bool with_invar) : glue(proposed), invar(with_invar) {
    Show();
    Drawn();
  }

  bool glue;
  bool invar;
  bool layer = true;
  bool laid_out = true;  // VisibilityChanged
  bool enabled = true;   // OnEnabledChanged
  bool current_peek = true;
  bool pressed = false;  // STATE_PRESSED
  PeekRailMode mode;
  PeekGesture gesture;
  int acted = 0;
  int synthesized_presses = 0;

  bool drawing() const { return invar && layer; }
  void Sync() { mode.Sync(drawing()); }
  void Show() {
    if (invar && mode.ShouldAttach()) {
      mode.OnAttached();
    }
    Sync();
  }
  void Drawn() {  // the first frame's receipt, on the posted task
    if (invar) {
      mode.OnDrawn();
    }
    Sync();
  }
  void Hide() {  // Peek hidden (ReleaseRail), then maybe shown again with Show()
    mode.Reset();
    layer = true;
    Cancel();
  }
  void Cancel() {
    if (glue) {
      gesture.Cancel();
    }
  }
  void Press(Source source, int key) {  // NotifyClick
    if (!glue) {
      if (mode.transparent() && !drawing()) {
        Sync();
        return;
      }
      ++acted;
      return;
    }
    Sync();
    if (gesture.Acts(source, key, mode, drawing(), laid_out && enabled)) {
      ++acted;
    }
  }
  void Begin(Source source, int key = 0) {
    if (glue) {
      gesture.Begin(source, key, mode, drawing(), laid_out && enabled && current_peek);
    }
  }
  // Pointer.
  void MouseDown() {
    Begin(Source::kPointer);
    if (enabled && laid_out) {
      pressed = true;
      Sync();
    }
  }
  void MouseUp(bool inside = true) {  // OnMouseReleased: no check of PRESSED
    if (!enabled) {
      return;
    }
    pressed = false;
    Sync();
    if (inside) {
      Press(Source::kPointer, 0);
    } else {
      Cancel();  // OnClickCanceled
    }
  }
  void CaptureLost() {
    pressed = false;
    Sync();
    Cancel();
  }
  void ClickOnce() {
    MouseDown();
    MouseUp();
  }
  void Watch() {
    if (mode.transparent() && !drawing()) {
      Sync();
    }
  }
  // Touch.
  void TapDown() {
    Begin(Source::kTouch);
    pressed = true;
    Sync();
  }
  void Tap() {
    Sync();
    Press(Source::kTouch, 0);
    TapEnd();
  }
  void TapEnd() {  // GestureEnd / TapCancel
    pressed = false;
    Sync();
    Cancel();
  }
  // Keys.
  void KeyDown(int key, bool repeat = false) {
    const KeyAction action = ActionFor(key);
    if (glue && action != KeyAction::kNone && repeat) {
      return;  // eaten: no Begin, no click, the press it repeats left be
    }
    if (action != KeyAction::kNone) {
      Begin(Source::kKey, key);
    }
    switch (action) {
      case KeyAction::kOnKeyRelease:
        if (!repeat) {
          pressed = true;
          Sync();
        }
        return;
      case KeyAction::kOnKeyPress:
        pressed = false;
        Sync();
        Press(Source::kKey, key);
        return;
      case KeyAction::kNone:
        return;
    }
  }
  void KeyUp(int key) {  // OnKeyReleased: clicks if PRESSED and the key clicks on release
    if (!pressed || ActionFor(key) != KeyAction::kOnKeyRelease) {
      return;
    }
    pressed = false;
    Sync();
    Press(Source::kKey, key);
  }
  void SyntheticSpace() {  // ButtonController::NotifyClick(): a synthesized Space press, nothing begun
    Sync();
    Press(Source::kKey, kSpace);
  }
  void Blur() { Cancel(); }
  void SetLaidOut(bool on) {
    laid_out = on;
    Cancel();
  }
  void SetEnabled(bool on) {
    enabled = on;
    pressed = false;
    Cancel();
  }
  // HandleAccessibleAction(kDoDefault).
  void Ax() {
    if (!glue) {  // views: a press and release at the center
      ++synthesized_presses;
      MouseDown();
      MouseUp();
      return;
    }
    Sync();
    if (zan::AccessibleDefaultActs(current_peek, laid_out, true, enabled)) {
      ++acted;
    }
  }
};

struct Case {
  const char* name;
  bool invar;
  std::function<void(Button&, std::vector<int>&)> run;
  std::vector<int> want;
};


const std::vector<Case>& Cases() {
  static const std::vector<Case> cases = {
      {"drawn: a click acts", true, [](Button& b, auto& r) { b.ClickOnce(); r.push_back(b.acted); }, {1}},
      {"stock: a click acts", false, [](Button& b, auto& r) { b.ClickOnce(); r.push_back(b.acted); }, {1}},
      {"lost before the press: nothing; the next (stock) acts", true,
       [](Button& b, auto& r) {
         b.layer = false;
         b.ClickOnce();
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"lost while held, found at the release: nothing; the next acts", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.layer = false;
         b.MouseUp();
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"held, the watch syncs the loss, released: nothing; the next acts", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.layer = false;
         b.Watch();
         b.MouseUp();
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"held, syncs that change nothing, released: acts", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.Sync();
         b.Watch();
         b.MouseUp();
         r.push_back(b.acted);
       },
       {1}},
      {"released off the button (cancelled), then the next stock click acts", true,
       [](Button& b, auto& r) {
         b.layer = false;
         b.MouseDown();
         b.MouseUp(false);
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"capture lost, then a release reaching the button: nothing", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.CaptureLost();
         b.MouseUp();
         r.push_back(b.acted);
       },
       {0}},
      {"a release with no press of its own (OnMouseReleased asks no state): nothing", true,
       [](Button& b, auto& r) {
         b.MouseUp();
         r.push_back(b.acted);
       },
       {0}},
      {"attached, no receipt yet: stock, a click acts, the layer lost or not", true,
       [](Button& b, auto& r) {
         b.Hide();
         b.Show();
         b.ClickOnce();
         r.push_back(b.acted * 10 + (b.mode.transparent() ? 1 : 0));
         b.layer = false;
         b.ClickOnce();
         r.push_back(b.acted * 10 + (b.mode.transparent() ? 1 : 0));
       },
       {10, 20}},
      {"a receipt after the layer was lost: stays stock", true,
       [](Button& b, auto& r) {
         b.Hide();
         b.Show();
         b.layer = false;
         b.Sync();
         b.Drawn();
         r.push_back(b.mode.transparent() ? 1 : 0);
       },
       {0}},
      {"receipt: transparent only from it on", true,
       [](Button& b, auto& r) {
         b.Hide();
         b.Show();
         r.push_back(b.mode.transparent() ? 1 : 0);
         b.Drawn();
         r.push_back(b.mode.transparent() ? 1 : 0);
       },
       {0, 1}},
      {"pressed while hidden by the layout (nothing begun), shown, released: nothing; the next acts", true,
       [](Button& b, auto& r) {
         b.laid_out = false;
         b.MouseDown();
         b.laid_out = true;
         b.MouseUp();
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"pressed while disabled, enabled, released: nothing", true,
       [](Button& b, auto& r) {
         b.enabled = false;
         b.MouseDown();
         b.enabled = true;
         b.MouseUp();
         r.push_back(b.acted);
       },
       {0}},
      {"Space down on an old Peek's button: nothing begun; Space up: nothing", true,
       [](Button& b, auto& r) {
         b.current_peek = false;
         b.KeyDown(kSpace);
         b.current_peek = true;
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {0}},
      {"held, the button hidden by the layout and shown again, released: nothing; the next acts", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.SetLaidOut(false);
         b.SetLaidOut(true);
         b.MouseUp();
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"held, disabled and enabled again, released: nothing; the next acts", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.SetEnabled(false);
         b.SetEnabled(true);
         b.MouseUp();
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"Space down, focus lost and back, Space up: nothing", true,
       [](Button& b, auto& r) {
         b.KeyDown(kSpace);
         b.Blur();
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {0}},
      {"Peek's page changed while held: nothing", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.Cancel();  // the root's CancelAll on PrimaryPageChanged / Peek switched
         b.MouseUp();
         r.push_back(b.acted);
       },
       {0}},
      {"pressed before Peek hid, released after it opened again: nothing; the next acts", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.Hide();
         b.Show();
         b.MouseUp();
         r.push_back(b.acted);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"across kinds: mouse down, Space up (PRESSED): nothing", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {0}},
      {"across kinds: Space down, mouse up: nothing; Space up then: nothing either (one end per gesture)", true,
       [](Button& b, auto& r) {
         b.KeyDown(kSpace);
         b.MouseUp();
         r.push_back(b.acted);
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {0, 0}},
      {"touch: tap down, tap: acts; a tap with no tap down: nothing", true,
       [](Button& b, auto& r) {
         b.TapDown();
         b.Tap();
         r.push_back(b.acted);
         b.Tap();
         r.push_back(b.acted);
       },
       {1, 1}},
      {"touch: tap down, cancelled, then a mouse release: nothing", true,
       [](Button& b, auto& r) {
         b.TapDown();
         b.TapEnd();
         b.MouseUp();
         r.push_back(b.acted);
       },
       {0}},
      {"touch: tap down on a lost layer, tap: nothing; the next tap acts", true,
       [](Button& b, auto& r) {
         b.layer = false;
         b.TapDown();
         b.Tap();
         r.push_back(b.acted);
         b.TapDown();
         b.Tap();
         r.push_back(b.acted);
       },
       {0, 1}},
      {"Space (clicks on release) held with repeats: one click", true,
       [](Button& b, auto& r) {
         b.KeyDown(kSpace);
         b.KeyDown(kSpace, true);
         b.KeyDown(kSpace, true);
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {1}},
      {"Return (clicks on press) held with repeats: one click; a new press acts", true,
       [](Button& b, auto& r) {
         b.KeyDown(kReturn);
         b.KeyDown(kReturn, true);
         b.KeyDown(kReturn, true);
         r.push_back(b.acted);
         b.KeyDown(kReturn);
         r.push_back(b.acted);
       },
       {1, 2}},
      {"Return held, layer lost, repeats: nothing; a new press on it (not shown) nothing, the next acts", true,
       [](Button& b, auto& r) {
         b.KeyDown(kReturn);
         b.layer = false;
         b.KeyDown(kReturn, true);
         b.KeyDown(kReturn, true);
         r.push_back(b.acted);
         b.KeyDown(kReturn);
         r.push_back(b.acted);
         b.KeyDown(kReturn);
         r.push_back(b.acted);
       },
       {1, 1, 2}},
      {"Return held through Peek hiding and opening again: repeats do nothing; a new press acts", true,
       [](Button& b, auto& r) {
         b.KeyDown(kReturn);
         b.Hide();
         b.Show();
         b.KeyDown(kReturn, true);
         r.push_back(b.acted);
         b.KeyDown(kReturn);
         r.push_back(b.acted);
       },
       {1, 2}},
      {"click keys held from before the focus came (repeats only), either mode: nothing", true,
       [](Button& b, auto& r) {
         b.KeyDown(kReturn, true);
         b.KeyDown(kSpace, true);
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {0}},
      {"Space down, lost and synced, repeats, up: nothing; a new Space acts", true,
       [](Button& b, auto& r) {
         b.KeyDown(kSpace);
         b.layer = false;
         b.Watch();
         b.KeyDown(kSpace, true);
         b.KeyUp(kSpace);
         r.push_back(b.acted);
         b.KeyDown(kSpace);
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {0, 1}},
      {"Space held through Peek hiding and opening again, up: nothing", true,
       [](Button& b, auto& r) {
         b.KeyDown(kSpace);
         b.Hide();
         b.Show();
         b.KeyDown(kSpace, true);
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {0}},
      {"mouse held, click-key repeats in between, released: one click", true,
       [](Button& b, auto& r) {
         b.MouseDown();
         b.KeyDown(kReturn, true);
         b.KeyDown(kSpace, true);
         b.MouseUp();
         r.push_back(b.acted);
       },
       {1}},
      {"Space held, Return repeats in between, Space up: one click", true,
       [](Button& b, auto& r) {
         b.KeyDown(kSpace);
         b.KeyDown(kReturn, true);
         b.KeyUp(kSpace);
         r.push_back(b.acted);
       },
       {1}},
      {"a key that clicks nothing passes, begins and ends nothing; a click after it acts", true,
       [](Button& b, auto& r) {
         b.KeyDown(kKeyA);
         b.KeyDown(kKeyA, true);
         b.ClickOnce();
         r.push_back(b.acted);
       },
       {1}},
      {"a synthesized key click (not a screen reader's) on a lost layer: nothing", true,
       [](Button& b, auto& r) {
         b.layer = false;
         b.SyntheticSpace();
         r.push_back(b.acted);
       },
       {0}},
      {"screen reader on a lost layer: acts once, views makes no press of it", true,
       [](Button& b, auto& r) {
         b.layer = false;
         b.Ax();
         r.push_back(b.acted * 10 + b.synthesized_presses);
       },
       {10}},
      {"screen reader on a hidden or disabled button: nothing", true,
       [](Button& b, auto& r) {
         b.laid_out = false;
         b.Ax();
         r.push_back(b.acted);
         b.laid_out = true;
         b.enabled = false;
         b.Ax();
         r.push_back(b.acted);
       },
       {0, 0}},
      {"screen reader on an old Peek's button after it opened again: nothing", true,
       [](Button& b, auto& r) {
         b.Hide();
         b.current_peek = false;  // the old root, pending deletion; the new Peek has its own buttons
         b.Ax();
         r.push_back(b.acted);
       },
       {0}},
  };
  return cases;
}

}  // namespace

int main() {
  int wrong = 0, old_wrong = 0;
  {
    // The policy alone, where views never gets in between.
    PeekRailMode mode;
    mode.OnAttached();
    mode.OnDrawn();
    if (mode.Sync(true, nullptr, false) || !mode.Sync(true, nullptr, true) ||
        mode.Sync(true, nullptr, false) || mode.lost()) {
      std::puts("PEEK_RAIL_POLICY_FAIL: stock while moving, GPU at rest");
      ++wrong;
    }
    mode.Sync(true);
    PeekGesture g;
    g.Begin(Source::kPointer, 0, mode, /*drawing=*/false, true);
    if (g.Acts(Source::kPointer, 0, mode, /*drawing=*/true, true)) {
      std::printf("PEEK_RAIL_POLICY_FAIL: begun on nothing shown, ended with the layer back and no sync between\n");
      ++wrong;
    }
    g.Begin(Source::kKey, kSpace, mode, true, true);
    if (g.Acts(Source::kKey, kReturn, mode, true, true)) {
      std::printf("PEEK_RAIL_POLICY_FAIL: a key's gesture ended by another key\n");
      ++wrong;
    }
  }
  for (bool glue : {false, true}) {
    for (const Case& c : Cases()) {
      Button b(glue, c.invar);
      std::vector<int> got;
      c.run(b, got);
      if (got == c.want) {
        continue;
      }
      (glue ? wrong : old_wrong) += 1;
      std::printf("%s %s\n", glue ? "PEEK_RAIL_POLICY_FAIL:" : "  the old rule wrong:", c.name);
    }
  }
  std::printf("peek_rail_policy_test: the old rule wrong in %d of %zu cases\n", old_wrong,
              Cases().size());
  if (wrong) {
    std::printf("peek_rail_policy_test: FAIL (%d)\n", wrong);
    return 1;
  }
  std::printf("peek_rail_policy_test: PASS (%zu cases)\n", Cases().size());
  return 0;
}
