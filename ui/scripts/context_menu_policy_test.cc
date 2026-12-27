// Offline C++20 unit test for the Invar page context menu policy
// (`zan_context_menu_policy.h`): built-in glyph map, separator collapsing,
// mnemonic stripping, index-path resolution, the host copy of page_menu_key,
// modifier -> ui::EF_* flags and the work-area placement mirroring
// page_menu.pion's page_menu_place.
// Evidence tier: Mock host (ids from Real Chromium 160 chrome_command_ids.h).

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_context_menu_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "CONTEXT_MENU_POLICY_FAIL: " << what << '\n';
    std::exit(1);
  }
}

bool Near(double a, double b) {
  return std::fabs(a - b) < 1e-9;
}

using Kind = zan::PageMenuRowKind;

struct TestNode {
  struct Row {
    Kind kind = Kind::kCommand;
    bool enabled = true;
    std::unique_ptr<TestNode> sub;
  };
  std::vector<Row> rows;
};

TestNode::Row R(Kind kind, bool enabled = true) {
  TestNode::Row row;
  row.kind = kind;
  row.enabled = enabled;
  return row;
}

template <typename... Rows>
TestNode::Row Sub(bool enabled, Rows... rows) {
  TestNode::Row row = R(Kind::kSubmenu, enabled);
  row.sub = std::make_unique<TestNode>();
  (row.sub->rows.push_back(std::move(rows)), ...);
  return row;
}

void TestItemTypes() {
  Check(zan::PageMenuRowKindForItemType(0) == Kind::kCommand, "COMMAND");
  Check(zan::PageMenuRowKindForItemType(1) == Kind::kCheck, "CHECK");
  Check(zan::PageMenuRowKindForItemType(2) == Kind::kRadio, "RADIO");
  Check(zan::PageMenuRowKindForItemType(3) == Kind::kSeparator, "SEPARATOR");
  Check(!zan::PageMenuRowKindForItemType(4), "BUTTON_ITEM is not drawn");
  Check(zan::PageMenuRowKindForItemType(5) == Kind::kSubmenu, "SUBMENU");
  Check(zan::PageMenuRowKindForItemType(6) == Kind::kSubmenu, "ACTIONABLE");
  Check(zan::PageMenuRowKindForItemType(7) == Kind::kCommand, "HIGHLIGHTED");
  Check(zan::PageMenuRowKindForItemType(8) == Kind::kTitle, "TITLE");
  Check(!zan::PageMenuRowKindForItemType(9), "out of range");
  Check(!zan::PageMenuRowKindForItemType(-1), "negative");
}

void TestGlyphs() {
  Check(zan::GlyphForContextMenuCommand(33000) == "arrow-left", "Back");
  Check(zan::GlyphForContextMenuCommand(33001) == "arrow-right", "Forward");
  Check(zan::GlyphForContextMenuCommand(33002) == "refresh", "Reload");
  Check(zan::GlyphForContextMenuCommand(35004) == "download", "Save as");
  Check(zan::GlyphForContextMenuCommand(35003) == "file-text", "Print");
  Check(zan::GlyphForContextMenuCommand(35002) == "file-code", "View source");
  Check(zan::GlyphForContextMenuCommand(50162) == "code", "Inspect");
  Check(zan::GlyphForContextMenuCommand(50100) == "plus", "Open link tab");
  Check(zan::GlyphForContextMenuCommand(50101) == "external-link", "window");
  Check(zan::GlyphForContextMenuCommand(50102) == "eye-off", "incognito");
  Check(zan::GlyphForContextMenuCommand(50110) == "eye", "Peek");
  Check(zan::GlyphForContextMenuCommand(50103) == "download", "Save link as");
  Check(zan::GlyphForContextMenuCommand(50104) == "link", "Copy link");
  Check(zan::GlyphForContextMenuCommand(49000).empty(), "extension id");
}

void TestSeparators() {
  const std::vector<Kind> kinds = {Kind::kSeparator, Kind::kCommand,
                                   Kind::kSeparator, Kind::kSeparator,
                                   Kind::kSubmenu,   Kind::kSeparator};
  const std::vector<bool> keep = zan::KeepAfterSeparatorCollapse(kinds);
  const std::vector<bool> want = {false, true, true, false, true, false};
  Check(keep == want, "leading/duplicate/trailing separators collapse");
  Check(zan::KeepAfterSeparatorCollapse({Kind::kSeparator}) ==
            std::vector<bool>{false},
        "a lone separator goes");
  Check(zan::KeepAfterSeparatorCollapse({}).empty(), "empty menu");
  Check(zan::StripMenuMnemonics(u"&Back") == u"Back", "mnemonic");
  Check(zan::StripMenuMnemonics(u"Save && Close") == u"Save & Close",
        "escaped ampersand");
  Check(zan::StripMenuMnemonics(u"Trail&") == u"Trail", "trailing ampersand");
}

