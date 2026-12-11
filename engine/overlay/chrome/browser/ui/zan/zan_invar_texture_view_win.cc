#include "chrome/browser/ui/zan/zan_invar_texture_view_win.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/time/time.h"
#include "base/win/scoped_handle.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "components/viz/common/frame_timing_details.h"
#include "components/viz/common/resources/shared_image_format.h"
#include "components/viz/common/resources/transferable_resource.h"
#include "content/public/browser/gpu_data_manager.h"
#include "gpu/command_buffer/client/context_support.h"
#include "gpu/command_buffer/client/shared_image_interface.h"
#include "gpu/command_buffer/common/shared_image_info.h"
#include "gpu/command_buffer/common/shared_image_usage.h"
#include "gpu/config/gpu_info.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/gpu/ganesh/GrTypes.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_type.h"
#include "ui/compositor/layer_with_external_texture.h"
#include "ui/gfx/color_space.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/gpu_memory_buffer_handle.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {
constexpr int kProbeDipW = 240, kProbeDipH = 160;
constexpr std::array<const char*, 4> kProbePatterns = {
    "black", "white", "premul", "srgb_probe"};
int32_t ScalePx(int dip, double s) {
  return std::max(1, static_cast<int32_t>(std::lround(dip * s)));
}
void ReleaseSlotViaLoader(const TextureFrameQuad& q) {
  auto* l = ZanInvarLoader::Get();
  if (l->is_loaded() && l->release_texture_slot())
    l->release_texture_slot()(q.surface_id, q.slot_idx, q.gen, q.frame_serial);
}
LuidSnapshot QueryChromiumHardwareLuid() {
  LuidSnapshot out;
  auto* gpu = content::GpuDataManager::GetInstance();
  if (!gpu || !gpu->HardwareAccelerationEnabled()) return out;
  const gpu::GPUInfo info = gpu->GetGPUInfo();
  out.hardware_enabled = true;
  out.uses_swiftshader = info.UsesSwiftShader();
  out.low = static_cast<uint32_t>(info.active_gpu().luid.LowPart);
  out.high = static_cast<int32_t>(info.active_gpu().luid.HighPart);
  return out;
}
}  // namespace

ZanInvarTextureViewWin::ZanInvarTextureViewWin(std::string surface_kind)
    : surface_kind_(std::move(surface_kind)) {
  SetCanProcessEventsWithinSubtree(false);
  SetPaintToLayer(ui::LAYER_WITH_EXTERNAL_TEXTURE);
  if (layer()) layer()->SetFillsBoundsOpaquely(false);
}

ZanInvarTextureViewWin::~ZanInvarTextureViewWin() {
  Detach();
  UnbindContextProvider();
}

bool ZanInvarTextureViewWin::AttachInvarSurfaceWithLuid(uint32_t low,
                                                        int32_t high) {
  auto* loader = ZanInvarLoader::Get();
  if (!loader->is_loaded() || !loader->attach_texture()) return false;
  const double scale = CurrentScaleFactor();
  const int32_t pw = ScalePx(width(), scale), ph = ScalePx(height(), scale);
  ZanInvarTextureVtable vt = {};
  vt.struct_size = sizeof(vt);
  vt.base.struct_size = sizeof(vt.base);
  vt.on_texture_ready = &ZanInvarTextureViewWin::OnInvarTextureReadyThunk;
  surface_id_ = loader->attach_texture()(
      surface_kind_.data(), static_cast<uint32_t>(surface_kind_.size()), pw, ph,
      scale, /*clear_bg=*/1, low, high, &vt, this);
  return surface_id_ > 0;
}

