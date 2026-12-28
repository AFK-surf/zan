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

// Whether a window may edit `space_id`: only a regular (not
// off-the-record, not Guest) window, and only a Space of the Profile it shows.
// A Space deleted meanwhile (by another window) is not found; one deleted after
// this check stays deleted, as the write patches the item and never upserts it.
// Returns "" when allowed, else the error code.
inline std::string SpaceWriteRefusal(bool regular_profile,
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

// A Space's icon, as the shell draws it
// beside the Space's name: "icon:<name>" (a glyph of the shell's own set:
// lower-case letters and digits, single inner dashes), or one emoji sequence
// (UTF-8, at most kMaxSpaceIconCodePoints code points): emoji joined by U+200D,
// each a pictograph with an optional U+FE0F and skin tone, a keycap
// ([0-9#*] U+FE0F? U+20E3), a pair of regional indicators (a flag), or a black
// flag and its tag letters. Anything else (words, controls, spaces, bidi or
// other invisible marks, a lone joiner or selector) is refused.
inline constexpr size_t kMaxSpaceIconBytes = 64;
inline constexpr size_t kMaxSpaceIconGlyphName = 40;
inline constexpr size_t kMaxSpaceIconCodePoints = 16;

namespace space_theme_detail {

// The code point starting at `s[*i]` (advancing `*i`), or -1 where the bytes
// are not shortest-form UTF-8 of a scalar value.
constexpr long NextCodePoint(std::string_view s, size_t* i) noexcept {
  const auto b = static_cast<unsigned char>(s[*i]);
  size_t n = b < 0x80 ? 0 : (b & 0xE0) == 0xC0 ? 1 : (b & 0xF0) == 0xE0 ? 2
             : (b & 0xF8) == 0xF0 ? 3 : 4;
  // (its continuation bytes must all be there: `*i` is before the end)
  if (n == 4 || n >= s.size() - *i) {
    return -1;
  }
  long cp = n == 0 ? b : b & (0x3F >> n);
  for (size_t k = 1; k <= n; ++k) {
    const auto c = static_cast<unsigned char>(s[*i + k]);
    if ((c & 0xC0) != 0x80) {
      return -1;
    }
    cp = (cp << 6) | (c & 0x3F);
  }
  const long least = n == 0 ? 0 : n == 1 ? 0x80 : n == 2 ? 0x800 : 0x10000;
  if (cp < least || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    return -1;
  }
  *i += n + 1;
  return cp;
}

constexpr bool In(long cp, long lo, long hi) { return cp >= lo && cp <= hi; }
constexpr bool IsRegional(long cp) { return In(cp, 0x1F1E6, 0x1F1FF); }
constexpr bool IsSkinTone(long cp) { return In(cp, 0x1F3FB, 0x1F3FF); }
constexpr bool IsTagLetter(long cp) { return In(cp, 0xE0020, 0xE007E); }
constexpr bool IsKeycapBase(long cp) {
  return In(cp, '0', '9') || cp == '#' || cp == '*';
}

// A pictograph an emoji element starts with (Unicode's emoji blocks and the
// symbols outside them that are emoji), not a modifier or flag part.
constexpr bool IsPictograph(long cp) noexcept {
  return cp == 0xA9 || cp == 0xAE || cp == 0x203C || cp == 0x2049 ||
         cp == 0x2122 || cp == 0x2139 || In(cp, 0x2194, 0x2199) ||
         In(cp, 0x21A9, 0x21AA) || In(cp, 0x231A, 0x231B) || cp == 0x2328 ||
         cp == 0x23CF || In(cp, 0x23E9, 0x23F3) || In(cp, 0x23F8, 0x23FA) ||
         cp == 0x24C2 || In(cp, 0x25AA, 0x25AB) || cp == 0x25B6 ||
         cp == 0x25C0 || In(cp, 0x25FB, 0x25FE) || In(cp, 0x2600, 0x27BF) ||
         In(cp, 0x2934, 0x2935) || In(cp, 0x2B05, 0x2B07) ||
         In(cp, 0x2B1B, 0x2B1C) || cp == 0x2B50 || cp == 0x2B55 ||
         cp == 0x3030 || cp == 0x303D || cp == 0x3297 || cp == 0x3299 ||
         (In(cp, 0x1F000, 0x1FAFF) && !IsRegional(cp) && !IsSkinTone(cp));
}

// Reads one emoji element of `cps` from `*i` (advancing it); false if none.
inline bool EmojiElement(const std::vector<long>& cps, size_t* i) {
  const size_t n = cps.size();
  const auto at = [&](size_t k) { return k < n ? cps[k] : -1L; };
  const long c = at(*i);
  if (IsKeycapBase(c)) {
    size_t k = *i + 1 + (at(*i + 1) == 0xFE0F ? 1 : 0);
    if (at(k) != 0x20E3) {
      return false;
    }
    *i = k + 1;
    return true;
  }
  if (IsRegional(c)) {
    if (!IsRegional(at(*i + 1))) {
      return false;
    }
    *i += 2;
    return true;
  }
  if (c == 0x1F3F4 && IsTagLetter(at(*i + 1))) {
    size_t k = *i + 1;
    while (IsTagLetter(at(k))) {
      ++k;
    }
    if (at(k) != 0xE007F) {
      return false;
    }
    *i = k + 1;
    return true;
  }
  if (!IsPictograph(c)) {
    return false;
  }
  *i += 1 + (at(*i + 1) == 0xFE0F ? 1 : 0);
  *i += IsSkinTone(at(*i)) ? 1 : 0;
  return true;
}

}  // namespace space_theme_detail

// `raw` as the Space keeps it, or "" when it is not an icon to keep.
inline std::string NormalizeSpaceIcon(std::string_view raw) {
  if (raw.empty() || raw.size() > kMaxSpaceIconBytes) {
    return std::string();
  }
  constexpr std::string_view kGlyph = "icon:";
  if (raw.starts_with(kGlyph)) {
    const std::string_view name = raw.substr(kGlyph.size());
    if (name.empty() || name.size() > kMaxSpaceIconGlyphName ||
        name.front() == '-' || name.back() == '-' ||
        name.find("--") != std::string_view::npos) {
      return std::string();
    }
    for (char c : name) {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
        return std::string();
      }
    }
    return std::string(raw);
  }
  std::vector<long> cps;
  for (size_t i = 0; i < raw.size();) {
    const long cp = space_theme_detail::NextCodePoint(raw, &i);
    if (cp < 0 || cps.size() == kMaxSpaceIconCodePoints) {
      return std::string();
    }
    cps.push_back(cp);
  }
  // Elements joined by U+200D, a joiner never first, last or doubled.
  size_t i = 0;
  if (!space_theme_detail::EmojiElement(cps, &i)) {
    return std::string();
  }
  while (i < cps.size()) {
    if (cps[i] != 0x200D) {
      return std::string();
    }
    ++i;
    if (!space_theme_detail::EmojiElement(cps, &i)) {
      return std::string();
    }
  }
  return std::string(raw);
}

// Count Unicode scalars after trimming the same ASCII whitespace as creation.
inline constexpr size_t kMaxSpaceNameCodePoints = 128;

inline std::string ValidateSpaceName(std::string& name) {
  constexpr std::string_view kWhitespace = " \t\n\v\f\r";
  const size_t first = name.find_first_not_of(kWhitespace);
  if (first == std::string::npos) {
    return "missing_name";
  }
  name.erase(name.find_last_not_of(kWhitespace) + 1);
  name.erase(0, first);
  size_t count = 0;
  for (size_t i = 0; i < name.size();) {
    if (space_theme_detail::NextCodePoint(name, &i) < 0) {
      return "invalid_name";
    }
    if (++count > kMaxSpaceNameCodePoints) {
      return "name_too_long";
    }
  }
  return {};
}

// Absent fields stay unchanged. Only an explicit empty icon restores the default.
inline std::string ValidateSpaceEdit(std::string* name, const std::string* icon) {
  if (!name && !icon) {
    return "missing_fields";
  }
  if (icon && !icon->empty() && NormalizeSpaceIcon(*icon).empty()) {
    return "invalid_icon";
  }
  return name ? ValidateSpaceName(*name) : std::string();
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_THEME_POLICY_H_