void TestPaths() {
  TestNode root;
  root.rows.push_back(R(Kind::kCommand));
  root.rows.push_back(R(Kind::kSeparator, false));
  root.rows.push_back(
      Sub(true, R(Kind::kCommand), Sub(true, R(Kind::kCheck))));
  root.rows.push_back(Sub(/*enabled=*/false, R(Kind::kCommand)));
  root.rows.push_back(Sub(true));

  Check(zan::PageMenuOpenDepth(root, {}) == 1, "first level always open");
  Check(zan::PageMenuOpenDepth(root, {2}) == 1, "lit submenu row, not open");
  Check(zan::PageMenuOpenDepth(root, {2, -1}) == 2, "submenu open, none lit");
  Check(zan::PageMenuOpenDepth(root, {2, 1, 0}) == 3, "two levels deep");
  Check(zan::PageMenuOpenDepth(root, {0, 0}) == 1, "command has no level");
  Check(zan::PageMenuOpenDepth(root, {3, 0}) == 1, "disabled submenu stays");
  Check(zan::PageMenuOpenDepth(root, {4, -1}) == 1, "empty submenu stays");
  Check(zan::PageMenuOpenDepth(root, {9, 0}) == 1, "out of range");
  Check(zan::PageMenuOpenDepth(TestNode(), {0}) == 0, "no rows, no level");

  size_t row = 99;
  const TestNode* node = zan::PageMenuActivationNode(root, {2, 1, 0}, &row);
  Check(node && node == root.rows[2].sub->rows[1].sub.get() && row == 0,
        "activation resolves through submenus");
  Check(!zan::PageMenuActivationNode(root, {1}, &row), "separator");
  Check(!zan::PageMenuActivationNode(root, {2}, &row), "submenu row");
  Check(!zan::PageMenuActivationNode(root, {3, 0}, &row), "disabled parent");
  Check(!zan::PageMenuActivationNode(root, {-1}, &row), "nothing lit");
  Check(!zan::PageMenuActivationNode(root, {}, &row), "empty path");
  node = zan::PageMenuActivationNode(root, {0}, &row);
  Check(node == &root && row == 0, "root command");
}

void TestPlacement() {
  const zan::PageMenuRect work{0, 0, 1000, 800};
  // Room right/below: the card's corner sits on the click.
  zan::PageMenuRect r = zan::PlaceRootPageMenu(100, 100, 236, 300, work);
  Check(Near(r.x, 92) && Near(r.y, 92), "root right/below click");
  // Near the right edge: the card ends on the click.
  r = zan::PlaceRootPageMenu(900, 100, 236, 300, work);
  Check(Near(r.x + r.w - 8, 900), "root flips left");
  // Near the bottom: the card's bottom on the click.
  r = zan::PlaceRootPageMenu(100, 700, 236, 300, work);
  Check(Near(r.y + r.h - 8, 700), "root flips up");
  // Taller than the space either way: held inside the work area.
  r = zan::PlaceRootPageMenu(100, 400, 236, 790, work);
  Check(r.y >= 0 && r.y + r.h <= 800, "root held in work area");
  // Offset work area (taskbar left/top, second display).
  r = zan::PlaceRootPageMenu(-1500, 50, 236, 300, {-1920, 40, 1920, 1000});
  Check(Near(r.x, -1508) && Near(r.y, 42), "root on a secondary display");
  // Right edge of a display left of the primary: the flip edge is negative
  // and still flips (no -1 sentinel, as page_menu_place's optional flip_x).
  r = zan::PlaceRootPageMenu(-50, 100, 236, 300, {-1920, 0, 1920, 1080});
  Check(Near(r.x + r.w - 8, -50), "root flips left at a negative edge");
  r = zan::PlaceSubPageMenu({-300, 100, 236, 300}, {16, 60, 204, 30}, 236, 200,
                            {-1920, 0, 1920, 1080});
  Check(Near(r.x + r.w - 8, -300 + 16 - 8 + 4), "submenu flips at a negative edge");
  // No flip edge: the anchor itself.
  r = zan::PlacePageMenu(900, 10, 200, 50, work);
  Check(Near(r.x, 700), "absent flip_x flips round the anchor");

  // Submenu: card overlaps the parent card by 4, first row on parent row.
  const zan::PageMenuRect parent{100, 100, 236, 300};
  const zan::PageMenuRect row{16, 60, 204, 30};
  r = zan::PlaceSubPageMenu(parent, row, 236, 200, work);
  const double parent_card_right = parent.x + row.x + row.w + 8;
  Check(Near(r.x + 8, parent_card_right - 4), "submenu overlaps by 4");
  Check(Near(r.y + 8 + 8, parent.y + row.y), "submenu first row aligned");
  // Not enough room right: flips to the parent's left, same overlap.
  const zan::PageMenuRect right_parent{700, 100, 236, 300};
  r = zan::PlaceSubPageMenu(right_parent, row, 236, 200, work);
  const double parent_card_left = right_parent.x + row.x - 8;
  Check(Near(r.x + r.w - 8, parent_card_left + 4), "submenu flips left");
  // Not enough room below: its bottom lines up with the row's bottom.
  const zan::PageMenuRect low_parent{100, 500, 236, 300};
  r = zan::PlaceSubPageMenu(low_parent, row, 236, 400, work);
  Check(Near(r.y + r.h - 16, low_parent.y + row.y + row.h), "submenu flips up");

  const zan::PageMenuRect sub = zan::PageMenuSubRect(parent, {324, 144, 236, 200});
  Check(Near(sub.x, 232) && Near(sub.y, 52) && Near(sub.w, 220) &&
            Near(sub.h, 184),
        "subRect is the sub card in the parent window");
}

