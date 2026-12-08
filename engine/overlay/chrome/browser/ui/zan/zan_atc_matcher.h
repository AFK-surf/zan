#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ATC_MATCHER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ATC_MATCHER_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

struct AtcRule {
  std::string id;
  std::string pattern;
  std::string target_space_id;
  std::string target_profile_id;
  bool enabled = true;
};

// Pure, allocation-light Air Traffic Control matcher (standard C++20 only).
// Matches http(s) URLs against Arc-style domain/wildcard/path rules with strict
// host-label ('.') and path-segment ('/') boundaries, dot-segment path
// resolution, backslash authority safety, numeric port validation (1..65535),
// and userinfo spoofing protection ("https://github.com@evil.com/" -> evil.com).
bool AtcPatternMatchesUrl(std::string_view pattern, std::string_view url);

// Returns the index of the first enabled rule matching `url`, or std::nullopt.
std::optional<size_t> MatchAtcRules(const std::vector<AtcRule>& rules,
                                    std::string_view url);

// Normalizes a user-entered rule pattern (trimmed, http(s) scheme stripped,
// default scheme port stripped, host lowercased, optional trailing "/*"
// stripped). Returns empty string if the pattern is invalid.
std::string NormalizeAtcPattern(std::string_view raw_pattern);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ATC_MATCHER_H_
