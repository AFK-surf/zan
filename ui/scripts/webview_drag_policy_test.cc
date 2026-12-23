#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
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
  // WebView: [340, 1300) w=960 -> left 25% < 580.0, right 25% > 1060.0, center [580..1060]
  in.webview_screen = {340.0, 50.0, 960.0, 800.0};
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
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kWebViewCenter) == "webview_center",
        "kWebViewCenter string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kOtherWindow) == "other_window",
        "kOtherWindow string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kDetachNewWindow) == "detach_new_window",
        "kDetachNewWindow string");
  Check(zan::WebViewDragZoneToString(zan::WebViewDragZone::kCancel) == "cancel",
        "kCancel string");
}

void TestSidebarAndWebViewEdgeHotzones() {
  auto in = MakeBaseInput();

  // Inside left sidebar.
  in.cursor_screen = {200.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kSidebar,
        "cursor inside sidebar");

  // Outer left 25% hotzone (< 580.0).
  in.cursor_screen = {400.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "cursor in webview outer left 25% hotzone");
  in.cursor_screen = {579.9, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "cursor just inside left 25% boundary");

  // Middle 50% [580.0, 1060.0] -> kWebViewCenter (Arc: accent frame, let go
  // activates; no split flash).
  in.cursor_screen = {580.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "cursor at exact left 25% boundary returns center");
  in.cursor_screen = {820.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "cursor at center of webview returns center");
  in.cursor_screen = {1060.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "cursor at exact right 25% boundary returns center");
  // The active tab itself has nothing to activate: neutral cancel, no frame.
  in.source_is_active = true;
  in.cursor_screen = {820.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kCancel,
        "active tab over the middle returns neutral cancel");
  in.cursor_screen = {400.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "edges unchanged by source_is_active");
  in.source_is_active = false;

  // Outer right 25% hotzone (> 1060.0).
  in.cursor_screen = {1060.1, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "cursor just inside right 25% boundary");
  in.cursor_screen = {1200.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "cursor in webview outer right 25% hotzone");
}

void TestEdgeHysteresis() {
  auto in = MakeBaseInput();  // left_edge = 580.0, right_edge = 1060.0, hyst = 18.0

  // Holding left past 25% boundary up to left_edge + 18.
  in.prev_zone = zan::WebViewDragZone::kWebViewLeft;
  in.cursor_screen = {597.9, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "edge hysteresis keeps left within +18 DIP");

  in.cursor_screen = {598.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "edge hysteresis releases left to center at +18 DIP");
  // Back from the middle: no hysteresis inward, the 25% line itself switches.
  in.prev_zone = zan::WebViewDragZone::kWebViewCenter;
  in.cursor_screen = {579.9, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "center to left at the 25% line");
  in.prev_zone = zan::WebViewDragZone::kWebViewLeft;

  // Holding right past 75% boundary down to right_edge - 18.
  in.prev_zone = zan::WebViewDragZone::kWebViewRight;
  in.cursor_screen = {1042.1, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "edge hysteresis keeps right within -18 DIP");

  in.cursor_screen = {1042.0, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "edge hysteresis releases right to center at -18 DIP");

  // Ultra-narrow webview clamps hysteresis to 0.15*w so left/right never overlap.
  in.webview_screen = {340.0, 50.0, 40.0, 800.0};  // left=350, right=370, hyst=6
  in.prev_zone = zan::WebViewDragZone::kWebViewLeft;
  in.cursor_screen = {355.9, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "narrow webview clamps hysteresis (holds left inside 0.15*w)");
  in.cursor_screen = {356.1, 300.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "narrow webview releases left to center past 0.15*w");
}

