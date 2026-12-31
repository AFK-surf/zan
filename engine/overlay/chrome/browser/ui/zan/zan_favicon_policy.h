#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_POLICY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace zan {

inline constexpr int kMaxFaviconInputDimension = 1024, kMaxFaviconPushDimension = 64;
inline constexpr int64_t kMaxFaviconInputPixels = int64_t{kMaxFaviconInputDimension} * kMaxFaviconInputDimension;
inline constexpr size_t kMaxFaviconPushPngBytes = 256 * 1024, kMaxFaviconHtmlScanBytes = 64 * 1024,
                        kMaxFaviconDataUrlBytes = 64 * 1024, kMaxFaviconRemoteDownloadBytes = 256 * 1024,
                        kMaxConcurrentRemoteFaviconFetches = 8, kMaxQueuedRemoteFaviconFetches = 64,
                        kMaxHtmlFaviconCandidates = 4;
inline constexpr int64_t kFaviconLocalMissCooldownMs = 60 * 1000, kFaviconRemoteFailCooldownMs = 5 * 60 * 1000;

namespace detail {

inline bool IsSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
inline char LowerChar(char ch) { const auto c = static_cast<unsigned char>(ch); return static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c); }
inline std::string AsciiLower(std::string_view s) { std::string o; o.reserve(s.size()); for (char ch : s) o.push_back(LowerChar(ch)); return o; }
inline bool EqCI(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) if (LowerChar(a[i]) != LowerChar(b[i])) return false;
  return true;
}
inline bool StartsCI(std::string_view s, std::string_view p) { return s.size() >= p.size() && EqCI(s.substr(0, p.size()), p); }
inline std::string_view Trim(std::string_view s) {
  while (!s.empty() && IsSpace(s.front())) s.remove_prefix(1);
  while (!s.empty() && IsSpace(s.back())) s.remove_suffix(1);
  return s;
}
inline bool ParsePort(std::string_view port, uint32_t* out) {
  if (port.empty() || port.size() > 5) return false;
  uint32_t v = 0;
  for (char c : port) { if (c < '0' || c > '9') return false; v = v * 10u + static_cast<uint32_t>(c - '0'); }
  if (v == 0 || v > 65535u) return false;
  *out = v; return true;
}
inline std::string NormalizeChromeKey(std::string_view scheme, std::string_view auth) {
  if (const size_t cut = auth.find_first_of("/?#"); cut != std::string_view::npos) auth = auth.substr(0, cut);
  if (const size_t at = auth.rfind('@'); at != std::string_view::npos) auth.remove_prefix(at + 1);
  if (const size_t colon = auth.find(':'); colon != std::string_view::npos) {
    if (scheme != "chrome") return {};
    auth = auth.substr(0, colon);
  }
  while (!auth.empty() && auth.back() == '.') auth.remove_suffix(1);
  if (auth.empty()) return {};
  for (char ch : auth) if (static_cast<unsigned char>(ch) <= 0x20u || static_cast<unsigned char>(ch) >= 0x7Fu) return {};
  std::string h = AsciiLower(auth);
  if (scheme == "chrome" && (h == "newtab" || h == "new-tab-page")) return {};
  return std::string(scheme) + ":" + h;
}
inline std::string DecodeEntities(std::string_view s) {
  std::string out; out.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    if (s[i] == '&') {
      const auto r = s.substr(i);
      if (StartsCI(r, "&amp;")) { out.push_back('&'); i += 5; continue; }
      if (StartsCI(r, "&quot;")) { out.push_back('"'); i += 6; continue; }
      if (StartsCI(r, "&#39;")) { out.push_back('\''); i += 5; continue; }
      if (StartsCI(r, "&apos;")) { out.push_back('\''); i += 6; continue; }
    }
    out.push_back(s[i++]);
  }
  return out;
}
inline int ParseMaxSizePx(std::string_view sizes) {
  int best = 0;
  for (size_t i = 0; i < sizes.size();) {
    while (i < sizes.size() && IsSpace(sizes[i])) ++i;
    const size_t st = i;
    while (i < sizes.size() && !IsSpace(sizes[i])) ++i;
    const auto tok = sizes.substr(st, i - st);
    size_t x = tok.find_first_of("xX");
    uint32_t w = 0, h = 0;
    if (x != std::string_view::npos && x > 0 && x + 1 < tok.size() &&
        ParsePort(tok.substr(0, x), &w) && ParsePort(tok.substr(x + 1), &h))
      best = std::max(best, static_cast<int>(std::max(w, h)));
  }
  return best;
}

}  // namespace detail

