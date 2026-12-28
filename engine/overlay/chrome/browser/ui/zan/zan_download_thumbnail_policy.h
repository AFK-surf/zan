#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAIL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAIL_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <list>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_download_policy.h"

namespace zan {

inline constexpr int kZanDownloadThumbPixelSize = 80;
// Request box sizes large enough that wide/tall aspect ratios keep short edge
// >= 80px before center-cropping (512px on macOS QuickLook covers up to 6.4:1).
inline constexpr int kZanDownloadThumbRequestSize = 256;
inline constexpr int kZanDownloadThumbMacRequestSize = 512;
inline constexpr size_t kZanDownloadThumbMaxCacheEntries = 24;
inline constexpr size_t kZanDownloadThumbMaxPngBytes = 128u * 1024u;
inline constexpr int kZanDownloadThumbMaxSourceDim = 4096;
inline constexpr uint64_t kZanDownloadThumbMaxFileBytes = 2ull * 1024ull * 1024ull * 1024ull;
inline constexpr size_t kZanDownloadThumbMaxBlockedEntries = 64;

// Window-scoped, collision-free raw icon key (`zan-dl:<window_id>:<id>`).
inline std::string MakeDownloadThumbRawKey(std::string_view window_id, uint32_t id) {
  if (id == 0) return {};
  std::string out = "zan-dl:";
  if (window_id.empty()) {
    out.push_back('0');
  } else {
    for (char ch : window_id) {
      const auto c = static_cast<unsigned char>(ch);
      out.push_back((ch == ':' || ch == '\x1f' || c <= 0x20u || c >= 0x7Fu) ? '_' : ch);
    }
  }
  out.push_back(':');
  out.append(std::to_string(id));
  return out;
}

inline std::string ExtractDownloadThumbExtensionLower(std::string_view name) {
  if (const size_t slash = name.find_last_of("/\\"); slash != std::string_view::npos) {
    name.remove_prefix(slash + 1);
  }
  const size_t dot = name.rfind('.');
  if (dot == std::string_view::npos || dot == 0 || dot + 1 >= name.size()) return {};
  const std::string_view raw_ext = name.substr(dot + 1);
  if (raw_ext.size() > 8) return {};
  std::string out;
  out.reserve(raw_ext.size());
  for (char ch : raw_ext) {
    const auto c = static_cast<unsigned char>(ch);
    if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c + 32));
    else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
    else return {};
  }
  return out;
}

// Strict allowlist: common images, videos, and PDF only.
inline bool IsPreviewableDownloadExtension(std::string_view e) {
  if (e.empty()) return false;
  return e == "png" || e == "jpg" || e == "jpeg" || e == "gif" || e == "webp" ||
         e == "heic" || e == "heif" || e == "bmp" || e == "tiff" || e == "tif" ||
         e == "avif" || e == "mp4" || e == "mov" || e == "m4v" || e == "mkv" ||
         e == "webm" || e == "avi" || e == "wmv" || e == "pdf";
}

inline bool ShouldGenerateDownloadThumbnail(ZanDownloadState state,
                                            bool file_externally_removed,
                                            std::string_view full_path,
                                            std::string_view filename) {
  if (state != ZanDownloadState::kComplete || file_externally_removed || full_path.empty()) return false;
  std::string ext = ExtractDownloadThumbExtensionLower(filename);
  if (ext.empty()) ext = ExtractDownloadThumbExtensionLower(full_path);
  return IsPreviewableDownloadExtension(ext);
}

inline bool IsValidDownloadThumbPng(std::span<const uint8_t> b) {
  if (b.size() < 8u || b.size() > kZanDownloadThumbMaxPngBytes) return false;
  return b[0] == 0x89u && b[1] == 0x50u && b[2] == 0x4Eu && b[3] == 0x47u &&
         b[4] == 0x0Du && b[5] == 0x0Au && b[6] == 0x1Au && b[7] == 0x0Au;
}

struct ZanDownloadThumbCropPlan {
  int crop_x = 0, crop_y = 0, crop_side = 0, out_side = 0;
  bool valid = false, needs_crop = false, needs_resize = false;
};

