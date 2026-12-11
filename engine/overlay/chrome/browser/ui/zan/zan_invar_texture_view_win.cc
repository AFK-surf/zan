#include "chrome/browser/ui/zan/zan_invar_texture_view_win.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/task/sequenced_task_runner.h"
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
int32_t ScalePx(int dip, double scale) {
  return std::max(1, static_cast<int32_t>(std::lround(dip * scale)));
}
bool ReleaseSlotViaLoader(const TextureFrameQuad& q) {
  auto* l = ZanInvarLoader::Get();
  return !l->is_loaded() || !l->release_texture_slot() ||
         l->release_texture_slot()(q.surface_id, q.slot_idx, q.gen,
                                   q.frame_serial) != 0;
}
bool GetVerifiedChromiumHardwareLuid(uint32_t* out_low, int32_t* out_high) {
  auto* gpu = content::GpuDataManager::GetInstance();
  if (!gpu || !gpu->HardwareAccelerationEnabled()) return false;
  const gpu::GPUInfo info = gpu->GetGPUInfo();
  if (info.UsesSwiftShader()) return false;
  const CHROME_LUID luid = info.active_gpu().luid;
  if (luid.LowPart == 0u && luid.HighPart == 0) return false;
  *out_low = static_cast<uint32_t>(luid.LowPart);
  *out_high = static_cast<int32_t>(luid.HighPart);
  return true;
}
}  // namespace

ZanInvarTextureViewWin::ZanInvarTextureViewWin(std::string surface_kind)
    : surface_kind_(std::move(surface_kind)),
      dead_fence_flushers_(
          std::make_shared<base::flat_map<uint64_t, base::OnceClosure>>()) {
  SetCanProcessEventsWithinSubtree(false);
  SetPaintToLayer(ui::LAYER_WITH_EXTERNAL_TEXTURE);
  if (layer()) layer()->SetFillsBoundsOpaquely(false);
}

ZanInvarTextureViewWin::~ZanInvarTextureViewWin() {
  Detach();
  UnbindContextProvider();
}

bool ZanInvarTextureViewWin::AttachIfSupported() {
  if (controller_) return true;
  auto* loader = ZanInvarLoader::Get();
  uint32_t luid_low = 0;
  int32_t luid_high = 0;
  if (!loader->EnsureLoaded() || !loader->HasTextureSurfaceSupport() ||
      !GetVerifiedChromiumHardwareLuid(&luid_low, &luid_high)) {
    LOG(WARNING) << "[zan-tex] prereq missing (DLL, GPU, or zero LUID); legacy";
    return false;
  }
  BindContextProvider();
  if (!IsContextReady()) {
    LOG(WARNING) << "[zan-tex] SharedMainThreadRasterContextProvider null";
    UnbindContextProvider();
    return false;
  }
  const double scale = CurrentScaleFactor();
  const int32_t pw = ScalePx(width(), scale), ph = ScalePx(height(), scale);
  ZanInvarTextureVtable vtable = {};
  vtable.struct_size = sizeof(ZanInvarTextureVtable);
  vtable.base.struct_size = sizeof(ZanInvarHostVtable);
  vtable.on_texture_ready = &ZanInvarTextureViewWin::OnInvarTextureReadyThunk;
  const int32_t sid = loader->attach_texture()(
      surface_kind_.data(), static_cast<uint32_t>(surface_kind_.size()), pw, ph,
      scale, /*clear_bg=*/1, luid_low, luid_high, &vtable, this);
  if (sid <= 0) {
    LOG(WARNING) << "[zan-tex] attach_texture rejected (LUID mismatch or WARP)";
    UnbindContextProvider();
    return false;
  }
  controller_ = std::make_unique<TextureSurfaceController>(sid, this);
  controller_->accounting()->on_finalized = [sid](const TextureAccounting& a) {
    LOG(INFO) << "[zan-tex] finalized sid=" << sid << " ready=" << a.ready_frames
              << " submitted=" << a.submitted_frames << " returned=" << a.returned_frames
              << " outstanding=" << a.outstanding_releases
              << " imported_si=" << a.imported_shared_images
              << " destroyed_si=" << a.destroyed_shared_images;
  };
  if (views::Widget* w = GetWidget()) {
    ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this), w);
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
  LOG(INFO) << "[zan-tex] attached sid=" << sid << " kind=" << surface_kind_
            << " px=" << pw << "x" << ph << " scale=" << scale
            << " luid=" << luid_high << ":" << luid_low;
  return true;
}

