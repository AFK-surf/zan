#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_DRAG_PLATFORM_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_DRAG_PLATFORM_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback_forward.h"
#include "chrome/browser/ui/zan/zan_download_drag_policy.h"

namespace views {
class Widget;
}

namespace zan {

// Registers a raw OS pointer-gesture callback on the sidebar's native view so
// DownloadDragPointerTracker sees left-press and release/cancel/blur events
// directly from the platform input layer.
void SetInvarPointerGestureCallbackPlatform(
    void* native_view,
    base::RepeatingCallback<void(bool left_down)> callback);

// Probes `file_path` on a background MayBlock thread to verify that the
// resolved target exists on disk and is a regular file (rejecting directories,
// FIFOs, sockets, devices, and dangling symlinks/reparse points).
ZanDownloadDragDiskProbe ProbeDownloadDragFileOnWorker(
    const base::FilePath& file_path);

// Initiates a native OS file drag-out session for a validated completed
// download file from `widget`, using `thumbnail_png` as the drag preview when
// available or falling back to a non-blocking platform file-type icon / badge.
// Must be called on the browser UI thread.
bool StartDownloadFileDragPlatform(views::Widget* widget,
                                   const base::FilePath& file_path,
                                   const std::string& display_name,
                                   const std::vector<uint8_t>& thumbnail_png);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_DRAG_PLATFORM_H_