bool ZanInvarTextureViewWin::AttachIfSupported() {
  if (surface_id_ > 0) return true;
  auto* loader = ZanInvarLoader::Get();
  if (!loader->EnsureLoaded() || !loader->HasTextureSurfaceSupport()) return false;
  struct Ops {
    ZanInvarTextureViewWin* self;
    void BindContextProvider() { self->BindContextProvider(); }
    void UnbindContextProvider() { self->UnbindContextProvider(); }
    bool IsContextReady() const { return self->IsContextReady(); }
    LuidSnapshot QueryChromiumLuid() const { return QueryChromiumHardwareLuid(); }
    bool AttachWithLuid(uint32_t low, int32_t high) {
      return self->AttachInvarSurfaceWithLuid(low, high);
    }
  } ops{this};
  if (!BindAndVerifyAdapterBeforeAttach(ops)) {
    LOG(WARNING) << "[zan-tex] attach rejected (context/LUID/WARP); legacy";
    return false;
  }
  if (views::Widget* w = GetWidget()) {
    ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this), w);
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
  return true;
}

void ZanInvarTextureViewWin::PushSnapshot(const std::string& payload) {
  last_snapshot_ = payload;
  auto* l = ZanInvarLoader::Get();
  if (surface_id_ <= 0 || !l->is_loaded() || !l->push_snapshot()) return;
  l->push_snapshot()(surface_id_, payload.data(), static_cast<uint32_t>(payload.size()));
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}

void ZanInvarTextureViewWin::DetachInvarSurfaceOnly() {
  if (surface_id_ > 0) {
    const int32_t sid = surface_id_;
    surface_id_ = 0;
    if (auto* l = ZanInvarLoader::Get(); l->is_loaded() && l->detach()) l->detach()(sid);
  }
}

void ZanInvarTextureViewWin::Detach() {
  StopRecoveryTimer();
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
  ClearLayerTexture();
  slots_.Clear();
  DetachInvarSurfaceOnly();
}

void ZanInvarTextureViewWin::OnBoundsChanged(const gfx::Rect&) { SyncTextureSize(); }
void ZanInvarTextureViewWin::OnDeviceScaleFactorChanged(float old_s, float new_s) {
  views::View::OnDeviceScaleFactorChanged(old_s, new_s);
  SyncTextureSize();
}
void ZanInvarTextureViewWin::SyncTextureSize() {
  auto* l = ZanInvarLoader::Get();
  if (surface_id_ <= 0 || !l->is_loaded() || !l->resize_texture()) return;
  const double s = CurrentScaleFactor();
  l->resize_texture()(surface_id_, ScalePx(width(), s), ScalePx(height(), s), s);
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}
void ZanInvarTextureViewWin::VisibilityChanged(views::View*, bool visible) {
  auto* l = ZanInvarLoader::Get();
  if (surface_id_ <= 0 || !l->is_loaded() || !l->set_texture_visible()) return;
  if (!visible) ClearLayerTexture();
  l->set_texture_visible()(surface_id_, visible ? 1 : 0);
  if (visible) ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}
