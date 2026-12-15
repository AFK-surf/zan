#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPACE_THEME_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPACE_THEME_POLICY_H_

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

// Pure C++20 validation of a Space theme (`updateSpaceTheme`), zero Chromium
// header dependencies. The wire and on-disk shape, read by the shell's
// `model.pion` (`sj_parse_space_theme`):
//   {"points":[{"x":0.5,"y":0.3,"color":"#AABBCC"}],   1..3 points
//    "mode":"auto"|"light"|"dark","grain":0..1,"intensity":0..1}
// Values out of range are refused, never clamped: a theme the shell did not
// make is not one to keep.

inline constexpr size_t kMaxSpaceThemePoints = 3;

struct SpaceThemePoint {
  double x = 0.0;
  double y = 0.0;
  std::string color;  // "#RRGGBB"
};

struct SpaceTheme {
  std::vector<SpaceThemePoint> points;
  std::string mode;
  double grain = 0.0;
  double intensity = 0.0;
};

namespace space_theme_detail {

constexpr bool IsUnit(double v) noexcept {
  return std::isfinite(v) && v >= 0.0 && v <= 1.0;
}

constexpr bool IsHex(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

constexpr char Upper(char c) noexcept {
  return (c >= 'a' && c <= 'f') ? static_cast<char>(c - 'a' + 'A') : c;
}

}  // namespace space_theme_detail

// "#rrggbb" in either case as "#RRGGBB"; "" for anything else.
inline std::string NormalizeSpaceThemeColor(std::string_view raw) {
  if (raw.size() != 7 || raw.front() != '#') {
    return std::string();
  }
  std::string out = "#";
  for (char c : raw.substr(1)) {
    if (!space_theme_detail::IsHex(c)) {
      return std::string();
    }
    out.push_back(space_theme_detail::Upper(c));
  }
  return out;
}

// Checks `theme` in place (colors made canonical). Returns "" when it may be
// kept, else the error code the shell is told.
inline std::string ValidateSpaceTheme(SpaceTheme& theme) {
  if (theme.points.empty() || theme.points.size() > kMaxSpaceThemePoints) {
    return "invalid_theme_points";
  }
  for (SpaceThemePoint& p : theme.points) {
    if (!space_theme_detail::IsUnit(p.x) || !space_theme_detail::IsUnit(p.y)) {
      return "invalid_theme_point";
    }
    std::string color = NormalizeSpaceThemeColor(p.color);
    if (color.empty()) {
      return "invalid_theme_color";
    }
    p.color = std::move(color);
  }
  if (theme.mode != "auto" && theme.mode != "light" && theme.mode != "dark") {
    return "invalid_theme_mode";
  }
  if (!space_theme_detail::IsUnit(theme.grain)) {
    return "invalid_theme_grain";
  }
  if (!space_theme_detail::IsUnit(theme.intensity)) {
    return "invalid_theme_intensity";
  }
  return std::string();
}

// A Space as the window knows it: its id and the Profile that owns it.
struct SpaceOwner {
  std::string id;
  std::string profile_id;
};

// Whether a window may write the theme of `space_id`: only a regular (not
// off-the-record, not Guest) window, and only a Space of the Profile it shows.
// A Space deleted meanwhile (by another window) is not found; one deleted after
// this check stays deleted, as the write patches the item and never upserts it.
// Returns "" when allowed, else the error code.
inline std::string SpaceThemeWriteRefusal(bool regular_profile,
                                          std::string_view space_id,
                                          std::string_view active_profile_id,
                                          const std::vector<SpaceOwner>& spaces) {
  if (!regular_profile) {
    return "global_store_unavailable";
  }
  if (space_id.empty()) {
    return "missing_id";
  }
  for (const SpaceOwner& sp : spaces) {
    if (sp.id == space_id) {
      return sp.profile_id == active_profile_id ? std::string()
                                                : std::string("space_not_found");
    }
  }
  return "space_not_found";
}

// The one color everything that shows a Space by a single color uses.
inline std::string SpaceThemeAccent(const SpaceTheme& theme) {
  return theme.points.empty() ? std::string() : theme.points.front().color;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_THEME_POLICY_H_
