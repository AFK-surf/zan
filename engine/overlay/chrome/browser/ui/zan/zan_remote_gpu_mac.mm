#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"

#import <Foundation/Foundation.h>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "base/apple/bundle_locations.h"
#include "base/logging.h"
#include "base/memory/read_only_shared_memory_region.h"
#include "base/scoped_observation.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/timer/timer.h"
#include "cc/trees/zan_frame_observer.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "chrome/browser/ui/zan/zan_remote_layer_fit.h"
#include "chrome/browser/ui/zan/zan_remote_mac_policy.h"
#include "chrome/browser/ui/zan/zan_remote_pool.h"
#include "chrome/browser/ui/zan/zan_remote_receipt.h"
#include "chrome/browser/ui/zan/zan_remote_vsync_policy.h"
#include "components/viz/common/gpu/context_lost_observer.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "components/viz/common/quads/compositor_frame.h"
#include "components/viz/common/resources/transferable_resource.h"
#include "components/viz/common/surfaces/local_surface_id.h"
#include "content/public/browser/gpu_data_manager.h"
#include "content/public/browser/gpu_utils.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "gpu/command_buffer/client/shared_image_interface.h"
#include "gpu/command_buffer/common/mailbox.h"
#include "gpu/config/gpu_info.h"
#include "gpu/ipc/client/gpu_channel_host.h"
#include "gpu/ipc/common/gpu_channel.mojom.h"
#include "gpu/ipc/common/zan/zan_shared_image.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/compositor_animation_observer.h"
#include "ui/compositor/compositor_lock.h"
#include "ui/compositor/compositor_observer.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/compositor/layer_with_external_texture.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/presentation_feedback.h"
#include "ui/views/controls/native/native_view_host.h"

namespace zan {
namespace {

constexpr uint32_t kRemoteSurfaces =
    ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY | ZAN_REMOTE_LITTLE_ZAN |
    ZAN_REMOTE_NTP | ZAN_REMOTE_PEEK_RAIL | ZAN_REMOTE_TOAST |
    ZAN_REMOTE_DRAG_CARD | ZAN_REMOTE_TOP_TOOLBAR | ZAN_REMOTE_SPLIT_HEADER |
    ZAN_REMOTE_SPACE_TIP | ZAN_REMOTE_DOWNLOAD_FLIGHT |
    ZAN_REMOTE_PERMISSION_PROMPT | ZAN_REMOTE_LIVE_PAGES;

using Action = gpu::mojom::ZanFrameAction;
using Lease = ZanRemoteLease;
using Image = scoped_refptr<gpu::ClientSharedImage>;
using Pool = RemoteBufferPool<Image, gpu::SyncToken>;

struct Reply {
  Lease key;
  Action action;
  uint64_t buffer_id;
  bool retire_on_release;
};

struct GpuHardwareState {
  bool hw_accel_enabled = true;
  bool uses_swiftshader = false;
};

GpuHardwareState QueryGpuHardwareState() {
  auto* gpu = content::GpuDataManager::GetInstance();
  if (!gpu)
    return {false, false};
  return {gpu->HardwareAccelerationEnabled(),
          gpu->GetGPUInfo().UsesSwiftShader()};
}

// The UI compositor is single-threaded. Record the resource in the final
// quad list at submission, then join it to Viz feedback on that compositor.
// A "next successful frame" callback can skip to an unrelated later frame.
class RailPresentation final : public ui::CompositorObserver {
 public:
  RailPresentation(const ZanRemoteApi* api,
                   int id,
                   base::RepeatingClosure changed,
                   base::RepeatingClosure wake)
      : api_(api),
        id_(id),
        changed_(std::move(changed)),
        wake_(std::move(wake)) {
    ticket_ = api_->request(id_);
  }
  ~RailPresentation() override {
    Clear();
    if (ticket_)
      api_->cancel(id_, ticket_);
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

  void Begin(Lease key, ui::LayerWithExternalTexture& layer,
             const Image& image, const gpu::SyncToken& token, uint64_t ticket) {
    auto* compositor = layer.GetCompositor();
    if (!ticket_ || ticket_ != ticket || !compositor)
      return;
    CHECK(!waiting());
    layer_ = &layer;
    image_ = image;
    token_ = token;
    source_ = compositor->local_surface_id_from_parent();
    observation_.Observe(compositor);
    receipt_.Begin(key);
    VLOG(1) << "RemoteHost awaiting receipt surface=" << id_
            << " epoch=" << key.epoch << " generation=" << key.generation
            << " serial=" << key.serial << " ticket=" << ticket_;
    // A clipped quad or a shutdown can leave no feedback. Expiry never
    // grants a receipt. Retry with a fresh texture without blocking peers.
    timeout_.Start(FROM_HERE, base::Milliseconds(500), this,
                   &RailPresentation::Skip);
  }

  void Submitted(const viz::LocalSurfaceId& source,
                 const viz::CompositorFrame& frame) {
    if (!waiting() || !source.is_valid() || source != source_)
      return;
    for (const auto& res : frame.resource_list) {
      if (res.shared_image() == image_ && res.sync_token() == token_) {
        receipt_.Submitted(frame.metadata.frame_token);
        break;
      }
    }
  }

  bool DeferRelease(Lease key) { return receipt_.DeferRelease(key); }

 private:
  void OnDidPresentCompositorFrame(
      ui::Compositor* compositor,
      uint32_t token,
      const gfx::PresentationFeedback& feedback) override {
    if (!receipt_.Matches(token))
      return;
    const bool valid = !feedback.failed() && !feedback.timestamp.is_null() &&
                       layer_->GetCompositor() == compositor &&
                       compositor->IsVisible() && layer_->IsVisible() &&
                       source_ == compositor->local_surface_id_from_parent();
    VLOG(1) << "RemoteHost presentation surface=" << id_
            << " ticket=" << ticket_ << " frame_token=" << token
            << " success=" << valid;
    Finish(valid);
  }

  void OnCompositingShuttingDown(ui::Compositor*) override { Skip(); }
  void OnCompositorVisibilityChanging(ui::Compositor*, bool visible) override {
    if (!visible)
      Skip();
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
      VLOG(1) << "RemoteHost receipt earned surface=" << id_;
      presented_ = true;
      Notify();
    } else {
      api_->invalidate(id_);
    }
    wake_.Run();
  }

