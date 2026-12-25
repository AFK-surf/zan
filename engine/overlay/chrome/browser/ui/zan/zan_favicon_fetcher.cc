#include "chrome/browser/ui/zan/zan_favicon_fetcher.h"

#include <array>
#include <unordered_set>
#include <utility>

#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/ref_counted_memory.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/favicon/favicon_service_factory.h"
#include "chrome/browser/ui/zan/zan_favicon_disk_cache.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "components/favicon/core/favicon_service.h"
#include "components/favicon_base/favicon_types.h"
#include "components/keyed_service/core/service_access_type.h"
#include "content/public/browser/storage_partition.h"
#include "net/base/data_url.h"
#include "net/base/net_errors.h"
#include "net/base/url_util.h"
#include "net/cookies/site_for_cookies.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "net/url_request/redirect_info.h"
#include "services/data_decoder/public/cpp/decode_image.h"
#include "services/data_decoder/public/mojom/image_decoder.mojom.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image.h"
#include "url/origin.h"

namespace zan {
namespace {

constexpr base::TimeDelta kTimeout = base::Seconds(4);
constexpr uint64_t kMaxDecodedBytes = 4 * 1024 * 1024;
constexpr size_t kMaxHtmlAttempts = 3, kMaxOverflowRemote = 256;
constexpr base::TaskTraits kPoolTraits = {
    base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN};

SkBitmap DecodeAndResizeLocalOnPool(scoped_refptr<base::RefCountedMemory> data) {
  if (!data || data->size() == 0) return SkBitmap();
  return ResizeFaviconBitmapForPush(gfx::PNGCodec::Decode(base::span<const uint8_t>(*data)));
}

constexpr net::NetworkTrafficAnnotationTag kTrafficTag =
    net::DefineNetworkTrafficAnnotation("zan_sidebar_favicon_fetch", R"(
      semantics { sender: "Zan Sidebar Favicon Fetcher" description: "Direct-origin unauthenticated favicon fetch for uncached Essentials/Folders." trigger: "Opening a Profile with uncached Essentials or expanded Folders, or expanding a Folder." data: "None (credentials omitted)." destination: WEBSITE internal { contacts { owners: "//chrome/browser/ui/zan/BUILD.gn" } } user_data { type: NONE } last_reviewed: "2026-12-16" }
      policy { cookies_allowed: NO setting: "Only runs for saved Favorites/Folders in non-OTR profiles." policy_exception_justification: "Direct-origin icon fetch only." })");

}  // namespace

ZanFaviconFetcher::RemoteJob::RemoteJob() = default;
ZanFaviconFetcher::RemoteJob::~RemoteJob() = default;
ZanFaviconFetcher::ZanFaviconFetcher(base::RepeatingClosure on_icon_pushed)
    : on_icon_pushed_(std::move(on_icon_pushed)), data_decoder_(std::make_unique<data_decoder::DataDecoder>()) {}
ZanFaviconFetcher::~ZanFaviconFetcher() { Reset(); }
int64_t ZanFaviconFetcher::NowMs() { return (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds(); }
bool ZanFaviconFetcher::IsAllowedRemoteTarget(const GURL& target, const GURL& origin) {
  if (!target.is_valid() || !target.SchemeIsHTTPOrHTTPS() || target.host().empty()) return false;
  const bool extra_restricted =
      net::IsLocalhost(target) ||
      net::IsHostnameNonUnique(target.HostNoBracketsPiece());
  if (!extra_restricted && !IsRestrictedFaviconHost(target.host())) return true;
  if (!origin.is_valid() || !origin.SchemeIsHTTPOrHTTPS()) return false;
  if (!zan::IsAllowedRemoteTarget(
          target.scheme(), target.host(), target.EffectiveIntPort(),
          origin.scheme(), origin.host(), origin.EffectiveIntPort(),
          extra_restricted)) {
    return false;
  }
  const url::Origin target_origin = url::Origin::Create(target);
  const url::Origin source_origin = url::Origin::Create(origin);
  if (target_origin.IsSameOriginWith(source_origin)) return true;
  return source_origin.scheme() == "http" && source_origin.port() == 80 &&
         target_origin.scheme() == "https" && target_origin.port() == 443 &&
         target_origin.host() == source_origin.host();
}
void ZanFaviconFetcher::Reset() {
  weak_factory_.InvalidateWeakPtrs(); task_tracker_.TryCancelAll();
  active_jobs_.clear(); pending_queue_.clear(); overflow_remote_.clear(); tracker_.Clear();
  data_decoder_ = std::make_unique<data_decoder::DataDecoder>();
  profile_observation_.Reset(); profile_ = nullptr; scope_.clear();
}
void ZanFaviconFetcher::BindProfile(Profile* profile, const std::string& scope) {
  if (profile_ == profile && scope_ == scope) return;
  Reset(); profile_ = profile; scope_ = scope;
  if (profile_) profile_observation_.Observe(profile_);
}
void ZanFaviconFetcher::EnqueueRemoteJob(std::string scope, std::string hk, GURL page_url, GURL origin_url) {
  auto job = std::make_unique<RemoteJob>();
  job->id = next_job_id_++; job->scope = std::move(scope); job->host_key = std::move(hk);
  job->page_url = std::move(page_url); job->origin_url = std::move(origin_url);
  pending_queue_.push_back(std::move(job));
}
void ZanFaviconFetcher::Request(Profile* profile, const std::string& scope, const GURL& page_url, bool allow_remote) {
  if (!profile || !profile->IsRegularProfile() || scope.empty() || !page_url.is_valid()) return;
  const std::string hk = NormalizeFaviconHostKey(page_url.spec());
  if (hk.empty() || IsFaviconHostCached(scope, hk)) return;
  BindProfile(profile, scope);
  if (page_url.SchemeIs("chrome-extension")) { RequestExtensionFaviconAsync(profile, scope, hk, on_icon_pushed_); return; }
  if (!page_url.SchemeIsHTTPOrHTTPS() || !tracker_.TryStart(hk, allow_remote, allow_remote ? page_url.spec() : std::string(), NowMs())) return;
  QueryLocalFavicon(scope, hk, page_url, page_url, false, allow_remote);
}

void ZanFaviconFetcher::RequestBatch(Profile* profile,
                                     const std::string& scope,
                                     std::vector<PrefetchTarget> targets) {
  if (!profile || !profile->IsRegularProfile() || scope.empty() ||
      targets.empty()) {
    return;
  }
  BindProfile(profile, scope);
  std::vector<PendingDiskTarget> http_targets;
  std::vector<std::string> host_keys;
  std::unordered_map<std::string, size_t> index_by_host;
  http_targets.reserve(targets.size());
  host_keys.reserve(targets.size());

  for (auto& target : targets) {
    if (!target.url.is_valid()) {
      continue;
    }
    const std::string hk = NormalizeFaviconHostKey(target.url.spec());
    if (hk.empty() || IsFaviconHostCached(scope, hk)) {
      continue;
    }
    if (target.url.SchemeIs("chrome-extension")) {
      RequestExtensionFaviconAsync(profile, scope, hk, on_icon_pushed_);
      continue;
    }
    if (!target.url.SchemeIsHTTPOrHTTPS()) {
      continue;
    }
    if (auto it = index_by_host.find(hk); it != index_by_host.end()) {
      if (target.allow_remote && !http_targets[it->second].allow_remote) {
        http_targets[it->second].allow_remote = true;
        http_targets[it->second].page_url = std::move(target.url);
      }
      continue;
    }
    index_by_host.emplace(hk, http_targets.size());
    host_keys.push_back(hk);
    http_targets.push_back(
        PendingDiskTarget{hk, std::move(target.url), target.allow_remote});
  }
  if (http_targets.empty()) {
    return;
  }
  ZanFaviconDiskCache::GetInstance()->ReadBatchAsync(
      scope, std::move(host_keys),
      base::BindOnce(&ZanFaviconFetcher::OnDiskBatchLoaded,
                     weak_factory_.GetWeakPtr(), scope,
                     std::move(http_targets)));
}

void ZanFaviconFetcher::OnDiskBatchLoaded(
    std::string scope,
    std::vector<PendingDiskTarget> targets,
    std::vector<DiskFaviconBatchEntry> loaded) {
  if (!profile_ || scope != scope_) {
    return;
  }
  std::unordered_set<std::string> full_res_hits;
  std::unordered_set<std::string> any_disk_hits;
  full_res_hits.reserve(loaded.size());
  any_disk_hits.reserve(loaded.size());
  bool any_pushed = false;
  for (const auto& entry : loaded) {
    if (PushPreEncodedFaviconPngIfChanged(scope, entry.host_key,
                                          entry.png_bytes,
                                          /*overwrite_existing=*/false,
                                          /*persist_to_disk=*/false)) {
      any_pushed = true;
    }
    any_disk_hits.insert(entry.host_key);
    if (entry.width >= static_cast<uint32_t>(kMaxFaviconPushDimension) ||
        entry.height >= static_cast<uint32_t>(kMaxFaviconPushDimension)) {
      tracker_.MarkSucceeded(entry.host_key);
      full_res_hits.insert(entry.host_key);
    }
  }
  if (any_pushed && on_icon_pushed_) {
    on_icon_pushed_.Run();
  }
  for (const auto& target : targets) {
    if (full_res_hits.contains(target.host_key)) {
      continue;
    }
    if (any_disk_hits.contains(target.host_key)) {
      if (tracker_.TryStart(target.host_key, /*allow_remote=*/false, {},
                            NowMs())) {
        QueryLocalFavicon(scope, target.host_key, target.page_url,
                          target.page_url, false, /*allow_remote=*/false);
      }
      continue;
    }
    if (IsFaviconHostCached(scope, target.host_key)) {
      continue;
    }
    Request(profile_, scope, target.page_url, target.allow_remote);
  }
}

void ZanFaviconFetcher::QueryLocalFavicon(const std::string& scope, const std::string& hk, const GURL& page_url,
                                          const GURL& query_url, bool tried_origin, bool allow_remote) {
  auto* svc = (profile_ && scope == scope_) ? FaviconServiceFactory::GetForProfile(profile_, ServiceAccessType::EXPLICIT_ACCESS) : nullptr;
  if (!svc) { OnLocalFaviconPrepared(scope, hk, page_url, true, allow_remote, SkBitmap()); return; }
  static constexpr std::array<favicon_base::IconTypeSet, 2> kTypes = {
      favicon_base::IconTypeSet{favicon_base::IconType::kFavicon},
      favicon_base::IconTypeSet{favicon_base::IconType::kTouchIcon, favicon_base::IconType::kTouchPrecomposedIcon},
  };
  svc->GetLargestRawFaviconForPageURL(
      query_url, kTypes, 32,
      base::BindOnce(&ZanFaviconFetcher::OnLocalFaviconResult, weak_factory_.GetWeakPtr(),
                     scope, hk, page_url, tried_origin, allow_remote),
      &task_tracker_);
}

void ZanFaviconFetcher::OnLocalFaviconResult(std::string scope, std::string hk, GURL page_url, bool tried_origin,
                                             bool allow_remote, const favicon_base::FaviconRawBitmapResult& result) {
  if (!profile_ || scope != scope_) return;
  if (result.is_valid()) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, kPoolTraits, base::BindOnce(&DecodeAndResizeLocalOnPool, result.bitmap_data),
        base::BindOnce(&ZanFaviconFetcher::OnLocalFaviconPrepared, weak_factory_.GetWeakPtr(),
                       std::move(scope), std::move(hk), std::move(page_url), tried_origin, allow_remote));
    return;
  }
  OnLocalFaviconPrepared(std::move(scope), std::move(hk), std::move(page_url), tried_origin, allow_remote, SkBitmap());
}

