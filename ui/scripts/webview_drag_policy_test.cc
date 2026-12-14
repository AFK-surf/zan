#include "chrome/browser/ui/zan/zan_split_drag_policy.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

namespace {

int g_checks = 0;

void Check(bool ok, const char* msg) {
  ++g_checks;
  if (!ok) {
    std::cerr << "WEBVIEW_DRAG_POLICY_FAIL: " << msg << "\n";
    std::exit(1);
  }
}

zan::WebViewDragZoneInput MakeBaseInput() {
  zan::WebViewDragZoneInput in;
  in.browser_client_screen = {100.0, 50.0, 1200.0, 800.0};
  in.sidebar_screen = {100.0, 50.0, 240.0, 800.0};
  in.webview_screen = {340.0, 50.0, 960.0, 800.0};  // mid_x = 820.0
  in.prev_zone = zan::WebViewDragZone::kSidebar;
  in.can_split_with_active = true;
  in.can_detach_to_new_window = true;
  return in;
}

void TestZoneStrings() {
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kSidebar) == "sidebar",
        "kSidebar string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kWebViewLeft) == "webview_left",
        "kWebViewLeft string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kWebViewRight) == "webview_right",
        "kWebViewRight string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kWebViewBlocked) == "webview_blocked",
        "kWebViewBlocked string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kOtherWindow) == "other_window",
        "kOtherWindow string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kDetachNewWindow) == "detach_new_window",
        "kDetachNewWindow string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kCancel) == "cancel",
        "kCancel string");
}

void TestSidebarAndWebViewHalves() {
  auto in = MakeBaseInput();

  // Inside left sidebar.
  in.cursor_screen = {200.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kSidebar,
        "cursor inside sidebar");

  // WebView left half (mid_x = 820).
  in.cursor_screen = {500.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "cursor in webview left half");

  // WebView right half.
  in.cursor_screen = {900.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "cursor in webview right half");

  // Exact midline from sidebar defaults to right (>= mid_x).
  in.cursor_screen = {820.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "cursor at exact midline from sidebar");
}

void TestCenterHysteresis() {
  auto in = MakeBaseInput();  // mid_x = 820.0, hyst = 18.0

  // Holding left across midline up to mid_x + 18.
  in.prev_zone = zan::WebViewDragZone::kWebViewLeft;
  in.cursor_screen = {837.9, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "hysteresis keeps left within +18 DIP");

  in.cursor_screen = {838.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "hysteresis flips to right at +18 DIP");

  // Holding right across midline down to mid_x - 18.
  in.prev_zone = zan::WebViewDragZone::kWebViewRight;
  in.cursor_screen = {802.1, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "hysteresis keeps right within -18 DIP");

  in.cursor_screen = {802.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "hysteresis flips to left at -18 DIP");

  // Ultra-narrow webview clamps hysteresis so opposite side is reachable.
  in.webview_screen = {340.0, 50.0, 20.0, 800.0};  // mid_x = 350, 0.45*20 = 9
  in.prev_zone = zan::WebViewDragZone::kWebViewLeft;
  in.cursor_screen = {359.5, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "narrow webview clamps hysteresis");
}

void TestRightSideSidebarAndCompactMode() {
  zan::WebViewDragZoneInput in;
  in.browser_client_screen = {100.0, 50.0, 1200.0, 800.0};
  // Sidebar on the right, webview on the left.
  in.webview_screen = {100.0, 50.0, 960.0, 800.0};  // mid_x = 580
  in.sidebar_screen = {1060.0, 50.0, 240.0, 800.0};
  in.can_split_with_active = true;

  in.cursor_screen = {1150.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kSidebar,
        "right-side sidebar hit");

  in.cursor_screen = {400.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "right-side sidebar webview left");

  in.cursor_screen = {700.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "right-side sidebar webview right");

  // Compact mode with top toolbar chrome strip (browser_client above webview).
  in.sidebar_screen = {100.0, 50.0, 0.0, 800.0};  // collapsed/hidden
  in.webview_screen = {100.0, 100.0, 1200.0, 750.0};
  in.cursor_screen = {500.0, 70.0};  // inside browser_client, outside webview
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "top chrome strip inside browser_client returns cancel");
}

