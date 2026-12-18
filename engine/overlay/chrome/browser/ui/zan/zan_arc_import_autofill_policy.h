#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_AUTOFILL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_AUTOFILL_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_proprietary_policy.h"

// Pure C++20 policy for reading custom search engines and autofill addresses from Chromium `Web Data` SQLite files.
// Zero Chromium headers so offline ASan/UBSan tests compile across macOS, Linux, and Windows.
namespace zan::arc {

inline constexpr size_t kMaxWebDataBytes = 64u << 20;  // 64 MB cap per Web Data file (and each journal/wal)
inline constexpr size_t kMaxAddresses = 500;
inline constexpr size_t kMaxAddressTokens = 64;
inline constexpr size_t kMaxAddressFieldBytes = 4096;
inline constexpr size_t kMaxAddressGuidBytes = 128;
inline constexpr size_t kMaxAddressCodeBytes = 32;
inline constexpr int kAddressCountryFieldType = 36;  // autofill::ADDRESS_HOME_COUNTRY (field_types.h:176)
inline constexpr int kMaxVerificationStatus = 5;     // autofill::VerificationStatus::kServerParsed
inline constexpr int kAddressRecordTypeLocalOrSyncable = 0;
inline constexpr int kAddressRecordTypeAccount = 1;
inline constexpr int kAddressLoadTimeoutSeconds = 10;

enum class WebDataSchema {
  kNone,         // No address tables present (empty/fresh Web Data)
  kModern,       // WebDatabase v134+: `addresses` + `address_type_tokens`
  kSplitLegacy,  // WebDatabase v113-133: `local_addresses`/`contact_info` + `*_type_tokens`
  kUnsupported,  // Legacy `autofill_profiles*` (< v113) or incomplete/unrecognized table set
};

enum class WebDataStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kUnsupportedVersion,
  kReadFailed,
  kUnavailable,
  kDisabled,
};

enum class AddressWaitOutcome {
  kReady,
  kTimedOut,
  kProfileDestroyed,
};

struct AddressToken {
  int type = 0;
  std::string value;
  int verification_status = 0;
};

struct AddressRecord {
  std::string guid;
  std::string language_code;
  std::string label;
  std::string country_code;
  std::vector<AddressToken> tokens;
  int record_type = kAddressRecordTypeLocalOrSyncable;
};

struct WebDataDecision {
  std::string status;  // "done" | "error"
  std::string error;   // "" when ok/missing
};

inline bool HasRequiredColumns(const std::vector<std::string>& cols, std::initializer_list<std::string_view> required) {
  for (std::string_view req : required) {
    if (std::ranges::find(cols, req) == cols.end()) return false;
  }
  return true;
}

inline bool HasColumn(const std::vector<std::string>& cols, std::string_view name) {
  return std::ranges::find(cols, name) != cols.end();
}

// Builds a bounded SELECT for user-created active custom search engines from Chromium's `keywords` table.
// Excludes prepopulated engines, starter pack (@bookmarks/@tabs/...), policy-created/enforced entries, and Play API
// entries when those columns exist. Extension-provided engines are never persisted to `keywords` (M160
// template_url_service.cc:2818,3246). Returns nullopt if required columns are missing.
inline std::optional<std::string> BuildKeywordsSelectSql(const std::vector<std::string>& cols) {
  if (!HasRequiredColumns(cols, {"id", "keyword", "short_name", "url", "prepopulate_id", "is_active"})) {
    return std::nullopt;
  }
  std::string sql =
      "SELECT keyword, short_name, url, prepopulate_id, is_active FROM keywords "
      "WHERE prepopulate_id = 0 AND is_active = 1 "
      "AND length(CAST(keyword AS BLOB)) BETWEEN 1 AND 256 "
      "AND length(CAST(url AS BLOB)) BETWEEN 1 AND 4096 "
      "AND length(CAST(coalesce(short_name,'') AS BLOB)) <= 4096 ";
  if (HasColumn(cols, "starter_pack_id")) sql += "AND starter_pack_id = 0 ";
  if (HasColumn(cols, "created_by_policy")) sql += "AND created_by_policy = 0 ";
  if (HasColumn(cols, "enforced_by_policy")) sql += "AND enforced_by_policy = 0 ";
  if (HasColumn(cols, "created_from_play_api")) sql += "AND created_from_play_api = 0 ";
  sql += "ORDER BY id LIMIT 5000";
  return sql;
}

inline WebDataSchema ClassifyAddressSchema(bool has_addresses,
                                           bool has_address_tokens,
                                           bool has_local_addresses,
                                           bool has_local_tokens,
                                           bool has_contact_info,
                                           bool has_contact_tokens,
                                           bool has_legacy_profiles) {
  if (has_addresses && has_address_tokens) return WebDataSchema::kModern;
  if ((has_local_addresses && has_local_tokens) || (has_contact_info && has_contact_tokens)) {
    return WebDataSchema::kSplitLegacy;
  }
  if (has_addresses || has_address_tokens || has_local_addresses || has_local_tokens || has_contact_info ||
      has_contact_tokens || has_legacy_profiles) {
    return WebDataSchema::kUnsupported;
  }
  return WebDataSchema::kNone;
}

inline bool IsSupportedAddressRecordType(int record_type) {
  return record_type == kAddressRecordTypeLocalOrSyncable || record_type == kAddressRecordTypeAccount;
}