void TestRightSideSidebarAndCompactMode() {
  zan::WebViewDragZoneInput in;
  in.browser_client_screen = {100.0, 50.0, 1200.0, 800.0};
  // Sidebar on the right, webview on the left: [100..1060), left < 340, right > 820.
  in.webview_screen = {100.0, 50.0, 960.0, 800.0};
  in.sidebar_screen = {1060.0, 50.0, 240.0, 800.0};
  in.can_split_with_active = true;

  in.cursor_screen = {1150.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kSidebar,
        "right-side sidebar hit");

  in.cursor_screen = {200.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "right-side sidebar webview left 25%");

  in.cursor_screen = {580.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "right-side sidebar webview center 50%");

  in.cursor_screen = {920.0, 200.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "right-side sidebar webview right 25%");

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
                .action == zan::SplitDragPairAction::kPair,
        "a Favorite's tab onto an unpinned page pairs");

  zan::SplitDragTabState valid_src = make_tab(13, 2);
  Check(zan::PlanSplitDragPair(valid_src, active, zan::SplitDragSide::kRight)
                .action == zan::SplitDragPairAction::kPair,
        "normal unsplit source + active can pair");
}

void TestMultiMonitorNegativeCoords() {
  zan::WebViewDragZoneInput in;
  // Secondary monitor to the left of primary display: webview [-1560..-600), left < -1320, right > -840.
  in.browser_client_screen = {-1800.0, -200.0, 1200.0, 800.0};
  in.sidebar_screen = {-1800.0, -200.0, 240.0, 800.0};
  in.webview_screen = {-1560.0, -200.0, 960.0, 800.0};
  in.can_split_with_active = true;
  in.can_detach_to_new_window = true;

  in.cursor_screen = {-1700.0, 100.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kSidebar,
        "negative coords sidebar");

  in.cursor_screen = {-1450.0, 100.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewLeft,
        "negative coords webview left 25%");

  in.cursor_screen = {-1080.0, 100.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewCenter,
        "negative coords webview center 50%");

  in.cursor_screen = {-700.0, 100.0};
  Check(zan::PlanWebViewDragZone(in).zone == zan::WebViewDragZone::kWebViewRight,
        "negative coords webview right 25%");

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

void TestTearInAndThumbnails() {
  zan::TearInWindowState eligible{
      .normal = true, .visible = true, .same_profile = true};
  Check(zan::CanTearInto(eligible), "visible matching profile");
  for (auto flag : {&zan::TearInWindowState::self, &zan::TearInWindowState::normal,
                    &zan::TearInWindowState::member, &zan::TearInWindowState::closing,
                    &zan::TearInWindowState::visible, &zan::TearInWindowState::off_the_record,
                    &zan::TearInWindowState::same_profile}) {
    auto bad = eligible;
    bad.*flag = !(eligible.*flag);
    Check(!zan::CanTearInto(bad), "ineligible tear-in destination");
  }
  auto in = MakeBaseInput();
  in.other_windows = {{"front", "One", {440, 50, 800, 600}, {240, 50, 200, 600}},
                      {"back", "Two", {100, 50, 1400, 800}}};
  for (double x : {240., 440., 1200.}) {
    in.cursor_screen = {x, 300};
    Check(zan::PlanWebViewDragZone(in).target_window_id == "front",
          "top sidebar and body outrank both source and background");
  }
  in.cursor_screen = {1240, 300};
  Check(zan::PlanWebViewDragZone(in).target_window_id == "back",
        "right edge is exclusive");
  in.occluded_by_other_local_window = true;
  for (double x : {110., 450., 810., 1160., 1600.}) {
    in.cursor_screen = {x, 300};
    const auto zone = zan::PlanWebViewDragZone(in);
    Check(zone.zone == zan::WebViewDragZone::kCancel &&
              zone.target_window_id.empty() && zone.target_window_title.empty(),
          "local occluder blocks sidebar, split, center, tear-in and desktop");
  }
  Check(zan::PlanDragThumbnailSize(1920, 1080) == std::pair{420, 236} &&
            zan::PlanDragThumbnailSize(600, 1200) == std::pair{140, 280} &&
            zan::PlanDragThumbnailSize(300, 300) == std::pair{280, 280},
        "wide, portrait and square pages keep aspect ratio");
  Check(zan::PlanDragThumbnailSize(0, 500) == std::pair{420, 280} &&
            zan::PlanDragThumbnailSize(100, -1) == std::pair{420, 280} &&
            zan::PlanDragThumbnailSize(std::numeric_limits<int>::max(), 1) ==
                std::pair{420, 1},
        "missing bounds and extreme aspect ratios");
  Check(zan::ValidDragThumbnailSize(420, 280) &&
            zan::ValidDragThumbnailSize(419, 279) &&
            zan::ValidDragThumbnailSize(1, 1) &&
            !zan::ValidDragThumbnailSize(0, 280) &&
            !zan::ValidDragThumbnailSize(420, -1) &&
            !zan::ValidDragThumbnailSize(0, 0) &&
            !zan::ValidDragThumbnailSize(420, 281) &&
            !zan::ValidDragThumbnailSize(421, 280),
        "size cap and empty bitmap");
  Check(!zan::DragThumbnailFits(0) && zan::DragThumbnailFits(49134) &&
            !zan::DragThumbnailFits(49135) &&
            !zan::DragThumbnailFits(std::numeric_limits<size_t>::max()),
        "64 KiB includes prefix and base64 padding");
  Check(zan::IsCurrentDragThumbnail(true, 9, 2, 9, 2) &&
            !zan::IsCurrentDragThumbnail(false, 9, 2, 9, 2) &&
            !zan::IsCurrentDragThumbnail(true, 10, 2, 9, 2) &&
            !zan::IsCurrentDragThumbnail(true, 9, 3, 9, 2),
        "reject ended, superseded and wrong-tab captures");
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

  auto a_center = zan::PlanWebViewDragDropAction(
      zan::WebViewDragZone::kWebViewCenter, 42, 7, "");
  Check(a_center.kind == zan::WebViewDragDropActionKind::kActivate &&
            a_center.source_tab_id == 42,
        "drop webview_center -> kActivate the dragged tab");
  Check(zan::PlanWebViewDragDropAction(zan::WebViewDragZone::kWebViewCenter, 42, 42, "")
                .kind == zan::WebViewDragDropActionKind::kNone,
        "drop webview_center of the active tab -> kNone (no jump)");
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

  Check(!zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kSidebar, true),
        "native drop target hidden while in sidebar");
  Check(!zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kWebViewLeft, false),
        "native drop target hidden when inactive");
  Check(zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kWebViewLeft, true),
        "native drop target shown for webview_left");
  Check(zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kWebViewRight, true),
        "native drop target shown for webview_right");
  Check(zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kWebViewCenter, true),
        "native center frame shown for webview_center");
  Check(!zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kWebViewBlocked, true),
        "native drop target hidden for webview_blocked");
  Check(!zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kOtherWindow, true),
        "native drop target hidden for other_window");
  Check(!zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kDetachNewWindow, true),
        "native drop target hidden for detach_new_window");
  Check(!zan::ShouldShowNativeDropTarget(zan::WebViewDragZone::kCancel, true),
        "native drop target hidden for cancel");
}

