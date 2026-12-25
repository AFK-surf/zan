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

namespace zan {

// Pure C++20 decisions of live folders (zan_live_folders.cc), without Chromium
// headers so that offline tests run them as they are. Times are milliseconds
// since the epoch.
inline constexpr int64_t kLiveFolderIntervalMs = 30 * 60 * 1000;
inline constexpr size_t kMaxLiveFolderItems = 10;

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
inline bool IsGitHubSite(std::string_view scheme, std::string_view host) {
  return scheme == "https" && host == "github.com";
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
};

// A folder's run once its record is read again, saying `saved_at`; `was` is
// what was known here of the same feed. A fetch that could not be written down
// is not made again at once.
inline LiveFolderRun CarriedLiveRun(int64_t saved_at,
                                    const std::optional<LiveFolderRun>& was) {
  return was ? LiveFolderRun{(std::max)(saved_at, was->tried_at), was->fetching}
             : LiveFolderRun{saved_at, false};
}

// When a folder is to be fetched next, `now` for one that is due; nothing
// while it is being. (A clock set back does not hold a folder up.)
inline std::optional<int64_t> NextLiveFetch(const LiveFolderRun& run,
                                            int64_t now) {
  if (run.fetching) {
    return std::nullopt;
  }
  return (std::max)(now, (std::min)(run.tried_at, now) + kLiveFolderIntervalMs);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDER_POLICY_H_
