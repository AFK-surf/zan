#include "chrome/browser/ui/zan/zan_content_window_drag_policy.h"

#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

zan::ContentWindowDragStartInput MakeDefaultInput() {
  zan::ContentWindowDragStartInput in;
  in.window_movable = true;
  in.is_normal_window = true;
  in.overlay_or_modal_open = false;
  in.is_empty_ntp = false;
  in.is_left_button_only = true;
  in.hit_web_content = true;
  in.is_arrow_cursor = true;
  in.click_count = 1;
  // MultiContentsView starts at (240, 0), size 1040x800; web pane has 8 DIP
  // inset on all sides.
  in.viewport_bounds = {240, 0, 1040, 800};
  in.pane_bounds = {248, 8, 1024, 784};
  in.point_x = 600;
  in.point_y = 24;  // 16 DIP inside top of web pane (< 40 DIP strip)
  return in;
}

void TestCursorAndInteractiveFiltering() {
  using zan::CanStartContentWindowDrag;

  // Blank area (including blank <canvas>) with default arrow cursor in top 40 DIP.
  {
    auto in = MakeDefaultInput();
    Expect(CanStartContentWindowDrag(in),
           "default arrow cursor inside top 40 DIP strip can start drag");
  }

  // Interactive element on DOM or <canvas> switches cursor away from arrow.
  {
    auto in = MakeDefaultInput();
    in.is_arrow_cursor = false;
    Expect(!CanStartContentWindowDrag(in),
           "non-arrow cursor (pointer/text/grab/custom) must NOT start drag");
  }

  // Non-web native Chrome view (Find bar, toolbar, sidebar, resize grip).
  {
    auto in = MakeDefaultInput();
    in.hit_web_content = false;
    Expect(!CanStartContentWindowDrag(in),
           "clicks outside RenderWidgetHostView must NOT start content drag");
  }

  // Double-click or modified drag (Shift/Cmd/Ctrl/Alt) must NOT hijack.
  {
    auto in = MakeDefaultInput();
    in.click_count = 2;
    Expect(!CanStartContentWindowDrag(in), "double-click must NOT start drag");
    in.click_count = 1;
    in.is_left_button_only = false;
    Expect(!CanStartContentWindowDrag(in),
           "modified or non-left button press must NOT start drag");
  }
}

void TestStripGeometryAndSplitAndDevTools() {
  using zan::CanStartContentWindowDrag;

  // Top strip boundary: y in [pane.y, pane.y + 40) -> [8, 48).
  {
    auto in = MakeDefaultInput();
    in.point_y = 8;
    Expect(CanStartContentWindowDrag(in), "topmost pixel of web pane is draggable");
    in.point_y = 47;
    Expect(CanStartContentWindowDrag(in), "last pixel of 40 DIP strip is draggable");
    in.point_y = 48;
    Expect(!CanStartContentWindowDrag(in), "pixel at y=pane.y+40 is outside drag strip");
  }

  // Split View: right pane is also top-aligned with viewport -> draggable.
  {
    auto in = MakeDefaultInput();
    in.pane_bounds = {764, 8, 508, 784};
    in.point_x = 900;
    in.point_y = 20;
    Expect(CanStartContentWindowDrag(in),
           "split view right pane top strip is draggable");
  }

  // Top toolbar shown: viewport starts at y=40, pane starts at y=48 (offset=8).
  {
    auto in = MakeDefaultInput();
    in.viewport_bounds = {240, 40, 1040, 760};
    in.pane_bounds = {248, 48, 1024, 744};
    in.point_y = 60;
    Expect(CanStartContentWindowDrag(in),
           "top strip tracks viewport when top toolbar is shown");
    in.point_y = 88;
    Expect(!CanStartContentWindowDrag(in),
           "below 40 DIP strip when top toolbar is shown is not draggable");
  }

  // Bottom-docked DevTools pane: pane.y is far below viewport.y -> rejected!
  {
    auto in = MakeDefaultInput();
    in.pane_bounds = {248, 450, 1024, 342};
    in.point_y = 460;
    Expect(!CanStartContentWindowDrag(in),
           "bottom-docked DevTools pane must NOT trigger window drag");
  }

  // Fullscreen, overlay open, or empty NTP -> rejected.
  {
    auto in = MakeDefaultInput();
    in.window_movable = false;
    Expect(!CanStartContentWindowDrag(in), "unmovable/fullscreen window rejected");
    in = MakeDefaultInput();
    in.overlay_or_modal_open = true;
    Expect(!CanStartContentWindowDrag(in), "overlay/modal open rejected");
    in = MakeDefaultInput();
    in.is_empty_ntp = true;
    Expect(!CanStartContentWindowDrag(in), "empty NTP uses native canvas drag");
  }
}