void TestPageMenuPivot() {
  using zan::PageMenuPivot;
  using zan::PageMenuPoint;
  using zan::PageMenuRect;
  const PageMenuRect work{0, 0, 1000, 800};
  auto root = [&](double x, double y, double w = 236, double h = 300) {
    return PageMenuPivot(x, y, zan::PlaceRootPageMenu(x, y, w, h, work));
  };
  Check(root(100, 100) == PageMenuPoint{0, 0}, "root opens down and right");
  Check(root(100, 700) == PageMenuPoint{0, 1}, "root flips up");
  Check(root(900, 100) == PageMenuPoint{1, 0}, "root flips left");
  Check(root(900, 700) == PageMenuPoint{1, 1}, "root flips on both axes");
  Check(root(800, 100).x == 1 && root(800, 100, 200).x == 0,
        "measuring a narrower window changes the estimated pivot");
  Check(root(408, 308, 816, 616) == PageMenuPoint{0.5, 0.5},
        "clamped on both axes, excluding shadow padding");
  Check(root(208, 100, 816, 300) == PageMenuPoint{0.25, 0},
        "horizontal clamp preserves click fraction");
  Check(root(100, 458, 236, 616) == PageMenuPoint{0, 0.75},
        "vertical clamp preserves click fraction");
  Check(PageMenuPivot(-50, -100, {-278, -392, 236, 300}) ==
            PageMenuPoint{1, 1},
        "negative screen coordinates");
  Check(PageMenuPivot(0, 400, {0, 0, 236, 300}) == PageMenuPoint{0, 1},
        "anchors outside the card clamp to the nearest corner");

  const PageMenuRect row{16, 60, 204, 30};
  auto sub = [&](double x, double y, double h = 200) {
    const PageMenuRect parent{x, y, 236, 300};
    const auto win = zan::PlaceSubPageMenu(parent, row, 236, h, work);
    const auto a = zan::PageMenuSubAnchor(parent, row, win);
    return PageMenuPivot(a.x, a.y, win);
  };
  Check(sub(100, 100) == PageMenuPoint{0, 23.0 / 184}, "submenu right");
  Check(sub(700, 100) == PageMenuPoint{1, 23.0 / 184}, "submenu left");
  Check(sub(100, 500, 400) == PageMenuPoint{0, 1}, "submenu up");
  Check(sub(700, 500, 400) == PageMenuPoint{1, 1}, "submenu up and left");
  Check(sub(100, 300, 700) == PageMenuPoint{0, 367.0 / 684},
        "clamped submenu unfolds from the parent row center");

  const double nan = std::numeric_limits<double>::quiet_NaN();
  Check(PageMenuPivot(50, 50, {0, 0, 16, 10}) == PageMenuPoint{},
        "zero and negative card sizes fall back to zero");
  Check(PageMenuPivot(nan, 100, {0, 0, 236, 200}) == PageMenuPoint{0, 0.5},
        "NaN anchor affects only its own axis");
  Check(PageMenuPivot(100, 100, {nan, 0, 236, nan}) == PageMenuPoint{},
        "non-finite geometry never reaches the snapshot");
}