void ZanInvarTextureViewWin::PushSnapshot(const std::string& payload) {
  auto* l = ZanInvarLoader::Get();
  if (!controller_ || !l->is_loaded() || !l->push_snapshot()) return;
  l->push_snapshot()(controller_->surface_id(), payload.data(),
                     static_cast<uint32_t>(payload.size()));
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}

void ZanInvarTextureViewWin::Detach() {
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
  if (controller_) {
    const int32_t sid = controller_->surface_id();
    controller_->Detach();
    controller_.reset();
    if (auto* l = ZanInvarLoader::Get(); l->is_loaded() && l->detach()) l->detach()(sid);
  }
  shared_images_.clear();
}

void ZanInvarTextureViewWin::OnBoundsChanged(const gfx::Rect&) { SyncTextureSize(); }
void ZanInvarTextureViewWin::OnDeviceScaleFactorChanged(float, float) { SyncTextureSize(); }

void ZanInvarTextureViewWin::SyncTextureSize() {
  auto* l = ZanInvarLoader::Get();
  if (!controller_ || !l->is_loaded() || !l->resize_texture()) return;
  const double s = CurrentScaleFactor();
  l->resize_texture()(controller_->surface_id(), ScalePx(width(), s),
                      ScalePx(height(), s), s);
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}

void ZanInvarTextureViewWin::VisibilityChanged(views::View*, bool is_visible) {
  auto* l = ZanInvarLoader::Get();
  if (!controller_ || !l->is_loaded() || !l->set_texture_visible()) return;
  if (!is_visible) ClearLayerTexture();
  l->set_texture_visible()(controller_->surface_id(), is_visible ? 1 : 0);
  if (is_visible) ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}

void ZanInvarTextureViewWin::RemovedFromWidget() {
  Detach();
  UnbindContextProvider();
  views::View::RemovedFromWidget();
}

void ZanInvarTextureViewWin::OnContextLost() {
  LOG(WARNING) << "[zan-tex] RasterContextProvider lost";
  UnbindContextProvider();
  if (!controller_) return;
  controller_->OnContextLost();
  if (controller_->state() == TextureSurfaceState::kHaltedBlank) {
    LOG(ERROR) << "[zan-tex] halted blank (import failure or consecutive losses)";
  }
}

bool ZanInvarTextureViewWin::IsContextReady() {
  return context_provider_ && !context_provider_->IsLost() &&
         context_provider_->SharedImageInterface() &&
         context_provider_->ContextSupport();
}

bool ZanInvarTextureViewWin::TryReacquireContext() {
  UnbindContextProvider();
  auto* l = ZanInvarLoader::Get();
  uint32_t luid_low = 0;
  int32_t luid_high = 0;
  if (!l->is_loaded() || !l->verify_adapter_luid() ||
      !GetVerifiedChromiumHardwareLuid(&luid_low, &luid_high) ||
      !l->verify_adapter_luid()(luid_low, luid_high)) {
    LOG(WARNING) << "[zan-tex] rebind rejected: GPU/LUID mismatch or software";
    return false;
  }
  BindContextProvider();
  return IsContextReady();
}

SharedImageId ZanInvarTextureViewWin::ImportSharedTexture(
    uintptr_t nt_handle, int32_t pw, int32_t ph) {
  if (!IsContextReady() || nt_handle == 0) return 0;
  HANDLE dup = nullptr;
  if (!::DuplicateHandle(::GetCurrentProcess(), reinterpret_cast<HANDLE>(nt_handle),
                         ::GetCurrentProcess(), &dup, 0, FALSE,
                         DUPLICATE_SAME_ACCESS) || !dup) {
    LOG(ERROR) << "[zan-tex] DuplicateHandle failed err=" << ::GetLastError();
    return 0;
  }
  gfx::GpuMemoryBufferHandle gmb(gfx::DXGIHandle{base::win::ScopedHandle(dup)});
  gpu::SharedImageInfo info(viz::SinglePlaneFormat::kBGRA_8888, gfx::Size(pw, ph),
                            gfx::ColorSpace::CreateSRGB(), kTopLeft_GrSurfaceOrigin,
                            kPremul_SkAlphaType, gpu::SHARED_IMAGE_USAGE_DISPLAY_READ,
                            "ZanInvarSharedTexture");
  auto si = context_provider_->SharedImageInterface()->CreateSharedImage(
      info, std::move(gmb));
  if (!si) {
    LOG(ERROR) << "[zan-tex] CreateSharedImage null " << pw << "x" << ph;
    return 0;
  }
  const SharedImageId id = ++next_si_id_;
  shared_images_.emplace(id, std::move(si));
  return id;
}

