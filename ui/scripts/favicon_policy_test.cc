#include "chrome/browser/ui/zan/zan_favicon_policy.h"

#include <array>
#include <cassert>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

void TestNormalizeFaviconHostKeyParity() {
  using zan::NormalizeFaviconHostKey;

  // Web URLs + explicit default ports stripped; bare host:port preserves port for idempotency:
  assert(NormalizeFaviconHostKey("https://www.bilibili.com/video/BV1xx/") ==
         "bilibili.com");
  assert(NormalizeFaviconHostKey("HTTPS://WWW.GitHub.COM:443/AFK-surf/zan?q=1#top") ==
         "github.com");
  assert(NormalizeFaviconHostKey("http://www.example.com:80/path") ==
         "example.com");
  assert(NormalizeFaviconHostKey("  WWW.News.Example.NET:443  ") ==
         "news.example.net:443");
  assert(NormalizeFaviconHostKey("example.com:80") == "example.com:80");
  assert(NormalizeFaviconHostKey("example.com:443") == "example.com:443");
  assert(NormalizeFaviconHostKey("https://[::1]:443/local") == "[::1]");
  assert(NormalizeFaviconHostKey("http://[::1]:80/local") == "[::1]");
  assert(NormalizeFaviconHostKey("\fWWW.A.COM\f") == "a.com");
  assert(NormalizeFaviconHostKey("\t\vExample.ORG\r\n") == "example.org");

  // Non-default ports preserved & strictly idempotent (host:port isolation):
  assert(NormalizeFaviconHostKey("http://localhost:3000/app") ==
         "localhost:3000");
  assert(NormalizeFaviconHostKey("http://localhost:8080/api") ==
         "localhost:8080");
  assert(NormalizeFaviconHostKey("http://127.0.0.1:8080/admin") ==
         "127.0.0.1:8080");
  assert(NormalizeFaviconHostKey("https://www.example.com:8443/spec") ==
         "example.com:8443");
  assert(NormalizeFaviconHostKey("http://[::1]:8080/test") == "[::1]:8080");
  const std::string https80 = NormalizeFaviconHostKey("https://example.com:80/nondefault");
  assert(https80 == "example.com:80");
  assert(NormalizeFaviconHostKey(https80) == "example.com:80");
  const std::string http443 = NormalizeFaviconHostKey("http://example.com:443/nondefault");
  assert(http443 == "example.com:443");
  assert(NormalizeFaviconHostKey(http443) == "example.com:443");
  assert(NormalizeFaviconHostKey("Example.COM:8080") == "example.com:8080");
  assert(NormalizeFaviconHostKey("https://accounts.google.com.:8443/signin") ==
         "accounts.google.com:8443");
  assert(NormalizeFaviconHostKey("http://localhost:3000/") !=
         NormalizeFaviconHostKey("http://localhost:8080/"));

  // chrome-extension:// and chrome:// support + idempotency:
  assert(NormalizeFaviconHostKey(
             "chrome-extension://AEBLFDKHHHDC/app/app.html?v=1") ==
         "chrome-extension:aeblfdkhhhdc");
  assert(NormalizeFaviconHostKey("chrome-extension:aeblfdkhhhdc") ==
         "chrome-extension:aeblfdkhhhdc");
  assert(NormalizeFaviconHostKey("chrome-extension://") == "");
  assert(NormalizeFaviconHostKey("chrome-extension://bad:id/x") == "");

  assert(NormalizeFaviconHostKey("chrome://settings/passwords") ==
         "chrome:settings");
  assert(NormalizeFaviconHostKey("CHROME://Extensions/") ==
         "chrome:extensions");
  assert(NormalizeFaviconHostKey("chrome:settings") == "chrome:settings");
  assert(NormalizeFaviconHostKey("chrome://newtab") == "");
  assert(NormalizeFaviconHostKey("chrome://newtab/") == "");
  assert(NormalizeFaviconHostKey("chrome://new-tab-page") == "");
  assert(NormalizeFaviconHostKey("chrome://new-tab-page/?q=1") == "");
  assert(NormalizeFaviconHostKey("chrome:newtab") == "");
  assert(NormalizeFaviconHostKey("chrome:new-tab-page") == "");
  assert(NormalizeFaviconHostKey("chrome://") == "");

  // Rejected schemes and malformed ports:
  assert(NormalizeFaviconHostKey("about:blank") == "");
  assert(NormalizeFaviconHostKey("file:///tmp/index.html") == "");
  assert(NormalizeFaviconHostKey("data:image/png;base64,AAAA") == "");
  assert(NormalizeFaviconHostKey("javascript:alert(1)") == "");
  assert(NormalizeFaviconHostKey("ftp://files.example.com/a") == "");
  assert(NormalizeFaviconHostKey("example.com:abc") == "");
  assert(NormalizeFaviconHostKey("example.com:") == "");
  assert(NormalizeFaviconHostKey("example.com:0") == "");
  assert(NormalizeFaviconHostKey("example.com:99999") == "");
  assert(NormalizeFaviconHostKey("http://[::1") == "");
  assert(NormalizeFaviconHostKey("https://bad host/") == "");
  assert(NormalizeFaviconHostKey("bad\thost") == "");
  assert(NormalizeFaviconHostKey("bad\x7fhost") == "");
  assert(NormalizeFaviconHostKey("   ") == "");
}

