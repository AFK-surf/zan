#include "chrome/browser/ui/zan/zan_atc_matcher.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <vector>

namespace zan {

namespace {

std::string_view TrimAscii(std::string_view s) {
  while (!s.empty() &&
         std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  return s;
}

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool StartsWithCaseInsensitive(std::string_view s, std::string_view prefix) {
  if (s.size() < prefix.size()) {
    return false;
  }
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(s[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i]))) {
      return false;
    }
  }
  return true;
}

// Parses a decimal port strictly in [1, 65535]. Returns canonical decimal
// string (no leading zeros) or std::nullopt if invalid.
std::optional<std::string> ParsePort(std::string_view raw_port) {
  if (raw_port.empty()) {
    return std::nullopt;
  }
  uint32_t value = 0;
  for (unsigned char c : raw_port) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    value = value * 10u + static_cast<uint32_t>(c - '0');
    if (value > 65535u) {
      return std::nullopt;
    }
  }
  if (value == 0u) {
    return std::nullopt;
  }
  return std::to_string(value);
}

bool IsValidIpv6Literal(std::string_view bracketed) {
  if (bracketed.size() < 3 || bracketed.front() != '[' ||
      bracketed.back() != ']') {
    return false;
  }
  std::string_view inner = bracketed.substr(1, bracketed.size() - 2);
  bool has_colon = false;
  for (unsigned char c : inner) {
    if (c == ':') {
      has_colon = true;
      continue;
    }
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '.') {
      continue;
    }
    return false;
  }
  return has_colon;
}

bool IsValidHostName(std::string_view host) {
  if (host.empty()) {
    return false;
  }
  if (host.front() == '[') {
    return IsValidIpv6Literal(host);
  }
  if (host.front() == '.' || host.back() == '.') {
    return false;
  }
  bool prev_dot = false;
  for (unsigned char c : host) {
    if (c <= 0x20u || c == 0x7Fu || c == '@' || c == '\\' || c == '/' ||
        c == '?' || c == '#' || c == '*' || c == ':' || c == '[' || c == ']') {
      return false;
    }
    if (c == '.') {
      if (prev_dot) {
        return false;
      }
      prev_dot = true;
    } else {
      prev_dot = false;
    }
  }
  return true;
}

struct ParsedAuthority {
  std::string host;  // lowercased, no trailing dot, no port
  std::string port;  // canonical decimal port or empty
};

std::optional<ParsedAuthority> ParseHostAndPort(std::string_view authority,
                                                int default_port) {
  if (authority.empty()) {
    return std::nullopt;
  }

  std::string host;
  std::string port;
  if (authority.front() == '[') {
    size_t close = authority.find(']');
    if (close == std::string_view::npos) {
      return std::nullopt;
    }
    host = ToLowerAscii(authority.substr(0, close + 1));
    if (close + 1 < authority.size()) {
      if (authority[close + 1] != ':') {
        return std::nullopt;
      }
      auto parsed_port = ParsePort(authority.substr(close + 2));
      if (!parsed_port) {
        return std::nullopt;
      }
      port = std::move(*parsed_port);
    }
  } else if (size_t first_colon = authority.find(':');
             first_colon != std::string_view::npos) {
    // Reject multiple colons outside IPv6 brackets (e.g. "a:b:c").
    if (authority.find(':', first_colon + 1) != std::string_view::npos) {
      return std::nullopt;
    }
    host = ToLowerAscii(authority.substr(0, first_colon));
    auto parsed_port = ParsePort(authority.substr(first_colon + 1));
    if (!parsed_port) {
      return std::nullopt;
    }
    port = std::move(*parsed_port);
  } else {
    host = ToLowerAscii(authority);
  }

  // Strip trailing DNS root dot(s) before validating so "github.com.:8080"
  // normalizes identically to "github.com:8080".
  while (!host.empty() && host.back() == '.') {
    host.pop_back();
  }
  if (!IsValidHostName(host)) {
    return std::nullopt;
  }

  if (!port.empty() && default_port > 0 &&
      port == std::to_string(default_port)) {
    port.clear();
  }

  return ParsedAuthority{std::move(host), std::move(port)};
}