void ZanFaviconFetcher::OnLocalFaviconPrepared(std::string scope, std::string hk, GURL page_url, bool tried_origin,
                                               bool allow_remote, SkBitmap prepared) {
  if (!profile_ || scope != scope_) return;
  if (!prepared.drawsNothing()) {
    tracker_.MarkSucceeded(hk);
    if (PushFaviconBitmapIfChanged(scope, hk, prepared, 0, false) && on_icon_pushed_) on_icon_pushed_.Run();
    return;
  }
  const GURL origin = page_url.DeprecatedGetOriginAsURL();
  if (!tried_origin && origin.is_valid() && origin != page_url) { QueryLocalFavicon(scope, hk, page_url, origin, true, allow_remote); return; }
  const std::string upgraded = tracker_.TakePendingRemoteUrl(hk);
  const GURL rpage = !upgraded.empty() ? GURL(upgraded) : page_url, rorig = rpage.DeprecatedGetOriginAsURL();
  if ((allow_remote || !upgraded.empty()) && !IsFaviconHostCached(scope, hk) && profile_->IsRegularProfile() &&
      rorig.is_valid() && rorig.SchemeIsHTTPOrHTTPS()) {
    if (pending_queue_.size() < kMaxQueuedRemoteFaviconFetches) { EnqueueRemoteJob(std::move(scope), std::move(hk), rpage, rorig); PumpRemoteQueue(); }
    else if (overflow_remote_.size() < kMaxOverflowRemote) overflow_remote_.push_back(DeferredRemote{std::move(scope), std::move(hk), rpage});
    else tracker_.MarkDeferred(hk);
    return;
  }
  tracker_.MarkFailed(hk, false, NowMs(), kFaviconLocalMissCooldownMs);
}
void ZanFaviconFetcher::PumpRemoteQueue() {
  while (pending_queue_.size() < kMaxQueuedRemoteFaviconFetches && !overflow_remote_.empty()) {
    DeferredRemote d = std::move(overflow_remote_.front()); overflow_remote_.pop_front();
    if (!profile_ || !profile_->IsRegularProfile() || d.scope != scope_ || IsFaviconHostCached(d.scope, d.host_key)) {
      tracker_.MarkSucceeded(d.host_key); continue;
    }
    const GURL orig = d.page_url.DeprecatedGetOriginAsURL();
    if (!orig.is_valid() || !orig.SchemeIsHTTPOrHTTPS()) { tracker_.MarkDeferred(d.host_key); continue; }
    EnqueueRemoteJob(std::move(d.scope), std::move(d.host_key), std::move(d.page_url), orig);
  }
  while (active_jobs_.size() < kMaxConcurrentRemoteFaviconFetches && !pending_queue_.empty()) {
    auto job = std::move(pending_queue_.front()); pending_queue_.pop_front();
    if (!profile_ || !profile_->IsRegularProfile() || job->scope != scope_ || IsFaviconHostCached(job->scope, job->host_key)) {
      tracker_.MarkSucceeded(job->host_key); continue;
    }
    const uint64_t jid = job->id;
    const GURL ico = job->origin_url.Resolve("/favicon.ico"), orig = job->origin_url;
    job->tried_ico_url = ico; active_jobs_.emplace(jid, std::move(job));
    if (IsAllowedRemoteTarget(ico, orig)) StartDownload(jid, ico, false); else TryNextCandidateOrFail(jid);
  }
}
void ZanFaviconFetcher::StartDownload(uint64_t job_id, const GURL& url, bool is_html) {
  auto it = active_jobs_.find(job_id);
  if (it == active_jobs_.end() || !profile_ || !profile_->IsRegularProfile()) { FinishRemoteJob(job_id, false); return; }
  RemoteJob* job = it->second.get();
  if (!IsAllowedRemoteTarget(url, job->origin_url)) { if (is_html) FinishRemoteJob(job_id, false); else TryNextCandidateOrFail(job_id); return; }
  auto* part = profile_->GetDefaultStoragePartition();
  auto factory = part ? part->GetURLLoaderFactoryForBrowserProcess() : nullptr;
  if (!factory) { FinishRemoteJob(job_id, false); return; }
  if (is_html) job->html_fetched = true; else job->active_icon_url = url;
  auto req = std::make_unique<network::ResourceRequest>();
  req->url = url; req->credentials_mode = network::mojom::CredentialsMode::kOmit;
  req->redirect_mode = network::mojom::RedirectMode::kFollow; req->site_for_cookies = net::SiteForCookies();
  job->loader = network::SimpleURLLoader::Create(std::move(req), kTrafficTag);
  job->loader->SetTimeoutDuration(kTimeout);
  if (is_html) job->loader->SetAllowPartialResults(true);
  job->loader->SetOnRedirectCallback(base::BindRepeating(&ZanFaviconFetcher::OnRemoteRedirect, weak_factory_.GetWeakPtr(), job_id));
  job->loader->DownloadToString(factory.get(), base::BindOnce(&ZanFaviconFetcher::OnDownloadComplete, weak_factory_.GetWeakPtr(), job_id, is_html),
                                is_html ? kMaxFaviconHtmlScanBytes : kMaxFaviconRemoteDownloadBytes);
}

