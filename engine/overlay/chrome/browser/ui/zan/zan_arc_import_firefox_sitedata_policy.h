#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_SITEDATA_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_SITEDATA_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_cookies_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage_policy.h"

// Pure C++20 Firefox-family Cookie (`cookies.sqlite`) and LSNG localStorage
// (`storage/default/<origin>/ls/data.sqlite`) policy: schema version gating,
// sec/ms expiry conversion, SameSite mapping, OriginAttributes filtering,
// origin directory name parsing, raw Snappy decompression, and UTF-8/UTF-16LE
// conversion to Blink StorageFormat. No Chromium headers so offline ASan/UBSan
// tests compile and run across macOS, Linux, and Windows.
namespace zan::arc {

// `cookies.sqlite` schema version (`PRAGMA user_version`):
// - v11 (`netwerk/cookie/CookiePersistentStorage.cpp:1448-1524`) is the first version with the
//   11 core columns (`originAttributes`, `name`, `value`, `host`, `path`, `expiry`, `lastAccessed`,
//   `creationTime`, `isSecure`, `isHttpOnly`, `sameSite`) without `baseDomain`.
// - v15 -> v16 (`CookiePersistentStorage.cpp:1592-1595`) converted `expiry` from Unix seconds to
//   Unix milliseconds (`UPDATE moz_cookies SET expiry = expiry * 1000;`).
// - Current mozilla-central `COOKIES_SCHEMA_VERSION = 17` (`CookiePersistentStorage.cpp:36`).
inline constexpr int kMinFirefoxCookiesSchemaVersion = 11;
inline constexpr int kMaxFirefoxCookiesSchemaVersion = 30;
inline constexpr int kFirefoxCookiesExpiryMsSchemaVersion = 16;

// `nsICookie.idl:29-32` SameSite constants.
inline constexpr int kMozSameSiteNone = 0;
inline constexpr int kMozSameSiteLax = 1;
inline constexpr int kMozSameSiteStrict = 2;
inline constexpr int kMozSameSiteUnset = 256;

// `nsICookie.idl:157-161` schemeType bitmap (`schemeMap` column added in schema v12,
// `CookiePersistentStorage.cpp:1527-1535`).
inline constexpr int kMozSchemeUnset = 0x00;
inline constexpr int kMozSchemeHttp = 0x01;
inline constexpr int kMozSchemeHttps = 0x02;
inline constexpr int kMozSchemeFile = 0x04;
inline constexpr int kFirefoxCookiesSchemeMapSchemaVersion = 12;

// `ls/data.sqlite` schema version (`dom/localstorage/ActorsParent.cpp:202, 636-656`):
// `(major << 4) + minor`, currently 5.0 = 80; v1.0 = 16 already has the 5 `data` columns.
inline constexpr int kMinFirefoxLsSchemaVersion = 16;
inline constexpr int kMaxFirefoxLsSchemaVersion = 160;
inline constexpr size_t kMaxFirefoxLsDbBytes = 64u << 20;

// `dom/localstorage/LSValue.h:38-48`.
inline constexpr int kMozLsConversionNone = 0;       // raw host-endian UTF-16 code units
inline constexpr int kMozLsConversionUtf16Utf8 = 1;  // UTF-8 bytes
inline constexpr int kMozLsCompressionNone = 0;
inline constexpr int kMozLsCompressionSnappy = 1;

// Shared SQL statements (char arrays, never `const char*`, for Chromium M160 `base::cstring_view`).
inline constexpr char kFirefoxCookiesCountSql[] =
    "SELECT COUNT(*) FROM moz_cookies WHERE originAttributes = '' AND length(host) > 0 "
    "AND length(name) > 0 AND expiry > ?";
inline constexpr char kFirefoxCookiesSqlV12[] =
    "SELECT COALESCE(originAttributes, ''), COALESCE(name, ''), COALESCE(value, ''), "
    "COALESCE(host, ''), COALESCE(path, '/'), expiry, lastAccessed, creationTime, "
    "isSecure, isHttpOnly, sameSite, COALESCE(schemeMap, 0) FROM moz_cookies";
inline constexpr char kFirefoxCookiesSqlV11[] =
    "SELECT COALESCE(originAttributes, ''), COALESCE(name, ''), COALESCE(value, ''), "
    "COALESCE(host, ''), COALESCE(path, '/'), expiry, lastAccessed, creationTime, "
    "isSecure, isHttpOnly, sameSite, 0 FROM moz_cookies";
inline constexpr char kFirefoxLocalStorageSql[] =
    "SELECT key, utf16_length, conversion_type, compression_type, value FROM data";
inline constexpr char kFirefoxLegacyWebappsCountSql[] = "SELECT COUNT(*) FROM webappsstore2";

inline bool IsFirefoxCookiesSchemaVersionSupported(int version) {
  return version >= kMinFirefoxCookiesSchemaVersion && version <= kMaxFirefoxCookiesSchemaVersion;
}

inline bool IsFirefoxLsSchemaVersionSupported(int version) {
  return version >= kMinFirefoxLsSchemaVersion && version <= kMaxFirefoxLsSchemaVersion;
}

// Converts Firefox `moz_cookies.expiry` to Chromium Windows-epoch microseconds.
// Schema <= 15 stores Unix seconds; schema >= 16 stores Unix milliseconds
// (`netwerk/cookie/CookiePersistentStorage.cpp:1592-1595, 2004`).
inline int64_t FirefoxCookieExpiryToChromiumUs(int64_t expiry, int schema_version) {
  if (expiry <= 0) return 0;
  const int64_t mult = schema_version >= kFirefoxCookiesExpiryMsSchemaVersion ? 1'000LL : 1'000'000LL;
  const int64_t max_unix_us = std::numeric_limits<int64_t>::max() - kUnixEpochUs;
  if (expiry > max_unix_us / mult) return 0;
  return FirefoxTimeToChromiumUs(expiry * mult);
}

// Threshold for `kFirefoxCookiesCountSql`'s `expiry > ?` parameter in the schema's native unit.
inline int64_t FirefoxNowExpiryThreshold(int64_t now_chromium_us, int schema_version) {
  if (now_chromium_us <= kUnixEpochUs) return 0;
  const int64_t unix_us = now_chromium_us - kUnixEpochUs;
  return schema_version >= kFirefoxCookiesExpiryMsSchemaVersion ? (unix_us / 1'000LL) : (unix_us / 1'000'000LL);
}

// Maps Firefox `moz_cookies.sameSite` (`nsICookie.idl:29-32`) to Chromium DB values
// (`net/extras/sqlite/sqlite_persistent_cookie_store.cc:543-563`):
// 0 -> NO_RESTRICTION, 1 -> LAX_MODE, 2 -> STRICT_MODE, 256 / unknown -> UNSPECIFIED (-1).
inline int MapFirefoxSameSite(int moz_same_site) {
  switch (moz_same_site) {
    case kMozSameSiteNone:
      return 0;
    case kMozSameSiteLax:
      return 1;
    case kMozSameSiteStrict:
      return 2;
    case kMozSameSiteUnset:
    default:
      return -1;
  }
}

// Maps Firefox `moz_cookies.schemeMap` (`nsICookie.idl:157-161`) to Chromium `net::CookieSourceScheme`
// (`net/cookies/cookie_constants.h:147-153`: 0 = kUnset, 1 = kNonSecure, 2 = kSecure).
// When unset, file-only, both HTTP+HTTPS, or absent (schema v11), falls back to `is_secure ? 2 : 0`.
inline int MapFirefoxSourceScheme(int scheme_map, bool is_secure) {
  const int web_bits = scheme_map & (kMozSchemeHttp | kMozSchemeHttps);
  if (web_bits == kMozSchemeHttps) return 2;
  if (web_bits == kMozSchemeHttp) return 1;
  return is_secure ? 2 : 0;
}

enum class FirefoxOriginAttrKind {
  kDefault,    // empty originAttributes
  kContainer,  // contains non-zero `userContextId=` (even if combined with partitionKey / others)
  kOther,      // non-empty without userContextId (e.g. `^partitionKey=`, `^privateBrowsingId=`)
};

// Classifies a Firefox `originAttributes` suffix string (`^key=val&key2=val2`).
inline FirefoxOriginAttrKind ClassifyFirefoxOriginAttributes(std::string_view origin_attrs) {
  if (origin_attrs.empty()) return FirefoxOriginAttrKind::kDefault;
  std::string_view rest = origin_attrs;
  if (rest.front() == '^') rest.remove_prefix(1);
  while (!rest.empty()) {
    const size_t amp = rest.find('&');
    const std::string_view tok = amp == std::string_view::npos ? rest : rest.substr(0, amp);
    if (tok.starts_with("userContextId=")) {
      const std::string_view val = tok.substr(14);
      if (!val.empty() && val != "0") return FirefoxOriginAttrKind::kContainer;
    }
    if (amp == std::string_view::npos) break;
    rest.remove_prefix(amp + 1);
  }
  return FirefoxOriginAttrKind::kOther;
}

struct MozCookieRow {
  std::string origin_attributes;
  std::string name;
  std::string value;
  std::string host;
  std::string path;
  int64_t expiry = 0;
  int64_t last_accessed = 0;
  int64_t creation_time = 0;
  bool is_secure = false;
  bool is_httponly = false;
  int same_site = kMozSameSiteUnset;
  int scheme_map = kMozSchemeUnset;
};

// Filters, converts, and deduplicates Firefox cookie rows into the shared neutral `CookieRow` model.
// Container rows (`userContextId=`) are counted in `tally.container_skipped`; Total Cookie Protection
// partitions (`partitionKey=`) and other non-default attributes are counted in `tally.partitioned_other_skipped`.
inline std::vector<CookieRow> ConvertFirefoxCookies(int schema_version,
                                                    const std::vector<MozCookieRow>& rows,
                                                    int64_t now_chromium_us,
                                                    CookieTally& tally) {
  std::map<CookieDedupKey, size_t> seen;
  std::vector<CookieRow> unique;
  unique.reserve(std::min(rows.size(), kMaxCookies));
  auto freshness = [](const CookieRow& r) { return std::pair(r.last_update_utc, r.creation_utc); };

  for (const MozCookieRow& src : rows) {
    const FirefoxOriginAttrKind attr_kind = ClassifyFirefoxOriginAttributes(src.origin_attributes);
    if (attr_kind == FirefoxOriginAttrKind::kContainer) {
      ++tally.container_skipped;
      continue;
    }
    if (attr_kind == FirefoxOriginAttrKind::kOther) {
      ++tally.partitioned_other_skipped;
      continue;
    }
    if (src.host.empty() || src.name.empty()) {
      ++tally.bad_rows;
      continue;
    }
    CookieRow r;
    r.creation_utc = FirefoxTimeToChromiumUs(src.creation_time);
    r.host_key = src.host;
    r.name = src.name;
    r.value = src.value;
    r.path = src.path.empty() ? "/" : src.path;
    r.expires_utc = FirefoxCookieExpiryToChromiumUs(src.expiry, schema_version);
    r.is_secure = src.is_secure;
    r.is_httponly = src.is_httponly;
    r.last_access_utc = FirefoxTimeToChromiumUs(src.last_accessed);
    r.has_expires = true;
    r.is_persistent = true;
    r.priority = 1;  // COOKIE_PRIORITY_MEDIUM
    r.samesite = MapFirefoxSameSite(src.same_site);
    r.source_scheme = MapFirefoxSourceScheme(
        schema_version >= kFirefoxCookiesSchemeMapSchemaVersion ? src.scheme_map : kMozSchemeUnset, src.is_secure);
    r.source_port = -1;
    r.last_update_utc = std::max(r.creation_utc, r.last_access_utc);
    r.source_type = 0;

    if (IsCookieExpired(r, now_chromium_us)) {
      ++tally.expired;
      continue;
    }
    const CookieDedupKey k = KeyOf(r);
    const auto [it, fresh] = seen.try_emplace(k, unique.size());
    if (fresh) {
      if (unique.size() < kMaxCookies) unique.push_back(std::move(r));
    } else if (freshness(r) > freshness(unique.at(it->second))) {
      unique.at(it->second) = std::move(r);
    }
  }
  return unique;
}

enum class FirefoxOriginKind {
  kOk,
  kOriginAttributes,
  kNonHttpScheme,
  kInvalid,
};

struct FirefoxOriginParseResult {
  FirefoxOriginKind kind = FirefoxOriginKind::kInvalid;
  std::string origin;  // canonical "http(s)://<host>[:<port>]" when kind == kOk
};

namespace firefox_sitedata_internal {

inline bool ParsePort(std::string_view s, uint16_t& out) {
  if (s.empty() || s.size() > 5) return false;
  if (s.size() > 1 && s.front() == '0') return false;
  uint32_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    v = v * 10u + static_cast<uint32_t>(c - '0');
  }
  if (v == 0 || v > 65535u) return false;
  out = static_cast<uint16_t>(v);
  return true;
}

inline bool IsValidHostChar(char c) {
  const unsigned char u = static_cast<unsigned char>(c);
  if (u <= 0x20u || u >= 0x7fu) return false;
  return c != '/' && c != '\\' && c != '?' && c != '#' && c != '@' && c != ':' && c != '[' && c != ']' && c != '+';
}

inline bool IsKnownNonHttpScheme(std::string_view scheme) {
  return scheme == "moz-extension" || scheme == "file" || scheme == "about" || scheme == "moz-safe-about" ||
         scheme == "chrome" || scheme == "resource" || scheme == "indexeddb" || scheme == "app" ||
         scheme == "uuid" || scheme == "ai";
}

}  // namespace firefox_sitedata_internal

// Parses a Firefox QuotaManager origin directory name under `<profile>/storage/default/`
// per mozilla-central `dom/quota/OriginParser.cpp:16-122, 301-366, 439-453`:
// - Suffix starting with `^` (container/partition/private) -> `kOriginAttributes` (skipped & counted)
// - Non-http(s) schemes (`moz-extension+++...`, `about+...`, `file++++...`, `chrome`) -> `kNonHttpScheme`
// - Valid `http+++` / `https+++` host, optional IPv6 `[...]` (`+` -> `:`), optional `+<port>` -> `kOk`.
inline FirefoxOriginParseResult ParseFirefoxOriginDir(std::string_view dir_name) {
  if (dir_name.empty() || dir_name.size() > 512) return {FirefoxOriginKind::kInvalid, ""};
  if (dir_name.find('^') != std::string_view::npos) return {FirefoxOriginKind::kOriginAttributes, ""};
  if (dir_name == "chrome" || dir_name.starts_with("about+") || dir_name.starts_with("moz-safe-about+")) {
    return {FirefoxOriginKind::kNonHttpScheme, ""};
  }
  const size_t sep = dir_name.find("+++");
  if (sep == std::string_view::npos || sep == 0) return {FirefoxOriginKind::kInvalid, ""};
  const std::string_view scheme = dir_name.substr(0, sep);
  if (scheme != "http" && scheme != "https") {
    return {firefox_sitedata_internal::IsKnownNonHttpScheme(scheme) ? FirefoxOriginKind::kNonHttpScheme
                                                                    : FirefoxOriginKind::kInvalid,
            ""};
  }
  const std::string_view rest = dir_name.substr(sep + 3);
  if (rest.empty()) return {FirefoxOriginKind::kInvalid, ""};

  std::string host;
  std::string_view port_sv;
  if (rest.front() == '[') {
    const size_t close = rest.find(']');
    if (close == std::string_view::npos || close < 3) return {FirefoxOriginKind::kInvalid, ""};
    const std::string_view inner = rest.substr(1, close - 1);
    host.reserve(close + 1);
    host.push_back('[');
    size_t colons = 0;
    for (char c : inner) {
      if (c == '+') {
        host.push_back(':');
        ++colons;
      } else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '.') {
        host.push_back(c);
      } else {
        return {FirefoxOriginKind::kInvalid, ""};
      }
    }
    if (colons < 2 || colons > 7) return {FirefoxOriginKind::kInvalid, ""};
    host.push_back(']');
    if (close + 1 < rest.size()) {
      if (rest.at(close + 1) != '+') return {FirefoxOriginKind::kInvalid, ""};
      port_sv = rest.substr(close + 2);
      if (port_sv.empty()) return {FirefoxOriginKind::kInvalid, ""};
    }
  } else {
    const size_t plus = rest.find('+');
    const std::string_view raw_host = plus == std::string_view::npos ? rest : rest.substr(0, plus);
    if (raw_host.empty() || raw_host.size() > 253) return {FirefoxOriginKind::kInvalid, ""};
    for (char c : raw_host) {
      if (!firefox_sitedata_internal::IsValidHostChar(c)) return {FirefoxOriginKind::kInvalid, ""};
    }
    host.assign(raw_host);
    if (plus != std::string_view::npos) {
      port_sv = rest.substr(plus + 1);
      if (port_sv.empty()) return {FirefoxOriginKind::kInvalid, ""};
    }
  }