void TestWebViewBlockedAndSplitPolicyIntegration() {
  auto in = MakeBaseInput();
  in.can_split_with_active = false;
  in.prev_zone = zan::WebViewDragZone::kWebViewLeft;
  in.cursor_screen = {500.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewBlocked,
        "non-splittable tab returns webview_blocked");

  // Verify PlanSplitDragPair integration for blocked cases.
  auto make_tab = [](int id, int index, bool pinned = false,
                     bool is_essential = false, std::string split_id = {}) {
    zan::SplitDragTabState s;
    s.exists = true;
    s.id = id;
    s.index = index;
    s.pinned = pinned;
    s.is_essential = is_essential;
    s.split_id = std::move(split_id);
    return s;
  };
  zan::SplitDragTabState active = make_tab(10, 0);
  zan::SplitDragTabState same_as_active = active;
  Check(zan::PlanSplitDragPair(same_as_active, active, zan::SplitDragSide::kRight)
                .action != zan::SplitDragPairAction::kPair,
        "dragging active tab onto itself cannot pair");

  zan::SplitDragTabState already_split = make_tab(11, 1, false, false, "sp-1");
  Check(zan::PlanSplitDragPair(already_split, active, zan::SplitDragSide::kRight)
                .action != zan::SplitDragPairAction::kPair,
        "source already in split cannot pair");

  zan::SplitDragTabState essential_src = make_tab(12, 0, true, true);
  Check(zan::PlanSplitDragPair(essential_src, active, zan::SplitDragSide::kRight)
                .action != zan::SplitDragPairAction::kPair,
        "essential onto unpinned active cannot pair");

  zan::SplitDragTabState valid_src = make_tab(13, 2);
  Check(zan::PlanSplitDragPair(valid_src, active, zan::SplitDragSide::kRight)
                .action == zan::SplitDragPairAction::kPair,
        "normal unsplit source + active can pair");
}

void TestMultiMonitorNegativeCoords() {
  zan::WebViewDragZoneInput in;
  // Secondary monitor to the left of primary display.
  in.browser_client_screen = {-1800.0, -200.0, 1200.0, 800.0};
  in.sidebar_screen = {-1800.0, -200.0, 240.0, 800.0};
  in.webview_screen = {-1560.0, -200.0, 960.0, 800.0};  // mid_x = -1080
  in.can_split_with_active = true;
  in.can_detach_to_new_window = true;

  in.cursor_screen = {-1700.0, 100.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kSidebar,
        "negative coords sidebar");

  in.cursor_screen = {-1300.0, 100.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "negative coords webview left");

  in.cursor_screen = {-800.0, 100.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "negative coords webview right");

  in.cursor_screen = {-1830.0, 100.0};  // 30 DIP left of -1800
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kDetachNewWindow,
        "negative coords detach outside left edge");
}

void TestOtherWindowsAndTearOffDeadZone() {
  auto in = MakeBaseInput();  // browser_client: [100..1300] x [50..850]
  in.other_windows = {
      {.window_id = "", .title = "Invalid", .bounds_screen = {1400, 50, 800, 600}},
      {.window_id = "w-top", .title = "Docs", .bounds_screen = {1350, 50, 800, 600}},
      {.window_id = "w-back", .title = "Mail", .bounds_screen = {1350, 50, 800, 600}},
  };

  // Overlapping other windows: first in activation order wins.
  in.cursor_screen = {1500.0, 200.0};
  auto res = zan::PlanWebViewDragZone(in);
  Check(res.zone == zan::WebViewDragZone::kOtherWindow, "hit other window");
  Check(res.target_window_id == "w-top", "first eligible other window wins");
  Check(res.target_window_title == "Docs", "other window title propagated");

  // Dead zone (0..28 DIP outside browser_client).
  in.cursor_screen = {1327.9, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "dead zone right < 28 DIP returns cancel");
  in.cursor_screen = {72.1, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "dead zone left < 28 DIP returns cancel");
  in.cursor_screen = {500.0, 22.1};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "dead zone top < 28 DIP returns cancel");
  in.cursor_screen = {500.0, 877.9};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "dead zone bottom < 28 DIP returns cancel");

  // Past 28 DIP on all 4 edges -> detach_new_window.
  in.cursor_screen = {1328.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kDetachNewWindow,
        "right >= 28 DIP detaches");
  in.cursor_screen = {72.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kDetachNewWindow,
        "left >= 28 DIP detaches");
  in.cursor_screen = {500.0, 22.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kDetachNewWindow,
        "top >= 28 DIP detaches");
  in.cursor_screen = {500.0, 878.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kDetachNewWindow,
        "bottom >= 28 DIP detaches");

  // Only tab cannot detach even far outside window.
  in.can_detach_to_new_window = false;
  in.cursor_screen = {500.0, 1200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "only tab cannot detach to new window");

  // Empty browser_client never spuriously detaches.
  in.can_detach_to_new_window = true;
  in.browser_client_screen = {};
  in.sidebar_screen = {};
  in.webview_screen = {};
  in.other_windows.clear();
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "empty browser_client does not detach");
}

