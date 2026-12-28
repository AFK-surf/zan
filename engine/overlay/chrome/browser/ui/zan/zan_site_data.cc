#include "chrome/browser/ui/zan/zan_window_bridge.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "base/barrier_callback.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/browsing_data_filter_builder.h"
#include "content/public/browser/browsing_data_remover.h"
#include "content/public/browser/dom_storage_context.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/storage_usage_info.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "net/cookies/canonical_cookie.h"
#include "net/cookies/cookie_options.h"
#include "net/cookies/cookie_partition_key_collection.h"
#include "services/network/public/mojom/clear_data_filter.mojom.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "url/origin.h"

namespace zan {
namespace {

using Filter = content::BrowsingDataFilterBuilder;
using Remover = content::BrowsingDataRemover;

// One observer per request. M160 also completes outstanding observers with
// failed types on BrowserContext shutdown. Unregister before calling out.
class SiteRemoval final : public Remover::Observer {
 public:
  explicit SiteRemoval(base::OnceCallback<void(bool)> done)
      : done_(std::move(done)) {}

  void Start(Remover* remover, std::unique_ptr<Filter> filter) {
    observation_.Observe(remover);
    remover->RemoveWithFilterAndReply(base::Time(), base::Time::Max(),
                                      Remover::DATA_TYPE_DOM_STORAGE,
                                      Remover::ORIGIN_TYPE_UNPROTECTED_WEB |
                                          Remover::ORIGIN_TYPE_PROTECTED_WEB,
                                      std::move(filter), this);
  }

 private:
  void OnBrowsingDataRemoverDone(uint64_t failed_types) override {
    observation_.Reset();
    auto done = std::move(done_);
    delete this;
    std::move(done).Run(failed_types == 0);
  }

  base::ScopedObservation<Remover, Remover::Observer> observation_{this};
  base::OnceCallback<void(bool)> done_;
};

void OnSiteCookies(base::WeakPtr<content::WebContents> wc,
                   base::RepeatingCallback<bool()> still_active,
                   blink::StorageKey key,
                   bool clear,
                   SiteReply reply,
                   const net::CookieAccessResultList& included,
                   const net::CookieAccessResultList& excluded) {
  if (!wc || !still_active.Run() || !IsCurrentSiteDocument(wc.get()) ||
      wc->GetPrimaryMainFrame()->GetStorageKey() != key) {
    std::move(reply).Run(base::Value());
    return;
  }
  auto* partition = wc->GetPrimaryMainFrame()->GetStoragePartition();
  const auto& origin = key.origin();
  const auto partition_key = key.ToCookiePartitionKey();
  std::vector<const net::CanonicalCookie*> matches;
  for (const auto* list : {&included, &excluded}) {
    for (const auto& entry : *list) {
      const auto& cookie = entry.cookie;
      if (MatchesSiteCookie(origin.host(), cookie.Domain(),
                            !cookie.PartitionKey() ||
                                cookie.PartitionKey() == partition_key)) {
        matches.push_back(&cookie);
      }
    }
  }
  if (!clear) {
    auto [success, dropped] = base::SplitOnceCallback(std::move(reply));
    auto usage = base::BindOnce(
        [](SiteReply done, blink::StorageKey target, int count,
           const std::vector<content::StorageUsageInfo>& entries) {
          const bool stored = std::ranges::any_of(
              entries, [&](const auto& e) { return e.storage_key == target; });
          base::DictValue result;
          result.Set("ok", true);
          result.Set("origin", target.origin().Serialize());
          result.Set("host", target.origin().host());
          result.Set("cookieCount", count);
          result.Set("hasSiteData", count > 0 || stored);
          std::move(done).Run(base::Value(std::move(result)));
        },
        std::move(success), key, static_cast<int>(matches.size()));
    partition->GetDOMStorageContext()->GetLocalStorageUsage(
        mojo::WrapCallbackWithDropHandler(
            std::move(usage),
            base::BindOnce(std::move(dropped), base::Value())));
    return;
  }

  // AddOrigin cannot filter DATA_TYPE_COOKIES (DCHECK in M160). Do not use
  // registrable domains, which would also delete cookies of sibling sites.
  auto filter = Filter::Create(Filter::Mode::kDelete);
  filter->AddOrigin(origin);
  filter->SetStorageKey(key);
  filter->SetStoragePartitionConfig(partition->GetConfig());
  auto finished = base::BarrierCallback<bool>(
      matches.size() + 2,
      base::BindOnce(
          [](SiteReply done, std::vector<bool> results) {
            const bool ok = std::ranges::find(results, false) == results.end();
            std::move(done).Run(ok ? base::Value(true) : base::Value());
          },
          std::move(reply)));
  auto* manager = partition->GetCookieManagerForBrowserProcess();
  for (const auto* cookie : matches) {
    manager->DeleteCanonicalCookie(
        *cookie, mojo::WrapCallbackWithDefaultInvokeIfNotRun(
                     base::OnceCallback<void(bool)>(finished), false));
  }
  // Chrome's DATA_TYPE_CACHE also clears the entire profile's negative
  // favicon cache, even for a filtered removal. Only evict this origin's
  // HTTP cache here. CacheStorage is already covered by DATA_TYPE_DOM_STORAGE.
  partition->GetNetworkContext()->ClearHttpCache(
      base::Time(), base::Time::Max(), filter->BuildNetworkServiceFilter(),
      mojo::WrapCallbackWithDropHandler(base::BindOnce(finished, true),
                                        base::BindOnce(finished, false)));
  auto* removal = new SiteRemoval(finished);
  removal->Start(wc->GetBrowserContext()->GetBrowsingDataRemover(),
                 std::move(filter));
}

}  // namespace

void RequestSiteData(content::WebContents* wc,
                     std::optional<std::string> clear_origin,
                     base::RepeatingCallback<bool()> still_active,
                     SiteReply reply) {
  if (!IsCurrentSiteDocument(wc)) {
    std::move(reply).Run(base::Value());
    return;
  }
  auto* frame = wc->GetPrimaryMainFrame();
  const auto& key = frame->GetStorageKey();
  if (!key.IsFirstPartyContext() ||
      key.origin() != frame->GetLastCommittedOrigin() ||
      (clear_origin &&
       !MatchesSiteDataOrigin(key.origin().Serialize(), *clear_origin))) {
    std::move(reply).Run(base::Value());
    return;
  }
  // Include HttpOnly and other paths without touching last-access times.
  auto options = net::CookieOptions::MakeAllInclusive();
  options.set_return_excluded_cookies();
  auto [success, dropped] = base::SplitOnceCallback(std::move(reply));
  auto* manager =
      frame->GetStoragePartition()->GetCookieManagerForBrowserProcess();
  manager->GetCookieList(
      key.origin().GetURL(), options,
      net::CookiePartitionKeyCollection(key.ToCookiePartitionKey()),
      mojo::WrapCallbackWithDropHandler(
          base::BindOnce(&OnSiteCookies, wc->GetWeakPtr(),
                         std::move(still_active), key, clear_origin.has_value(),
                         std::move(success)),
          base::BindOnce(std::move(dropped), base::Value())));
}

}  // namespace zan
