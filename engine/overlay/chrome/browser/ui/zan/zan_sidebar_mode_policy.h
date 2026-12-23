#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_

#include <string_view>

namespace zan {

// Legacy profile pref `zan.sidebar_mode` kept registered so upgrading profiles
// that previously stored `"icon_rail"` safely resolve back to Arc (`PDR-008`).
enum class SidebarMode { kArc };

inline constexpr char kSidebarModePref[] = "zan.sidebar_mode";
inline constexpr std::string_view kSidebarModeArc = "arc";
inline constexpr std::string_view kSidebarModeIconRail = "icon_rail";

constexpr bool IsSidebarModeName(std::string_view name) {
  return name == kSidebarModeArc || name == kSidebarModeIconRail;
}

constexpr SidebarMode ParseSidebarMode(std::string_view /*name*/) {
  return SidebarMode::kArc;
}

constexpr std::string_view SidebarModeName(SidebarMode /*mode*/) {
  return kSidebarModeArc;
}

// The Library section last shown (Downloads, Spaces, Boosts, Archived Tabs),
// kept per Profile in `zan.library_section` so the Library opens on it again
// in a new window and after a restart; any value it does not know reads as
// Downloads.
inline constexpr char kLibrarySectionPref[] = "zan.library_section";
inline constexpr std::string_view kLibrarySectionDownloads = "downloads";

constexpr bool IsLibrarySectionName(std::string_view name) {
  return name == kLibrarySectionDownloads || name == "spaces" ||
         name == "boosts" || name == "archive";
}

constexpr std::string_view LibrarySectionOrDefault(std::string_view name) {
  return IsLibrarySectionName(name) ? name : kLibrarySectionDownloads;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_
