#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_SURFACE_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_SURFACE_WIN_H_

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dwmapi.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/read_only_shared_memory_region.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "chrome/browser/ui/zan/zan_remote_layer_fit.h"
#include "chrome/browser/ui/zan/zan_remote_pool.h"
#include "chrome/browser/ui/zan/zan_remote_receipt.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"
#include "chrome/browser/ui/zan/zan_win_occlusion_policy.h"
#include "chrome/browser/ui/zan/zan_window_backdrop.h"
#include "components/viz/common/frame_timing_details.h"
#include "components/viz/common/quads/compositor_frame.h"
#include "components/viz/common/surfaces/local_surface_id.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "gpu/command_buffer/common/sync_token.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/compositor_lock.h"
#include "ui/compositor/compositor_observer.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/compositor/layer_with_external_texture.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/presentation_feedback.h"

namespace zan {

using WinRemoteImage = scoped_refptr<gpu::ClientSharedImage>;
using WinRemotePool = RemoteBufferPool<WinRemoteImage, gpu::SyncToken>;

// Tracks Viz presentation receipts for a Windows remote UI surface.
class RailPresentationWin final : public ui::CompositorObserver {
 public:
  RailPresentationWin(const ZanRemoteWinApi* api,
                      int id,
                      base::RepeatingClosure changed,
                      base::RepeatingClosure wake)
      : api_(api),
        id_(id),
        changed_(std::move(changed)),
        wake_(std::move(wake)) {
    ticket_ = api_->request(id_);
  }
  ~RailPresentationWin() override {
    Clear();
    if (ticket_) api_->cancel(id_, ticket_);
  }
  uint64_t ticket() const { return ticket_; }
  bool waiting() const { return receipt_.waiting(); }
  bool presented() const { return presented_; }
  void Reset() {
    Clear();
    if (presented_) {
      presented_ = false;
      ticket_ = api_->request(id_);
      Notify();
    }
  }
  void Begin(ZanRemoteLease key,
             ui::LayerWithExternalTexture& layer,
             const WinRemoteImage& image,
             const gpu::SyncToken& token,
             uint64_t ticket) {
    auto* compositor = layer.GetCompositor();
    if (!ticket_ || ticket_ != ticket || !compositor) return;
    CHECK(!waiting());
    layer_ = &layer;
    image_ = image;
    token_ = token;
    source_ = compositor->local_surface_id_from_parent();
    observation_.Observe(compositor);
    receipt_.Begin(key);
    timeout_.Start(FROM_HERE, base::Milliseconds(500), this,
                   &RailPresentationWin::Skip);
  }
  void Submitted(const viz::LocalSurfaceId& source,
                 const viz::CompositorFrame& frame) {
    if (!waiting() || !source.is_valid() || source != source_) return;
    for (const auto& res : frame.resource_list) {
      if (res.shared_image() == image_ && res.sync_token() == token_) {
        receipt_.Submitted(frame.metadata.frame_token);
        break;
      }
    }
  }
  bool DeferRelease(ZanRemoteLease key) { return receipt_.DeferRelease(key); }

 private:
  void OnDidPresentCompositorFrame(
      ui::Compositor* compositor,
      uint32_t token,
      const gfx::PresentationFeedback& feedback) override {
    if (!receipt_.Matches(token)) return;
    const bool valid = !feedback.failed() && !feedback.timestamp.is_null() &&
                       layer_->GetCompositor() == compositor &&
                       compositor->IsVisible() && layer_->IsVisible() &&
                       source_ == compositor->local_surface_id_from_parent();
    Finish(valid);
  }
  void OnCompositingShuttingDown(ui::Compositor*) override { Skip(); }
  void OnCompositorVisibilityChanging(ui::Compositor*, bool visible) override {
    if (!visible) Skip();
  }
  void Notify() {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,
                                                                changed_);
  }
  void Skip() { Finish(false); }
  void Clear(bool valid = false) {
    timeout_.Stop();
    observation_.Reset();
    layer_ = nullptr;
    image_.reset();
    receipt_.Finish(*api_, valid, ticket_);
  }
  void Finish(bool valid) {
    Clear(valid);
    if (!ticket_) {
      presented_ = true;
      Notify();
    } else {
      api_->invalidate(id_);
    }
    wake_.Run();
  }
  const raw_ptr<const ZanRemoteWinApi> api_;
  const int id_;
  base::RepeatingClosure changed_, wake_;
  uint64_t ticket_ = 0;
  bool presented_ = false;
  RemoteReceipt receipt_;
  raw_ptr<ui::LayerWithExternalTexture> layer_ = nullptr;
  WinRemoteImage image_;
  gpu::SyncToken token_;
  viz::LocalSurfaceId source_;
  base::ScopedObservation<ui::Compositor, ui::CompositorObserver> observation_{
      this};
  base::OneShotTimer timeout_;
};

