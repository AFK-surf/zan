// Pure C++20 offline tests for `zan_standalone_nav_log_policy.h` (Mock host).
#include "chrome/browser/ui/zan/zan_standalone_nav_log_policy.h"

#include <cassert>
#include <string>
#include <string_view>

namespace {

bool Has(const std::string& line, std::string_view part) {
  return line.find(part) != std::string::npos;
}

// What may reach the log of a URL: never the query, the fragment, credentials
// or the body of a non-web URL, and never more than a bounded prefix.
void TestUrlKeepsOnlyOriginAndPathPrefix() {
  using zan::StandaloneNavLogUrl;
  assert(StandaloneNavLogUrl("https", "x.com", "", "/someone/status/123") ==
         "https://x.com/someone/status/123");
  assert(StandaloneNavLogUrl("http", "localhost", "8080", "/") ==
         "http://localhost:8080/");

  // Two posts of one site stay distinguishable (the reason the path is kept).
  assert(StandaloneNavLogUrl("https", "x.com", "", "/a/status/1") !=
         StandaloneNavLogUrl("https", "x.com", "", "/a/status/2"));

  // Content-bearing schemes: the scheme alone.
  assert(StandaloneNavLogUrl("data", "", "", "text/html,<b>secret</b>") ==
         "data:");
  assert(StandaloneNavLogUrl("blob", "", "", "https://x.com/uuid") == "blob:");
  assert(StandaloneNavLogUrl("file", "", "", "/Users/lin/private.txt") ==
         "file:");
  assert(StandaloneNavLogUrl("about", "", "", "blank") == "about:");

  // Bounded, and one line whatever the bytes.
  const std::string long_path = "/" + std::string(4000, 'p');
  const std::string clipped =
      StandaloneNavLogUrl("https", "example.com", "", long_path);
  assert(clipped.size() <= std::string_view("https://example.com").size() +
                               zan::kStandaloneNavLogPathMax + 3);
  assert(clipped.ends_with("..."));
  const std::string long_host(500, 'h');
  assert(StandaloneNavLogUrl("https", long_host, "", "/").size() <=
         std::string_view("https://").size() + zan::kStandaloneNavLogHostMax +
             3 + 1);
  const std::string odd =
      StandaloneNavLogUrl("https", "example.com", "", "/a b\nzan-nav start\x7f");
  assert(odd.find(' ') == std::string::npos);
  assert(odd.find('\n') == std::string::npos);
  assert(odd.find('\x7f') == std::string::npos);
}

// The three readings issue 1381 has to tell apart must differ in the text.
void TestLinesTellTheHypothesesApart() {
  using zan::FormatStandaloneNavLog;
  using zan::StandaloneNavLogEvent;

  // A site router re-navigating by itself: same document, from the page, no
  // gesture, not a history step.
  StandaloneNavLogEvent spa;
  spa.finished = true;
  spa.navigation_id = 41;
  spa.url = "https://x.com/a/status/1";
  spa.transition = "link";
  spa.same_document = true;
  spa.renderer_initiated = true;
  spa.committed = true;
  spa.history = {.entry_id = 9,
                 .entry_index = 2,
                 .pending_index = -1,
                 .entry_count = 3,
                 .can_go_back = true,
                 .can_go_forward = false};
  const std::string spa_line = FormatStandaloneNavLog(spa);
  assert(spa_line ==
         "zan-nav finish id=41 url=https://x.com/a/status/1 transition=link "
         "same_doc=1 renderer=1 gesture=0 fwd_back=0 client_redirect=0 "
         "committed=1 entry=9 idx=2 pending=-1 count=3 back=1 fwd=0");

  // A history step back to the middle of three entries: the Back button
  // rightly stays.
  StandaloneNavLogEvent back = spa;
  back.finished = false;
  back.renderer_initiated = false;
  back.forward_back = true;
  back.history.entry_index = 2;
  back.history.pending_index = 1;
  const std::string back_line = FormatStandaloneNavLog(back);
  assert(back_line.starts_with("zan-nav start id=41 "));
  assert(Has(back_line, " renderer=0 "));
  assert(Has(back_line, " fwd_back=1 "));
  assert(Has(back_line, " idx=2 pending=1 count=3 "));
  assert(!Has(back_line, "committed="));

  // A step back to the first entry: back=0 here while the bar still shows
  // Back would be the stale-state reading.
  StandaloneNavLogEvent first = back;
  first.finished = true;
  first.committed = true;
  first.history = {.entry_id = 7,
                   .entry_index = 0,
                   .pending_index = -1,
                   .entry_count = 2,
                   .can_go_back = false,
                   .can_go_forward = true};
  assert(Has(FormatStandaloneNavLog(first),
             " committed=1 entry=7 idx=0 pending=-1 count=2 back=0 fwd=1"));
}

void TestHistoryRequestNamesItsSource() {
  using zan::FormatStandaloneHistoryLog;
  using zan::StandaloneHistorySource;
  const zan::StandaloneNavLogHistory history{.entry_id = 9,
                                             .entry_index = 1,
                                             .pending_index = -1,
                                             .entry_count = 2,
                                             .can_go_back = true,
                                             .can_go_forward = false};
  assert(FormatStandaloneHistoryLog(StandaloneHistorySource::kBarClick, -1,
                                    history) ==
         "zan-nav history source=bar_click step=-1 entry=9 idx=1 pending=-1 "
         "count=2 back=1 fwd=0");
  assert(Has(FormatStandaloneHistoryLog(StandaloneHistorySource::kShortcut, 1,
                                        history),
             "source=shortcut step=1 "));
}

}  // namespace

int main() {
  TestUrlKeepsOnlyOriginAndPathPrefix();
  TestLinesTellTheHypothesesApart();
  TestHistoryRequestNamesItsSource();
  return 0;
}
