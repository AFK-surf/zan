#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"

int main() {
  using namespace zan;

  // Zen's collapsed toolbox: 48px tab between two 6px paddings.
  static_assert(kIconRailWidthDip == 60);

  // Names: the two known ones round-trip; anything else (an old host, a
  // hand-edited pref) is the Arc default.
  static_assert(IsSidebarModeName("arc"));
  static_assert(IsSidebarModeName("icon_rail"));
  static_assert(!IsSidebarModeName(""));
  static_assert(!IsSidebarModeName("Icon_Rail"));
  static_assert(!IsSidebarModeName("rail"));
  static_assert(ParseSidebarMode("icon_rail") == SidebarMode::kIconRail);
  static_assert(ParseSidebarMode("arc") == SidebarMode::kArc);
  static_assert(ParseSidebarMode("") == SidebarMode::kArc);
  static_assert(ParseSidebarMode("compact") == SidebarMode::kArc);
  static_assert(SidebarModeName(SidebarMode::kArc) == "arc");
  static_assert(SidebarModeName(SidebarMode::kIconRail) == "icon_rail");
  static_assert(ParseSidebarMode(SidebarModeName(SidebarMode::kIconRail)) ==
                SidebarMode::kIconRail);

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

  std::puts("SIDEBAR_MODE_POLICY_OK");
  return 0;
}
