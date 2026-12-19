"""Mock host. Exercise the actual remote host with delayed Viz callbacks."""
from pathlib import Path
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced
from chromium_test_stubs import STD_INCLUDES

MOCK = STD_INCLUDES + r"""#include <array>
#include <optional>
#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "chrome/browser/ui/zan/zan_remote_pool.h"
#define VLOG(x) if (false) std::clog
#define LOG(x) std::clog
#define CHECK(x) assert(x)
#define FROM_HERE 0
template<class T> using raw_ptr = T*;
struct NSData {
  size_t length = 16;
};
namespace base {
struct ReadOnlySharedMemoryRegion;
struct MappedReadOnlyRegion {
  int region = 0;
  struct { void* data() { return nullptr; } } mapping;
  bool IsValid() const { return true; }
};
struct ReadOnlySharedMemoryRegion {
  int value = 0;
  ReadOnlySharedMemoryRegion() = default;
  ReadOnlySharedMemoryRegion(int v) : value(v) {}
  static MappedReadOnlyRegion Create(size_t sz) {
    return {int(sz), {}};
  }
};
struct TimeTicks {};
int Milliseconds(int t) { return t; }
struct OneShotTimer {
  bool running = false;
  int last_delay = -1;
  std::function<void()> cb;
  bool IsRunning() const { return running; }
  template<class T>
  void Start(int, int ms, T* p, void (T::*fn)()) {
    running = true;
    last_delay = ms;
    cb = [p, fn] { (p->*fn)(); };
  }
  void Stop() { running = false; cb = {}; }
  void Fire() {
    assert(running && cb);
    running = false;
    auto fn = std::exchange(cb, {});
    fn();
  }
};
struct RepeatingClosure {
  std::function<void()> f;
  void Run() { f(); }
  explicit operator bool() const { return !!f; }
};
template<class Source, class Observer>
struct ScopedObservation {
  Source* source = nullptr;
  Observer* observer;
  explicit ScopedObservation(Observer* o) : observer(o) {}
  Source* GetSource() { return source; }
  void Reset() { if (source) source->observer = nullptr; source = nullptr; }
  void Observe(Source* s) { source = s; s->observer = observer; }
};
auto Unretained(auto* p) { return p; }
auto BindRepeating(auto f, auto... a) { return RepeatingClosure{std::bind_front(f, a...)}; }
auto BindOnce(auto f, auto... a) { return std::bind_front(f, a...); }
}
namespace gfx {
struct Size {
  int w = 0, h = 0;
  int width() const { return w; }
  int height() const { return h; }
  bool IsEmpty() const { return !w || !h; }
  bool operator==(const Size&) const = default;
};
struct Rect {
  int x_ = 0, y_ = 0;
  Size s;
  Rect() = default;
  explicit Rect(Size sz) : s(sz) {}
  Rect(int x, int y, int w, int h) : x_(x), y_(y), s{w, h} {}
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return s.w; }
  int height() const { return s.h; }
  Size size() const { return s; }
  bool IsEmpty() const { return s.IsEmpty(); }
  bool Contains(const Rect& r) const {
    return r.x_ >= x_ && r.y_ >= y_ && r.x_ + r.s.w <= x_ + s.w &&
           r.y_ + r.s.h <= y_ + s.h;
  }
  bool operator==(const Rect&) const = default;
  int ToString() const { return width(); }
};
struct RoundedCornersF {
  float r = 0;
  explicit RoundedCornersF(float v) : r(v) {}
};
}
namespace gpu {
struct SyncToken {
  int value = 0;
  bool HasData() const { return value; }
  bool verified_flush() const { return value > 0; }
};
}
struct Texture {
  int token = 0;
  void UpdateDestructionSyncToken(gpu::SyncToken t) { token = t.value; }
};
using Image = std::shared_ptr<Texture>;
using zan::CanRemoteSurfaceProduceFrame;
using zan::RemoteFlow;
using zan::ShouldHoldShowLockOnPrepare;
using zan::ShouldReleaseShowLockAfterPrepareTick;
using zan::ShouldReleaseShowLockOnUnbindDone;
using zan::ShouldSkipVisibilityDirtyWhilePreparing;
using Pool = zan::RemoteBufferPool<Image, gpu::SyncToken>;
using Lease = ZanRemoteLease;
enum class Action { kDraw, kRelease, kUnbind };
namespace viz {
struct TransferableResource {
  enum class ResourceSource { kUI };
  enum class SynchronizationType { kGpuCommandsCompleted };
  SynchronizationType synchronization_type;
  int id = 0;
  static TransferableResource Make(Image, ResourceSource, gpu::SyncToken token) {
    TransferableResource resource{};
    resource.id = token.value;
    return resource;
  }
};
}
namespace ui {
struct Compositor;
struct CompositorLock {
  int* counter = nullptr;
  int timeout_ms = 0;
  CompositorLock(int* c, int ms) : counter(c), timeout_ms(ms) {
    if (counter) ++(*counter);
  }
  ~CompositorLock() {
    if (counter) --(*counter);
  }
};
struct CompositorObserver {
  virtual ~CompositorObserver() = default;
  virtual void OnCompositorVisibilityChanged(Compositor*, bool) = 0;
  virtual void OnCompositingShuttingDown(Compositor*) = 0;
};
struct CompositorAnimationObserver {
  bool check_active_duration = true;
  void set_check_active_duration(bool v) { check_active_duration = v; }
  virtual ~CompositorAnimationObserver() = default;
  virtual void OnAnimationStep(base::TimeTicks) = 0;
  virtual void OnCompositingShuttingDown(Compositor*) = 0;
};
struct Compositor {
  struct ContextFactory {
    std::nullptr_t SharedMainThreadRasterContextProvider() { return nullptr; }
  };
  ContextFactory factory;
  CompositorObserver* observer = nullptr;
  CompositorAnimationObserver* anim_observer = nullptr;
  bool visible = true;
  int active_locks = 0;
  int last_lock_timeout_ms = 0;
  bool IsVisible() { return visible; }
  std::unique_ptr<CompositorLock> GetCompositorLock(void*, int timeout_ms) {
    last_lock_timeout_ms = timeout_ms;
    return std::make_unique<CompositorLock>(&active_locks, timeout_ms);
  }
  ContextFactory* context_factory() { return &factory; }
  void Show(bool v) { visible = v; if (observer) observer->OnCompositorVisibilityChanged(this, v); }
  void AddAnimationObserver(CompositorAnimationObserver* o) {
    assert(!anim_observer);
    anim_observer = o;
  }
  void RemoveAnimationObserver(CompositorAnimationObserver* o) {
    assert(anim_observer == o);
    anim_observer = nullptr;
  }
  void Step() {
    if (auto* o = anim_observer) o->OnAnimationStep({});
  }
  void ShutdownAnimation() {
    if (auto* o = anim_observer) o->OnCompositingShuttingDown(this);
  }
};
struct LayerSolidColor {};
struct LayerWithExternalTexture;
struct Layer {
  bool visible = true;
  std::vector<LayerWithExternalTexture*> children;
  void SetVisible(bool v) { visible = v; }
  void Add(LayerWithExternalTexture* child);
  void Remove(LayerWithExternalTexture* child);
};
inline Layer g_default_parent;
struct LayerWithExternalTexture {
  Layer* parent_ = &g_default_parent;
  gfx::Rect bounds;
  bool visible = true;
  float scale = 1;
  std::vector<std::function<void(gpu::SyncToken, bool)>> returns;
  int clears = 0;
  // Mirror Chromium ui::Layer::IsVisible() walking parent chain to root_layer.
  bool IsVisible() { return visible && (!parent_ || parent_->visible); }
  Compositor compositor;
  Compositor* GetCompositor() { return &compositor; }
  Layer* parent() { return parent_; }
  float device_scale_factor() { return scale; }
  void SetFillsBoundsOpaquely(bool) {}
  void SetRoundedCornerRadius(gfx::RoundedCornersF) {}
  void SetBounds(gfx::Rect r) { bounds = r; }
  int pending = 0;
  void ClearTexture() {
    ++clears;
    if (std::exchange(pending, 0))
      std::exchange(returns.back(), {})({}, false);
  }
  bool PrepareTransferableResource(int& id) {
    if (!pending) return false;
    id = std::exchange(pending, 0);
    return true;
  }
  void SetTransferableResource(viz::TransferableResource res, auto callback, gfx::Size size) {
    assert(!pending);
    pending = res.id;
    assert(size == bounds.size());
    returns.emplace_back(std::move(callback));
  }
  void SchedulePaint(gfx::Rect r) { assert(r.size() == bounds.size()); }
};
inline void Layer::Add(LayerWithExternalTexture* child) {
  children.push_back(child);
  child->parent_ = this;
}
inline void Layer::Remove(LayerWithExternalTexture* child) {
  std::erase(children, child);
  if (child->parent_ == this)
    child->parent_ = nullptr;
}
}
namespace views {
struct NativeViewHost {
  ui::Layer layer_;
  gfx::Size size_;
  ui::Layer* layer() { return &layer_; }
  gfx::Size size() const { return size_; }
};
}
namespace content {
struct GpuChannelEstablishFactory {
  void EstablishGpuChannel(auto) {}
};
inline GpuChannelEstablishFactory* GetGpuChannelEstablishFactory() {
  static GpuChannelEstablishFactory factory;
  return &factory;
}
}
struct RailPresentation {
  RailPresentation() = default;
  RailPresentation(auto*, int, base::RepeatingClosure, base::RepeatingClosure)
      : requested(10) {}
  uint64_t requested = 9;
  unsigned begins = 0;
  bool waiting() { return false; }
  uint64_t ticket() { return requested; }
  void Reset() { if (!requested) requested = 11; }
  void Begin(Lease, auto&, const Image& image, gpu::SyncToken token, uint64_t ticket) {
    assert(image && token.verified_flush() && ticket == requested);
    ++begins;
  }
  bool DeferRelease(Lease) { return false; }
};
@STRUCTS@
struct RemoteHost : public ui::CompositorAnimationObserver {
  static constexpr int kVsyncFallbackMs = 16;
  RemoteHost() { set_check_active_duration(false); }
  ~RemoteHost() override { DetachVsync(); }
  uint64_t epoch_ = 1;
  std::map<unsigned, Surface> surfaces_;
  struct Channel {
    bool lost = false;
    int removed = 0;
    bool IsLost() { return lost; }
    void RemoveObserver(void*) { ++removed; }
  };
  std::shared_ptr<Channel> channel_ = std::make_shared<Channel>();
  struct Api {
    int retired = 0, resized = 0, resized_regions = 0, invalidated = 0, ticked = 0, restarted = 0;
    uint64_t last_restart_epoch = 0;
    ZanRemoteRegion last_region{};
    std::map<int, ZanRemoteRegion> regions;
    std::vector<std::pair<Lease, int>> retire_log;
    std::function<void(int)> on_invalidate;
    std::function<void()> on_tick;
    void retire(Lease key, int canceled) {
      ++retired;
      retire_log.emplace_back(key, canceled);
    }
    bool resize(int, int, int, float) { ++resized; return true; }
    bool resize_region(int, int, int, float, ZanRemoteRegion r) {
      ++resized_regions;
      last_region = r;
      return true;
    }
    ZanRemoteRegion region(int id) {
      auto it = regions.find(id);
      return it != regions.end() ? it->second : ZanRemoteRegion{};
    }
    void invalidate(int id) { ++invalidated; if (on_invalidate) on_invalidate(id); }
    void tick(double) { ++ticked; if (on_tick) on_tick(); }
    bool restart(uint64_t epoch) {
      ++restarted;
      last_restart_epoch = epoch;
      return true;
    }
  };
  std::unique_ptr<Api> api_ = std::make_unique<Api>();
  Api& api = *api_;
  struct Provider {
    int observers = 0;
    void AddObserver(void*) { ++observers; }
    void RemoveObserver(void*) { --observers; }
  };
  std::shared_ptr<Provider> provider_ = std::make_shared<Provider>();
  struct Replies {
    int clears = 0;
    void Clear() { ++clears; }
  } replies_;
  struct Images {
    int resets = 0;
    void reset() { ++resets; }
  } images_;
  bool connecting_ = false;
  std::vector<Lease> skipped_;
  bool receipts_ = true;
  bool pacing_settling_ = false;
  bool in_tick_ = false;
  bool wake_pending_ = false;
  bool wake_immediate_ = false;
  raw_ptr<ui::Compositor> vsync_compositor_ = nullptr;
  base::OneShotTimer timer_;
  int& delay = timer_.last_delay;
  int ticks = 0;
  bool next_draw_unverified = false;
  std::vector<Reply> sent;
  std::vector<std::pair<Reply, gpu::SyncToken>> pending_verifies;
  int created_buffers = 0;
  bool CreateBuffer(Surface&, Pool::Buffer& buffer) {
    ++created_buffers;
    buffer.image = std::make_shared<Texture>();
    return true;
  }
  void Send(Action action, Lease key, Pool::Buffer* buffer, base::ReadOnlySharedMemoryRegion, bool retire = false) {
    assert((action == Action::kUnbind) == !buffer);
    Reply reply{key, action, buffer ? buffer->id : 0, retire};
    sent.push_back(reply);
    if (action == Action::kDraw && next_draw_unverified) {
      next_draw_unverified = false;
      buffer->token = {-int(key.serial)};
      StartVerify(reply, buffer->token);
    }
  }
  void DispatchVerify(Reply reply, gpu::SyncToken token) {
    pending_verifies.emplace_back(reply, token);
  }
  void Connected(uint64_t, void*) {}
  @METHODS@
};
@PEEK@
int main() {
  TestPeekReplacementBeforeCommit();
  TestScanoutPressure();
  TestWakeSchedulesZeroDelay();
  TestParallelVerifyBeforeDone();
  TestDoneBeforeParallelVerifyAndStaleDiscard();
  TestVsyncPacingIdleDetachAndFailOpen();
  TestBusyKeypressWakeDoesNotFreeze();
  TestContinuousPionAnimationVsyncNoFreeze();
  TestParkPreservesBindingAndPoolOnReopen();
  TestParkInFlightDrawReleasesWithoutDirty();
  TestParkThenDestroyUnbindsAndErases();
  TestParkTargetChangedOnReopenRebindsCleanly();
  TestParkMultiSurfaceSidebarTickNoDesync();
  TestSettleWakeDoesNotStallAllSurfaces();
  TestStalePreHideFrameDiscardedAfterQuickReopen();
  TestGpuChannelLossResetsParkedSerialAndAcceptsNewEpochFrames();
  TestPrepareShowLockSurvivesResizeUnbindAndTargetChange();
  TestStalePreHideWithSidebarQueuedFreshFrame();
  TestStalePreHideResolvesWhileParkedThenReopen();
  TestStalePreHideSyncOnlyReopen();
  // Pre-show Prepare(): acquires 16ms CompositorLock, synchronously ticks &
  // dispatches GPU draw while compositor is still invisible, suppresses
  // spurious visibility dirtying on ShowInactive, avoids redundant Sync(),
  // and releases lock immediately on Resolve() or fail-open when idle.
  {
    RemoteHost ph;
    views::NativeViewHost host;
    host.size_ = {640, 420};
    ph.Sync(7, &host, 0);
    Surface& ps = ph.surfaces_[7];
    ps.layer.compositor.visible = true;
    ph.Tick();
    assert(!ps.NeedsBind());
    const Lease k1{1, 1, 1, 7, 0};
    assert(ps.flow.Push(k1, true, 1, 0, 0));
    ph.SubmitNext(ps);
    ph.Resolve(ph.sent.back(), true, false, {1});
    assert(ps.binding.serial == 1);
    ph.Park(7);
    // Simulate NativeWidgetMacNSWindowHost::OnVisibilityChanged(false):
    // both compositor->SetVisible(false) AND root_layer->SetVisible(false)
    // so s.layer.IsVisible() walks parent chain and returns false.
    host.layer_.SetVisible(false);
    ps.layer.compositor.visible = false;
    assert(ps.parked && !ps.layer.IsVisible() && !ps.Showing() &&
           ps.layer.compositor.active_locks == 0);

    // Production Show() order: SyncBounds() calls Sync() before Prepare(),
    // which acquires the 16ms CompositorLock and synchronously ticks while
    // ancestor root_layer is still hidden (layer.IsVisible() == false).
    ph.api.on_tick = [&] {
      NSData data{16};
      assert(RemoteHost::Packet(&ph, {1, 1, 2, 7, 1}, &data, 3) == 1);
    };
    const size_t sent_before = ph.sent.size();
    ph.Sync(7, &host, 0);
    assert(!ps.parked && !ps.NeedsBind());
    ph.Prepare(7, &host, 0);
    assert(ps.preparing && ps.show_lock && ps.layer.compositor.active_locks == 1);
    assert(ps.layer.compositor.last_lock_timeout_ms == 16);
    assert(ph.sent.size() == sent_before + 1 && ph.sent.back().action == Action::kDraw);
    // ShowInactive makes root_layer and compositor visible: must not dirty or rebind.
    host.layer_.SetVisible(true);
    ps.layer.compositor.Show(true);
    assert(ps.layer.IsVisible() && !ps.dirty && !ph.timer_.IsRunning());
    // Sync() after ShowInactive with unchanged geometry/scale is a no-op.
    const int inv_before = ph.api.invalidated;
    ph.Sync(7, &host, 0);
    assert(ph.api.invalidated == inv_before && !ph.timer_.IsRunning());
    // Resolve() installs texture and immediately releases CompositorLock.
    ph.Resolve(ph.sent.back(), true, false, {2});
    assert(!ps.preparing && !ps.show_lock && ps.layer.compositor.active_locks == 0);

    // Fail-open guard: Sync() -> Prepare() when Tick() produces no draw releases lock immediately.
    ph.Park(7);
    host.layer_.SetVisible(false);
    ps.layer.compositor.visible = false;
    ph.api.on_tick = {};
    ph.Sync(7, &host, 0);
    ph.Prepare(7, &host, 0);
    assert(!ps.preparing && !ps.show_lock && ps.layer.compositor.active_locks == 0);

    // Re-entrancy guard: Prepare() called while in_tick_ releases lock and schedules.
    ph.Park(7);
    host.layer_.SetVisible(false);
    ps.layer.compositor.visible = false;
    ph.Sync(7, &host, 0);
    ph.in_tick_ = true;
    ph.Prepare(7, &host, 0);
    ph.in_tick_ = false;
    assert(!ps.preparing && !ps.show_lock && ps.layer.compositor.active_locks == 0);
    assert(ph.timer_.IsRunning() && ph.timer_.last_delay == 0);
  }
  RemoteHost h;
  Surface& s = h.surfaces_[1];
  int wakes = 0;
  s.wake.f = [&]{ ++wakes; };
  s.ObserveVisibility();
  assert(!s.Showing());
  s.visible = true;
  s.watch = std::make_unique<RailPresentation>();
  s.Resize({240,840}); assert(s.Showing());
  h.Rebind(s, 1, true);
  for (unsigned i = 1; i <= 20; ++i) {
    const Lease key{1,i,1,1,0};
    const gfx::Rect old = s.target;
    const auto installed = s.layer.bounds;
    assert(s.flow.Push(key, true, 1, 0, 9));
    h.SubmitNext(s);
    assert(h.sent.back().action == Action::kDraw);
    if (i < 20) {
      s.Resize({240,840 - int(i)*7});
      h.Rebind(s, 1, true);
      assert(h.sent.back().action == Action::kDraw && s.layer.bounds == installed);
    }
    h.Resolve(h.sent.back(), true, false, {1});
    assert(s.layer.bounds == old && !s.layer.clears && s.layer.returns.size() == i);
    assert(!h.api.retired && s.watch->begins == (i == 20 ? 1u : 0u));
    int resource = 0;
    assert(s.layer.PrepareTransferableResource(resource) && resource == 1);
    if (i == 20) break;
    assert(h.delay == 0);
    h.Rebind(s, 1, true);
    assert(h.sent.back().action == Action::kUnbind && s.unbinding);
    h.Resolve(h.sent.back(), true, false, {});
    h.Rebind(s, 1, true);
    assert(s.layer.bounds == old && !s.layer.clears && !s.NeedsBind());
  }
  assert(h.api.resized == 20);
  const auto count = h.sent.size();
  for (int i=0; i<19; ++i) s.layer.returns[i]({10}, true);
  assert(h.sent.size() == count && !s.NeedsBind() && !h.api.retired);
  s.layer.returns.back()({20}, false);
  assert(h.sent.back().action == Action::kRelease && !h.api.retired);
  const auto release = h.sent.back();
  assert(release.retire_on_release);
  assert(s.pool.FindInUse(release.buffer_id, release.key)->image->token == 20);
  h.Resolve(release, true, false, {21});
  assert(h.api.retired == 1);
  assert(h.ForReply(release) == &s);
  assert(!h.ForReply({{2,20,1,1,0},Action::kRelease,1,true}));
  assert(!h.ForReply({{1,19,1,1,0},Action::kRelease,1,true}));
  const Lease hidden{1,20,2,1,0};
  assert(s.flow.Push(hidden, true, 1, 0, 9));
  h.SubmitNext(s);
  assert(s.flow.busy());
  s.layer.compositor.Show(false);
  assert(wakes == 1 && !s.Showing() && s.dirty);
  h.Resolve(h.sent.back(), true, false, {22});
  assert(s.layer.returns.size() == 20 && h.sent.back().action == Action::kRelease);
  h.Rebind(s, 1, false);
  assert(s.layer.clears == 1);
  assert(!h.ForReply(release));
  h.Resolve(h.sent.back(), true, false, {});
  s.layer.compositor.Show(true);
  assert(wakes == 2 && s.Showing());
  h.Rebind(s, 1, s.Showing());
  assert(!s.NeedsBind() && h.api.resized == 21);
  const Lease restored{1,21,1,1,0};
  assert(s.flow.Push(restored, true, 1, 0, 9));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {23});
  assert(s.layer.returns.size() == 21 && s.watch->begins == 2);
  s.layer.compositor.observer->OnCompositingShuttingDown(&s.layer.compositor);
  assert(!s.layer.compositor.observer && s.dirty);
  h.surfaces_.erase(1);
  assert(!h.ForReply(release));
  puts("remote_resize_test: PASS 20 scanout frames, full pool wakeup, 20 consecutive resizes, late Viz releases, no stale receipt, hide/restore, shutdown, Peek replacement before commit");
}
"""