// Center-crops `(src_w, src_h)` to a `min(src_w, src_h)` square, then downscales
// to `target_px x target_px` (never upscales inputs smaller than `target_px`).
inline ZanDownloadThumbCropPlan ComputeDownloadThumbSquareCrop(
    int src_w, int src_h, int target_px = kZanDownloadThumbPixelSize) {
  ZanDownloadThumbCropPlan out;
  if (src_w <= 0 || src_h <= 0 || target_px <= 0 ||
      src_w > kZanDownloadThumbMaxSourceDim || src_h > kZanDownloadThumbMaxSourceDim) {
    return out;
  }
  const int side = src_w < src_h ? src_w : src_h;
  out.crop_side = side;
  out.crop_x = (src_w - side) / 2;
  out.crop_y = (src_h - side) / 2;
  out.out_side = side > target_px ? target_px : side;
  out.valid = true;
  out.needs_crop = (src_w != side || src_h != side);
  out.needs_resize = (out.out_side != side);
  return out;
}

// 64-bit FNV-1a hex token for Windows Shell crash-loop sentinel tracking.
inline std::string MakeDownloadThumbCrashToken(std::string_view path_utf8,
                                               uint64_t size_bytes,
                                               uint64_t mtime_ticks) {
  if (path_utf8.empty()) return {};
  uint64_t h = 0xCBF29CE484222325ull;
  auto mix = [&](uint8_t b) { h ^= static_cast<uint64_t>(b); h *= 0x100000001B3ull; };
  for (char ch : path_utf8) mix(static_cast<uint8_t>(ch));
  mix(0x1Fu);
  for (int i = 0; i < 8; ++i) mix(static_cast<uint8_t>((size_bytes >> (i * 8)) & 0xFFu));
  for (int i = 0; i < 8; ++i) mix(static_cast<uint8_t>((mtime_ticks >> (i * 8)) & 0xFFu));
  std::string out(16, '0');
  for (int i = 15; i >= 0; --i) {
    const uint8_t n = static_cast<uint8_t>(h & 0xFu);
    out[static_cast<size_t>(i)] = static_cast<char>(n < 10u ? ('0' + n) : ('a' + (n - 10u)));
    h >>= 4;
  }
  return out;
}

// Tracks files that left a stale in-flight crash marker across abrupt exits so
// in-process Windows Shell handlers never crash-loop on startup.
class ZanDownloadThumbCrashGuard {
 public:
  void LoadBlocklistText(std::string_view text) {
    for (size_t pos = 0; pos < text.size() && blocked_.size() < kZanDownloadThumbMaxBlockedEntries;) {
      size_t end = text.find('\n', pos);
      if (end == std::string_view::npos) end = text.size();
      AddToken(text.substr(pos, end - pos));
      pos = end + 1;
    }
  }
  bool PromoteStaleInflight(std::string_view stale) { return AddToken(stale); }
  bool IsBlocked(const std::string& token) const { return !token.empty() && blocked_.contains(token); }
  std::string SerializeBlocklist() const {
    std::string out;
    for (const std::string& t : order_) { out.append(t); out.push_back('\n'); }
    return out;
  }
  size_t size() const { return blocked_.size(); }

 private:
  bool AddToken(std::string_view raw) {
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n' || raw.back() == ' ')) raw.remove_suffix(1);
    while (!raw.empty() && raw.front() == ' ') raw.remove_prefix(1);
    if (raw.empty() || raw.size() > 64) return false;
    std::string tok(raw);
    if (blocked_.contains(tok)) return false;
    if (blocked_.size() >= kZanDownloadThumbMaxBlockedEntries && !order_.empty()) {
      blocked_.erase(order_.front());
      order_.pop_front();
    }
    order_.push_back(tok);
    blocked_.insert(std::move(tok));
    return true;
  }
  std::list<std::string> order_;
  std::unordered_set<std::string> blocked_;
};

struct ZanDownloadThumbSignature {
  std::string path;
  int64_t size_bytes = 0;
  int64_t updated_ms = 0;
  bool operator==(const ZanDownloadThumbSignature&) const = default;
};

// Bounded LRU cache (<= 24 entries) storing thumbnail state and encoded PNG
// bytes so 512-slot FIFO evictions re-push from memory without OS I/O.
class ZanDownloadThumbCache {
 public:
  explicit ZanDownloadThumbCache(size_t max_entries = kZanDownloadThumbMaxCacheEntries)
      : max_entries_(max_entries > 0 ? max_entries : 1) {}