  std::string origin;
  origin.reserve(scheme.size() + 3 + host.size() + 6);
  origin.append(scheme);
  origin.append("://");
  origin.append(host);
  if (!port_sv.empty()) {
    uint16_t port = 0;
    if (!firefox_sitedata_internal::ParsePort(port_sv, port)) return {FirefoxOriginKind::kInvalid, ""};
    const bool is_default = (scheme == "http" && port == 80) || (scheme == "https" && port == 443);
    if (!is_default) {
      origin.push_back(':');
      origin.append(std::to_string(port));
    }
  }
  return {FirefoxOriginKind::kOk, std::move(origin)};
}

// Decodes a raw Snappy block (`dom/localstorage/SnappyUtils.cpp:51-77`, standard Snappy format).
// Strict bounds checks on every read/write; supports overlapping RLE copies; rejects malformed varints,
// OOB offsets, truncated streams, and output length mismatches. Shared by production and offline tests.
inline bool SnappyUncompress(std::string_view in, std::string& out, size_t max_output_bytes = kPerStorageAreaQuota) {
  out.clear();
  if (in.empty()) return false;

  // Read varint32 uncompressed length (at most 5 bytes; 5th byte may only use low 4 bits).
  size_t pos = 0;
  uint32_t uncompressed_len = 0;
  uint32_t shift = 0;
  for (;;) {
    if (pos >= in.size() || shift >= 35u) return false;
    const uint8_t b = static_cast<uint8_t>(in.at(pos++));
    if (shift == 28u && (b & 0xf0u) != 0u) return false;
    uncompressed_len |= static_cast<uint32_t>(b & 0x7fu) << shift;
    if ((b & 0x80u) == 0u) break;
    shift += 7u;
  }
  if (uncompressed_len > max_output_bytes) return false;
  out.reserve(uncompressed_len);

  while (pos < in.size()) {
    const uint8_t tag = static_cast<uint8_t>(in.at(pos++));
    const uint8_t kind = tag & 0x03u;
    if (kind == 0u) {
      // Literal.
      const uint32_t code = static_cast<uint32_t>(tag >> 2);
      size_t len = 0;
      if (code < 60u) {
        len = static_cast<size_t>(code) + 1u;
      } else {
        const size_t nbytes = static_cast<size_t>(code - 59u);  // 1..4
        if (pos + nbytes > in.size()) return false;
        uint32_t extra = 0;
        for (size_t i = 0; i < nbytes; ++i) {
          extra |= static_cast<uint32_t>(static_cast<uint8_t>(in.at(pos++))) << (8u * i);
        }
        if (extra == std::numeric_limits<uint32_t>::max()) return false;
        len = static_cast<size_t>(extra) + 1u;
      }
      if (len > in.size() - pos || len > uncompressed_len - out.size()) return false;
      out.append(in.substr(pos, len));
      pos += len;
    } else {
      // Copy with 1-, 2-, or 4-byte offset.
      size_t len = 0;
      size_t offset = 0;
      if (kind == 1u) {
        if (pos >= in.size()) return false;
        len = static_cast<size_t>((tag >> 2) & 0x07u) + 4u;
        offset = (static_cast<size_t>(tag & 0xe0u) << 3) | static_cast<uint8_t>(in.at(pos++));
      } else if (kind == 2u) {
        if (pos + 2u > in.size()) return false;
        len = static_cast<size_t>(tag >> 2) + 1u;
        const size_t lo = static_cast<uint8_t>(in.at(pos++));
        const size_t hi = static_cast<uint8_t>(in.at(pos++));
        offset = lo | (hi << 8);
      } else {
        if (pos + 4u > in.size()) return false;
        len = static_cast<size_t>(tag >> 2) + 1u;
        uint32_t off32 = 0;
        for (size_t i = 0; i < 4u; ++i) {
          off32 |= static_cast<uint32_t>(static_cast<uint8_t>(in.at(pos++))) << (8u * i);
        }
        offset = static_cast<size_t>(off32);
      }
      if (offset == 0 || offset > out.size() || len > uncompressed_len - out.size()) return false;
      for (size_t i = 0; i < len; ++i) {
        out.push_back(out.at(out.size() - offset));
      }
    }
  }
  return out.size() == uncompressed_len;
}

