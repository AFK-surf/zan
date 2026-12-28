#include "chrome/browser/ui/zan/zan_download_drag_platform.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/current_thread.h"
#include "base/win/scoped_handle.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/aura/client/drag_drop_client.h"
#include "ui/aura/window.h"
#include "ui/base/dragdrop/drag_drop_types.h"
#include "ui/base/dragdrop/mojom/drag_drop_types.mojom-shared.h"
#include "ui/base/dragdrop/os_exchange_data.h"
#include "ui/display/screen.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/views/button_drag_utils.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace zan {

ZanDownloadDragDiskProbe ProbeDownloadDragFileOnWorker(
    const base::FilePath& file_path) {
  ZanDownloadDragDiskProbe probe;
  if (file_path.empty()) {
    return probe;
  }
  // Open with FILE_READ_ATTRIBUTES (without FILE_FLAG_OPEN_REPARSE_POINT) so
  // Windows resolves symlinks/reparse points and fails on dangling targets.
  base::win::ScopedHandle handle(::CreateFileW(
      file_path.value().c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  if (!handle.is_valid()) {
    return probe;
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(handle.get(), &info)) {
    return probe;
  }
  probe.path_exists_on_disk = true;
  probe.is_directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  probe.is_regular_file =
      !probe.is_directory && (::GetFileType(handle.get()) == FILE_TYPE_DISK);
  return probe;
}

bool StartDownloadFileDragPlatform(views::Widget* widget,
                                   const base::FilePath& file_path,
                                   const std::string& display_name,
                                   const std::vector<uint8_t>& thumbnail_png) {
  if (!widget || widget->IsClosed() || file_path.empty()) {
    return false;
  }
  if ((::GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
    return false;
  }

  aura::Window* initial_native_view = widget->GetNativeView();
  aura::Window* initial_root_window =
      initial_native_view ? initial_native_view->GetRootWindow() : nullptr;
  aura::client::DragDropClient* initial_drag_client =
      initial_root_window ? aura::client::GetDragDropClient(initial_root_window)
                          : nullptr;
  if (!initial_drag_client || initial_drag_client->IsDragDropInProgress()) {
    return false;
  }

  // Guard against re-entrant widget teardown triggered by ReleaseCapture().
  base::WeakPtr<views::Widget> weak_widget = widget->GetWeakPtr();
  widget->ReleaseCapture();
  if (!weak_widget || weak_widget->IsClosed()) {
    return false;
  }

  auto data = std::make_unique<ui::OSExchangeData>();
  // Populates CF_HDROP for native Explorer / cross-app file drops.
  data->SetFilename(file_path);

  gfx::ImageSkia drag_icon;
  if (!thumbnail_png.empty()) {
    const SkBitmap decoded =
        gfx::PNGCodec::Decode(base::span<const uint8_t>(thumbnail_png));
    if (!decoded.drawsNothing()) {
      drag_icon = gfx::ImageSkia::CreateFrom1xBitmap(decoded);
    }
  }
  const std::u16string label =
      display_name.empty() ? file_path.BaseName().LossyDisplayName()
                           : base::UTF8ToUTF16(display_name);
  button_drag_utils::SetDragImage(GURL(), label, drag_icon, nullptr,
                                  data.get());

  const gfx::Point location =
      display::Screen::Get()->GetCursorScreenPoint();

  // Re-validate widget and DragDropClient right before StartDragAndDrop()
  // because SetDragImage() may create a TYPE_DRAG widget and trigger
  // synchronous AnyWidgetObserver callbacks that close the source widget.
  if (!weak_widget || weak_widget->IsClosed()) {
    return false;
  }
  aura::Window* native_view = weak_widget->GetNativeView();
  aura::Window* root_window =
      native_view ? native_view->GetRootWindow() : nullptr;
  aura::client::DragDropClient* drag_client =
      root_window ? aura::client::GetDragDropClient(root_window) : nullptr;
  if (!drag_client || drag_client->IsDragDropInProgress()) {
    return false;
  }

  base::CurrentThread::ScopedAllowApplicationTasksInNativeNestedLoop allow;
  drag_client->StartDragAndDrop(
      std::move(data), root_window, native_view, location,
      ui::DragDropTypes::DRAG_COPY | ui::DragDropTypes::DRAG_LINK,
      ui::mojom::DragEventSource::kMouse);
  return true;
}

}  // namespace zan
