#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_POLICY_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

inline constexpr size_t kMaxAtcRules = 500;
inline constexpr size_t kMaxAtcConditionsPerRule = 32;
inline constexpr size_t kMaxAtcPatternBytes = 2048;
inline constexpr size_t kMaxAtcUrlBytes = 16384;

enum class AtcMatchKind { kContains = 0, kEquals, kDomain, kPrefix, kWildcard };

struct AtcCondition {
  AtcMatchKind kind = AtcMatchKind::kContains;
  std::string pattern;
};

struct AtcRule {
  std::string id;
  std::string target_space_id;
  std::string target_space_name;
  bool enabled = true;
  std::vector<AtcCondition> conditions;
};

struct AtcSpace {
  std::string id;
  std::string name;
  std::string profile_id;
};

struct AtcRouteDecision {
  std::string rule_id;
  std::string space_id;
  std::string profile_id;
};

namespace atc_detail {

inline char AsciiLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c; }

inline std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) out.push_back(AsciiLower(c));
  return out;
}

inline std::string_view TrimAscii(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
  return s;
}

inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
  return true;
}

inline bool HasControlChars(std::string_view s) {
  for (char c : s) { const unsigned char u = static_cast<unsigned char>(c); if (u < 32 || u == 127) return true; }
  return false;
}

inline std::string_view StripHttpScheme(std::string_view url) {
  const size_t pos = url.find("://");
  return pos == std::string_view::npos ? url : url.substr(pos + 3);
}

inline std::string ExtractLowerHost(std::string_view url) {
  std::string_view rest = StripHttpScheme(url);
  if (const size_t slash = rest.find_first_of("/?#"); slash != std::string_view::npos) rest = rest.substr(0, slash);
  if (const size_t at = rest.rfind('@'); at != std::string_view::npos) rest = rest.substr(at + 1);
  if (rest.empty()) return {};
  if (rest.front() == '[') {
    const size_t close = rest.find(']');
    if (close == std::string_view::npos) return {};
    rest = rest.substr(0, close + 1);
  } else if (const size_t colon = rest.find(':'); colon != std::string_view::npos) {
    rest = rest.substr(0, colon);
  }
  while (!rest.empty() && rest.back() == '.') rest.remove_suffix(1);
  return ToLowerAscii(rest);
}

inline std::string NormalizeTrailingSlash(std::string_view s) {
  std::string out = ToLowerAscii(s);
  if (out.size() > 1 && out.back() == '/') out.pop_back();
  return out;
}

// Strictly linear-time O(n + m) wildcard matcher (`*` = 0+ chars; `?` is literal).
inline bool GlobMatchIgnoreCase(std::string_view pattern, std::string_view text) {
  const std::string p = ToLowerAscii(pattern), t = ToLowerAscii(text);
  const bool lead_star = !p.empty() && p.front() == '*', trail_star = !p.empty() && p.back() == '*';
  std::vector<std::string_view> segs;
  for (size_t i = 0; i < p.size();) {
    while (i < p.size() && p[i] == '*') ++i;
    const size_t s = i;
    while (i < p.size() && p[i] != '*') ++i;
    if (i > s) segs.push_back(std::string_view(p).substr(s, i - s));
  }
  if (segs.empty()) return lead_star || t.empty();
  size_t ti = 0, limit = t.size(), first = 0, last = segs.size();
  if (!lead_star) {
    const std::string_view head = segs[0];
    if (head.size() > t.size() || std::string_view(t).substr(0, head.size()) != head) return false;
    ti = head.size(); first = 1;
    if (first == last) return trail_star || ti == t.size();
  }
  if (!trail_star) {
    const std::string_view tail = segs[last - 1];
    if (tail.size() > t.size() - ti || std::string_view(t).substr(t.size() - tail.size()) != tail) return false;
    limit = t.size() - tail.size(); --last;
  }
  for (size_t s = first; s < last; ++s) {
    const std::string_view seg = segs[s];
    if (ti > limit || seg.size() > limit - ti) return false;
    std::vector<size_t> lps(seg.size(), 0);
    for (size_t i = 1, k = 0; i < seg.size(); ++i) {
      while (k > 0 && seg[i] != seg[k]) k = lps[k - 1];
      lps[i] = (seg[i] == seg[k]) ? ++k : 0;
    }
    bool found = false;
    for (size_t i = ti, k = 0; i < limit; ++i) {
      while (k > 0 && t[i] != seg[k]) k = lps[k - 1];
      if (t[i] == seg[k] && ++k == seg.size()) { ti = i + 1; found = true; break; }
    }
    if (!found) return false;
  }
  return true;
}

}  // namespace atc_detail

inline bool IsValidAtcPattern(std::string_view pattern) {
  const std::string_view trimmed = atc_detail::TrimAscii(pattern);
  return !trimmed.empty() && trimmed.size() <= kMaxAtcPatternBytes && !atc_detail::HasControlChars(trimmed);
}

