#include "chrome/browser/ui/zan/zan_drm_invar_surface.h"

#include <algorithm>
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
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_drm_invar_wire.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"

namespace zan {
namespace {

std::vector<ZanDrmInvarSurface*>& LivePreparedSurfaces() {
  static auto* surfaces = new std::vector<ZanDrmInvarSurface*>();
  return *surfaces;
}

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
// itself before `Destroy()` / `PushJson()` / `prepare_show()` ran.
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
      /*clear_bg=*/kDrmInvarSurfaceClearBg,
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
  prepare_link_ = std::make_shared<PrepareTimerLink>();
  prepare_link_->surface = this;
  pending_focus_generation_ = 0;
  RegisterPreparedReceiver();
  return true;
}

void ZanDrmInvarSurface::Destroy() {
  destroying_ = true;
  host_ = nullptr;
  if (!attached_) {
    return;
  }
  const DrmPrepareShowAction detach_act = prepare_show_.OnDetach();
  pending_focus_generation_ = 0;
  if (prepare_link_) {
    prepare_link_->surface = nullptr;
    prepare_link_.reset();
  }
  UnregisterPreparedReceiver();
  attached_ = false;
  ZanInvarLoader* loader = loader_;
  void* parent = native_parent_view_;
  void* view = native_view_;
  const int32_t id = surface_id_;
  loader_ = nullptr;
  native_parent_view_ = nullptr;
  native_view_ = nullptr;
  surface_id_ = 0;
  const bool owned = SurfaceStillOwned(loader, id, view);
  if (owned && detach_act.cancel_old_ticket && detach_act.old_ticket != 0 &&
      loader && loader->cancel_prepare()) {
    loader->cancel_prepare()(id, detach_act.old_ticket);
  }
  if (owned) {
    DetachDrmInvarViewPlatform(parent, view);
    if (loader && loader->detach()) {
      loader->detach()(id);
    }
  }
}

void ZanDrmInvarSurface::DropPartition(std::string_view partition) {
  PushJson(SerializeDrmInvarDropPartition(partition));
}

void ZanDrmInvarSurface::RegisterPreparedReceiver() {
  if (prepared_registered_ || !loader_ || !loader_->HasPrepareShowSupport()) {
    return;
  }
  loader_->set_prepared_callback()(&ZanDrmInvarSurface::OnInvarPrepared);
  LivePreparedSurfaces().push_back(this);
  prepared_registered_ = true;
}

void ZanDrmInvarSurface::UnregisterPreparedReceiver() {
  if (!prepared_registered_) {
    return;
  }
  auto& live = LivePreparedSurfaces();
  live.erase(std::remove(live.begin(), live.end(), this), live.end());
  prepared_registered_ = false;
}

// static
void ZanDrmInvarSurface::OnInvarPrepared(int32_t surface_id,
                                         uint64_t ticket,
                                         int32_t how) {
  auto& live = LivePreparedSurfaces();
  for (ZanDrmInvarSurface* surface : live) {
    if (surface && surface->attached_ && surface->surface_id_ == surface_id) {
      surface->OnPrepared(ticket, how);
      return;
    }
  }
}

void ZanDrmInvarSurface::OnPrepared(uint64_t ticket, int32_t how) {
  if (!attached_ || destroying_) {
    return;
  }
  ApplyPrepareAction(prepare_show_.OnPrepared(ticket, how));
}

void ZanDrmInvarSurface::OnPrepareFailOpenTimeout(uint64_t ticket) {
  if (!attached_ || destroying_) {
    return;
  }
  ApplyPrepareAction(prepare_show_.OnFailOpenTimeout(ticket));
}

void ZanDrmInvarSurface::FlushPendingFocus() {
  if (pending_focus_generation_ == 0 || !attached_ || destroying_) {
    return;
  }
  const uint64_t gen = pending_focus_generation_;
  pending_focus_generation_ = 0;
  PushJson(SerializeDrmInvarCommand(gen, DrmInvarCommand::kFocus, "", 0.0));
}

void ZanDrmInvarSurface::ApplyPrepareAction(const DrmPrepareShowAction& act) {
  const bool owned = SurfaceStillOwned(loader_, surface_id_, native_view_);
  if (owned && act.cancel_old_ticket && act.old_ticket != 0 && loader_ &&
      loader_->cancel_prepare()) {
    loader_->cancel_prepare()(surface_id_, act.old_ticket);
  }
  if (owned && act.resize_hidden) {
    PlaceDrmInvarViewPlatform(native_parent_view_, native_view_,
                              prepare_show_.bounds(), /*visible=*/false);
  }
  if (act.request_prepare) {
    uint64_t ticket = 0;
    prepare_show_.BeginPrepareCall();
    if (owned && loader_ && loader_->prepare_show()) {
      ticket = loader_->prepare_show()(surface_id_);
    }
    const DrmPrepareShowAction post = prepare_show_.EndPrepareCall(ticket);
    if (post.cancel_old_ticket && post.old_ticket != 0 &&
        SurfaceStillOwned(loader_, surface_id_, native_view_) && loader_ &&
        loader_->cancel_prepare()) {
      loader_->cancel_prepare()(surface_id_, post.old_ticket);
    }
    if (post.arm_timer && ticket != 0) {
      if (prepare_link_ && base::SequencedTaskRunner::HasCurrentDefault()) {
        // Bind only the shared link (never `base::Unretained(this)`) so
        // destroying the surface before the 150ms timer fires is BRP-clean.
        std::shared_ptr<PrepareTimerLink> link = prepare_link_;
        base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
            FROM_HERE,
            base::BindOnce(
                [](std::shared_ptr<PrepareTimerLink> l,
                   uint64_t expected_ticket) {
                  if (l && l->surface) {
                    l->surface->OnPrepareFailOpenTimeout(expected_ticket);
                  }
                },
                std::move(link), ticket),
            base::Milliseconds(kDrmPrepareShowFailOpenMs));
      } else {
        // No task runner to enforce the fail-open deadline: reveal now.
        ApplyPrepareAction(prepare_show_.OnFailOpenTimeout(ticket));
      }
    }
    if (post.show_now && SurfaceStillOwned(loader_, surface_id_, native_view_)) {
      PlaceDrmInvarViewPlatform(native_parent_view_, native_view_,
                                prepare_show_.bounds(), /*visible=*/true);
      FlushPendingFocus();
    }
    return;
  }
  if (act.hide_now) {
    pending_focus_generation_ = 0;
    if (owned) {
      PlaceDrmInvarViewPlatform(native_parent_view_, native_view_,
                                prepare_show_.bounds(), /*visible=*/false);
    }
  } else if (act.show_now && owned) {
    PlaceDrmInvarViewPlatform(native_parent_view_, native_view_,
                              prepare_show_.bounds(), /*visible=*/true);
    FlushPendingFocus();
  }
}

