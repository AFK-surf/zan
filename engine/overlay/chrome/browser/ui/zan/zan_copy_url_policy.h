#ifndef CHROME_BROWSER_UI_ZAN_ZAN_COPY_URL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_COPY_URL_POLICY_H_

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace zan {

namespace copy_url_detail {

constexpr char AsciiLower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

constexpr bool AsciiCaseInsensitiveEquals(std::string_view a,
                                          std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (AsciiLower(a[i]) != AsciiLower(b[i])) {
      return false;
    }
  }
  return true;
}

constexpr bool AsciiCaseInsensitiveStartsWith(
    std::string_view text,
    std::string_view prefix) noexcept {
  if (text.size() < prefix.size()) {
    return false;
  }
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (AsciiLower(text[i]) != AsciiLower(prefix[i])) {
      return false;
    }
  }
  return true;
}

constexpr bool AsciiCaseInsensitiveEndsWith(
    std::string_view text,
    std::string_view suffix) noexcept {
  if (text.size() < suffix.size()) {
    return false;
  }
  const size_t offset = text.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    if (AsciiLower(text[offset + i]) != AsciiLower(suffix[i])) {
      return false;
    }
  }
  return true;
}

// Returns the byte offset immediately after "http://" or "https://"
// (case-insensitive), or 0 for any other scheme or malformed input.
constexpr size_t HttpSchemeEnd(std::string_view url) noexcept {
  constexpr std::string_view kHttp = "http://";
  constexpr std::string_view kHttps = "https://";
  if (AsciiCaseInsensitiveStartsWith(url, kHttps)) {
    return kHttps.size();
  }
  if (AsciiCaseInsensitiveStartsWith(url, kHttp)) {
    return kHttp.size();
  }
  return 0;
}

// Extracts the host from an http(s) URL authority, stripping optional
// userinfo@, :port, and trailing FQDN dots.
constexpr std::string_view ExtractHttpHost(std::string_view url,
                                           size_t scheme_end) noexcept {
  const size_t authority_end = url.find_first_of("/?#", scheme_end);
  std::string_view authority =
      authority_end == std::string_view::npos
          ? url.substr(scheme_end)
          : url.substr(scheme_end, authority_end - scheme_end);
  if (authority.empty()) {
    return {};
  }
  const size_t at_pos = authority.rfind('@');
  if (at_pos != std::string_view::npos) {
    authority = authority.substr(at_pos + 1);
  }
  if (authority.empty()) {
    return {};
  }
  std::string_view host = authority;
  if (authority.front() == '[') {
    const size_t close_bracket = authority.find(']');
    if (close_bracket == std::string_view::npos) {
      return {};
    }
    host = authority.substr(0, close_bracket + 1);
  } else {
    const size_t colon = authority.find(':');
    if (colon != std::string_view::npos) {
      host = authority.substr(0, colon);
    }
  }
  while (!host.empty() && host.back() == '.') {
    host.remove_suffix(1);
  }
  return host;
}

// Returns true when `host` equals `domain` or is a dot-delimited subdomain of
// `domain` (case-insensitive ASCII).
constexpr bool HostMatchesDomain(std::string_view host,
                                 std::string_view domain) noexcept {
  if (AsciiCaseInsensitiveEquals(host, domain)) {
    return true;
  }
  return host.size() > domain.size() &&
         host[host.size() - domain.size() - 1] == '.' &&
         AsciiCaseInsensitiveEndsWith(host, domain);
}

// High-confidence cross-site ad/marketing tracking parameter keys.
// Ambiguous keys that collide with business/auth/storage parameters (such as
// `si` on Azure Storage SAS URLs, `ref_url`/`ref_src` on login/redirect
// callbacks, or `s_cid`) are intentionally excluded from this global list.
inline constexpr std::array<std::string_view, 23> kGlobalTrackingParamKeys = {
    "_hsenc",
    "_hsmi",
    "dclid",
    "fbclid",
    "gbraid",
    "gclid",
    "igshid",
    "mc_cid",
    "mc_eid",
    "mkt_tok",
    "msclkid",
    "oly_anon_id",
    "oly_enc_id",
    "rb_clickid",
    "spm",
    "ttclid",
    "twclid",
    "vd_source",
    "vero_id",
    "wbraid",
    "wickedid",
    "yclid",
    "zanpid",
};

constexpr bool IsHostScopedTrackingParamKey(std::string_view host,
                                            std::string_view key) noexcept {
  if (host.empty() || key.empty()) {
    return false;
  }
  // `si` is a share identifier on YouTube/Spotify, but a required stored access
  // policy identifier on Azure Storage SAS URLs (?sv=...&si=...&sr=...&sig=...).
  if (AsciiCaseInsensitiveEquals(key, "si")) {
    return HostMatchesDomain(host, "youtube.com") ||
           AsciiCaseInsensitiveEquals(host, "youtu.be") ||
           AsciiCaseInsensitiveEquals(host, "open.spotify.com") ||
           AsciiCaseInsensitiveEquals(host, "spotify.link");
  }
  // `ref_src` / `ref_url` are embed/share referral params on Twitter/X/Reddit,
  // but may carry login/redirect callbacks on general business domains.
  if (AsciiCaseInsensitiveEquals(key, "ref_src") ||
      AsciiCaseInsensitiveEquals(key, "ref_url")) {
    return HostMatchesDomain(host, "twitter.com") ||
           HostMatchesDomain(host, "x.com") ||
           HostMatchesDomain(host, "reddit.com");
  }
  return false;
}

}  // namespace copy_url_detail