inline void SetWindowCloakedWin(HWND hwnd, bool cloaked) {
  if (!hwnd || !::IsWindow(hwnd)) return;
  const BOOL value = cloaked ? TRUE : FALSE;
  ::DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &value, sizeof(value));
  if (!cloaked) {
    zan::WakeNativeWindowOcclusionWin(hwnd);
  }
}

// Per-surface layer, buffer pool, flow queue, and compositor visibility state.
struct SurfaceWin final : public ui::CompositorObserver {
  SurfaceWin() = default;
  SurfaceWin(const SurfaceWin&) = delete;
  SurfaceWin& operator=(const SurfaceWin&) = delete;
  ~SurfaceWin() override { ReleasePreShowCloak(); }

  ui::LayerWithExternalTexture layer;
  gfx::Size layout, frame_layout;
  gfx::Rect target, frame_target;
  std::array<std::unique_ptr<ui::LayerSolidColor>, 4> surround;
  float scale = 0, frame_scale = 0;
  bool dirty = true, visible = false, parked = false, preparing = false,
       unbinding = false, resizing = false;
  std::unique_ptr<ui::CompositorLock> show_lock;
  HWND cloak_hwnd = nullptr;
  uint64_t cloak_generation = 0;
  bool cloak_waiting_present = false;
  base::OneShotTimer cloak_timeout;
  ZanRemoteLease binding = {};
  uint64_t parked_serial = 0;
  std::optional<ZanRemoteLease> parked_cancel;
  RemoteFlow<base::ReadOnlySharedMemoryRegion> flow;
  WinRemotePool pool;
  WinRemoteEncodeRetryState encode_retry;
  std::unique_ptr<RailPresentationWin> watch;
  struct DrawVerify {
    ZanRemoteLease key = {};
    uint64_t buffer_id = 0;
    gpu::SyncToken token = {};
    bool active = false, verified = false, done = false, success = false,
         settling = false;
    bool Matches(ZanRemoteLease k, uint64_t id) const {
      return active && buffer_id == id && key.epoch == k.epoch &&
             key.generation == k.generation && key.serial == k.serial &&
             key.surface == k.surface && key.slot == k.slot;
    }
  } draw_verify;
  base::RepeatingClosure wake;
  base::ScopedObservation<ui::Compositor, ui::CompositorObserver> visibility{
      this};