void TestComputeFaviconTargetSize() {
  using zan::ComputeFaviconTargetSize;

  assert(!ComputeFaviconTargetSize(0, 0).valid);
  assert(!ComputeFaviconTargetSize(0, 64).valid);
  assert(!ComputeFaviconTargetSize(64, 0).valid);
  assert(!ComputeFaviconTargetSize(-10, 64).valid);

  auto d16 = ComputeFaviconTargetSize(16, 16);
  assert(d16.valid && !d16.needs_resize && d16.width == 16 && d16.height == 16);

  auto d64 = ComputeFaviconTargetSize(64, 64);
  assert(d64.valid && !d64.needs_resize && d64.width == 64 && d64.height == 64);

  auto d512 = ComputeFaviconTargetSize(512, 512);
  assert(d512.valid && d512.needs_resize && d512.width == 64 &&
         d512.height == 64);

  auto d1024 = ComputeFaviconTargetSize(1024, 1024);
  assert(d1024.valid && d1024.needs_resize && d1024.width == 64 &&
         d1024.height == 64);

  auto wide = ComputeFaviconTargetSize(1024, 512);
  assert(wide.valid && wide.needs_resize && wide.width == 64 &&
         wide.height == 32);

  auto tall = ComputeFaviconTargetSize(512, 1024);
  assert(tall.valid && tall.needs_resize && tall.width == 32 &&
         tall.height == 64);

  auto thin = ComputeFaviconTargetSize(1024, 1);
  assert(thin.valid && thin.needs_resize && thin.width == 64 &&
         thin.height == 1);

  // Decompression-bomb hard cap (> 1024x1024) must be rejected:
  assert(!ComputeFaviconTargetSize(1025, 1025).valid);
  assert(!ComputeFaviconTargetSize(1025, 64).valid);
  assert(!ComputeFaviconTargetSize(64, 1025).valid);
  assert(!ComputeFaviconTargetSize(4096, 4096).valid);
  assert(zan::kMaxFaviconPushPngBytes == 256u * 1024u);
}

void TestExtractHtmlFaviconCandidates() {
  using zan::ExtractHtmlFaviconCandidates;

  // Priority, attribute order, quoting, entities, SVG skip, comments, script, body stop:
  const std::string html = R"HTML(
    <!doctype html>
    <html>
    <head>
      <!-- <link rel="icon" href="/commented.png"> -->
      <script>const x = '<link rel="icon" href="/from-script.png">';</script>
      <style>/* <link rel="icon" href="/from-style.png"> */</style>
      <link rel="stylesheet" href="/app.css">
      <link rel="mask-icon" href="/mask.svg" color="#000">
      <link rel="icon" type="image/svg+xml" href="/vector.svg">
      <link rel="icon" href="/icon-16.png" sizes="16x16">
      <link href='/icons/touch.png?v=2&amp;fmt=png' rel='apple-touch-icon' sizes='180x180'>
      <link sizes="64x64" href="/icons/crisp-64.png" rel="shortcut icon">
      <link rel=icon href=/unquoted.ico>
      <link rel="icon" href="javascript:alert(1)">
      <link rel="icon" href="file:///etc/passwd">
      <link rel="icon" href="chrome://settings/">
      <link rel="icon" href="data:image/svg+xml;base64,PHN2Zz4=">
      <link rel="icon" href="data:text/html;base64,PGgxPg==">
    </head>
    <body>
      <link rel="icon" href="/inside-body.png">
    </body>
    </html>
  )HTML";

  const std::vector<std::string> cands = ExtractHtmlFaviconCandidates(html);
  assert(cands.size() == 4);
  assert(cands[0] == "/icons/crisp-64.png");
  assert(cands[1] == "/icons/touch.png?v=2&fmt=png");
  assert(cands[2] == "/unquoted.ico");
  assert(cands[3] == "/icon-16.png");

  // Bounded raster data URL accepted:
  const std::string data_html =
      "<head><link rel=\"icon\" href=\"data:image/png;base64,iVBORw0KGgo=\"></head>";
  const auto data_cands = ExtractHtmlFaviconCandidates(data_html);
  assert(data_cands.size() == 1);
  assert(data_cands[0] == "data:image/png;base64,iVBORw0KGgo=");

  // Oversized data URL (> 64 KB) rejected:
  const std::string huge_data =
      "<head><link rel=\"icon\" href=\"data:image/png;base64," +
      std::string(zan::kMaxFaviconDataUrlBytes + 16, 'A') + "\"></head>";
  assert(ExtractHtmlFaviconCandidates(huge_data).empty());

  // Truncated tag at end of buffer must not crash or emit partial href:
  const std::string trunc =
      "<head><link rel=\"icon\" href=\"/ok.png\"><link rel=\"icon\" href=\"/cut";
  const auto trunc_cands = ExtractHtmlFaviconCandidates(trunc);
  assert(trunc_cands.size() == 1 && trunc_cands[0] == "/ok.png");

  // Deduplication:
  const std::string dup =
      "<head><link rel=\"icon\" href=\"/same.png\"><link rel=\"shortcut icon\" href=\"/same.png\"></head>";
  assert(ExtractHtmlFaviconCandidates(dup).size() == 1);
}

