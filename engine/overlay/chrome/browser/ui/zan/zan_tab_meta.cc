#include "chrome/browser/ui/zan/zan_tab_meta.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "chrome/browser/resource_coordinator/lifecycle_unit_state.mojom.h"
#include "chrome/browser/resource_coordinator/tab_lifecycle_unit_external.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/zan/zan_favicon_disk_cache.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_media_control_policy.h"
#include "components/favicon/content/content_favicon_driver.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/media_session.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/image_loader.h"
#include "extensions/common/extension.h"
#include "skia/ext/image_operations.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_rep.h"
#include "url/gurl.h"

namespace zan {

namespace {

constexpr size_t kMaxCachedFaviconEntries = 512;

struct FaviconSourceGen {
  std::string cache_key;
  uint32_t gen_id = 0;
  uint32_t target_px = 0;
  std::string hash_hex;
};

// Scans only already-materialized ImageSkiaRep entries to peek the best
// SkBitmap generation ID without triggering EnsureRepsForSupportedScales()
// or copying bitmaps. Returns 0 when `image` has no materialized Skia
// representation yet so callers fall through to ExtractBestFaviconBitmap().
uint32_t PeekMaterializedFaviconGenId(const gfx::Image& image) {
  if (image.IsEmpty() || !image.HasRepresentation(gfx::Image::kImageRepSkia)) {
    return 0;
  }
  const gfx::ImageSkia skia = image.AsImageSkia();
  if (skia.isNull()) {
    return 0;
  }
  uint32_t best_gen = 0;
  FaviconRepCandidate best_cand;
  for (const gfx::ImageSkiaRep& rep : skia.image_reps()) {
    if (rep.is_null()) continue;
    const SkBitmap& bmp = rep.GetBitmap();
    if (bmp.drawsNothing() || bmp.width() <= 0 || bmp.height() <= 0) continue;
    const FaviconRepCandidate cand{rep.scale(), bmp.width(), bmp.height()};
    if (best_gen == 0 || IsBetterFaviconRep(cand, best_cand)) {
      best_gen = bmp.getGenerationID();
      best_cand = cand;
    }
  }
  return best_gen;
}

struct FaviconPushCache {
  FaviconFifoMap pushed;
  std::unordered_map<uintptr_t, FaviconSourceGen> last_gen_by_source;
  ExtensionIconFlightTracker ext_flights;
};

FaviconPushCache& GetFaviconPushCache() {
  static base::NoDestructor<FaviconPushCache> cache;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  static bool had_remote = false;
  const bool has_remote = ZanInvarLoader::RemoteIfLoaded() != nullptr;
  if (had_remote != has_remote) {
    cache->pushed = FaviconFifoMap();
    cache->last_gen_by_source.clear();
    cache->ext_flights.InvalidateAll();
    had_remote = has_remote;
  }
#endif
  return *cache;
}

struct ResolvedWebContentsFaviconTarget {
  std::string host_key;
  gfx::Image favicon;
  bool is_extension = false;
  bool ready = false;
};

ResolvedWebContentsFaviconTarget ResolveWebContentsFaviconTarget(
    content::WebContents* wc,
    bool fetch_favicon = true) {
  ResolvedWebContentsFaviconTarget out;
  if (!wc) return out;
  auto* driver = favicon::ContentFaviconDriver::FromWebContents(wc);
  GURL url = wc->GetLastCommittedURL();
  if (!url.is_valid() || url.is_empty()) {
    if (const GURL& vis = wc->GetVisibleURL();
        vis.is_valid() &&
        ((driver && driver->FaviconIsValid()) ||
         vis.SchemeIs("chrome-extension"))) {
      url = vis;
    }
  }
  if (!url.is_valid() ||
      (!url.SchemeIsHTTPOrHTTPS() && !url.SchemeIs("chrome-extension") &&
       !url.SchemeIs("chrome"))) {
    return out;
  }
  out.host_key = NormalizeFaviconHostKey(url.spec());
  if (out.host_key.empty()) return out;
  out.is_extension = url.SchemeIs("chrome-extension");
  if (fetch_favicon && driver && driver->FaviconIsValid()) {
    out.favicon = driver->GetFavicon();
  }
  out.ready = !out.favicon.IsEmpty() || out.is_extension;
  return out;
}

bool SyncResolvedFaviconTarget(content::WebContents* wc,
                               const ResolvedWebContentsFaviconTarget& target,
                               const std::string& scope,
                               base::OnceClosure on_async_pushed) {
  if (!wc || target.host_key.empty()) return false;
  if (!target.favicon.IsEmpty()) {
    const uintptr_t source_key = reinterpret_cast<uintptr_t>(wc);
    const std::string cache_key = MakeScopedFaviconKey(scope, target.host_key);
    if (!cache_key.empty()) {
      auto& cache = GetFaviconPushCache();
      if (auto it = cache.last_gen_by_source.find(source_key);
          it != cache.last_gen_by_source.end() &&
          it->second.cache_key == cache_key && it->second.gen_id != 0 &&
          cache.pushed.Matches(cache_key, it->second.hash_hex)) {
        const uint32_t gen_id = PeekMaterializedFaviconGenId(target.favicon);
        if (gen_id != 0 && gen_id == it->second.gen_id &&
            !ZanFaviconDiskCache::GetInstance()->NeedsWrite(
                scope, target.host_key, it->second.hash_hex,
                it->second.target_px,
                /*overwrite_existing=*/true)) {
          return false;
        }
      }
    }
    return PushFaviconBitmapIfChanged(
        scope, target.host_key, ExtractBestFaviconBitmap(target.favicon),
        source_key, true);
  }
  if (target.is_extension) {
    RequestExtensionFaviconAsync(wc->GetBrowserContext(), scope,
                                 target.host_key, std::move(on_async_pushed));
  }
  return false;
}

}  // namespace

void PopulateTabMeta(content::WebContents* wc, base::DictValue& entry) {
  if (!wc) {
    return;
  }
  entry.Set("canGoBack", chrome::CanGoBack(wc));
  entry.Set("canGoForward", chrome::CanGoForward(wc));
  entry.Set("audible", wc->IsCurrentlyAudible());
  entry.Set("muted", wc->IsAudioMuted());
  const MediaControlSnapshot media_ctrl = [&]() {
    MediaSessionRawState raw;
    raw.is_discarded = IsTabDiscarded(wc);
    if (!raw.is_discarded) {
      if (auto* session = content::MediaSession::GetIfExists(wc)) {
        if (auto info = session->GetMediaSessionInfoSync()) {
          raw.has_session = true;
          raw.is_controllable = info->is_controllable;
          raw.is_inactive =
              info->state ==
              media_session::mojom::MediaSessionInfo::SessionState::kInactive;
          raw.playback_playing =
              info->playback_state ==
              media_session::mojom::MediaPlaybackState::kPlaying;
        }
      }
    }
    return ComputeTabMediaControl(raw);
  }();
  entry.Set("canPlayPause", media_ctrl.can_play_pause);
  entry.Set("isPlaying", media_ctrl.is_playing);

  int zoom_percent = 100;
  if (auto* zoom_ctrl = zoom::ZoomController::FromWebContents(wc)) {
    zoom_percent = zoom_ctrl->GetZoomPercent();
  }
  entry.Set("zoomPercent", zoom_percent);

  entry.Set("discarded", IsTabDiscarded(wc));
}

bool IsFaviconHostCached(const std::string& scope,
                         const std::string& host_key) {
  const std::string cache_key = MakeScopedFaviconKey(scope, host_key);
  if (cache_key.empty()) {
    return false;
  }
  return GetFaviconPushCache().pushed.Contains(cache_key);
}

SkBitmap ExtractBestFaviconBitmap(const gfx::Image& image) {
  if (image.IsEmpty()) return SkBitmap();
  const gfx::ImageSkia skia = image.AsImageSkia();
  if (!skia.isNull()) {
    // Chromium's FaviconHandler returns a kImageRepPNG-backed gfx::Image whose
    // ImageSkia wraps a lazy PNGImageSource with an empty image_reps() list
    // until materialized. EnsureRepsForSupportedScales() decodes each supported
    // scale (1x, 2x) without upscaling 1x-only PNGs.
    skia.EnsureRepsForSupportedScales();
    SkBitmap best;
    FaviconRepCandidate best_cand;
    for (const gfx::ImageSkiaRep& rep : skia.image_reps()) {
      if (rep.is_null()) continue;
      const SkBitmap& bmp = rep.GetBitmap();
      if (bmp.drawsNothing() || bmp.width() <= 0 || bmp.height() <= 0) continue;
      const FaviconRepCandidate cand{rep.scale(), bmp.width(), bmp.height()};
      if (best.drawsNothing() || IsBetterFaviconRep(cand, best_cand)) {
        best = bmp;
        best_cand = cand;
      }
    }
    if (!best.drawsNothing()) return best;
  }
  return image.AsBitmap();
}

SkBitmap ResizeFaviconBitmapForPush(const SkBitmap& bitmap) {
  if (bitmap.drawsNothing()) return SkBitmap();
  const FaviconDimensions d = ComputeFaviconTargetSize(bitmap.width(), bitmap.height());
  return !d.valid ? SkBitmap() : (d.needs_resize ? skia::ImageOperations::Resize(bitmap, skia::ImageOperations::RESIZE_LANCZOS3, d.width, d.height) : bitmap);
}

void RequestExtensionFaviconAsync(content::BrowserContext* ctx, const std::string& scope,
                                  const std::string& host_key, base::OnceClosure on_async_pushed) {
  if (!ctx || !host_key.starts_with("chrome-extension:") || IsFaviconHostCached(scope, host_key)) return;
  auto* registry = extensions::ExtensionRegistry::Get(ctx);
  const auto* ext = registry ? registry->enabled_extensions().GetByID(host_key.substr(17)) : nullptr;
  auto* loader = ext ? extensions::ImageLoader::Get(ctx) : nullptr;
  if (!loader) return;
  const uint64_t gen = GetFaviconPushCache().ext_flights.TryBegin(scope, host_key);
  if (gen == 0) return;
  loader->LoadImageAtEveryScaleFactorAsync(
      ext, gfx::Size(32, 32),
      base::BindOnce([](std::string sc, std::string hk, uint64_t req_gen, base::OnceClosure on_pushed, const gfx::Image& img) {
        if (!GetFaviconPushCache().ext_flights.Complete(sc, hk, req_gen)) return;
        if (!img.IsEmpty() && PushFaviconBitmapIfChanged(sc, hk, ExtractBestFaviconBitmap(img), 0, false) && on_pushed)
          std::move(on_pushed).Run();
      }, scope, host_key, gen, std::move(on_async_pushed)));
}

bool PushFaviconBitmapIfChanged(const std::string& scope,
                                const std::string& host_key,
                                const SkBitmap& bitmap,
                                uintptr_t source_key,
                                bool overwrite_existing,
                                bool allow_resolution_downgrade,
                                bool persist_to_disk) {
  const std::string cache_key = MakeScopedFaviconKey(scope, host_key);
  const FaviconDimensions dims =
      bitmap.drawsNothing() ? FaviconDimensions{}
                            : ComputeFaviconTargetSize(bitmap.width(), bitmap.height());
  if (cache_key.empty() || !dims.valid) return false;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  ZanInvarLoader* target = ZanInvarLoader::RemoteIfLoaded();
#else
  ZanInvarLoader* target = ZanInvarLoader::Get();
#endif
  if (!target || !target->is_loaded() || !target->put_site_icon()) {
    return false;
  }

  auto& cache = GetFaviconPushCache();
  const uint32_t target_px =
      static_cast<uint32_t>(dims.width) * static_cast<uint32_t>(dims.height);
  const uint32_t existing_px = cache.pushed.PixelArea(cache_key);
  if (!allow_resolution_downgrade && existing_px > 0 && target_px < existing_px) {
    return false;
  }
  if (!overwrite_existing && cache.pushed.Contains(cache_key) &&
      target_px <= existing_px &&
      (!persist_to_disk ||
       !ZanFaviconDiskCache::GetInstance()->NeedsWrite(
           scope, host_key, cache.pushed.HashFor(cache_key), target_px,
           /*overwrite_existing=*/false))) {
    return false;
  }

  const uint32_t gen_id = bitmap.getGenerationID();
  if (source_key != 0 && gen_id != 0) {
    if (auto it = cache.last_gen_by_source.find(source_key);
        it != cache.last_gen_by_source.end() &&
        it->second.cache_key == cache_key && it->second.gen_id == gen_id &&
        cache.pushed.Matches(cache_key, it->second.hash_hex) &&
        (!persist_to_disk ||
         !ZanFaviconDiskCache::GetInstance()->NeedsWrite(
             scope, host_key, it->second.hash_hex, target_px,
             overwrite_existing))) {
      return false;
    }
  }

  SkBitmap src = dims.needs_resize
                     ? skia::ImageOperations::Resize(bitmap, skia::ImageOperations::RESIZE_LANCZOS3, dims.width, dims.height)
                     : bitmap;
  if (src.drawsNothing()) return false;
  std::optional<std::vector<uint8_t>> png =
      gfx::PNGCodec::FastEncodeBGRASkBitmap(src, /*discard_transparency=*/false);
  if (!png || png->empty() || png->size() > kMaxFaviconPushPngBytes) return false;
  const std::string hash_hex = ComputeFaviconHash64Hex(std::span<const uint8_t>(*png));

  if (source_key != 0 && gen_id != 0) {
    if (cache.last_gen_by_source.size() >= kMaxCachedFaviconEntries &&
        !cache.last_gen_by_source.contains(source_key)) {
      cache.last_gen_by_source.clear();
    }
    cache.last_gen_by_source[source_key] =
        FaviconSourceGen{cache_key, gen_id, target_px, hash_hex};
  }
  if (!cache.pushed.RecordAndShouldPush(cache_key, hash_hex, overwrite_existing,
                                        target_px,
                                        allow_resolution_downgrade)) {
    if (persist_to_disk && cache.pushed.Matches(cache_key, hash_hex)) {
      ZanFaviconDiskCache::GetInstance()->WriteAsyncIfChanged(
          scope, host_key, hash_hex, std::move(*png), overwrite_existing);
    }
    return false;
  }
  target->put_site_icon()(cache_key.data(), static_cast<uint32_t>(cache_key.size()),
                          hash_hex.data(), static_cast<uint32_t>(hash_hex.size()),
                          png->data(), static_cast<uint32_t>(png->size()));
  if (persist_to_disk) {
    ZanFaviconDiskCache::GetInstance()->WriteAsyncIfChanged(
        scope, host_key, hash_hex, std::move(*png), overwrite_existing);
  }
  return true;
}

bool PushPreEncodedFaviconPngIfChanged(const std::string& scope,
                                       const std::string& host_key,
                                       std::span<const uint8_t> png_bytes,
                                       bool overwrite_existing,
                                       bool persist_to_disk) {
  const std::string cache_key = MakeScopedFaviconKey(scope, host_key);
  const CachedFaviconPngInfo info = InspectCachedFaviconPng(png_bytes);
  if (cache_key.empty() || !info.valid) {
    return false;
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  ZanInvarLoader* target = ZanInvarLoader::RemoteIfLoaded();
#else
  ZanInvarLoader* target = ZanInvarLoader::Get();
#endif
  if (!target || !target->is_loaded() || !target->put_site_icon()) {
    return false;
  }

  auto& cache = GetFaviconPushCache();
  const uint32_t target_px = info.pixel_area();
  const uint32_t existing_px = cache.pushed.PixelArea(cache_key);
  if (existing_px > 0 && target_px < existing_px) {
    return false;
  }
  if (!overwrite_existing && cache.pushed.Contains(cache_key) &&
      target_px <= existing_px &&
      (!persist_to_disk ||
       !ZanFaviconDiskCache::GetInstance()->NeedsWrite(
           scope, host_key, cache.pushed.HashFor(cache_key), target_px,
           /*overwrite_existing=*/false))) {
    return false;
  }
  const std::string hash_hex = ComputeFaviconHash64Hex(png_bytes);
  if (!cache.pushed.RecordAndShouldPush(cache_key, hash_hex, overwrite_existing,
                                        target_px)) {
    if (persist_to_disk && cache.pushed.Matches(cache_key, hash_hex)) {
      ZanFaviconDiskCache::GetInstance()->WriteAsyncIfChanged(
          scope, host_key, hash_hex,
          std::vector<uint8_t>(png_bytes.begin(), png_bytes.end()),
          overwrite_existing);
    }
    return false;
  }
  target->put_site_icon()(cache_key.data(),
                          static_cast<uint32_t>(cache_key.size()),
                          hash_hex.data(),
                          static_cast<uint32_t>(hash_hex.size()),
                          png_bytes.data(),
                          static_cast<uint32_t>(png_bytes.size()));
  if (persist_to_disk) {
    ZanFaviconDiskCache::GetInstance()->WriteAsyncIfChanged(
        scope, host_key, hash_hex,
        std::vector<uint8_t>(png_bytes.begin(), png_bytes.end()),
        overwrite_existing);
  }
  return true;
}

bool PushEphemeralSiteIconPngIfChanged(const std::string& scope,
                                       const std::string& raw_key,
                                       std::span<const uint8_t> png_bytes,
                                       bool overwrite_existing) {
  const std::string cache_key = MakeScopedFaviconKey(scope, raw_key);
  if (cache_key.empty() || png_bytes.size() < 8u ||
      png_bytes.size() > kMaxFaviconPushPngBytes) {
    return false;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  ZanInvarLoader* remote = ZanInvarLoader::RemoteIfLoaded();
#else
  ZanInvarLoader* remote = nullptr;
#endif
  if ((!loader->is_loaded() || !loader->put_site_icon()) &&
      (!remote || !remote->put_site_icon())) {
    return false;
  }
  auto& cache = GetFaviconPushCache();
  const std::string hash_hex = ComputeFaviconHash64Hex(png_bytes);
  if (!cache.pushed.RecordAndShouldPush(cache_key, hash_hex, overwrite_existing,
                                        /*pixel_area=*/0u)) {
    return false;
  }
  for (auto* target : {loader, remote}) {
    if (!target || !target->is_loaded() || !target->put_site_icon()) {
      continue;
    }
    target->put_site_icon()(cache_key.data(),
                            static_cast<uint32_t>(cache_key.size()),
                            hash_hex.data(),
                            static_cast<uint32_t>(hash_hex.size()),
                            png_bytes.data(),
                            static_cast<uint32_t>(png_bytes.size()));
  }
  return true;
}

void EraseSiteIcon(const std::string& scope, const std::string& raw_key) {
  const std::string cache_key = MakeScopedFaviconKey(scope, raw_key);
  if (cache_key.empty()) {
    return;
  }
  GetFaviconPushCache().pushed.Erase(cache_key);
  ZanInvarLoader* loader = ZanInvarLoader::Get();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  ZanInvarLoader* remote = ZanInvarLoader::RemoteIfLoaded();
#else
  ZanInvarLoader* remote = nullptr;
#endif
  for (auto* target : {loader, remote}) {
    if (!target || !target->is_loaded() || !target->put_site_icon()) {
      continue;
    }
    target->put_site_icon()(cache_key.data(),
                            static_cast<uint32_t>(cache_key.size()), "", 0u,
                            nullptr, 0u);
  }
}

bool SyncFaviconForWebContents(content::WebContents* wc,
                               const std::string& scope,
                               base::OnceClosure on_async_pushed) {
  return SyncResolvedFaviconTarget(wc, ResolveWebContentsFaviconTarget(wc),
                                   scope, std::move(on_async_pushed));
}

size_t SyncDeferredFaviconsForWebContents(
    std::span<content::WebContents* const> tabs,
    content::WebContents* active_wc,
    const std::string& scope,
    base::RepeatingClosure on_async_pushed) {
  if (tabs.empty()) return 0;
  std::string active_cached_host;
  if (active_wc) {
    const auto active_target =
        ResolveWebContentsFaviconTarget(active_wc, /*fetch_favicon=*/false);
    if (!active_target.host_key.empty() &&
        IsFaviconHostCached(scope, active_target.host_key)) {
      active_cached_host = active_target.host_key;
    }
  }
  std::vector<ResolvedWebContentsFaviconTarget> targets;
  targets.reserve(tabs.size());
  for (content::WebContents* wc : tabs) {
    targets.push_back(ResolveWebContentsFaviconTarget(wc));
  }
  std::vector<DeferredFaviconSyncCandidate> candidates;
  candidates.reserve(targets.size());
  for (const auto& target : targets) {
    candidates.push_back(DeferredFaviconSyncCandidate{
        .host_key = target.host_key,
        .ready = target.ready,
        .is_active_host_cached =
            !active_cached_host.empty() &&
            target.host_key == active_cached_host,
    });
  }
  const std::vector<size_t> selected =
      SelectDeferredFaviconSyncIndices(candidates);
  for (size_t idx : selected) {
    SyncResolvedFaviconTarget(tabs[idx], targets[idx], scope,
                              base::OnceClosure(on_async_pushed));
  }
  return selected.size();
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
  cache.ext_flights.InvalidateScope(scope);
  ZanFaviconDiskCache::GetInstance()->DeleteScopeAsync(scope);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  ZanInvarLoader* target = ZanInvarLoader::RemoteIfLoaded();
#else
  ZanInvarLoader* target = ZanInvarLoader::Get();
#endif
  if (target && target->is_loaded() && target->put_site_icon()) {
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

bool SetTabMediaPlaying(content::WebContents* wc,
                        std::optional<bool> playing) {
  if (!wc || IsTabDiscarded(wc)) {
    return false;
  }
  auto* session = content::MediaSession::GetIfExists(wc);
  if (!session) {
    return false;
  }
  auto info = session->GetMediaSessionInfoSync();
  if (!info) {
    return false;
  }
  MediaSessionRawState raw;
  raw.has_session = true;
  raw.is_controllable = info->is_controllable;
  raw.is_inactive =
      info->state ==
      media_session::mojom::MediaSessionInfo::SessionState::kInactive;
  raw.playback_playing =
      info->playback_state ==
      media_session::mojom::MediaPlaybackState::kPlaying;
  const MediaControlSnapshot snap = ComputeTabMediaControl(raw);
  const MediaControlAction action = DecideMediaToggleAction(snap, playing);
  if (action == MediaControlAction::kPause) {
    session->Suspend(content::MediaSession::SuspendType::kUI);
    return true;
  }
  if (action == MediaControlAction::kPlay) {
    session->Resume(content::MediaSession::SuspendType::kUI);
    return true;
  }
  return false;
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
