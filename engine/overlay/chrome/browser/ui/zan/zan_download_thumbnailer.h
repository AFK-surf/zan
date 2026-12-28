#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAILER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAILER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/ui/zan/zan_download_policy.h"
#include "chrome/browser/ui/zan/zan_download_thumbnail_policy.h"

namespace zan {

// Coordinates asynchronous real-content thumbnail generation for completed
// downloads and pushes/evicts PNG bytes through Zan's unified `zan_tab_meta`
// site-icon channel (512-slot `FaviconFifoMap` mirror) under
// `<scope>\x1fzan-dl:<window_id>:<id>`.
class ZanDownloadThumbnailer {
 public:
  explicit ZanDownloadThumbnailer(base::RepeatingClosure on_pushed = {});
  ZanDownloadThumbnailer(const ZanDownloadThumbnailer&) = delete;
  ZanDownloadThumbnailer& operator=(const ZanDownloadThumbnailer&) = delete;
  ~ZanDownloadThumbnailer();

  void Sync(const std::string& scope,
            const std::string& window_id,
            const std::vector<ZanDownloadItemView>& items);
  std::vector<uint8_t> CopyCachedThumbnailPng(uint32_t id) const;
  void Reset();

 private:
  void OnThumbnailReady(std::string scope,
                        std::string window_id,
                        uint32_t id,
                        uint64_t generation,
                        std::vector<uint8_t> png_bytes);
  void EvictFromInvar(const std::string& scope,
                      const std::string& window_id,
                      uint32_t id);

  base::RepeatingClosure on_pushed_;
  std::string scope_;
  std::string window_id_;
  ZanDownloadThumbCache cache_;
  base::WeakPtrFactory<ZanDownloadThumbnailer> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAILER_H_
