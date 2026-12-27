#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAIL_PLATFORM_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAIL_PLATFORM_H_

#include <cstdint>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"

namespace zan {

// Asynchronously generates a real-content preview PNG (never a generic file
// type icon) for `path` fitted to `pixel_size` x `pixel_size` pixels. Always
// runs off the UI thread and invokes `callback` on the calling sequence with
// PNG bytes, or an empty vector when no content thumbnail is available.
void GenerateDownloadThumbnailAsync(
    const base::FilePath& path,
    int pixel_size,
    base::OnceCallback<void(std::vector<uint8_t>)> callback);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_THUMBNAIL_PLATFORM_H_
