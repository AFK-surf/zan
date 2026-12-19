#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_POLICY_H_

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

// Distinguishes real sidebar base-state mutations (tabs, spaces, favorites,
// folders, site controls, profile, extensions, downloads) from pure omnibox
// autocomplete result pushes so late/hidden omnibox updates never dirty a
// warm hidden overlay's synced base snapshot.
enum class OverlaySnapshotUpdateKind {
  kBaseState,
  kOmniboxOnly,
};

enum class OverlayOpenPushMode {
  kFullSnapshot,
  kDeltaOnly,
};

enum class OverlayOmniboxPushMode {
  kSkip,
  kFullSnapshot,
  kOmniboxDeltaOnly,
};

// Keep up to `kMaxWarmHiddenOverlays` hidden overlay swapchains warm for 120s
// before idle teardown (surface-pool pressure still reclaims immediately via
// `ZanOverlayWidget::ReclaimOneHiddenOverlay()`).
inline constexpr int kZanHiddenOverlayReclaimDelaySeconds = 120;

// Only real base-state changes while the overlay is hidden invalidate the
// warm overlay's cached base snapshot; pure omnibox updates while hidden are
// ignored without forcing the next reopen back to a full snapshot.
inline bool ShouldInvalidateOverlayBase(bool overlay_showing,
                                        OverlaySnapshotUpdateKind kind) {
  return !overlay_showing && kind == OverlaySnapshotUpdateKind::kBaseState;
}

// Guards deferred `omniboxQuery` PostTask delivery against stopped/superseded
// sessions and hidden overlays so stale callbacks never build or push a
// snapshot after `StopOmniboxSession()` or `Hide()`.
inline bool ShouldDeliverOmniboxPostTask(uint64_t current_generation,
                                         uint64_t expected_generation,
                                         uint64_t current_seq,
                                         uint64_t expected_seq,
                                         bool overlay_showing) {
  return overlay_showing && expected_generation != 0 &&
         current_generation == expected_generation && expected_seq != 0 &&
         current_seq == expected_seq;
}

// Pure state machine tracking whether a warm `ZanOverlayWidget` surface holds
// an up-to-date base snapshot and can reopen via `PushInvarOverlayDeltaOnly`.
struct OverlaySyncState {
  bool base_synced = false;

  void Reset() { base_synced = false; }
  void MarkBaseSynced() { base_synced = true; }

  // Processes a sidebar/omnibox snapshot update. Returns true iff the overlay
  // is currently visible and should push the updated snapshot.
  bool OnSnapshotUpdated(bool overlay_showing,
                         OverlaySnapshotUpdateKind kind) {
    if (!overlay_showing) {
      if (ShouldInvalidateOverlayBase(overlay_showing, kind)) {
        base_synced = false;
      }
      return false;
    }
    return true;
  }

  OverlayOpenPushMode PlanOpenPush(bool has_pending_sidebar_snapshot,
                                   bool has_overlay_delta_cap) const {
    if (base_synced && !has_pending_sidebar_snapshot && has_overlay_delta_cap) {
      return OverlayOpenPushMode::kDeltaOnly;
    }
    return OverlayOpenPushMode::kFullSnapshot;
  }

  OverlayOmniboxPushMode PlanOmniboxPush(bool overlay_showing,
                                         bool has_omnibox_delta_cap) const {
    if (!overlay_showing) {
      return OverlayOmniboxPushMode::kSkip;
    }
    if (base_synced && has_omnibox_delta_cap) {
      return OverlayOmniboxPushMode::kOmniboxDeltaOnly;
    }
    return OverlayOmniboxPushMode::kFullSnapshot;
  }
};

// Decides whether an omnibox result update from `ZanInvarSidebar` can skip
// `BuildSnapshot()` completely and push only `{"omniboxOnly":true,"omnibox":{...}}`.
inline OverlayOmniboxPushMode PlanSidebarOmniboxDispatch(
    bool overlay_showing,
    bool empty_ntp_showing,
    bool popup_active,
    const OverlaySyncState& overlay_sync_state,
    bool has_omnibox_delta_cap) {
  if (!overlay_showing && !empty_ntp_showing) {
    return OverlayOmniboxPushMode::kSkip;
  }
  if (overlay_showing && !empty_ntp_showing && !popup_active) {
    return overlay_sync_state.PlanOmniboxPush(/*overlay_showing=*/true,
                                              has_omnibox_delta_cap);
  }
  return OverlayOmniboxPushMode::kFullSnapshot;
}