// Normalizes an HTTP(S)/chrome-extension/chrome URL or host into the canonical
// site-icon key matching `proto::favicon_host_key` in `ui/packages/proto/favicon.pion` 1:1.
inline std::string NormalizeFaviconHostKey(std::string_view input) {
  input = detail::Trim(input);
  if (input.empty()) return {};
  std::string_view h = input;
  std::string scheme;
  if (const size_t sch = h.find("://"); sch != std::string_view::npos) {
    scheme = detail::AsciiLower(h.substr(0, sch));
    h.remove_prefix(sch + 3);
    if (scheme == "chrome-extension" || scheme == "chrome") return detail::NormalizeChromeKey(scheme, h);
    if (scheme != "http" && scheme != "https") return {};
  } else if (detail::StartsCI(h, "chrome-extension:")) {
    return detail::NormalizeChromeKey("chrome-extension", h.substr(17));
  } else if (detail::StartsCI(h, "chrome:")) {
    return detail::NormalizeChromeKey("chrome", h.substr(7));
  }
  if (const size_t cut = h.find_first_of("/?#"); cut != std::string_view::npos) h = h.substr(0, cut);
  if (const size_t at = h.rfind('@'); at != std::string_view::npos) h.remove_prefix(at + 1);

  std::string_view host_part, port_part;
  bool has_colon = false;
  if (!h.empty() && h.front() == '[') {
    const size_t close = h.find(']');
    if (close == std::string_view::npos) return {};
    host_part = h.substr(0, close + 1);
    const auto rest = h.substr(close + 1);
    if (!rest.empty()) { if (rest.front() != ':') return {}; has_colon = true; port_part = rest.substr(1); }
  } else if (const size_t colon = h.find(':'); colon != std::string_view::npos) {
    has_colon = true; host_part = h.substr(0, colon); port_part = h.substr(colon + 1);
  } else {
    host_part = h;
  }

  std::string port_suffix;
  if (has_colon) {
    if (port_part.empty()) { if (scheme.empty()) return {}; }
    else {
      uint32_t pn = 0;
      if (!detail::ParsePort(port_part, &pn)) return {};
      const bool def = (scheme == "http" && pn == 80u) || (scheme == "https" && pn == 443u);
      if (!def) port_suffix = ":" + std::to_string(pn);
    }
  }
  while (!host_part.empty() && host_part.back() == '.') host_part.remove_suffix(1);
  if (host_part.empty()) return {};
  for (char ch : host_part) if (static_cast<unsigned char>(ch) <= 0x20u || static_cast<unsigned char>(ch) == 0x7Fu) return {};
  std::string out = detail::AsciiLower(host_part);
  if (out.size() > 4 && out.compare(0, 4, "www.") == 0) out.erase(0, 4);
  out.append(port_suffix);
  return out;
}

// Builds the wire/cache key isolating favicons by Profile / OTR scope.
// Uses ASCII Unit Separator (0x1F) so Pion splits scope and already-normalized
// host without running `www.` normalization a second time.
inline std::string MakeScopedFaviconKey(std::string_view scope,
                                        std::string_view normalized_host) {
  if (normalized_host.empty()) {
    return std::string();
  }
  if (scope.empty()) {
    return std::string(normalized_host);
  }
  std::string out;
  out.reserve(scope.size() + 1 + normalized_host.size());
  out.append(scope);
  out.push_back('\x1f');
  out.append(normalized_host);
  return out;
}

// 64-bit FNV-1a lowercase hex digest matching `proto::favicon_hash` in
// `ui/packages/proto/favicon.pion` byte-for-byte.
inline std::string ComputeFaviconHash64Hex(std::span<const uint8_t> bytes) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (uint8_t b : bytes) {
    h ^= static_cast<uint64_t>(b);
    h *= 0x100000001B3ull;
  }
  std::string out(16, '0');
  for (int i = 15; i >= 0; --i) {
    const uint8_t nibble = static_cast<uint8_t>(h & 0xFu);
    out[static_cast<size_t>(i)] =
        static_cast<char>(nibble < 10u ? ('0' + nibble) : ('a' + (nibble - 10u)));
    h >>= 4;
  }
  return out;
}

inline constexpr size_t kMaxFaviconCacheEntries = 512;

struct FaviconDimensions { int width = 0; int height = 0; bool valid = false; bool needs_resize = false; };

struct FaviconRepCandidate {
  float scale = 0.0f;
  int width = 0;
  int height = 0;
};

// Selects the highest-scale representation (breaking ties by largest pixel
// area) so HiDPI 2x/3x reps always win over 1x reps.
inline bool IsBetterFaviconRep(const FaviconRepCandidate& candidate,
                               const FaviconRepCandidate& current_best) {
  if (candidate.width <= 0 || candidate.height <= 0) {
    return false;
  }
  if (current_best.width <= 0 || current_best.height <= 0) {
    return true;
  }
  if (candidate.scale != current_best.scale) {
    return candidate.scale > current_best.scale;
  }
  const int64_t cand_area = int64_t{candidate.width} * candidate.height;
  const int64_t best_area = int64_t{current_best.width} * current_best.height;
  return cand_area > best_area;
}