void ZanInvarTextureViewWin::RemovedFromWidget() {
  Detach();
  UnbindContextProvider();
  views::View::RemovedFromWidget();
}
bool ZanInvarTextureViewWin::IsContextReady() const {
  return context_provider_ && !context_provider_->IsLost() &&
         context_provider_->SharedImageInterface() != nullptr;
}
void ZanInvarTextureViewWin::BindContextProvider() {
  if (context_provider_) return;
  views::Widget* w = GetWidget();
  ui::Compositor* c = w ? w->GetCompositor() : nullptr;
  if (c && c->context_factory()) {
    context_provider_ = c->context_factory()->SharedMainThreadRasterContextProvider();
    if (context_provider_) {
      context_provider_->AddObserver(this);
      observing_context_ = true;
    }
  }
}
void ZanInvarTextureViewWin::UnbindContextProvider() {
  if (context_provider_ && observing_context_) context_provider_->RemoveObserver(this);
  observing_context_ = false;
  context_provider_.reset();
}
void ZanInvarTextureViewWin::ClearLayerTexture() {
  InvalidatePendingPresentations(recovery_);
  if (layer() && layer()->type() == ui::LAYER_WITH_EXTERNAL_TEXTURE)
    layer()->AsWithExternalTexture()->ClearTexture();
}
void ZanInvarTextureViewWin::UnbindLostProvider() {
  UnbindContextProvider();
  ClearLayerTexture();
  // Retire the dead Invar surface so recovery allocates a fresh 3-slot ring.
  DetachInvarSurfaceOnly();
}
void ZanInvarTextureViewWin::StartRecoveryTimer(int delay_ms) {
  recovery_timer_.Start(FROM_HERE, base::Milliseconds(delay_ms), this,
                        &ZanInvarTextureViewWin::AttemptRecovery);
}
void ZanInvarTextureViewWin::StopRecoveryTimer() { recovery_timer_.Stop(); }
void ZanInvarTextureViewWin::OnContextLost() {
  struct Ops {
    ZanInvarTextureViewWin* v;
    void UnbindLostProvider() { v->UnbindLostProvider(); }
    void StopRecoveryTimer() { v->StopRecoveryTimer(); }
    void StartRecoveryTimer(int ms) { v->StartRecoveryTimer(ms); }
  } ops{this};
  HandleContextLostForEpoch(slots_, recovery_, recovery_.context_epoch, ops);
  if (recovery_.halted) ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
}
void ZanInvarTextureViewWin::AttemptRecovery() {
  struct Ops {
    ZanInvarTextureViewWin* v;
    void UnbindLostProvider() { v->UnbindLostProvider(); }
    void StopRecoveryTimer() { v->StopRecoveryTimer(); }
    void StartRecoveryTimer(int ms) { v->StartRecoveryTimer(ms); }
    void BindContextProvider() { v->BindContextProvider(); }
    void UnbindContextProvider() { v->UnbindContextProvider(); }
    bool IsContextReady() const { return v->IsContextReady(); }
    LuidSnapshot QueryChromiumLuid() const { return QueryChromiumHardwareLuid(); }
    bool AttachWithLuid(uint32_t low, int32_t high) { return v->AttachInvarSurfaceWithLuid(low, high); }
    void RequestInvarRedraw() {
      if (!v->last_snapshot_.empty()) v->PushSnapshot(v->last_snapshot_);
      else ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(v));
    }
  } ops{this};
  AttemptBoundedRecovery(slots_, recovery_, ops);
  if (recovery_.halted) ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
}
double ZanInvarTextureViewWin::CurrentScaleFactor() const {
  const views::Widget* w = GetWidget();
  const ui::Compositor* c = w ? w->GetCompositor() : nullptr;
  return (c && c->device_scale_factor() > 0.0f) ? c->device_scale_factor() : 1.0;
}

