#include <cassert>
#include <iostream>

#include "chrome/browser/ui/zan/zan_bubble_anchor_policy.h"

namespace {

using zan::BubbleAnchorAlignment;
using zan::BubbleAnchorInput;
using zan::BubbleAnchorOverlapsRect;
using zan::BubbleAnchorResult;
using zan::BubbleAnchorSource;
using zan::BubbleRect;
using zan::ComputeLittleZanAddressRect;
using zan::ComputeLittleZanBackButtonRect;
using zan::ComputePeekAddressRect;
using zan::ComputeSplitHeaderAddressRect;
using zan::ComputeTopToolbarAddressRect;
using zan::ComputeTopToolbarBackButtonRect;
using zan::LittleZanGeometryInput;
using zan::PlacePeekField;
using zan::ResolveBubbleAnchor;
using zan::SidebarCapsuleInScreen;
using zan::TopToolbarGeometryInput;

void TestSidebarLeftExpanded() {
  BubbleAnchorInput in;
  // Window at (100, 50), 240 DIP left sidebar; back button row at y=60..88,
  // address capsule below it at y=102..138.
  in.sidebar_address_capsule = {108, 102, 224, 36};
  in.back_button_rect = {108, 60, 28, 28};
  in.page_bounds = {340, 50, 960, 750};
  in.sidebar_on_right = false;

  const BubbleAnchorResult res = ResolveBubbleAnchor(in);
  assert(res.IsValid());
  assert(res.source == BubbleAnchorSource::kSidebarCapsule);
  assert(res.alignment == BubbleAnchorAlignment::kLeading);
  assert(res.anchor_rect == BubbleRect({108, 102, 224, 36}));
  assert(!BubbleAnchorOverlapsRect(res.anchor_rect, in.back_button_rect));
}

void TestSidebarRightExpanded() {
  BubbleAnchorInput in;
  in.sidebar_address_capsule = {1068, 102, 224, 36};
  in.back_button_rect = {1068, 60, 28, 28};
  in.page_bounds = {100, 50, 960, 750};
  in.sidebar_on_right = true;

  const BubbleAnchorResult res = ResolveBubbleAnchor(in);
  assert(res.IsValid());
  assert(res.source == BubbleAnchorSource::kSidebarCapsule);
  assert(res.alignment == BubbleAnchorAlignment::kTrailing);
  assert(res.anchor_rect == BubbleRect({1068, 102, 224, 36}));
  assert(!BubbleAnchorOverlapsRect(res.anchor_rect, in.back_button_rect));
}

void TestMultiProfileMemberWindowUsesHostOrigin() {
  // P1-2 regression: host window client origin x=100, Route D member window
  // offset by 240 DIP sidebar width (x=340), sidebar capsule x=8 in host
  // client coordinates must resolve to x=108 (NOT 348).
  const BubbleRect capsule_in_host = {8, 102, 224, 36};
  const BubbleRect capsule_screen =
      SidebarCapsuleInScreen(capsule_in_host, /*host_client_x=*/100,
                             /*host_client_y=*/50);
  assert(capsule_screen == BubbleRect({108, 152, 224, 36}));
  assert(capsule_screen.x == 108);
  assert(capsule_screen.x != 348);

  BubbleAnchorInput in;
  in.sidebar_address_capsule = capsule_screen;
  in.page_bounds = {340, 50, 960, 750};
  in.sidebar_on_right = false;
  const BubbleAnchorResult res = ResolveBubbleAnchor(in);
  assert(res.IsValid());
  assert(res.source == BubbleAnchorSource::kSidebarCapsule);
  assert(res.anchor_rect.x == 108);
}

void TestTopToolbarStandardAndIconRail() {
  // 1) Standard top toolbar with left sidebar visible (macOS, no traffic lights
  //    in toolbar).
  TopToolbarGeometryInput std_tb;
  std_tb.toolbar_bounds = {340, 50, 960, 40};
  std_tb.sidebar_visible = true;
  std_tb.spans_window = false;
  std_tb.is_mac = true;

  const BubbleRect std_addr = ComputeTopToolbarAddressRect(std_tb);
  const BubbleRect std_back = ComputeTopToolbarBackButtonRect(std_tb);
  assert(!std_addr.IsEmpty());
  assert(!std_back.IsEmpty());
  assert(std_addr.x >= std_back.right());
  assert(!BubbleAnchorOverlapsRect(std_addr, std_back));

  // 2) Spans-window top toolbar with 52 DIP collapsed icon rail on macOS
  //    (leading_caption_inset = 78 for traffic lights, sidebar toggle + 3 nav).
  TopToolbarGeometryInput rail_mac;
  rail_mac.toolbar_bounds = {100, 50, 1200, 40};
  rail_mac.leading_caption_inset = 78;
  rail_mac.sidebar_visible = true;
  rail_mac.spans_window = true;
  rail_mac.is_mac = true;

  const BubbleRect rail_mac_addr = ComputeTopToolbarAddressRect(rail_mac);
  const BubbleRect rail_mac_back = ComputeTopToolbarBackButtonRect(rail_mac);
  assert(!rail_mac_addr.IsEmpty());
  assert(rail_mac_back.x == 100 + 78 + 32);  // caption + sidebar toggle
  assert(rail_mac_addr.x == 100 + 78 + 4 * 32 + 6);
  assert(!BubbleAnchorOverlapsRect(rail_mac_addr, rail_mac_back));

  // 3) Spans-window top toolbar with 52 DIP icon rail on Windows (app menu +
  //    sidebar toggle + 3 nav buttons before address box).
  TopToolbarGeometryInput rail_win = rail_mac;
  rail_win.leading_caption_inset = 0;
  rail_win.trailing_caption_inset = 138;
  rail_win.is_mac = false;

  const BubbleRect rail_win_addr = ComputeTopToolbarAddressRect(rail_win);
  const BubbleRect rail_win_back = ComputeTopToolbarBackButtonRect(rail_win);
  assert(!rail_win_addr.IsEmpty());
  assert(rail_win_back.x == 100 + 8 + 2 * 32);  // pad + app menu + toggle
  assert(rail_win_addr.x == 100 + 8 + 5 * 32 + 6);
  assert(!BubbleAnchorOverlapsRect(rail_win_addr, rail_win_back));

  // Top toolbar takes priority over sidebar capsule when both are present.
  BubbleAnchorInput in;
  in.top_toolbar_address = rail_mac_addr;
  in.back_button_rect = rail_mac_back;
  in.sidebar_address_capsule = {108, 102, 224, 36};
  in.page_bounds = {152, 90, 1148, 710};

  const BubbleAnchorResult res = ResolveBubbleAnchor(in);
  assert(res.IsValid());
  assert(res.source == BubbleAnchorSource::kTopToolbar);
  assert(res.alignment == BubbleAnchorAlignment::kLeading);
  assert(res.anchor_rect == rail_mac_addr);
  assert(!BubbleAnchorOverlapsRect(res.anchor_rect, in.back_button_rect));
}

void TestSplitPaneHeaderPriority() {
  const BubbleRect right_pane = {780, 90, 520, 710};
  const BubbleRect split_addr =
      ComputeSplitHeaderAddressRect(right_pane, /*header_height=*/32, false);
  assert(split_addr == BubbleRect({780 + 96, 90, 520 - 192, 32}));

  BubbleAnchorInput in;
  in.split_pane_header = split_addr;
  in.top_toolbar_address = {300, 50, 400, 40};
  in.sidebar_address_capsule = {108, 102, 224, 36};
  in.back_button_rect = {178, 50, 32, 40};
  in.page_bounds = right_pane;
  in.sidebar_on_right = true;

  const BubbleAnchorResult res = ResolveBubbleAnchor(in);
  assert(res.IsValid());
  assert(res.source == BubbleAnchorSource::kSplitHeader);
  assert(res.alignment == BubbleAnchorAlignment::kLeading);
  assert(res.anchor_rect == split_addr);
  assert(!BubbleAnchorOverlapsRect(res.anchor_rect, in.back_button_rect));
}

void TestPeekUsesPlacePeekFieldSsot() {
  // P2-5: Peek address rect must reuse PlacePeekField SSOT.
  // At width 320, PlacePeekField(320) produces {x=96, y=3, w=128, h=24}.
  const BubbleRect peek_320 = {200, 132, 320, 400};
  const auto field_320 = PlacePeekField(320);
  assert(field_320.x == 96 && field_320.w == 128 && field_320.y == 3 &&
         field_320.h == 24);
  const BubbleRect addr_320 = ComputePeekAddressRect(peek_320, 32);
  assert(addr_320 == BubbleRect({200 + 96, 100 + 3, 128, 24}));

  // Wide Peek (860 DIP): clamped to 560 DIP centered.
  const BubbleRect peek_web = {220, 142, 860, 620};
  const BubbleRect peek_addr = ComputePeekAddressRect(peek_web, 32);
  assert(peek_addr.x == 220 + (860 - 560) / 2);
  assert(peek_addr.y == 110 + 3);
  assert(peek_addr.w == 560);
  assert(peek_addr.h == 24);

  BubbleAnchorInput peek_in;
  peek_in.peek_or_little_zan_address = peek_addr;
  peek_in.split_pane_header = {780, 90, 328, 32};
  peek_in.top_toolbar_address = {300, 50, 400, 40};
  peek_in.sidebar_address_capsule = {108, 102, 224, 36};
  peek_in.back_button_rect = {220, 110, 26, 32};
  const BubbleAnchorResult peek_res = ResolveBubbleAnchor(peek_in);
  assert(peek_res.source == BubbleAnchorSource::kPeekOrLittleZan);
  assert(peek_res.anchor_rect == peek_addr);
  assert(!BubbleAnchorOverlapsRect(peek_res.anchor_rect,
                                   peek_in.back_button_rect));
}

void TestLittleZanRealBackButtonAndFullscreenHiddenBar() {
  // P1-3 case A: Mac 640x480 Little Zan with history (can_go_back=true,
  // leading_caption_inset=80). Real Back button sits at x=[78, 106).
  // Resolved anchor MUST NOT intersect Back button!
  LittleZanGeometryInput mac_lz;
  mac_lz.bar_bounds = {0, 0, 640, 41};
  mac_lz.leading_caption_inset = 80;
  mac_lz.trailing_caption_inset = 0;
  mac_lz.bar_visible = true;
  mac_lz.can_go_back = true;
  mac_lz.is_mac = true;
  mac_lz.win_caption_buttons = false;

  const BubbleRect mac_back = ComputeLittleZanBackButtonRect(mac_lz);
  assert(mac_back.x == 78 && mac_back.right() == 106);
  const BubbleRect mac_addr = ComputeLittleZanAddressRect(mac_lz);
  assert(!mac_addr.IsEmpty());
  assert(!BubbleAnchorOverlapsRect(mac_addr, mac_back));
  assert(mac_addr.x >= mac_back.right());

  BubbleAnchorInput lz_in;
  lz_in.peek_or_little_zan_address = mac_addr;
  lz_in.back_button_rect = mac_back;
  lz_in.page_bounds = {0, 41, 640, 439};
  const BubbleAnchorResult lz_res = ResolveBubbleAnchor(lz_in);
  assert(lz_res.IsValid());
  assert(lz_res.source == BubbleAnchorSource::kPeekOrLittleZan);
  assert(!BubbleAnchorOverlapsRect(lz_res.anchor_rect, mac_back));

  // P1-3 case B: Little Zan tab fullscreen (bar_visible=false). Must NOT
  // subtract 41 DIP; falls back to kPageCorner inset 8 DIP inside page_bounds.
  LittleZanGeometryInput fs_lz = mac_lz;
  fs_lz.bar_visible = false;
  fs_lz.bar_bounds = {};
  assert(ComputeLittleZanBackButtonRect(fs_lz).IsEmpty());
  assert(ComputeLittleZanAddressRect(fs_lz).IsEmpty());

  BubbleAnchorInput fs_in;
  fs_in.peek_or_little_zan_address = ComputeLittleZanAddressRect(fs_lz);
  fs_in.back_button_rect = ComputeLittleZanBackButtonRect(fs_lz);
  fs_in.page_bounds = {0, 0, 1440, 900};
  const BubbleAnchorResult fs_res = ResolveBubbleAnchor(fs_in);
  assert(fs_res.IsValid());
  assert(fs_res.source == BubbleAnchorSource::kPageCorner);
  assert(fs_res.anchor_rect == BubbleRect({8, 8, 0, 0}));
  assert(fs_res.anchor_rect.y == 8);  // Never -41!

  // Little Zan narrow bar (320 DIP Windows, room=162 < 210): domain is hidden
  // in little_zan_bar.pion -> must return empty and fall back to kPageCorner.
  LittleZanGeometryInput narrow_win;
  narrow_win.bar_bounds = {50, 40, 320, 41};
  narrow_win.bar_visible = true;
  narrow_win.can_go_back = true;
  narrow_win.is_mac = false;
  narrow_win.win_caption_buttons = true;
  assert(ComputeLittleZanBackButtonRect(narrow_win).IsEmpty());
  assert(ComputeLittleZanAddressRect(narrow_win).IsEmpty());

  BubbleAnchorInput narrow_in;
  narrow_in.peek_or_little_zan_address = ComputeLittleZanAddressRect(narrow_win);
  narrow_in.page_bounds = {50, 81, 320, 400};
  const BubbleAnchorResult narrow_res = ResolveBubbleAnchor(narrow_in);
  assert(narrow_res.IsValid());
  assert(narrow_res.source == BubbleAnchorSource::kPageCorner);
  assert(narrow_res.anchor_rect == BubbleRect({58, 89, 0, 0}));
}

void TestFullHiddenPageCornerAndRtlNoDoubleMirror() {
  // LTR full-hidden: left sidebar -> physical left corner; right sidebar ->
  // physical right corner.
  BubbleAnchorInput left_in;
  left_in.page_bounds = {100, 50, 1200, 800};
  left_in.sidebar_on_right = false;
  left_in.is_rtl = false;
  const BubbleAnchorResult left_res = ResolveBubbleAnchor(left_in);
  assert(left_res.IsValid());
  assert(left_res.source == BubbleAnchorSource::kPageCorner);
  assert(left_res.alignment == BubbleAnchorAlignment::kLeading);
  assert(left_res.anchor_rect == BubbleRect({108, 58, 0, 0}));

  BubbleAnchorInput right_in = left_in;
  right_in.sidebar_on_right = true;
  const BubbleAnchorResult right_res = ResolveBubbleAnchor(right_in);
  assert(right_res.IsValid());
  assert(right_res.source == BubbleAnchorSource::kPageCorner);
  assert(right_res.alignment == BubbleAnchorAlignment::kTrailing);
  assert(right_res.anchor_rect == BubbleRect({1292, 58, 0, 0}));

  // P2-4 RTL page corner + Views logical arrow:
  // Physical edge = IsSidebarOnVisualRightEdge(sidebar_on_right, is_rtl).
  // Views mirrors BubbleBorder::Arrow automatically in RTL, so:
  // - RTL + sidebar_on_right=false -> physical RIGHT edge (x=1292), logical
  //   kLeading (TOP_LEFT, which Views mirrors to visual TOP_RIGHT).
  BubbleAnchorInput rtl_lead = left_in;
  rtl_lead.is_rtl = true;
  rtl_lead.sidebar_on_right = false;
  const BubbleAnchorResult rtl_lead_res = ResolveBubbleAnchor(rtl_lead);
  assert(rtl_lead_res.source == BubbleAnchorSource::kPageCorner);
  assert(rtl_lead_res.alignment == BubbleAnchorAlignment::kLeading);
  assert(rtl_lead_res.anchor_rect == BubbleRect({1292, 58, 0, 0}));

  // - RTL + sidebar_on_right=true -> physical LEFT edge (x=108), logical
  //   kTrailing (TOP_RIGHT, which Views mirrors to visual TOP_LEFT).
  BubbleAnchorInput rtl_trail = left_in;
  rtl_trail.is_rtl = true;
  rtl_trail.sidebar_on_right = true;
  const BubbleAnchorResult rtl_trail_res = ResolveBubbleAnchor(rtl_trail);
  assert(rtl_trail_res.source == BubbleAnchorSource::kPageCorner);
  assert(rtl_trail_res.alignment == BubbleAnchorAlignment::kTrailing);
  assert(rtl_trail_res.anchor_rect == BubbleRect({108, 58, 0, 0}));

  // P2-4 RTL top toolbar: TopToolbarInsets already gives physical left/right
  // insets and top_toolbar.pion lays out from physical left (no double mirror).
  TopToolbarGeometryInput rtl_tb;
  rtl_tb.toolbar_bounds = {50, 40, 1200, 40};
  rtl_tb.leading_caption_inset = 0;     // physical left in RTL macOS
  rtl_tb.trailing_caption_inset = 78;   // physical right traffic lights
  rtl_tb.spans_window = true;
  rtl_tb.is_mac = true;
  const BubbleRect rtl_back = ComputeTopToolbarBackButtonRect(rtl_tb);
  const BubbleRect rtl_addr = ComputeTopToolbarAddressRect(rtl_tb);
  assert(rtl_back.x == 50 + 8 + 32);
  assert(rtl_addr.x == 50 + 8 + 4 * 32 + 6);
  assert(!BubbleAnchorOverlapsRect(rtl_addr, rtl_back));

  // P1-1: Unowned / non-Zan WebContents (no Peek, no Little Zan, no browser)
  // produces empty input -> invalid result (caller returns std::nullopt and
  // falls back to Chromium upstream GetContentsTopLeadingRect).
  const BubbleAnchorResult none_res = ResolveBubbleAnchor(BubbleAnchorInput{});
  assert(!none_res.IsValid());
  assert(none_res.source == BubbleAnchorSource::kNone);
}

void TestNonTabWebUiDoesNotReenterActiveTabAnchor() {
  // R4 regression: a non-tab embedded WebUI inside a normal browser whose
  // active tab is in Split View must NOT fall through to the active tab's
  // split-header anchor or top toolbar. Both rect and arrow must decline Zan
  // anchoring and fall back consistently to Chromium's native window rect +
  // default TOP_LEFT arrow.
  const BubbleRect split_active_tab_header = {780, 90, 328, 32};
  const BubbleRect chromium_native_fallback = {140, 50, 0, 0};

  // Active tab (is_tab=true) anchors to split header.
  BubbleAnchorInput tab_in;
  tab_in.split_pane_header = split_active_tab_header;
  const BubbleAnchorResult tab_res = ResolveBubbleAnchor(tab_in);
  assert(tab_res.IsValid());
  assert(tab_res.source == BubbleAnchorSource::kSplitHeader);
  assert(tab_res.anchor_rect == split_active_tab_header);

  // Non-tab embedded WebUI (is_tab=false) declines Zan anchoring -> invalid
  // result, so GetPermissionPromptBubbleAnchorRect calls
  // GetChromiumPageInfoAnchorRect directly (never re-entering
  // GetPageInfoAnchorRect) and arrow stays default kLeading (TOP_LEFT).
  const BubbleAnchorResult non_tab_res = ResolveBubbleAnchor(BubbleAnchorInput{});
  assert(!non_tab_res.IsValid());
  const BubbleRect effective_rect =
      non_tab_res.IsValid() ? non_tab_res.anchor_rect : chromium_native_fallback;
  const BubbleAnchorAlignment effective_arrow =
      non_tab_res.IsValid() ? non_tab_res.alignment
                            : BubbleAnchorAlignment::kLeading;
  assert(effective_rect == chromium_native_fallback);
  assert(effective_rect != split_active_tab_header);
  assert(effective_arrow == BubbleAnchorAlignment::kLeading);
}

void TestAdversarialNeverOverlapsBackButton() {
  // Case 1: Malformed/stale sidebar capsule directly overlapping back button.
  {
    BubbleAnchorInput in;
    in.back_button_rect = {108, 50, 32, 40};
    in.sidebar_address_capsule = {100, 50, 224, 36};
    const BubbleAnchorResult res = ResolveBubbleAnchor(in);
    assert(res.IsValid());
    assert(!BubbleAnchorOverlapsRect(res.anchor_rect, in.back_button_rect));
    assert(res.anchor_rect.y >= in.back_button_rect.bottom());
  }

  // Case 2: Zero-size page-corner fallback landing directly inside back button.
  {
    BubbleAnchorInput in;
    in.back_button_rect = {100, 50, 40, 40};
    in.page_bounds = {100, 50, 1200, 800};  // (108, 58, 0, 0) is inside back!
    const BubbleAnchorResult res = ResolveBubbleAnchor(in);
    assert(res.IsValid());
    assert(!BubbleAnchorOverlapsRect(res.anchor_rect, in.back_button_rect));
    assert(res.anchor_rect.y >= in.back_button_rect.bottom());
  }

  // Case 3: Anchor above back button whose bottom edge drops into back button.
  {
    BubbleAnchorInput in;
    in.back_button_rect = {120, 70, 32, 32};
    in.top_toolbar_address = {110, 40, 200, 40};  // bottom=80 inside [70, 102)
    const BubbleAnchorResult res = ResolveBubbleAnchor(in);
    assert(res.IsValid());
    assert(!BubbleAnchorOverlapsRect(res.anchor_rect, in.back_button_rect));
    assert(res.anchor_rect.y >= in.back_button_rect.bottom());
  }

  // Case 4: Top toolbar never overlaps back button across narrow-to-wide sizes.
  for (int w : {320, 480, 720, 1200}) {
    TopToolbarGeometryInput tb;
    tb.toolbar_bounds = {50, 40, w, 40};
    tb.leading_caption_inset = 78;
    tb.spans_window = true;
    tb.is_mac = true;
    const BubbleRect addr = ComputeTopToolbarAddressRect(tb);
    const BubbleRect back = ComputeTopToolbarBackButtonRect(tb);
    if (!addr.IsEmpty()) {
      assert(!BubbleAnchorOverlapsRect(addr, back));
      BubbleAnchorInput in;
      in.top_toolbar_address = addr;
      in.back_button_rect = back;
      const BubbleAnchorResult res = ResolveBubbleAnchor(in);
      assert(res.IsValid());
      assert(!BubbleAnchorOverlapsRect(res.anchor_rect, back));
    }
  }
}

void TestSpanningTopToolbarDrmPillExpand() {
  // Verify DRM word-pill expansion (26 -> 124 DIP, +98 DIP) shifts address
  // anchor X identically on macOS and Windows across collapsed, mid-transition,
  // and full-expand states, while suppressing extra X when narrow width
  // disallows the pill (`allow_drm_pill == false`).
  for (const bool is_mac : {true, false}) {
    TopToolbarGeometryInput tb;
    tb.toolbar_bounds = {0, 0, 1200, 40};
    tb.leading_caption_inset = is_mac ? 80 : 0;
    tb.trailing_caption_inset = is_mac ? 8 : 138;
    tb.sidebar_visible = true;
    tb.spans_window = true;
    tb.is_mac = is_mac;
    tb.has_sidebar_edge = true;
    tb.nav_gap_dip = is_mac ? 136 : 176;  // Back at 248 on both platforms
    tb.drm_badge_w_dip = 26;
    tb.drm_may_expand = true;

    tb.drm_pill_extra_w_dip = 0;
    const BubbleRect collapsed = ComputeTopToolbarAddressRect(tb);
    assert(collapsed.x == 376);

    tb.drm_pill_extra_w_dip = 49;
    const BubbleRect mid = ComputeTopToolbarAddressRect(tb);
    assert(mid.x == 425);
    assert(mid.w == collapsed.w);

    tb.drm_pill_extra_w_dip = 98;
    const BubbleRect expanded = ComputeTopToolbarAddressRect(tb);
    assert(expanded.x == 474);
    assert(expanded.w == collapsed.w);

    // Clamped above 98 DIP.
    tb.drm_pill_extra_w_dip = 150;
    assert(ComputeTopToolbarAddressRect(tb).x == 474);

    // Narrow window where allow_drm_pill is false ignores drm_pill_extra_w_dip.
    TopToolbarGeometryInput narrow = tb;
    narrow.toolbar_bounds = {0, 0, 520, 40};
    narrow.nav_gap_dip = 0;
    narrow.drm_pill_extra_w_dip = 0;
    const BubbleRect narrow_collapsed = ComputeTopToolbarAddressRect(narrow);
    narrow.drm_pill_extra_w_dip = 98;
    const BubbleRect narrow_expanded = ComputeTopToolbarAddressRect(narrow);
    assert(narrow_expanded.x == narrow_collapsed.x);
  }
}

}  // namespace

int main() {
  TestSidebarLeftExpanded();
  TestSidebarRightExpanded();
  TestMultiProfileMemberWindowUsesHostOrigin();
  TestTopToolbarStandardAndIconRail();
  TestSplitPaneHeaderPriority();
  TestPeekUsesPlacePeekFieldSsot();
  TestLittleZanRealBackButtonAndFullscreenHiddenBar();
  TestFullHiddenPageCornerAndRtlNoDoubleMirror();
  TestNonTabWebUiDoesNotReenterActiveTabAnchor();
  TestAdversarialNeverOverlapsBackButton();
  TestSpanningTopToolbarDrmPillExpand();
  std::cout << "bubble_anchor_policy_test: OK\n";
  return 0;
}