// Hard decompression-bomb cap <= 1024x1024 (<= 4 MiB RGBA); scales > 64px to 64px.
inline FaviconDimensions ComputeFaviconTargetSize(int width, int height) {
  if (width <= 0 || height <= 0 || width > kMaxFaviconInputDimension ||
      height > kMaxFaviconInputDimension || int64_t{width} * height > kMaxFaviconInputPixels)
    return FaviconDimensions{0, 0, false, false};
  if (width <= kMaxFaviconPushDimension && height <= kMaxFaviconPushDimension)
    return FaviconDimensions{width, height, true, false};
  const int w = (width >= height) ? kMaxFaviconPushDimension
                                  : std::max(1, static_cast<int>((int64_t{width} * kMaxFaviconPushDimension + height / 2) / height));
  const int h = (height > width) ? kMaxFaviconPushDimension
                                 : std::max(1, static_cast<int>((int64_t{height} * kMaxFaviconPushDimension + width / 2) / width));
  return FaviconDimensions{w, h, true, true};
}

// SSRF guard: true for localhost, non-public/intranet names, or private/loopback IPs.
inline bool IsRestrictedFaviconHost(std::string_view host) {
  host = detail::Trim(host);
  while (!host.empty() && host.back() == '.') host.remove_suffix(1);
  if (host.empty()) return true;
  std::string lo = detail::AsciiLower(host);
  if (lo.front() == '[' && lo.back() == ']') lo = lo.substr(1, lo.size() - 2);
  if (lo.empty()) return true;
  if (lo == "localhost" || lo.ends_with(".localhost") || lo.ends_with(".local") ||
      lo.ends_with(".internal") || lo.ends_with(".home.arpa")) return true;
  if (lo.find(':') != std::string::npos) {
    return lo == "::1" || lo == "::" || lo == "0:0:0:0:0:0:0:1" || lo == "0:0:0:0:0:0:0:0" ||
           lo.starts_with("fc") || lo.starts_with("fd") || lo.starts_with("fe8") ||
           lo.starts_with("fe9") || lo.starts_with("fea") || lo.starts_with("feb") ||
           lo.starts_with("ff") || lo.starts_with("::ffff:") ||
           lo.starts_with("0:0:0:0:0:ffff:");
  }
  std::array<uint8_t, 4> ip{};
  size_t pos = 0;
  bool is_v4 = true;
  for (size_t part = 0; part < 4 && is_v4; ++part) {
    const size_t dot = (part < 3) ? lo.find('.', pos) : std::string_view::npos;
    if (part < 3 && dot == std::string_view::npos) { is_v4 = false; break; }
    const auto seg = (dot == std::string_view::npos) ? std::string_view(lo).substr(pos)
                                                     : std::string_view(lo).substr(pos, dot - pos);
    uint32_t v = 0;
    if (seg.empty() || seg.size() > 3) { is_v4 = false; break; }
    for (char c : seg) { if (c < '0' || c > '9') { is_v4 = false; break; } v = v * 10u + static_cast<uint32_t>(c - '0'); }
    if (!is_v4 || v > 255u) { is_v4 = false; break; }
    ip[part] = static_cast<uint8_t>(v);
    if (part < 3) pos = dot + 1;
  }
  if (is_v4) {
    const uint8_t a = ip[0], b = ip[1];
    return a == 0 || a == 10 || a == 127 || a >= 224 || (a == 100 && b >= 64 && b <= 127) ||
           (a == 169 && b == 254) || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
  }
  return lo.find('.') == std::string::npos;
}

inline int DefaultHttpPort(std::string_view scheme) {
  if (detail::EqCI(scheme, "http")) return 80;
  if (detail::EqCI(scheme, "https")) return 443;
  return -1;
}

inline int EffectiveHttpPort(std::string_view scheme, int port) {
  if (port > 0 && port <= 65535) return port;
  return DefaultHttpPort(scheme);
}

inline bool IsSameHttpOrigin(std::string_view a_scheme,
                             std::string_view a_host,
                             int a_port,
                             std::string_view b_scheme,
                             std::string_view b_host,
                             int b_port) {
  const int eff_a = EffectiveHttpPort(a_scheme, a_port);
  const int eff_b = EffectiveHttpPort(b_scheme, b_port);
  if (eff_a <= 0 || eff_b <= 0 || eff_a != eff_b) return false;
  if (!detail::EqCI(a_scheme, b_scheme)) return false;
  const std::string_view ha = detail::Trim(a_host);
  const std::string_view hb = detail::Trim(b_host);
  return !ha.empty() && !hb.empty() && detail::EqCI(ha, hb);
}