inline constexpr size_t kMaxEmptyQueryTopSites = 8;

struct ZanTopSiteEntry {
  std::string url;
  std::string title;
  bool is_prepopulated = false;
  bool is_default_search_results_page = false;
};

struct ZanTopSiteRow {
  std::string category;
  std::string title;
  std::string url;
  std::string subtitle;
};

struct ZanHistoryFallbackEntry {
  std::string url;
  std::string title;
  int visit_count = 1;
  int typed_count = 0;
  int64_t last_visit_us = 0;  // µs since Windows epoch (1601-01-01)
  bool is_prepopulated = false;
  bool is_default_search_results_page = false;
  bool is_blocked = false;
};

inline bool IsAsciiWhitespace(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

inline std::string_view TrimAsciiView(std::string_view sv) {
  while (!sv.empty() && IsAsciiWhitespace(sv.front())) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && IsAsciiWhitespace(sv.back())) {
    sv.remove_suffix(1);
  }
  return sv;
}

inline bool StartsWithCaseInsensitive(std::string_view text,
                                      std::string_view prefix) {
  if (text.size() < prefix.size()) {
    return false;
  }
  for (size_t i = 0; i < prefix.size(); ++i) {
    const unsigned char a = static_cast<unsigned char>(text[i]);
    const unsigned char b = static_cast<unsigned char>(prefix[i]);
    if (std::tolower(a) != std::tolower(b)) {
      return false;
    }
  }
  return true;
}

// Only regular web pages (`http://` / `https://` with a non-empty host) are
// eligible as empty-query Command Bar top sites; internal URLs (`chrome://`,
// `chrome-extension://`, `about:`, `devtools://`, `file://`, etc.) are dropped.
inline bool IsAllowedTopSiteUrl(std::string_view raw_url) {
  const std::string_view url = TrimAsciiView(raw_url);
  std::string_view rest;
  if (StartsWithCaseInsensitive(url, "https://")) {
    rest = url.substr(8);
  } else if (StartsWithCaseInsensitive(url, "http://")) {
    rest = url.substr(7);
  } else {
    return false;
  }
  if (rest.empty()) {
    return false;
  }
  const size_t slash = rest.find_first_of("/?#");
  const std::string_view authority =
      slash == std::string_view::npos ? rest : rest.substr(0, slash);
  return !authority.empty() && authority != "." && authority != "..";
}

// Only site-bearing omnibox rows display a site favicon in the Command Bar;
// search / calculator / action rows do not and should not trigger FaviconService.
inline bool ShouldPrefetchFaviconForOmniboxCategory(std::string_view category) {
  return category == "history" || category == "bookmark" || category == "url";
}

// Formats a compact host/path subtitle (e.g. `x.com/home`, `bilibili.com`),
// stripping scheme, leading `www.`, and bare-origin root slash while preserving
// query parameters (matching the Zen Command Bar reference).
inline std::string FormatTopSiteSubtitle(std::string_view raw_url) {
  std::string_view s = TrimAsciiView(raw_url);
  if (StartsWithCaseInsensitive(s, "https://")) {
    s.remove_prefix(8);
  } else if (StartsWithCaseInsensitive(s, "http://")) {
    s.remove_prefix(7);
  }
  if (StartsWithCaseInsensitive(s, "www.") && s.size() > 4) {
    s.remove_prefix(4);
  }
  while (s.size() > 1 && s.back() == '/') {
    // Strip trailing slash only when there is no deeper path (bare origin)
    // or a single trailing slash on the root path.
    const size_t first_slash = s.find('/');
    if (first_slash == s.size() - 1) {
      s.remove_suffix(1);
    } else {
      break;
    }
  }
  return std::string(s);
}