  void ObserveVisibility() {
    auto* compositor = layer.GetCompositor();
    if (visibility.GetSource() == compositor) return;
    ReleaseShowLock();
    visibility.Reset();
    if (compositor) visibility.Observe(compositor);
    dirty = true;
  }
  bool Showing() {
    auto* c = layer.GetCompositor();
    return !parked && layer.parent() && !layout.IsEmpty() && c &&
           c->IsVisible() && layer.IsVisible();
  }
  bool CanProduceFrame() {
    auto* c = layer.GetCompositor();
    return CanRemoteSurfaceProduceFrame(
        parked, layer.parent() != nullptr, layout.IsEmpty(), c != nullptr,
        c && c->IsVisible(), layer.IsVisible(), preparing);
  }
  bool IsCloakedWaitingForFrame() const {
    return cloak_hwnd != nullptr && !cloak_waiting_present;
  }
  void EngagePreShowCloak(HWND hwnd) {
    if (!ShouldEngageWinPreShowCloak(
            hwnd != nullptr, hwnd && ::IsWindow(hwnd) != FALSE,
            hwnd && ::IsWindowVisible(hwnd) != FALSE,
            hwnd && ::IsIconic(hwnd) != FALSE)) {
      return;
    }
    if (cloak_hwnd && cloak_hwnd != hwnd)
      SetWindowCloakedWin(cloak_hwnd, false);
    cloak_hwnd = hwnd;
    ++cloak_generation;
    cloak_waiting_present = false;
    SetWindowCloakedWin(hwnd, true);
    const uint64_t gen = cloak_generation;
    cloak_timeout.Start(
        FROM_HERE, base::Milliseconds(kWinRemotePreShowCloakTimeoutMs),
        base::BindOnce(&SurfaceWin::OnPreShowCloakTimeout,
                       weak_factory_.GetWeakPtr(), gen));
  }
  void ArmPreShowCloakUncloak() {
    if (!cloak_hwnd || cloak_waiting_present) return;
    auto* compositor = layer.GetCompositor();
    if (!compositor) {
      ReleasePreShowCloak();
      return;
    }
    cloak_waiting_present = true;
    const uint64_t gen = cloak_generation;
    compositor->RequestSuccessfulPresentationTimeForNextFrame(base::BindOnce(
        &SurfaceWin::OnPreShowFramePresented, weak_factory_.GetWeakPtr(), gen));
  }
  void ReleasePreShowCloak() {
    cloak_timeout.Stop();
    ++cloak_generation;
    cloak_waiting_present = false;
    if (HWND hwnd = std::exchange(cloak_hwnd, nullptr)) {
      SetWindowCloakedWin(hwnd, false);
    }
  }
  void ReleaseShowLock(bool keep_cloak = false) {
    preparing = false;
    show_lock.reset();
    if (!keep_cloak) ReleasePreShowCloak();
  }
  void OnPreShowFramePresented(uint64_t expected_gen,
                               const viz::FrameTimingDetails&) {
    if (cloak_generation == expected_gen) ReleasePreShowCloak();
  }
  void OnPreShowCloakTimeout(uint64_t expected_gen) {
    if (cloak_generation == expected_gen) ReleasePreShowCloak();
  }
  void OnCompositorVisibilityChanged(ui::Compositor*,
                                     bool is_visible) override {
    if (parked ||
        ShouldSkipVisibilityDirtyWhilePreparing(is_visible, preparing))
      return;
    if (!is_visible || !binding.serial) dirty = true;
    wake.Run();
  }
  void OnCompositingShuttingDown(ui::Compositor*) override {
    ReleaseShowLock();
    visibility.Reset();
    dirty = true;
    wake.Run();
  }
  void Resize(gfx::Size size) {
    if (size == layout) return;
    layout = size;
    target = gfx::Rect(size);
    resizing = true;
    if (size.IsEmpty()) dirty = true;
  }
  bool NeedsBind() const { return dirty || resizing; }
  bool Accepts(ZanRemoteLease key) const {
    return !unbinding && binding.epoch == key.epoch &&
           binding.generation == key.generation;
  }
  zan::RemoteFramePlacement placement;

  void InstallFrameBounds() {
    zan::ApplyRemoteFramePixelFit(
        layer,
        placement.Install(frame_target, frame_layout, layout,
                          frame_scale > 0.0f ? frame_scale : scale, layer));
  }

  void Clear() {
    zan::ApplyRemoteFramePixelFit(layer, placement.Reset());
    surround = {};
    layer.ClearTexture();
  }
  void ResetWatch() {
    if (!watch) return;
    const auto ticket = watch->ticket();
    watch->Reset();
    if (watch->ticket() != ticket) {
      dirty = true;
      Clear();
    }
  }
  void Shade(uint8_t alpha) {
    if (!layer.parent() || !alpha || frame_target == gfx::Rect(frame_layout)) {
      surround = {};
      return;
    }
    const auto& r = frame_target;
    const int w = frame_layout.width(), h = frame_layout.height();
    const std::array<gfx::Rect, 4> bands = {
        gfx::Rect(0, 0, w, r.y()),
        gfx::Rect(0, r.bottom(), w, h - r.bottom()),
        gfx::Rect(0, r.y(), r.x(), r.height()),
        gfx::Rect(r.right(), r.y(), w - r.right(), r.height())};
    for (size_t i = 0; i < bands.size(); ++i) {
      auto& band = surround[i];
      if (!band) {
        band = std::make_unique<ui::LayerSolidColor>();
        layer.parent()->Add(band.get());
        layer.parent()->StackBelow(band.get(), &layer);
      }
      band->SetBounds(bands[i]);
      band->SetColor(SkColors::kBlack);
      band->SetOpacity(alpha / 255.0f);
    }
  }

  base::WeakPtrFactory<SurfaceWin> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_SURFACE_WIN_H_