void TestRestrictedHostGuard() {
  using zan::IsRestrictedFaviconHost;

  assert(IsRestrictedFaviconHost("localhost"));
  assert(IsRestrictedFaviconHost("app.localhost"));
  assert(IsRestrictedFaviconHost("printer.local"));
  assert(IsRestrictedFaviconHost("api.internal"));
  assert(IsRestrictedFaviconHost("intranet"));
  assert(IsRestrictedFaviconHost("127.0.0.1"));
  assert(IsRestrictedFaviconHost("10.0.0.5"));
  assert(IsRestrictedFaviconHost("172.16.0.1"));
  assert(IsRestrictedFaviconHost("192.168.1.1"));
  assert(IsRestrictedFaviconHost("169.254.169.254"));
  assert(IsRestrictedFaviconHost("100.64.0.1"));
  assert(IsRestrictedFaviconHost("0.0.0.0"));
  assert(IsRestrictedFaviconHost("[::1]"));
  assert(IsRestrictedFaviconHost("[fe80::1]"));
  assert(IsRestrictedFaviconHost("[fc00::1]"));
  assert(IsRestrictedFaviconHost("[fd12:3456::1]"));
  assert(IsRestrictedFaviconHost("[::ffff:127.0.0.1]"));
  assert(IsRestrictedFaviconHost("[0:0:0:0:0:ffff:127.0.0.1]"));
  assert(IsRestrictedFaviconHost("[ff02::1]"));
  assert(IsRestrictedFaviconHost("[]"));

  assert(!IsRestrictedFaviconHost("github.com"));
  assert(!IsRestrictedFaviconHost("cdn.feishu.cn"));
  assert(!IsRestrictedFaviconHost("1.1.1.1"));
  assert(!IsRestrictedFaviconHost("8.8.8.8"));
  assert(!IsRestrictedFaviconHost("172.32.0.1"));
  assert(!IsRestrictedFaviconHost("[2606:4700:4700::1111]"));

  // Intranet HTTP->HTTPS default-port upgrade allowed; HTTPS->HTTP downgrade
  // and cross-port/cross-host targets rejected.
  assert(zan::IsAllowedRemoteTarget("https", "nas.local", 443,
                                    "http", "nas.local", 80));
  assert(zan::IsAllowedRemoteTarget("https", "nas.local", -1,
                                    "http", "nas.local", -1));
  assert(!zan::IsAllowedRemoteTarget("http", "nas.local", 80,
                                     "https", "nas.local", 443));
  assert(!zan::IsAllowedRemoteTarget("https", "nas.local", 8443,
                                     "http", "nas.local", 80));
  assert(!zan::IsAllowedRemoteTarget("https", "nas.local", 443,
                                     "http", "nas.local", 8080));
  assert(!zan::IsAllowedRemoteTarget("https", "other.local", 443,
                                     "http", "nas.local", 80));
}

void TestExtensionIconFlightTracker() {
  zan::ExtensionIconFlightTracker flights;

  // 1. Clear scope before async callback arrives -> stale callback rejected:
  const uint64_t g1 = flights.TryBegin("p:A", "chrome-extension:onepass");
  assert(g1 > 0);
  assert(flights.TryBegin("p:A", "chrome-extension:onepass") == 0);  // dedup in-flight
  const uint64_t g_other = flights.TryBegin("p:B", "chrome-extension:onepass");
  assert(g_other > 0);
  flights.InvalidateScope("p:A");
  assert(!flights.IsInFlight("p:A", "chrome-extension:onepass"));
  assert(flights.IsInFlight("p:B", "chrome-extension:onepass"));  // scope isolated
  assert(!flights.Complete("p:A", "chrome-extension:onepass", g1));

  // 2. Re-issue same key after clear; stale g1 must NOT overwrite or clear g2:
  const uint64_t g2 = flights.TryBegin("p:A", "chrome-extension:onepass");
  assert(g2 > g1);
  assert(!flights.Complete("p:A", "chrome-extension:onepass", g1));
  assert(flights.IsInFlight("p:A", "chrome-extension:onepass"));
  assert(flights.Complete("p:A", "chrome-extension:onepass", g2));
  assert(!flights.IsInFlight("p:A", "chrome-extension:onepass"));

  // 3. Undelivered callback cleared on InvalidateScope or InvalidateAll -> re-issuable:
  const uint64_t g3 = flights.TryBegin("p:A", "chrome-extension:metamask");
  assert(g3 > g2);
  flights.InvalidateAll();
  assert(!flights.Complete("p:A", "chrome-extension:metamask", g3));
  assert(!flights.Complete("p:B", "chrome-extension:onepass", g_other));
  const uint64_t g4 = flights.TryBegin("p:A", "chrome-extension:metamask");
  assert(g4 > g3 && flights.Complete("p:A", "chrome-extension:metamask", g4));
}