  size_t size() const { return entries_.size(); }
  bool HasThumb(uint32_t id) const { auto it = entries_.find(id); return it != entries_.end() && it->second.has_thumb; }
  bool IsPending(uint32_t id) const { auto it = entries_.find(id); return it != entries_.end() && it->second.pending; }
  std::string HashFor(uint32_t id) const {
    auto it = entries_.find(id);
    return (it != entries_.end() && it->second.has_thumb) ? it->second.hash_hex : std::string();
  }
  const std::vector<uint8_t>* CachedPng(uint32_t id, const ZanDownloadThumbSignature& sig) const {
    auto it = entries_.find(id);
    if (it == entries_.end() || !it->second.has_thumb || it->second.pending ||
        it->second.sig != sig || it->second.png_bytes.empty()) {
      return nullptr;
    }
    return &it->second.png_bytes;
  }
  const std::vector<uint8_t>* CachedPngById(uint32_t id) const {
    auto it = entries_.find(id);
    if (it == entries_.end() || !it->second.has_thumb || it->second.pending ||
        it->second.png_bytes.empty()) {
      return nullptr;
    }
    return &it->second.png_bytes;
  }

  std::vector<uint32_t> PruneExcept(const std::unordered_set<uint32_t>& active_ids) {
    std::vector<uint32_t> evicted;
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (active_ids.find(it->first) == active_ids.end()) {
        if (it->second.has_thumb) evicted.push_back(it->first);
        lru_.erase(it->second.lru_it);
        it = entries_.erase(it);
      } else {
        ++it;
      }
    }
    return evicted;
  }

  uint64_t BeginRequest(uint32_t id,
                        const ZanDownloadThumbSignature& sig,
                        std::vector<uint32_t>* evicted_with_thumb = nullptr) {
    if (id == 0 || sig.path.empty()) return 0;
    if (auto it = entries_.find(id); it != entries_.end()) {
      TouchLru(it->second);
      if (it->second.sig == sig) return 0;
      it->second.sig = sig;
      it->second.pending = true;
      it->second.png_bytes.clear();
      return (it->second.generation = ++next_generation_);
    }
    while (entries_.size() >= max_entries_ && !lru_.empty()) {
      const uint32_t victim = lru_.back();
      lru_.pop_back();
      if (auto vit = entries_.find(victim); vit != entries_.end()) {
        if (vit->second.has_thumb && evicted_with_thumb) evicted_with_thumb->push_back(victim);
        entries_.erase(vit);
      }
    }
    lru_.push_front(id);
    Entry e;
    e.sig = sig;
    e.pending = true;
    e.generation = ++next_generation_;
    e.lru_it = lru_.begin();
    entries_.emplace(id, std::move(e));
    return next_generation_;
  }

  bool Complete(uint32_t id,
                uint64_t generation,
                std::string hash_hex,
                bool* should_evict_prev = nullptr,
                std::vector<uint8_t> png_bytes = {}) {
    if (should_evict_prev) *should_evict_prev = false;
    auto it = entries_.find(id);
    if (it == entries_.end() || it->second.generation != generation) return false;
    const bool had_thumb = it->second.has_thumb;
    it->second.pending = false;
    it->second.has_thumb = !hash_hex.empty();
    it->second.hash_hex = std::move(hash_hex);
    it->second.png_bytes = it->second.has_thumb ? std::move(png_bytes) : std::vector<uint8_t>();
    TouchLru(it->second);
    if (had_thumb && !it->second.has_thumb && should_evict_prev) *should_evict_prev = true;
    return true;
  }

  std::vector<uint32_t> Clear() {
    std::vector<uint32_t> evicted;
    evicted.reserve(entries_.size());
    for (const auto& [id, e] : entries_) if (e.has_thumb) evicted.push_back(id);
    entries_.clear();
    lru_.clear();
    return evicted;
  }

 private:
  struct Entry {
    ZanDownloadThumbSignature sig;
    std::string hash_hex;
    std::vector<uint8_t> png_bytes;
    bool pending = false, has_thumb = false;
    uint64_t generation = 0;
    std::list<uint32_t>::iterator lru_it;
  };
  void TouchLru(Entry& e) { lru_.splice(lru_.begin(), lru_, e.lru_it); e.lru_it = lru_.begin(); }

  size_t max_entries_;
  uint64_t next_generation_ = 0;
  std::list<uint32_t> lru_;
  std::unordered_map<uint32_t, Entry> entries_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAIL_POLICY_H_