// Resolves RFC 3986 dot-segments ('.' and '..') and maps '\\' to '/' on URL
// paths so uncanonicalized strings like "https://github.com/org/../other" match
// identically to Chromium's GURL canonicalization.
std::string NormalizeUrlPath(std::string_view raw_path) {
  std::vector<std::string> segments;
  size_t i = 0;
  while (i < raw_path.size()) {
    while (i < raw_path.size() && (raw_path[i] == '/' || raw_path[i] == '\\')) {
      ++i;
    }
    if (i >= raw_path.size()) {
      break;
    }
    size_t start = i;
    while (i < raw_path.size() && raw_path[i] != '/' && raw_path[i] != '\\') {
      ++i;
    }
    std::string_view seg = raw_path.substr(start, i - start);
    if (seg == ".") {
      continue;
    }
    if (seg == "..") {
      if (!segments.empty()) {
        segments.pop_back();
      }
      continue;
    }
    segments.emplace_back(seg);
  }
  if (segments.empty()) {
    return "/";
  }
  std::string out;
  for (const std::string& seg : segments) {
    out.push_back('/');
    out += seg;
  }
  return out;
}

struct ParsedUrl {
  std::string host;            // lowercased, no trailing dot, no port
  std::string effective_port;  // explicit port, or "443" (https) / "80" (http)
  std::string path;            // canonical path starting with '/'
};

std::optional<ParsedUrl> ParseHttpUrl(std::string_view raw) {
  std::string_view s = TrimAscii(raw);
  int default_port = 0;
  if (StartsWithCaseInsensitive(s, "https://")) {
    s.remove_prefix(8);
    default_port = 443;
  } else if (StartsWithCaseInsensitive(s, "http://")) {
    s.remove_prefix(7);
    default_port = 80;
  } else {
    return std::nullopt;
  }

  // Split authority from path/query/fragment. Include '\\' as an authority
  // terminator (matching WHATWG URL & Chromium GURL) to prevent backslash
  // authority spoofing like "https://evil.com\\@github.com/".
  size_t delim = s.find_first_of("/?#\\");
  std::string_view authority =
      (delim == std::string_view::npos) ? s : s.substr(0, delim);
  std::string_view rest =
      (delim == std::string_view::npos) ? std::string_view() : s.substr(delim);

  // Guard against userinfo spoofing ("https://github.com@evil.com/").
  if (size_t at = authority.rfind('@'); at != std::string_view::npos) {
    authority = authority.substr(at + 1);
  }
  auto parsed_auth = ParseHostAndPort(authority, default_port);
  if (!parsed_auth) {
    return std::nullopt;
  }

  ParsedUrl out;
  out.host = std::move(parsed_auth->host);
  out.effective_port = parsed_auth->port.empty()
                           ? std::to_string(default_port)
                           : std::move(parsed_auth->port);

  if (rest.empty() || (rest.front() != '/' && rest.front() != '\\')) {
    out.path = "/";
  } else {
    size_t end = rest.find_first_of("?#");
    std::string_view raw_path =
        (end == std::string_view::npos) ? rest : rest.substr(0, end);
    out.path = NormalizeUrlPath(raw_path);
  }
  return out;
}

struct ParsedPattern {
  bool wildcard_subdomains = false;
  std::string host;  // lowercased host without port (and without leading "*.")
  std::string port;  // optional explicit port (e.g. "443", "80", "8080")
  std::string path;  // empty if host-only, else normalized "/prefix"
};