void TestStoredFaviconPrefetchImport() {
  constexpr size_t kFolderCount = 200;
  constexpr size_t kItemsPerFolder = 15;
  std::vector<std::string> urls(kFolderCount * kItemsPerFolder);
  std::vector<zan::FaviconPrefetchFolder> folders;
  for (size_t i = 0; i < kFolderCount; ++i) {
    auto& folder = folders.emplace_back(zan::FaviconPrefetchFolder{
        .in_active_space = true,
        .collapsed = i != 0,
        .newly_expanded = false,
        .urls = {},
        .is_live = false});
    for (size_t j = 0; j < kItemsPerFolder; ++j) {
      const size_t index = i * kItemsPerFolder + j;
      urls[index] = "https://import-" + std::to_string(index) + ".example/";
      folder.urls.push_back(urls[index]);
    }
  }

  const auto startup = zan::PlanStoredFaviconPrefetch({}, folders, {});
  assert(startup.requests.size() == kItemsPerFolder);
  assert(startup.stored_hosts.size() == 3000);
  for (size_t i = 0; i < urls.size(); ++i) {
    const auto& saved =
        startup.stored_hosts.at(zan::NormalizeFaviconHostKey(urls[i]));
    assert(saved.urls.size() == 1 && saved.urls.front() == urls[i]);
    if (i < kItemsPerFolder) {
      assert(startup.requests[i].url == urls[i]);
      assert(startup.requests[i].allow_remote);
    } else {
      assert(saved.remote_urls.empty());
    }
  }

  folders.back().collapsed = false;
  folders.back().newly_expanded = true;
  const auto opened = zan::PlanStoredFaviconPrefetch({}, folders, {});
  assert(opened.requests.size() == 2 * kItemsPerFolder);
  assert(opened.stored_hosts.size() == startup.stored_hosts.size());
  for (size_t i = 0; i < kItemsPerFolder; ++i) {
    assert(opened.requests[i].allow_remote);
    assert(opened.requests[i].url == folders.back().urls[i]);
  }
}

void TestStoredFaviconPrefetchPriority() {
  const std::array<std::string_view, 5> favorites{
      "https://fav.example/a", "https://www.fav.example/b",
      "", "https://", "https://bad host.example/"};
  const std::array<zan::FaviconPrefetchFolder, 4> folders{{
      {.in_active_space = false, .collapsed = false, .newly_expanded = true,
       .urls = {"https://other.example/"}, .is_live = false},
      {.in_active_space = true, .collapsed = true, .newly_expanded = false,
       .urls = {"https://folded.example/"}, .is_live = false},
      {.in_active_space = true, .collapsed = false, .newly_expanded = false,
       .urls = {"https://fav.example/folder", "https://active.example/"},
       .is_live = false},
      {.in_active_space = true, .collapsed = false, .newly_expanded = true,
       .urls = {"https://opened.example/"}, .is_live = false},
  }};
  const std::array<std::string_view, 18> archived{
      "https://oldest.example/", "https://still-old.example/", "", "", "",
      "", "", "", "", "", "", "", "", "https://older.example/",
      "https://fav.example/archived", "https://newest.example/one",
      "https://newest.example/two", ""};
  const auto plan = zan::PlanStoredFaviconPrefetch(favorites, folders, archived);
  const std::array<std::string_view, 6> expected{
      "https://fav.example/a", "https://opened.example/",
      "https://active.example/", "https://other.example/",
      "https://newest.example/two", "https://older.example/"};
  assert(plan.requests.size() == expected.size());
  assert(plan.stored_hosts.size() == 5);
  assert(plan.stored_hosts.at("fav.example").urls.size() == 3);
  for (size_t i = 0; i < expected.size(); ++i) {
    assert(plan.requests[i].url == expected[i]);
    assert(plan.requests[i].allow_remote == (i < 4));
  }
}