inline std::vector<ZanTopSiteRow> FilterAndFormatTopSites(
    const std::vector<ZanTopSiteEntry>& raw,
    size_t max_items = kMaxEmptyQueryTopSites) {
  std::vector<ZanTopSiteRow> out;
  if (max_items == 0) {
    return out;
  }
  out.reserve(std::min(raw.size(), max_items));
  std::set<std::string> seen_urls;
  for (const ZanTopSiteEntry& entry : raw) {
    if (out.size() >= max_items) {
      break;
    }
    if (entry.is_prepopulated || entry.is_default_search_results_page) {
      continue;
    }
    const std::string_view trimmed_url = TrimAsciiView(entry.url);
    if (!IsAllowedTopSiteUrl(trimmed_url)) {
      continue;
    }
    std::string url_str(trimmed_url);
    if (!seen_urls.insert(url_str).second) {
      continue;
    }
    std::string subtitle = FormatTopSiteSubtitle(url_str);
    const std::string_view trimmed_title = TrimAsciiView(entry.title);
    std::string title =
        trimmed_title.empty() ? subtitle : std::string(trimmed_title);
    out.push_back(ZanTopSiteRow{
        .category = std::string(ZanOmniMatchCategoryName(ZanOmniMatchKind::kHistory)),
        .title = std::move(title),
        .url = std::move(url_str),
        .subtitle = std::move(subtitle),
    });
  }
  return out;
}

// Extracts a normalized lowercase host key for per-site aggregation, stripping
// scheme, userinfo, `:port`, and leading `www.`/`mobile.`/`touch.`/`m.` (matching
// Chromium's VisitSegmentDatabase::ComputeSegmentName) while keeping distinct
// subdomains separate (e.g. `t.bilibili.com` vs `bilibili.com`).
inline std::string ExtractTopSiteHostKey(std::string_view raw_url) {
  std::string_view url = TrimAsciiView(raw_url);
  if (StartsWithCaseInsensitive(url, "https://")) {
    url.remove_prefix(8);
  } else if (StartsWithCaseInsensitive(url, "http://")) {
    url.remove_prefix(7);
  } else {
    return "";
  }
  const size_t slash = url.find_first_of("/?#");
  std::string_view authority =
      slash == std::string_view::npos ? url : url.substr(0, slash);
  if (const size_t at = authority.rfind('@'); at != std::string_view::npos) {
    authority.remove_prefix(at + 1);
  }
  if (authority.empty()) {
    return "";
  }
  std::string_view host_view = authority;
  if (authority.front() == '[') {
    const size_t close = authority.find(']');
    if (close == std::string_view::npos) {
      return "";
    }
    host_view = authority.substr(0, close + 1);
  } else if (const size_t colon = authority.find(':');
             colon != std::string_view::npos) {
    host_view = authority.substr(0, colon);
  }
  if (host_view.empty() || host_view == "." || host_view == "..") {
    return "";
  }
  std::string host;
  host.reserve(host_view.size());
  for (char ch : host_view) {
    host.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  for (std::string_view prefix : {"www.", "mobile.", "touch.", "m."}) {
    if (host.size() > prefix.size() && host.starts_with(prefix)) {
      host.erase(0, prefix.size());
      break;
    }
  }
  if (host.empty() || host == "." || host == "..") {
    return "";
  }
  return host;
}

inline bool AreTopSiteRowsEquivalent(const std::vector<ZanTopSiteRow>& a,
                                     const std::vector<ZanTopSiteRow>& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].url != b[i].url || a[i].title != b[i].title) {
      return false;
    }
  }
  return true;
}

// Once live HistoryService results have been published for the active empty
// query, a late asynchronous TopSites disk-cache callback must not overwrite
// them with stale cached rows.
inline bool ShouldApplyAsyncTopSitesResult(
    bool received_live_history_empty_rows) {
  return !received_live_history_empty_rows;
}

inline constexpr int kMinTopSitesSyncIntervalSeconds = 60;