void TestKeys() {
  using zan::PageMenuKey;
  using zan::PageMenuKeyAct;
  // 0 cmd, 1 sep, 2 disabled cmd, 3 sub(cmd, sep, cmd), 4 empty sub, 5 title.
  TestNode root;
  root.rows.push_back(R(Kind::kCommand));
  root.rows.push_back(R(Kind::kSeparator, false));
  root.rows.push_back(R(Kind::kCommand, false));
  root.rows.push_back(Sub(true, R(Kind::kCommand), R(Kind::kSeparator, false),
                          R(Kind::kCommand)));
  root.rows.push_back(Sub(true));
  root.rows.push_back(R(Kind::kTitle));
  Check(!zan::PageMenuSelectable(root.rows[4]), "empty submenu not selectable");

  std::vector<int> path;
  Check(zan::PageMenuApplyKey(root, path, PageMenuKey::kDown) ==
                PageMenuKeyAct::kStay &&
            path == std::vector<int>{0},
        "down from nothing lights the first row");
  zan::PageMenuApplyKey(root, path, PageMenuKey::kDown);
  Check(path == std::vector<int>{3}, "down skips separator and disabled");
  zan::PageMenuApplyKey(root, path, PageMenuKey::kDown);
  Check(path == std::vector<int>{0}, "down skips empty submenu, title; wraps");
  path = {};
  zan::PageMenuApplyKey(root, path, PageMenuKey::kUp);
  Check(path == std::vector<int>{3}, "up from nothing lights the last row");
  zan::PageMenuApplyKey(root, path, PageMenuKey::kRight);
  Check(path == (std::vector<int>{3, 0}), "right opens on the first row");
  zan::PageMenuApplyKey(root, path, PageMenuKey::kUp);
  Check(path == (std::vector<int>{3, 2}), "up wraps in the submenu");
  Check(zan::PageMenuApplyKey(root, path, PageMenuKey::kEnter) ==
            PageMenuKeyAct::kActivate,
        "enter activates the submenu command");
  zan::PageMenuApplyKey(root, path, PageMenuKey::kLeft);
  Check(path == std::vector<int>{3}, "left closes the submenu");
  path = {3};
  Check(zan::PageMenuApplyKey(root, path, PageMenuKey::kEnter) ==
                PageMenuKeyAct::kStay &&
            path == (std::vector<int>{3, 0}),
        "enter on a submenu opens it");
  Check(zan::PageMenuApplyKey(root, path, PageMenuKey::kEscape) ==
                PageMenuKeyAct::kStay &&
            path == std::vector<int>{3},
        "escape closes the deepest submenu");
  Check(zan::PageMenuApplyKey(root, path, PageMenuKey::kEscape) ==
            PageMenuKeyAct::kCancel,
        "escape on the first level cancels");
  path = {2};
  Check(zan::PageMenuApplyKey(root, path, PageMenuKey::kEnter) ==
            PageMenuKeyAct::kStay,
        "enter on a disabled row does nothing");
  path = {0};
  Check(zan::PageMenuApplyKey(root, path, PageMenuKey::kLeft) ==
                PageMenuKeyAct::kStay &&
            path == std::vector<int>{0},
        "left on the first level stays");
  size_t row = 0;
  Check(!zan::PageMenuActivationNode(root, {4}, &row), "empty submenu");
  Check(zan::PageMenuOpenDepth(root, {3, -1, 7}) == 2, "depth ignores tail");

  Check(zan::PageMenuModsToEventFlags(0) == 0, "no modifiers");
  Check(zan::PageMenuModsToEventFlags(1) == (1 << 1), "shift");
  Check(zan::PageMenuModsToEventFlags(2) == (1 << 2), "ctrl");
  Check(zan::PageMenuModsToEventFlags(4) == (1 << 3), "alt");
  Check(zan::PageMenuModsToEventFlags(8) == (1 << 4), "cmd");
  Check(zan::PageMenuModsToEventFlags(15) == 30, "all four");
}

struct FakeModel {
  std::vector<int> ids;
  std::vector<bool> visible;
  std::vector<bool> enabled;
  size_t GetItemCount() const { return ids.size(); }
  int GetCommandIdAt(size_t i) const { return ids.at(i); }
  bool IsVisibleAt(size_t i) const { return visible.at(i); }
  bool IsEnabledAt(size_t i) const { return enabled.at(i); }
};

void TestDeferredActivationAndHooks() {
  FakeModel m{{100, 200, 300}, {true, true, true}, {true, true, true}};
  Check(zan::PageMenuTargetStillValid(m, 1, 200), "chosen item still there");
  // Item 100 removed before the deferred activation: index 1 is now 300.
  FakeModel shifted{{200, 300}, {true, true}, {true, true}};
  Check(!zan::PageMenuTargetStillValid(shifted, 1, 200), "index moved on");
  Check(!zan::PageMenuTargetStillValid(shifted, 5, 200), "index past the end");
  FakeModel hidden{{100, 200}, {true, false}, {true, true}};
  Check(!zan::PageMenuTargetStillValid(hidden, 1, 200), "item hidden since");
  FakeModel disabled{{100, 200}, {true, true}, {true, false}};
  Check(!zan::PageMenuTargetStillValid(disabled, 1, 200), "item disabled since");

  Check(zan::PageMenuHookTakesKey(false, false, false), "plain key taken");
  Check(zan::PageMenuHookTakesKey(false, false, true), "plain Enter taken");
  Check(zan::PageMenuHookTakesKey(false, true, true), "modifier+Enter taken");
  Check(!zan::PageMenuHookTakesKey(false, true, false), "Ctrl+L/Ctrl+Down pass");
  Check(!zan::PageMenuHookTakesKey(true, false, false), "a modifier alone passes");
  Check(!zan::PageMenuHookTakesKey(true, true, false), "Shift with Ctrl held passes");

  using Act = zan::PageMenuOutsideMouseAction;
  Check(zan::PageMenuOutsideMouseActionForMsg(0x0204) ==
            Act::kCancelAndPassThrough,
        "WM_RBUTTONDOWN cancels and passes through");
  Check(zan::PageMenuOutsideMouseActionForMsg(0x0206) ==
            Act::kCancelAndPassThrough,
        "WM_RBUTTONDBLCLK cancels and passes through");
  Check(zan::PageMenuOutsideMouseActionForMsg(0x00A4) ==
            Act::kCancelAndPassThrough,
        "WM_NCRBUTTONDOWN cancels and passes through");
  Check(zan::PageMenuOutsideMouseActionForMsg(0x00A6) ==
            Act::kCancelAndPassThrough,
        "WM_NCRBUTTONDBLCLK cancels and passes through");
  for (uint32_t eat_msg : {0x0201u, 0x0207u, 0x020Bu, 0x00A1u, 0x00A7u,
                           0x020Au, 0x020Eu}) {
    Check(zan::PageMenuOutsideMouseActionForMsg(eat_msg) == Act::kCancelAndEat,
          "non-right press or wheel outside cancels and eats");
  }
  for (uint32_t pass_msg :
       {0x0200u, 0x0202u, 0x0205u, 0x0208u, 0x020Cu, 0x00A2u, 0x00A5u,
        0x00A8u, 0x0000u, 0xFFFFu}) {
    Check(zan::PageMenuOutsideMouseActionForMsg(pass_msg) == Act::kPassThrough,
          "move, button-up, or unrelated msg passes through");
  }
}