void TestStoredFaviconPrefetchBudget() {
  constexpr size_t kLargeFolderSize = 5000;
  std::vector<std::string> urls(kLargeFolderSize);
  std::array<zan::FaviconPrefetchFolder, 2> folders{{
      {.in_active_space = true, .collapsed = false, .newly_expanded = false,
       .urls = {}, .is_live = false},
      {.in_active_space = true, .collapsed = false, .newly_expanded = true,
       .urls = {"https://clicked.example/"}, .is_live = false},
  }};
  for (size_t i = 0; i < urls.size(); ++i) {
    urls[i] = "https://large-" + std::to_string(i) + ".example/";
    folders.front().urls.push_back(urls[i]);
  }
  const std::array<std::string_view, 1> favorites{"https://fav.example/"};
  const auto plan = zan::PlanStoredFaviconPrefetch(favorites, folders, {});
  assert(plan.stored_hosts.size() == kLargeFolderSize + 2);
  assert(plan.requests.size() == zan::kMaxFolderFaviconPrefetches + 1);
  assert(plan.requests[0].url == favorites.front());
  assert(plan.requests[1].url == folders.back().urls.front());
  assert(plan.requests.back().url == urls[zan::kMaxFolderFaviconPrefetches - 2]);
}

void TestCollapsedFaviconReconciliation() {
  zan::FaviconPrefetchTracker tracker;
  constexpr std::string_view kFavorite = "https://same.example/favorite";
  constexpr std::string_view kFolded = "https://same.example/folded";
  constexpr std::string_view kArchived = "https://archived.example/older";
  const std::array favorites{kFavorite};
  std::array<zan::FaviconPrefetchFolder, 2> folders{{
      {.in_active_space = true, .collapsed = true, .newly_expanded = false,
       .urls = {kFolded}, .is_live = false},
      {.in_active_space = true, .collapsed = true, .newly_expanded = false,
       .urls = {"https://archived.example/folded"}, .is_live = false},
  }};
  const std::array archived{kArchived};
  auto reconcile = [&] {
    auto plan = zan::PlanStoredFaviconPrefetch(favorites, folders, archived);
    tracker.ReconcileStoredUrls(std::move(plan.stored_hosts));
  };

  assert(tracker.TryStart("archived.example", false, "", 1000));
  reconcile();
  assert(tracker.TakePendingRemoteUrl("archived.example").empty());
  assert(tracker.TryStart("same.example", true, std::string(kFavorite), 1000));
  assert(tracker.TakePendingRemoteUrl("same.example") == kFavorite);
  folders[0].urls.push_back("https://same.example/another-folded-item");
  reconcile();
  assert(tracker.TakePendingRemoteUrl("same.example").empty());

  // A remote retry that became eligible on expand is withdrawn if the folder
  // closes before the current request fails.
  folders[0].collapsed = false;
  reconcile();
  folders[0].collapsed = true;
  reconcile();
  assert(tracker.MarkFailed("same.example", true, 1001, 300000).empty());
}