// Encodes a UTF-8 string into Blink's DOMStorage wire format (`cached_storage_area.cc:721-743`):
// `0x01` + bytes when pure ASCII; `0x00` + UTF-16LE code units otherwise. Rejects invalid UTF-8.
inline bool EncodeDomStorageFromUtf8(std::string_view utf8, std::string& out) {
  out.clear();
  bool ascii = true;
  for (char c : utf8) {
    if (static_cast<unsigned char>(c) >= 0x80u) {
      ascii = false;
      break;
    }
  }
  if (ascii) {
    out.reserve(utf8.size() + 1u);
    out.push_back('\x01');
    out.append(utf8);
    return true;
  }

  out.reserve(1u + utf8.size() * 2u);
  out.push_back('\x00');
  auto emit_u16 = [&](uint16_t u) {
    out.push_back(static_cast<char>(u & 0xffu));
    out.push_back(static_cast<char>((u >> 8) & 0xffu));
  };
  size_t i = 0;
  while (i < utf8.size()) {
    const uint8_t b0 = static_cast<uint8_t>(utf8.at(i));
    uint32_t cp = 0;
    if (b0 < 0x80u) {
      cp = b0;
      ++i;
    } else if ((b0 & 0xe0u) == 0xc0u) {
      if (i + 1 >= utf8.size()) return false;
      const uint8_t b1 = static_cast<uint8_t>(utf8.at(i + 1));
      if ((b1 & 0xc0u) != 0x80u) return false;
      cp = ((static_cast<uint32_t>(b0 & 0x1fu)) << 6) | static_cast<uint32_t>(b1 & 0x3fu);
      if (cp < 0x80u) return false;  // overlong
      i += 2;
    } else if ((b0 & 0xf0u) == 0xe0u) {
      if (i + 2 >= utf8.size()) return false;
      const uint8_t b1 = static_cast<uint8_t>(utf8.at(i + 1));
      const uint8_t b2 = static_cast<uint8_t>(utf8.at(i + 2));
      if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u) return false;
      cp = ((static_cast<uint32_t>(b0 & 0x0fu)) << 12) | ((static_cast<uint32_t>(b1 & 0x3fu)) << 6) |
           static_cast<uint32_t>(b2 & 0x3fu);
      if (cp < 0x800u || (cp >= 0xd800u && cp <= 0xdfffu)) return false;
      i += 3;
    } else if ((b0 & 0xf8u) == 0xf0u) {
      if (i + 3 >= utf8.size()) return false;
      const uint8_t b1 = static_cast<uint8_t>(utf8.at(i + 1));
      const uint8_t b2 = static_cast<uint8_t>(utf8.at(i + 2));
      const uint8_t b3 = static_cast<uint8_t>(utf8.at(i + 3));
      if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u || (b3 & 0xc0u) != 0x80u) return false;
      cp = ((static_cast<uint32_t>(b0 & 0x07u)) << 18) | ((static_cast<uint32_t>(b1 & 0x3fu)) << 12) |
           ((static_cast<uint32_t>(b2 & 0x3fu)) << 6) | static_cast<uint32_t>(b3 & 0x3fu);
      if (cp < 0x10000u || cp > 0x10ffffu) return false;
      i += 4;
    } else {
      return false;
    }
    if (cp <= 0xffffu) {
      emit_u16(static_cast<uint16_t>(cp));
    } else {
      cp -= 0x10000u;
      emit_u16(static_cast<uint16_t>(0xd800u + (cp >> 10)));
      emit_u16(static_cast<uint16_t>(0xdc00u + (cp & 0x3ffu)));
    }
  }
  return true;
}

