#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FORM_HISTORY_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FORM_HISTORY_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_autofill_policy.h"

// Pure C++20 policy for reading and normalizing browser form-input (autocomplete) history from:
// - Chromium-family `<profile>/Web Data` (`autofill` table, Unix epoch seconds)
// - Firefox-family `<profile>/formhistory.sqlite` (`moz_formhistory` table, Unix epoch microseconds)
// Zero Chromium headers so offline ASan/UBSan tests compile across macOS, Linux, and Windows.
namespace zan::arc {

inline constexpr size_t kMaxFormHistory = 5000;
inline constexpr size_t kMaxFormHistoryRowsRead = 100'000;
inline constexpr size_t kMaxFormHistoryDbBytes = 64u << 20;  // 64 MB cap per formhistory.sqlite (and -wal/-journal)
// Chromium Autofill max string length (UTF-16 code units):
// components/autofill/core/common/autofill_constants.h:63 (`inline constexpr unsigned kMaxStringLength = 1024;`).
inline constexpr size_t kMaxFormHistoryStringLength = 1024;
// Firefox stores search bar queries in moz_formhistory with fieldname = "searchbar-history";
// Chromium's own FirefoxImporter skips it (chrome/utility/importer/firefox_importer.cc:488).
inline constexpr std::string_view kFirefoxSearchbarHistoryField = "searchbar-history";

enum class FormHistoryStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kUnsupportedVersion,
  kReadFailed,
  kUnavailable,
};

struct FormHistoryEntry {
  std::string name;
  std::string value;
  int64_t date_created_s = 0;    // Unix epoch seconds
  int64_t date_last_used_s = 0;  // Unix epoch seconds
  int count = 1;
};

struct FormHistoryTally {
  size_t total_read = 0;
  size_t kept = 0;
  size_t skipped = 0;
};

// Validates UTF-8 and returns its UTF-16 code-unit length (1 for BMP, 2 for supplementary plane).
// Returns nullopt if `s` is invalid UTF-8 or contains an embedded NUL byte.
inline std::optional<size_t> FormHistoryUtf16Length(std::string_view s) {
  size_t units = 0;
  size_t i = 0;
  const size_t n = s.size();
  while (i < n) {
    const unsigned char c0 = static_cast<unsigned char>(s[i]);
    if (c0 == 0u) return std::nullopt;  // embedded NUL
    if (c0 < 0x80u) {
      ++units;
      ++i;
    } else if ((c0 & 0xE0u) == 0xC0u) {
      if (i + 1 >= n) return std::nullopt;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      if ((c1 & 0xC0u) != 0x80u) return std::nullopt;
      const uint32_t cp = ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
      if (cp < 0x80u) return std::nullopt;  // overlong
      ++units;
      i += 2;
    } else if ((c0 & 0xF0u) == 0xE0u) {
      if (i + 2 >= n) return std::nullopt;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return std::nullopt;
      const uint32_t cp = ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
      if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return std::nullopt;  // overlong or surrogate
      ++units;
      i += 3;
    } else if ((c0 & 0xF8u) == 0xF0u) {
      if (i + 3 >= n) return std::nullopt;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      const unsigned char c3 = static_cast<unsigned char>(s[i + 3]);
      if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return std::nullopt;
      const uint32_t cp = ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
      if (cp < 0x10000u || cp > 0x10FFFFu) return std::nullopt;
      units += 2;  // UTF-16 surrogate pair
      i += 4;
    } else {
      return std::nullopt;
    }
  }
  return units;
}

inline bool IsAsciiBlank(std::string_view s) {
  return std::ranges::all_of(s, [](char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' || ch == '\f';
  });
}

inline std::optional<FormHistoryEntry> NormalizeFormHistoryEntry(std::string_view name,
                                                                 std::string_view value,
                                                                 int64_t date_created_s,
                                                                 int64_t date_last_used_s,
                                                                 int64_t count) {
  if (name.empty() || value.empty() || IsAsciiBlank(name) || IsAsciiBlank(value)) return std::nullopt;
  const std::optional<size_t> name_u16 = FormHistoryUtf16Length(name);
  const std::optional<size_t> val_u16 = FormHistoryUtf16Length(value);
  if (!name_u16 || !val_u16 || *name_u16 == 0 || *val_u16 == 0 ||
      *name_u16 > kMaxFormHistoryStringLength || *val_u16 > kMaxFormHistoryStringLength) {
    return std::nullopt;
  }
  int64_t created = date_created_s > 0 ? date_created_s : 0;
  int64_t last_used = date_last_used_s > 0 ? date_last_used_s : 0;
  if (created == 0 && last_used > 0) created = last_used;
  if (last_used < created) last_used = created;
  const int clamped_count = static_cast<int>(std::clamp<int64_t>(count, 1, 1'000'000));
  return FormHistoryEntry{std::string(name), std::string(value), created, last_used, clamped_count};
}