// static
void ZanInvarTextureViewWin::OnInvarTextureReadyThunk(
    void* host_ctx, int32_t sid, int32_t slot, void* nt_handle, uint64_t gen,
    int32_t pw, int32_t ph, uint64_t serial) {
  auto* self = static_cast<ZanInvarTextureViewWin*>(host_ctx);
  if (!self || self->surface_id_ != sid || self->recovery_.halted ||
      self->recovery_.needs_rebind) {
    ReleaseSlotViaLoader({sid, slot, gen, serial});
    return;
  }
  const base::TimeTicks ready_ts = base::TimeTicks::Now();
  const uint64_t submitted_epoch = self->recovery_.context_epoch;
  struct Ops {
    ZanInvarTextureViewWin* self;
    uint64_t epoch;
    bool IsContextReady() const { return self->IsContextReady(); }
    void ReleaseInvarSlot(const TextureFrameQuad& q) { ReleaseSlotViaLoader(q); }
    scoped_refptr<gpu::ClientSharedImage> ImportSharedTexture(
        uintptr_t h, int32_t w, int32_t ht) {
      HANDLE dup = nullptr;
      if (!::DuplicateHandle(::GetCurrentProcess(), reinterpret_cast<HANDLE>(h),
                             ::GetCurrentProcess(), &dup, 0, FALSE,
                             DUPLICATE_SAME_ACCESS) || !dup) return nullptr;
      gfx::GpuMemoryBufferHandle gmb(gfx::DXGIHandle{base::win::ScopedHandle(dup)});
      gpu::SharedImageInfo info(viz::SinglePlaneFormat::kBGRA_8888, gfx::Size(w, ht),
                                gfx::ColorSpace::CreateSRGB(), kTopLeft_GrSurfaceOrigin,
                                kPremul_SkAlphaType, gpu::SHARED_IMAGE_USAGE_DISPLAY_READ,
                                "ZanInvarSharedTexture");
      auto si = self->context_provider_->SharedImageInterface()->CreateSharedImage(
          info, std::move(gmb));
      if (!si && !self->recovery_.ever_presented) {
        struct HaltOps {
          ZanInvarTextureViewWin* v;
          void StopRecoveryTimer() { v->StopRecoveryTimer(); }
          void UnbindLostProvider() { v->UnbindLostProvider(); }
        } h_ops{self};
        HaltTextureSurface(self->slots_, self->recovery_, h_ops);
        ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(self));
      }
      return si;
    }
    void SubmitAndSchedulePaint(const scoped_refptr<gpu::ClientSharedImage>& si,
                                const TextureFrameQuad& q, int32_t dw, int32_t dh) {
      if (!self->layer() || self->layer()->type() != ui::LAYER_WITH_EXTERNAL_TEXTURE) {
        ReleaseSlotViaLoader(q);
        return;
      }
      auto* sii = self->context_provider_->SharedImageInterface();
      sii->UpdateSharedImage(gpu::SyncToken(), si->mailbox());
      auto res = viz::TransferableResource::Make(
          si, viz::TransferableResource::ResourceSource::kUI, sii->GenVerifiedSyncToken());
      res.synchronization_type =
          viz::TransferableResource::SynchronizationType::kGpuCommandsCompleted;
      self->layer()->AsWithExternalTexture()->SetTransferableResource(
          res,
          base::BindOnce(
              [](scoped_refptr<gpu::ClientSharedImage> held,
                 scoped_refptr<viz::RasterContextProvider> prov,
                 base::WeakPtr<ZanInvarTextureViewWin> weak_self,
                 uint64_t frame_epoch, TextureFrameQuad quad,
                 const gpu::SyncToken& tok, bool is_lost) {
                if (tok.HasData()) {
                  held->EndDisplayCompositorAccess(tok);
                  held->UpdateDestructionSyncToken(tok);
                }
                using WinSlotLease = SlotLease<scoped_refptr<gpu::ClientSharedImage>,
                                               void (*)(const TextureFrameQuad&)>;
                struct DeferOps {
                  ZanInvarTextureViewWin* v;
                  viz::RasterContextProvider* p;
                  const gpu::SyncToken& t;
                  void OnRetiredAfterLost() {}
                  void UnbindLostProvider() { if (v) v->UnbindLostProvider(); }
                  void StopRecoveryTimer() { if (v) v->StopRecoveryTimer(); }
                  void StartRecoveryTimer(int ms) { if (v) v->StartRecoveryTimer(ms); }
                  bool CanSignalSyncToken() const { return p && !p->IsLost() && p->ContextSupport(); }
                  void SignalSyncToken(WinSlotLease lease) {
                    p->ContextSupport()->SignalSyncToken(t, base::BindOnce([](WinSlotLease) {}, std::move(lease)));
                  }
                } d_ops{weak_self.get(), prov.get(), tok};
                CompleteOrDeferTextureRelease(
                    weak_self ? &weak_self->slots_ : nullptr, std::move(held),
                    quad, tok.HasData(), is_lost, &ReleaseSlotViaLoader, d_ops,
                    weak_self ? &weak_self->recovery_ : nullptr, frame_epoch);
                if (weak_self && weak_self->recovery_.halted)
                  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(weak_self.get()));
              },
              si, self->context_provider_, self->weak_factory_.GetWeakPtr(), epoch, q),
          gfx::Size(dw, dh));
      self->recovery_.has_active_layer_resource = true;
      // SchedulePaint ONLY when Invar delivers a new frame (0 idle redraws).
      self->layer()->SchedulePaint(gfx::Rect(0, 0, dw, dh));
    }
  } ops{self, submitted_epoch};
  const bool ok = HandleTextureFrameReady(
      self->slots_,
      TextureFrameDesc{sid, slot, reinterpret_cast<uintptr_t>(nt_handle), gen, pw, ph,
                       serial, std::max(1, self->width()), std::max(1, self->height())},
      ops);
  if (ok) {
    const uint64_t pres_gen = self->recovery_.presentation_gen;
    if (views::Widget* w = self->GetWidget(); w && w->GetCompositor()) {
      w->GetCompositor()->RequestSuccessfulPresentationTimeForNextFrame(base::BindOnce(
          [](base::WeakPtr<ZanInvarTextureViewWin> weak_self, uint64_t ep,
             uint64_t pg, bool log_probe, uint64_t s, base::TimeTicks t,
             const viz::FrameTimingDetails& d) {
            if (weak_self) MarkPresentedForEpoch(weak_self->recovery_, ep, pg);
            if (log_probe) {
              LOG(INFO) << "[zan-tex-probe] next_present serial=" << s
                        << " next_present_after_ready_us="
                        << (d.presentation_feedback.timestamp - t).InMicroseconds();
            }
          },
          self->weak_factory_.GetWeakPtr(), submitted_epoch, pres_gen,
          self->surface_kind_ == "tex_probe", serial, ready_ts));
    }
  }
}