// Whether `target` matches `origin` or is a same-host default-port HTTP->HTTPS
// upgrade (e.g. http://nas.local:80 -> https://nas.local:443). HTTPS->HTTP
// downgrades, cross-host targets, and non-default port changes are rejected.
inline bool IsSameOrUpgradedHttpOrigin(std::string_view target_scheme,
                                       std::string_view target_host,
                                       int target_port,
                                       std::string_view origin_scheme,
                                       std::string_view origin_host,
                                       int origin_port) {
  if (IsSameHttpOrigin(target_scheme, target_host, target_port,
                       origin_scheme, origin_host, origin_port)) {
    return true;
  }
  const int eff_target = EffectiveHttpPort(target_scheme, target_port);
  const int eff_origin = EffectiveHttpPort(origin_scheme, origin_port);
  if (!detail::EqCI(origin_scheme, "http") || eff_origin != 80 ||
      !detail::EqCI(target_scheme, "https") || eff_target != 443) {
    return false;
  }
  const std::string_view th = detail::Trim(target_host);
  const std::string_view oh = detail::Trim(origin_host);
  return !th.empty() && !oh.empty() && detail::EqCI(th, oh);
}

// Shared SSRF target policy (favicons and live folders):
// - Only http/https with non-empty host are allowed.
// - Public hosts are allowed.
// - Restricted/local/private/non-unique hosts (including caller-flagged
//   net::IsLocalhost / net::IsHostnameNonUnique via `extra_restricted`) are
//   allowed ONLY when same-origin with the user-supplied origin or a same-host
//   default-port HTTP->HTTPS upgrade (http:80 -> https:443).
inline bool IsAllowedRemoteTarget(std::string_view target_scheme,
                                  std::string_view target_host,
                                  int target_port,
                                  std::string_view origin_scheme,
                                  std::string_view origin_host,
                                  int origin_port,
                                  bool extra_restricted = false) {
  if (DefaultHttpPort(target_scheme) <= 0) return false;
  const std::string_view th = detail::Trim(target_host);
  if (th.empty()) return false;
  if (!extra_restricted && !IsRestrictedFaviconHost(th)) return true;
  return IsSameOrUpgradedHttpOrigin(target_scheme, th, target_port,
                                    origin_scheme, origin_host, origin_port);
}

inline bool IsSafeFaviconDataUrl(std::string_view url) {
  if (url.size() > kMaxFaviconDataUrlBytes || !detail::StartsCI(url, "data:image/")) return false;
  const size_t comma = url.find(',');
  if (comma == std::string_view::npos || comma <= 11 || comma + 1 >= url.size()) return false;
  const auto meta = url.substr(11, comma - 11);
  const auto sub = (meta.find(';') == std::string_view::npos) ? meta : meta.substr(0, meta.find(';'));
  return detail::EqCI(sub, "png") || detail::EqCI(sub, "x-icon") || detail::EqCI(sub, "vnd.microsoft.icon") ||
         detail::EqCI(sub, "webp") || detail::EqCI(sub, "jpeg") || detail::EqCI(sub, "jpg") ||
         detail::EqCI(sub, "gif") || detail::EqCI(sub, "bmp");
}

