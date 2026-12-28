// Pure C++20 ASan+UBSan unit test for empty-query Command Bar Top Sites policy
// (`zan_omnibox_policy.h`).

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_omnibox_policy.h"

namespace {

void TestUrlAllowlist() {
  assert(zan::IsAllowedTopSiteUrl("https://x.com/home"));
  assert(zan::IsAllowedTopSiteUrl("http://bilibili.com/"));
  assert(zan::IsAllowedTopSiteUrl("  HTTPS://www.xiaohongshu.com/explore  "));

  // Internal / non-web schemes MUST be filtered out.
  assert(!zan::IsAllowedTopSiteUrl(""));
  assert(!zan::IsAllowedTopSiteUrl("   "));
  assert(!zan::IsAllowedTopSiteUrl("chrome://newtab/"));
  assert(!zan::IsAllowedTopSiteUrl("chrome://settings/"));
  assert(!zan::IsAllowedTopSiteUrl("chrome-extension://abcdef/popup.html"));
  assert(!zan::IsAllowedTopSiteUrl("chrome-search://local-ntp/"));
  assert(!zan::IsAllowedTopSiteUrl("chrome-untrusted://media-app/"));
  assert(!zan::IsAllowedTopSiteUrl("about:blank"));
  assert(!zan::IsAllowedTopSiteUrl("devtools://devtools/bundled/inspector.html"));
  assert(!zan::IsAllowedTopSiteUrl("javascript:alert(1)"));
  assert(!zan::IsAllowedTopSiteUrl("data:text/html,hi"));
  assert(!zan::IsAllowedTopSiteUrl("file:///Users/test/a.html"));
  assert(!zan::IsAllowedTopSiteUrl("https://"));
  assert(!zan::IsAllowedTopSiteUrl("https:///missing-host"));
  assert(!zan::IsAllowedTopSiteUrl("http://."));
}

void TestSubtitleFormatting() {
  assert(zan::FormatTopSiteSubtitle("https://x.com/home") == "x.com/home");
  assert(zan::FormatTopSiteSubtitle("https://www.bilibili.com/") ==
         "bilibili.com");
  assert(zan::FormatTopSiteSubtitle("https://www.xiaohongshu.com/explore") ==
         "xiaohongshu.com/explore");
  assert(zan::FormatTopSiteSubtitle("http://example.org/") == "example.org");
  assert(zan::FormatTopSiteSubtitle("https://github.com/AFK-surf/zan/") ==
         "github.com/AFK-surf/zan/");
  // Preserve query parameters in display subtitle (matching Zen Command Bar
  // reference) while still stripping scheme, leading www., and bare root slash.
  assert(zan::FormatTopSiteSubtitle(
             "https://t.bilibili.com/?spm_id_from=333.1007.0.0") ==
         "t.bilibili.com/?spm_id_from=333.1007.0.0");
  assert(zan::FormatTopSiteSubtitle(
             "https://creator.xiaohongshu.com/publish/publish?source=official") ==
         "creator.xiaohongshu.com/publish/publish?source=official");

  const auto qrows = zan::FilterAndFormatTopSites({
      {"https://t.bilibili.com/?spm_id_from=333.1007.0.0", "动态首页-哔哩哔哩"},
      {"https://creator.xiaohongshu.com/publish/publish?source=official", ""},
  });
  assert(qrows.size() == 2);
  assert(qrows[0].title == "动态首页-哔哩哔哩");
  assert(qrows[0].subtitle == "t.bilibili.com/?spm_id_from=333.1007.0.0");
  assert(qrows[0].url == "https://t.bilibili.com/?spm_id_from=333.1007.0.0");
  assert(qrows[1].title ==
         "creator.xiaohongshu.com/publish/publish?source=official");
  assert(qrows[1].subtitle ==
         "creator.xiaohongshu.com/publish/publish?source=official");
  assert(qrows[1].url ==
         "https://creator.xiaohongshu.com/publish/publish?source=official");
}

void TestPrepopulatedAndDefaultSearchFiltering() {
  // M160 fresh desktop profile prepopulated Chrome Web Store + default search
  // results page (OrganicRepeatableQueries) MUST both be excluded before the
  // top-8 cap so a zero-visit profile stays genuinely empty.
  std::vector<zan::ZanTopSiteEntry> fresh_profile = {
      {.url = "https://chromewebstore.google.com/",
       .title = "Chrome Web Store",
       .is_prepopulated = true,
       .is_default_search_results_page = false},
      {.url = "https://www.google.com/search?q=sample+query",
       .title = "sample query",
       .is_prepopulated = false,
       .is_default_search_results_page = true},
  };
  assert(zan::FilterAndFormatTopSites(fresh_profile).empty());

  // Mixed list: prepopulated & SRP entries dropped, real visited sites kept.
  std::vector<zan::ZanTopSiteEntry> mixed = {
      {.url = "https://www.google.com/search?q=extensions",
       .title = "extensions",
       .is_prepopulated = false,
       .is_default_search_results_page = true},
      {.url = "https://x.com/home",
       .title = "Home / X",
       .is_prepopulated = false,
       .is_default_search_results_page = false},
      {.url = "https://chromewebstore.google.com/",
       .title = "Chrome Web Store",
       .is_prepopulated = true,
       .is_default_search_results_page = false},
      {.url = "https://www.bilibili.com/",
       .title = "哔哩哔哩",
       .is_prepopulated = false,
       .is_default_search_results_page = false},
  };
  const auto rows = zan::FilterAndFormatTopSites(mixed);
  assert(rows.size() == 2);
  assert(rows[0].url == "https://x.com/home");
  assert(rows[1].url == "https://www.bilibili.com/");
}

void TestFaviconCategoryAndPerUrlPrefetchPolicy() {
  assert(zan::ShouldPrefetchFaviconForOmniboxCategory("history"));
  assert(zan::ShouldPrefetchFaviconForOmniboxCategory("bookmark"));
  assert(zan::ShouldPrefetchFaviconForOmniboxCategory("url"));
  assert(!zan::ShouldPrefetchFaviconForOmniboxCategory("search"));
  assert(!zan::ShouldPrefetchFaviconForOmniboxCategory("searchSuggest"));
  assert(!zan::ShouldPrefetchFaviconForOmniboxCategory("calc"));
  assert(!zan::ShouldPrefetchFaviconForOmniboxCategory("action"));

  // Per-URL request dedup separated from cached-host set: page A on example.org
  // returning empty icon MUST NOT block page B on example.org from fetching.
  std::set<std::string> cached_hosts;
  std::set<std::string> requested_urls;
  auto try_prefetch = [&](const std::string& host, const std::string& url,
                          bool has_icon) -> bool {
    if (cached_hosts.contains(host) || requested_urls.contains(url)) {
      return false;
    }
    requested_urls.insert(url);
    if (has_icon) {
      cached_hosts.insert(host);
    }
    return true;
  };
  assert(try_prefetch("example.org", "https://example.org/a", false));
  assert(!try_prefetch("example.org", "https://example.org/a", false));
  assert(try_prefetch("example.org", "https://example.org/b", true));
  assert(cached_hosts.contains("example.org"));
  // Once host is cached, page C on same host skips redundant FaviconService RPC.
  assert(!try_prefetch("example.org", "https://example.org/c", true));
}

void TestFilteringOrderingDedupAndCap() {
  std::vector<zan::ZanTopSiteEntry> raw = {
      {"chrome://newtab/", "New Tab"},
      {"https://x.com/home", "Home / X"},
      {"chrome-extension://aaa/index.html", "Ext"},
      {"https://www.bilibili.com/", "哔哩哔哩"},
      {"https://x.com/home", "Duplicate X"},
      {"about:blank", "Blank"},
      {"https://www.xiaohongshu.com/explore", ""},
      {"https://github.com/AFK-surf/zan", "   "},
      {"https://news.ycombinator.com/", "Hacker News"},
      {"https://docs.rs/", "Docs.rs"},
      {"https://linear.app/", "Linear"},
      {"https://figma.com/", "Figma"},
      {"https://notion.so/", "Notion"},
      {"https://overflow.example.com/", "Should Be Capped"},
  };

  const auto rows = zan::FilterAndFormatTopSites(raw);
  assert(rows.size() == zan::kMaxEmptyQueryTopSites);
  assert(rows.size() == 8);

  // Order preserved, internal URLs & duplicates dropped.
  assert(rows[0].category == "history");
  assert(rows[0].title == "Home / X");
  assert(rows[0].url == "https://x.com/home");
  assert(rows[0].subtitle == "x.com/home");

  assert(rows[1].title == "哔哩哔哩");
  assert(rows[1].url == "https://www.bilibili.com/");
  assert(rows[1].subtitle == "bilibili.com");

  // Empty or whitespace-only title falls back to compact subtitle.
  assert(rows[2].title == "xiaohongshu.com/explore");
  assert(rows[2].subtitle == "xiaohongshu.com/explore");
  assert(rows[3].title == "github.com/AFK-surf/zan");
  assert(rows[3].subtitle == "github.com/AFK-surf/zan");

  assert(rows[7].url == "https://figma.com/");
}

void TestEmptyProfileAndStaleSeqRejection() {
  // Brand-new profile with zero TopSites returns empty cleanly.
  const auto empty = zan::FilterAndFormatTopSites({});
  assert(empty.empty());

  // Concurrent / stale seq & cross-profile rejection.
  assert(zan::ShouldAcceptOmniboxResult("Default", "Default", 5, 5));
  assert(!zan::ShouldAcceptOmniboxResult("Default", "Default", 5, 4));
  assert(!zan::ShouldAcceptOmniboxResult("Default", "Default", 0, 0));
  assert(!zan::ShouldAcceptOmniboxResult("Profile 1", "Default", 5, 5));
}

void TestStopClobberedSuppressionOnWarmEmptyQuery() {
  // Replays clearing the last character when AutocompleteController::Stop
  // synchronously notifies OnResultChanged and TopSites has warm cached URLs:
  // dispatching_query_ MUST cover Stop() so zero intermediate empty snapshots
  // are emitted before the warm TopSites list is returned.
  bool active = true;
  bool dispatching_query = false;
  int async_publications = 0;
  auto on_result_changed = [&]() {
    if (!active || dispatching_query) {
      return;
    }
    ++async_publications;
  };
  std::vector<zan::ZanTopSiteRow> sync_out;
  {
    dispatching_query = true;
    on_result_changed();  // Simulated synchronous Stop(kClobbered) callback.
    sync_out = zan::FilterAndFormatTopSites({{"https://x.com/home", "Home / X"}});
    dispatching_query = false;
  }
  assert(async_publications == 0);
  assert(sync_out.size() == 1 && sync_out[0].url == "https://x.com/home");
}

void TestHostKeyExtractionAndEquivalence() {
  assert(zan::ExtractTopSiteHostKey("https://www.bilibili.com/video/BV123") ==
         "bilibili.com");
  assert(zan::ExtractTopSiteHostKey("HTTPS://WWW.Bilibili.COM:8443/path?a=1") ==
         "bilibili.com");
  assert(zan::ExtractTopSiteHostKey("https://m.bilibili.com/video/BV123") ==
         "bilibili.com");
  assert(zan::ExtractTopSiteHostKey("https://mobile.bilibili.com/") ==
         "bilibili.com");
  assert(zan::ExtractTopSiteHostKey("https://touch.bilibili.com/") ==
         "bilibili.com");
  assert(zan::ExtractTopSiteHostKey("https://t.bilibili.com/") ==
         "t.bilibili.com");
  assert(zan::ExtractTopSiteHostKey("http://localhost:3000/dashboard") ==
         "localhost");
  assert(zan::ExtractTopSiteHostKey("chrome://settings").empty());
  assert(zan::ExtractTopSiteHostKey("about:blank").empty());
  assert(zan::ExtractTopSiteHostKey("https://").empty());

  const std::vector<zan::ZanTopSiteRow> a = {
      {.category = "history",
       .title = "Bilibili",
       .url = "https://www.bilibili.com/",
       .subtitle = "bilibili.com"},
      {.category = "history",
       .title = "GitHub",
       .url = "https://github.com/",
       .subtitle = "github.com"},
  };
  const std::vector<zan::ZanTopSiteRow> same = a;
  const std::vector<zan::ZanTopSiteRow> reordered = {a[1], a[0]};
  std::vector<zan::ZanTopSiteRow> title_changed = a;
  title_changed[0].title = "哔哩哔哩";
  std::vector<zan::ZanTopSiteRow> url_changed = a;
  url_changed[1].url = "https://github.com/AFK-surf/zan";
  const std::vector<zan::ZanTopSiteRow> shorter = {a[0]};

  assert(zan::AreTopSiteRowsEquivalent(a, same));
  assert(!zan::AreTopSiteRowsEquivalent(a, reordered));
  assert(!zan::AreTopSiteRowsEquivalent(a, title_changed));
  assert(!zan::AreTopSiteRowsEquivalent(a, url_changed));
  assert(!zan::AreTopSiteRowsEquivalent(a, shorter));

  // Late async TopSites cache callback is allowed before live history arrives,
  // and suppressed once live history has already published for the empty query.
  assert(zan::ShouldApplyAsyncTopSitesResult(false));
  assert(!zan::ShouldApplyAsyncTopSitesResult(true));

  // Opportunistic SyncWithHistory throttling: requires rows to differ, TopSites
  // to be loaded, and either first sync (elapsed < 0) or >= 60s elapsed.
  assert(!zan::ShouldTriggerTopSitesSync(false, true, -1));
  assert(!zan::ShouldTriggerTopSitesSync(true, false, -1));
  assert(zan::ShouldTriggerTopSitesSync(true, true, -1));
  assert(!zan::ShouldTriggerTopSitesSync(true, true, 0));
  assert(!zan::ShouldTriggerTopSitesSync(true, true, 59));
  assert(zan::ShouldTriggerTopSitesSync(true, true, 60));
  assert(zan::ShouldTriggerTopSitesSync(true, true, 300));
}

void TestHistoryFallbackMergeAndAggregation() {
  constexpr int64_t kDayUs = 86'400'000'000;
  constexpr int64_t kNow = 13'400'000'000'000'000;

  // 1) Primary rows already full (8 items): fallback is never used.
  std::vector<zan::ZanTopSiteRow> full_primary;
  for (int i = 0; i < 8; ++i) {
    full_primary.push_back(zan::ZanTopSiteRow{
        .category = "history",
        .title = "Site " + std::to_string(i),
        .url = "https://site" + std::to_string(i) + ".example.com/",
        .subtitle = "site" + std::to_string(i) + ".example.com",
    });
  }
  const std::vector<zan::ZanHistoryFallbackEntry> extra_history = {
      {.url = "https://should-not-appear.example.com/",
       .title = "Extra",
       .visit_count = 50,
       .typed_count = 10,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
  };
  const auto kept_full =
      zan::MergeTopSitesWithHistoryFallback(full_primary, extra_history, kNow);
  assert(zan::AreTopSiteRowsEquivalent(kept_full, full_primary));

  // 2) Zero primary + only prepopulated/SRP/blocked/non-web entries -> empty.
  const std::vector<zan::ZanHistoryFallbackEntry> noise_only = {
      {.url = "https://chromewebstore.google.com/",
       .title = "Chrome Web Store",
       .visit_count = 10,
       .typed_count = 0,
       .last_visit_us = kNow,
       .is_prepopulated = true,
       .is_default_search_results_page = false,
       .is_blocked = false},
      {.url = "https://www.google.com/search?q=zan",
       .title = "zan - Google Search",
       .visit_count = 20,
       .typed_count = 5,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = true,
       .is_blocked = false},
      {.url = "https://blocked.example.com/",
       .title = "Blocked",
       .visit_count = 99,
       .typed_count = 20,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = true},
      {.url = "chrome://settings/",
       .title = "Settings",
       .visit_count = 30,
       .typed_count = 10,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
  };
  assert(zan::MergeTopSitesWithHistoryFallback({}, noise_only, kNow).empty());

  // 3) 222 Bilibili subpages + other sites: Bilibili aggregates into 1 row
  //    (picking root/typed representative) and ranks #1 without hogging 8 slots.
  std::vector<zan::ZanHistoryFallbackEntry> mixed = noise_only;
  for (int i = 0; i < 221; ++i) {
    mixed.push_back(zan::ZanHistoryFallbackEntry{
        .url = "https://www.bilibili.com/video/BV" + std::to_string(1000 + i),
        .title = "Video " + std::to_string(i),
        .visit_count = 1,
        .typed_count = 0,
        .last_visit_us = kNow - (i % 10) * kDayUs,
        .is_prepopulated = false,
        .is_default_search_results_page = false,
        .is_blocked = false,
    });
  }
  mixed.push_back(zan::ZanHistoryFallbackEntry{
      .url = "https://www.bilibili.com/",
      .title = "哔哩哔哩",
      .visit_count = 5,
      .typed_count = 1,
      .last_visit_us = kNow - kDayUs,
      .is_prepopulated = false,
      .is_default_search_results_page = false,
      .is_blocked = false,
  });
  mixed.push_back(zan::ZanHistoryFallbackEntry{
      .url = "https://github.com/AFK-surf/zan",
      .title = "AFK-surf/zan",
      .visit_count = 12,
      .typed_count = 3,
      .last_visit_us = kNow - kDayUs,
      .is_prepopulated = false,
      .is_default_search_results_page = false,
      .is_blocked = false,
  });
  mixed.push_back(zan::ZanHistoryFallbackEntry{
      .url = "https://x.com/home",
      .title = "Home / X",
      .visit_count = 4,
      .typed_count = 0,
      .last_visit_us = kNow - 2 * kDayUs,
      .is_prepopulated = false,
      .is_default_search_results_page = false,
      .is_blocked = false,
  });
  mixed.push_back(zan::ZanHistoryFallbackEntry{
      .url = "https://rare.example.org/post",
      .title = "",
      .visit_count = 1,
      .typed_count = 0,
      .last_visit_us = kNow - 40 * kDayUs,
      .is_prepopulated = false,
      .is_default_search_results_page = false,
      .is_blocked = false,
  });

  const auto merged = zan::MergeTopSitesWithHistoryFallback({}, mixed, kNow);
  assert(merged.size() == 4);
  assert(merged[0].url == "https://www.bilibili.com/");
  assert(merged[0].title == "哔哩哔哩");
  assert(merged[0].subtitle == "bilibili.com");
  assert(merged[0].category == "history");
  assert(merged[1].url == "https://github.com/AFK-surf/zan");
  assert(merged[2].url == "https://x.com/home");
  assert(merged[3].url == "https://rare.example.org/post");
  assert(merged[3].title == "rare.example.org/post");

  // 4) Primary already contains bilibili.com: fallback must NOT add Bilibili
  //    subpages, but DOES add distinct hosts (including distinct subdomains).
  const std::vector<zan::ZanTopSiteRow> primary_with_bili = {
      {.category = "history",
       .title = "哔哩哔哩",
       .url = "https://www.bilibili.com/",
       .subtitle = "bilibili.com"},
  };
  mixed.push_back(zan::ZanHistoryFallbackEntry{
      .url = "https://t.bilibili.com/",
      .title = "动态首页",
      .visit_count = 6,
      .typed_count = 1,
      .last_visit_us = kNow,
      .is_prepopulated = false,
      .is_default_search_results_page = false,
      .is_blocked = false,
  });
  const auto merged_with_primary =
      zan::MergeTopSitesWithHistoryFallback(primary_with_bili, mixed, kNow);
  assert(merged_with_primary.size() == 5);
  assert(merged_with_primary[0].url == "https://www.bilibili.com/");
  for (size_t i = 1; i < merged_with_primary.size(); ++i) {
    assert(zan::ExtractTopSiteHostKey(merged_with_primary[i].url) !=
           "bilibili.com");
  }
  bool has_t_bili = false;
  for (const auto& r : merged_with_primary) {
    if (r.url == "https://t.bilibili.com/") {
      has_t_bili = true;
    }
  }
  assert(has_t_bili);

  // 5) Representative selection prefers higher typed_count over shorter path
  //    among non-root typed URLs on the same host.
  const std::vector<zan::ZanHistoryFallbackEntry> typed_tie = {
      {.url = "https://github.com/a",
       .title = "Short Once",
       .visit_count = 1,
       .typed_count = 1,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
      {.url = "https://github.com/AFK-surf/zan",
       .title = "Zan Repo",
       .visit_count = 10,
       .typed_count = 8,
       .last_visit_us = kNow - kDayUs,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
  };
  const auto typed_pick =
      zan::MergeTopSitesWithHistoryFallback({}, typed_tie, kNow);
  assert(typed_pick.size() == 1);
  assert(typed_pick[0].url == "https://github.com/AFK-surf/zan");

  // 6) Blocking a site's root URL suppresses all subpages on the same host
  //    (including mobile prefixes like `m.`), while unrelated hosts remain.
  const std::vector<zan::ZanHistoryFallbackEntry> blocked_host_case = {
      {.url = "https://www.bilibili.com/",
       .title = "哔哩哔哩",
       .visit_count = 20,
       .typed_count = 5,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = true},
      {.url = "https://www.bilibili.com/video/BV1",
       .title = "Video 1",
       .visit_count = 15,
       .typed_count = 0,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
      {.url = "https://m.bilibili.com/video/BV2",
       .title = "Mobile Video 2",
       .visit_count = 12,
       .typed_count = 0,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
      {.url = "https://docs.rs/",
       .title = "Docs.rs",
       .visit_count = 3,
       .typed_count = 1,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
  };
  const auto after_block =
      zan::MergeTopSitesWithHistoryFallback({}, blocked_host_case, kNow);
  assert(after_block.size() == 1);
  assert(after_block[0].url == "https://docs.rs/");

  // 7) Mobile prefix (`m.bilibili.com`) aggregates with `www.bilibili.com` into
  //    one site row, while `t.bilibili.com` stays distinct.
  const std::vector<zan::ZanHistoryFallbackEntry> mobile_dedup = {
      {.url = "https://www.bilibili.com/",
       .title = "哔哩哔哩",
       .visit_count = 10,
       .typed_count = 2,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
      {.url = "https://m.bilibili.com/video/BV9",
       .title = "Mobile Video",
       .visit_count = 8,
       .typed_count = 0,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
      {.url = "https://t.bilibili.com/",
       .title = "动态首页",
       .visit_count = 4,
       .typed_count = 1,
       .last_visit_us = kNow,
       .is_prepopulated = false,
       .is_default_search_results_page = false,
       .is_blocked = false},
  };
  const auto mobile_merged =
      zan::MergeTopSitesWithHistoryFallback({}, mobile_dedup, kNow);
  assert(mobile_merged.size() == 2);
  assert(mobile_merged[0].url == "https://www.bilibili.com/");
  assert(mobile_merged[1].url == "https://t.bilibili.com/");
}

}  // namespace

int main() {
  TestUrlAllowlist();
  TestSubtitleFormatting();
  TestPrepopulatedAndDefaultSearchFiltering();
  TestFaviconCategoryAndPerUrlPrefetchPolicy();
  TestStopClobberedSuppressionOnWarmEmptyQuery();
  TestFilteringOrderingDedupAndCap();
  TestEmptyProfileAndStaleSeqRejection();
  TestHostKeyExtractionAndEquivalence();
  TestHistoryFallbackMergeAndAggregation();
  std::puts("OMNIBOX_TOP_SITES_POLICY_PASS");
  return 0;
}
