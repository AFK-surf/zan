#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDER_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_favicon_policy.h"

namespace zan {

// Pure C++20 decisions of live folders (zan_live_folders.cc), without Chromium
// headers so that offline tests run them as they are. Times are milliseconds
// since the epoch.
inline constexpr int64_t kLiveFolderIntervalMs = 30 * 60 * 1000;
inline constexpr int64_t kLiveFolderRetryMs = 2 * 60 * 1000;
inline constexpr int64_t kLiveFolderMaxRetryMs = 4 * 60 * 60 * 1000;
inline constexpr size_t kMaxLiveFolderItems = 10;
// How many folders are fetched at once by themselves: each feed takes a process
// of its own to read.
inline constexpr size_t kMaxLiveFetches = 3;

enum class LiveFeedKind { kNone, kRss, kRss1, kAtom };

// What a document is by its outermost tag.
inline LiveFeedKind LiveFeedKindOf(std::string_view root) {
  return root == "rss"       ? LiveFeedKind::kRss
         : root == "rdf:RDF" ? LiveFeedKind::kRss1
         : root == "feed"    ? LiveFeedKind::kAtom
                             : LiveFeedKind::kNone;
}

// Whether an Atom entry's link is to its page: one of no `rel` is.
inline bool IsAtomPageLink(std::string_view rel, std::string_view href) {
  return !href.empty() && (rel.empty() || rel == "alternate");
}

// The address of a feed as typed, without the space around it: https where no
// scheme is.
inline std::string LiveFeedAddress(const std::string& typed) {
  return typed.empty() || typed.find("://") != std::string::npos
             ? typed
             : "https://" + typed;
}

struct LiveEntry {
  std::string id;
  std::string title;
  std::string url;  // Empty for one that leads to no web page.
};

// Whether an address is GitHub's own, the one the Profile is signed in to.
inline bool IsGitHubSite(std::string_view scheme,
                         std::string_view host,
                         int port = 443) {
  return scheme == "https" && host == "github.com" &&
         EffectiveHttpPort(scheme, port) == 443;
}

// Whether a redirect or entry target for a live folder source is permitted:
// - GitHub PR live folders (credentialed) must stay on https://github.com:443.
// - RSS/Atom live folders follow the shared SSRF policy: only http/https, and
//   restricted/local/private/non-unique hosts are allowed only when same-origin
//   with the user-supplied feed URL (or a same-host default-port http->https
//   upgrade).
inline bool IsAllowedLiveSourceTarget(bool github,
                                      std::string_view target_scheme,
                                      std::string_view target_host,
                                      int target_port,
                                      std::string_view origin_scheme,
                                      std::string_view origin_host,
                                      int origin_port,
                                      bool extra_restricted = false) {
  if (github) {
    return IsGitHubSite(target_scheme, target_host, target_port);
  }
  return IsAllowedRemoteTarget(target_scheme, target_host, target_port,
                               origin_scheme, origin_host, origin_port,
                               extra_restricted);
}

// Whether a live folder fetch must enforce Chromium Network Service Local
// Network Access blocking (`IPAddressSpace::kPublic` +
// `LocalNetworkAccessRequestPolicy::kBlock`) on resolved IPs.
// Enabled for GitHub PR folders and all non-restricted RSS/Atom feed hosts so
// DNS records or rebinding pointing to loopback/private IPs are blocked on the
// initial hop and every redirect; omitted only when the user explicitly entered
// a literal restricted/intranet feed host (still confined by same-origin rules).
inline bool ShouldBlockLocalNetworkForLiveSource(bool github,
                                                 std::string_view host,
                                                 bool extra_restricted = false) {
  if (github) {
    return true;
  }
  return !extra_restricted && !IsRestrictedFaviconHost(host);
}

// Whether a character turns the direction of the text around it, which a
// feed's title may not do to the row it is shown in.
inline constexpr bool IsBidiControl(char16_t c) {
  return c == 0x061C || c == 0x200E || c == 0x200F ||
         (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
}

struct XmlDeclaration {
  size_t length = 0;  // Of it in the document, 0 for none.
  std::string encoding;
};

// What the first line of an XML document says of it, in any encoding that has
// ASCII's characters where ASCII has them.
inline XmlDeclaration ReadXmlDeclaration(std::string_view document) {
  XmlDeclaration read;
  const size_t end = document.starts_with("<?xml") ? document.find("?>")
                                                   : std::string_view::npos;
  if (end == std::string_view::npos) {
    return read;
  }
  read.length = end + 2;
  const std::string_view text = document.substr(0, end);
  const size_t name = text.find("encoding");
  const size_t open = name == std::string_view::npos
                          ? name
                          : text.find_first_of("\"'", name);
  const size_t close = open == std::string_view::npos
                           ? open
                           : text.find(text[open], open + 1);
  if (close != std::string_view::npos) {
    read.encoding = std::string(text.substr(open + 1, close - open - 1));
  }
  return read;
}

// A pull request as an entry: the same for each time it is read, and named by
// that where it has no title.
inline LiveEntry LivePullEntry(const std::string& repo,
                               int number,
                               std::string title,
                               std::string url) {
  std::string id = repo + "#" + std::to_string(number);
  if (title.empty()) {
    title = id;
  }
  return {std::move(id), std::move(title), std::move(url)};
}

// A folder's entries out of its feed's, added in the feed's order: the first
// ones that lead to a page, each once.
class LiveEntries {
 public:
  bool full() const { return entries_.size() >= kMaxLiveFolderItems; }
  void Add(LiveEntry entry) {
    if (full() || entry.url.empty() || !seen_.insert(entry.id).second) {
      return;
    }
    if (entry.title.empty()) {
      entry.title = entry.url;
    }
    entries_.push_back(std::move(entry));
  }
  const std::vector<LiveEntry>& entries() const { return entries_; }

 private:
  std::set<std::string> seen_;
  std::vector<LiveEntry> entries_;
};

// What a folder has dismissed once `added` is too, without what is no longer
// among its entries.
inline std::vector<std::string> KeptDismissals(
    const std::vector<std::string>& entry_ids,
    std::set<std::string> dismissed,
    const std::string& added) {
  dismissed.insert(added);
  std::vector<std::string> kept;
  for (const std::string& id : entry_ids) {
    if (dismissed.contains(id)) {
      kept.push_back(id);
    }
  }
  return kept;
}

struct LiveFolderRun {
  int64_t tried_at = 0;
  bool fetching = false;
  int failures = 0;  // One after another, the last fetch among them.
  // The last fetch was begun by itself while the system said there is no
  // connection, and did not come through.
  bool offline = false;
};

// How long after a fetch the next is: sooner after one that failed (a computer
// woken before its network is), then each time later.
inline int64_t LiveFetchDelayMs(int failures) {
  int64_t delay = failures > 0 ? kLiveFolderRetryMs : kLiveFolderIntervalMs;
  for (int i = 1; i < failures && delay < kLiveFolderMaxRetryMs; ++i) {
    delay *= 4;
  }
  return (std::min)(delay, kLiveFolderMaxRetryMs);
}

// How many of `due` folders to fetch now, `running` being fetched. The rest are
// as one of those is done.
inline size_t LiveFetchesToStart(size_t due, size_t running) {
  return running < kMaxLiveFetches ? (std::min)(due, kMaxLiveFetches - running)
                                   : 0;
}

// Whether what a fetch gave is to be written down, which every window of the
// Profile then reads anew: not where it is what the record says.
inline bool LiveFetchChanges(bool failed, bool was_failed, bool same_items) {
  return failed ? !was_failed : was_failed || !same_items;
}

// A folder's run once its record is read again, saying `saved_at`; `was` is
// what was known here of the same feed. A fetch that could not be written down
// is not made again at once.
inline LiveFolderRun CarriedLiveRun(int64_t saved_at,
                                    const std::optional<LiveFolderRun>& was) {
  return was ? LiveFolderRun{(std::max)(saved_at, was->tried_at), was->fetching,
                             was->failures, was->offline}
             : LiveFolderRun{saved_at, false};
}

// That there is no connection is a hint, which can be wrong or out of date: a
// fetch is made all the same, but one that fails then says nothing of the feed.
// `offline` is that hint as the fetch is begun, false for one asked for by
// hand.
inline void BeginLiveRun(LiveFolderRun& run, int64_t now, bool offline) {
  run.tried_at = now;
  run.fetching = true;
  run.offline = offline;
}

// The network is there: what was missed without it is due.
inline void LiveRunOnline(LiveFolderRun& run) {
  if (run.offline && !run.fetching) {
    run.tried_at = 0;
    run.offline = false;
  }
}

// Whether the fetch counts, `offline` being the hint as it is done.
inline bool EndLiveRun(LiveFolderRun& run, bool failed, bool offline) {
  run.fetching = false;
  if (failed && run.offline) {
    if (!offline) {
      LiveRunOnline(run);
    }
    return false;
  }
  run.offline = false;
  run.failures = failed ? run.failures + 1 : 0;
  return true;
}

// When a folder is to be fetched next, `now` for one that is due; nothing
// while it is being. (A clock set back does not hold a folder up.)
inline std::optional<int64_t> NextLiveFetch(const LiveFolderRun& run,
                                            int64_t now) {
  if (run.fetching) {
    return std::nullopt;
  }
  const int64_t delay = LiveFetchDelayMs(run.failures);
  return (std::max)(
      now, (std::min)(run.tried_at, now) +
               (run.offline ? (std::max)(delay, kLiveFolderIntervalMs) : delay));
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDER_POLICY_H_
