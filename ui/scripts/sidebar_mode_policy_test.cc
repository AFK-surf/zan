#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"

int main() {
  using namespace zan;

  // Zen's collapsed toolbox: 48px tab between two 6px paddings.
  static_assert(kIconRailWidthDip == 60);

  // Collapsed Icon Rail is currently disabled: persisted or requested
  // `"icon_rail"` resolves back to Arc so upgrading users recover to the wide
  // sidebar on the left.
  static_assert(!IsCollapsedSidebarEnabled());
  static_assert(ResolveSidebarMode(SidebarMode::kArc) == SidebarMode::kArc);
  static_assert(ResolveSidebarMode(SidebarMode::kIconRail) ==
                SidebarMode::kArc);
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
  static_assert(SidebarModeName(SidebarMode::kIconRail) == "icon_rail");
  static_assert(ParseSidebarMode(SidebarModeName(SidebarMode::kIconRail)) ==
                SidebarMode::kArc);
  static_assert(EffectiveSidebarSide(ParseSidebarMode("icon_rail"),
                                     ParseSidebarSide("right")) ==
                SidebarSide::kLeft);

  // The Arc sidebar keeps the person's width; the rail takes its own and
  // leaves that width as it was, so switching back restores it.
  for (int user : {160, 240, 333, 520}) {
    assert(SidebarLayoutWidthDip(SidebarMode::kArc, user) == user);
    assert(SidebarLayoutWidthDip(SidebarMode::kIconRail, user) == 60);
  }

  // The expanded minimum never pushes the rail out to Chromium's wide minimum,
  // and is unchanged for every Arc width (all at or above that minimum).
  constexpr int kChromiumMin = 160;
  assert(SidebarMinExpandedWidthDip(kChromiumMin, 60) == 60);
  for (int user : {160, 240, 520}) {
    assert(SidebarMinExpandedWidthDip(
               kChromiumMin, SidebarLayoutWidthDip(SidebarMode::kArc, user)) ==
           kChromiumMin);
  }

  // Only the Arc sidebar has a resize edge.
  static_assert(SidebarResizable(SidebarMode::kArc));
  static_assert(!SidebarResizable(SidebarMode::kIconRail));

  // Side: left unless the pref says right; unknown values are left.
  static_assert(IsSidebarSideName("left"));
  static_assert(IsSidebarSideName("right"));
  static_assert(!IsSidebarSideName(""));
  static_assert(!IsSidebarSideName("Right"));
  static_assert(!IsSidebarSideName("trailing"));
  static_assert(ParseSidebarSide("right") == SidebarSide::kRight);
  static_assert(ParseSidebarSide("left") == SidebarSide::kLeft);
  static_assert(ParseSidebarSide("") == SidebarSide::kLeft);
  static_assert(ParseSidebarSide("end") == SidebarSide::kLeft);
  static_assert(SidebarSideName(SidebarSide::kLeft) == "left");
  static_assert(SidebarSideName(SidebarSide::kRight) == "right");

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

  // Only the rail moves; the Arc sidebar is always on the left, and the
  // choice comes back with the rail.
  static_assert(EffectiveSidebarSide(SidebarMode::kIconRail,
                                     SidebarSide::kRight) == SidebarSide::kRight);
  static_assert(EffectiveSidebarSide(SidebarMode::kIconRail,
                                     SidebarSide::kLeft) == SidebarSide::kLeft);
  static_assert(EffectiveSidebarSide(SidebarMode::kArc, SidebarSide::kRight) ==
                SidebarSide::kLeft);
  static_assert(EffectiveSidebarSide(ParseSidebarMode("bogus"),
                                     ParseSidebarSide("right")) ==
                SidebarSide::kLeft);

  // The physical edge: LTR right rail and RTL left sidebar are both at the
  // right; the two flips cancel.
  static_assert(SidebarAtPhysicalRight(false, SidebarSide::kRight));
  static_assert(SidebarAtPhysicalRight(true, SidebarSide::kLeft));
  static_assert(!SidebarAtPhysicalRight(false, SidebarSide::kLeft));
  static_assert(!SidebarAtPhysicalRight(true, SidebarSide::kRight));

  std::puts("SIDEBAR_MODE_POLICY_OK");
  return 0;
}
