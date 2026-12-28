#include "chrome/browser/ui/zan/zan_download_thumbnail_platform.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/single_thread_task_runner_thread_mode.h"
#include "base/task/thread_pool.h"
#include "base/win/scoped_gdi_object.h"
#include "chrome/browser/ui/zan/zan_download_thumbnail_policy.h"
#include "chrome/browser/ui/zan/zan_updater_bridge.h"
#include "skia/ext/image_operations.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/gfx/codec/png_codec.h"

namespace zan {
namespace {

constexpr DWORD kWinFileAttrRecallOnOpen = 0x00040000u;
constexpr DWORD kWinFileAttrRecallOnDataAccess = 0x00400000u;

scoped_refptr<base::SingleThreadTaskRunner> GetThumbnailComStaRunner() {
  static base::NoDestructor<scoped_refptr<base::SingleThreadTaskRunner>> runner(
      base::ThreadPool::CreateCOMSTATaskRunner(
          {base::MayBlock(), base::TaskPriority::BEST_EFFORT, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::SingleThreadTaskRunnerThreadMode::DEDICATED));
  return *runner;
}

// Single-threaded (DEDICATED COM STA) crash-loop sentinel for in-process Shell handlers.
struct WinShellCrashState {
  ZanDownloadThumbCrashGuard guard;
  base::FilePath inflight_path, blocklist_path;
  bool initialized = false;

  void EnsureInit() {
    if (initialized) return;
    initialized = true;
    const base::FilePath dir = GetZanUserDataDir();
    if (dir.empty()) return;
    inflight_path = dir.Append(FILE_PATH_LITERAL("zan_dl_thumb_inflight.txt"));
    blocklist_path = dir.Append(FILE_PATH_LITERAL("zan_dl_thumb_blocklist.txt"));
    std::string text;
    if (base::ReadFileToStringWithMaxSize(blocklist_path, &text, 8192)) guard.LoadBlocklistText(text);
    std::string stale;
    if (base::ReadFileToStringWithMaxSize(inflight_path, &stale, 256)) {
      if (guard.PromoteStaleInflight(stale)) (void)base::WriteFile(blocklist_path, guard.SerializeBlocklist());
      (void)base::DeleteFile(inflight_path);
    }
  }
};

WinShellCrashState& GetWinShellCrashState() {
  static base::NoDestructor<WinShellCrashState> state;
  state->EnsureInit();
  return *state;
}

struct ScopedInflightMarker {
  base::FilePath path;
  ScopedInflightMarker(const base::FilePath& p, const std::string& tok) : path(p) {
    if (!path.empty() && !tok.empty()) (void)base::WriteFile(path, tok);
  }
  ~ScopedInflightMarker() { if (!path.empty()) (void)base::DeleteFile(path); }
};

bool InspectSafeLocalThumbnailFileWin(const base::FilePath& path, uint64_t* size_out, uint64_t* mtime_out) {
  if (path.empty() || path.IsNetwork()) return false;
  const wchar_t* raw = path.value().c_str();
  if (PathIsNetworkPathW(raw)) return false;
  WIN32_FILE_ATTRIBUTE_DATA info{};
  if (!GetFileAttributesExW(raw, GetFileExInfoStandard, &info)) return false;
  const DWORD a = info.dwFileAttributes;
  if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_OFFLINE) ||
      (a & kWinFileAttrRecallOnOpen) || (a & kWinFileAttrRecallOnDataAccess)) {
    return false;
  }
  const uint64_t sz = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | static_cast<uint64_t>(info.nFileSizeLow);
  if (sz == 0u || sz > kZanDownloadThumbMaxFileBytes) return false;
  *size_out = sz;
  *mtime_out = (static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
               static_cast<uint64_t>(info.ftLastWriteTime.dwLowDateTime);
  return true;
}

std::vector<uint8_t> ExtractWindowsThumbnailPng(base::FilePath path, int pixel_size) {
  uint64_t size_bytes = 0u, mtime_ticks = 0u;
  if (pixel_size <= 0 || !InspectSafeLocalThumbnailFileWin(path, &size_bytes, &mtime_ticks)) return {};

  WinShellCrashState& crash_state = GetWinShellCrashState();
  const std::string token = MakeDownloadThumbCrashToken(path.AsUTF8Unsafe(), size_bytes, mtime_ticks);
  if (crash_state.guard.IsBlocked(token)) return {};

  HBITMAP raw_bmp = nullptr;
  {
    ScopedInflightMarker marker(crash_state.inflight_path, token);
    Microsoft::WRL::ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(path.value().c_str(), nullptr, IID_PPV_ARGS(&factory))) || !factory) {
      return {};
    }
    SIZE req_size{kZanDownloadThumbRequestSize, kZanDownloadThumbRequestSize};
    if (FAILED(factory->GetImage(req_size, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &raw_bmp)) || !raw_bmp) {
      return {};
    }
  }
  base::win::ScopedGDIObject<HBITMAP> scoped_bmp(raw_bmp);

