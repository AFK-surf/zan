#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_DISK_CACHE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_DISK_CACHE_POLICY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <sys/stat.h>
#endif

#include "chrome/browser/ui/zan/zan_favicon_policy.h"

namespace zan {

inline constexpr size_t kMaxFaviconDiskCacheEntriesPerProfile = kMaxFaviconCacheEntries;
inline constexpr size_t kMinFaviconDiskPngBytes = 45;
inline constexpr uint32_t kMaxFaviconDiskPngDimension = static_cast<uint32_t>(kMaxFaviconPushDimension);
inline constexpr size_t kFaviconDiskCacheFileNameLength = 20;  // 16 hex + ".png"

inline bool IsSafeFaviconDiskProfileId(std::string_view profile_id) {
  if (profile_id.empty() || profile_id.size() > 64 ||
      profile_id == "." || profile_id == ".." ||
      profile_id.find("..") != std::string_view::npos) {
    return false;
  }
  for (unsigned char ch : profile_id) {
    const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == ' ' || ch == '_' || ch == '.' || ch == '-';
    if (!ok) return false;
  }
  return true;
}

// Only regular profiles with a valid non-empty ID get `"p:<profile_id>"`;
// OTR/Guest/System/missing-ID get non-persistable window-scoped keys.
inline std::string MakeFaviconScopeKey(bool is_regular_profile,
                                       std::string_view profile_id,
                                       std::string_view window_id) {
  if (!is_regular_profile) return "otr:" + std::string(window_id);
  if (!IsSafeFaviconDiskProfileId(profile_id)) return "ephemeral:" + std::string(window_id);
  return "p:" + std::string(profile_id);
}

inline std::string ExtractPersistableProfileIdFromScope(std::string_view scope) {
  if (!scope.starts_with("p:")) return {};
  const std::string_view pid = scope.substr(2);
  return IsSafeFaviconDiskProfileId(pid) ? std::string(pid) : std::string();
}

// Relative path under `<User Data>` for a persistable profile's favicon cache:
// `<safe_pid>/zan-favicons` (co-located inside Chromium's profile directory so
// Chromium natively owns profile deletion, cleanup, and non-reuse).
inline std::string BuildFaviconProfileCacheRelPath(std::string_view scope) {
  const std::string pid = ExtractPersistableProfileIdFromScope(scope);
  return pid.empty() ? std::string() : (pid + "/zan-favicons");
}

// Non-recursively creates only the leaf directory (never creating a missing
// parent profile directory, eliminating TOCTOU profile-dir resurrection).
#if defined(_WIN32)
inline bool EnsureLeafDirectoryWithoutCreatingParent(const std::wstring& dir_w) {
  if (dir_w.empty()) return false;
  if (::CreateDirectoryW(dir_w.c_str(), nullptr)) return true;
  if (::GetLastError() != ERROR_ALREADY_EXISTS) return false;
  const DWORD attrs = ::GetFileAttributesW(dir_w.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES &&
         (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}
#else
inline bool EnsureLeafDirectoryWithoutCreatingParent(const std::string& dir_utf8) {
  if (dir_utf8.empty()) return false;
  if (::mkdir(dir_utf8.c_str(), 0700) == 0) return true;
  if (errno != EEXIST) return false;
  struct stat st {};
  return ::lstat(dir_utf8.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
#endif

inline std::string MakeFaviconDiskCacheFileName(std::string_view host_key) {
  if (host_key.empty()) return {};
  uint64_t h = 0xCBF29CE484222325ull;
  for (unsigned char b : host_key) {
    h ^= static_cast<uint64_t>(b);
    h *= 0x100000001B3ull;
  }
  std::string out(kFaviconDiskCacheFileNameLength, '0');
  for (int i = 15; i >= 0; --i) {
    const uint8_t nibble = static_cast<uint8_t>(h & 0xFu);
    out[static_cast<size_t>(i)] = static_cast<char>(nibble < 10u ? ('0' + nibble) : ('a' + (nibble - 10u)));
    h >>= 4;
  }
  out[16] = '.'; out[17] = 'p'; out[18] = 'n'; out[19] = 'g';
  return out;
}

inline bool IsFaviconDiskCacheFileName(std::string_view filename) {
  if (filename.size() != kFaviconDiskCacheFileNameLength || !filename.ends_with(".png")) return false;
  for (size_t i = 0; i < 16; ++i) {
    const char c = filename[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

struct CachedFaviconPngInfo {
  uint32_t width = 0;
  uint32_t height = 0;
  bool valid = false;
  uint32_t pixel_area() const { return valid ? (width * height) : 0u; }
};

inline CachedFaviconPngInfo InspectCachedFaviconPng(std::span<const uint8_t> bytes) {
  if (bytes.size() < kMinFaviconDiskPngBytes || bytes.size() > kMaxFaviconPushPngBytes) return {};
  static constexpr std::array<uint8_t, 8> kPngSig = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  for (size_t i = 0; i < kPngSig.size(); ++i) {
    if (bytes[i] != kPngSig[i]) return {};
  }
  if (bytes[8] != 0x00 || bytes[9] != 0x00 || bytes[10] != 0x00 || bytes[11] != 0x0D ||
      bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R') {
    return {};
  }
  const auto read_be32 = [&](size_t off) -> uint32_t {
    return (static_cast<uint32_t>(bytes[off]) << 24) | (static_cast<uint32_t>(bytes[off + 1]) << 16) |
           (static_cast<uint32_t>(bytes[off + 2]) << 8) | static_cast<uint32_t>(bytes[off + 3]);
  };
  const uint32_t width = read_be32(16);
  const uint32_t height = read_be32(20);
  if (width == 0 || height == 0 || width > kMaxFaviconDiskPngDimension || height > kMaxFaviconDiskPngDimension) {
    return {};
  }
  static constexpr std::array<uint8_t, 12> kIendTrailer = {
      0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
  const size_t tail = bytes.size() - kIendTrailer.size();
  for (size_t i = 0; i < kIendTrailer.size(); ++i) {
    if (bytes[tail + i] != kIendTrailer[i]) return {};
  }
  return CachedFaviconPngInfo{width, height, true};
}

inline bool ValidateCachedFaviconPng(std::span<const uint8_t> bytes) {
  return InspectCachedFaviconPng(bytes).valid;
}

// Unified replacement/upgrade policy: never downgrade pixel area; always accept
// higher resolution; same resolution with different hash requires overwrite.
inline bool ShouldReplaceCachedFavicon(std::string_view existing_hash,
                                       uint32_t existing_pixel_area,
                                       std::string_view new_hash,
                                       uint32_t new_pixel_area,
                                       bool overwrite_existing) {
  if (new_hash.empty()) return false;
  if (existing_hash.empty()) return true;
  if (new_pixel_area > 0 && existing_pixel_area > 0 && new_pixel_area < existing_pixel_area) return false;
  if (existing_hash == new_hash) return false;
  if (new_pixel_area > existing_pixel_area && existing_pixel_area > 0) return true;
  return overwrite_existing;
}

inline bool ShouldOverwriteExistingDiskFavicon(std::span<const uint8_t> existing_bytes,
                                               bool existing_decodable,
                                               std::span<const uint8_t> new_bytes,
                                               bool overwrite_existing) {
  const CachedFaviconPngInfo new_info = InspectCachedFaviconPng(new_bytes);
  if (!new_info.valid) return false;
  const CachedFaviconPngInfo existing_info = InspectCachedFaviconPng(existing_bytes);
  if (!existing_info.valid || !existing_decodable) return true;
  return ShouldReplaceCachedFavicon(ComputeFaviconHash64Hex(existing_bytes), existing_info.pixel_area(),
                                    ComputeFaviconHash64Hex(new_bytes), new_info.pixel_area(),
                                    overwrite_existing);
}

class FaviconScopeGenerationTracker {
 public:
  uint64_t Current(std::string_view scope) const {
    auto it = gen_by_scope_.find(std::string(scope));
    return it != gen_by_scope_.end() ? it->second : 0u;
  }
  uint64_t Bump(std::string_view scope) {
    const uint64_t next = ++global_seq_;
    gen_by_scope_[std::string(scope)] = next;
    return next;
  }
  bool IsCurrent(std::string_view scope, uint64_t expected_gen) const {
    return Current(scope) == expected_gen;
  }

 private:
  uint64_t global_seq_ = 0;
  std::unordered_map<std::string, uint64_t> gen_by_scope_;
};

struct FaviconDiskCacheEntryMeta {
  std::string filename;
  int64_t mtime_us = 0;
};

inline std::vector<std::string> SelectFaviconDiskCacheEvictions(
    std::vector<FaviconDiskCacheEntryMeta> entries,
    size_t max_entries = kMaxFaviconDiskCacheEntriesPerProfile) {
  std::erase_if(entries, [](const FaviconDiskCacheEntryMeta& e) {
    return !IsFaviconDiskCacheFileName(e.filename);
  });
  if (entries.size() <= max_entries) return {};
  std::sort(entries.begin(), entries.end(),
            [](const FaviconDiskCacheEntryMeta& a, const FaviconDiskCacheEntryMeta& b) {
              return a.mtime_us != b.mtime_us ? a.mtime_us < b.mtime_us : a.filename < b.filename;
            });
  const size_t evict_count = entries.size() - max_entries;
  std::vector<std::string> out;
  out.reserve(evict_count);
  for (size_t i = 0; i < evict_count; ++i) out.push_back(std::move(entries[i].filename));
  return out;
}

// Tracks confirmed & in-flight on-disk state so A->B->A re-queues A, failed
// writes retry, and evicted filenames can be re-persisted.
template <size_t kMaxEntries = 1024>
class FaviconDiskWriteDeduperT {
 public:
  bool ShouldWrite(const std::string& cache_key,
                   const std::string& hash_hex,
                   uint32_t pixel_area = 0,
                   bool overwrite_existing = true) const {
    if (cache_key.empty() || hash_hex.empty()) return false;
    auto it = persisted_.find(cache_key);
    if (it == persisted_.end()) return true;
    const bool has_in_flight = !it->second.in_flight_hash.empty();
    const std::string_view eff_hash = has_in_flight ? it->second.in_flight_hash : it->second.confirmed_hash;
    const uint32_t eff_area = has_in_flight ? it->second.in_flight_pixel_area : it->second.confirmed_pixel_area;
    return ShouldReplaceCachedFavicon(eff_hash, eff_area, hash_hex, pixel_area, overwrite_existing);
  }

  uint64_t MarkInFlight(const std::string& cache_key,
                        const std::string& filename,
                        const std::string& hash_hex,
                        uint32_t pixel_area = 0) {
    if (cache_key.empty() || hash_hex.empty()) return 0u;
    const uint64_t write_id = ++next_write_id_;
    Entry& e = TouchEntry(cache_key, filename);
    e.in_flight_hash = hash_hex;
    e.in_flight_pixel_area = pixel_area;
    e.in_flight_write_id = write_id;
    return write_id;
  }

  void CompleteWrite(const std::string& cache_key,
                     const std::string& filename,
                     uint64_t write_id,
                     const std::string& hash_hex,
                     uint32_t pixel_area,
                     bool ok) {
    if (cache_key.empty() || hash_hex.empty()) return;
    auto it = persisted_.find(cache_key);
    if (ok) {
      Entry& e = (it != persisted_.end()) ? it->second : TouchEntry(cache_key, filename);
      e.filename = filename;
      e.confirmed_hash = hash_hex;
      e.confirmed_pixel_area = pixel_area;
      if (e.in_flight_write_id == write_id) {
        e.in_flight_hash.clear();
        e.in_flight_pixel_area = 0;
        e.in_flight_write_id = 0;
      }
      return;
    }
    if (it == persisted_.end()) return;
    if (it->second.in_flight_write_id == write_id) {
      it->second.in_flight_hash.clear();
      it->second.in_flight_pixel_area = 0;
      it->second.in_flight_write_id = 0;
    }
    if (it->second.confirmed_hash.empty() && it->second.in_flight_hash.empty()) {
      persisted_.erase(it);
      std::erase(order_, cache_key);
    }
  }

  void RecordPersisted(const std::string& cache_key,
                       const std::string& filename,
                       const std::string& hash_hex,
                       uint32_t pixel_area = 0) {
    if (cache_key.empty() || hash_hex.empty()) return;
    Entry& e = TouchEntry(cache_key, filename);
    e.confirmed_hash = hash_hex;
    e.confirmed_pixel_area = pixel_area;
  }

  void EraseByFileName(std::string_view scope, std::string_view filename) {
    if (scope.empty() || filename.empty()) return;
    const std::string prefix = std::string(scope) + "\x1f";
    std::vector<std::string> removed;
    for (auto it = persisted_.begin(); it != persisted_.end();) {
      if (it->first.starts_with(prefix) && it->second.filename == filename) {
        removed.push_back(it->first);
        it = persisted_.erase(it);
      } else {
        ++it;
      }
    }
    if (!removed.empty()) {
      std::erase_if(order_, [&](const std::string& k) {
        return std::find(removed.begin(), removed.end(), k) != removed.end();
      });
    }
  }

  void EraseScope(std::string_view scope) {
    if (scope.empty()) return;
    const std::string prefix = std::string(scope) + "\x1f";
    for (auto it = persisted_.begin(); it != persisted_.end();) {
      it = it->first.starts_with(prefix) ? persisted_.erase(it) : std::next(it);
    }
    std::erase_if(order_, [&](const std::string& k) { return k.starts_with(prefix); });
  }

  void Clear() { persisted_.clear(); order_.clear(); }
  size_t size() const { return persisted_.size(); }

 private:
  struct Entry {
    std::string filename;
    std::string confirmed_hash;
    uint32_t confirmed_pixel_area = 0;
    std::string in_flight_hash;
    uint32_t in_flight_pixel_area = 0;
    uint64_t in_flight_write_id = 0;
  };

  Entry& TouchEntry(const std::string& cache_key, const std::string& filename) {
    if (auto it = persisted_.find(cache_key); it != persisted_.end()) {
      if (!filename.empty()) it->second.filename = filename;
      return it->second;
    }
    while (order_.size() >= kMaxEntries) {
      std::string oldest = std::move(order_.front());
      order_.pop_front();
      persisted_.erase(oldest);
    }
    order_.push_back(cache_key);
    Entry& e = persisted_[cache_key];
    e.filename = filename;
    return e;
  }

  uint64_t next_write_id_ = 0;
  std::unordered_map<std::string, Entry> persisted_;
  std::deque<std::string> order_;
};

using FaviconDiskWriteDeduper = FaviconDiskWriteDeduperT<>;

struct OpenTabFaviconCandidate {
  std::string_view url;
  bool has_valid_favicon = false;
  bool is_pinned = false;
};

struct OpenTabFaviconPrefetchDecision {
  std::string_view url;
  std::string host_key;
  bool allow_remote = false;
};

inline std::vector<OpenTabFaviconPrefetchDecision> PlanOpenTabFaviconPrefetch(
    std::span<const OpenTabFaviconCandidate> tabs,
    size_t max_requests = kMaxFaviconCacheEntries) {
  std::vector<OpenTabFaviconPrefetchDecision> plan;
  std::unordered_map<std::string, size_t> index_by_host;
  for (const auto& tab : tabs) {
    if (tab.has_valid_favicon || tab.url.empty()) continue;
    std::string host_key = NormalizeFaviconHostKey(tab.url);
    if (host_key.empty()) continue;
    const bool allow_remote = tab.is_pinned &&
                              !host_key.starts_with("chrome-extension:") &&
                              !host_key.starts_with("chrome:");
    if (auto it = index_by_host.find(host_key); it != index_by_host.end()) {
      if (allow_remote && !plan[it->second].allow_remote) {
        plan[it->second].allow_remote = true;
        plan[it->second].url = tab.url;
      }
      continue;
    }
    if (plan.size() >= max_requests) continue;
    index_by_host.emplace(host_key, plan.size());
    plan.push_back(OpenTabFaviconPrefetchDecision{tab.url, std::move(host_key), allow_remote});
  }
  return plan;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_DISK_CACHE_POLICY_H_
