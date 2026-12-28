#include "chrome/browser/ui/zan/zan_download_drag_platform.h"

#include "base/functional/callback.h"

namespace zan {

void SetInvarPointerGestureCallbackPlatform(
    void* native_view,
    base::RepeatingCallback<void(bool left_down)> callback) {
  (void)native_view;
  (void)callback;
}

ZanDownloadDragDiskProbe ProbeDownloadDragFileOnWorker(
    const base::FilePath& file_path) {
  (void)file_path;
  return {};
}

bool StartDownloadFileDragPlatform(views::Widget* widget,
                                   const base::FilePath& file_path,
                                   const std::string& display_name,
                                   const std::vector<uint8_t>& thumbnail_png) {
  (void)widget;
  (void)file_path;
  (void)display_name;
  (void)thumbnail_png;
  return false;
}

}  // namespace zan