  BITMAP bm{};
  if (GetObject(scoped_bmp.get(), sizeof(BITMAP), &bm) != sizeof(BITMAP)) return {};
  const int src_w = bm.bmWidth;
  const int src_h = bm.bmHeight < 0 ? -bm.bmHeight : bm.bmHeight;
  const auto plan = ComputeDownloadThumbSquareCrop(src_w, src_h, pixel_size);
  if (!plan.valid) return {};

  SkBitmap bitmap;
  if (!bitmap.tryAllocPixels(SkImageInfo::Make(src_w, src_h, kBGRA_8888_SkColorType, kPremul_SkAlphaType))) return {};

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = src_w;
  bmi.bmiHeader.biHeight = -src_h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  HDC dc = GetDC(nullptr);
  if (!dc) return {};
  const int lines = GetDIBits(dc, scoped_bmp.get(), 0, static_cast<UINT>(src_h), bitmap.getPixels(), &bmi, DIB_RGB_COLORS);
  ReleaseDC(nullptr, dc);
  if (lines != src_h) return {};

  const size_t n = static_cast<size_t>(src_w) * static_cast<size_t>(src_h);
  const auto pixels = UNSAFE_BUFFERS(base::span<uint8_t>(static_cast<uint8_t*>(bitmap.getPixels()), n * 4u));
  bool any_alpha = false;
  for (size_t i = 0; i < n; ++i) if (pixels[i * 4u + 3u] != 0u) { any_alpha = true; break; }
  if (!any_alpha) for (size_t i = 0; i < n; ++i) pixels[i * 4u + 3u] = 0xFFu;

  SkBitmap square_bmp = bitmap;
  if (plan.needs_crop) {
    SkBitmap cropped;
    if (!bitmap.extractSubset(&cropped, SkIRect::MakeXYWH(plan.crop_x, plan.crop_y, plan.crop_side, plan.crop_side))) {
      return {};
    }
    square_bmp = std::move(cropped);
  }
  SkBitmap final_bmp = plan.needs_resize
                           ? skia::ImageOperations::Resize(
                                 square_bmp, skia::ImageOperations::RESIZE_LANCZOS3, plan.out_side, plan.out_side)
                           : square_bmp;
  if (final_bmp.drawsNothing()) return {};

  std::optional<std::vector<uint8_t>> png = gfx::PNGCodec::FastEncodeBGRASkBitmap(final_bmp, false);
  if (!png || !IsValidDownloadThumbPng(*png)) return {};
  return std::move(*png);
}

}  // namespace

void GenerateDownloadThumbnailAsync(const base::FilePath& path,
                                    int pixel_size,
                                    base::OnceCallback<void(std::vector<uint8_t>)> callback) {
  GetThumbnailComStaRunner()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&ExtractWindowsThumbnailPng, path, pixel_size), std::move(callback));
}

}  // namespace zan