void TestDropActionAndOverlayVisibility() {
  auto a_left = zan::PlanWebViewDragDropAction(
      zan::WebViewDragZone::kWebViewLeft, 42, 7, "");
  Check(a_left.kind == zan::WebViewDragDropActionKind::kPairLeft &&
            a_left.source_tab_id == 42 && a_left.target_tab_id == 7,
        "drop webview_left -> kPairLeft");

  auto a_right = zan::PlanWebViewDragDropAction(
      zan::WebViewDragZone::kWebViewRight, 42, 7, "");
  Check(a_right.kind == zan::WebViewDragDropActionKind::kPairRight &&
            a_right.source_tab_id == 42 && a_right.target_tab_id == 7,
        "drop webview_right -> kPairRight");

  auto a_self = zan::PlanWebViewDragDropAction(
      zan::WebViewDragZone::kWebViewLeft, 7, 7, "");
  Check(a_self.kind == zan::WebViewDragDropActionKind::kNone,
        "drop webview_left with source==active -> kNone");

  auto a_win = zan::PlanWebViewDragDropAction(
      zan::WebViewDragZone::kOtherWindow, 42, 7, "win-2");
  Check(a_win.kind == zan::WebViewDragDropActionKind::kMoveToWindow &&
            a_win.source_tab_id == 42 && a_win.target_window_id == "win-2",
        "drop other_window -> kMoveToWindow");

  auto a_win_empty = zan::PlanWebViewDragDropAction(
      zan::WebViewDragZone::kOtherWindow, 42, 7, "");
  Check(a_win_empty.kind == zan::WebViewDragDropActionKind::kNone,
        "drop other_window with empty id -> kNone");

  auto a_detach = zan::PlanWebViewDragDropAction(
      zan::WebViewDragZone::kDetachNewWindow, 42, 7, "");
  Check(a_detach.kind == zan::WebViewDragDropActionKind::kDetachNewWindow &&
            a_detach.source_tab_id == 42,
        "drop detach_new_window -> kDetachNewWindow");

  Check(zan::PlanWebViewDragDropAction(zan::WebViewDragZone::kSidebar, 42, 7, "")
                .kind == zan::WebViewDragDropActionKind::kNone,
        "drop sidebar -> kNone");
  Check(zan::PlanWebViewDragDropAction(zan::WebViewDragZone::kWebViewBlocked, 42, 7, "")
                .kind == zan::WebViewDragDropActionKind::kNone,
        "drop webview_blocked -> kNone");
  Check(zan::PlanWebViewDragDropAction(zan::WebViewDragZone::kCancel, 42, 7, "")
                .kind == zan::WebViewDragDropActionKind::kNone,
        "drop cancel -> kNone");
  Check(zan::PlanWebViewDragDropAction(zan::WebViewDragZone::kDetachNewWindow, 0, 7, "")
                .kind == zan::WebViewDragDropActionKind::kNone,
        "drop invalid source_tab_id -> kNone");

  Check(!zan::ShouldShowDragOverlay(zan::WebViewDragZone::kSidebar, true),
        "overlay hidden while in sidebar");
  Check(!zan::ShouldShowDragOverlay(zan::WebViewDragZone::kWebViewLeft, false),
        "overlay hidden when inactive");
  Check(zan::ShouldShowDragOverlay(zan::WebViewDragZone::kWebViewLeft, true),
        "overlay shown for webview_left");
  Check(zan::ShouldShowDragOverlay(zan::WebViewDragZone::kWebViewBlocked, true),
        "overlay shown for webview_blocked");
  Check(zan::ShouldShowDragOverlay(zan::WebViewDragZone::kOtherWindow, true),
        "overlay shown for other_window");
  Check(zan::ShouldShowDragOverlay(zan::WebViewDragZone::kDetachNewWindow, true),
        "overlay shown for detach_new_window");
  Check(zan::ShouldShowDragOverlay(zan::WebViewDragZone::kCancel, true),
        "overlay shown for cancel while active");
}

void TestNonFiniteCoordinates() {
  auto in = MakeBaseInput();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();

  in.cursor_screen = {nan, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "NaN cursor X returns cancel");
  in.cursor_screen = {500.0, nan};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "NaN cursor Y returns cancel");
  in.cursor_screen = {inf, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "+Inf cursor X returns cancel");
  in.cursor_screen = {500.0, -inf};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "-Inf cursor Y returns cancel");
  Check(!in.browser_client_screen.Contains(nan, 100.0),
        "Rect::Contains rejects NaN");
  Check(!in.browser_client_screen.IsOutsideByAtLeast(inf, 100.0, 28.0),
        "Rect::IsOutsideByAtLeast rejects Inf");
}

}  // namespace

int main() {
  TestZoneStrings();
  TestSidebarAndWebViewHalves();
  TestCenterHysteresis();
  TestRightSideSidebarAndCompactMode();
  TestWebViewBlockedAndSplitPolicyIntegration();
  TestMultiMonitorNegativeCoords();
  TestOtherWindowsAndTearOffDeadZone();
  TestDropActionAndOverlayVisibility();
  TestNonFiniteCoordinates();
  std::cout << "WEBVIEW_DRAG_POLICY_TESTS_OK: " << g_checks
            << " checks passed\n";
  return 0;
}
