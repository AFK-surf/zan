#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_POLICY_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace zan {

// Mirrors `omnibox::AutocompleteMatchType` integer values from Chromium M159
// `components/omnibox/browser/autocomplete_match_type.h` so pure C++20 unit
// tests can exercise classification without Chromium headers.
enum class ZanOmniMatchKind {
  kCalc,
  kBookmark,
  kHistory,
  kDirectUrl,
  kSearch,
  kSearchSuggest,
  kSkip,
};

inline constexpr int kM159MatchUrlWhatYouTyped = 0;
inline constexpr int kM159MatchHistoryUrl = 1;
inline constexpr int kM159MatchHistoryTitle = 2;
inline constexpr int kM159MatchHistoryBody = 3;
inline constexpr int kM159MatchHistoryKeyword = 4;
inline constexpr int kM159MatchNavsuggest = 5;
inline constexpr int kM159MatchSearchWhatYouTyped = 6;
inline constexpr int kM159MatchSearchHistory = 7;
inline constexpr int kM159MatchSearchSuggest = 8;
inline constexpr int kM159MatchSearchSuggestEntity = 9;
inline constexpr int kM159MatchSearchSuggestTail = 10;
inline constexpr int kM159MatchSearchSuggestPersonalized = 11;
inline constexpr int kM159MatchSearchSuggestProfile = 12;
inline constexpr int kM159MatchSearchOtherEngine = 13;
inline constexpr int kM159MatchBookmarkTitle = 16;
inline constexpr int kM159MatchNavsuggestPersonalized = 17;
inline constexpr int kM159MatchCalculator = 18;
inline constexpr int kM159MatchPedal = 25;
inline constexpr int kM159MatchOpenTab = 30;
inline constexpr int kM159MatchHistoryCluster = 31;
inline constexpr int kM159MatchNullResultMessage = 32;
inline constexpr int kM159MatchHistoryEmbeddings = 36;

inline ZanOmniMatchKind ClassifyOmniboxMatchType(int raw_type,
                                                 bool is_search_type,
                                                 bool has_destination_url) {
  if (!has_destination_url) {
    return ZanOmniMatchKind::kSkip;
  }
  switch (raw_type) {
    case kM159MatchCalculator:
      return ZanOmniMatchKind::kCalc;
    case kM159MatchBookmarkTitle:
      return ZanOmniMatchKind::kBookmark;
    case kM159MatchHistoryUrl:
    case kM159MatchHistoryTitle:
    case kM159MatchHistoryBody:
    case kM159MatchHistoryKeyword:
    case kM159MatchHistoryCluster:
    case kM159MatchHistoryEmbeddings:
      return ZanOmniMatchKind::kHistory;
    case kM159MatchUrlWhatYouTyped:
    case kM159MatchNavsuggest:
    case kM159MatchNavsuggestPersonalized:
      return ZanOmniMatchKind::kDirectUrl;
    case kM159MatchSearchWhatYouTyped:
    case kM159MatchSearchOtherEngine:
      return ZanOmniMatchKind::kSearch;
    case kM159MatchSearchHistory:
    case kM159MatchSearchSuggest:
    case kM159MatchSearchSuggestEntity:
    case kM159MatchSearchSuggestTail:
    case kM159MatchSearchSuggestPersonalized:
    case kM159MatchSearchSuggestProfile:
      return ZanOmniMatchKind::kSearchSuggest;
    case kM159MatchOpenTab:
    case kM159MatchNullResultMessage:
    case kM159MatchPedal:
      return ZanOmniMatchKind::kSkip;
    default:
      return is_search_type ? ZanOmniMatchKind::kSearchSuggest
                            : ZanOmniMatchKind::kDirectUrl;
  }
}

inline std::string_view ZanOmniMatchCategoryName(ZanOmniMatchKind kind) {
  switch (kind) {
    case ZanOmniMatchKind::kCalc:
      return "calc";
    case ZanOmniMatchKind::kBookmark:
      return "bookmark";
    case ZanOmniMatchKind::kHistory:
      return "history";
    case ZanOmniMatchKind::kDirectUrl:
      return "url";
    case ZanOmniMatchKind::kSearch:
      return "search";
    case ZanOmniMatchKind::kSearchSuggest:
      return "searchSuggest";
    case ZanOmniMatchKind::kSkip:
      return "";
  }
  return "";
}

// Formats `(title, subtitle)` for a single Chromium AutocompleteMatch row.
inline std::pair<std::string, std::string> FormatOmniboxRowTitleAndSubtitle(
    ZanOmniMatchKind kind,
    std::string_view contents,
    std::string_view description,
    std::string_view destination_url) {
  if (kind == ZanOmniMatchKind::kCalc) {
    std::string title =
        description.empty() ? std::string(contents) : std::string(description);
    std::string subtitle =
        description.empty() ? std::string() : std::string(contents);
    return {std::move(title), std::move(subtitle)};
  }
  if (kind == ZanOmniMatchKind::kSearch ||
      kind == ZanOmniMatchKind::kSearchSuggest) {
    std::string title =
        contents.empty() ? std::string(description) : std::string(contents);
    std::string subtitle =
        description == title ? std::string() : std::string(description);
    return {std::move(title), std::move(subtitle)};
  }
  // URL / Bookmark / History: prefer page title (`description`), fall back to
  // `contents`, then `destination_url`.
  std::string title;
  if (!description.empty()) {
    title = std::string(description);
  } else if (!contents.empty()) {
    title = std::string(contents);
  } else {
    title = std::string(destination_url);
  }
  return {std::move(title), std::string(destination_url)};
}

// Rejects cross-Profile or stale-sequence async AutocompleteController updates.
inline bool ShouldAcceptOmniboxResult(std::string_view active_profile_id,
                                      std::string_view result_profile_id,
                                      uint64_t active_seq,
                                      uint64_t result_seq) {
  if (active_seq == 0 || result_seq != active_seq) {
    return false;
  }
  if (!active_profile_id.empty() && !result_profile_id.empty() &&
      active_profile_id != result_profile_id) {
    return false;
  }
  return true;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_POLICY_H_
