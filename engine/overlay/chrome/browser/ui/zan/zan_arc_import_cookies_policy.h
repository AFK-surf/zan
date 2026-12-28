#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_COOKIES_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_COOKIES_POLICY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_passwords_policy.h"

// Chromium-family Cookies SQLite policy: schema/version validation, v24 SHA256(host_key) prefix verification,
// expiry/bad-row filtering, deduplication, and honest error summarization. Pure C++20 with no Chromium headers.
namespace zan::arc {

inline constexpr size_t kMaxCookies = 20'000;
inline constexpr size_t kMaxCookieRowsRead = 50'000;
inline constexpr size_t kMaxCookieDbBytes = 64u << 20;
inline constexpr int kMinCookieDbVersion = 15;
inline constexpr int kKnownCookieDbVersion = 24;
inline constexpr size_t kCookieHashBytes = 32;

enum class CookieDbStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kUnsupportedVersion,
  kReadFailed,
};

// Columns in the exact order expected by sqlite_persistent_cookie_store.cc:906-909 (indices 0..19).
struct CookieColumnSpec {
  std::string_view name;
  bool required_before_v24;
  std::string_view fallback_sql;
};

inline constexpr std::array<CookieColumnSpec, 20> kCookieColumns = {{
    {"creation_utc", true, "0"},
    {"host_key", true, "''"},
    {"top_frame_site_key", false, "''"},
    {"name", true, "''"},
    {"value", true, "''"},
    {"path", true, "'/'"},
    {"expires_utc", true, "0"},
    {"is_secure", true, "0"},
    {"is_httponly", true, "0"},
    {"last_access_utc", true, "0"},
    {"has_expires", true, "0"},
    {"is_persistent", true, "0"},
    {"priority", true, "1"},
    {"encrypted_value", true, "X''"},
    {"samesite", true, "-1"},
    {"source_scheme", true, "0"},
    {"source_port", true, "-1"},
    {"last_update_utc", false, "0"},
    {"source_type", false, "0"},
    {"has_cross_site_ancestor", false, "0"},
}};

// Validates `db_version` and `columns` (from PRAGMA table_info(cookies)) and builds a SELECT statement whose
// result columns always align with kCookieColumns[0..19]. For version > 24, every v24 column must be present
// by name; never guesses unknown schemas.
inline std::optional<std::string> BuildCookieSelectSql(int db_version, const std::vector<std::string>& columns) {
  if (db_version < kMinCookieDbVersion) return std::nullopt;
  std::set<std::string_view> have(columns.begin(), columns.end());
  const bool strict = db_version >= kKnownCookieDbVersion;
  std::string sql = "SELECT ";
  for (size_t i = 0; i < kCookieColumns.size(); ++i) {
    const CookieColumnSpec& col = kCookieColumns.at(i);
    if (i > 0) sql.append(", ");
    if (have.contains(col.name)) {
      sql.append(col.name);
    } else if (strict || col.required_before_v24) {
      return std::nullopt;
    } else {
      sql.append(col.fallback_sql);
    }
  }
  sql.append(" FROM cookies");
  return sql;
}

inline std::string BuildCookieCountSql(const std::vector<std::string>& columns) {
  std::set<std::string_view> have(columns.begin(), columns.end());
  if (!have.contains("host_key") || !have.contains("name") || !have.contains("has_expires") ||
      !have.contains("expires_utc")) {
    return "";
  }
  return "SELECT COUNT(*) FROM cookies WHERE length(host_key) > 0 AND length(name) > 0 AND "
         "(has_expires = 0 OR expires_utc > ?)";
}