BEGIN_METADATA(ZanInvarTextureViewWin)
END_METADATA

ZanWinTextureProbeHost::ZanWinTextureProbeHost(views::Widget* parent) {
  if (!parent || !IsWinTextureProbeEnabled()) return;
  views::Widget::InitParams p(views::Widget::InitParams::CLIENT_OWNS_WIDGET,
                              views::Widget::InitParams::TYPE_POPUP);
  p.activatable = views::Widget::InitParams::Activatable::kNo;
  p.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  p.accept_events = false;
  p.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  p.parent = parent->GetNativeView();
  const gfx::Rect wb = parent->GetWindowBoundsInScreen();
  p.bounds = gfx::Rect(wb.x() + 40, wb.y() + 40, kProbeDipW, kProbeDipH);
  p.name = "ZanWinTextureProbe";
  widget_ = std::make_unique<views::Widget>();
  widget_->Init(std::move(p));
  auto view = std::make_unique<ZanInvarTextureViewWin>("tex_probe");
  view->SetBounds(0, 0, kProbeDipW, kProbeDipH);
  view_ = widget_->SetContentsView(std::move(view));
  if (!view_->AttachIfSupported()) { view_ = nullptr; widget_.reset(); return; }
  widget_->ShowInactive();
  if (const std::string mode = GetWinTextureProbeMode(); mode == "cycle") {
    AdvanceCyclePattern();
    cycle_timer_.Start(FROM_HERE, base::Milliseconds(750), this,
                       &ZanWinTextureProbeHost::AdvanceCyclePattern);
  } else {
    view_->PushSnapshot(mode);
  }
}

ZanWinTextureProbeHost::~ZanWinTextureProbeHost() {
  cycle_timer_.Stop();
  if (view_) { view_->Detach(); view_ = nullptr; }
  if (widget_) { widget_->CloseNow(); widget_.reset(); }
}

void ZanWinTextureProbeHost::AdvanceCyclePattern() {
  if (!view_) return;
  view_->PushSnapshot(kProbePatterns.at(cycle_index_++ % kProbePatterns.size()));
}

}  // namespace zan
