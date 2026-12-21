#include "chrome/browser/ui/zan/zan_favicon_disk_cache.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/common/chrome_paths.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"

namespace zan {

namespace {

constexpr uint32_t kEvictEveryNWrites = 32;

std::vector<DiskFaviconBatchEntry> ReadBatchOnIo(
    base::FilePath profile_dir,
    std::vector<std::string> host_keys) {
  std::vector<DiskFaviconBatchEntry> results;
  if (profile_dir.empty() || host_keys.empty() || !base::DirectoryExists(profile_dir)) {
    return results;
  }
  results.reserve(host_keys.size());
  std::string raw;
  for (std::string& hk : host_keys) {
    const std::string fname = MakeFaviconDiskCacheFileName(hk);
    if (fname.empty()) continue;
    raw.clear();
    if (!base::ReadFileToStringWithMaxSize(profile_dir.AppendASCII(fname), &raw, kMaxFaviconPushPngBytes)) {
      continue;
    }
    const base::span<const uint8_t> raw_bytes = base::as_byte_span(raw);
    const std::span<const uint8_t> bytes(raw_bytes);
    if (!InspectCachedFaviconPng(bytes).valid) continue;
    const SkBitmap decoded = gfx::PNGCodec::Decode(raw_bytes);
    if (decoded.drawsNothing() || decoded.width() <= 0 || decoded.height() <= 0 ||
        decoded.width() > kMaxFaviconPushDimension || decoded.height() > kMaxFaviconPushDimension) {
      continue;
    }
    DiskFaviconBatchEntry entry;
    entry.host_key = std::move(hk);
    entry.hash_hex = ComputeFaviconHash64Hex(bytes);
    entry.png_bytes.assign(bytes.begin(), bytes.end());
    entry.width = static_cast<uint32_t>(decoded.width());
    entry.height = static_cast<uint32_t>(decoded.height());
    results.push_back(std::move(entry));
  }
  return results;
}

}  // namespace

ZanFaviconDiskCache::IoState::IoState() = default;
ZanFaviconDiskCache::IoState::~IoState() = default;

// static
ZanFaviconDiskCache* ZanFaviconDiskCache::GetInstance() {
  static base::NoDestructor<ZanFaviconDiskCache> instance;
  return instance.get();
}

ZanFaviconDiskCache::ZanFaviconDiskCache()
    : io_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
           base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN})),
      io_state_(std::make_shared<IoState>()) {}

ZanFaviconDiskCache::~ZanFaviconDiskCache() = default;

base::FilePath ZanFaviconDiskCache::ResolveProfileCacheDir(const std::string& scope) const {
  const std::string safe_pid = ExtractPersistableProfileIdFromScope(scope);
  if (safe_pid.empty()) return {};
  base::FilePath user_data_dir;
  if (g_browser_process && g_browser_process->profile_manager()) {
    user_data_dir = g_browser_process->profile_manager()->user_data_dir();
  }
  if (user_data_dir.empty()) base::PathService::Get(chrome::DIR_USER_DATA, &user_data_dir);
  if (user_data_dir.empty()) return {};
  return user_data_dir.AppendASCII(safe_pid).AppendASCII("zan-favicons");
}