void TestStateMachineClickVsDrag() {
  using zan::ContentWindowDragAction;
  using zan::ContentWindowDragStateMachine;

  // 1. Simple click (mouseDown -> mouseUp) NEVER swallows click or starts drag.
  {
    ContentWindowDragStateMachine sm;
    auto in = MakeDefaultInput();
    Expect(sm.OnMouseDown(in) == ContentWindowDragAction::kPassThrough,
           "mouseDown always passes through");
    Expect(sm.is_pending(), "valid mouseDown enters pending state");
    Expect(sm.OnMouseUp() == ContentWindowDragAction::kPassThrough,
           "mouseUp passes through");
    Expect(!sm.is_pending(), "mouseUp clears pending state");
  }

  // 2. Micro-jitter (<= 2.0 DIP) does not start drag; exceeding threshold does.
  {
    ContentWindowDragStateMachine sm;
    sm.OnMouseDown(MakeDefaultInput());
    Expect(sm.OnMouseDragged(1.0, 1.0, /*cursor_still_arrow=*/true) ==
               ContentWindowDragAction::kPassThrough,
           "1.41 DIP jitter stays pass-through");
    Expect(sm.is_pending(), "still pending below threshold");
    Expect(sm.OnMouseDragged(1.0, 1.0, /*cursor_still_arrow=*/true) ==
               ContentWindowDragAction::kStartWindowDrag,
           "2.83 DIP drag triggers window drag");
    Expect(!sm.is_pending(), "triggering drag resets pending state");
    // Subsequent drag events after handoff do not re-trigger.
    Expect(sm.OnMouseDragged(5.0, 5.0, /*cursor_still_arrow=*/true) ==
               ContentWindowDragAction::kPassThrough,
           "post-handoff drag does not re-trigger");
  }

  // 3. Canvas app switches cursor to grabbing on mousedown -> cancels drag!
  {
    ContentWindowDragStateMachine sm;
    sm.OnMouseDown(MakeDefaultInput());
    Expect(sm.OnMouseDragged(10.0, 0.0, /*cursor_still_arrow=*/false) ==
               ContentWindowDragAction::kPassThrough,
           "cursor change away from arrow cancels pending drag");
    Expect(!sm.is_pending(), "cancelled pending state stays cleared");
  }

  // 4. Window focus loss resets pending state.
  {
    ContentWindowDragStateMachine sm;
    sm.OnMouseDown(MakeDefaultInput());
    sm.OnWindowFocusLost();
    Expect(!sm.is_pending(), "focus loss clears pending state");
    Expect(sm.OnMouseDragged(10.0, 10.0, /*cursor_still_arrow=*/true) ==
               ContentWindowDragAction::kPassThrough,
           "drag after focus loss does not trigger");
  }
}

}  // namespace

int main() {
  TestCursorAndInteractiveFiltering();
  TestStripGeometryAndSplitAndDevTools();
  TestStateMachineClickVsDrag();
  if (g_failures != 0) {
    std::fprintf(stderr, "FAILED: %d assertions\n", g_failures);
    return EXIT_FAILURE;
  }
  std::printf("PASS: content_window_drag_policy_test\n");
  return EXIT_SUCCESS;
}