// Pure C++20 HTML `<head>` `<link rel="icon|shortcut icon|apple-touch-icon">` extractor.
inline std::vector<std::string> ExtractHtmlFaviconCandidates(std::string_view html) {
  if (html.size() > kMaxFaviconHtmlScanBytes) html = html.substr(0, kMaxFaviconHtmlScanBytes);
  struct Cand { int score = 0; std::string href; };
  std::vector<Cand> found;
  for (size_t i = 0, n = html.size(); i < n;) {
    const size_t lt = html.find('<', i);
    if (lt == std::string_view::npos || lt + 1 >= n) break;
    if (html.substr(lt).starts_with("<!--")) {
      const size_t ec = html.find("-->", lt + 4);
      if (ec == std::string_view::npos) break;
      i = ec + 3; continue;
    }
    size_t p = lt + 1;
    const bool closing = (p < n && html[p] == '/');
    if (closing) ++p;
    const size_t ns = p;
    while (p < n && !detail::IsSpace(html[p]) && html[p] != '>' && html[p] != '/') ++p;
    const auto tag = html.substr(ns, p - ns);
    if ((closing && detail::EqCI(tag, "head")) || (!closing && detail::EqCI(tag, "body"))) break;
    if (!closing && (detail::EqCI(tag, "script") || detail::EqCI(tag, "style"))) {
      const std::string end_tag = "</" + detail::AsciiLower(tag);
      size_t s = p; bool ok = false;
      while (s < n) {
        const size_t nl = html.find('<', s);
        if (nl == std::string_view::npos) break;
        if (detail::StartsCI(html.substr(nl), end_tag)) {
          const size_t gt = html.find('>', nl + end_tag.size());
          i = (gt == std::string_view::npos) ? n : (gt + 1); ok = true; break;
        }
        s = nl + 1;
      }
      if (!ok) break;
      continue;
    }
    const size_t as = p; char q = '\0'; bool saw_gt = false;
    while (p < n) {
      if (q != '\0') { if (html[p] == q) q = '\0'; }
      else if (html[p] == '"' || html[p] == '\'') q = html[p];
      else if (html[p] == '>') { saw_gt = true; break; }
      ++p;
    }
    if (!saw_gt) break;
    const auto attrs = html.substr(as, p - as);
    i = p + 1;
    if (closing || !detail::EqCI(tag, "link")) continue;

    std::string_view rel_v, href_v, type_v, sizes_v;
    for (size_t ap = 0; ap < attrs.size();) {
      while (ap < attrs.size() && (detail::IsSpace(attrs[ap]) || attrs[ap] == '/')) ++ap;
      if (ap >= attrs.size()) break;
      const size_t ks = ap;
      while (ap < attrs.size() && !detail::IsSpace(attrs[ap]) && attrs[ap] != '=' && attrs[ap] != '/') ++ap;
      const auto k = attrs.substr(ks, ap - ks);
      while (ap < attrs.size() && detail::IsSpace(attrs[ap])) ++ap;
      std::string_view v;
      if (ap < attrs.size() && attrs[ap] == '=') {
        ++ap;
        while (ap < attrs.size() && detail::IsSpace(attrs[ap])) ++ap;
        if (ap < attrs.size() && (attrs[ap] == '"' || attrs[ap] == '\'')) {
          const char aq = attrs[ap++]; const size_t vs = ap;
          while (ap < attrs.size() && attrs[ap] != aq) ++ap;
          v = attrs.substr(vs, ap - vs);
          if (ap < attrs.size()) ++ap;
        } else {
          const size_t vs = ap;
          while (ap < attrs.size() && !detail::IsSpace(attrs[ap])) ++ap;
          v = attrs.substr(vs, ap - vs);
        }
      }
      if (detail::EqCI(k, "rel")) rel_v = v; else if (detail::EqCI(k, "href")) href_v = v;
      else if (detail::EqCI(k, "type")) type_v = v; else if (detail::EqCI(k, "sizes")) sizes_v = v;
    }
    if (rel_v.empty() || href_v.empty() || detail::StartsCI(detail::Trim(type_v), "image/svg")) continue;
    bool is_icon = false, is_touch = false;
    for (size_t rp = 0; rp < rel_v.size();) {
      while (rp < rel_v.size() && detail::IsSpace(rel_v[rp])) ++rp;
      const size_t ts = rp;
      while (rp < rel_v.size() && !detail::IsSpace(rel_v[rp])) ++rp;
      const auto tok = rel_v.substr(ts, rp - ts);
      if (detail::EqCI(tok, "icon")) is_icon = true;
      else if (detail::EqCI(tok, "apple-touch-icon") || detail::EqCI(tok, "apple-touch-icon-precomposed")) is_touch = true;
    }
    if (!is_icon && !is_touch) continue;
    std::string href = detail::DecodeEntities(detail::Trim(href_v));
    const auto path = (href.find_first_of("?#") == std::string::npos) ? std::string_view(href)
                                                                      : std::string_view(href).substr(0, href.find_first_of("?#"));
    if (href.empty() || (path.size() >= 4 && detail::EqCI(path.substr(path.size() - 4), ".svg"))) continue;
    const size_t colon = href.find(':'), sep = href.find_first_of("/?#");
    if (colon != std::string::npos && (sep == std::string::npos || colon < sep)) {
      if (detail::StartsCI(href, "data:")) { if (!IsSafeFaviconDataUrl(href)) continue; }
      else if (!detail::StartsCI(href, "http://") && !detail::StartsCI(href, "https://")) continue;
    }
    const int sz = detail::ParseMaxSizePx(sizes_v);
    const int score = is_icon ? ((sz >= 32 && sz <= 192) ? (300 + std::min(sz, 128)) : (sz > 192 ? 260 : (sz == 0 ? 220 : 150 + sz)))
                              : (sz >= 64 ? 280 : 240);
    found.push_back(Cand{score, std::move(href)});
  }
  std::stable_sort(found.begin(), found.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
  std::vector<std::string> out;
  for (auto& c : found) {
    if (std::find(out.begin(), out.end(), c.href) == out.end()) {
      out.push_back(std::move(c.href));
      if (out.size() >= kMaxHtmlFaviconCandidates) break;
    }
  }
  return out;
}

class ExtensionIconFlightTracker {
 public:
  uint64_t TryBegin(const std::string& scope, const std::string& hk) {
    const std::string ck = (scope.empty() || hk.empty()) ? std::string() : MakeScopedFaviconKey(scope, hk);
    if (ck.empty() || in_flight_.contains(ck)) return 0;
    if (in_flight_.size() >= kMaxFaviconCacheEntries) in_flight_.clear();
    return in_flight_[ck] = next_gen_++;
  }
  bool Complete(const std::string& scope, const std::string& hk, uint64_t gen) {
    if (scope.empty() || hk.empty() || gen == 0) return false;
    auto it = in_flight_.find(MakeScopedFaviconKey(scope, hk));
    if (it == in_flight_.end() || it->second != gen) return false;
    in_flight_.erase(it); return true;
  }
  void InvalidateScope(const std::string& scope) {
    if (scope.empty()) return;
    const std::string prefix = scope + "\x1f";
    for (auto it = in_flight_.begin(); it != in_flight_.end();)
      it = it->first.starts_with(prefix) ? in_flight_.erase(it) : std::next(it);
  }
  void InvalidateAll() { in_flight_.clear(); }
  bool IsInFlight(const std::string& scope, const std::string& hk) const { return in_flight_.contains(MakeScopedFaviconKey(scope, hk)); }
 private:
  uint64_t next_gen_ = 1;
  std::unordered_map<std::string, uint64_t> in_flight_;
};

inline constexpr size_t kMaxFolderFaviconPrefetches =
    kMaxQueuedRemoteFaviconFetches;
inline constexpr size_t kMaxArchivedFaviconPrefetches = 16;

struct StoredFaviconHost {
  std::vector<std::string> urls;
  std::vector<std::string> remote_urls;
};
using StoredFaviconHosts = std::unordered_map<std::string, StoredFaviconHost>;

struct FaviconPrefetchFolder {
  bool in_active_space;
  bool collapsed;
  bool newly_expanded;
  std::vector<std::string_view> urls;
  bool is_live = false;
};

struct StoredFaviconPrefetchPlan {
  struct Request {
    std::string_view url;
    bool allow_remote;
  };

  StoredFaviconHosts stored_hosts;
  std::vector<Request> requests;
};

// URL views borrow from the caller's validated URL strings. Archived entries
// are oldest first, with empty slots for invalid entries.
inline StoredFaviconPrefetchPlan PlanStoredFaviconPrefetch(
    std::span<const std::string_view> favorites,
    std::span<const FaviconPrefetchFolder> folders,
    std::span<const std::string_view> archived) {
  StoredFaviconPrefetchPlan plan;
  std::unordered_set<std::string> requested_hosts;
  auto add_stored = [&](std::string_view url, bool allow_remote,
                       bool within_budget) {
    std::string host = NormalizeFaviconHostKey(url);
    if (host.empty()) {
      return false;
    }
    auto& stored = plan.stored_hosts[host];
    stored.urls.emplace_back(url);
    if (allow_remote) {
      stored.remote_urls.emplace_back(url);
      if (within_budget && requested_hosts.insert(std::move(host)).second) {
        plan.requests.push_back({url, true});
        return true;
      }
    }
    return false;
  };

  for (std::string_view url : favorites) {
    add_stored(url, /*allow_remote=*/true, /*within_budget=*/true);
  }

  // Within each Space priority, a just-opened folder enters the batch before
  // already expanded siblings can fill it.
  std::array<std::vector<const FaviconPrefetchFolder*>, 4> expanded;
  std::array<std::vector<const FaviconPrefetchFolder*>, 4> expanded_live;
  for (const auto& folder : folders) {
    if (folder.collapsed) {
      for (std::string_view url : folder.urls) {
        add_stored(url, /*allow_remote=*/false, /*within_budget=*/false);
      }
      continue;
    }
    const size_t priority = (folder.in_active_space ? 0 : 2) +
                            (folder.newly_expanded ? 0 : 1);
    if (folder.is_live) {
      expanded_live[priority].push_back(&folder);
    } else {
      expanded[priority].push_back(&folder);
    }
  }
  size_t remaining = kMaxFolderFaviconPrefetches;
  for (const auto& bucket : expanded) {
    for (const auto* folder : bucket) {
      for (std::string_view url : folder->urls) {
        if (add_stored(url, /*allow_remote=*/true, remaining > 0)) {
          --remaining;
        }
      }
    }
  }
  // Live folder entries are external feed items: only probe local favicon
  // cache (allow_remote=false) and never enqueue them for remote fetches.
  for (const auto& bucket : expanded_live) {
    for (const auto* folder : bucket) {
      for (std::string_view url : folder->urls) {
        std::string host = NormalizeFaviconHostKey(url);
        if (host.empty()) {
          continue;
        }
        plan.stored_hosts[host].urls.emplace_back(url);
        if (requested_hosts.insert(std::move(host)).second) {
          plan.requests.push_back({url, /*allow_remote=*/false});
        }
      }
    }
  }

  const auto recent = archived.last(
      std::min(archived.size(), kMaxArchivedFaviconPrefetches));
  for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
    std::string host = NormalizeFaviconHostKey(*it);
    if (!host.empty() && requested_hosts.insert(std::move(host)).second) {
      plan.requests.push_back({*it, false});
    }
  }
  return plan;
}

