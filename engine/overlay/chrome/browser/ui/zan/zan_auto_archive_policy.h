#ifndef CHROME_BROWSER_UI_ZAN_ZAN_AUTO_ARCHIVE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_AUTO_ARCHIVE_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace zan {

inline constexpr char kAutoArchiveTabsAfterPref[] =
    "zan.auto_archive_tabs_after";

inline constexpr char kAutoArchiveTabsAfterOff[] = "off";
inline constexpr char kAutoArchiveTabsAfter12Hours[] = "12h";
inline constexpr char kAutoArchiveTabsAfter24Hours[] = "24h";
inline constexpr char kAutoArchiveTabsAfter7Days[] = "7d";
inline constexpr char kAutoArchiveTabsAfter30Days[] = "30d";

inline constexpr int64_t kAutoArchive12HoursSeconds = 12LL * 60LL * 60LL;
inline constexpr int64_t kAutoArchive24HoursSeconds = 24LL * 60LL * 60LL;
inline constexpr int64_t kAutoArchive7DaysSeconds = 7LL * 24LL * 60LL * 60LL;
inline constexpr int64_t kAutoArchive30DaysSeconds = 30LL * 24LL * 60LL * 60LL;

// Gentle startup settle delay and periodic sweep cadence for ZanInvarSidebar.
inline constexpr int64_t kAutoArchiveStartupDelaySeconds = 60;
inline constexpr int64_t kAutoArchiveSweepIntervalSeconds = 10LL * 60LL;
inline constexpr size_t kAutoArchiveMaxTabsPerSweep = 32;

enum class AutoArchiveTabsAfter {
  kOff,
  k12Hours,
  k24Hours,
  k7Days,
  k30Days,
};

constexpr bool IsValidAutoArchiveTabsAfterString(std::string_view value) {
  return value == kAutoArchiveTabsAfterOff ||
         value == kAutoArchiveTabsAfter12Hours ||
         value == kAutoArchiveTabsAfter24Hours ||
         value == kAutoArchiveTabsAfter7Days ||
         value == kAutoArchiveTabsAfter30Days;
}

constexpr AutoArchiveTabsAfter ParseAutoArchiveTabsAfter(
    std::string_view value) {
  if (value == kAutoArchiveTabsAfter12Hours) {
    return AutoArchiveTabsAfter::k12Hours;
  }
  if (value == kAutoArchiveTabsAfter24Hours) {
    return AutoArchiveTabsAfter::k24Hours;
  }
  if (value == kAutoArchiveTabsAfter7Days) {
    return AutoArchiveTabsAfter::k7Days;
  }
  if (value == kAutoArchiveTabsAfter30Days) {
    return AutoArchiveTabsAfter::k30Days;
  }
  return AutoArchiveTabsAfter::kOff;
}

constexpr std::string_view AutoArchiveTabsAfterToString(
    AutoArchiveTabsAfter policy) {
  switch (policy) {
    case AutoArchiveTabsAfter::kOff:
      return kAutoArchiveTabsAfterOff;
    case AutoArchiveTabsAfter::k12Hours:
      return kAutoArchiveTabsAfter12Hours;
    case AutoArchiveTabsAfter::k24Hours:
      return kAutoArchiveTabsAfter24Hours;
    case AutoArchiveTabsAfter::k7Days:
      return kAutoArchiveTabsAfter7Days;
    case AutoArchiveTabsAfter::k30Days:
      return kAutoArchiveTabsAfter30Days;
  }
  return kAutoArchiveTabsAfterOff;
}

constexpr int64_t AutoArchiveThresholdSeconds(AutoArchiveTabsAfter policy) {
  switch (policy) {
    case AutoArchiveTabsAfter::kOff:
      return 0;
    case AutoArchiveTabsAfter::k12Hours:
      return kAutoArchive12HoursSeconds;
    case AutoArchiveTabsAfter::k24Hours:
      return kAutoArchive24HoursSeconds;
    case AutoArchiveTabsAfter::k7Days:
      return kAutoArchive7DaysSeconds;
    case AutoArchiveTabsAfter::k30Days:
      return kAutoArchive30DaysSeconds;
  }
  return 0;
}

struct AutoArchiveTabCandidate {
  int tab_id = -1;
  bool is_pinned = false;
  bool is_favorite = false;
  bool is_in_folder = false;
  bool is_active = false;
  bool is_audible = false;
  bool is_playing_media = false;
  bool is_visible_in_split = false;
  bool needs_before_unload = false;
  bool is_placeholder = false;
  bool is_archive_pending = false;
  // Unix epoch seconds when the tab was last active. <= 0 means missing/invalid
  // and fails open (never archived).
  int64_t last_active_secs = 0;
};