struct CookieRow {
  int64_t creation_utc = 0;
  std::string host_key;
  std::string top_frame_site_key;
  std::string name;
  std::string value;
  std::string path;
  int64_t expires_utc = 0;
  bool is_secure = false;
  bool is_httponly = false;
  int64_t last_access_utc = 0;
  bool has_expires = false;
  bool is_persistent = false;
  int priority = 1;
  std::string encrypted_value;
  int samesite = -1;
  int source_scheme = 0;
  int source_port = -1;
  int64_t last_update_utc = 0;
  int source_type = 0;
  bool has_cross_site_ancestor = false;
};

struct CookieDedupKey {
  std::string name;
  std::string domain;
  std::string path;
  std::string top_frame_site;
  bool has_cross_site_ancestor = false;

  auto Tie() const { return std::tie(name, domain, path, top_frame_site, has_cross_site_ancestor); }
  bool operator<(const CookieDedupKey& o) const { return Tie() < o.Tie(); }
  bool operator==(const CookieDedupKey& o) const { return Tie() == o.Tie(); }
};

inline CookieDedupKey KeyOf(const CookieRow& r) {
  return CookieDedupKey{r.name, r.host_key, r.path, r.top_frame_site_key,
                        r.top_frame_site_key.empty() ? false : r.has_cross_site_ancestor};
}

// Bad row per sqlite_persistent_cookie_store.cc:1033-1043: both plaintext and encrypted values non-empty,
// or missing host_key/name.
inline bool IsCookieRowBad(const CookieRow& r) {
  return r.host_key.empty() || r.name.empty() || (!r.value.empty() && !r.encrypted_value.empty());
}

// Expired persistent cookie (session cookies have has_expires == false and are not expired).
inline bool IsCookieExpired(const CookieRow& r, int64_t now_us) {
  return r.has_expires && r.expires_utc <= now_us;
}

// Verifies and strips the 32-byte SHA256(host_key) prefix introduced in DB version 24.
// Cipher `C` provides: bool Sha256(std::string_view in, std::span<char, 32> out).
template <class C>
bool UnpackCookiePlaintext(int db_version,
                           std::string_view host_key,
                           std::string_view plain,
                           C& c,
                           std::string& value_out) {
  value_out.clear();
  if (db_version < kKnownCookieDbVersion) {
    value_out.assign(plain);
    return true;
  }
  if (plain.size() < kCookieHashBytes) return false;
  std::array<char, kCookieHashBytes> digest{};
  if (!c.Sha256(host_key, digest)) return false;
  if (plain.substr(0, kCookieHashBytes) != std::string_view(digest.data(), digest.size())) return false;
  value_out.assign(plain.substr(kCookieHashBytes));
  return true;
}

struct CookieTally {
  int imported = 0;
  int app_bound = 0;
  int container_skipped = 0;          // Firefox userContextId containers (noted on done page, not an error)
  int partitioned_other_skipped = 0;  // Firefox partitionKey/privateBrowsingId (diagnostic only, not shown in UI)
  int failed = 0;
  int bad_rows = 0;
  int expired = 0;
  int existing = 0;
  int rejected = 0;
  int Skipped() const { return app_bound + failed + bad_rows + rejected; }
};

struct OpenCookiesOutcome {
  KeyStatus key = KeyStatus::kOk;
  bool unknown_high_version_format = false;
};