void TestCardHitTest() {
  const zan::PageMenuRect win{100, 200, 236, 300};
  const zan::PageMenuRect card = zan::PageMenuCardRectInScreen(win);
  Check(Near(card.x, 108) && Near(card.y, 208) && Near(card.w, 220) &&
            Near(card.h, 284),
        "card rect insets window bounds by kPageMenuShadowPad");
  // Inside card and on inclusive top-left / last-pixel bottom-right edges.
  Check(zan::PageMenuPointInCard(win, 200, 350), "center inside card");
  Check(zan::PageMenuPointInCard(win, 108, 208), "top-left card edge inside");
  Check(zan::PageMenuPointInCard(win, 327.9, 491.9),
        "bottom-right inside card");
  // Transparent shadow padding on all four sides counts as outside.
  Check(!zan::PageMenuPointInCard(win, 100, 300), "left shadow pad outside");
  Check(!zan::PageMenuPointInCard(win, 107.9, 300),
        "just left of card outside");
  Check(!zan::PageMenuPointInCard(win, 328, 300), "right card boundary outside");
  Check(!zan::PageMenuPointInCard(win, 335, 300), "right shadow pad outside");
  Check(!zan::PageMenuPointInCard(win, 200, 200), "top shadow pad outside");
  Check(!zan::PageMenuPointInCard(win, 200, 207.9), "just above card outside");
  Check(!zan::PageMenuPointInCard(win, 200, 492),
        "bottom card boundary outside");
  Check(!zan::PageMenuPointInCard(win, 200, 499), "bottom shadow pad outside");
  // Negative secondary-display coordinates.
  const zan::PageMenuRect neg{-500, -400, 236, 300};
  Check(zan::PageMenuPointInCard(neg, -492, -392),
        "secondary display top-left inside");
  Check(!zan::PageMenuPointInCard(neg, -493, -392),
        "secondary display shadow pad outside");
  // Tiny / degenerate windows clamp card dimensions to 0 and contain no point.
  const zan::PageMenuRect tiny{50, 50, 10, 12};
  const zan::PageMenuRect tiny_card = zan::PageMenuCardRectInScreen(tiny);
  Check(Near(tiny_card.w, 0) && Near(tiny_card.h, 0),
        "tiny window clamps card size to zero");
  Check(!zan::PageMenuPointInCard(tiny, 58, 58), "tiny window contains nothing");
  const zan::PageMenuRect exact_pad{50, 50, 16, 16};
  Check(!zan::PageMenuPointInCard(exact_pad, 58, 58),
        "exact 2*shadow_pad window has empty card");
}

void TestEstimates() {
  const std::vector<Kind> kinds = {Kind::kCommand, Kind::kSeparator,
                                   Kind::kCommand};
  // 8 shadow + 8 pad + 30 + 1 + 7 + 1 + 30 + 8 pad + 8 shadow.
  Check(Near(zan::EstimatePageMenuHeight(kinds), 101), "height estimate");
  Check(Near(zan::PageMenuRowTop(kinds, 2), 8 + 8 + 30 + 1 + 7 + 1),
        "row top");
  Check(Near(zan::EstimatePageMenuWidth(3, 0, false, false), 236),
        "width clamps to the card minimum");
  Check(Near(zan::EstimatePageMenuWidth(200, 10, true, true), 396),
        "width clamps to the card maximum");
}

}  // namespace

void TestNextRowBounds() {
  TestNode node;
  node.rows.push_back(R(Kind::kCommand));
  node.rows.push_back(R(Kind::kSeparator));
  node.rows.push_back(R(Kind::kCommand));
  Check(zan::PageMenuNextRow(node, -10, 1) == 0, "from -10 down: first row");
  Check(zan::PageMenuNextRow(node, -10, -1) == 2, "from -10 up: last row");
  Check(zan::PageMenuNextRow(node, INT_MAX, 1) == 0, "from INT_MAX down");
  Check(zan::PageMenuNextRow(node, INT_MAX, -1) == 2, "from INT_MAX up");
}

