#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"

int main() {
  using namespace zan;

  // ABI capability bit 19 is dedicated to PDR-008 collapsed icon rail
  // (bit 7 remains ZAN_INVAR_CAP_OMNIBOX_DELTA; bit 18 is ZAN_INVAR_CAP_SPACE_TIP).
  static_assert(ZAN_INVAR_CAP_OMNIBOX_DELTA == (1u << 7));
  static_assert(ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL == (1u << 19));
  static_assert((ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL & ZAN_INVAR_CAP_SPACE_TIP) == 0);
  static_assert((ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL & ZAN_INVAR_CAP_SPLIT_HEADER) == 0);
  static_assert(kCollapsedIconRailWidthDip == 52);

  // Persisted or requested legacy `"icon_rail"` resolves back to Arc so
  // upgrading users recover to the wide sidebar on the left.
  static_assert(IsSidebarModeName("arc"));
  static_assert(IsSidebarModeName("icon_rail"));
  static_assert(!IsSidebarModeName(""));
  static_assert(!IsSidebarModeName("Icon_Rail"));
  static_assert(!IsSidebarModeName("rail"));
  static_assert(ParseSidebarMode("icon_rail") == SidebarMode::kArc);
  static_assert(ParseSidebarMode("arc") == SidebarMode::kArc);
  static_assert(ParseSidebarMode("") == SidebarMode::kArc);
  static_assert(ParseSidebarMode("compact") == SidebarMode::kArc);
  static_assert(SidebarModeName(SidebarMode::kArc) == "arc");

  // Exhaustive truth table (all 128 combinations): collapsed 52 DIP rail is
  // active ONLY when shell is enabled, browser is normal non-member non-fullscreen,
  // native Top Address Toolbar is active, pref is enabled, and UI advertises
  // ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL.
  int active_cases = 0;
  for (unsigned bits = 0; bits < 128; ++bits) {
    const bool shell = (bits & 1u) != 0;
    const bool normal = (bits & 2u) != 0;
    const bool member = (bits & 4u) != 0;
    const bool fs = (bits & 8u) != 0;
    const bool native_tb = (bits & 16u) != 0;
    const bool pref = (bits & 32u) != 0;
    const bool ui_cap = (bits & 64u) != 0;
    const int w = CollapsedSidebarWidthDip(shell, normal, member, fs, native_tb,
                                           pref, ui_cap);
    const bool expected_active =
        shell && normal && !member && !fs && native_tb && pref && ui_cap;
    assert(w == (expected_active ? 52 : 0));
    if (expected_active) {
      ++active_cases;
    }
  }
  assert(active_cases == 1);

  // Flyout decoupling (all 32 combinations): with R=52, resting collapsed is
  // NOT a flyout; with R=0, collapsed still implies flyout for 0-DIP parity.
  for (unsigned bits = 0; bits < 32; ++bits) {
    const bool flyout = (bits & 1u) != 0;
    const bool collapsed = (bits & 2u) != 0;
    const int collapsed_w = (bits & 4u) != 0 ? kCollapsedIconRailWidthDip : 0;
    const int top_r = (bits & 8u) != 0 ? 12 : 0;
    const int bot_r = (bits & 16u) != 0 ? 12 : 0;
    const bool active =
        IsSidebarFlyoutActive(flyout, collapsed, collapsed_w, top_r, bot_r);
    const bool expected =
        flyout || top_r > 0 || bot_r > 0 || (collapsed && collapsed_w == 0);
    assert(active == expected);
  }
  static_assert(!IsSidebarFlyoutActive(false, true, 52, 0, 0));
  static_assert(IsSidebarFlyoutActive(true, true, 52, 0, 0));
  static_assert(IsSidebarFlyoutActive(false, true, 0, 0, 0));

  // Alt+F / F10 shortcut gate (all 32 combinations): allowed when drawn with
  // width > 0 and either expanded, flying out, or resting in 52 DIP rail.
  for (unsigned bits = 0; bits < 32; ++bits) {
    const bool drawn = (bits & 1u) != 0;
    const int w = (bits & 2u) != 0 ? 52 : 0;
    const bool collapsed = (bits & 4u) != 0;
    const bool flyout = (bits & 8u) != 0;
    const bool rail = (bits & 16u) != 0;
    assert(CanShowSidebarAppMenuShortcut(drawn, w, collapsed, flyout, rail) ==
           (drawn && w > 0 && (!collapsed || flyout || rail)));
  }
  static_assert(CanShowSidebarAppMenuShortcut(true, 52, true, false, true));
  static_assert(!CanShowSidebarAppMenuShortcut(true, 52, true, false, false));

  // Collapsed rail hover zone (LTR + RTL, toolbar y=40 offset, macOS 44 / Win 80
  // top-controls exclusion, mouse-down rejection).
  static_assert(CollapsedRailTopExclusionDip(/*is_mac=*/true) == 44);
  static_assert(CollapsedRailTopExclusionDip(/*is_mac=*/false) == 80);
  // LTR, Windows (rail at y=40..800, exclusion 80 -> hover y in [120, 800)):
  assert(!IsPointInCollapsedRailHoverZone(26, 20, 1280, 40, 760, 52, 80, false, false));   // on top toolbar
  assert(!IsPointInCollapsedRailHoverZone(26, 60, 1280, 40, 760, 52, 80, false, false));   // on Expand button
  assert(!IsPointInCollapsedRailHoverZone(26, 119, 1280, 40, 760, 52, 80, false, false));  // on Win `...` button
  assert(IsPointInCollapsedRailHoverZone(0, 120, 1280, 40, 760, 52, 80, false, false));    // first rail tab pixel
  assert(IsPointInCollapsedRailHoverZone(51, 799, 1280, 40, 760, 52, 80, false, false));   // last rail tab pixel
  assert(!IsPointInCollapsedRailHoverZone(52, 200, 1280, 40, 760, 52, 80, false, false));  // past rail into page
  assert(!IsPointInCollapsedRailHoverZone(26, 200, 1280, 40, 760, 52, 80, true, false));   // mouse button down
  // RTL, macOS (rail at x=[1228, 1280), y=40..800, exclusion 44 -> hover y in [84, 800)):
  assert(!IsPointInCollapsedRailHoverZone(1250, 83, 1280, 40, 760, 52, 44, false, true));
  assert(IsPointInCollapsedRailHoverZone(1228, 84, 1280, 40, 760, 52, 44, false, true));
  assert(IsPointInCollapsedRailHoverZone(1279, 799, 1280, 40, 760, 52, 44, false, true));
  assert(!IsPointInCollapsedRailHoverZone(1227, 200, 1280, 40, 760, 52, 44, false, true));
  assert(!IsPointInCollapsedRailHoverZone(20, 200, 1280, 40, 760, 52, 44, false, true));

  // Library section: the four the Library shows; anything else reads as
  // Downloads.
  static_assert(IsLibrarySectionName("downloads"));
  static_assert(IsLibrarySectionName("spaces"));
  static_assert(IsLibrarySectionName("boosts"));
  static_assert(IsLibrarySectionName("archive"));
  static_assert(!IsLibrarySectionName(""));
  static_assert(!IsLibrarySectionName("Archive"));
  static_assert(!IsLibrarySectionName("archived"));
  static_assert(LibrarySectionOrDefault("archive") == "archive");
  static_assert(LibrarySectionOrDefault("") == "downloads");
  static_assert(LibrarySectionOrDefault("history") == "downloads");

  std::puts("SIDEBAR_MODE_POLICY_OK");
  return 0;
}