  const raw_ptr<const ZanRemoteApi> api_;
  const int id_;
  base::RepeatingClosure changed_;
  base::RepeatingClosure wake_;
  uint64_t ticket_ = 0;
  bool presented_ = false;
  RemoteReceipt receipt_;
  raw_ptr<ui::LayerWithExternalTexture> layer_ = nullptr;
  Image image_;
  gpu::SyncToken token_;
  viz::LocalSurfaceId source_;
  base::ScopedObservation<ui::Compositor, ui::CompositorObserver> observation_{
      this};
  base::OneShotTimer timeout_;
};

struct Surface final : public ui::CompositorObserver {
  ui::LayerWithExternalTexture layer;
  gfx::Size layout;
  gfx::Rect target;
  std::array<std::unique_ptr<ui::LayerSolidColor>, 4> surround;
  float scale = 0;
  bool dirty = true;
  bool visible = false;
  bool parked = false;
  bool preparing = false;
  bool unbinding = false;
  std::unique_ptr<ui::CompositorLock> show_lock;
  Lease binding = {};
  uint64_t parked_serial = 0;
  std::optional<Lease> parked_cancel;
  RemoteFlow<base::ReadOnlySharedMemoryRegion> flow;

  // Sync can run again while the single active draw awaits Done. Only a
  // resize may keep that draw usable; detach, loss and hiding invalidate it.
  bool resizing = false;
  gfx::Rect frame_target;
  gfx::Size frame_layout;
  float frame_scale = 0;

  Pool pool;
  std::unique_ptr<RailPresentation> watch;

  struct DrawVerify {
    Lease key = {};
    uint64_t buffer_id = 0;
    gpu::SyncToken token = {};
    bool active = false;
    bool verified = false;
    bool done = false;
    bool success = false;
    bool settling = false;

    bool Matches(Lease k, uint64_t id) const {
      return active && buffer_id == id && key.epoch == k.epoch &&
             key.generation == k.generation && key.serial == k.serial &&
             key.surface == k.surface && key.slot == k.slot;
    }
  };
  DrawVerify draw_verify;

  base::RepeatingClosure wake;
  base::ScopedObservation<ui::Compositor, ui::CompositorObserver> visibility{this};

  void ObserveVisibility() {
    auto* compositor = layer.GetCompositor();
    if (visibility.GetSource() == compositor)
      return;
    ReleaseShowLock();
    visibility.Reset();
    if (compositor)
      visibility.Observe(compositor);
    dirty = true;
  }

  bool Showing() {
    auto* compositor = layer.GetCompositor();
    return !parked && layer.parent() && !layout.IsEmpty() && compositor &&
           compositor->IsVisible() && layer.IsVisible();
  }

  bool CanProduceFrame() {
    auto* compositor = layer.GetCompositor();
    return CanRemoteSurfaceProduceFrame(
        parked, layer.parent() != nullptr, layout.IsEmpty(),
        compositor != nullptr, compositor && compositor->IsVisible(),
        layer.IsVisible(), preparing);
  }

  void ReleaseShowLock() {
    preparing = false;
    show_lock.reset();
  }

  void OnCompositorVisibilityChanged(ui::Compositor*, bool is_visible) override {
    if (parked)
      return;
    if (ShouldSkipVisibilityDirtyWhilePreparing(is_visible, preparing))
      return;
    if (!is_visible || !binding.serial)
      dirty = true;
    wake.Run();
  }

  void OnCompositingShuttingDown(ui::Compositor*) override {
    ReleaseShowLock();
    visibility.Reset();
    dirty = true;
    wake.Run();
  }

  void Resize(gfx::Size size) {
    if (size == layout)
      return;
    layout = size;
    target = gfx::Rect(size);
    resizing = true;
    if (size.IsEmpty())
      dirty = true;
  }

  bool NeedsBind() const { return dirty || resizing; }