class FaviconPrefetchTracker {
 public:
  bool TryStart(const std::string& hk, bool allow_remote, const std::string& remote_url, int64_t now_ms) {
    if (hk.empty()) return false;
    if (auto it = in_flight_.find(hk); it != in_flight_.end()) {
      if (allow_remote && !remote_url.empty() && it->second.pending_remote_url.empty())
        it->second.pending_remote_url = remote_url;
      return false;
    }
    if (auto it = failed_.find(hk); it != failed_.end()) {
      if (now_ms < it->second.until_ms && (!allow_remote || it->second.tried_remote)) return false;
      failed_.erase(it);
    }
    in_flight_[hk] = Flight{allow_remote ? remote_url : std::string(), allow_remote ? remote_url : std::string(), false};
    return true;
  }
  std::string TakePendingRemoteUrl(const std::string& hk) {
    auto it = in_flight_.find(hk);
    if (it == in_flight_.end()) return {};
    std::string u = std::move(it->second.pending_remote_url); it->second.pending_remote_url.clear();
    if (!u.empty()) { it->second.active_url = u; it->second.retry_on_fail = false; }
    return u;
  }
  void MarkDeferred(const std::string& hk) { in_flight_.erase(hk); }
  void MarkSucceeded(const std::string& hk) { in_flight_.erase(hk); failed_.erase(hk); }
  std::string MarkFailed(const std::string& hk, bool tried_remote, int64_t now_ms, int64_t cooldown_ms) {
    std::string retry; bool skip = false;
    if (auto it = in_flight_.find(hk); it != in_flight_.end()) {
      if (it->second.retry_on_fail) { skip = true; retry = std::move(it->second.pending_remote_url); }
      in_flight_.erase(it);
    }
    if (hk.empty() || skip) return retry;
    if (failed_.size() >= kMaxFaviconCacheEntries && !failed_.contains(hk)) {
      for (auto it = failed_.begin(); it != failed_.end();) it = (now_ms >= it->second.until_ms) ? failed_.erase(it) : std::next(it);
      if (failed_.size() >= kMaxFaviconCacheEntries) failed_.erase(failed_.begin());
    }
    failed_[hk] = FailedEntry{now_ms + cooldown_ms, tried_remote};
    return {};
  }
  void ReconcileStoredUrls(StoredFaviconHosts next) {
    auto sort_unique = [](std::vector<std::string>& urls) {
      std::sort(urls.begin(), urls.end());
      urls.erase(std::unique(urls.begin(), urls.end()), urls.end());
    };
    for (auto& [hk, stored] : next) {
      sort_unique(stored.urls);
      sort_unique(stored.remote_urls);
      const auto previous = last_stored_.find(hk);
      const bool new_host = previous == last_stored_.end();
      if (new_host || previous->second.urls != stored.urls) {
        failed_.erase(hk);
      }
      if (!new_host && previous->second.remote_urls == stored.remote_urls) {
        continue;
      }
      auto flight = in_flight_.find(hk);
      if (flight == in_flight_.end() || flight->second.active_url.empty()) {
        // Only an explicit Request can upgrade a local-only flight.
        continue;
      }
      auto& pending = flight->second;
      const auto& eligible = stored.remote_urls;
      const auto different_url = [&](const std::string& url) {
        return url != pending.active_url;
      };
      auto retry = std::find_if(
          eligible.begin(), eligible.end(), [&](const std::string& url) {
            return different_url(url) &&
                   (new_host || !std::binary_search(
                                    previous->second.remote_urls.begin(),
                                    previous->second.remote_urls.end(), url));
          });
      if (retry == eligible.end()) {
        retry = std::find_if(eligible.begin(), eligible.end(), different_url);
      }
      pending.retry_on_fail = retry != eligible.end();
      pending.pending_remote_url =
          pending.retry_on_fail ? *retry : std::string();
    }
    for (auto& [hk, flight] : in_flight_) {
      if (!next.contains(hk)) {
        flight.retry_on_fail = false;
        flight.pending_remote_url.clear();
      }
    }
    last_stored_ = std::move(next);
  }
  void Clear() { in_flight_.clear(); failed_.clear(); last_stored_.clear(); }
  bool IsInFlight(const std::string& hk) const { return in_flight_.contains(hk); }
  size_t failed_size() const { return failed_.size(); }
 private:
  struct Flight { std::string active_url, pending_remote_url; bool retry_on_fail = false; };
  struct FailedEntry { int64_t until_ms = 0; bool tried_remote = false; };
  std::unordered_map<std::string, Flight> in_flight_;
  std::unordered_map<std::string, FailedEntry> failed_;
  StoredFaviconHosts last_stored_;
};