void ZanFaviconFetcher::OnRemoteRedirect(uint64_t job_id, const GURL&, const net::RedirectInfo& info,
                                         const network::mojom::URLResponseHead&, std::vector<std::string>*) {
  if (auto it = active_jobs_.find(job_id); it != active_jobs_.end() && !IsAllowedRemoteTarget(info.new_url, it->second->origin_url)) {
    it->second->loader.reset(); TryNextCandidateOrFail(job_id);
  }
}
void ZanFaviconFetcher::OnDownloadComplete(uint64_t job_id, bool is_html, std::optional<std::string> body) {
  auto it = active_jobs_.find(job_id);
  if (it == active_jobs_.end()) return;
  RemoteJob* job = it->second.get();
  const int err = job->loader ? job->loader->NetError() : net::ERR_FAILED;
  const auto* info = job->loader ? job->loader->ResponseInfo() : nullptr;
  const int status = (info && info->headers) ? info->headers->response_code() : 0;
  const GURL final_url = (job->loader && job->loader->GetFinalURL().is_valid())
                             ? job->loader->GetFinalURL() : (is_html ? job->page_url : job->active_icon_url);
  job->loader.reset();
  if (!is_html) {
    if (err != net::OK || !body || body->empty()) TryNextCandidateOrFail(job_id); else DecodeRemoteBytes(job_id, final_url, *body);
    return;
  }
  if ((err != net::OK && err != net::ERR_INSUFFICIENT_RESOURCES) || status < 200 || status >= 300 || !body || body->empty()) {
    FinishRemoteJob(job_id, false); return;
  }
  job->html_candidates.clear();
  for (const std::string& href : ExtractHtmlFaviconCandidates(*body)) {
    if (IsSafeFaviconDataUrl(href)) job->html_candidates.push_back(href);
    else if (const GURL res = final_url.Resolve(href); res.is_valid() && res != job->tried_ico_url && IsAllowedRemoteTarget(res, job->origin_url))
      job->html_candidates.push_back(res.spec());
    if (job->html_candidates.size() >= kMaxHtmlAttempts) break;
  }
  job->next_candidate_idx = 0; TryNextCandidateOrFail(job_id);
}
void ZanFaviconFetcher::TryNextCandidateOrFail(uint64_t job_id) {
  auto it = active_jobs_.find(job_id);
  if (it == active_jobs_.end()) return;
  RemoteJob* job = it->second.get();
  if (!job->html_fetched) { StartDownload(job_id, job->page_url, true); return; }
  while (job->next_candidate_idx < job->html_candidates.size()) {
    const std::string cand = job->html_candidates[job->next_candidate_idx++];
    if (IsSafeFaviconDataUrl(cand)) {
      std::string mime, charset, bytes;
      if (net::DataURL::Parse(GURL(cand), &mime, &charset, &bytes) && !bytes.empty() && bytes.size() <= kMaxFaviconRemoteDownloadBytes) {
        DecodeRemoteBytes(job_id, job->page_url, bytes); return;
      }
    } else if (const GURL u(cand); IsAllowedRemoteTarget(u, job->origin_url)) { StartDownload(job_id, u, false); return; }
  }
  FinishRemoteJob(job_id, false);
}
void ZanFaviconFetcher::DecodeRemoteBytes(uint64_t job_id, const GURL& icon_url, const std::string& bytes) {
  if (!data_decoder_ || bytes.empty()) { TryNextCandidateOrFail(job_id); return; }
  data_decoder::DecodeImage(data_decoder_.get(), base::as_byte_span(bytes), data_decoder::mojom::ImageCodec::kDefault,
                            /*shrink_to_fit=*/true, kMaxDecodedBytes, gfx::Size(kMaxFaviconPushDimension, kMaxFaviconPushDimension),
                            base::BindOnce(&ZanFaviconFetcher::OnRemoteDecoded, weak_factory_.GetWeakPtr(), job_id, icon_url));
}
void ZanFaviconFetcher::OnRemoteDecoded(uint64_t job_id, GURL icon_url, const SkBitmap& bmp) {
  if (!active_jobs_.contains(job_id)) return;
  const FaviconDimensions dims = bmp.drawsNothing() ? FaviconDimensions{} : ComputeFaviconTargetSize(bmp.width(), bmp.height());
  if (!dims.valid) { TryNextCandidateOrFail(job_id); return; }
  if (dims.needs_resize) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, kPoolTraits, base::BindOnce(&ResizeFaviconBitmapForPush, bmp),
        base::BindOnce(&ZanFaviconFetcher::OnRemotePrepared, weak_factory_.GetWeakPtr(), job_id, std::move(icon_url)));
    return;
  }
  OnRemotePrepared(job_id, std::move(icon_url), bmp);
}
void ZanFaviconFetcher::OnRemotePrepared(uint64_t job_id, GURL icon_url, SkBitmap resized) {
  auto it = active_jobs_.find(job_id);
  if (it == active_jobs_.end()) return;
  if (resized.drawsNothing()) { TryNextCandidateOrFail(job_id); return; }
  RemoteJob* job = it->second.get();
  if (!profile_ || job->scope != scope_) { FinishRemoteJob(job_id, false); return; }
  if (PushFaviconBitmapIfChanged(job->scope, job->host_key, resized, 0, false) && on_icon_pushed_) on_icon_pushed_.Run();
  if (auto* svc = FaviconServiceFactory::GetForProfile(profile_, ServiceAccessType::EXPLICIT_ACCESS)) {
    const GURL persist = (icon_url.is_valid() && icon_url.SchemeIsHTTPOrHTTPS() && icon_url != job->page_url)
                             ? icon_url : job->origin_url.Resolve("/favicon.ico");
    svc->SetOnDemandFavicons(job->page_url, persist, favicon_base::IconType::kFavicon, gfx::Image::CreateFrom1xBitmap(resized), base::DoNothing());
  }
  FinishRemoteJob(job_id, true);
}
void ZanFaviconFetcher::FinishRemoteJob(uint64_t job_id, bool succeeded) {
  std::string retry_url;
  if (auto it = active_jobs_.find(job_id); it != active_jobs_.end()) {
    const std::string hk = it->second->host_key; active_jobs_.erase(it);
    if (succeeded) tracker_.MarkSucceeded(hk);
    else retry_url = tracker_.MarkFailed(hk, true, NowMs(), kFaviconRemoteFailCooldownMs);
  }
  PumpRemoteQueue();
  if (!retry_url.empty() && profile_ && !scope_.empty())
    if (const GURL u(retry_url); u.is_valid()) Request(profile_, scope_, u, true);
}

}  // namespace zan