// Returns true when `key` is a known global cross-site tracking query
// parameter (case-insensitive ASCII match). Never matches common
// application/business parameters such as q, id, v, t, p, page, tab, code,
// state, redirect, lang, si, ref_url, ref_src, or s_cid.
constexpr bool IsTrackingParamKey(std::string_view key) noexcept {
  if (key.empty()) {
    return false;
  }
  constexpr std::string_view kUtmPrefix = "utm_";
  if (key.size() > kUtmPrefix.size() &&
      copy_url_detail::AsciiCaseInsensitiveStartsWith(key, kUtmPrefix)) {
    return true;
  }
  for (const std::string_view tracking_key :
       copy_url_detail::kGlobalTrackingParamKeys) {
    if (copy_url_detail::AsciiCaseInsensitiveEquals(key, tracking_key)) {
      return true;
    }
  }
  return false;
}

// Returns true when `key` should be stripped for `host` (either a global
// tracking parameter or a host-scoped share/referral parameter).
constexpr bool IsTrackingParamKeyForHost(std::string_view host,
                                         std::string_view key) noexcept {
  return IsTrackingParamKey(key) ||
         copy_url_detail::IsHostScopedTrackingParamKey(host, key);
}

// Strips known cross-site and host-scoped tracking query parameters from
// http:// and https:// URLs for Super Copy (Cmd+Shift+C / Ctrl+Shift+C and
// Copy URL / Copy Links actions).
//
// Guarantees:
// - Fail-open: non-http(s) schemes (about:, file:, chrome:, data:, mailto:,
//   etc.), empty strings, and malformed URLs are returned verbatim.
// - Preserves original scheme/host/path, non-tracking parameter order and
//   percent-encoding, and #fragment verbatim.
// - Removes the trailing '?' if all query parameters were stripped.
// - Returns the input verbatim when no tracking parameters are present.
inline std::string StripTrackingParams(std::string_view url) {
  const size_t scheme_end = copy_url_detail::HttpSchemeEnd(url);
  if (scheme_end == 0) {
    return std::string(url);
  }

  // Require a non-empty authority immediately after "http://" or "https://".
  const size_t authority_end = url.find_first_of("/?#", scheme_end);
  if (authority_end == scheme_end) {
    return std::string(url);
  }

  const std::string_view host = copy_url_detail::ExtractHttpHost(url, scheme_end);

  // Split #fragment before locating '?' so '?' inside a fragment is untouched.
  const size_t hash_pos = url.find('#');
  const std::string_view before_hash =
      hash_pos == std::string_view::npos ? url : url.substr(0, hash_pos);
  const std::string_view fragment =
      hash_pos == std::string_view::npos ? std::string_view{}
                                         : url.substr(hash_pos);

  const size_t query_pos = before_hash.find('?');
  if (query_pos == std::string_view::npos) {
    return std::string(url);
  }

  const std::string_view prefix = before_hash.substr(0, query_pos);
  const std::string_view query = before_hash.substr(query_pos + 1);
  if (query.empty()) {
    return std::string(url);
  }

  bool stripped_any = false;
  std::string kept_query;
  kept_query.reserve(query.size());

  size_t pos = 0;
  while (pos <= query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string_view part =
        amp == std::string_view::npos ? query.substr(pos)
                                      : query.substr(pos, amp - pos);
    const size_t eq = part.find('=');
    const std::string_view key =
        eq == std::string_view::npos ? part : part.substr(0, eq);

    if (IsTrackingParamKeyForHost(host, key)) {
      stripped_any = true;
    } else if (!part.empty()) {
      if (!kept_query.empty()) {
        kept_query.push_back('&');
      }
      kept_query.append(part);
    }

    if (amp == std::string_view::npos) {
      break;
    }
    pos = amp + 1;
  }

  if (!stripped_any) {
    return std::string(url);
  }

  std::string out;
  out.reserve(prefix.size() + (kept_query.empty() ? 0 : kept_query.size() + 1) +
              fragment.size());
  out.append(prefix);
  if (!kept_query.empty()) {
    out.push_back('?');
    out.append(kept_query);
  }
  out.append(fragment);
  return out;
}

// Alias for single-URL cleaning at copy entry points.
inline std::string CleanCopyUrl(std::string_view url) {
  return StripTrackingParams(url);
}

// Cleans newline-separated URL lines (e.g., multi-select Copy Links),
// applying CleanCopyUrl to each line while preserving order, line endings,
// and non-http(s) lines verbatim.
inline std::string CleanCopyUrlLines(std::string_view text) {
  if (text.find('\n') == std::string_view::npos) {
    return CleanCopyUrl(text);
  }
  std::string out;
  out.reserve(text.size());
  size_t pos = 0;
  while (pos <= text.size()) {
    const size_t nl = text.find('\n', pos);
    std::string_view line =
        nl == std::string_view::npos ? text.substr(pos)
                                     : text.substr(pos, nl - pos);
    const bool has_cr = !line.empty() && line.back() == '\r';
    if (has_cr) {
      line.remove_suffix(1);
    }
    out.append(CleanCopyUrl(line));
    if (has_cr) {
      out.push_back('\r');
    }
    if (nl == std::string_view::npos) {
      break;
    }
    out.push_back('\n');
    pos = nl + 1;
  }
  return out;
}

// Resolves the clipboard text for a sidebar `copyText` RPC payload.
// Generic `copyText` calls (e.g. calculator results or plain text without
// `clean_url` / `clean_url_lines`) are returned verbatim without rewriting.
inline std::string ResolveSidebarCopyText(std::string_view text,
                                          bool clean_url,
                                          bool clean_url_lines) {
  if (clean_url_lines) {
    return CleanCopyUrlLines(text);
  }
  if (clean_url) {
    return CleanCopyUrl(text);
  }
  return std::string(text);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_COPY_URL_POLICY_H_
