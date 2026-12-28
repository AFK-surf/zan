#include "chrome/browser/ui/zan/zan_auto_archive_policy.h"

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

using zan::AutoArchiveDecision;
using zan::AutoArchiveTabCandidate;
using zan::AutoArchiveTabsAfter;
using zan::AutoArchiveTabsAfterToString;
using zan::AutoArchiveThresholdSeconds;
using zan::EvaluateAutoArchiveTab;
using zan::IsValidAutoArchiveTabsAfterString;
using zan::kAutoArchive12HoursSeconds;
using zan::kAutoArchive24HoursSeconds;
using zan::kAutoArchive30DaysSeconds;
using zan::kAutoArchive7DaysSeconds;
using zan::kAutoArchiveMaxTabsPerSweep;
using zan::kAutoArchiveTabsAfter12Hours;
using zan::kAutoArchiveTabsAfter24Hours;
using zan::kAutoArchiveTabsAfter30Days;
using zan::kAutoArchiveTabsAfter7Days;
using zan::kAutoArchiveTabsAfterOff;
using zan::ParseAutoArchiveTabsAfter;
using zan::SelectTabsForAutoArchive;
using zan::ShouldAutoArchiveTab;

int g_failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

AutoArchiveTabCandidate MakeIdleUnpinnedTab(int id, int64_t last_active_secs) {
  AutoArchiveTabCandidate tab;
  tab.tab_id = id;
  tab.last_active_secs = last_active_secs;
  return tab;
}

void TestStringParsingAndThresholds() {
  Expect(IsValidAutoArchiveTabsAfterString(kAutoArchiveTabsAfterOff),
         "off is valid");
  Expect(IsValidAutoArchiveTabsAfterString(kAutoArchiveTabsAfter12Hours),
         "12h is valid");
  Expect(IsValidAutoArchiveTabsAfterString(kAutoArchiveTabsAfter24Hours),
         "24h is valid");
  Expect(IsValidAutoArchiveTabsAfterString(kAutoArchiveTabsAfter7Days),
         "7d is valid");
  Expect(IsValidAutoArchiveTabsAfterString(kAutoArchiveTabsAfter30Days),
         "30d is valid");
  Expect(!IsValidAutoArchiveTabsAfterString(""), "empty is invalid");
  Expect(!IsValidAutoArchiveTabsAfterString("1h"), "1h is invalid");
  Expect(!IsValidAutoArchiveTabsAfterString("OFF"), "uppercase OFF is invalid");
  Expect(!IsValidAutoArchiveTabsAfterString("never"), "never is invalid");

  Expect(ParseAutoArchiveTabsAfter("off") == AutoArchiveTabsAfter::kOff,
         "parse off");
  Expect(ParseAutoArchiveTabsAfter("12h") == AutoArchiveTabsAfter::k12Hours,
         "parse 12h");
  Expect(ParseAutoArchiveTabsAfter("24h") == AutoArchiveTabsAfter::k24Hours,
         "parse 24h");
  Expect(ParseAutoArchiveTabsAfter("7d") == AutoArchiveTabsAfter::k7Days,
         "parse 7d");
  Expect(ParseAutoArchiveTabsAfter("30d") == AutoArchiveTabsAfter::k30Days,
         "parse 30d");
  Expect(ParseAutoArchiveTabsAfter("") == AutoArchiveTabsAfter::kOff,
         "empty defaults to off (fail-safe)");
  Expect(ParseAutoArchiveTabsAfter("garbage") == AutoArchiveTabsAfter::kOff,
         "unknown defaults to off (fail-safe)");

  Expect(AutoArchiveTabsAfterToString(AutoArchiveTabsAfter::kOff) == "off",
         "to string off");
  Expect(AutoArchiveTabsAfterToString(AutoArchiveTabsAfter::k12Hours) == "12h",
         "to string 12h");
  Expect(AutoArchiveTabsAfterToString(AutoArchiveTabsAfter::k24Hours) == "24h",
         "to string 24h");
  Expect(AutoArchiveTabsAfterToString(AutoArchiveTabsAfter::k7Days) == "7d",
         "to string 7d");
  Expect(AutoArchiveTabsAfterToString(AutoArchiveTabsAfter::k30Days) == "30d",
         "to string 30d");

  Expect(AutoArchiveThresholdSeconds(AutoArchiveTabsAfter::kOff) == 0,
         "off threshold is 0");
  Expect(AutoArchiveThresholdSeconds(AutoArchiveTabsAfter::k12Hours) ==
             kAutoArchive12HoursSeconds,
         "12h threshold is 43200s");
  Expect(AutoArchiveThresholdSeconds(AutoArchiveTabsAfter::k24Hours) ==
             kAutoArchive24HoursSeconds,
         "24h threshold is 86400s");
  Expect(AutoArchiveThresholdSeconds(AutoArchiveTabsAfter::k7Days) ==
             kAutoArchive7DaysSeconds,
         "7d threshold is 604800s");
  Expect(AutoArchiveThresholdSeconds(AutoArchiveTabsAfter::k30Days) ==
             kAutoArchive30DaysSeconds,
         "30d threshold is 2592000s");
}