  bool Accepts(Lease key) const {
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
    if (!watch)
      return;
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
    // The texture already contains the dimmer behind its glass.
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
};

class RemoteHost final : public gpu::mojom::ZanFrameClient,
                      public gpu::GpuChannelLostObserver,
                      public viz::ContextLostObserver,
                      public ui::CompositorAnimationObserver {
 public:
  static RemoteHost& Get() {
    static base::NoDestructor<RemoteHost> instance;
    return *instance;
  }

  RemoteHost() { set_check_active_duration(false); }
  ~RemoteHost() override { DetachVsync(/*force=*/true); }

  const ZanRemoteApi* Start() {
    auto path = base::apple::OuterBundlePath().AppendASCII(
        "Contents/Frameworks/libzan_remote.dylib");
    void* library = dlopen(path.value().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
      LOG(ERROR) << "RemoteHost library: " << dlerror();
      return nullptr;
    }
    auto get = reinterpret_cast<const ZanRemoteApi* (*)()>(
        dlsym(library, "zan_remote_v1"));
    auto* api = get ? get() : nullptr;
    if (!api || !api->start)
      return nullptr;
    const int level = api->start(this, Wake, Packet, epoch_,
                                 kRemoteSurfaces | ZAN_REMOTE_DEVICE_REPORTS);
    if (level <= 0)
      return nullptr;
    if (level >= ZAN_REMOTE_WITH_DIAGNOSTICS)
      ZanInvarLoader::Get()->BindDiagnostics(api->diagnostics);
    receipts_ = level >= ZAN_REMOTE_WITH_RECEIPTS;
    lazy_boost_css_ = level >= ZAN_REMOTE_WITH_LAZY_BOOST_CSS;
    omnibox_delta_ = level >= ZAN_REMOTE_WITH_OMNIBOX_DELTA;
    split_header_ = level >= ZAN_REMOTE_WITH_SPLIT_HEADER;
    reports_ = level >= ZAN_REMOTE_WITH_REPORTS && api->report;
    paused_api_ = level >= ZAN_REMOTE_WITH_PAUSED && api->set_paused;
    space_tip_ = level >= ZAN_REMOTE_WITH_SPACE_TIP;
    ui_capabilities_ =
        (level >= ZAN_REMOTE_WITH_CAPABILITIES && api->capabilities)
            ? api->capabilities()
            : 0u;
    webview_api_getter_ =
        (level >= ZAN_REMOTE_WITH_WEBVIEW) ? api->webview_api : nullptr;
    if (receipts_)
      cc::SetZanFrameObserver(&RemoteHost::Submitted);
    api_ = api;
    replies_.set_disconnect_handler(
        base::BindRepeating(&RemoteHost::Lost, base::Unretained(this)));
    return api;
  }

  bool is_tripped() const { return health_.is_tripped(); }
  base::CallbackListSubscription AddFallbackCallback(base::RepeatingClosure cb) {
    if (health_.is_tripped() || !cb) return {};
    return fallback_callbacks_.Add(std::move(cb));
  }
  bool receipts() const { return receipts_; }
  bool lazy_boost_css() const { return lazy_boost_css_; }
  bool omnibox_delta() const { return omnibox_delta_; }
  bool split_header() const { return split_header_; }
  bool space_tip() const { return space_tip_; }
  uint32_t ui_capabilities() const { return ui_capabilities_; }
  const ZanWebViewApi* GetWebViewApi() {
    if (!webview_api_ && !webview_api_init_failed_ && webview_api_getter_) {
      webview_api_ = webview_api_getter_();
      if (!webview_api_)
        webview_api_init_failed_ = true;
    }
    return webview_api_;
  }

  void Watch(int id, base::RepeatingClosure changed) {
    if (health_.is_tripped())
      return;
    auto it = surfaces_.find(id);
    if (!receipts_ || it == surfaces_.end())
      return;
    auto& s = it->second;
    if (s.watch) {
      const bool settled = !changed && !s.watch->ticket();
      s.watch.reset();
      if (settled)
        return;  // (what is on screen stays)
      s.dirty = true;
      // Viz may not have taken the last ticket's texture yet.
      s.Clear();
    }
    if (changed && s.layer.parent()) {
      s.watch = std::make_unique<RailPresentation>(
          api_.get(), id, std::move(changed),
          base::BindRepeating(&RemoteHost::Schedule, base::Unretained(this),
                              0));
    }
    Schedule(0);
  }

  bool Presented(int id) const {
    auto it = surfaces_.find(id);
    return it != surfaces_.end() && !it->second.NeedsBind() && it->second.watch &&
           it->second.watch->presented();
  }
  // The width of what is on the layer now.
  int Width(int id) const {
    auto it = surfaces_.find(id);
    return it == surfaces_.end() ? 0 : it->second.layer.bounds().width();
  }

  void Park(int id) {
    if (health_.is_tripped() || !api_ || id <= 0)
      return;
    auto it = surfaces_.find(id);
    if (it == surfaces_.end())
      return;
    auto& s = it->second;
    s.ReleaseShowLock();
    s.parked = true;
    s.parked_serial = s.binding.serial;
    s.visible = false;
    s.ResetWatch();
    s.Clear();
    if (s.flow.has_pending()) {
      s.flow.DiscardPending([this](Lease key) { api_->retire(key, 1); });
      s.dirty = true;
    }
    SyncPause(id, true);
  }

  bool ConfigureSurface(Surface& s, views::NativeViewHost* host, int radius) {
    if (!s.wake)
      s.wake = base::BindRepeating(&RemoteHost::Schedule, base::Unretained(this), 0);
    const bool unparking = host && s.parked;
    s.parked = false;
    if (!host) {
      s.ReleaseShowLock();
      s.watch.reset();
    }
    auto* parent = host ? host->layer() : nullptr;
    if (parent != s.layer.parent()) {
      if (auto* old = s.layer.parent()) {
        s.dirty = true;
        old->Remove(&s.layer);
        s.Clear();
      }
      if (parent) {
        parent->Add(&s.layer);
        s.layer.SetFillsBoundsOpaquely(false);
      }
      s.dirty = true;
    }
    gfx::Size size = host ? host->size() : gfx::Size();
    s.ObserveVisibility();
    s.Resize(size);
    if (s.NeedsBind())
      s.ResetWatch();
    s.layer.SetRoundedCornerRadius(gfx::RoundedCornersF(std::max(0, radius)));
    return unparking && s.layer.parent() == parent && s.layout == size &&
           s.scale == s.layer.device_scale_factor() && s.binding.serial != 0 &&
           !s.NeedsBind();
  }

  void Prepare(int id, views::NativeViewHost* host, int radius) {
    if (health_.is_tripped() || !api_ || id <= 0)
      return;
    auto& s = surfaces_[id];
    const bool warm_unpark = ConfigureSurface(s, host, radius);
    if (!host) {
      if (auto stale = std::exchange(s.parked_cancel, std::nullopt))
        api_->retire(*stale, 0);
      if (s.NeedsBind() || s.visible != s.CanProduceFrame())
        Schedule(0);
      return;
    }
    auto* compositor = s.layer.GetCompositor();
    if (ShouldHoldShowLockOnPrepare(s.Showing(), host != nullptr,
                                    s.layer.parent() != nullptr,
                                    s.layout.IsEmpty(), compositor != nullptr)) {
      if (!s.show_lock)
        s.show_lock =
            compositor->GetCompositorLock(nullptr, base::Milliseconds(16));
      s.preparing = true;
    }
    if (warm_unpark || (s.binding.serial != 0 && !s.NeedsBind())) {
      if (auto canceled = std::exchange(s.parked_cancel, std::nullopt))
        api_->retire(*canceled, 1);
      else
        api_->invalidate(id);
    } else if (auto stale = std::exchange(s.parked_cancel, std::nullopt)) {
      api_->retire(*stale, 0);
    }
    if (in_tick_ || retry_pending_) {
      s.ReleaseShowLock();
      Schedule(0);
      return;
    }
    Tick();
    if (auto it = surfaces_.find(id); it != surfaces_.end()) {
      auto& surface = it->second;
      if (ShouldReleaseShowLockAfterPrepareTick(
              surface.preparing, surface.flow.busy(), surface.unbinding,
              surface.NeedsBind()))
        surface.ReleaseShowLock();
    }
  }

  void Sync(int id, views::NativeViewHost* host, int radius,
            bool align_right = false) {
    if (health_.is_tripped() || !api_ || id <= 0)
      return;
    auto& s = surfaces_[id];
    if (const auto fit = s.placement.Sync<gfx::Rect>(
            align_right, host ? host->size().width() : 0, s.layer)) {
      zan::ApplyRemoteFramePixelFit(s.layer, *fit);
    }
    const bool warm_unpark = ConfigureSurface(s, host, radius);
    if (warm_unpark) {
      if (auto canceled = std::exchange(s.parked_cancel, std::nullopt))
        api_->retire(*canceled, 1);
      else
        api_->invalidate(id);
      Schedule(0);
    } else {
      if (auto stale = std::exchange(s.parked_cancel, std::nullopt))
        api_->retire(*stale, 0);
      if (s.NeedsBind() || s.visible != s.CanProduceFrame() ||
          (host && s.scale != s.layer.device_scale_factor()))
        Schedule(0);
    }
  }

 private:
  bool SurfaceReadyToTick(Surface& s, bool show) const {
    return show && !s.NeedsBind() && !s.flow.busy() && !s.flow.has_pending() &&
           !(s.watch && s.watch->waiting());
  }

  void SyncPause(int id, bool paused) {
    if (!paused_api_ || !api_ || !api_->set_paused)
      return;
    api_->set_paused(id, paused ? 1 : 0);
  }

  static void Submitted(const viz::LocalSurfaceId& source,
                        const viz::CompositorFrame& frame) {
    for (auto& [id, s] : Get().surfaces_) {
      if (!s.NeedsBind() && s.watch)
        s.watch->Submitted(source, frame);
    }
  }

  static constexpr int kVsyncFallbackMs = 16;

  static void Wake(void* context) {
    auto* self = static_cast<RemoteHost*>(context);
    if (self->health_.is_tripped())
      return;
    self->wake_pending_ = true;
    if (self->in_tick_ || self->pacing_settling_)
      return;
    self->wake_immediate_ = true;
    self->Schedule(0);
  }

  void SchedulePendingWake(Surface* preferred = nullptr) {
    if (health_.is_tripped() || !wake_pending_)
      return;
    if (wake_immediate_)
      Schedule(0);
    else
      ScheduleVsync(FindVisibleCompositor(preferred));
  }

  void Schedule(int delay = 8) {
    if (health_.is_tripped() || retry_pending_)
      return;
    if (!delay || !timer_.IsRunning())
      timer_.Start(FROM_HERE, base::Milliseconds(delay), this, &RemoteHost::Tick);
  }

  ui::Compositor* FindVisibleCompositor(Surface* preferred = nullptr) {
    if (preferred) {
      if (auto* c = preferred->layer.GetCompositor(); c && c->IsVisible())
        return c;
    }
    for (auto& [id, s] : surfaces_) {
      if (s.Showing()) {
        if (auto* c = s.layer.GetCompositor(); c && c->IsVisible())
          return c;
      }
    }
    return nullptr;
  }

  void DetachVsync(bool force = false) {
    ui::Compositor* const current = vsync_compositor_;
    if (!vsync_step_.OnDetach(current, force))
      return;
    vsync_compositor_->RemoveAnimationObserver(this);
    vsync_compositor_ = nullptr;
  }

  void ScheduleVsync(ui::Compositor* compositor) {
    if (health_.is_tripped() || retry_pending_)
      return;
    ui::Compositor* const current = vsync_compositor_;
    const auto action = vsync_step_.OnSchedule(
        current, compositor, compositor && compositor->IsVisible());
    if (action.detach_current) {
      vsync_compositor_->RemoveAnimationObserver(this);
      vsync_compositor_ = nullptr;
    }
    if (action.attach_target) {
      vsync_compositor_ = compositor;
      vsync_compositor_->AddAnimationObserver(this);
    }
    Schedule(kVsyncFallbackMs);
  }

  void OnAnimationStep(base::TimeTicks) override {
    ui::Compositor* const current = vsync_compositor_;
    if (!vsync_step_.BeginStep(current))
      return;
    if (!retry_pending_)
      Tick();
    ui::Compositor* const after = vsync_compositor_;
    if (vsync_step_.EndStep(after))
      DetachVsync(/*force=*/true);
  }

  void OnCompositingShuttingDown(ui::Compositor* compositor) override {
    if (compositor != vsync_compositor_)
      return;
    DetachVsync(/*force=*/true);
    if (!health_.is_tripped())
      Schedule(0);
  }

  void HandleHealthFailure(MacRemoteFailureDecision decision) {
    if (decision.tripped) {
      TripCircuitBreaker(decision.reason);
      return;
    }
    // Replace any pending immediate wake. Only this timer may end backoff.
    DetachVsync(/*force=*/true);
    retry_pending_ = true;
    retry_backoff_ms_ = decision.backoff_ms;
    ArmRetry();
  }

  void ArmRetry() {
    timer_.Start(FROM_HERE, base::Milliseconds(retry_backoff_ms_), this,
                 &RemoteHost::Tick);
  }

  void TripCircuitBreaker(MacRemoteRejectReason reason) {
    LOG(ERROR) << "RemoteHost circuit breaker tripped: reason="
               << MacRemoteRejectReasonName(reason)
               << " consecutive_failures=" << health_.consecutive_failures();
    timer_.Stop();
    DetachVsync(/*force=*/true);
    // Clearing a watch can call into the remote runtime. Let tick unwind first.
    if (in_tick_) {
      deferred_trip_reset_ = true;
      return;
    }
    FinishTrip();
  }

  void FinishTrip() {
    if (receipts_)
      cc::SetZanFrameObserver(nullptr);
    ResetGpu();
    fallback_callbacks_.Notify();
  }

  void Rebind(Surface& s, int id, bool show) {
    s.ResetWatch();
    if (auto stale = std::exchange(s.parked_cancel, std::nullopt))
      api_->retire(*stale, 0);
    s.flow.DiscardPending([this](Lease key) { api_->retire(key, 1); });
    // Viz may hold the last mailbox until another swap. Keep it displayed
    // at its original bounds while a fresh generation draws into new images.
    if (!show) {
      s.ReleaseShowLock();
      s.Clear();
    }
    if (s.flow.busy() || s.unbinding)
      return;
    if (s.binding.serial) {
      s.unbinding = true;
      Send(Action::kUnbind, s.binding, nullptr, {});
    } else if (show) {
      s.scale = s.layer.device_scale_factor();
      s.resizing = false;
      const auto& t = s.target;
      s.dirty = t == gfx::Rect(s.layout)
                    ? !api_->resize(id, t.width(), t.height(), s.scale)
                    : !api_->resize_region(id, s.layout.width(), s.layout.height(),
                                           s.scale, {t.x(), t.y(), t.width(), t.height(), 0});
    }
  }

  void Tick() {
    if (health_.is_tripped())
      return;
    retry_pending_ = false;
    retry_backoff_ms_ = 0;
    DetachVsync();
    timer_.Stop();
    if (channel_ && channel_->IsLost()) {
      Lost();
      return;
    }
    bool can_tick = false;
    for (auto it = surfaces_.begin(); it != surfaces_.end();) {
      auto& [id, s] = *it;
      auto* compositor = s.layer.GetCompositor();
      bool mounted = s.layer.parent() && !s.layout.IsEmpty();
      s.ObserveVisibility();
      bool show = s.CanProduceFrame();

      if (show != s.visible) {
        s.visible = show;
        if (!s.parked && (!show || !s.binding.serial))
          s.dirty = true;
      }
      if (show && !provider_) {
        provider_ = compositor->context_factory()->SharedMainThreadRasterContextProvider();
        if (provider_)
          provider_->AddObserver(this);
      }
      if (s.scale != s.layer.device_scale_factor() || !mounted)
        s.dirty = true;
      if (s.NeedsBind()) {
        Rebind(s, id, show);
        if (!s.layer.parent() && !s.binding.serial) {
          it = surfaces_.erase(it);
          continue;
        }
      }
      if (!s.NeedsBind() && show && channel_)
        SubmitNext(s);
      if (health_.is_tripped() || retry_pending_)
        return;
      const bool ready = SurfaceReadyToTick(s, show);
      if (!ready)
        SyncPause(id, true);
      can_tick |= ready;
      ++it;
    }
    if (!can_tick)
      return;
    if (!channel_) {
      for (const auto& entry : surfaces_)
        SyncPause(entry.first, true);
      if (!connecting_) {
        connecting_ = true;
        content::GetGpuChannelEstablishFactory()->EstablishGpuChannel(
            base::BindOnce(&RemoteHost::Connected, base::Unretained(this), epoch_));
      }
      return;
    }
    in_tick_ = true;
    for (auto& [id, s] : surfaces_) {
      if (SurfaceReadyToTick(s, s.CanProduceFrame()))
        SyncPause(id, false);
    }
    wake_pending_ = false;
    wake_immediate_ = false;
    api_->tick(NSProcessInfo.processInfo.systemUptime * 1000);
    in_tick_ = false;
    if (health_.is_tripped()) {
      if (std::exchange(deferred_trip_reset_, false))
        FinishTrip();
      return;
    }
    for (auto key : std::exchange(skipped_, {}))
      api_->retire(key, 0);
    bool any_busy = false;
    for (auto& [id, s] : surfaces_) {
      if (ShouldReleaseShowLockAfterPrepareTick(
              s.preparing, s.flow.busy(), s.unbinding, s.NeedsBind()))
        s.ReleaseShowLock();
      if (!SurfaceReadyToTick(s, s.CanProduceFrame()))
        SyncPause(id, true);
      any_busy |= s.flow.busy();
    }
    if (!any_busy)
      SchedulePendingWake();
  }

  void Connected(uint64_t epoch, scoped_refptr<gpu::GpuChannelHost> channel) {
    if (health_.is_tripped() || epoch != epoch_)
      return;
    connecting_ = false;
    if (!channel || !channel->AddObserverIfNotAlreadyLost(this)) {
      const auto gpu_state = QueryGpuHardwareState();
      HandleHealthFailure(health_.OnChannelConnectFailed(
          gpu_state.hw_accel_enabled, gpu_state.uses_swiftshader));
      return;
    }
    channel_ = std::move(channel);
    images_ = channel_->CreateClientSharedImageInterface();
    Schedule(0);
  }

  void OnGpuChannelLost() override {
    ui_->PostTask(FROM_HERE, base::BindOnce([] {
      auto& host = Get();
      if (host.channel_ && host.channel_->IsLost())
        host.Lost();
    }));
  }

  void OnContextLost() override { Lost(); }

  // All outstanding surfaces share one failure budget per retry interval.
  // A transition to software rendering must still stop the host immediately.
  bool AlreadyBackingOff(GpuHardwareState state) const {
    return retry_pending_ &&
           EvaluateMacRemoteStart(state.hw_accel_enabled, state.uses_swiftshader)
               .allowed;
  }

  void Lost() {
    if (health_.is_tripped())
      return;
    const auto gpu_state = QueryGpuHardwareState();
    if (AlreadyBackingOff(gpu_state)) {
      RestartGpu();
      ArmRetry();
      return;
    }
    const auto decision = health_.OnChannelLost(gpu_state.hw_accel_enabled,
                                                gpu_state.uses_swiftshader);
    if (!decision.tripped)
      RestartGpu();
    HandleHealthFailure(decision);
  }

  void RestartGpu() {
    ResetGpu();
    CHECK(api_->restart(epoch_));
    VLOG(1) << "RemoteHost channel lost. Replay epoch=" << epoch_;
  }

  void ResetGpu() {
    ++epoch_;
    timer_.Stop();
    DetachVsync(/*force=*/true);
    skipped_.clear();
    in_tick_ = false;
    pacing_settling_ = false;
    wake_pending_ = false;
    wake_immediate_ = false;
    if (provider_) {
      provider_->RemoveObserver(this);
      provider_.reset();
    }
    if (channel_)
      channel_->RemoveObserver(this);
    replies_.Clear();
    connecting_ = false;
    for (auto& [id, s] : surfaces_) {
      s.ReleaseShowLock();
      s.ResetWatch();
      if (health_.is_tripped()) {
        s.watch.reset();
        s.visibility.Reset();
      }
      s.Clear();
      s.binding = {};
      s.parked_serial = 0;
      s.parked_cancel.reset();
      s.pool.Clear();
      s.flow = {};
      s.draw_verify = {};
      s.resizing = false;
      s.dirty = !health_.is_tripped();
      s.unbinding = false;
      SyncPause(id, true);
    }
    images_.reset();
    channel_.reset();
  }

  static int Packet(void* context, Lease key, void* data, uint32_t flags) {
    NSData* bytes = (__bridge NSData*)data;
    size_t size = bytes.length;
    auto& self = *static_cast<RemoteHost*>(context);
    if (self.health_.is_tripped())
      return 0;
    auto it = self.surfaces_.find(key.surface);
    if (it != self.surfaces_.end() && it->second.parked) {
      if (key.epoch != self.epoch_ || key.slot >= 3)
        return 0;
      auto& s = it->second;
      if (!s.NeedsBind() && s.binding.serial &&
          key.generation == s.binding.generation) {
        if (s.parked_cancel)
          self.skipped_.push_back(*s.parked_cancel);
        s.parked_cancel = key;
        return 1;
      }
      self.skipped_.push_back(key);
      return 1;
    }
    if (it == self.surfaces_.end() || it->second.NeedsBind() ||
        !it->second.visible || !it->second.CanProduceFrame()) {
      if (it != self.surfaces_.end() && !it->second.CanProduceFrame())
        it->second.dirty = true;
      self.skipped_.push_back(key);
      return 1;
    }
    auto& s = it->second;
    if (key.epoch != self.epoch_ || key.slot >= 3 ||
        !bytes || !size || size > 8 * 1024 * 1024)
      return 0;
    const auto region = self.api_->region(key.surface);
    gfx::Rect target(s.layout);
    if (region.width) {
      target = gfx::Rect(region.x, region.y, region.width, region.height);
      if (target.IsEmpty() || !gfx::Rect(s.layout).Contains(target))
        return self.Reject(s);
    }
    if (target != s.target) {
      // The first layout (or a changed card) is CPU-only. Rebind before
      // allocating an image. No packet can cross the generation boundary.
      s.target = target;
      s.dirty = true;
      self.skipped_.push_back(key);
      self.Schedule(0);
      return 1;
    }
    auto packet = base::ReadOnlySharedMemoryRegion::Create(size);
    if (!packet.IsValid())
      return self.Reject(s);
    [bytes getBytes:packet.mapping.data() length:size];
    VLOG(1) << "RemoteHost packet epoch=" << key.epoch << " flags=" << flags
            << " bytes=" << size << " scale=" << s.scale
            << " target=" << s.target.ToString() << " shade=" << int(region.shade);
    if (!s.flow.Push(key, flags == 3, std::move(packet.region),
                     region.shade, s.watch ? s.watch->ticket() : 0))
      return self.Reject(s);
    self.SubmitNext(s);
    return 1;
  }

  int Reject(Surface& s) {
    s.dirty = true;
    Schedule();
    return 0;
  }

  bool CreateBuffer(Surface& s, Pool::Buffer& buffer) {
    const auto& target = s.target;
    const gfx::Size pixels(
        ZanRemotePixelExtent(target.x(), target.width(), s.scale),
        ZanRemotePixelExtent(target.y(), target.height(), s.scale));
    gpu::SharedImageInfo info(
        viz::SinglePlaneFormat::kBGRA_8888, pixels, gfx::ColorSpace::CreateSRGB(),
        kTopLeft_GrSurfaceOrigin, kPremul_SkAlphaType,
        gpu::SHARED_IMAGE_USAGE_DISPLAY_READ | gpu::SHARED_IMAGE_USAGE_WEBGPU_WRITE |
            gpu::SHARED_IMAGE_USAGE_SCANOUT,
        gpu::kZanUISharedImage);
    buffer.image = images_->CreateSharedImage(info, gpu::kNullSurfaceHandle);
    if (!buffer.image)
      return false;
    buffer.token = buffer.image->creation_sync_token();
    return true;
  }

  void SubmitNext(Surface& s) {
    if (health_.is_tripped() || retry_pending_ || s.parked || s.NeedsBind() ||
        !s.flow.ready() ||
        (s.watch && s.watch->waiting()))
      return;
    bool create_failed = false;
    auto* buffer = s.pool.Acquire([&](Pool::Buffer& fresh) {
      if (!CreateBuffer(s, fresh)) {
        create_failed = true;
        return false;
      }
      return true;
    });
    if (!buffer) {
      if (create_failed) {
        s.dirty = true;
        const auto gpu_state = QueryGpuHardwareState();
        HandleHealthFailure(health_.OnCreateBufferFailed(
            gpu_state.hw_accel_enabled, gpu_state.uses_swiftshader));
      }
      return;
    }
    auto& frame = s.flow.Start();
    buffer->lease = frame.key;
    s.binding = frame.key;
    s.frame_target = s.target;
    s.frame_layout = s.layout;
    s.frame_scale = s.scale;
    Send(Action::kDraw, frame.key, buffer, std::move(frame.packet));
  }

  void Send(Action action, Lease key, Pool::Buffer* buffer,
            base::ReadOnlySharedMemoryRegion packet,
            bool retire_on_release = false) {
    auto f = gpu::mojom::ZanFrame::New();
    f->action = action;
    f->mailbox = buffer ? buffer->image->mailbox() : gpu::Mailbox();
    f->epoch = key.epoch;
    f->generation = key.generation;
    f->serial = key.serial;
    f->surface = key.surface;
    f->slot = key.slot;
    f->packet = std::move(packet);
    Reply reply{key, action, buffer ? buffer->id : 0, retire_on_release};
    replies_.Add(this, f->client.InitWithNewPipeAndPassReceiver(), reply);
    if (action == Action::kUnbind) {
      // Unbind only touches encoder state, never a consumer's mailbox.
      channel_->SubmitZanFrame(std::move(f), {});
      return;
    }
    std::vector<gpu::SyncToken> deps;
    if (buffer->token.HasData())
      deps.push_back(buffer->token);
    buffer->token = channel_->SubmitZanFrame(std::move(f), std::move(deps));
    buffer->image->UpdateDestructionSyncToken(buffer->token);
    if (action == Action::kDraw) {
      if (!buffer->token.verified_flush()) {
        StartVerify(reply, buffer->token);
      } else if (auto* surface = ForReply(reply)) {
        surface->draw_verify = {};
      }
    }
  }

  Surface* ForReply(Reply reply) {
    const auto key = reply.key;
    auto it = surfaces_.find(key.surface);
    if (key.epoch != epoch_ || it == surfaces_.end() ||
        it->second.binding.generation != key.generation ||
        it->second.unbinding != (reply.action == Action::kUnbind))
      return nullptr;
    return &it->second;
  }

  void DispatchVerify(Reply reply, gpu::SyncToken token) {
    // Verification may issue synchronous IPC. Never block the UI on it.
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
        base::BindOnce([](scoped_refptr<gpu::SharedImageInterface> images,
                          gpu::SyncToken sync) {
          images->VerifySyncToken(sync);
          return sync;
        }, images_, token),
        base::BindOnce(&RemoteHost::OnSyncTokenVerified,
                       base::Unretained(this), reply));
  }

