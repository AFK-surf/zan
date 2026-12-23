#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"

int main() {
  using namespace zan;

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