void ZanFaviconDiskCache::ReadBatchAsync(
    const std::string& scope,
    std::vector<std::string> host_keys,
    base::OnceCallback<void(std::vector<DiskFaviconBatchEntry>)> callback) {
  const base::FilePath profile_dir = ResolveProfileCacheDir(scope);
  if (profile_dir.empty() || host_keys.empty()) {
    std::move(callback).Run({});
    return;
  }
  const uint64_t expected_gen = scope_gens_.Current(scope);
  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ReadBatchOnIo, profile_dir, std::move(host_keys)),
      base::BindOnce(
          [](std::string sc, uint64_t gen,
             base::OnceCallback<void(std::vector<DiskFaviconBatchEntry>)> cb,
             std::vector<DiskFaviconBatchEntry> loaded) {
            auto* self = ZanFaviconDiskCache::GetInstance();
            if (!self->scope_gens_.IsCurrent(sc, gen)) return;
            for (const auto& e : loaded) {
              const std::string ck = MakeScopedFaviconKey(sc, e.host_key);
              const std::string fname = MakeFaviconDiskCacheFileName(e.host_key);
              if (!ck.empty() && !fname.empty()) {
                self->write_deduper_.RecordPersisted(ck, fname, e.hash_hex, e.width * e.height);
              }
            }
            std::move(cb).Run(std::move(loaded));
          },
          scope, expected_gen, std::move(callback)));
}

bool ZanFaviconDiskCache::NeedsWrite(const std::string& scope,
                                     const std::string& host_key,
                                     const std::string& hash_hex,
                                     uint32_t pixel_area,
                                     bool overwrite_existing) const {
  if (ExtractPersistableProfileIdFromScope(scope).empty() || host_key.empty() || hash_hex.empty()) {
    return false;
  }
  const std::string cache_key = MakeScopedFaviconKey(scope, host_key);
  return !cache_key.empty() &&
         write_deduper_.ShouldWrite(cache_key, hash_hex, pixel_area, overwrite_existing);
}

void ZanFaviconDiskCache::WriteAsyncIfChanged(const std::string& scope,
                                              const std::string& host_key,
                                              const std::string& hash_hex,
                                              std::vector<uint8_t> png_bytes,
                                              bool overwrite_existing) {
  const base::FilePath profile_dir = ResolveProfileCacheDir(scope);
  const CachedFaviconPngInfo info = InspectCachedFaviconPng(png_bytes);
  if (profile_dir.empty() || host_key.empty() || hash_hex.empty() || !info.valid) return;
  const std::string cache_key = MakeScopedFaviconKey(scope, host_key);
  const std::string filename = MakeFaviconDiskCacheFileName(host_key);
  const uint32_t pixel_area = info.pixel_area();
  if (cache_key.empty() || filename.empty() ||
      !write_deduper_.ShouldWrite(cache_key, hash_hex, pixel_area, overwrite_existing)) {
    return;
  }
  const uint64_t write_id = write_deduper_.MarkInFlight(cache_key, filename, hash_hex, pixel_area);
  const uint64_t scope_gen = scope_gens_.Current(scope);
  uint32_t& writes = write_counts_by_profile_[scope];
  const bool run_eviction = (writes == 0) || ((writes % kEvictEveryNWrites) == 0);
  ++writes;

  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(
          [](base::FilePath dir, std::string sc, std::string fname,
             std::vector<uint8_t> bytes, uint64_t gen, bool overwrite, bool evict,
             std::shared_ptr<IoState> io_state) -> DiskFaviconWriteOutcome {
            DiskFaviconWriteOutcome outcome;
            if (auto it = io_state->min_gen_by_scope.find(sc);
                it != io_state->min_gen_by_scope.end() && gen < it->second) {
              return outcome;
            }
            if (dir.empty() || !IsFaviconDiskCacheFileName(fname) || !ValidateCachedFaviconPng(bytes)) {
              return outcome;
            }
            // Non-recursively create only the leaf `zan-favicons` dir so a
            // concurrently deleted Chromium profile dir is never resurrected.
            if (!EnsureLeafDirectoryWithoutCreatingParent(dir.value())) {
              return outcome;
            }
            const base::FilePath target = dir.AppendASCII(fname);
            std::string existing_raw;
            if (base::ReadFileToStringWithMaxSize(target, &existing_raw, kMaxFaviconPushPngBytes)) {
              const auto existing_span = base::as_byte_span(existing_raw);
              const CachedFaviconPngInfo existing_info = InspectCachedFaviconPng(existing_span);
              const bool existing_decodable =
                  existing_info.valid && !gfx::PNGCodec::Decode(existing_span).drawsNothing();
              if (!ShouldOverwriteExistingDiskFavicon(existing_span, existing_decodable, bytes, overwrite)) {
                outcome.preserved_higher_res = true;
                outcome.preserved_hash = ComputeFaviconHash64Hex(existing_span);
                outcome.preserved_pixel_area = existing_info.pixel_area();
                return outcome;
              }
            }
            const std::string payload(bytes.begin(), bytes.end());
            if (!base::ImportantFileWriter::WriteFileAtomically(target, payload)) {
              LOG(WARNING) << "[zan-favicon-cache] atomic write failed: " << target;
              return outcome;
            }
            outcome.ok = true;
            if (!evict) return outcome;
            std::vector<FaviconDiskCacheEntryMeta> entries;
            base::FileEnumerator enumerator(dir, /*recursive=*/false, base::FileEnumerator::FILES);
            for (base::FilePath path = enumerator.Next(); !path.empty(); path = enumerator.Next()) {
              const std::string name = path.BaseName().AsUTF8Unsafe();
              if (!IsFaviconDiskCacheFileName(name)) continue;
              const int64_t mtime_us =
                  enumerator.GetInfo().GetLastModifiedTime().ToDeltaSinceWindowsEpoch().InMicroseconds();
              entries.push_back(FaviconDiskCacheEntryMeta{name, mtime_us});
            }
            for (const std::string& evict_name :
                 SelectFaviconDiskCacheEvictions(std::move(entries), kMaxFaviconDiskCacheEntriesPerProfile)) {
              if (base::DeleteFile(dir.AppendASCII(evict_name))) {
                outcome.evicted_filenames.push_back(evict_name);
              }
            }
            return outcome;
          },
          profile_dir, scope, filename, std::move(png_bytes), scope_gen,
          overwrite_existing, run_eviction, io_state_),
      base::BindOnce(&ZanFaviconDiskCache::OnWriteComplete, base::Unretained(this),
                     scope, cache_key, filename, write_id, hash_hex, pixel_area, scope_gen));
}

