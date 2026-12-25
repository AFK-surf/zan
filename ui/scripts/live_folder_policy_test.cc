// Pure C++20 unit tests for `zan_live_folder_policy.h`.

#include <cassert>
#include <optional>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_live_folder_policy.h"

using namespace zan;

int main() {
  // What is a feed.
  assert(LiveFeedKindOf("rss") == LiveFeedKind::kRss);
  assert(LiveFeedKindOf("rdf:RDF") == LiveFeedKind::kRss1);
  assert(LiveFeedKindOf("feed") == LiveFeedKind::kAtom);
  for (const char* other : {"", "html", "channel"}) {
    assert(LiveFeedKindOf(other) == LiveFeedKind::kNone);
  }
  assert(IsAtomPageLink("", "/1") && IsAtomPageLink("alternate", "/1"));
  assert(!IsAtomPageLink("self", "/1") && !IsAtomPageLink("", ""));

  // An address typed without a scheme.
  assert(LiveFeedAddress("feed.test/rss") == "https://feed.test/rss");
  assert(LiveFeedAddress("http://feed.test/") == "http://feed.test/");
  assert(LiveFeedAddress("").empty());

  // The first entries that lead to a page, each once.
  LiveEntries found;
  found.Add({"a", "One", "https://feed.test/1"});
  found.Add({"b", "No page", ""});
  found.Add({"a", "One again", "https://feed.test/1b"});
  found.Add({"c", "", "https://feed.test/untitled"});
  assert(found.entries().size() == 2 && found.entries()[0].title == "One");
  assert(found.entries()[1].title == "https://feed.test/untitled");
  for (int i = 0; i < 20; ++i) {
    found.Add({"n" + std::to_string(i), "N", "https://feed.test/n"});
  }
  assert(found.full() && found.entries().size() == kMaxLiveFolderItems);
  assert(found.entries().back().id == "n7");

  // GitHub's pull requests, and what is not GitHub's.
  LiveEntry pull = LivePullEntry("lin/app", 7, "Fix it", "https://github.com/7");
  assert(pull.id == "lin/app#7" && pull.title == "Fix it");
  assert(LivePullEntry("lin/app", 8, "", "https://github.com/8").title ==
         "lin/app#8");
  assert(IsGitHubSite("https", "github.com"));
  assert(IsGitHubSite("https", "github.com", 443));
  assert(IsGitHubSite("https", "github.com", -1));
  assert(!IsGitHubSite("http", "github.com"));
  assert(!IsGitHubSite("https", "github.com", 8443));
  assert(!IsGitHubSite("https", "github.com.feed.test"));
  assert(!IsGitHubSite("https", "gist.github.com"));

  // SSRF guard: public RSS feed redirecting to or linking restricted/intranet
  // hosts must be rejected; public targets remain allowed.
  for (const char* restricted_host : {
           "127.0.0.1",
           "192.168.1.1",
           "169.254.169.254",
           "localhost",
           "[::1]",
           "intranet",
           "10.0.0.1",
           "172.16.0.1",
           "100.64.0.1",
           "[fc00::1]",
           "[fe80::1]",
           "[::ffff:127.0.0.1]",
           "printer.local",
           "api.internal",
       }) {
    assert(!IsAllowedLiveSourceTarget(/*github=*/false, "http", restricted_host,
                                       80, "https", "public.example", 443));
    assert(!IsAllowedLiveSourceTarget(/*github=*/false, "https", restricted_host,
                                       443, "https", "public.example", 443));
  }
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "file", "public.example",
                                    -1, "https", "public.example", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "ftp", "public.example",
                                    21, "https", "public.example", 443));
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "https", "cdn.example.net",
                                   443, "https", "public.example", 443));
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "http", "blog.example.org",
                                   80, "https", "public.example", 443));

  // User-configured intranet RSS feed: same-origin redirects/entries and
  // same-host default-port http->https upgrades are allowed, while https->http
  // downgrades and cross-origin/cross-host/cross-port targets are rejected.
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "http", "192.168.1.10", 80,
                                   "http", "192.168.1.10", 80));
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "http", "192.168.1.10", -1,
                                   "http", "192.168.1.10", 80));
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "https", "192.168.1.10",
                                   443, "http", "192.168.1.10", 80));
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "https", "nas.local", 443,
                                   "http", "nas.local", 80));
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "https", "docs.example.com",
                                   443, "http", "192.168.1.10", 80));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "http", "nas.local", 80,
                                    "https", "nas.local", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "http", "192.168.1.10", 80,
                                    "https", "192.168.1.10", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "http", "127.0.0.1", 8080,
                                    "http", "192.168.1.10", 80));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "http", "192.168.1.1", 80,
                                    "http", "192.168.1.10", 80));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "http", "192.168.1.10",
                                    8080, "http", "192.168.1.10", 80));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "https", "192.168.1.10",
                                    8443, "http", "192.168.1.10", 80));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "https", "192.168.1.10",
                                    443, "http", "192.168.1.10", 8080));
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "http", "localhost", 80,
                                    "http", "192.168.1.10", 80));
  // Caller-flagged extra_restricted (e.g. net::IsHostnameNonUnique) enforces
  // same-origin even for dotted hostnames.
  assert(!IsAllowedLiveSourceTarget(/*github=*/false, "https", "corp.corp", 443,
                                    "https", "public.example", 443,
                                    /*extra_restricted=*/true));
  assert(IsAllowedLiveSourceTarget(/*github=*/false, "https", "corp.corp", 443,
                                   "https", "corp.corp", 443,
                                   /*extra_restricted=*/true));

  // Network-layer LNA kPublic+kBlock policy: enabled for GitHub and all public
  // hostnames (including DNS-to-private domains like nip.io / sslip.io /
  // localtest.me); omitted only for user-configured literal restricted hosts.
  assert(ShouldBlockLocalNetworkForLiveSource(/*github=*/true, "github.com"));
  assert(ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "public.example"));
  assert(ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "127.0.0.1.nip.io"));
  assert(ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "localtest.me"));
  assert(ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "192.168.1.1.sslip.io"));
  assert(!ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "192.168.1.10"));
  assert(!ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "nas.local"));
  assert(!ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "intranet"));
  assert(!ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "localhost"));
  assert(!ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "[::1]"));
  assert(!ShouldBlockLocalNetworkForLiveSource(/*github=*/false, "corp.corp",
                                               /*extra_restricted=*/true));

  // GitHub PR Live Folder (credentialed): redirects leaving https://github.com
  // origin must be rejected.
  assert(IsAllowedLiveSourceTarget(/*github=*/true, "https", "github.com", 443,
                                   "https", "github.com", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/true, "http", "github.com", 80,
                                    "https", "github.com", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/true, "https", "github.com",
                                    8443, "https", "github.com", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/true, "https", "evil.example",
                                    443, "https", "github.com", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/true, "https", "gist.github.com",
                                    443, "https", "github.com", 443));
  assert(!IsAllowedLiveSourceTarget(/*github=*/true, "http", "127.0.0.1", 80,
                                    "https", "github.com", 443));

  // One taken out stays out while the feed has it, and is forgotten after.
  assert((KeptDismissals({"a", "b", "c"}, {"c"}, "a") ==
          std::vector<std::string>{"a", "c"}));
  assert((KeptDismissals({"b", "c"}, {"a", "c"}, "b") ==
          std::vector<std::string>{"b", "c"}));
  assert(KeptDismissals({}, {"a"}, "b").empty());

  // Fetched when due, then half an hour later, one fetch at a time.
  constexpr int64_t kNow = 1'800'000'000'000;
  constexpr int64_t kMinute = 60'000;
  assert(NextLiveFetch({0, false}, kNow) == kNow);
  assert(NextLiveFetch({kNow, false}, kNow) == kNow + 30 * kMinute);
  assert(NextLiveFetch({kNow - 29 * kMinute, false}, kNow) == kNow + kMinute);
  assert(NextLiveFetch({kNow - 30 * kMinute, false}, kNow) == kNow);
  assert(!NextLiveFetch({0, true}, kNow));
  // (a clock set back a day)
  assert(NextLiveFetch({kNow + 1440 * kMinute, false}, kNow) ==
         kNow + 30 * kMinute);

  // After a failure soon, then later each time; as ever once one is well.
  int64_t before = 0;
  for (const int64_t minutes : {2, 8, 32, 128, 240, 240}) {
    LiveFolderRun failed{kNow, false, static_cast<int>(++before)};
    assert(NextLiveFetch(failed, kNow) == kNow + minutes * kMinute);
  }
  assert(LiveFetchDelayMs(1'000'000) == 240 * kMinute);

  // A few at once, those being fetched among them.
  assert(LiveFetchesToStart(10, 0) == 3 && LiveFetchesToStart(10, 2) == 1);
  assert(LiveFetchesToStart(10, 3) == 0 && LiveFetchesToStart(10, 5) == 0);
  assert(LiveFetchesToStart(1, 0) == 1 && LiveFetchesToStart(0, 0) == 0);

  // Written down only where something is new.
  assert(!LiveFetchChanges(/*failed=*/false, /*was_failed=*/false, true));
  assert(LiveFetchChanges(false, false, /*same_items=*/false));
  assert(LiveFetchChanges(false, true, true));
  assert(LiveFetchChanges(true, false, false));
  assert(!LiveFetchChanges(true, true, false));

  // What a feed says it is written in.
  XmlDeclaration said =
      ReadXmlDeclaration("<?xml version=\"1.0\" encoding=\"GBK\"?><rss/>");
  assert(said.encoding == "GBK" && said.length == 36);
  assert(ReadXmlDeclaration("<?xml version='1.0' encoding = 'Shift_JIS' ?>")
             .encoding == "Shift_JIS");
  said = ReadXmlDeclaration("<?xml version=\"1.0\"?><rss encoding=\"GBK\"/>");
  assert(said.encoding.empty() && said.length == 21);
  for (const char* none : {"", "<rss/>", "<?xml encoding=\"GBK\"",
                           "\n<?xml encoding=\"GBK\"?>"}) {
    said = ReadXmlDeclaration(none);
    assert(said.encoding.empty() && said.length == 0);
  }
  assert(ReadXmlDeclaration("<?xml encoding=\"GBK?>").encoding.empty());

  assert(IsBidiControl(0x202E) && IsBidiControl(0x2066) &&
         IsBidiControl(0x200F));
  assert(!IsBidiControl(u'a') && !IsBidiControl(0x200D) &&
         !IsBidiControl(0x4E2D));

  // A fetch whose write is not in the record read again still counts.
  LiveFolderRun run = CarriedLiveRun(kNow - 60 * kMinute, LiveFolderRun{kNow, true});
  assert(run.tried_at == kNow && run.fetching);
  run = CarriedLiveRun(kNow, LiveFolderRun{0, false});
  assert(run.tried_at == kNow && !run.fetching);
  assert(CarriedLiveRun(kNow, LiveFolderRun{0, false, 2}).failures == 2);
  run = CarriedLiveRun(kNow, std::nullopt);
  assert(run.tried_at == kNow && !run.fetching);

  // With the system saying there is no connection, one that fails does not
  // count, is tried again no sooner than the next is due, and is due at once
  // when there is one.
  run = {};
  BeginLiveRun(run, kNow, /*offline=*/true);
  assert(!NextLiveFetch(run, kNow));
  assert(!EndLiveRun(run, /*failed=*/true, /*offline=*/true));
  assert(run.failures == 0);
  assert(NextLiveFetch(run, kNow) == kNow + 30 * kMinute);
  run = CarriedLiveRun(0, run);
  LiveRunOnline(run);
  assert(NextLiveFetch(run, kNow) == kNow);
  // (not again and again where the network says so of itself twice)
  BeginLiveRun(run, kNow, false);
  assert(EndLiveRun(run, true, false) && run.failures == 1);
  LiveRunOnline(run);
  assert(NextLiveFetch(run, kNow) == kNow + 2 * kMinute);
  // After a failure that counted, no more often either.
  BeginLiveRun(run, kNow, true);
  assert(!EndLiveRun(run, true, true) && run.failures == 1);
  assert(NextLiveFetch(run, kNow) == kNow + 30 * kMinute);
  // The network came as it was being fetched.
  BeginLiveRun(run, kNow, true);
  LiveRunOnline(run);
  assert(!NextLiveFetch(run, kNow));
  assert(!EndLiveRun(run, true, false));
  assert(NextLiveFetch(run, kNow) == kNow);
  // The system was wrong: what comes through counts, and goes on so.
  BeginLiveRun(run, kNow, true);
  assert(EndLiveRun(run, false, true) && run.failures == 0 && !run.offline);
  assert(NextLiveFetch(run, kNow) == kNow + 30 * kMinute);
  return 0;
}