// Decodes one Firefox LSNG `data` row (`LSValue.cpp:55-91`) into a Blink-encoded `LocalStorageEntry`.
inline bool DecodeFirefoxLsEntry(std::string_view key_utf8,
                                 int conversion_type,
                                 int compression_type,
                                 std::string_view raw_value,
                                 LocalStorageEntry& out,
                                 size_t max_value_bytes = kPerStorageAreaQuota) {
  if (!EncodeDomStorageFromUtf8(key_utf8, out.key)) return false;

  std::string decompressed;
  std::string_view payload;
  if (compression_type == kMozLsCompressionNone) {
    if (raw_value.size() > max_value_bytes) return false;
    payload = raw_value;
  } else if (compression_type == kMozLsCompressionSnappy) {
    if (!SnappyUncompress(raw_value, decompressed, max_value_bytes)) return false;
    payload = decompressed;
  } else {
    return false;
  }

  if (conversion_type == kMozLsConversionUtf16Utf8) {
    return EncodeDomStorageFromUtf8(payload, out.value);
  }
  if (conversion_type == kMozLsConversionNone) {
    if ((payload.size() % 2u) != 0u) return false;
    out.value.clear();
    out.value.reserve(1u + payload.size());
    out.value.push_back('\x00');
    out.value.append(payload);
    return true;
  }
  return false;
}

// Decides Firefox localStorage scan availability from existence probes only (never opens SQLite).
// Legacy `webappsstore.sqlite` without LSNG is NOT reported as a scan error (row presence is checked at import).
inline LocalStorageScanDecision SummarizeFirefoxLocalStorageProbe(bool has_lsng,
                                                                  bool /*has_legacy_webappsstore*/,
                                                                  LocalStorageDbStatus probe_error) {
  if (has_lsng) return {true, ""};
  if (probe_error == LocalStorageDbStatus::kPermissionDenied) return {false, "local_storage_permission_denied"};
  if (probe_error == LocalStorageDbStatus::kReadFailed) return {false, "local_storage_read_failed"};
  return {false, ""};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_SITEDATA_POLICY_H_