void TestWarmPoolStateMachine() {
  using Acq = zan::PageMenuWarmAcquireResult;
  using Park = zan::PageMenuWarmParkResult;

  zan::PageMenuWarmPoolState pool;
  uint64_t slot = 999;
  Check(!pool.has_slot(), "pool starts empty");
  Check(pool.TryAcquire(0x1000, true, &slot) == Acq::kMiss && slot == 0,
        "empty pool misses");

  // Park on normal close and immediately reuse on consecutive right-click.
  uint64_t evicted = 999;
  Check(pool.TryPark(101, 0x1000, /*parent_alive=*/true,
                     /*teardown_now=*/false, /*surface_healthy=*/true,
                     /*now_ms=*/1000, &evicted) == Park::kParked &&
            evicted == 0 && pool.has_slot() && pool.slot_id() == 101,
        "normal close parks Level 0");
  Check(pool.TryAcquire(0x1000, /*parent_alive=*/true, &slot) ==
                Acq::kReuseSameParent &&
            slot == 101 && !pool.has_slot(),
        "consecutive right-click on same parent reuses warm slot immediately");

  // Different parent evicts the cached slot and misses (single-slot cap <= 1).
  Check(pool.TryPark(101, 0x1000, true, false, true, 2000, &evicted) ==
            Park::kParked,
        "re-park on parent 0x1000");
  Check(pool.TryAcquire(0x2000, true, &slot) ==
                Acq::kEvictDifferentParentAndMiss &&
            slot == 101 && !pool.has_slot(),
        "different parent evicts old slot and misses");

  // Re-entrant / interleaved close: parking a second slot replaces and evicts
  // the first so process-wide warm count never exceeds 1.
  Check(pool.TryPark(101, 0x1000, true, false, true, 3000, &evicted) ==
            Park::kParked,
        "menu 1 parks slot 101");
  Check(pool.TryPark(202, 0x1000, true, false, true, 3050, &evicted) ==
                Park::kReplacedAndParked &&
            evicted == 101 && pool.slot_id() == 202,
        "menu 2 parking replaces slot 101 without leaking");

  // teardown_now, dead parent, or unhealthy surface never park.
  Check(pool.TryPark(303, 0x1000, true, /*teardown_now=*/true, true, 3100,
                     &evicted) == Park::kRejectedDestroy &&
            pool.slot_id() == 202,
        "teardown_now never parks");
  Check(pool.TryPark(303, 0x1000, /*parent_alive=*/false, false, true, 3100,
                     &evicted) == Park::kRejectedDestroy,
        "dead parent never parks");
  Check(pool.TryPark(303, 0x1000, true, false, /*surface_healthy=*/false, 3100,
                     &evicted) == Park::kRejectedDestroy,
        "unhealthy surface never parks");

  // Parent destruction evicts only matching parent.
  Check(!pool.OnParentDestroyed(0x9999, &evicted) && pool.has_slot(),
        "unrelated parent destruction keeps slot");
  Check(pool.OnParentDestroyed(0x1000, &evicted) && evicted == 202 &&
            !pool.has_slot(),
        "matching parent destruction immediately clears slot");

  // External surface-pool pressure ReclaimOne().
  Check(!pool.ReclaimOne(&evicted), "ReclaimOne on empty pool returns false");
  Check(pool.TryPark(505, 0x1000, true, false, true, 9000, &evicted) ==
            Park::kParked,
        "park slot 505");
  Check(pool.ReclaimOne(&evicted) && evicted == 505 && !pool.has_slot(),
        "ReclaimOne destroys warm slot under pressure");

  // Loader-bound warm slot: switching between Remote GPU and legacy loaders
  // evicts the incompatible warm surface and misses cleanly.
  constexpr uintptr_t kRemoteLoader = 0xAA01;
  constexpr uintptr_t kLegacyLoader = 0xBB02;
  Check(pool.TryPark(606, 0x1000, true, false, true, 10000, &evicted,
                     kRemoteLoader) == Park::kParked &&
            pool.loader_key() == kRemoteLoader,
        "park remote-owned Level 0");
  Check(pool.TryAcquire(0x1000, true, &slot, kRemoteLoader) ==
                Acq::kReuseSameParent &&
            slot == 606 && !pool.has_slot(),
        "same parent + same remote loader reuses warm slot");
  Check(pool.TryPark(606, 0x1000, true, false, true, 11000, &evicted,
                     kRemoteLoader) == Park::kParked,
        "re-park remote-owned Level 0");
  Check(!pool.ReclaimForLoader(kLegacyLoader, &evicted) && pool.has_slot() &&
            evicted == 0,
        "ReclaimForLoader ignores slot owned by a different loader");
  Check(pool.TryAcquire(0x1000, true, &slot, kLegacyLoader) ==
                Acq::kEvictLoaderMismatchAndMiss &&
            slot == 606 && !pool.has_slot(),
        "loader mismatch on same parent evicts warm slot and misses");
  Check(pool.TryPark(707, 0x1000, true, false, true, 12000, &evicted,
                     kRemoteLoader) == Park::kParked,
        "park remote-owned Level 0 for loader-scoped reclaim");
  Check(pool.ReclaimForLoader(kRemoteLoader, &evicted) && evicted == 707 &&
            !pool.has_slot() && pool.loader_key() == 0,
        "ReclaimForLoader reclaims matching remote slot");

  // Remote loader skips legacy VSync pump and synchronous present_now path.
  Check(!zan::ShouldUsePageMenuLegacyVsyncPump(/*is_remote_loader=*/true),
        "remote loader does not use legacy VSync pump");
  Check(zan::ShouldUsePageMenuLegacyVsyncPump(/*is_remote_loader=*/false),
        "legacy loader keeps VSync pump");
  Check(!zan::ShouldUsePageMenuLegacyPresent(/*is_remote_loader=*/true),
        "remote loader uses PrepareRemoteLayer instead of legacy present_now");
  Check(zan::ShouldUsePageMenuLegacyPresent(/*is_remote_loader=*/false),
        "legacy loader keeps synchronous present_now");
}