void TestFaviconPrefetchTracker() {
  zan::FaviconPrefetchTracker tracker;
  auto reconcile_remote = [&](
      const std::unordered_map<std::string, std::vector<std::string>>& hosts) {
    zan::StoredFaviconHosts stored;
    for (const auto& [host, urls] : hosts) {
      stored.emplace(host, zan::StoredFaviconHost{urls, urls});
    }
    tracker.ReconcileStoredUrls(std::move(stored));
  };

  // In-flight deduplication & local->remote upgrade (never overwritten by omnibox):
  assert(tracker.TryStart("feishu.cn", false, "", 1000));
  assert(!tracker.TryStart("feishu.cn", false, "https://feishu.cn/omnibox", 1001));
  assert(tracker.TakePendingRemoteUrl("feishu.cn").empty());
  assert(!tracker.TryStart("feishu.cn", true, "https://feishu.cn/fav", 1002));
  assert(tracker.TakePendingRemoteUrl("feishu.cn") == "https://feishu.cn/fav");
  assert(tracker.IsInFlight("feishu.cn"));

  // Deferred (e.g. remote queue full) releases in-flight without blacklisting:
  tracker.MarkDeferred("feishu.cn");
  assert(!tracker.IsInFlight("feishu.cn"));
  assert(tracker.TryStart("feishu.cn", true, "https://feishu.cn/fav", 1003));

  // Local miss enters cooldown for local-only, immediately upgrades for remote:
  tracker.MarkFailed("feishu.cn", /*tried_remote=*/false, 1003, 60000);
  assert(!tracker.IsInFlight("feishu.cn"));
  assert(!tracker.TryStart("feishu.cn", false, "", 2000));
  assert(tracker.TryStart("feishu.cn", true, "https://feishu.cn/fav", 2000));

  // Remote failure enters 5-min cooldown, expires cleanly:
  tracker.MarkFailed("feishu.cn", /*tried_remote=*/true, 2000, 300000);
  assert(!tracker.TryStart("feishu.cn", true, "https://feishu.cn/fav", 100000));
  assert(tracker.TryStart("feishu.cn", true, "https://feishu.cn/fav", 302000));
  tracker.MarkSucceeded("feishu.cn");

  // ReconcileStoredUrls: unrelated store re-read keeps 5-min cooldown intact;
  // only newly added or URL-changed hosts clear cooldown:
  reconcile_remote({
      {"a.example", {"https://a.example/1"}},
      {"b.example", {"https://b.example/1", "https://b.example/2"}},
  });
  assert(tracker.TryStart("a.example", true, "https://a.example/1", 400000));
  tracker.MarkFailed("a.example", true, 400000, 300000);
  assert(tracker.TryStart("b.example", true, "https://b.example/1", 400000));
  tracker.MarkFailed("b.example", true, 400000, 300000);
  // Unrelated store re-read (same URLs, reordered): both stay in 5-min cooldown:
  reconcile_remote({
      {"a.example", {"https://a.example/1"}},
      {"b.example", {"https://b.example/2", "https://b.example/1"}},
  });
  assert(!tracker.TryStart("a.example", true, "https://a.example/1", 400001));
  assert(!tracker.TryStart("b.example", true, "https://b.example/1", 400001));
  // Changing a.example's URL + adding c.example clears ONLY a.example, NOT b.example:
  reconcile_remote({
      {"a.example", {"https://a.example/new"}},
      {"b.example", {"https://b.example/1", "https://b.example/2"}},
      {"c.example", {"https://c.example/"}},
  });
  assert(tracker.TryStart("a.example", true, "https://a.example/new", 400002));
  assert(!tracker.TryStart("b.example", true, "https://b.example/1", 400002));
  assert(tracker.TryStart("c.example", true, "https://c.example/", 400002));
  tracker.MarkSucceeded("a.example");
  tracker.MarkSucceeded("c.example");

  // In-flight URL change race: host K starts remote fetch with URL A,
  // ReconcileStoredUrls updates K to URL B while A is in flight, TryStart(B)
  // sees K still in flight, then A fails -> must NOT enter 5-min cooldown and
  // must return B for immediate retry (allowing immediate TryStart(B)):
  reconcile_remote({{"race.example", {"https://race.example/a"}}});
  assert(tracker.TryStart("race.example", true, "https://race.example/a", 450000));
  assert(tracker.TakePendingRemoteUrl("race.example") == "https://race.example/a");
  reconcile_remote({{"race.example", {"https://race.example/b"}}});
  assert(!tracker.TryStart("race.example", true, "https://race.example/b", 450001));
  const std::string retry_b = tracker.MarkFailed("race.example", true, 450002, 300000);
  assert(retry_b == "https://race.example/b");
  assert(!tracker.IsInFlight("race.example"));
  assert(tracker.TryStart("race.example", true, "https://race.example/b", 450003));
  // If B now fails with no further store change, it enters 5-min cooldown:
  assert(tracker.MarkFailed("race.example", true, 450004, 300000).empty());
  assert(!tracker.TryStart("race.example", true, "https://race.example/b", 450005));

  // Deleting a favorite while in flight clears any pending retry:
  reconcile_remote({{"del.example", {"https://del.example/a"}}});
  assert(tracker.TryStart("del.example", true, "https://del.example/a", 460000));
  assert(tracker.TakePendingRemoteUrl("del.example") == "https://del.example/a");
  reconcile_remote({{"del.example", {"https://del.example/b"}}});
  assert(!tracker.TryStart("del.example", true, "https://del.example/b", 460001));
  reconcile_remote({});
  assert(tracker.MarkFailed("del.example", true, 460002, 300000).empty());
  assert(!tracker.IsInFlight("del.example"));

  // Multi-URL change {A, C} -> {B, C}: newly added B is chosen deterministically
  // regardless of whether TryStart(B),TryStart(C) or TryStart(C),TryStart(B) runs
  // (using C=".../a0" sorting before B=".../z9" to prove new-URL priority):
  for (int order = 0; order < 2; ++order) {
    const std::string hk = order == 0 ? "multi0.example" : "multi1.example";
    const std::string uA = "https://" + hk + "/a";
    const std::string uC = "https://" + hk + "/a0";
    const std::string uB = "https://" + hk + "/z9";
    reconcile_remote({{hk, {uA, uC}}});
    assert(tracker.TryStart(hk, true, uA, 470000));
    assert(tracker.TakePendingRemoteUrl(hk) == uA);
    reconcile_remote({{hk, {uB, uC}}});
    if (order == 0) {
      assert(!tracker.TryStart(hk, true, uB, 470001));
      assert(!tracker.TryStart(hk, true, uC, 470002));
    } else {
      assert(!tracker.TryStart(hk, true, uC, 470001));
      assert(!tracker.TryStart(hk, true, uB, 470002));
    }
    assert(tracker.MarkFailed(hk, true, 470003, 300000) == uB);
    assert(tracker.TryStart(hk, true, uB, 470004));
    tracker.MarkSucceeded(hk);
  }

  // Negative cache stays bounded at <= kMaxFaviconCacheEntries:
  for (size_t i = 0; i < zan::kMaxFaviconCacheEntries + 32; ++i) {
    const std::string h = "miss-" + std::to_string(i) + ".example";
    assert(tracker.TryStart(h, true, "https://" + h, 500000));
    tracker.MarkFailed(h, true, 500000, 300000);
  }
  assert(tracker.failed_size() <= zan::kMaxFaviconCacheEntries);
}