std::optional<ParsedPattern> ParsePattern(std::string_view raw) {
  std::string_view s = TrimAscii(raw);
  if (s.empty()) {
    return std::nullopt;
  }
  // Reject backslashes in rule patterns so authority/path boundaries can never
  // be ambiguous.
  if (s.find('\\') != std::string_view::npos) {
    return std::nullopt;
  }

  int default_port = 0;
  if (StartsWithCaseInsensitive(s, "https://")) {
    s.remove_prefix(8);
    default_port = 443;
  } else if (StartsWithCaseInsensitive(s, "http://")) {
    s.remove_prefix(7);
    default_port = 80;
  } else if (s.find("://") != std::string_view::npos) {
    // Reject non-http(s) schemes in patterns.
    return std::nullopt;
  }

  // Strip query/fragment from pattern.
  if (size_t q = s.find_first_of("?#"); q != std::string_view::npos) {
    s = s.substr(0, q);
  }

  size_t slash = s.find('/');
  std::string_view host_part =
      (slash == std::string_view::npos) ? s : s.substr(0, slash);
  std::string_view path_part =
      (slash == std::string_view::npos) ? std::string_view() : s.substr(slash);

  if (host_part.empty()) {
    return std::nullopt;
  }

  ParsedPattern out;
  if (host_part.size() >= 2 && host_part[0] == '*' && host_part[1] == '.') {
    out.wildcard_subdomains = true;
    host_part.remove_prefix(2);
  }
  if (host_part.empty() || host_part.find('*') != std::string_view::npos ||
      host_part.find('@') != std::string_view::npos) {
    return std::nullopt;
  }
  // Wildcard subdomains are not meaningful on IPv6 literals ("*.[::1]").
  if (out.wildcard_subdomains && host_part.front() == '[') {
    return std::nullopt;
  }

  auto parsed_auth = ParseHostAndPort(host_part, default_port);
  if (!parsed_auth) {
    return std::nullopt;
  }
  out.host = std::move(parsed_auth->host);
  out.port = std::move(parsed_auth->port);

  if (!path_part.empty()) {
    std::string p(path_part);
    // Support standard trailing "/*" prefix glob (e.g. "github.com/org/*"),
    // while rejecting mid-path wildcards ("github.com/a/*/b") or partial
    // segment wildcards ("github.com/org*").
    if (p.size() >= 2 && p[p.size() - 2] == '/' && p.back() == '*') {
      p.erase(p.size() - 2);
    }
    if (p.find('*') != std::string::npos) {
      return std::nullopt;
    }
    while (p.size() > 1 && p.back() == '/') {
      p.pop_back();
    }
    for (unsigned char c : p) {
      if (c <= 0x20u || c == 0x7Fu) {
        return std::nullopt;
      }
    }
    if (p.size() > 1) {
      // Reject empty segments ("//") and dot-segments ("." / "..") in patterns.
      size_t pos = 1;
      while (pos <= p.size()) {
        size_t next = p.find('/', pos);
        size_t len = (next == std::string::npos) ? (p.size() - pos)
                                                 : (next - pos);
        std::string_view seg = std::string_view(p).substr(pos, len);
        if (seg.empty() || seg == "." || seg == "..") {
          return std::nullopt;
        }
        if (next == std::string::npos) {
          break;
        }
        pos = next + 1;
      }
      out.path = std::move(p);
    }
  }
  return out;
}

bool HostMatchesSuffixBoundary(const std::string& host,
                               const std::string& suffix,
                               bool allow_exact) {
  if (host == suffix) {
    return allow_exact;
  }
  if (host.size() <= suffix.size()) {
    return false;
  }
  const size_t prefix_len = host.size() - suffix.size();
  return host[prefix_len - 1] == '.' &&
         host.compare(prefix_len, suffix.size(), suffix) == 0;
}

}  // namespace

std::string NormalizeAtcPattern(std::string_view raw_pattern) {
  auto parsed = ParsePattern(raw_pattern);
  if (!parsed) {
    return std::string();
  }
  std::string out;
  if (parsed->wildcard_subdomains) {
    out += "*.";
  }
  out += parsed->host;
  if (!parsed->port.empty()) {
    out.push_back(':');
    out += parsed->port;
  }
  out += parsed->path;
  return out;
}

bool AtcPatternMatchesUrl(std::string_view pattern, std::string_view url) {
  auto pat = ParsePattern(pattern);
  auto parsed_url = ParseHttpUrl(url);
  if (!pat || !parsed_url) {
    return false;
  }

  if (!HostMatchesSuffixBoundary(parsed_url->host, pat->host,
                                 /*allow_exact=*/!pat->wildcard_subdomains)) {
    return false;
  }
  if (!pat->port.empty() && parsed_url->effective_port != pat->port) {
    return false;
  }

  if (pat->path.empty()) {
    return true;
  }
  if (parsed_url->path == pat->path) {
    return true;
  }
  return parsed_url->path.size() > pat->path.size() &&
         parsed_url->path.compare(0, pat->path.size(), pat->path) == 0 &&
         parsed_url->path[pat->path.size()] == '/';
}

std::optional<size_t> MatchAtcRules(const std::vector<AtcRule>& rules,
                                    std::string_view url) {
  for (size_t i = 0; i < rules.size(); ++i) {
    if (!rules[i].enabled) {
      continue;
    }
    if (AtcPatternMatchesUrl(rules[i].pattern, url)) {
      return i;
    }
  }
  return std::nullopt;
}

}  // namespace zan
