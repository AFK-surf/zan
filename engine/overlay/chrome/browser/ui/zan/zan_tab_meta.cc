#include "chrome/browser/ui/zan/zan_tab_meta.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/no_destructor.h"
#include "chrome/browser/resource_coordinator/lifecycle_unit_state.mojom.h"
#include "chrome/browser/resource_coordinator/tab_lifecycle_unit_external.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "components/blocked_content/popup_blocker_tab_helper.h"
#include "components/favicon/content/content_favicon_driver.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/image/image.h"
#include "url/gurl.h"

namespace zan {

namespace {

constexpr size_t kMaxCachedFaviconEntries = 512;

struct FaviconSourceGen {
  std::string cache_key;
  uint32_t gen_id = 0;
  std::string hash_hex;
};

struct FaviconPushCache {
  FaviconFifoMap pushed;
  std::unordered_map<uintptr_t, FaviconSourceGen> last_gen_by_source;
};

FaviconPushCache& GetFaviconPushCache() {
  static base::NoDestructor<FaviconPushCache> cache;
#if BUILDFLAG(IS_MAC)
  // A cache hit is valid only for the set of shells that received the icon.
  static unsigned recipients = 0;
  unsigned current = (ZanInvarLoader::Get()->is_loaded() ? 1u : 0u) |
                     (ZanInvarLoader::RemoteIfLoaded() ? 2u : 0u);
  if (recipients != current) {
    *cache = FaviconPushCache();
    recipients = current;
  }
#endif
  return *cache;
}

}  // namespace

void PopulateTabMeta(content::WebContents* wc, base::DictValue& entry) {
  if (!wc) {
    return;
  }
  auto& nav = wc->GetController();
  entry.Set("canGoBack", chrome::CanGoBack(wc));
  entry.Set("canGoForward", nav.CanGoForward());
  entry.Set("audible", wc->IsCurrentlyAudible());
  entry.Set("muted", wc->IsAudioMuted());
  entry.Set("inPip", wc->HasPictureInPictureVideo() ||
                         wc->HasPictureInPictureDocument());

  int zoom_percent = 100;
  if (auto* zoom_ctrl = zoom::ZoomController::FromWebContents(wc)) {
    zoom_percent = zoom_ctrl->GetZoomPercent();
  }
  entry.Set("zoomPercent", zoom_percent);

  entry.Set("discarded", IsTabDiscarded(wc));

  int blocked_popups = 0;
  if (auto* popup_helper =
          blocked_content::PopupBlockerTabHelper::FromWebContents(wc)) {
    blocked_popups = static_cast<int>(popup_helper->GetBlockedPopupsCount());
  }
  entry.Set("blockedPopupCount", blocked_popups);
}

bool IsFaviconHostCached(const std::string& scope,
                         const std::string& host_key) {
  const std::string cache_key = MakeScopedFaviconKey(scope, host_key);
  if (cache_key.empty()) {
    return false;
  }
  return GetFaviconPushCache().pushed.Contains(cache_key);
}

bool PushFaviconBitmapIfChanged(const std::string& scope,
                                const std::string& host_key,
                                const SkBitmap& bitmap,
                                uintptr_t source_key,
                                bool overwrite_existing) {
  const std::string cache_key = MakeScopedFaviconKey(scope, host_key);
  if (cache_key.empty() || bitmap.drawsNothing() || bitmap.width() <= 0 ||
      bitmap.height() <= 0 || bitmap.width() > 512 || bitmap.height() > 512) {
    return false;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
#if BUILDFLAG(IS_MAC)
  ZanInvarLoader* remote = ZanInvarLoader::RemoteIfLoaded();
#else
  ZanInvarLoader* remote = nullptr;
#endif
  if ((!loader->is_loaded() || !loader->put_site_icon()) &&
      (!remote || !remote->put_site_icon())) {
    return false;
  }

  auto& cache = GetFaviconPushCache();
  if (!overwrite_existing && cache.pushed.Contains(cache_key)) {
    return false;
  }

  const uint32_t gen_id = bitmap.getGenerationID();
  if (source_key != 0 && gen_id != 0) {
    if (auto it = cache.last_gen_by_source.find(source_key);
        it != cache.last_gen_by_source.end() &&
        it->second.cache_key == cache_key && it->second.gen_id == gen_id) {
      if (cache.pushed.Matches(cache_key, it->second.hash_hex)) {
        return false;
      }
    }
  }

  std::optional<std::vector<uint8_t>> png =
      gfx::PNGCodec::FastEncodeBGRASkBitmap(bitmap,
                                            /*discard_transparency=*/false);
  if (!png || png->empty()) {
    return false;
  }
  const std::string hash_hex =
      ComputeFaviconHash64Hex(std::span<const uint8_t>(*png));

  if (source_key != 0 && gen_id != 0) {
    if (cache.last_gen_by_source.size() >= kMaxCachedFaviconEntries &&
        !cache.last_gen_by_source.contains(source_key)) {
      cache.last_gen_by_source.clear();
    }
    cache.last_gen_by_source[source_key] =
        FaviconSourceGen{cache_key, gen_id, hash_hex};
  }

  if (!cache.pushed.RecordAndShouldPush(cache_key, hash_hex,
                                        overwrite_existing)) {
    return false;
  }
  for (auto* target : {loader, remote}) {
    if (!target || !target->is_loaded() || !target->put_site_icon())
      continue;
    target->put_site_icon()(cache_key.data(),
                          static_cast<uint32_t>(cache_key.size()),
                          hash_hex.data(),
                          static_cast<uint32_t>(hash_hex.size()), png->data(),
                          static_cast<uint32_t>(png->size()));
  }
  return true;
}

bool SyncFaviconForWebContents(content::WebContents* wc,
                               const std::string& scope) {
  if (!wc) {
    return false;
  }
  const GURL& url = wc->GetLastCommittedURL();
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return false;
  }
  const std::string host_key = NormalizeFaviconHostKey(url.spec());
  if (host_key.empty()) {
    return false;
  }
  auto* driver = favicon::ContentFaviconDriver::FromWebContents(wc);
  if (!driver || !driver->FaviconIsValid()) {
    return false;
  }
  const gfx::Image img = driver->GetFavicon();
  if (img.IsEmpty()) {
    return false;
  }
  return PushFaviconBitmapIfChanged(scope, host_key, img.AsBitmap(),
                                    reinterpret_cast<uintptr_t>(wc),
                                    /*overwrite_existing=*/true);
}

void ForgetFaviconSource(const content::WebContents* wc) {
  if (!wc) {
    return;
  }
  GetFaviconPushCache().last_gen_by_source.erase(
      reinterpret_cast<uintptr_t>(wc));
}

void ForgetFaviconScope(const std::string& scope) {
  if (scope.empty()) {
    return;
  }
  auto& cache = GetFaviconPushCache();
  const std::string prefix = scope + "\x1f";
  cache.pushed.ErasePrefix(prefix);
  for (auto it = cache.last_gen_by_source.begin();
       it != cache.last_gen_by_source.end();) {
    if (it->second.cache_key.starts_with(prefix)) {
      it = cache.last_gen_by_source.erase(it);
    } else {
      ++it;
    }
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
#if BUILDFLAG(IS_MAC)
  ZanInvarLoader* remote = ZanInvarLoader::RemoteIfLoaded();
#else
  ZanInvarLoader* remote = nullptr;
#endif
  for (auto* target : {loader, remote}) {
    if (!target || !target->is_loaded() || !target->put_site_icon())
      continue;
    const std::string clear_key = prefix + "*";
    target->put_site_icon()(clear_key.data(),
                            static_cast<uint32_t>(clear_key.size()), "", 0u,
                            nullptr, 0u);
  }
}

bool SetTabMuted(content::WebContents* wc, bool muted) {
  if (!wc) {
    return false;
  }
  wc->SetAudioMuted(muted);
  return true;
}

bool DuplicateTabAtIndex(BrowserWindowInterface* browser, int index) {
  if (!browser || index < 0 || !chrome::CanDuplicateTabAt(browser, index)) {
    return false;
  }
  return chrome::DuplicateTabAt(browser, index) != nullptr;
}

bool IsTabDiscarded(content::WebContents* wc) {
  if (!wc) {
    return false;
  }
  auto* lifecycle =
      resource_coordinator::TabLifecycleUnitExternal::FromWebContents(wc);
  return lifecycle &&
         lifecycle->GetTabState() == ::mojom::LifecycleUnitState::DISCARDED;
}

bool DiscardTabExternal(content::WebContents* wc) {
  if (!wc) {
    return false;
  }
  auto* lifecycle =
      resource_coordinator::TabLifecycleUnitExternal::FromWebContents(wc);
  if (!lifecycle) {
    return false;
  }
  if (lifecycle->GetTabState() == ::mojom::LifecycleUnitState::DISCARDED) {
    return true;
  }
  return lifecycle->DiscardTab(::mojom::LifecycleUnitDiscardReason::EXTERNAL);
}

}  // namespace zan
