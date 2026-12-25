#include "chrome/browser/ui/zan/zan_drm_invar_surface.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_drm_invar_wire.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"

namespace zan {
namespace {

const DrmInvarWireOptions& ProductionWireOptions() {
  static const DrmInvarWireOptions* const kOptions = [] {
    auto* options = new DrmInvarWireOptions();
    options->normalize_partition_site = [](std::string_view host) -> std::string {
      return net::registry_controlled_domains::GetDomainAndRegistry(
          host, net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
    };
    return options;
  }();
  return *kOptions;
}

// In-process loader for Windows WebView2 child HWNDs (`zan_invar_shell.dll`).
// On macOS, `ZanInvarLoader::Get()->EnsureLoaded()` intentionally returns
// false (macOS chrome runs Invar in a remote GPU process), so `Create()` fails
// open cleanly until macOS's dedicated container route lands.
ZanInvarLoader* ResolveDrmLoader() {
  return ZanInvarLoader::Get();
}

// Defensive guard against Invar surface-ID recycling if the surface closed
// itself before `Destroy()` / `PushJson()` ran.
bool SurfaceStillOwned(ZanInvarLoader* loader, int32_t id, void* view) {
  return loader && id > 0 && view &&
         (!loader->native_view() || loader->native_view()(id) == view);
}

}  // namespace

ZanDrmInvarSurface::ZanDrmInvarSurface() = default;

ZanDrmInvarSurface::~ZanDrmInvarSurface() {
  Destroy();
}

void ZanDrmInvarSurface::BindHost(DrmInvarContainerHost* host) {
  host_ = host;
}

bool ZanDrmInvarSurface::Create(void* native_parent_view) {
  if (destroying_ || attached_ || !native_parent_view || !host_) {
    return false;
  }
  ZanInvarLoader* loader = ResolveDrmLoader();
  if (!loader || !loader->EnsureLoaded()) {
    return false;
  }
  if (!DrmInvarSurfaceCapsReady(loader->capabilities(),
                                loader->attach_ex() != nullptr,
                                loader->detach() != nullptr,
                                loader->push_snapshot() != nullptr,
                                loader->native_view() != nullptr)) {
    return false;
  }
  static constexpr ZanInvarHostVtable kHost = {
      sizeof(ZanInvarHostVtable),
      0,
      &ZanDrmInvarSurface::Invoke,
      nullptr,
      nullptr,
  };
  const int32_t id = loader->attach_ex()(
      kDrmInvarSurfaceKind.data(),
      static_cast<uint32_t>(kDrmInvarSurfaceKind.size()),
      /*clear_bg=*/0,
      /*flags=*/0,
      &kHost,
      this);
  if (id <= 0) {
    return false;
  }
  void* native_view = loader->native_view()(id);
  if (!native_view ||
      !AttachDrmInvarViewPlatform(native_parent_view, native_view)) {
    destroying_ = true;
    if (native_view) {
      DetachDrmInvarViewPlatform(native_parent_view, native_view);
    }
    loader->detach()(id);
    destroying_ = false;
    return false;
  }
  loader_ = loader;
  native_parent_view_ = native_parent_view;
  native_view_ = native_view;
  surface_id_ = id;
  attached_ = true;
  destroying_ = false;
  return true;
}

void ZanDrmInvarSurface::Destroy() {
  destroying_ = true;
  host_ = nullptr;
  if (!attached_) {
    return;
  }
  attached_ = false;
  ZanInvarLoader* loader = loader_;
  void* parent = native_parent_view_;
  void* view = native_view_;
  const int32_t id = surface_id_;
  loader_ = nullptr;
  native_parent_view_ = nullptr;
  native_view_ = nullptr;
  surface_id_ = 0;
  DetachDrmInvarViewPlatform(parent, view);
  if (loader && loader->detach() && SurfaceStillOwned(loader, id, view)) {
    loader->detach()(id);
  }
}

void ZanDrmInvarSurface::DropPartition(std::string_view partition) {
  PushJson(SerializeDrmInvarDropPartition(partition));
}

void ZanDrmInvarSurface::Place(const DrmContainerBounds& bounds, bool visible) {
  if (!attached_) {
    return;
  }
  PlaceDrmInvarViewPlatform(native_parent_view_, native_view_, bounds, visible);
}

void ZanDrmInvarSurface::Open(const DrmInvarOpen& open) {
  if (!PushJson(SerializeDrmInvarOpen(open)) && host_ && !destroying_) {
    host_->OnSurfaceActivated(open.generation, /*ok=*/false,
                              "wire_encode_failed");
  }
}

void ZanDrmInvarSurface::Close(uint64_t generation) {
  PushJson(SerializeDrmInvarClose(generation));
}

void ZanDrmInvarSurface::Command(uint64_t generation,
                                 DrmInvarCommand command,
                                 std::string_view url,
                                 double number) {
  PushJson(SerializeDrmInvarCommand(generation, command, url, number));
}

void ZanDrmInvarSurface::ReadCookiesForUrl(uint64_t generation,
                                           uint64_t req_id,
                                           std::string_view partition,
                                           bool persistent,
                                           std::string_view url) {
  // Pre-open reconciliation (`DrmInitialCookies`) only compares cookie
  // identity plus `Secure`/`HttpOnly`; omit secret values on the wire.
  if (!PushJson(SerializeDrmInvarReadCookiesForUrl(
          generation, req_id, partition, persistent, url,
          /*include_values=*/false)) &&
      host_ && !destroying_) {
    host_->OnSurfaceCookiesRead(generation, req_id, /*ok=*/false, {});
  }
}

void ZanDrmInvarSurface::DeleteCookies(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    const std::vector<DrmCookieRecord>& cookies) {
  if (!PushJson(SerializeDrmInvarDeleteCookies(generation, req_id, partition,
                                               persistent, cookies)) &&
      host_ && !destroying_) {
    host_->OnSurfaceCookiesDeleted(generation, req_id, /*ok=*/false, {});
  }
}

void ZanDrmInvarSurface::WriteCookies(
    uint64_t generation,
    uint64_t req_id,
    std::string_view partition,
    bool persistent,
    const std::vector<DrmCookieRecord>& cookies) {
  if (!PushJson(SerializeDrmInvarWriteCookies(generation, req_id, partition,
                                              persistent, cookies)) &&
      host_ && !destroying_) {
    host_->OnSurfaceCookiesWritten(generation, req_id, /*ok=*/false, {});
  }
}

void ZanDrmInvarSurface::Unsupported(uint32_t what) {
  VLOG(1) << "DRM Invar surface unsupported bit=" << what;
}

void ZanDrmInvarSurface::Post(std::function<void()> task) {
  if (!task || !base::SequencedTaskRunner::HasCurrentDefault()) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce([](std::function<void()> fn) { fn(); }, std::move(task)));
}

bool ZanDrmInvarSurface::PushJson(const std::optional<std::string>& json) {
  if (!attached_ || !json || !loader_ || !loader_->push_snapshot() ||
      !SurfaceStillOwned(loader_, surface_id_, native_view_) ||
      json->size() > UINT32_MAX) {
    return false;
  }
  loader_->push_snapshot()(surface_id_, json->data(),
                           static_cast<uint32_t>(json->size()));
  return true;
}

// static
void ZanDrmInvarSurface::Invoke(void* host_ctx,
                                uint64_t /*req_id*/,
                                const char* method,
                                uint32_t method_len,
                                const char* params_json,
                                uint32_t params_len) {
  auto* self = static_cast<ZanDrmInvarSurface*>(host_ctx);
  if (!self || self->destroying_ || !self->attached_ || !self->host_ ||
      !method || !params_json || method_len > kDrmInvarMaxInvokeMethodBytes ||
      params_len > kDrmInvarMaxPagePayloadBytes) {
    return;
  }
  // Construct `std::string(ptr, len)` rather than `std::string_view(ptr, len)`:
  // LLVM 24 `-Werror,-Wunsafe-buffer-usage-in-container` rejects two-arg
  // `string_view(const char*, size_t)`.
  const std::string method_str(method, method_len);
  const std::string params_str(params_json, params_len);
  DispatchDrmInvarInvoke(method_str, params_str, *self->host_,
                         ProductionWireOptions());
}

std::unique_ptr<DrmInvarContainerHost> CreateZanDrmInvarContainerHost(
    DrmContainerBackend backend,
    uint32_t unsupported) {
  auto surface = std::make_unique<ZanDrmInvarSurface>();
  ZanDrmInvarSurface* raw = surface.get();
  auto host = std::make_unique<DrmInvarContainerHost>(
      std::move(surface), backend, unsupported);
  raw->BindHost(host.get());
  return host;
}

}  // namespace zan