void TestDefaultOffNeverArchives() {
  constexpr int64_t kNow = 1'800'000'000LL;
  const auto very_old = MakeIdleUnpinnedTab(10, kNow - kAutoArchive30DaysSeconds * 2);
  Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::kOff, very_old, kNow) ==
             AutoArchiveDecision::kSkipDisabled,
         "Off policy never archives even very old tabs");
  Expect(!ShouldAutoArchiveTab(AutoArchiveTabsAfter::kOff, very_old, kNow),
         "ShouldAutoArchiveTab false when off");
}

void TestThresholdBoundaries() {
  constexpr int64_t kNow = 1'800'000'000LL;
  struct Case {
    AutoArchiveTabsAfter policy;
    int64_t threshold;
    const char* name;
  };
  const Case cases[] = {
      {AutoArchiveTabsAfter::k12Hours, kAutoArchive12HoursSeconds, "12h"},
      {AutoArchiveTabsAfter::k24Hours, kAutoArchive24HoursSeconds, "24h"},
      {AutoArchiveTabsAfter::k7Days, kAutoArchive7DaysSeconds, "7d"},
      {AutoArchiveTabsAfter::k30Days, kAutoArchive30DaysSeconds, "30d"},
  };
  for (const auto& c : cases) {
    const auto just_under = MakeIdleUnpinnedTab(1, kNow - (c.threshold - 1));
    const auto exact = MakeIdleUnpinnedTab(2, kNow - c.threshold);
    const auto over = MakeIdleUnpinnedTab(3, kNow - (c.threshold + 1));
    Expect(EvaluateAutoArchiveTab(c.policy, just_under, kNow) ==
               AutoArchiveDecision::kSkipNotIdleEnough,
           c.name);
    Expect(EvaluateAutoArchiveTab(c.policy, exact, kNow) ==
               AutoArchiveDecision::kArchive,
           c.name);
    Expect(EvaluateAutoArchiveTab(c.policy, over, kNow) ==
               AutoArchiveDecision::kArchive,
           c.name);
  }
}

void TestSafetyExemptionsPositiveAndNegative() {
  constexpr int64_t kNow = 1'800'000'000LL;
  constexpr int64_t kOld = kNow - kAutoArchive30DaysSeconds - 100;

  // Baseline positive: plain idle unpinned tab IS archived.
  const auto baseline = MakeIdleUnpinnedTab(42, kOld);
  Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, baseline, kNow) ==
             AutoArchiveDecision::kArchive,
         "plain idle unpinned tab is archived");

  // Negative: invalid tab_id
  {
    auto t = baseline;
    t.tab_id = 0;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipInvalidTabId,
           "tab_id 0 skipped");
    t.tab_id = -5;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipInvalidTabId,
           "negative tab_id skipped");
  }

  // Negative: pinned tab
  {
    auto t = baseline;
    t.is_pinned = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipPinned,
           "pinned tab never archived");
  }

  // Negative: favorite / essential tab
  {
    auto t = baseline;
    t.is_favorite = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipFavorite,
           "favorite tab never archived");
  }

  // Negative: folder tab
  {
    auto t = baseline;
    t.is_in_folder = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipInFolder,
           "folder tab never archived");
  }

  // Negative: active tab
  {
    auto t = baseline;
    t.is_active = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipActive,
           "active tab never archived");
  }

  // Negative: visible split pane tab
  {
    auto t = baseline;
    t.is_visible_in_split = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipVisibleInSplit,
           "visible split pane tab never archived");
  }

  // Negative: audible tab
  {
    auto t = baseline;
    t.is_audible = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipAudibleOrMedia,
           "audible tab never archived");
  }

  // Negative: playing media session tab (even if muted)
  {
    auto t = baseline;
    t.is_playing_media = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipAudibleOrMedia,
           "playing media tab never archived");
  }

  // Negative & positive: unsaved form / beforeunload handler
  {
    auto t = baseline;
    t.needs_before_unload = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipBeforeUnload,
           "beforeunload tab never archived");
    Expect(!ShouldAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow),
           "beforeunload tab fails open");
    t.needs_before_unload = false;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kArchive,
           "clearing beforeunload restores eligibility");
  }

  // Negative: placeholder tab
  {
    auto t = baseline;
    t.is_placeholder = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipPlaceholder,
           "placeholder tab never archived");
  }

  // Negative: already pending archive
  {
    auto t = baseline;
    t.is_archive_pending = true;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipAlreadyPending,
           "pending archive tab skipped");
  }

  // Negative: missing / zero / negative / future-skewed timestamps (fail-open)
  {
    auto t = baseline;
    t.last_active_secs = 0;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipInvalidTimestamp,
           "missing last_active (0) fails open");
    t.last_active_secs = -100;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipInvalidTimestamp,
           "negative last_active fails open");
    t.last_active_secs = kNow + 1;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipInvalidTimestamp,
           "future last_active fails open");
    t.last_active_secs = std::numeric_limits<int64_t>::max();
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, kNow) ==
               AutoArchiveDecision::kSkipInvalidTimestamp,
           "max int64 last_active fails open");
    t.last_active_secs = kOld;
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, 0) ==
               AutoArchiveDecision::kSkipInvalidTimestamp,
           "zero now_secs fails open");
    Expect(EvaluateAutoArchiveTab(AutoArchiveTabsAfter::k12Hours, t, -1) ==
               AutoArchiveDecision::kSkipInvalidTimestamp,
           "negative now_secs fails open");
  }
}