void ZanInvarTextureViewWin::SubmitSharedImageFrame(
    SharedImageId si_id, const TextureFrameQuad& quad, int32_t dip_w,
    int32_t dip_h, FrameReleaseDoneCallback on_done) {
  auto it = shared_images_.find(si_id);
  if (it == shared_images_.end() || !IsContextReady() || !layer() ||
      layer()->type() != ui::LAYER_WITH_EXTERNAL_TEXTURE) {
    ReleaseSlotViaLoader(quad);
    on_done(false, true);
    return;
  }
  auto* sii = context_provider_->SharedImageInterface();
  sii->UpdateSharedImage(gpu::SyncToken(), it->second->mailbox());
  auto res = viz::TransferableResource::Make(
      it->second, viz::TransferableResource::ResourceSource::kUI,
      sii->GenVerifiedSyncToken());
  res.synchronization_type =
      viz::TransferableResource::SynchronizationType::kGpuCommandsCompleted;
  const uint64_t fence_id = ++next_fence_id_;
  layer()->AsWithExternalTexture()->SetTransferableResource(
      res,
      base::BindOnce(
          [](scoped_refptr<gpu::ClientSharedImage> si,
             scoped_refptr<viz::RasterContextProvider> prov,
             std::shared_ptr<base::flat_map<uint64_t, base::OnceClosure>> flush_map,
             uint64_t fid, TextureFrameQuad q, FrameReleaseDoneCallback done,
             const gpu::SyncToken& rel_tok, bool is_lost) {
            if (rel_tok.HasData()) {
              si->EndDisplayCompositorAccess(rel_tok);
              si->UpdateDestructionSyncToken(rel_tok);
            }
            if (is_lost || !rel_tok.HasData() || !prov || prov->IsLost() ||
                !prov->ContextSupport()) {
              ReleaseSlotViaLoader(q);
              done(false, is_lost);
              return;
            }
            auto finished = std::make_shared<bool>(false);
            auto complete = [finished, flush_map, fid, si, q, done](bool ok, bool lost) {
              if (*finished) return;
              *finished = true;
              flush_map->erase(fid);
              ReleaseSlotViaLoader(q);
              done(ok, lost);
            };
            flush_map->emplace(
                fid, base::BindOnce([](decltype(complete) fn) { fn(false, true); }, complete));
            prov->ContextSupport()->SignalSyncToken(
                rel_tok, base::BindOnce([](decltype(complete) fn) { fn(true, false); }, complete));
          },
          it->second, context_provider_, dead_fence_flushers_, fence_id, quad,
          std::move(on_done)),
      gfx::Size(dip_w, dip_h));
}

void ZanInvarTextureViewWin::SchedulePaintFullCard(int32_t w, int32_t h) {
  if (layer()) layer()->SchedulePaint(gfx::Rect(0, 0, w, h));
}
void ZanInvarTextureViewWin::ClearLayerTexture() {
  if (layer() && layer()->type() == ui::LAYER_WITH_EXTERNAL_TEXTURE) {
    layer()->AsWithExternalTexture()->ClearTexture();
  }
}
void ZanInvarTextureViewWin::FlushDeadContextFences() {
  auto pending = std::move(*dead_fence_flushers_);
  dead_fence_flushers_->clear();
  for (auto& [id, cb] : pending) {
    if (cb) std::move(cb).Run();
  }
}
void ZanInvarTextureViewWin::DestroySharedImage(SharedImageId si) { shared_images_.erase(si); }
bool ZanInvarTextureViewWin::ReleaseInvarSlot(const TextureFrameQuad& q) {
  return ReleaseSlotViaLoader(q);
}
void ZanInvarTextureViewWin::RequestInvarRedraw() {
  if (auto* l = ZanInvarLoader::Get(); l->is_loaded() && l->request_texture_frame()) {
    l->request_texture_frame()();
  }
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}
void ZanInvarTextureViewWin::ScheduleContextRecovery() {
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(
                     [](base::WeakPtr<ZanInvarTextureViewWin> self) {
                       if (self && self->controller_) {
                         self->controller_->TryRecoverFromContextLoss(true);
                       }
                     },
                     weak_factory_.GetWeakPtr()));
}