void TestLiveFolderFaviconPrefetchLocalOnly() {
  const std::array<std::string_view, 1> favorites{"https://fav.example/home"};
  const std::array<zan::FaviconPrefetchFolder, 3> folders{{
      {.in_active_space = true, .collapsed = false, .newly_expanded = true,
       .urls = {"https://feed-item.example/post",
                "https://shared.example/from-live",
                "https://fav.example/from-live"},
       .is_live = true},
      {.in_active_space = true, .collapsed = true, .newly_expanded = false,
       .urls = {"https://collapsed-live.example/post"},
       .is_live = true},
      {.in_active_space = true, .collapsed = false, .newly_expanded = false,
       .urls = {"https://shared.example/from-bookmark"},
       .is_live = false},
  }};

  const auto plan = zan::PlanStoredFaviconPrefetch(favorites, folders, {});
  // Favorites and regular expanded folders keep allow_remote=true.
  // Expanded live folder entries produce allow_remote=false (local cache only)
  // and never populate stored_hosts.remote_urls.
  assert(plan.requests.size() == 3);
  assert(plan.requests[0].url == "https://fav.example/home" &&
         plan.requests[0].allow_remote);
  assert(plan.requests[1].url == "https://shared.example/from-bookmark" &&
         plan.requests[1].allow_remote);
  assert(plan.requests[2].url == "https://feed-item.example/post" &&
         !plan.requests[2].allow_remote);

  assert(plan.stored_hosts.at("feed-item.example").remote_urls.empty());
  assert(plan.stored_hosts.at("collapsed-live.example").remote_urls.empty());
  assert(plan.stored_hosts.at("shared.example").remote_urls.size() == 1);
  assert(plan.stored_hosts.at("shared.example").remote_urls[0] ==
         "https://shared.example/from-bookmark");
  assert(plan.stored_hosts.at("fav.example").remote_urls.size() == 1);
  assert(plan.stored_hosts.at("fav.example").remote_urls[0] ==
         "https://fav.example/home");
}

void TestIsBetterFaviconRep() {
  using zan::FaviconRepCandidate;
  using zan::IsBetterFaviconRep;

  const FaviconRepCandidate empty{};
  const FaviconRepCandidate rep1x{1.0f, 16, 16};
  const FaviconRepCandidate rep1x_big{1.0f, 32, 32};
  const FaviconRepCandidate rep2x{2.0f, 32, 32};
  const FaviconRepCandidate rep3x{3.0f, 48, 48};

  // Invalid candidates never beat anything.
  assert(!IsBetterFaviconRep({2.0f, 0, 32}, empty));
  assert(!IsBetterFaviconRep({2.0f, 32, -1}, rep1x));

  // Any valid candidate beats empty.
  assert(IsBetterFaviconRep(rep1x, empty));

  // Higher scale always wins over lower scale (even if 1x had same pixel area).
  assert(IsBetterFaviconRep(rep2x, rep1x));
  assert(IsBetterFaviconRep(rep2x, rep1x_big));
  assert(IsBetterFaviconRep(rep3x, rep2x));
  assert(!IsBetterFaviconRep(rep1x, rep2x));
  assert(!IsBetterFaviconRep(rep2x, rep3x));

  // Same scale breaks ties by strictly larger pixel area.
  assert(IsBetterFaviconRep(rep1x_big, rep1x));
  assert(!IsBetterFaviconRep(rep1x, rep1x_big));
  assert(!IsBetterFaviconRep(rep2x, rep2x));
}