if __name__ == "__main__":
    src = (ZAN_DIR / "zan_remote_gpu_mac.mm").read_text(encoding="utf-8")
    structs = "\n".join(extract_braced(src, sig) + ";" for sig in
                        ("struct Reply", "struct Surface"))
    structs = structs.replace(extract_braced(src, "void Shade("), "void Shade(uint8_t) {}")
    methods = "\n".join(extract_braced(src, sig) for sig in (
        "static void Wake(",
        "void SchedulePendingWake(",
        "void Schedule(",
        "ui::Compositor* FindVisibleCompositor(",
        "void DetachVsync(",
        "void ScheduleVsync(",
        "void OnAnimationStep(",
        "void OnCompositingShuttingDown(ui::Compositor* compositor)",
        "void StartVerify(",
        "void OnSyncTokenVerified(",
        "void HandleDone(",
        "void Watch(",
        "void Park(",
        "bool ConfigureSurface(",
        "void Prepare(",
        "void Sync(",
        "void Tick(",
        "void Lost(",
        "static int Packet(",
        "int Reject(",
        "Surface* ForReply(",
        "void Rebind(",
        "void SubmitNext(",
        "void Resolve(",
        "void Release(uint64_t",
    ))
    methods = methods.replace(
        "void Tick() {",
        "void Tick() {\n    ++ticks;",
        1,
    ).replace(
        "NSProcessInfo.processInfo.systemUptime * 1000",
        "0",
    ).replace(
        "NSData* bytes = (__bridge NSData*)data;",
        "NSData* bytes = static_cast<NSData*>(data);",
    ).replace(
        "size_t size = bytes.length;",
        "size_t size = bytes ? bytes->length : 0;",
    ).replace(
        "[bytes getBytes:packet.mapping.data() length:size];",
        "(void)bytes;",
    )
    peek = Path(__file__).with_name("fixtures") / "zan_remote_gpu_host_test.cc"
    code = MOCK.replace("@STRUCTS@", structs).replace("@METHODS@", methods)
    compile_and_run(code.replace("@PEEK@", peek.read_text(encoding="utf-8")),
                    "remote_resize_test")