inline std::optional<AtcMatchKind> ParseAtcMatchKind(std::string_view raw) {
  const std::string lower = atc_detail::ToLowerAscii(atc_detail::TrimAscii(raw));
  if (lower == "contains") return AtcMatchKind::kContains;
  if (lower == "equals" || lower == "exact") return AtcMatchKind::kEquals;
  if (lower == "domain" || lower == "host") return AtcMatchKind::kDomain;
  if (lower == "prefix" || lower == "startswith" || lower == "starts_with") return AtcMatchKind::kPrefix;
  if (lower == "wildcard" || lower == "glob") return AtcMatchKind::kWildcard;
  return std::nullopt;
}

inline std::string_view AtcMatchKindToString(AtcMatchKind kind) {
  switch (kind) {
    case AtcMatchKind::kContains: return "contains";
    case AtcMatchKind::kEquals: return "equals";
    case AtcMatchKind::kDomain: return "domain";
    case AtcMatchKind::kPrefix: return "prefix";
    case AtcMatchKind::kWildcard: return "wildcard";
  }
  return "contains";
}

inline bool IsAtcRoutableUrl(std::string_view url) {
  const std::string_view trimmed = atc_detail::TrimAscii(url);
  if (trimmed.empty() || trimmed.size() > kMaxAtcUrlBytes || atc_detail::HasControlChars(trimmed)) return false;
  const size_t sep = trimmed.find("://");
  if (sep == std::string_view::npos) return false;
  const std::string_view scheme = trimmed.substr(0, sep);
  return (atc_detail::EqualsIgnoreCaseAscii(scheme, "http") || atc_detail::EqualsIgnoreCaseAscii(scheme, "https")) &&
         !atc_detail::ExtractLowerHost(trimmed).empty();
}

inline bool ShouldAllowAtcExternalLink(std::string_view scheme, bool is_untrusted_launch,
                                       bool is_regular_profile, bool has_disqualifying_switch) {
  if (!is_regular_profile || is_untrusted_launch || has_disqualifying_switch) return false;
  return atc_detail::EqualsIgnoreCaseAscii(scheme, "http") || atc_detail::EqualsIgnoreCaseAscii(scheme, "https");
}

inline bool MatchAtcCondition(const AtcCondition& cond, std::string_view url) {
  if (!IsAtcRoutableUrl(url) || !IsValidAtcPattern(cond.pattern)) return false;
  const std::string_view trimmed_url = atc_detail::TrimAscii(url), trimmed_pat = atc_detail::TrimAscii(cond.pattern);
  const std::string_view target = (trimmed_pat.find("://") != std::string_view::npos) ? trimmed_url : atc_detail::StripHttpScheme(trimmed_url);
  switch (cond.kind) {
    case AtcMatchKind::kContains:
      return atc_detail::ToLowerAscii(trimmed_url).find(atc_detail::ToLowerAscii(trimmed_pat)) != std::string::npos;
    case AtcMatchKind::kEquals:
      return atc_detail::NormalizeTrailingSlash(target) == atc_detail::NormalizeTrailingSlash(trimmed_pat);
    case AtcMatchKind::kDomain: {
      const std::string url_host = atc_detail::ExtractLowerHost(trimmed_url);
      if (url_host.empty()) return false;
      std::string_view dp = trimmed_pat;
      if (dp.starts_with("*.")) dp.remove_prefix(2);
      const std::string nd = atc_detail::ExtractLowerHost(dp);
      return !nd.empty() && (url_host == nd || (url_host.size() > nd.size() && url_host[url_host.size() - nd.size() - 1] == '.' && url_host.ends_with(nd)));
    }
    case AtcMatchKind::kPrefix:
      return atc_detail::ToLowerAscii(target).starts_with(atc_detail::ToLowerAscii(trimmed_pat));
    case AtcMatchKind::kWildcard:
      return atc_detail::GlobMatchIgnoreCase(trimmed_pat, target);
  }
  return false;
}

inline std::optional<AtcRouteDecision> ResolveAtcRoute(
    std::string_view url, const std::vector<AtcRule>& rules, const std::vector<AtcSpace>& spaces) {
  if (!IsAtcRoutableUrl(url) || rules.empty() || spaces.empty()) return std::nullopt;
  auto find_space = [&](const AtcRule& r) -> const AtcSpace* {
    if (!r.target_space_id.empty()) {
      for (const AtcSpace& sp : spaces) if (sp.id == r.target_space_id) return &sp;
      return nullptr;
    }
    if (!r.target_space_name.empty()) {
      for (const AtcSpace& sp : spaces) if (!sp.id.empty() && atc_detail::EqualsIgnoreCaseAscii(sp.name, r.target_space_name)) return &sp;
    }
    return nullptr;
  };
  size_t inspected = 0;
  for (const AtcRule& r : rules) {
    if (++inspected > kMaxAtcRules) break;
    if (!r.enabled || r.conditions.empty() || r.conditions.size() > kMaxAtcConditionsPerRule) continue;
    const AtcSpace* target = find_space(r);
    if (!target || target->id.empty()) continue;
    bool all_match = true;
    for (const AtcCondition& c : r.conditions) if (!MatchAtcCondition(c, url)) { all_match = false; break; }
    if (all_match) return AtcRouteDecision{r.id, target->id, target->profile_id.empty() ? std::string("Default") : target->profile_id};
  }
  return std::nullopt;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ATC_ROUTING_POLICY_H_