void TestFaviconFifoMapResolutionPolicy() {
  zan::FaviconFifoMapT<4> map;
  const std::string web_key = zan::MakeScopedFaviconKey("p:def", "example.com");

  // Web favicon (default allow_resolution_downgrade = false):
  // 1x -> 2x upgrades; 2x -> 1x is rejected even with overwrite_existing=true.
  assert(map.RecordAndShouldPush(web_key, "hash16", true, 16 * 16));
  assert(map.PixelArea(web_key) == 256u);
  assert(map.RecordAndShouldPush(web_key, "hash32", false, 32 * 32));
  assert(map.PixelArea(web_key) == 1024u);
  assert(!map.RecordAndShouldPush(web_key, "hash16_b", true, 16 * 16));
  assert(map.HashFor(web_key) == "hash32");
  assert(map.PixelArea(web_key) == 1024u);

  // Dynamic extension action icon (allow_resolution_downgrade = true):
  // 2x default -> 1x dynamic tab icon is allowed, deduplicates same hash,
  // and switching back to 2x default icon pushes again.
  const std::string ext_key =
      zan::MakeScopedFaviconKey("p:def", "ext:w1:onepass");
  assert(map.RecordAndShouldPush(ext_key, "default32", true, 32 * 32, true));
  assert(map.PixelArea(ext_key) == 1024u);
  assert(map.RecordAndShouldPush(ext_key, "locked19", true, 19 * 19, true));
  assert(map.HashFor(ext_key) == "locked19");
  assert(map.PixelArea(ext_key) == 361u);
  assert(!map.RecordAndShouldPush(ext_key, "locked19", true, 19 * 19, true));
  assert(map.RecordAndShouldPush(ext_key, "default32", true, 32 * 32, true));
  assert(map.HashFor(ext_key) == "default32");
  assert(map.PixelArea(ext_key) == 1024u);
}

void TestSelectDeferredFaviconSyncIndices() {
  using zan::DeferredFaviconSyncCandidate;
  using zan::SelectDeferredFaviconSyncIndices;

  // Empty input -> empty output.
  assert(SelectDeferredFaviconSyncIndices({}).empty());

  // 1. Distinct ready background hosts -> both selected in order.
  {
    const std::array<DeferredFaviconSyncCandidate, 2> cands{{
        {.host_key = "a.com", .ready = true, .is_active_host_cached = false},
        {.host_key = "b.com", .ready = true, .is_active_host_cached = false},
    }};
    const std::vector<size_t> got = SelectDeferredFaviconSyncIndices(cands);
    assert((got == std::vector<size_t>{0, 1}));
  }

  // 2. Same-host burst (20 ready background tabs on 127.0.0.1:8080) -> only 1 selected.
  {
    std::vector<DeferredFaviconSyncCandidate> burst(
        20, DeferredFaviconSyncCandidate{
                .host_key = "127.0.0.1:8080",
                .ready = true,
                .is_active_host_cached = false,
            });
    const std::vector<size_t> got = SelectDeferredFaviconSyncIndices(burst);
    assert((got == std::vector<size_t>{0}));
  }

  // 3. Unready tab does not consume the per-host slot; next ready same-host tab is selected.
  {
    const std::array<DeferredFaviconSyncCandidate, 3> cands{{
        {.host_key = "same.example", .ready = false, .is_active_host_cached = false},
        {.host_key = "same.example", .ready = true, .is_active_host_cached = false},
        {.host_key = "same.example", .ready = true, .is_active_host_cached = false},
    }};
    const std::vector<size_t> got = SelectDeferredFaviconSyncIndices(cands);
    assert((got == std::vector<size_t>{1}));
  }

  // 4. Cached active host protection: background tabs on the cached active host are skipped.
  {
    const std::array<DeferredFaviconSyncCandidate, 2> cands{{
        {.host_key = "active.example", .ready = true, .is_active_host_cached = true},
        {.host_key = "active.example", .ready = true, .is_active_host_cached = true},
    }};
    assert(SelectDeferredFaviconSyncIndices(cands).empty());
  }

  // 5. Non-active host unaffected by active host cache; empty host keys skipped.
  {
    const std::array<DeferredFaviconSyncCandidate, 5> cands{{
        {.host_key = "", .ready = true, .is_active_host_cached = false},
        {.host_key = "a.com", .ready = true, .is_active_host_cached = true},
        {.host_key = "b.com", .ready = false, .is_active_host_cached = false},
        {.host_key = "b.com", .ready = true, .is_active_host_cached = false},
        {.host_key = "c.com", .ready = true, .is_active_host_cached = false},
    }};
    const std::vector<size_t> got = SelectDeferredFaviconSyncIndices(cands);
    assert((got == std::vector<size_t>{3, 4}));
  }
}

}  // namespace

int main() {
  TestNormalizeFaviconHostKeyParity();
  TestComputeFaviconTargetSize();
  TestExtractHtmlFaviconCandidates();
  TestRestrictedHostGuard();
  TestExtensionIconFlightTracker();
  TestStoredFaviconPrefetchImport();
  TestStoredFaviconPrefetchPriority();
  TestStoredFaviconPrefetchBudget();
  TestCollapsedFaviconReconciliation();
  TestFaviconPrefetchTracker();
  TestLiveFolderFaviconPrefetchLocalOnly();
  TestIsBetterFaviconRep();
  TestFaviconFifoMapResolutionPolicy();
  TestSelectDeferredFaviconSyncIndices();
  std::cout << "FAVICON_POLICY_TESTS_OK\n";
  return 0;
}
