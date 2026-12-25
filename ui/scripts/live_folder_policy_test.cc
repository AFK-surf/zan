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
  assert(!IsGitHubSite("http", "github.com"));
  assert(!IsGitHubSite("https", "github.com.feed.test"));
  assert(!IsGitHubSite("https", "gist.github.com"));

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

  // A fetch whose write is not in the record read again still counts.
  LiveFolderRun run = CarriedLiveRun(kNow - 60 * kMinute, LiveFolderRun{kNow, true});
  assert(run.tried_at == kNow && run.fetching);
  run = CarriedLiveRun(kNow, LiveFolderRun{0, false});
  assert(run.tried_at == kNow && !run.fetching);
  run = CarriedLiveRun(kNow, std::nullopt);
  assert(run.tried_at == kNow && !run.fetching);
  return 0;
}