enum class AutoArchiveDecision {
  kArchive,
  kSkipDisabled,
  kSkipInvalidTabId,
  kSkipPlaceholder,
  kSkipAlreadyPending,
  kSkipPinned,
  kSkipFavorite,
  kSkipInFolder,
  kSkipActive,
  kSkipVisibleInSplit,
  kSkipAudibleOrMedia,
  kSkipBeforeUnload,
  kSkipInvalidTimestamp,
  kSkipNotIdleEnough,
};

constexpr AutoArchiveDecision EvaluateAutoArchiveTab(
    AutoArchiveTabsAfter policy,
    const AutoArchiveTabCandidate& tab,
    int64_t now_secs) {
  const int64_t threshold_secs = AutoArchiveThresholdSeconds(policy);
  if (threshold_secs <= 0) {
    return AutoArchiveDecision::kSkipDisabled;
  }
  if (tab.tab_id <= 0) {
    return AutoArchiveDecision::kSkipInvalidTabId;
  }
  if (tab.is_placeholder) {
    return AutoArchiveDecision::kSkipPlaceholder;
  }
  if (tab.is_archive_pending) {
    return AutoArchiveDecision::kSkipAlreadyPending;
  }
  if (tab.is_pinned) {
    return AutoArchiveDecision::kSkipPinned;
  }
  if (tab.is_favorite) {
    return AutoArchiveDecision::kSkipFavorite;
  }
  if (tab.is_in_folder) {
    return AutoArchiveDecision::kSkipInFolder;
  }
  if (tab.is_active) {
    return AutoArchiveDecision::kSkipActive;
  }
  if (tab.is_visible_in_split) {
    return AutoArchiveDecision::kSkipVisibleInSplit;
  }
  if (tab.is_audible || tab.is_playing_media) {
    return AutoArchiveDecision::kSkipAudibleOrMedia;
  }
  if (tab.needs_before_unload) {
    return AutoArchiveDecision::kSkipBeforeUnload;
  }
  // Fail-open on missing, zero/negative, or future-skewed timestamps.
  if (now_secs <= 0 || tab.last_active_secs <= 0 ||
      tab.last_active_secs > now_secs) {
    return AutoArchiveDecision::kSkipInvalidTimestamp;
  }
  const int64_t idle_secs = now_secs - tab.last_active_secs;
  if (idle_secs < threshold_secs) {
    return AutoArchiveDecision::kSkipNotIdleEnough;
  }
  return AutoArchiveDecision::kArchive;
}

constexpr bool ShouldAutoArchiveTab(AutoArchiveTabsAfter policy,
                                    const AutoArchiveTabCandidate& tab,
                                    int64_t now_secs) {
  return EvaluateAutoArchiveTab(policy, tab, now_secs) ==
         AutoArchiveDecision::kArchive;
}

inline std::vector<int> SelectTabsForAutoArchive(
    AutoArchiveTabsAfter policy,
    const std::vector<AutoArchiveTabCandidate>& candidates,
    int64_t now_secs,
    size_t max_count = kAutoArchiveMaxTabsPerSweep) {
  std::vector<int> result;
  if (AutoArchiveThresholdSeconds(policy) <= 0 || max_count == 0) {
    return result;
  }
  struct RankedTab {
    int tab_id;
    int64_t last_active_secs;
    size_t input_order;
  };
  std::vector<RankedTab> eligible;
  eligible.reserve(candidates.size());
  for (size_t i = 0; i < candidates.size(); ++i) {
    const auto& tab = candidates[i];
    if (!ShouldAutoArchiveTab(policy, tab, now_secs)) {
      continue;
    }
    bool duplicate = false;
    for (const auto& existing : eligible) {
      if (existing.tab_id == tab.tab_id) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      eligible.push_back(RankedTab{tab.tab_id, tab.last_active_secs, i});
    }
  }
  std::stable_sort(eligible.begin(), eligible.end(),
                   [](const RankedTab& a, const RankedTab& b) {
                     if (a.last_active_secs != b.last_active_secs) {
                       return a.last_active_secs < b.last_active_secs;
                     }
                     return a.input_order < b.input_order;
                   });
  const size_t limit = eligible.size() < max_count ? eligible.size() : max_count;
  result.reserve(limit);
  for (size_t i = 0; i < limit; ++i) {
    result.push_back(eligible[i].tab_id);
  }
  return result;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_AUTO_ARCHIVE_POLICY_H_
