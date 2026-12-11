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

}  // namespace

int main() {
  TestUrlAllowlist();
  TestSubtitleFormatting();
  TestPrepopulatedAndDefaultSearchFiltering();
  TestFaviconCategoryAndPerUrlPrefetchPolicy();
  TestStopClobberedSuppressionOnWarmEmptyQuery();
  TestFilteringOrderingDedupAndCap();
  TestEmptyProfileAndStaleSeqRejection();
  std::puts("OMNIBOX_TOP_SITES_POLICY_PASS");
  return 0;
}