void ZanFaviconDiskCache::OnWriteComplete(std::string scope,
                                          std::string cache_key,
                                          std::string filename,
                                          uint64_t write_id,
                                          std::string hash_hex,
                                          uint32_t pixel_area,
                                          uint64_t scope_gen,
                                          DiskFaviconWriteOutcome outcome) {
  if (!scope_gens_.IsCurrent(scope, scope_gen)) return;
  write_deduper_.CompleteWrite(cache_key, filename, write_id, hash_hex, pixel_area, outcome.ok);
  if (!outcome.ok) {
    if (outcome.preserved_higher_res && !outcome.preserved_hash.empty()) {
      write_deduper_.RecordPersisted(cache_key, filename, outcome.preserved_hash, outcome.preserved_pixel_area);
    }
    return;
  }
  for (const std::string& evicted : outcome.evicted_filenames) {
    write_deduper_.EraseByFileName(scope, evicted);
  }
}

void ZanFaviconDiskCache::DeleteScopeAsync(const std::string& scope) {
  if (scope.empty()) return;
  const uint64_t new_gen = scope_gens_.Bump(scope);
  write_deduper_.EraseScope(scope);
  write_counts_by_profile_.erase(scope);
  const base::FilePath profile_dir = ResolveProfileCacheDir(scope);
  if (profile_dir.empty()) return;
  io_runner_->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::FilePath dir, std::string sc, uint64_t gen,
             std::shared_ptr<IoState> io_state) {
            io_state->min_gen_by_scope[sc] = gen;
            if (!base::DeletePathRecursively(dir)) {
              LOG(WARNING) << "[zan-favicon-cache] failed to delete scope dir: " << dir;
            }
          },
          profile_dir, scope, new_gen, io_state_));
}

}  // namespace zan
