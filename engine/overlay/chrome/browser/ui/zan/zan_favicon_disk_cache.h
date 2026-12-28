#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_DISK_CACHE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_DISK_CACHE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/ui/zan/zan_favicon_disk_cache_policy.h"

namespace zan {

struct DiskFaviconBatchEntry {
  std::string host_key;
  std::string hash_hex;
  std::vector<uint8_t> png_bytes;
  uint32_t width = 0;
  uint32_t height = 0;
};

struct DiskFaviconWriteOutcome {
  bool ok = false;
  bool preserved_higher_res = false;
  std::string preserved_hash;
  uint32_t preserved_pixel_area = 0;
  std::vector<std::string> evicted_filenames;
};

// Per-Profile persistent disk cache (`<user_data_dir>/<safe_id>/zan-favicons`).
// Co-located inside Chromium's profile dir so Chromium owns deletion lifecycle.
// All reads, writes, and deletes run on one USER_VISIBLE sequenced `io_runner_`.
class ZanFaviconDiskCache {
 public:
  static ZanFaviconDiskCache* GetInstance();
  ZanFaviconDiskCache(const ZanFaviconDiskCache&) = delete;
  ZanFaviconDiskCache& operator=(const ZanFaviconDiskCache&) = delete;

  void ReadBatchAsync(
      const std::string& scope,
      std::vector<std::string> host_keys,
      base::OnceCallback<void(std::vector<DiskFaviconBatchEntry>)> callback);
  bool NeedsWrite(const std::string& scope,
                  const std::string& host_key,
                  const std::string& hash_hex,
                  uint32_t pixel_area,
                  bool overwrite_existing) const;
  void WriteAsyncIfChanged(const std::string& scope,
                           const std::string& host_key,
                           const std::string& hash_hex,
                           std::vector<uint8_t> png_bytes,
                           bool overwrite_existing = true);
  void DeleteScopeAsync(const std::string& scope);

 private:
  struct IoState {
    IoState();
    ~IoState();
    std::unordered_map<std::string, uint64_t> min_gen_by_scope;
  };

  friend class base::NoDestructor<ZanFaviconDiskCache>;
  ZanFaviconDiskCache();
  ~ZanFaviconDiskCache();

  base::FilePath ResolveProfileCacheDir(const std::string& scope) const;
  void OnWriteComplete(std::string scope,
                       std::string cache_key,
                       std::string filename,
                       uint64_t write_id,
                       std::string hash_hex,
                       uint32_t pixel_area,
                       uint64_t scope_gen,
                       DiskFaviconWriteOutcome outcome);

  scoped_refptr<base::SequencedTaskRunner> io_runner_;
  std::shared_ptr<IoState> io_state_;
  FaviconScopeGenerationTracker scope_gens_;
  FaviconDiskWriteDeduper write_deduper_;
  std::unordered_map<std::string, uint32_t> write_counts_by_profile_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FAVICON_DISK_CACHE_H_
