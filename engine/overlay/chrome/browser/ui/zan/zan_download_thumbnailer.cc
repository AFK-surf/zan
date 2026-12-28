#include "chrome/browser/ui/zan/zan_download_thumbnailer.h"

#include <cstdint>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "chrome/browser/ui/zan/zan_download_thumbnail_platform.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"

namespace zan {

ZanDownloadThumbnailer::ZanDownloadThumbnailer(base::RepeatingClosure on_pushed)
    : on_pushed_(std::move(on_pushed)) {}

ZanDownloadThumbnailer::~ZanDownloadThumbnailer() { Reset(); }

void ZanDownloadThumbnailer::Sync(const std::string& scope,
                                  const std::string& window_id,
                                  const std::vector<ZanDownloadItemView>& items) {
  if (scope != scope_ || window_id != window_id_) {
    Reset();
    scope_ = scope;
    window_id_ = window_id;
  }
  if (scope_.empty()) return;

  std::unordered_set<uint32_t> eligible;
  eligible.reserve(items.size());
  for (const ZanDownloadItemView& it : items) {
    if (it.id != 0 && ShouldGenerateDownloadThumbnail(
                          it.state, it.file_externally_removed, it.full_path, it.filename)) {
      eligible.insert(it.id);
    }
  }
  for (uint32_t removed_id : cache_.PruneExcept(eligible)) {
    EvictFromInvar(scope_, window_id_, removed_id);
  }

  bool repushed_any = false;
  for (const ZanDownloadItemView& it : items) {
    if (!eligible.contains(it.id)) continue;
    const ZanDownloadThumbSignature sig{
        it.full_path, it.total_bytes > 0 ? it.total_bytes : it.received_bytes, it.updated_ms};
    const std::string raw_key = MakeDownloadThumbRawKey(window_id_, it.id);
    const bool in_ui = !cache_.HasThumb(it.id) || IsFaviconHostCached(scope_, raw_key);
    if (!in_ui) {
      if (const auto* cached = cache_.CachedPng(it.id, sig)) {
        if (PushEphemeralSiteIconPngIfChanged(
                scope_, raw_key, std::span<const uint8_t>(cached->data(), cached->size()), true)) {
          repushed_any = true;
        }
        continue;
      }
    }
    std::vector<uint32_t> evicted;
    const uint64_t gen = cache_.BeginRequest(it.id, sig, &evicted);
    for (uint32_t evicted_id : evicted) EvictFromInvar(scope_, window_id_, evicted_id);
    if (gen == 0) continue;

    GenerateDownloadThumbnailAsync(
        base::FilePath::FromUTF8Unsafe(it.full_path), kZanDownloadThumbPixelSize,
        base::BindOnce(&ZanDownloadThumbnailer::OnThumbnailReady,
                       weak_factory_.GetWeakPtr(), scope_, window_id_, it.id, gen));
  }
  if (repushed_any && on_pushed_) on_pushed_.Run();
}

std::vector<uint8_t> ZanDownloadThumbnailer::CopyCachedThumbnailPng(
    uint32_t id) const {
  if (const auto* cached = cache_.CachedPngById(id)) {
    return *cached;
  }
  return {};
}

void ZanDownloadThumbnailer::Reset() {
  weak_factory_.InvalidateWeakPtrs();
  const std::vector<uint32_t> evicted = cache_.Clear();
  if (!scope_.empty()) {
    for (uint32_t id : evicted) EvictFromInvar(scope_, window_id_, id);
  }
  scope_.clear();
  window_id_.clear();
}

void ZanDownloadThumbnailer::OnThumbnailReady(std::string scope,
                                              std::string window_id,
                                              uint32_t id,
                                              uint64_t generation,
                                              std::vector<uint8_t> png_bytes) {
  if (scope != scope_ || window_id != window_id_ || scope_.empty()) return;
  std::string hash_hex;
  if (IsValidDownloadThumbPng(png_bytes)) {
    hash_hex = ComputeFaviconHash64Hex(std::span<const uint8_t>(png_bytes.data(), png_bytes.size()));
  }
  std::vector<uint8_t> copy = hash_hex.empty() ? std::vector<uint8_t>() : png_bytes;
  bool should_evict_prev = false;
  if (!cache_.Complete(id, generation, hash_hex, &should_evict_prev, std::move(copy))) return;

  const std::string raw_key = MakeDownloadThumbRawKey(window_id_, id);
  if (!hash_hex.empty() && !raw_key.empty()) {
    if (PushEphemeralSiteIconPngIfChanged(
            scope_, raw_key, std::span<const uint8_t>(png_bytes.data(), png_bytes.size()), true) &&
        on_pushed_) {
      on_pushed_.Run();
    }
  } else if (should_evict_prev) {
    EvictFromInvar(scope_, window_id_, id);
    if (on_pushed_) on_pushed_.Run();
  }
}

void ZanDownloadThumbnailer::EvictFromInvar(const std::string& scope,
                                            const std::string& window_id,
                                            uint32_t id) {
  if (const std::string raw_key = MakeDownloadThumbRawKey(window_id, id); !raw_key.empty()) {
    EraseSiteIcon(scope, raw_key);
  }
}

}  // namespace zan