void TestPresentNowAndStaleInvoke() {
  using Dec = zan::PageMenuPresentDecision;

  // Stale callback safety after close/park (owner cleared -> zero UAF).
  Check(!zan::PageMenuShouldDispatchInvoke(/*has_active_owner=*/false,
                                           /*owner_open=*/true),
        "cleared slot owner drops stale invoke");
  Check(!zan::PageMenuShouldDispatchInvoke(/*has_active_owner=*/true,
                                           /*owner_open=*/false),
        "closed menu drops stale invoke");
  Check(zan::PageMenuShouldDispatchInvoke(/*has_active_owner=*/true,
                                          /*owner_open=*/true),
        "active open owner dispatches invoke");

  // Synchronous present_now decisions & fail-open fallback.
  zan::PageMenuPresentInput in;
  in.loader_ready = true;
  in.has_present_now = true;
  in.surface_id = 7;
  in.in_present_now = false;
  in.widget_open = true;
  in.bounds_changed = true;
  Check(zan::DecidePageMenuPresent(in) == Dec::kPresentNow,
        "ready surface uses synchronous present_now");
  Check(!zan::PageMenuNeedsKickAfterPresent(Dec::kPresentNow, true),
        "successful present_now needs no VSync kick");
  Check(zan::PageMenuNeedsKickAfterPresent(Dec::kPresentNow, false),
        "present_now returning 0 fails open to KickAll");

  // Reentrancy guard inside present_now defers instead of re-entering.
  in.in_present_now = true;
  Check(zan::DecidePageMenuPresent(in) == Dec::kDeferAfterPresentNow,
        "reentrant pageMenuMeasured during present_now defers");
  Check(!zan::PageMenuNeedsKickAfterPresent(Dec::kDeferAfterPresentNow, false),
        "deferred measure lets outer Show handle present/kick");
  in.in_present_now = false;

  // Missing present_now symbol or invalid surface falls back to KickAll.
  in.has_present_now = false;
  Check(zan::DecidePageMenuPresent(in) == Dec::kFallbackKick,
        "missing present_now falls back to KickAll");
  Check(zan::PageMenuNeedsKickAfterPresent(Dec::kFallbackKick, false),
        "fallback decision triggers KickAll");
  in.has_present_now = true;
  in.surface_id = 0;
  Check(zan::DecidePageMenuPresent(in) == Dec::kFallbackKick,
        "non-positive surface_id falls back to KickAll");

  // Closed menu or unchanged bounds skips present_now.
  in.surface_id = 7;
  in.bounds_changed = false;
  Check(zan::DecidePageMenuPresent(in) == Dec::kSkip,
        "unchanged bounds skips present_now");
  in.bounds_changed = true;
  in.widget_open = false;
  Check(zan::DecidePageMenuPresent(in) == Dec::kSkip,
        "closed menu skips present_now");

  // Second present_now after synchronous pageMenuMeasured must fail open to
  // KickAll() if the second present fails, even if the first succeeded.
  Check(!zan::PageMenuPresentedAfterMeasure(/*first_presented=*/true,
                                            /*needs_second=*/true,
                                            /*second_presented=*/false),
        "failed second present_now after measure fails open to KickAll");
  Check(zan::PageMenuPresentedAfterMeasure(/*first_presented=*/true,
                                           /*needs_second=*/true,
                                           /*second_presented=*/true),
        "succeeded second present_now needs no KickAll");
  Check(zan::PageMenuPresentedAfterMeasure(/*first_presented=*/true,
                                           /*needs_second=*/false,
                                           /*second_presented=*/false),
        "no second present needed preserves first success");
  Check(!zan::PageMenuPresentedAfterMeasure(/*first_presented=*/false,
                                            /*needs_second=*/false,
                                            /*second_presented=*/false),
        "no second present needed preserves first failure");

  // Process-wide monotonic epoch prevents cross-menu epoch collisions on warm
  // surface reuse and wraps safely from INT_MAX back to 1.
  int epoch_counter = 0;
  const int e1 = zan::NextPageMenuEpoch(epoch_counter);
  const int e2 = zan::NextPageMenuEpoch(epoch_counter);
  const int e3 = zan::NextPageMenuEpoch(epoch_counter);
  Check(e1 == 1 && e2 == 2 && e3 == 3,
        "monotonic epoch increments across menus");
  int max_counter = INT_MAX;
  Check(zan::NextPageMenuEpoch(max_counter) == 1 && max_counter == 1,
        "epoch wraps safely from INT_MAX to 1");
  int neg_counter = -5;
  Check(zan::NextPageMenuEpoch(neg_counter) == 1 && neg_counter == 1,
        "non-positive epoch counter resets to 1");

  // Windows 0-VBlank atomic reveal policy: requires BOTH clear_visual and
  // present_now_ex AND a guaranteed-clean visual (fresh Level 0 or cleared on
  // warm park). Never skips ScopedMenuCloak when visual_is_clean is false or
  // either symbol is absent (0.4.12 backward compatibility).
  Check(zan::ShouldUsePageMenuZeroVblank({
            .visual_is_clean = true,
            .has_clear_visual = true,
            .has_present_now_ex = true,
        }),
        "0-VBlank enabled when visual is clean and both symbols exported");
  Check(!zan::ShouldUsePageMenuZeroVblank({
            .visual_is_clean = false,
            .has_clear_visual = true,
            .has_present_now_ex = true,
        }),
        "0-VBlank disabled when visual was not cleared (never skip cloak)");
  Check(!zan::ShouldUsePageMenuZeroVblank({
            .visual_is_clean = true,
            .has_clear_visual = false,
            .has_present_now_ex = true,
        }),
        "0-VBlank disabled when clear_visual symbol is missing");
  Check(!zan::ShouldUsePageMenuZeroVblank({
            .visual_is_clean = true,
            .has_clear_visual = true,
            .has_present_now_ex = false,
        }),
        "0-VBlank disabled when present_now_ex symbol is missing");
  Check(!zan::ShouldUsePageMenuZeroVblank({
            .visual_is_clean = true,
            .has_clear_visual = false,
            .has_present_now_ex = false,
        }),
        "0-VBlank disabled on legacy 0.4.12 UI DLL");
}