// static
void ZanInvarTextureViewWin::OnInvarTextureReadyThunk(
    void* host_ctx, int32_t sid, int32_t slot, void* nt_handle, uint64_t gen,
    int32_t pw, int32_t ph, uint64_t serial) {
  auto* self = static_cast<ZanInvarTextureViewWin*>(host_ctx);
  if (!self) return;
  if (!self->controller_) { ReleaseSlotViaLoader({sid, slot, gen, serial}); return; }
  const base::TimeTicks ready_ts = base::TimeTicks::Now();
  const bool ok = self->controller_->OnFrameReady(TextureFrameDesc{
      sid, slot, reinterpret_cast<uintptr_t>(nt_handle), gen, pw, ph, serial,
      std::max(1, self->width()), std::max(1, self->height())});
  if (self->surface_kind_ == "tex_probe" && ok) {
    if (views::Widget* w = self->GetWidget(); w && w->GetCompositor()) {
      w->GetCompositor()->RequestSuccessfulPresentationTimeForNextFrame(base::BindOnce(
          [](uint64_t s, base::TimeTicks t, const viz::FrameTimingDetails& d) {
            LOG(INFO) << "[zan-tex-probe] next_present serial=" << s
                      << " next_present_after_ready_us="
                      << (d.presentation_feedback.timestamp - t).InMicroseconds();
          },
          serial, ready_ts));
    }
    if (self->controller_->counters().ready_frames <= 12) {
      LOG(INFO) << "[zan-tex-probe] ready=" << self->controller_->counters().ready_frames
                << " slot=" << slot << " gen=" << gen << " serial=" << serial
                << " px=" << pw << "x" << ph
                << " returned=" << self->controller_->counters().returned_frames;
    }
  }
}

void ZanInvarTextureViewWin::BindContextProvider() {
  if (context_provider_) return;
  views::Widget* w = GetWidget();
  ui::Compositor* c = w ? w->GetCompositor() : nullptr;
  if (!c || !c->context_factory()) return;
  context_provider_ = c->context_factory()->SharedMainThreadRasterContextProvider();
  if (context_provider_) {
    context_provider_->AddObserver(this);
    observing_context_ = true;
  }
}
void ZanInvarTextureViewWin::UnbindContextProvider() {
  if (context_provider_ && observing_context_) context_provider_->RemoveObserver(this);
  observing_context_ = false;
  context_provider_.reset();
}
double ZanInvarTextureViewWin::CurrentScaleFactor() const {
  const views::Widget* w = GetWidget();
  const ui::Compositor* c = w ? w->GetCompositor() : nullptr;
  return (c && c->device_scale_factor() > 0.0f) ? static_cast<double>(c->device_scale_factor()) : 1.0;
}

BEGIN_METADATA(ZanInvarTextureViewWin)
END_METADATA

ZanWinTextureProbeHost::ZanWinTextureProbeHost(views::Widget* parent_widget) {
  if (!parent_widget || !IsWinTextureProbeEnabled()) return;
  views::Widget::InitParams p(views::Widget::InitParams::CLIENT_OWNS_WIDGET,
                              views::Widget::InitParams::TYPE_POPUP);
  p.activatable = views::Widget::InitParams::Activatable::kNo;
  p.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  p.accept_events = false;
  p.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  p.parent = parent_widget->GetNativeView();
  const gfx::Rect wb = parent_widget->GetWindowBoundsInScreen();
  p.bounds = gfx::Rect(wb.x() + 40, wb.y() + 40, kProbeDipW, kProbeDipH);
  p.name = "ZanWinTextureProbe";
  widget_ = std::make_unique<views::Widget>();
  widget_->Init(std::move(p));
  auto view = std::make_unique<ZanInvarTextureViewWin>("tex_probe");
  view->SetBounds(0, 0, kProbeDipW, kProbeDipH);
  view_ = widget_->SetContentsView(std::move(view));
  if (!view_->AttachIfSupported()) {
    LOG(WARNING) << "[zan-tex-probe] AttachIfSupported failed";
    view_ = nullptr;
    widget_.reset();
    return;
  }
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
  const char* pat = kProbePatterns.at(cycle_index_++ % kProbePatterns.size());
  LOG(INFO) << "[zan-tex-probe] pattern=" << pat;
  view_->PushSnapshot(pat);
}

}  // namespace zan