void TestDragCardAndTearOffBounds() {
  Check(!zan::DragCardIsLandscape(zan::WebViewDragZone::kWebViewLeft) &&
            !zan::DragCardIsLandscape(zan::WebViewDragZone::kWebViewCenter) &&
            !zan::DragCardIsLandscape(zan::WebViewDragZone::kCancel),
        "card upright over this window");
  Check(zan::DragCardIsLandscape(zan::WebViewDragZone::kDetachNewWindow) &&
            zan::DragCardIsLandscape(zan::WebViewDragZone::kOtherWindow),
        "card sideways out past the window");

  const zan::WebViewDragRect work = {0.0, 25.0, 1440.0, 875.0};
  // Room enough: top-left where the sideways card's was (cursor - 105, -70).
  auto r = zan::PlanTearOffWindowBounds({800.0, 400.0}, 600.0, 400.0, work);
  Check(r.x == 695.0 && r.y == 330.0 && r.w == 600.0 && r.h == 400.0,
        "new window opens under the card");
  // Near the right / bottom edges: pulled back whole inside the work area.
  r = zan::PlanTearOffWindowBounds({1430.0, 890.0}, 600.0, 400.0, work);
  Check(r.x == 840.0 && r.y == 500.0, "clamped to bottom-right of work area");
  // Near the top-left (menu bar): never above or left of the work area.
  r = zan::PlanTearOffWindowBounds({10.0, 0.0}, 600.0, 400.0, work);
  Check(r.x == 0.0 && r.y == 25.0, "clamped to top-left of work area");
  // Bigger than the display: shrunk to the work area.
  r = zan::PlanTearOffWindowBounds({100.0, 100.0}, 2000.0, 1200.0, work);
  Check(r.x == 0.0 && r.y == 25.0 && r.w == 1440.0 && r.h == 875.0,
        "shrunk to the work area");
  // Second display left of the primary (negative coords).
  const zan::WebViewDragRect left_work = {-1920.0, 0.0, 1920.0, 1080.0};
  r = zan::PlanTearOffWindowBounds({-5.0, 500.0}, 800.0, 600.0, left_work);
  Check(r.x == -800.0 && r.y == 430.0, "clamped on a negative-coordinate display");
  // Nothing to place on: empty (the platform's default bounds).
  Check(zan::PlanTearOffWindowBounds({1.0, 1.0}, 600.0, 400.0, {}).IsEmpty(),
        "empty work area -> no bounds");
  Check(zan::PlanTearOffWindowBounds({std::numeric_limits<double>::quiet_NaN(), 1.0},
                                     600.0, 400.0, work)
            .IsEmpty(),
        "non-finite cursor -> no bounds");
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

void TestDropTargetColorContrast() {
  auto composite = [](uint32_t fg, uint32_t bg) -> uint32_t {
    const double a = static_cast<double>((fg >> 24) & 0xFFu) / 255.0;
    auto ch = [&](int shift) -> uint32_t {
      const double f = static_cast<double>((fg >> shift) & 0xFFu);
      const double b = static_cast<double>((bg >> shift) & 0xFFu);
      return static_cast<uint32_t>(std::lround(f * a + b * (1.0 - a)));
    };
    return 0xFF000000u | (ch(16) << 16) | (ch(8) << 8) | ch(0);
  };
  auto rel_luma = [](uint32_t argb) -> double {
    auto lin = [](uint32_t v) -> double {
      const double s = static_cast<double>(v) / 255.0;
      return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin((argb >> 16) & 0xFFu) +
           0.7152 * lin((argb >> 8) & 0xFFu) +
           0.0722 * lin(argb & 0xFFu);
  };
  auto contrast = [&](uint32_t c1, uint32_t c2) -> double {
    const double l1 = rel_luma(c1);
    const double l2 = rel_luma(c2);
    return (std::max(l1, l2) + 0.05) / (std::min(l1, l2) + 0.05);
  };

  // Key named frames + full RGB gamut scan (step 15 -> 18^3 = 5,832 colors).
  const uint32_t named_frames[] = {
      0xFFEBEBEBu, 0xFF1B1B1Bu, 0xFF5A87DAu, 0xFFF6E7A1u,
      0xFF1E3A5Fu, 0xFF00D700u, 0xFF7F7F7Fu, 0xFF00FFFFu,
  };
  auto check_frame = [&](uint32_t frame) {
    const auto colors = zan::ComputeSplitDropTargetColors(frame);
    const uint32_t fill_comp = composite(colors.fill_argb, frame);
    const uint32_t border_comp = composite(colors.border_argb, frame);
    Check(fill_comp != frame, "drop target fill must differ from frame");
    Check(contrast(fill_comp, frame) >= 1.10,
          "drop target fill must have >= 1.10 contrast against frame");
    Check(contrast(border_comp, frame) >= 2.80,
          "drop target 2px border must have >= 2.80 contrast against frame");
  };
  for (uint32_t frame : named_frames) {
    check_frame(frame);
  }
  for (uint32_t r = 0; r <= 255; r += 15) {
    for (uint32_t g = 0; g <= 255; g += 15) {
      for (uint32_t b = 0; b <= 255; b += 15) {
        check_frame(0xFF000000u | (r << 16) | (g << 8) | b);
      }
    }
  }
  const auto fallback = zan::ComputeSplitDropTargetColors(std::nullopt);
  Check(((fallback.border_argb >> 24) & 0xFFu) > 0,
        "fallback drop target border is visible");
}

void TestDragCardRowHandoverBounds() {
  // Legacy caller (no row geometry): exact 246 x 211 centred on cursor, hidden in kSidebar.
  zan::DragCardRowGeometry empty{};
  Check(!zan::ShouldShowDragCard(zan::WebViewDragZone::kSidebar, empty),
        "legacy caller hides drag card in kSidebar");
  Check(zan::ShouldShowDragCard(zan::WebViewDragZone::kWebViewLeft, empty),
        "legacy caller shows drag card in kWebViewLeft");
  const auto legacy = zan::PlanDragCardPopupBounds({800.0, 400.0}, empty, 18);
  Check(legacy == zan::DragCardPopupBounds{800 - 123, 400 - 105, 246, 211},
        "legacy popup bounds unchanged");

  // Row handover: visible even while pointer is inside kSidebar when UI requests a row-handover card
  // (so a horizontally overflowing row is never clipped by the sidebar edge), with even popup dims and
  // grab-anchored row top-left matching cursor - (grab_x, grab_y) to 0pt.
  zan::DragCardRowGeometry row{244.0, 36.0, 40.0, 18.0};
  Check(zan::ShouldShowDragCard(zan::WebViewDragZone::kSidebar, row),
        "row-handover drag card shows while pointer is inside kSidebar so overflowing row is never clipped");
  Check(zan::ShouldShowDragCard(zan::WebViewDragZone::kWebViewCenter, row),
        "drag card shows once pointer leaves sidebar into kWebViewCenter");
  const auto b = zan::PlanDragCardPopupBounds({250.0, 200.0}, row, 18);
  Check((b.w % 2) == 0 && (b.h % 2) == 0, "handover popup has even width and height");
  Check(b.x + b.w / 2 == 250 && b.y + b.h / 2 == 200, "handover popup centred on cursor");
  // Row top-left in screen coords: popup_origin + popup_center + (row_w/2 - grab_x) - row_w/2 = cursor - grab.
  const double screen_row_x = b.x + b.w / 2.0 + (row.row_w / 2.0 - row.grab_x) - row.row_w / 2.0;
  const double screen_row_y = b.y + b.h / 2.0 + (row.row_h / 2.0 - row.grab_y) - row.row_h / 2.0;
  Check(std::abs(screen_row_x - (250.0 - 40.0)) < 1e-6 &&
            std::abs(screen_row_y - (200.0 - 18.0)) < 1e-6,
        "grab-anchored row aligns to 0pt with sidebar ghost");
  Check(screen_row_x >= b.x + 18.0 && screen_row_x + row.row_w <= b.x + b.w - 18.0 &&
            screen_row_y >= b.y + 18.0 && screen_row_y + row.row_h <= b.y + b.h - 18.0,
        "row fits inside popup with full 18pt shadow room");
}

}  // namespace

int main() {
  TestZoneStrings();
  TestSidebarAndWebViewEdgeHotzones();
  TestEdgeHysteresis();
  TestRightSideSidebarAndCompactMode();
  TestWebViewBlockedAndSplitPolicyIntegration();
  TestMultiMonitorNegativeCoords();
  TestOtherWindowsAndTearOffDeadZone();
  TestTearInAndThumbnails();
  TestDropActionAndOverlayVisibility();
  TestNonFiniteCoordinates();
  TestDragCardAndTearOffBounds();
  TestDropTargetColorContrast();
  TestDragCardRowHandoverBounds();
  std::cout << "WEBVIEW_DRAG_POLICY_TESTS_OK: " << g_checks
            << " checks passed\n";
  return 0;
}