// Filters, deduplicates, decrypts, and verifies SHA256(host_key) for v24+ cookies.
// `key_fn(Secret& key, Secret& mac_v11_key) -> KeyStatus` is invoked at most once and only when non-v20 encrypted
// cookies exist. `take(const CookieRow&, std::string_view value) -> bool` receives decrypted values without storing
// them in logs; returning false counts the cookie as failed.
template <class KeyFn, class C, class Take>
OpenCookiesOutcome OpenCookies(Os os,
                               int db_version,
                               std::vector<CookieRow> rows,
                               int64_t now_us,
                               WipeFn wipe,
                               KeyFn key_fn,
                               C& c,
                               Take take,
                               CookieTally& t) {
  std::map<CookieDedupKey, size_t> seen;
  std::vector<CookieRow> unique;
  unique.reserve(std::min(rows.size(), kMaxCookies));
  auto freshness = [](const CookieRow& r) { return std::pair(r.last_update_utc, r.creation_utc); };
  for (CookieRow& r : rows) {
    if (IsCookieRowBad(r)) {
      ++t.bad_rows;
      continue;
    }
    if (IsCookieExpired(r, now_us)) {
      ++t.expired;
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

  std::vector<const CookieRow*> sealed;
  for (const CookieRow& r : unique) {
    if (r.encrypted_value.empty()) {
      if (take(r, r.value)) ++t.imported;
      else ++t.failed;
    } else if (os == Os::kWin && r.encrypted_value.starts_with("v20")) {
      ++t.app_bound;
    } else {
      sealed.push_back(&r);
    }
  }
  if (sealed.empty()) return {};

  Secret key(wipe), mac_v11_key(wipe), plain(wipe);
  const KeyStatus ks = key_fn(key, mac_v11_key);
  if (ks != KeyStatus::kOk) return {ks, false};

  int decrypted_ok = 0;
  std::string unpacked;
  for (const CookieRow* r : sealed) {
    const Opened o = OpenWithAltKey(os, r->encrypted_value, key.view(), mac_v11_key.view(), c, plain,
                                    /*allow_empty=*/db_version < kKnownCookieDbVersion);
    if (o == Opened::kAppBound) {
      ++t.app_bound;
    } else if (o == Opened::kOk && UnpackCookiePlaintext(db_version, r->host_key, plain.view(), c, unpacked)) {
      ++decrypted_ok;
      if (take(*r, unpacked)) ++t.imported;
      else ++t.failed;
    } else {
      ++t.failed;
    }
    if (!unpacked.empty()) wipe(unpacked.data(), unpacked.size());
    unpacked.clear();
    plain.Clear();
  }
  const bool unknown_high = db_version > kKnownCookieDbVersion && !sealed.empty() && decrypted_ok == 0 && t.app_bound == 0;
  return {ks, unknown_high};
}

// Which imported cookies do not already exist in Zan (by name, domain, path, partition key).
inline std::vector<bool> AddableCookies(const std::vector<CookieDedupKey>& in,
                                        const std::vector<CookieDedupKey>& existing) {
  std::set<CookieDedupKey> have(existing.begin(), existing.end());
  std::vector<bool> out;
  out.reserve(in.size());
  for (const CookieDedupKey& k : in) {
    out.push_back(have.insert(k).second);
  }
  return out;
}

struct CookiesResult {
  std::string status;
  std::string error;
};

// Honest status and reason code for cookie import. Missing file = 0 cookies (done); every real failure gets a
// distinct error code and never silently reports 0.
inline CookiesResult SummarizeCookies(CookieDbStatus db_status, KeyStatus key, const CookieTally& t) {
  if (db_status == CookieDbStatus::kMissing) return {"done", ""};
  if (db_status == CookieDbStatus::kPermissionDenied) return {"error", "cookies_permission_denied"};
  if (db_status == CookieDbStatus::kUnsupportedVersion) return {"error", "cookies_unsupported_version"};
  if (db_status == CookieDbStatus::kReadFailed) return {"error", "cookies_read_failed"};
  if (key == KeyStatus::kDenied) return {"denied", "cookies_keychain_denied"};
  if (key == KeyStatus::kNotFound) return {"error", "cookies_key_not_found"};
  if (key == KeyStatus::kFailed) return {"error", "cookies_key_unavailable"};
  if (t.imported == 0 && t.existing == 0 && t.app_bound > 0) return {"error", "cookies_v20_locked"};
  if (t.imported == 0 && t.existing == 0 && t.failed > 0) return {"error", "cookies_decrypt_failed"};
  if (t.imported == 0 && t.existing == 0 && t.rejected > 0) return {"error", "cookies_write_failed"};
  return {"done", ""};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_COOKIES_POLICY_H_