  void StartVerify(Reply reply, gpu::SyncToken token) {
    auto* surface = ForReply(reply);
    if (!surface)
      return;
    surface->draw_verify = {reply.key, reply.buffer_id, token, true, false,
                            false, false, false};
    DispatchVerify(reply, token);
  }

  void OnSyncTokenVerified(Reply reply, gpu::SyncToken token) {
    if (health_.is_tripped() || reply.key.epoch != epoch_)
      return;
    if (!channel_ || channel_->IsLost()) {
      if (channel_)
        Lost();
      return;
    }
    auto* surface = ForReply(reply);
    if (!surface || !surface->draw_verify.Matches(reply.key, reply.buffer_id))
      return;
    auto* buffer = surface->pool.FindInUse(reply.buffer_id, reply.key);
    if (!buffer) {
      surface->draw_verify = {};
      return;
    }
    surface->draw_verify.token = token;
    surface->draw_verify.verified = true;
    buffer->token = token;
    if (!surface->draw_verify.done)
      return;
    const bool success = surface->draw_verify.success;
    const bool settling = surface->draw_verify.settling;
    surface->draw_verify = {};
    Resolve(reply, success, settling, token);
  }

  void HandleDone(Reply reply, bool success, bool settling) {
    if (health_.is_tripped())
      return;
    auto key = reply.key;
    auto* surface = ForReply(reply);
    if (!surface)
      return;
    gpu::SyncToken token;
    if (reply.action != Action::kUnbind) {
      auto* buffer = surface->pool.FindInUse(reply.buffer_id, key);
      if (!buffer)
        return;
      token = buffer->token;
    }
    if (reply.action == Action::kDraw) {
      if (!success) {
        surface->draw_verify = {};
        Resolve(reply, false, settling, token);
        return;
      }
      if (surface->draw_verify.Matches(key, reply.buffer_id)) {
        if (surface->draw_verify.verified) {
          token = surface->draw_verify.token;
          surface->draw_verify = {};
          Resolve(reply, true, settling, token);
          return;
        }
        surface->draw_verify.done = true;
        surface->draw_verify.success = true;
        surface->draw_verify.settling = settling;
        return;
      }
      if (!token.verified_flush()) {
        StartVerify(reply, token);
        surface->draw_verify.done = true;
        surface->draw_verify.success = true;
        surface->draw_verify.settling = settling;
        return;
      }
    }
    Resolve(reply, success, settling, token);
  }

