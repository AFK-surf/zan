#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host_invar.h"
#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"

namespace zan {

class ZanInvarLoader;

// Platform view attachment hooks for `ZanDrmInvarSurface`:
//   - Windows: `native_parent_view` is the top-level browser `HWND`;
//     `native_view` is the in-process Invar child `HWND`.
//   - Non-Windows (including macOS, where `ZanInvarLoader::Get()` intentionally
//     never performs local attachment because macOS chrome runs Invar via
//     remote GPU): fail-closed stubs; macOS container mounting lands via its
//     dedicated macOS container route.
bool AttachDrmInvarViewPlatform(void* native_parent_view, void* native_view);
void PlaceDrmInvarViewPlatform(void* native_parent_view,
                               void* native_view,
                               const DrmContainerBounds& bounds,
                               bool visible);
void DetachDrmInvarViewPlatform(void* native_parent_view, void* native_view);

// Production `DrmInvarSurface` backed by the in-process `ZanInvarLoader::Get()`
// (Windows WebView2 path), `zan_drm_invar_wire.{h,cc}`, and Chromium's PSL +
// UI task runner. On macOS, `ZanInvarLoader::Get()->EnsureLoaded()` always
// returns false, so `Create()` fails open cleanly until macOS's container route
// lands.
class ZanDrmInvarSurface final : public DrmInvarSurface {
 public:
  ZanDrmInvarSurface();
  ZanDrmInvarSurface(const ZanDrmInvarSurface&) = delete;
  ZanDrmInvarSurface& operator=(const ZanDrmInvarSurface&) = delete;
  ~ZanDrmInvarSurface() override;

  // Binds the owning `DrmInvarContainerHost` before `Attach()`.
  void BindHost(DrmInvarContainerHost* host);

  bool Create(void* native_parent_view) override;
  void Destroy() override;
  void DropPartition(std::string_view partition) override;
  void Place(const DrmContainerBounds& bounds, bool visible) override;
  void Open(const DrmInvarOpen& open) override;
  void Close(uint64_t generation) override;
  void Command(uint64_t generation,
               DrmInvarCommand command,
               std::string_view url,
               double number) override;
  void SetCornerRadii(uint64_t generation,
                      const DrmCornerRadii& radii) override;
  void ReadCookiesForUrl(uint64_t generation,
                         uint64_t req_id,
                         std::string_view partition,
                         bool persistent,
                         std::string_view url) override;
  void DeleteCookies(uint64_t generation,
                     uint64_t req_id,
                     std::string_view partition,
                     bool persistent,
                     const std::vector<DrmCookieRecord>& cookies) override;
  void WriteCookies(uint64_t generation,
                    uint64_t req_id,
                    std::string_view partition,
                    bool persistent,
                    const std::vector<DrmCookieRecord>& cookies) override;
  void Unsupported(uint32_t what) override;
  void Post(std::function<void()> task) override;

 private:
  bool PushJson(const std::optional<std::string>& json);
  static void Invoke(void* host_ctx,
                     uint64_t req_id,
                     const char* method,
                     uint32_t method_len,
                     const char* params_json,
                     uint32_t params_len);
  static void OnInvarPrepared(int32_t surface_id,
                              uint64_t ticket,
                              int32_t how);
  void OnPrepared(uint64_t ticket, int32_t how);
  void OnPrepareFailOpenTimeout(uint64_t ticket);
  void ApplyPrepareAction(const DrmPrepareShowAction& act);
  void RegisterPreparedReceiver();
  void UnregisterPreparedReceiver();

  // Non-owning handles cleared on Destroy(); header stays offline-compilable.
  ZAN_DRM_RAW_PTR_EXCLUSION DrmInvarContainerHost* host_ = nullptr;
  ZAN_DRM_RAW_PTR_EXCLUSION ZanInvarLoader* loader_ = nullptr;
  ZAN_DRM_RAW_PTR_EXCLUSION void* native_parent_view_ = nullptr;
  ZAN_DRM_RAW_PTR_EXCLUSION void* native_view_ = nullptr;
  int32_t surface_id_ = 0;
  bool attached_ = false;
  bool destroying_ = false;
  struct PrepareTimerLink {
    ZAN_DRM_RAW_PTR_EXCLUSION ZanDrmInvarSurface* surface = nullptr;
  };
  void FlushPendingFocus();

  DrmPrepareShowMachine prepare_show_;
  std::shared_ptr<PrepareTimerLink> prepare_link_;
  bool prepared_registered_ = false;
  uint64_t pending_focus_generation_ = 0;
};

// Creates a `DrmInvarContainerHost` bound to a live `ZanDrmInvarSurface`.
std::unique_ptr<DrmInvarContainerHost> CreateZanDrmInvarContainerHost(
    DrmContainerBackend backend,
    uint32_t unsupported);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_INVAR_SURFACE_H_