// Exact 512-entry FIFO deduplication map mirroring Pion's `fav_order` in
// `ui/packages/shell_ui/favicon_tile.pion` 1:1 so C++ never considers a host
// cached after Pion has evicted it.
template <size_t kMaxEntries = kMaxFaviconCacheEntries>
class FaviconFifoMapT {
 public:
  bool Contains(const std::string& key) const {
    return hash_by_key_.contains(key);
  }

  bool Matches(const std::string& key, std::string_view hash_hex) const {
    auto it = hash_by_key_.find(key);
    return it != hash_by_key_.end() && it->second == hash_hex;
  }

  // Records `key -> (hash_hex, pixel_area)` and returns true iff the caller
  // should push over the C ABI. Higher resolution always upgrades; lower
  // resolution never clobbers a cached higher-resolution icon unless
  // `allow_resolution_downgrade` is true (used for dynamic per-tab extension
  // action icons whose states may change resolution); same-resolution updates
  // follow `overwrite_existing`. Updating an existing key preserves its
  // original FIFO slot (matching Pion's `fav_put_internal`).
  bool RecordAndShouldPush(const std::string& key,
                           const std::string& hash_hex,
                           bool overwrite_existing,
                           uint32_t pixel_area = 0,
                           bool allow_resolution_downgrade = false) {
    if (key.empty() || hash_hex.empty()) {
      return false;
    }
    auto it = hash_by_key_.find(key);
    if (it != hash_by_key_.end()) {
      const uint32_t existing_px = pixel_area_by_key_[key];
      if (!allow_resolution_downgrade && pixel_area > 0 && existing_px > 0 &&
          pixel_area < existing_px) {
        return false;
      }
      if (it->second == hash_hex) {
        if (pixel_area > 0 &&
            (allow_resolution_downgrade || pixel_area > existing_px)) {
          pixel_area_by_key_[key] = pixel_area;
        }
        return false;
      }
      const bool higher_res = (pixel_area > existing_px && existing_px > 0);
      if (!overwrite_existing && !higher_res) {
        return false;
      }
      it->second = hash_hex;
      if (pixel_area > 0) {
        pixel_area_by_key_[key] = pixel_area;
      }
      return true;
    }
    while (order_.size() >= kMaxEntries) {
      std::string oldest = std::move(order_.front());
      order_.pop_front();
      hash_by_key_.erase(oldest);
      pixel_area_by_key_.erase(oldest);
    }
    order_.push_back(key);
    hash_by_key_[key] = hash_hex;
    pixel_area_by_key_[key] = pixel_area;
    return true;
  }