  void Done(bool success,
            bool settling,
            const std::optional<std::vector<uint8_t>>& report) override {
    Reply reply = replies_.current_context();
    replies_.Remove(replies_.current_receiver());
    // Before the frame's own completion: the UI settles what its operations
    // came to first, in the order the device reported them.
    if (reports_ && report && !report->empty())
      api_->report(report->data(), report->size());
    HandleDone(reply, success, settling);
  }

  void Resolve(Reply reply, bool success, bool settling, gpu::SyncToken token) {
    auto [key, action, buffer_id, retire_on_release] = reply;
    if (health_.is_tripped() || key.epoch != epoch_)
      return;
    if (channel_->IsLost()) {
      Lost();
      return;
    }
    auto* surface = ForReply(reply);
    if (!surface)
      return;
    auto& s = *surface;
    bool reschedule_now = false;
    if (action == Action::kUnbind) {
      s.unbinding = false;
      s.binding = {};
      s.parked_serial = 0;
      s.parked_cancel.reset();
      s.pool.Clear();
      s.draw_verify = {};
      if (ShouldReleaseShowLockOnUnbindDone(s.preparing, s.CanProduceFrame()))
        s.ReleaseShowLock();
    } else if (action == Action::kRelease) {
      if (!s.pool.ReleaseBuffer(buffer_id, key, token))
        return;
      if (!success)
        s.dirty = true;
      if (s.dirty)
        s.ResetWatch();
      if (retire_on_release && (!s.watch || !s.watch->DeferRelease(key)))
        api_->retire(key, !success);
      SubmitNext(s);
    } else {
      auto* buffer = s.pool.FindInUse(buffer_id, key);
      if (!buffer) {
        if (!s.flow.busy() && !s.unbinding)
          s.ReleaseShowLock();
        return;
      }
      auto frame = s.flow.Finish(key);
      if (!frame) {
        if (!s.flow.busy() && !s.unbinding)
          s.ReleaseShowLock();
        return;
      }
      buffer->token = token;
      bool keep_show_lock = false;
      if (!success) {
        s.pool.ReleaseBuffer(buffer_id, key, token);
        s.dirty = true;
        api_->retire(key, 1);
        s.ReleaseShowLock();
        const auto gpu_state = QueryGpuHardwareState();
        if (AlreadyBackingOff(gpu_state))
          return;
        HandleHealthFailure(health_.OnDrawRejected(
            gpu_state.hw_accel_enabled, gpu_state.uses_swiftshader));
        return;
      } else if (s.dirty || !s.visible || !s.CanProduceFrame() ||
                 !token.verified_flush()) {
        if (!s.parked || !token.verified_flush())
          s.dirty = true;
        Send(Action::kRelease, key, buffer, {}, /*retire_on_release=*/true);
      } else if (key.serial <= s.parked_serial) {
        // A draw started before Park() completed after a quick reopen. Release
        // its buffer and retire the lease without installing stale pixels or
        // forcing a full rebind, then let the reopened frame draw.
        Send(Action::kRelease, key, buffer, {}, /*retire_on_release=*/true);
        keep_show_lock = s.preparing;
        reschedule_now = true;
      } else if (s.watch && s.watch->ticket() &&
                 frame->ticket != s.watch->ticket()) {
        // The GPU still had to apply this delta, but its layout was replaced
        // while the request was in flight. Never install that texture.
        Send(Action::kRelease, key, buffer, {}, /*retire_on_release=*/true);
      } else {
        auto res = viz::TransferableResource::Make(
            buffer->image, viz::TransferableResource::ResourceSource::kUI,
            buffer->token);
        res.synchronization_type =
            viz::TransferableResource::SynchronizationType::kGpuCommandsCompleted;
        s.InstallFrameBounds();
        const bool watched = s.watch && s.watch->ticket();
        s.layer.SetTransferableResource(
            res, base::BindOnce(&RemoteHost::Release, base::Unretained(this),
                                buffer_id, key, buffer->image, watched),
            s.frame_target.size());
        health_.OnFramePresented();
        // Metal has finished encoding. Only a presentation receipt still
        // needs the lease. Viz keeps the image until its own release callback.
        if (!watched)
          api_->retire(key, 0);
        s.Shade(frame->shade);
        if (watched && !s.NeedsBind())
          s.watch->Begin(key, s.layer, buffer->image, buffer->token, frame->ticket);
        s.layer.SchedulePaint(gfx::Rect(s.frame_target.size()));
        VLOG(1) << "RemoteHost queued frame epoch=" << epoch_
                << " generation=" << key.generation << " serial=" << key.serial
                << " surface=" << key.surface << " slot=" << key.slot
                << " target=" << s.frame_target.ToString();
        if (settling) {
          pacing_settling_ = true;
          api_->invalidate(key.surface);
          pacing_settling_ = false;
          ScheduleVsync(FindVisibleCompositor(&s));
        }
      }
      if (!keep_show_lock)
        s.ReleaseShowLock();
      SubmitNext(s);
    }
    if (SurfaceReadyToTick(s, s.CanProduceFrame())) {
      if (settling || (wake_pending_ && !wake_immediate_)) {
        const bool prev_settling = std::exchange(pacing_settling_, true);
        SyncPause(key.surface, false);
        pacing_settling_ = prev_settling;
      } else {
        SyncPause(key.surface, false);
      }
    } else {
      SyncPause(key.surface, true);
    }
    if (s.NeedsBind() || reschedule_now)
      Schedule(0);
    else
      SchedulePendingWake(&s);
  }