// Throttles opportunistic `TopSites::SyncWithHistory()` calls from empty
// omnibox queries so repeated Cmd+T openings do not hammer TopSites while
// keeping it fresh once loaded (`elapsed_seconds < 0` means never synced yet).
inline bool ShouldTriggerTopSitesSync(bool rows_differ,
                                      bool top_sites_loaded,
                                      int64_t elapsed_seconds) {
  if (!rows_differ || !top_sites_loaded) {
    return false;
  }
  return elapsed_seconds < 0 ||
         elapsed_seconds >= kMinTopSitesSyncIntervalSeconds;
}

// Merges live `TopSites`/`QueryMostVisitedURLs` rows with site-aggregated
// recent history fallback rows so freshly visited or legacy-migrated profiles
// (where `segments` has fewer than `max_items` entries) still populate empty
// Command Bar top sites without duplicate subdomains or noise.
inline std::vector<ZanTopSiteRow> MergeTopSitesWithHistoryFallback(
    const std::vector<ZanTopSiteRow>& primary_rows,
    const std::vector<ZanHistoryFallbackEntry>& history_entries,
    int64_t now_us,
    size_t max_items = kMaxEmptyQueryTopSites) {
  std::vector<ZanTopSiteRow> out;
  if (max_items == 0) {
    return out;
  }
  const size_t keep_primary = std::min(primary_rows.size(), max_items);
  out.reserve(max_items);
  for (size_t i = 0; i < keep_primary; ++i) {
    out.push_back(primary_rows[i]);
  }
  if (out.size() >= max_items) {
    return out;
  }

  std::set<std::string> seen_urls;
  std::set<std::string> seen_hosts;
  for (const ZanTopSiteRow& row : out) {
    seen_urls.insert(row.url);
    const std::string host = ExtractTopSiteHostKey(row.url);
    if (!host.empty()) {
      seen_hosts.insert(host);
    }
  }
  // Exclude the entire host of any blocked entry so blocking a site's root URL
  // prevents its subpages from surfacing via history fallback.
  for (const ZanHistoryFallbackEntry& entry : history_entries) {
    if (!entry.is_blocked) {
      continue;
    }
    const std::string host = ExtractTopSiteHostKey(TrimAsciiView(entry.url));
    if (!host.empty()) {
      seen_hosts.insert(host);
    }
  }

  struct RepCandidate {
    std::string url;
    std::string title;
    int typed_count = 0;
    int visit_count = 1;
    int64_t last_visit_us = 0;
    bool is_root = false;
    bool has_query = false;
    size_t path_len = 0;
  };
  auto make_rep = [](const std::string& url,
                     std::string_view title,
                     int typed_count,
                     int visit_count,
                     int64_t last_visit_us) -> RepCandidate {
    std::string_view rest = url;
    if (StartsWithCaseInsensitive(rest, "https://")) {
      rest.remove_prefix(8);
    } else if (StartsWithCaseInsensitive(rest, "http://")) {
      rest.remove_prefix(7);
    }
    const size_t slash = rest.find_first_of("/?#");
    std::string_view tail =
        slash == std::string_view::npos ? std::string_view() : rest.substr(slash);
    const size_t q = tail.find_first_of("?#");
    const bool has_query = q != std::string_view::npos;
    const std::string_view path =
        has_query ? tail.substr(0, q) : tail;
    const bool is_root = path.empty() || path == "/";
    return RepCandidate{
        .url = url,
        .title = std::string(title),
        .typed_count = typed_count,
        .visit_count = visit_count,
        .last_visit_us = last_visit_us,
        .is_root = is_root,
        .has_query = has_query,
        .path_len = is_root ? 0 : path.size(),
    };
  };
  auto is_better_rep = [](const RepCandidate& cand,
                          const RepCandidate& best) -> bool {
    const bool cand_typed = cand.typed_count > 0;
    const bool best_typed = best.typed_count > 0;
    if (cand_typed != best_typed) {
      return cand_typed;
    }
    const bool cand_clean_root = cand.is_root && !cand.has_query;
    const bool best_clean_root = best.is_root && !best.has_query;
    if (cand_clean_root != best_clean_root) {
      return cand_clean_root;
    }
    if (cand.typed_count != best.typed_count) {
      return cand.typed_count > best.typed_count;
    }
    if (cand.has_query != best.has_query) {
      return !cand.has_query;
    }
    if (cand.path_len != best.path_len) {
      return cand.path_len < best.path_len;
    }
    if (cand.visit_count != best.visit_count) {
      return cand.visit_count > best.visit_count;
    }
    if (cand.last_visit_us != best.last_visit_us) {
      return cand.last_visit_us > best.last_visit_us;
    }
    return cand.url < best.url;
  };

  struct HostBucket {
    double total_score = 0.0;
    int64_t latest_visit_us = 0;
    bool has_rep = false;
    RepCandidate best;
  };

  constexpr double kDayUsDouble = 86'400'000'000.0;
  std::map<std::string, HostBucket> buckets;
  for (const ZanHistoryFallbackEntry& entry : history_entries) {
    if (entry.is_prepopulated || entry.is_default_search_results_page ||
        entry.is_blocked) {
      continue;
    }
    const std::string_view trimmed_url = TrimAsciiView(entry.url);
    if (!IsAllowedTopSiteUrl(trimmed_url)) {
      continue;
    }
    const std::string url_str(trimmed_url);
    if (seen_urls.contains(url_str)) {
      continue;
    }
    const std::string host_key = ExtractTopSiteHostKey(trimmed_url);
    if (host_key.empty() || seen_hosts.contains(host_key)) {
      continue;
    }
    const double days_ago =
        (now_us > 0 && entry.last_visit_us > 0 && now_us > entry.last_visit_us)
            ? static_cast<double>(now_us - entry.last_visit_us) / kDayUsDouble
            : 0.0;
    const double recency = 1.0 + 2.0 / (1.0 + days_ago / 7.0);
    const int visits = std::max(entry.visit_count, 1);
    const int typed = std::max(entry.typed_count, 0);
    const double contribution =
        recency * (1.0 + std::log(static_cast<double>(visits)) +
                   2.0 * std::log(1.0 + static_cast<double>(typed)));

    HostBucket& bucket = buckets[host_key];
    bucket.total_score += contribution;
    if (entry.last_visit_us > bucket.latest_visit_us) {
      bucket.latest_visit_us = entry.last_visit_us;
    }
    RepCandidate cand =
        make_rep(url_str, entry.title, typed, visits, entry.last_visit_us);
    if (!bucket.has_rep || is_better_rep(cand, bucket.best)) {
      bucket.best = std::move(cand);
      bucket.has_rep = true;
    }
  }

  std::vector<const HostBucket*> ranked;
  ranked.reserve(buckets.size());
  for (const auto& [host, bucket] : buckets) {
    if (bucket.has_rep) {
      ranked.push_back(&bucket);
    }
  }
  std::sort(ranked.begin(), ranked.end(),
            [](const HostBucket* a, const HostBucket* b) {
              if (a->total_score != b->total_score) {
                return a->total_score > b->total_score;
              }
              if (a->latest_visit_us != b->latest_visit_us) {
                return a->latest_visit_us > b->latest_visit_us;
              }
              return a->best.url < b->best.url;
            });

  for (const HostBucket* bucket : ranked) {
    if (out.size() >= max_items) {
      break;
    }
    std::string subtitle = FormatTopSiteSubtitle(bucket->best.url);
    const std::string_view trimmed_title = TrimAsciiView(bucket->best.title);
    std::string title =
        trimmed_title.empty() ? subtitle : std::string(trimmed_title);
    out.push_back(ZanTopSiteRow{
        .category =
            std::string(ZanOmniMatchCategoryName(ZanOmniMatchKind::kHistory)),
        .title = std::move(title),
        .url = bucket->best.url,
        .subtitle = std::move(subtitle),
    });
  }
  return out;
}

// Shortcuts that open a native browser bar (such as Cmd/Ctrl+F FindBar) must
// synchronously dismiss any visible Command/Omnibox overlay before falling
// through to Chromium so the overlay never lingers over the FindBar.
inline bool ShouldHideOverlayBeforeShortcut(std::string_view action,
                                            bool overlay_showing) {
  return action == "find" && overlay_showing;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OMNIBOX_POLICY_H_
