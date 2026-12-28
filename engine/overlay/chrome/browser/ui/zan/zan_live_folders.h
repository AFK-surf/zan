#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDERS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDERS_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/supports_user_data.h"
#include "base/time/time.h"
#include "base/timer/wall_clock_timer.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/zan/zan_live_folder_policy.h"
#include "net/base/network_change_notifier.h"
#include "services/network/public/cpp/network_connection_tracker.h"
#include "url/gurl.h"

namespace net {
struct RedirectInfo;
}  // namespace net

namespace network {
class SimpleURLLoader;
namespace mojom {
class URLResponseHead;
}  // namespace mojom
}  // namespace network

namespace zan {

// A live folder is a folder whose saved links are a feed's entries. Its record
// has, beside a folder's own fields:
//   live          {type: "rss", url}, or {type: "github"}: the pull requests of
//                 the one signed in to GitHub in the Profile
//   liveState     {fetchedAt: ms since the epoch, failed}
//   liveDismissed the ids of entries taken out of it by hand
// and its `items` are written by ZanLiveFolders alone.

struct LiveFeed {
  std::string title;
  base::ListValue items;  // {id, title, url}, the feed's first entries.
};

// Reads a parsed RSS 2.0, RSS 1.0 or Atom document (data_decoder's tree) from
// `feed_url`; nothing if it is none of these. Entries pointing to restricted or
// intranet hosts are dropped unless same-origin with `origin_url` (defaults to
// `feed_url` when empty).
std::optional<LiveFeed> ReadLiveFeed(const base::Value& document,
                                     const GURL& feed_url,
                                     const GURL& origin_url = GURL());

// Where a live folder's entries come from. GitHub's is told apart by `github`
// and not by its address, which one may type for a feed's: that is asked for
// without cookies as any other is.
struct LiveSource {
  GURL url;
  bool github = false;
  bool operator==(const LiveSource&) const = default;
};

// Reads what GitHub's own pull requests page gives as JSON; nothing if `body`
// is anything else (the page to sign in on).
std::optional<LiveFeed> ReadLivePullRequests(const std::string& body);

// The open pull requests one made, is assigned or is asked to review, the
// lately updated first.
LiveSource LivePullRequests();

// The address of a feed as typed: https where no scheme is; empty if it is no
// web address.
GURL LiveFeedUrl(const std::string& typed);

// The record of a new live folder with what `feed`, read from `source`,
// holds.
base::DictValue MakeLiveFolder(const std::string& id,
                               const std::string& space_id,
                               const LiveSource& source,
                               LiveFeed feed,
                               base::Time now);

// Drops what was dismissed from `items` of `folder`, as the sidebar shows them.
base::ListValue ShownLiveItems(const base::DictValue& folder);

// What `folder` has dismissed with `item_id`, without the ids of entries its
// feed no longer has.
base::ListValue DismissedLiveItems(const base::DictValue& folder,
                                   const std::string& item_id);

// Keeps the live folders of a Profile up to date while a window of it is open,
// whichever window that is. Not for a Profile off the record.
class ZanLiveFolders
    : public base::SupportsUserData::Data,
      public ProfileObserver,
      public network::NetworkConnectionTracker::NetworkConnectionObserver {
 public:
  using FeedCallback = base::OnceCallback<void(std::optional<LiveFeed>)>;

  static ZanLiveFolders* Get(Profile* profile);

  explicit ZanLiveFolders(Profile* profile);
  ZanLiveFolders(const ZanLiveFolders&) = delete;
  ZanLiveFolders& operator=(const ZanLiveFolders&) = delete;
  ~ZanLiveFolders() override;

  // `folders`: the Profile's, as they are saved now.
  void Sync(const base::ListValue& folders);
  // Fetches a live folder now, however lately it was; false if there is none.
  bool Refresh(const std::string& folder_id);
  void Fetch(const LiveSource& source, FeedCallback callback);

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override;

  // network::NetworkConnectionTracker::NetworkConnectionObserver:
  void OnConnectionChanged(
      net::NetworkChangeNotifier::ConnectionType type) override;

 private:
  struct Folder {
    LiveSource source;
    LiveFolderRun run;
    // As its record says.
    base::ListValue items;
    bool failed = false;
  };

  void FetchDue();
  // `offline`: see BeginLiveRun.
  void FetchFolder(const std::string& folder_id, bool offline);
  void OnFetched(const std::string& folder_id,
                 const LiveSource& source,
                 std::optional<LiveFeed> feed);
  void OnRedirect(uint64_t fetch_id,
                  const GURL& url_before_redirect,
                  const net::RedirectInfo& redirect_info,
                  const network::mojom::URLResponseHead& response_head,
                  std::vector<std::string>* removed_headers);
  void OnBody(uint64_t fetch_id, std::optional<std::string> body);
  void OnParsed(uint64_t fetch_id, std::optional<base::Value> document);

  struct Request;

  raw_ptr<Profile> profile_;
  const std::string profile_id_;
  std::map<std::string, Folder> folders_;
  std::map<uint64_t, std::unique_ptr<Request>> requests_;
  uint64_t last_fetch_id_ = 0;
  // (goes by the clock on the wall: a computer woken fetches what fell due)
  base::WallClockTimer timer_;
  // (a hint: a fetch that fails then by itself does not count)
  bool offline_ = false;
  base::ScopedObservation<Profile, ProfileObserver> observation_{this};
  base::ScopedObservation<
      network::NetworkConnectionTracker,
      network::NetworkConnectionTracker::NetworkConnectionObserver>
      network_observation_{this};
  base::WeakPtrFactory<ZanLiveFolders> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_FOLDERS_H_