  uint32_t PixelArea(const std::string& key) const {
    auto it = pixel_area_by_key_.find(key);
    return it != pixel_area_by_key_.end() ? it->second : 0u;
  }

  std::string HashFor(const std::string& key) const {
    auto it = hash_by_key_.find(key);
    return it != hash_by_key_.end() ? it->second : std::string();
  }

  bool Erase(const std::string& key) {
    auto it = hash_by_key_.find(key);
    if (it == hash_by_key_.end()) {
      return false;
    }
    hash_by_key_.erase(it);
    pixel_area_by_key_.erase(key);
    std::erase(order_, key);
    return true;
  }

  void ErasePrefix(std::string_view prefix) {
    for (auto it = hash_by_key_.begin(); it != hash_by_key_.end();) {
      if (it->first.starts_with(prefix)) {
        pixel_area_by_key_.erase(it->first);
        it = hash_by_key_.erase(it);
      } else {
        ++it;
      }
    }
    std::erase_if(order_,
                  [&](const std::string& k) { return k.starts_with(prefix); });
  }

  size_t size() const { return hash_by_key_.size(); }

 private:
  std::unordered_map<std::string, std::string> hash_by_key_;
  std::unordered_map<std::string, uint32_t> pixel_area_by_key_;
  std::deque<std::string> order_;
};

using FaviconFifoMap = FaviconFifoMapT<>;

struct DeferredFaviconSyncCandidate {
  std::string_view host_key;
  bool ready = false;
  bool is_active_host_cached = false;
};

// Selects at most one ready candidate index per normalized host key while
// skipping hosts whose active tab already has a cached icon, preventing
// background same-host bursts from clobbering the active tab's favicon or
// redundantly overwriting disk cache entries.
inline std::vector<size_t> SelectDeferredFaviconSyncIndices(
    std::span<const DeferredFaviconSyncCandidate> candidates) {
  std::vector<size_t> selected;
  if (candidates.empty()) {
    return selected;
  }
  std::unordered_set<std::string_view> seen_hosts;
  seen_hosts.reserve(candidates.size());
  selected.reserve(candidates.size());
  for (size_t i = 0; i < candidates.size(); ++i) {
    const auto& c = candidates[i];
    if (c.host_key.empty()) {
      continue;
    }
    if (c.is_active_host_cached) {
      seen_hosts.insert(c.host_key);
      continue;
    }
    if (!c.ready) {
      continue;
    }
    if (seen_hosts.insert(c.host_key).second) {
      selected.push_back(i);
    }
  }
  return selected;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_POLICY_H_