  void Release(uint64_t buffer_id, Lease key, Image image,
               bool retire_on_release, const gpu::SyncToken& token, bool lost) {
    if (token.HasData())
      image->UpdateDestructionSyncToken(token);
    if (health_.is_tripped() || key.epoch != epoch_)
      return;
    auto it = surfaces_.find(key.surface);
    if (it == surfaces_.end() || !it->second.Accepts(key))
      return;
    auto& s = it->second;
    auto* buffer = s.pool.FindInUse(buffer_id, key);
    if (!buffer || buffer->image != image)
      return;
    if (lost) {
      s.dirty = true;
      s.ResetWatch();
    }
    buffer->token = token;
    Send(Action::kRelease, key, buffer, {}, retire_on_release);
  }

  const scoped_refptr<base::SingleThreadTaskRunner> ui_ =
      base::SingleThreadTaskRunner::GetCurrentDefault();
  raw_ptr<const ZanRemoteApi> api_ = nullptr;
  scoped_refptr<viz::RasterContextProvider> provider_;
  scoped_refptr<gpu::GpuChannelHost> channel_;
  scoped_refptr<gpu::SharedImageInterface> images_;
  mojo::ReceiverSet<gpu::mojom::ZanFrameClient, Reply> replies_;
  std::map<int, Surface> surfaces_;
  std::vector<Lease> skipped_;
  uint64_t epoch_ = 1;
  bool connecting_ = false;
  bool receipts_ = false;
  bool lazy_boost_css_ = false;
  bool omnibox_delta_ = false;
  bool split_header_ = false;
  bool reports_ = false;
  bool paused_api_ = false;
  bool space_tip_ = false;
  uint32_t ui_capabilities_ = 0;
  const ZanWebViewApi* (*webview_api_getter_)(void) = nullptr;
  raw_ptr<const ZanWebViewApi> webview_api_ = nullptr;
  bool webview_api_init_failed_ = false;
  bool pacing_settling_ = false;
  bool in_tick_ = false;
  bool wake_pending_ = false;
  bool wake_immediate_ = false;
  bool retry_pending_ = false;
  int retry_backoff_ms_ = 0;
  base::RepeatingClosureList fallback_callbacks_;
  bool deferred_trip_reset_ = false;
  MacRemoteGpuHealthPolicy health_;
  raw_ptr<ui::Compositor> vsync_compositor_ = nullptr;
  RemoteVsyncStepPolicy vsync_step_;
  base::OneShotTimer timer_;
};
bool g_mac_remote_load_attempted = false;

}  // namespace

bool IsMacRemoteLoadAttempted() { return g_mac_remote_load_attempted; }

ZanInvarLoader* ZanInvarLoader::Remote() {
  static base::NoDestructor<ZanInvarLoader> loader;
  return loader.get();
}

ZanInvarLoader* ZanInvarLoader::RemoteIfLoaded() {
  return Remote()->is_loaded() && !RemoteHost::Get().is_tripped() ? Remote()
                                                                  : nullptr;
}

ZanInvarLoader* ZanInvarLoader::ForSurface(std::string_view kind) {
  if (!std::ranges::any_of(kZanRemoteKinds, [kind](const auto& entry) {
        return (kRemoteSurfaces & entry.bit) && kind == entry.name;
      }))
    return Get();  // Unsupported surfaces have no loader on macOS.
  auto* loader = Remote();
  if (!loader->attempted_) {
    loader->attempted_ = true;
    g_mac_remote_load_attempted = true;
    const auto gpu_state = QueryGpuHardwareState();
    const auto start_decision = EvaluateMacRemoteStart(
        gpu_state.hw_accel_enabled, gpu_state.uses_swiftshader);
    if (!start_decision.allowed) {
      LOG(WARNING) << "RemoteHost disabled at startup: reason="
                   << MacRemoteRejectReasonName(start_decision.reason)
                   << " (falling back to native Chromium toolbar)";
      return loader;
    }
    if (auto* api = RemoteHost::Get().Start()) {
      loader->capabilities_ = ZAN_INVAR_CAP_OVERLAY_DELTA |
                              ZAN_INVAR_CAP_LITTLE_ZAN_BAR |
                              ZAN_INVAR_CAP_TOP_TOOLBAR;
      loader->attach_ = api->attach;
      loader->attach_ex_ = api->attach_ex;
      loader->native_view_ = api->view;
      loader->push_snapshot_ = api->snapshot;
      loader->invoke_reply_ = api->reply;
      loader->set_insets_ = api->insets;
      loader->put_site_icon_ = api->icon;
      loader->detach_ = api->detach;
      if (RemoteHost::Get().receipts())
        loader->capabilities_ |=
            ZAN_INVAR_CAP_PEEK_RAIL | ZAN_INVAR_CAP_PEEK_HEADER;
      if (RemoteHost::Get().lazy_boost_css())
        loader->capabilities_ |= ZAN_INVAR_CAP_LAZY_BOOST_CSS;
      if (RemoteHost::Get().omnibox_delta())
        loader->capabilities_ |= ZAN_INVAR_CAP_OMNIBOX_DELTA;
      if (RemoteHost::Get().split_header())
        loader->capabilities_ |= ZAN_INVAR_CAP_SPLIT_HEADER;
      if (RemoteHost::Get().space_tip())
        loader->capabilities_ |= ZAN_INVAR_CAP_SPACE_TIP;
      loader->capabilities_ |= RemoteHost::Get().ui_capabilities() &
                               (ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL |
                                ZAN_INVAR_CAP_FOLDER_DELETE_ASK |
                                ZAN_INVAR_CAP_DOWNLOAD_FLIGHT |
                                ZAN_INVAR_CAP_DOWNLOAD_HOLD |
                                ZAN_INVAR_CAP_RAIL_IN_PLACE |
                                ZAN_INVAR_CAP_PEEK_BAR |
                                ZAN_INVAR_CAP_PERMISSION_PROMPT |
                                ZAN_INVAR_CAP_LIVE_PAGES);
      loader->loaded_ = true;
    }
  }
  return (loader->is_loaded() && !RemoteHost::Get().is_tripped()) ? loader
                                                                  : Get();
}

const ZanWebViewApi* GetMacRemoteWebViewApi() {
  return ZanInvarLoader::RemoteIfLoaded() ? RemoteHost::Get().GetWebViewApi()
                                          : nullptr;
}

void PrepareRemoteLayer(ZanInvarLoader* owner,
                        int id,
                        views::NativeViewHost* host,
                        int radius) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded())
    RemoteHost::Get().Prepare(id, host, radius);
}