void ZanDrmInvarSurface::Place(const DrmContainerBounds& bounds, bool visible) {
  if (!attached_) {
    return;
  }
  const bool can_prepare =
      prepared_registered_ && loader_ && loader_->HasPrepareShowSupport();
  ApplyPrepareAction(prepare_show_.OnPlace(bounds, visible, can_prepare));
}

void ZanDrmInvarSurface::Open(const DrmInvarOpen& open) {
  pending_focus_generation_ = 0;
  if (!PushJson(SerializeDrmInvarOpen(open)) && host_ && !destroying_) {
    host_->OnSurfaceActivated(open.generation, /*ok=*/false,
                              "wire_encode_failed");
  }
}

void ZanDrmInvarSurface::Close(uint64_t generation) {
  pending_focus_generation_ = 0;
  PushJson(SerializeDrmInvarClose(generation));
}

void ZanDrmInvarSurface::Command(uint64_t generation,
                                 DrmInvarCommand command,
                                 std::string_view url,
                                 double number) {
  if (command == DrmInvarCommand::kFocus &&
      prepare_show_.phase() == DrmPrepareShowPhase::kPreparing) {
    // Invar discards focus requests while the child HWND is still hidden
    // awaiting `prepare_show`; queue and flush on reveal.
    pending_focus_generation_ = generation;
    return;
  }
  PushJson(SerializeDrmInvarCommand(generation, command, url, number));
}

void ZanDrmInvarSurface::SetCornerRadii(uint64_t generation,
                                        const DrmCornerRadii& radii) {
  PushJson(SerializeDrmInvarCornerRadii(generation, radii));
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