// Zan does not sync a Google account; importing a source `kAccount` (1) profile as `kAccount` would bypass
// `IsEligibleForAddressAccountStorage()` and write an orphan account-type row (M160 address_data_manager.cc:290-306,
// 735-748). Every imported address is always written as `kLocalOrSyncable` (0).
inline constexpr int TargetAddressRecordType(int source_record_type) {
  (void)source_record_type;
  return kAddressRecordTypeLocalOrSyncable;
}

inline std::string AddressWaitErrorCode(AddressWaitOutcome outcome) {
  switch (outcome) {
    case AddressWaitOutcome::kReady:
      return "";
    case AddressWaitOutcome::kTimedOut:
      return "addresses_unavailable";
    case AddressWaitOutcome::kProfileDestroyed:
      return "profile_not_ready";
  }
  return "addresses_unavailable";
}

// Strips ASCII control chars (optionally keeping '\n' for multiline street addresses), normalizes '\r\n'/'\r' to '\n',
// trims outer whitespace, and caps length on a UTF-8 lead byte.
inline std::string CleanAddressText(std::string_view raw, size_t max_bytes, bool allow_newline) {
  std::string out;
  out.reserve(std::min(raw.size(), max_bytes));
  for (size_t i = 0; i < raw.size() && out.size() < max_bytes; ++i) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    if (allow_newline && (c == '\r' || c == '\n')) {
      if (c == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
      out.push_back('\n');
    } else if (c >= 0x20u && c != 0x7fu) {
      out.push_back(static_cast<char>(c));
    }
  }
  auto is_ws = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'; };
  size_t b = 0;
  while (b < out.size() && is_ws(out[b])) ++b;
  size_t e = out.size();
  while (e > b && is_ws(out[e - 1])) --e;
  out = out.substr(b, e - b);
  while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0u) == 0x80u) {
    // Only drop trailing continuation bytes if the original input was truncated mid-codepoint.
    if (raw.size() <= max_bytes) break;
    out.pop_back();
  }
  if (raw.size() > max_bytes && !out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0u) == 0xC0u) {
    out.pop_back();
  }
  return out;
}

inline std::optional<AddressToken> CleanAddressToken(int type, std::string_view value, int verification_status) {
  if (type <= 0) return std::nullopt;
  std::string clean = CleanAddressText(value, kMaxAddressFieldBytes, /*allow_newline=*/true);
  if (clean.empty()) return std::nullopt;
  const int vs = (verification_status >= 0 && verification_status <= kMaxVerificationStatus) ? verification_status : 0;
  return AddressToken{type, std::move(clean), vs};
}

inline std::optional<AddressRecord> FinalizeAddressRecord(AddressRecord rec) {
  rec.guid = CleanAddressText(rec.guid, kMaxAddressGuidBytes, false);
  if (rec.guid.empty() || rec.tokens.empty()) return std::nullopt;
  rec.language_code = CleanAddressText(rec.language_code, kMaxAddressCodeBytes, false);
  rec.label = CleanAddressText(rec.label, kMaxTitleBytes, false);
  std::set<int> seen_types;
  std::vector<AddressToken> deduped;
  deduped.reserve(std::min(rec.tokens.size(), kMaxAddressTokens));
  for (AddressToken& tok : rec.tokens) {
    if (deduped.size() >= kMaxAddressTokens) break;
    if (!seen_types.insert(tok.type).second) continue;
    if (tok.type == kAddressCountryFieldType && rec.country_code.empty()) {
      rec.country_code = CleanAddressText(tok.value, kMaxAddressCodeBytes, false);
      for (char& ch : rec.country_code) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
      }
    }
    deduped.push_back(std::move(tok));
  }
  if (deduped.empty()) return std::nullopt;
  rec.tokens = std::move(deduped);
  return rec;
}

inline std::string AddressErrorCode(WebDataStatus st) {
  switch (st) {
    case WebDataStatus::kOk:
    case WebDataStatus::kMissing:
      return "";
    case WebDataStatus::kPermissionDenied:
      return "addresses_permission_denied";
    case WebDataStatus::kUnsupportedVersion:
      return "addresses_unsupported_version";
    case WebDataStatus::kReadFailed:
      return "addresses_read_failed";
    case WebDataStatus::kUnavailable:
      return "addresses_unavailable";
    case WebDataStatus::kDisabled:
      return "addresses_disabled";
  }
  return "addresses_read_failed";
}

inline std::string SearchEnginesErrorCode(WebDataStatus st) {
  switch (st) {
    case WebDataStatus::kOk:
    case WebDataStatus::kMissing:
      return "";
    case WebDataStatus::kPermissionDenied:
      return "search_engines_permission_denied";
    case WebDataStatus::kUnsupportedVersion:
      return "search_engines_unsupported_version";
    case WebDataStatus::kReadFailed:
      return "search_engines_read_failed";
    case WebDataStatus::kUnavailable:
    case WebDataStatus::kDisabled:
      return "search_not_ready";
  }
  return "search_engines_read_failed";
}

inline WebDataDecision SummarizeAddresses(WebDataStatus st, int imported, int existing) {
  (void)imported;
  (void)existing;
  const std::string err = AddressErrorCode(st);
  if (!err.empty()) return {"error", err};
  return {"done", ""};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_AUTOFILL_POLICY_H_
