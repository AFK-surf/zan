#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_FETCHER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_FETCHER_H_

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "services/data_decoder/public/cpp/data_decoder.h"
#include "url/gurl.h"

class SkBitmap;
namespace favicon_base { struct FaviconRawBitmapResult; }
namespace net { struct RedirectInfo; }
namespace network {
class SimpleURLLoader;
namespace mojom { class URLResponseHead; }
}

namespace zan {

struct DiskFaviconBatchEntry;

class ZanFaviconFetcher : public ProfileObserver {
 public:
  explicit ZanFaviconFetcher(base::RepeatingClosure on_icon_pushed);
  ZanFaviconFetcher(const ZanFaviconFetcher&) = delete;
  ZanFaviconFetcher& operator=(const ZanFaviconFetcher&) = delete;
  ~ZanFaviconFetcher() override;

  struct PrefetchTarget {
    GURL url;
    bool allow_remote = false;
  };

  static bool IsAllowedRemoteTarget(const GURL& target, const GURL& origin_url);

  void Reset();
  void Request(Profile* profile, const std::string& scope, const GURL& page_url, bool allow_remote_fetch);
  void RequestBatch(Profile* profile,
                    const std::string& scope,
                    std::vector<PrefetchTarget> targets);
  void InvalidateNegativeCache(const std::string& host_key) { tracker_.InvalidateFailed(host_key); }
  void ReconcileStoredUrls(Profile* profile, const std::string& scope,
                           StoredFaviconHosts urls) {
    if (!profile || scope.empty()) return;
    BindProfile(profile, scope);
    tracker_.ReconcileStoredUrls(std::move(urls));
  }
  void OnProfileWillBeDestroyed(Profile*) override { Reset(); }

 private:
  struct RemoteJob {
    RemoteJob();
    ~RemoteJob();
    uint64_t id = 0;
    std::string scope, host_key;
    GURL page_url, origin_url, tried_ico_url, active_icon_url;
    std::vector<std::string> html_candidates;
    size_t next_candidate_idx = 0;
    bool html_fetched = false;
    std::unique_ptr<network::SimpleURLLoader> loader;
  };
  struct DeferredRemote { std::string scope, host_key; GURL page_url; };
  struct PendingDiskTarget {
    std::string host_key;
    GURL page_url;
    bool allow_remote = false;
  };

  static int64_t NowMs();
  void BindProfile(Profile* profile, const std::string& scope);
  void OnDiskBatchLoaded(std::string scope,
                         std::vector<PendingDiskTarget> targets,
                         std::vector<DiskFaviconBatchEntry> loaded);
  void EnqueueRemoteJob(std::string scope, std::string hk, GURL page_url, GURL origin_url);
  void QueryLocalFavicon(const std::string& scope, const std::string& hk, const GURL& page_url,
                         const GURL& query_url, bool tried_origin, bool allow_remote);
  void OnLocalFaviconResult(std::string scope, std::string hk, GURL page_url, bool tried_origin,
                            bool allow_remote, const favicon_base::FaviconRawBitmapResult& result);
  void OnLocalFaviconPrepared(std::string scope, std::string hk, GURL page_url, bool tried_origin,
                              bool allow_remote, SkBitmap prepared);
  void PumpRemoteQueue();
  void StartDownload(uint64_t job_id, const GURL& url, bool is_html);
  void TryNextCandidateOrFail(uint64_t job_id);
  void OnRemoteRedirect(uint64_t job_id, const GURL&, const net::RedirectInfo& info,
                        const network::mojom::URLResponseHead&, std::vector<std::string>*);
  void OnDownloadComplete(uint64_t job_id, bool is_html, std::optional<std::string> body);
  void DecodeRemoteBytes(uint64_t job_id, const GURL& icon_url, const std::string& bytes);
  void OnRemoteDecoded(uint64_t job_id, GURL icon_url, const SkBitmap& bitmap);
  void OnRemotePrepared(uint64_t job_id, GURL icon_url, SkBitmap resized);
  void FinishRemoteJob(uint64_t job_id, bool succeeded);

  base::RepeatingClosure on_icon_pushed_;
  raw_ptr<Profile> profile_ = nullptr;
  std::string scope_;
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  base::CancelableTaskTracker task_tracker_;
  std::unique_ptr<data_decoder::DataDecoder> data_decoder_;
  FaviconPrefetchTracker tracker_;
  uint64_t next_job_id_ = 1;
  std::unordered_map<uint64_t, std::unique_ptr<RemoteJob>> active_jobs_;
  std::deque<std::unique_ptr<RemoteJob>> pending_queue_;
  std::deque<DeferredRemote> overflow_remote_;
  base::WeakPtrFactory<ZanFaviconFetcher> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_FETCHER_H_