void TestMeasuredBoundsPolicy() {
  const double empty_h =
      2.0 * (zan::kPageMenuShadowPad + zan::kPageMenuCardPad);  // 32.0

  // Normal measurement with matching epoch or omitted epoch (legacy DLL).
  Check(zan::PageMenuAcceptMeasuredBounds(5, 5, true, 240.0, 279.0),
        "matching epoch and full height accepted");
  Check(zan::PageMenuAcceptMeasuredBounds(5, std::nullopt, true, 240.0, 279.0),
        "absent epoch accepted for backward compatibility with older Pion DLL");

  // Stale / mismatched epoch rejected.
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 4, true, 240.0, 279.0),
        "stale previous epoch rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 0, true, 240.0, 279.0),
        "epoch 0 (parked empty) rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 6, true, 240.0, 279.0),
        "future mismatched epoch rejected");

  // Empty-capsule height (<= 32pt) rejected when the level has rows.
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, 236.0, empty_h),
        "exact 0-row empty capsule height (32pt) rejected for non-empty level");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, std::nullopt, true, 236.0, 16.0),
        "sub-capsule height rejected even without epoch");
  Check(zan::PageMenuAcceptMeasuredBounds(5, 5, true, 236.0, empty_h + 1.0),
        "height above empty capsule accepted for non-empty level");
  Check(zan::PageMenuAcceptMeasuredBounds(5, 5, false, 236.0, empty_h),
        "empty-capsule height allowed only when level_has_rows is false");

  // Non-positive and NaN dimensions rejected.
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, 0.0, 279.0),
        "zero width rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, 240.0, 0.0),
        "zero height rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, -10.0, 279.0),
        "negative width rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, 240.0, -1.0),
        "negative height rejected");
  const double nan_v = std::numeric_limits<double>::quiet_NaN();
  const double inf_v = std::numeric_limits<double>::infinity();
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, nan_v, 279.0),
        "NaN width rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, 240.0, nan_v),
        "NaN height rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, inf_v, 279.0),
        "Inf width rejected");
  Check(!zan::PageMenuAcceptMeasuredBounds(5, 5, true, 240.0, inf_v),
        "Inf height rejected");
}

int main() {
  TestNextRowBounds();
  TestItemTypes();
  TestGlyphs();
  TestSeparators();
  TestPaths();
  TestPlacement();
  TestPageMenuPivot();
  TestKeys();
  TestDeferredActivationAndHooks();
  TestCardHitTest();
  TestEstimates();
  TestWarmPoolStateMachine();
  TestPresentNowAndStaleInvoke();
  TestMeasuredBoundsPolicy();
  std::printf("CONTEXT_MENU_POLICY_OK: %d checks\n", g_checks);
  return 0;
}