void TestSelectionOrderingDedupAndCap() {
  constexpr int64_t kNow = 1'800'000'000LL;
  std::vector<AutoArchiveTabCandidate> candidates;

  // Mixed eligible, exempt, duplicate, and fresh tabs.
  candidates.push_back(MakeIdleUnpinnedTab(101, kNow - kAutoArchive24HoursSeconds - 50));
  auto pinned = MakeIdleUnpinnedTab(102, kNow - kAutoArchive30DaysSeconds);
  pinned.is_pinned = true;
  candidates.push_back(pinned);

  candidates.push_back(MakeIdleUnpinnedTab(103, kNow - kAutoArchive7DaysSeconds));
  // Duplicate of 103
  candidates.push_back(MakeIdleUnpinnedTab(103, kNow - kAutoArchive30DaysSeconds));
  // Fresh tab (not idle enough for 24h)
  candidates.push_back(MakeIdleUnpinnedTab(104, kNow - kAutoArchive12HoursSeconds));
  // Tie with 103 on last_active_secs -> preserves input order (103 before 105)
  candidates.push_back(MakeIdleUnpinnedTab(105, kNow - kAutoArchive7DaysSeconds));
  // Active split partner -> exempt
  auto split_partner = MakeIdleUnpinnedTab(106, kNow - kAutoArchive30DaysSeconds);
  split_partner.is_visible_in_split = true;
  candidates.push_back(split_partner);
  // Unsaved form / beforeunload -> exempt
  auto dirty_form = MakeIdleUnpinnedTab(107, kNow - kAutoArchive30DaysSeconds);
  dirty_form.needs_before_unload = true;
  candidates.push_back(dirty_form);

  const auto picked =
      SelectTabsForAutoArchive(AutoArchiveTabsAfter::k24Hours, candidates, kNow);
  Expect(picked.size() == 3, "exactly 3 eligible unique tabs picked");
  if (picked.size() == 3) {
    Expect(picked[0] == 103, "oldest tab 103 first");
    Expect(picked[1] == 105, "tie-break preserves input order (105 second)");
    Expect(picked[2] == 101, "less-old eligible tab 101 third");
  }

  // Cap per sweep respected.
  const auto capped = SelectTabsForAutoArchive(
      AutoArchiveTabsAfter::k24Hours, candidates, kNow, /*max_count=*/2);
  Expect(capped.size() == 2 && capped[0] == 103 && capped[1] == 105,
         "max_count cap keeps oldest tabs");

  // Default cap constant is sane and positive.
  Expect(kAutoArchiveMaxTabsPerSweep > 0, "default max_count positive");

  // Off policy returns empty.
  const auto off =
      SelectTabsForAutoArchive(AutoArchiveTabsAfter::kOff, candidates, kNow);
  Expect(off.empty(), "off policy selects nothing");
}

}  // namespace

int main() {
  TestStringParsingAndThresholds();
  TestDefaultOffNeverArchives();
  TestThresholdBoundaries();
  TestSafetyExemptionsPositiveAndNegative();
  TestSelectionOrderingDedupAndCap();
  if (g_failures > 0) {
    std::fprintf(stderr, "auto_archive_policy_test: %d failure(s)\n",
                 g_failures);
    return 1;
  }
  return 0;
}