void SyncRemoteLayer(ZanInvarLoader* owner,
                     int id,
                     views::NativeViewHost* host,
                     int radius) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded())
    RemoteHost::Get().Sync(id, host, radius);
}

void SyncRemoteSidebarLayer(ZanInvarLoader* owner,
                            int id,
                            views::NativeViewHost* host,
                            int radius,
                            bool align_right) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded()) {
    // Clip retained frames before a negative origin can cover web content.
    if (host && host->layer())
      host->layer()->SetMasksToBounds(true);
    RemoteHost::Get().Sync(id, host, radius, align_right);
  }
}

void ParkRemoteLayer(ZanInvarLoader* owner, int id) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded() && id > 0)
    RemoteHost::Get().Park(id);
}

void WatchRemotePresentation(ZanInvarLoader* owner,
                             int id,
                             base::RepeatingClosure changed) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded())
    RemoteHost::Get().Watch(id, std::move(changed));
}

bool RemoteLayerPresented(ZanInvarLoader* owner, int id) {
  return owner && owner == ZanInvarLoader::RemoteIfLoaded() &&
         RemoteHost::Get().Presented(id);
}
int RemoteLayerWidth(ZanInvarLoader* owner, int id) {
  return owner && owner == ZanInvarLoader::RemoteIfLoaded()
             ? RemoteHost::Get().Width(id)
             : 0;
}

base::CallbackListSubscription RegisterMacRemoteFallbackCallback(
    base::RepeatingClosure callback) {
  return RemoteHost::Get().AddFallbackCallback(std::move(callback));
}

}  // namespace zan