inline std::optional<FormHistoryEntry> TakeChromiumFormHistoryRow(std::string_view name,
                                                                  std::string_view value,
                                                                  int64_t date_created_s,
                                                                  int64_t date_last_used_s,
                                                                  int64_t count) {
  return NormalizeFormHistoryEntry(name, value, date_created_s, date_last_used_s, count);
}

inline std::optional<FormHistoryEntry> TakeFirefoxFormHistoryRow(std::string_view fieldname,
                                                                 std::string_view value,
                                                                 int64_t times_used,
                                                                 int64_t first_used_us,
                                                                 int64_t last_used_us) {
  if (fieldname == kFirefoxSearchbarHistoryField) return std::nullopt;
  const int64_t created_s = first_used_us > 0 ? first_used_us / 1'000'000 : 0;
  const int64_t last_used_s = last_used_us > 0 ? last_used_us / 1'000'000 : 0;
  return NormalizeFormHistoryEntry(fieldname, value, created_s, last_used_s, times_used);
}

// Validates Chromium `autofill` table columns before querying.
inline bool HasChromiumFormHistoryColumns(const std::vector<std::string>& cols) {
  return HasRequiredColumns(cols, {"name", "value", "date_created", "date_last_used", "count"});
}

// Validates Firefox `moz_formhistory` table columns before querying.
inline bool HasFirefoxFormHistoryColumns(const std::vector<std::string>& cols) {
  return HasRequiredColumns(cols, {"fieldname", "value", "timesUsed", "firstUsed", "lastUsed"});
}

// Deduplicates by `(name, value)` (merging earliest created, latest last_used, summed count),
// sorts by `date_last_used_s` descending, and keeps at most `limit` entries.
// Updates `tally` (`kept` and adds any truncated rows to `skipped`).
inline std::vector<FormHistoryEntry> FinalizeFormHistoryEntries(std::vector<FormHistoryEntry> in,
                                                                FormHistoryTally& tally,
                                                                size_t limit = kMaxFormHistory) {
  std::map<std::pair<std::string, std::string>, FormHistoryEntry> merged;
  for (FormHistoryEntry& e : in) {
    auto key = std::make_pair(e.name, e.value);
    auto [it, inserted] = merged.try_emplace(std::move(key), std::move(e));
    if (!inserted) {
      FormHistoryEntry& dst = it->second;
      if (e.date_created_s > 0 && (dst.date_created_s == 0 || e.date_created_s < dst.date_created_s)) {
        dst.date_created_s = e.date_created_s;
      }
      if (e.date_last_used_s > dst.date_last_used_s) dst.date_last_used_s = e.date_last_used_s;
      dst.count = static_cast<int>(std::clamp<int64_t>(static_cast<int64_t>(dst.count) + e.count, 1, 1'000'000));
    }
  }
  std::vector<FormHistoryEntry> out;
  out.reserve(merged.size());
  for (auto& [key, entry] : merged) out.push_back(std::move(entry));
  std::sort(out.begin(), out.end(), [](const FormHistoryEntry& a, const FormHistoryEntry& b) {
    if (a.date_last_used_s != b.date_last_used_s) return a.date_last_used_s > b.date_last_used_s;
    if (a.count != b.count) return a.count > b.count;
    if (a.name != b.name) return a.name < b.name;
    return a.value < b.value;
  });
  if (out.size() > limit) {
    tally.skipped += out.size() - limit;
    out.resize(limit);
  }
  tally.kept = out.size();
  return out;
}

inline std::string FormHistoryErrorCode(FormHistoryStatus st) {
  switch (st) {
    case FormHistoryStatus::kOk:
    case FormHistoryStatus::kMissing:
      return "";
    case FormHistoryStatus::kPermissionDenied:
      return "form_history_permission_denied";
    case FormHistoryStatus::kUnsupportedVersion:
      return "form_history_unsupported_version";
    case FormHistoryStatus::kReadFailed:
      return "form_history_read_failed";
    case FormHistoryStatus::kUnavailable:
      return "form_history_unavailable";
  }
  return "form_history_read_failed";
}

inline WebDataDecision SummarizeFormHistory(FormHistoryStatus st, int imported, int skipped) {
  (void)imported;
  (void)skipped;
  const std::string err = FormHistoryErrorCode(st);
  if (!err.empty()) return {"error", err};
  return {"done", ""};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FORM_HISTORY_POLICY_H_
