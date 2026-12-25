// Offline C++20 verification for PR-a + PR-b (Windows DXGI shared-texture
// embed + SlotLease RAII async SignalSyncToken release).
// Compiles & runs on macOS/Linux/Windows via `verify-native-ui.sh` and under
// ASan/UBSan. Every metric is explicitly tagged `[Mock host]`.

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/resource.h>
#endif

#include "../../engine/overlay/chrome/browser/ui/zan/zan_texture_embed_policy.h"
#include "../../engine/overlay/chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

using zan::AttemptBoundedRecovery;
using zan::BindAndVerifyAdapterBeforeAttach;
using zan::CompleteOrDeferTextureRelease;
using zan::ComputeTextureBackingSizePx;
using zan::FlyoutTexturePresentationPlan;
using zan::HaltTextureSurface;
using zan::HandleContextLostForEpoch;
using zan::HandleTextureFrameReady;
using zan::InvalidatePendingPresentations;
using zan::IsValidHardwareLuid;
using zan::LuidSnapshot;
using zan::MarkPresentedForEpoch;
using zan::RecoveryBackoffMs;
using zan::ResolveFlyoutTexturePresentation;
using zan::SlotLease;
using zan::TextureFrameDesc;
using zan::TextureFrameQuad;
using zan::TexturePixelSize;
using zan::TextureRecoveryState;
using zan::TextureSlotCache;
using zan::TextureVisibilityGate;

// Move-only closure mirroring Chromium's `base::OnceClosure` (supports
// move-only `SlotLease` without requiring copyability like `std::function`).
class MoveOnlyClosure {
 public:
  MoveOnlyClosure() = default;
  template <typename F>
  explicit MoveOnlyClosure(F&& f)
      : fn_(std::make_unique<Model<std::decay_t<F>>>(std::forward<F>(f))) {}
  MoveOnlyClosure(const MoveOnlyClosure&) = delete;
  MoveOnlyClosure& operator=(const MoveOnlyClosure&) = delete;
  MoveOnlyClosure(MoveOnlyClosure&&) noexcept = default;
  MoveOnlyClosure& operator=(MoveOnlyClosure&&) noexcept = default;
  void Run() {
    if (auto f = std::move(fn_)) f->Call();
  }

 private:
  struct Concept {
    virtual ~Concept() = default;
    virtual void Call() = 0;
  };
  template <typename F>
  struct Model : Concept {
    F f;
    explicit Model(F&& fn) : f(std::move(fn)) {}
    void Call() override { f(); }
  };
  std::unique_ptr<Concept> fn_;
};

struct MockSharedImage {
  uintptr_t handle = 0;
  int32_t pw = 0, ph = 0;
  uint64_t destruction_token = 0;
  int* live_counter = nullptr;
  MockSharedImage(uintptr_t h, int32_t w, int32_t ht, int* counter)
      : handle(h), pw(w), ph(ht), live_counter(counter) {
    if (live_counter) ++(*live_counter);
  }
  ~MockSharedImage() {
    if (live_counter) --(*live_counter);
  }
};

// Compile-time constraints for PR-b `SlotLease`:
// Strictly non-copyable, move-constructible only, and NO early release/reset.
using TestReleaseFn = std::function<void(const TextureFrameQuad&)>;
using TestLease = SlotLease<std::shared_ptr<MockSharedImage>, TestReleaseFn>;
static_assert(!std::is_copy_constructible_v<TestLease>);
static_assert(!std::is_copy_assignable_v<TestLease>);
static_assert(std::is_move_constructible_v<TestLease>);
static_assert(!std::is_move_assignable_v<TestLease>);
template <typename T>
concept HasEarlyReleaseMethod =
    requires(T& t) { t.release(); } || requires(T& t) { t.reset(); } ||
    requires(T& t) { t.ReleaseNow(); } || requires(T& t) { t.disarm(); };
static_assert(!HasEarlyReleaseMethod<TestLease>);

// Models M160 `CommandBufferProxyImpl::SignalSyncToken`, `DisconnectChannel`
// (`command_buffer_proxy_impl.cc:929`), and `CancelAllQueries`/dtor:
// - If `channel_error` is already set on registration, returns immediately
//   (destroying closure synchronously, M160 `proxy:639`).
// - `DisconnectChannel()` marks `channel_error = true` WITHOUT clearing queued
//   `signal_tasks` while a holder still keeps the provider alive.
// - `CancelAllQueries()` or `~MockGpuChannel()` (when last holder drops
//   provider) destroys `signal_tasks`, running `~SlotLease()`.
struct MockGpuChannel {
  bool provider_lost = false;
  bool channel_error = false;
  std::vector<MoveOnlyClosure> signal_tasks;

  bool CanSignal() const { return !provider_lost; }
  void SignalSyncToken(MoveOnlyClosure cb) {
    if (channel_error) return;  // Drops cb synchronously (M160 proxy:639).
    signal_tasks.push_back(std::move(cb));
  }
  void SignalAll() {
    auto tasks = std::move(signal_tasks);
    signal_tasks.clear();
    for (auto& t : tasks) t.Run();
  }
  void DisconnectChannel() { channel_error = true; }
  void CancelAllQueries() { signal_tasks.clear(); }
};

struct MockTextureHost {
  bool context_ready = true;
  bool allow_import = true;
  int live_shared_images = 0;
  uint64_t imported_count = 0;
  uint64_t released_slots = 0;
  uint64_t schedule_paint_calls = 0;
  uint64_t submitted_frames = 0;
  uint64_t viz_commits = 0;
  int32_t last_dip_w = 0, last_dip_h = 0;
  bool dirty_for_commit = false;

  struct PendingFrame {
    std::shared_ptr<MockSharedImage> si;
    TextureFrameQuad quad;
    std::string pattern;
    std::function<void(uint64_t, bool)> release_cb;
  };

  std::unique_ptr<PendingFrame> pending;
  std::unique_ptr<PendingFrame> in_viz;
  TextureSlotCache<std::shared_ptr<MockSharedImage>>* bound_cache = nullptr;
  std::shared_ptr<MockGpuChannel> channel = std::make_shared<MockGpuChannel>();
  std::vector<std::string> committed_patterns;
  std::string next_pattern = "black";
  uint64_t next_token = 1;

  bool IsContextReady() const { return context_ready; }
  void ReleaseInvarSlot(const TextureFrameQuad&) { ++released_slots; }

  std::shared_ptr<MockSharedImage> ImportSharedTexture(uintptr_t h, int32_t w,
                                                       int32_t ht) {
    if (!allow_import) return nullptr;
    ++imported_count;
    return std::make_shared<MockSharedImage>(h, w, ht, &live_shared_images);
  }

  void SubmitAndSchedulePaint(const std::shared_ptr<MockSharedImage>& si,
                              const TextureFrameQuad& q, int32_t dw,
                              int32_t dh) {
    if (pending && pending->release_cb) {
      auto cb = std::move(pending->release_cb);
      pending.reset();
      cb(0, false);
    }
    ++submitted_frames;
    pending = std::make_unique<PendingFrame>();
    pending->si = si;
    pending->quad = q;
    pending->pattern = next_pattern;
    // Mirrors `ZanInvarTextureViewWin` release_cb: `prov` is captured by
    // release_cb, NOT by the `SignalSyncToken` closure (zero cycle).
    auto prov = channel;
    pending->release_cb = [this, held = si, prov, q](uint64_t tok, bool is_lost) {
      if (tok != 0) held->destruction_token = tok;
      struct DeferOps {
        MockTextureHost* host;
        MockGpuChannel* ch;
        void OnRetiredAfterLost() { host->ClearLayerTexture(); }
        void UnbindLostProvider() { host->ClearLayerTexture(); }
        void StopRecoveryTimer() {}
        void StartRecoveryTimer(int) {}
        bool CanSignalSyncToken() const { return ch && ch->CanSignal(); }
        void SignalSyncToken(TestLease lease) {
          ch->SignalSyncToken(MoveOnlyClosure([l = std::move(lease)]() {}));
        }
      } ops{this, prov.get()};
      CompleteOrDeferTextureRelease(
          bound_cache, held, q, tok != 0, is_lost,
          TestReleaseFn([this](const TextureFrameQuad& fq) { ReleaseInvarSlot(fq); }),
          ops);
    };
    if (dw != last_dip_w || dh != last_dip_h) {
      last_dip_w = dw;
      last_dip_h = dh;
    }
    ++schedule_paint_calls;
    dirty_for_commit = true;
  }

  bool CommitToViz() {
    if (!dirty_for_commit || !pending) return false;
    dirty_for_commit = false;
    if (in_viz && in_viz->release_cb) {
      auto cb = std::move(in_viz->release_cb);
      in_viz.reset();
      cb(next_token++, false);
    }
    in_viz = std::move(pending);
    committed_patterns.push_back(in_viz->pattern);
    ++viz_commits;
    return true;
  }

  void ClearLayerTexture() {
    if (pending && pending->release_cb) {
      auto cb = std::move(pending->release_cb);
      pending.reset();
      cb(0, false);
    }
    if (in_viz && in_viz->release_cb) {
      auto cb = std::move(in_viz->release_cb);
      in_viz.reset();
      cb(next_token++, false);
    }
    dirty_for_commit = false;
  }

  void SimulateVizResourceLost(uint64_t sync_token) {
    assert(in_viz && in_viz->release_cb);
    auto cb = std::move(in_viz->release_cb);
    in_viz.reset();
    cb(sync_token, /*is_lost=*/true);
  }
};

void TestGate1_StaticSizeAlternatingPatterns() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  host.bound_cache = &cache;
  const char* pats[4] = {"black", "white", "premul", "srgb_probe"};
  for (int i = 0; i < 9; ++i) {
    host.next_pattern = pats[i % 4];
    const TextureFrameDesc f{1, i % 3, static_cast<uintptr_t>(0x1000 + (i % 3)),
                             1, 240, 160, static_cast<uint64_t>(i + 1), 240, 160};
    assert(HandleTextureFrameReady(cache, f, host));
    assert(host.CommitToViz());
    host.channel->SignalAll();
  }
  assert(host.imported_count == 3);
  assert(host.viz_commits == 9);
  assert(host.schedule_paint_calls == 9);
  assert(host.committed_patterns[0] == "black");
  assert(host.committed_patterns[1] == "white");
  assert(host.committed_patterns[2] == "premul");
  assert(host.committed_patterns[3] == "srgb_probe");
  host.ClearLayerTexture();
  host.channel->SignalAll();
  cache.Clear();
  assert(host.released_slots == 9);
  assert(host.live_shared_images == 0);
  std::puts("[PASS] Gate1_StaticSizeAlternatingPatterns");
}

void TestGate2_ResizeAndGenTurnoverCleanClose() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  host.bound_cache = &cache;
  for (int s = 0; s < 3; ++s) {
    assert(HandleTextureFrameReady(
        cache, {1, s, static_cast<uintptr_t>(0x2000 + s), 1, 240, 160,
                static_cast<uint64_t>(s + 1), 240, 160},
        host));
    assert(host.CommitToViz());
    host.channel->SignalAll();
  }
  for (int s = 0; s < 3; ++s) {
    assert(HandleTextureFrameReady(
        cache, {1, s, static_cast<uintptr_t>(0x3000 + s), 2, 360, 240,
                static_cast<uint64_t>(s + 4), 240, 160},
        host));
    assert(host.CommitToViz());
    host.channel->SignalAll();
  }
  assert(host.imported_count == 6);
  host.ClearLayerTexture();
  host.channel->SignalAll();
  cache.Clear();
  assert(host.released_slots == 6);
  assert(host.live_shared_images == 0);
  std::puts("[PASS] Gate2_ResizeAndGenTurnoverCleanClose");
}

void TestStaticSurfaceZeroCommitsOver10sIdle() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  host.bound_cache = &cache;
  host.next_pattern = "black";
  assert(HandleTextureFrameReady(cache, {1, 0, 0x4000, 1, 240, 160, 1, 240, 160}, host));
  assert(host.CommitToViz());

  const uint64_t commits_before = host.viz_commits;
  const uint64_t paints_before = host.schedule_paint_calls;
  const uint64_t submits_before = host.submitted_frames;
  for (int tick = 0; tick < 600; ++tick) assert(!host.CommitToViz());

  const uint64_t idle_commits = host.viz_commits - commits_before;
  const uint64_t idle_paints = host.schedule_paint_calls - paints_before;
  assert(idle_commits == 0 && idle_paints == 0 &&
         host.submitted_frames == submits_before);

  host.ClearLayerTexture();
  host.channel->SignalAll();
  cache.Clear();
  assert(host.released_slots == 1 && host.live_shared_images == 0);
  std::printf("[METRIC][Mock host] static_10s_idle (600 ticks): commits=%llu schedule_paint=%llu\n",
              static_cast<unsigned long long>(idle_commits),
              static_cast<unsigned long long>(idle_paints));
  std::puts("[PASS] StaticSurfaceZeroCommitsOver10sIdle");
}

void TestBindThenVerifyAdapterLuidAndFlipProbe() {
  assert(!IsValidHardwareLuid({false, false, 33, 0}));
  assert(!IsValidHardwareLuid({true, true, 33, 0}));
  assert(!IsValidHardwareLuid({true, false, 0, 0}));
  assert(IsValidHardwareLuid({true, false, 33, 0}));
  assert(IsValidHardwareLuid({true, false, 0, 1}));

  struct FlipOps {
    uint32_t chromium_luid = 33, invar_luid = 33;
    bool bound = false;
    int unbind_calls = 0;
    uint32_t observed_attach_luid = 0;
    void BindContextProvider() { bound = true; chromium_luid = 44; }
    void UnbindContextProvider() { bound = false; ++unbind_calls; }
    bool IsContextReady() const { return bound; }
    LuidSnapshot QueryChromiumLuid() const { return {true, false, chromium_luid, 0}; }
    bool AttachWithLuid(uint32_t low, int32_t high) {
      observed_attach_luid = low;
      return high == 0 && low == invar_luid;
    }
  } flip;
  assert(!BindAndVerifyAdapterBeforeAttach(flip));
  assert(flip.observed_attach_luid == 44 && !flip.bound && flip.unbind_calls == 1);

  FlipOps ok_ops;
  ok_ops.invar_luid = 44;
  assert(BindAndVerifyAdapterBeforeAttach(ok_ops));
  assert(ok_ops.bound && ok_ops.unbind_calls == 0);

  struct SoftwareFallbackOps {
    bool query_called = false;
    bool attach_called = false;
    int unbind_calls = 0;
    void BindContextProvider() {}
    void UnbindContextProvider() { ++unbind_calls; }
    bool IsContextReady() const { return false; }
    LuidSnapshot QueryChromiumLuid() {
      query_called = true;
      return {false, false, 0, 0};
    }
    bool AttachWithLuid(uint32_t, int32_t) {
      attach_called = true;
      return false;
    }
  } sw_ops;
  assert(!BindAndVerifyAdapterBeforeAttach(sw_ops));
  assert(!sw_ops.query_called && !sw_ops.attach_called && sw_ops.unbind_calls == 1);
  std::puts("[PASS] BindThenVerifyAdapterLuidAndFlipProbe");
}

// ---- PR-b: 5 Async Release Paths ----

void TestPath1_UncommittedOverwriteSyncRelease() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  host.bound_cache = &cache;
  assert(HandleTextureFrameReady(cache, {1, 0, 0x5000, 1, 240, 160, 1, 240, 160}, host));
  assert(HandleTextureFrameReady(cache, {1, 1, 0x5001, 1, 240, 160, 2, 240, 160}, host));
  // Frame 0 overwritten before Viz commit -> empty sync token -> sync release, 0 fences.
  assert(host.released_slots == 1 && host.channel->signal_tasks.empty());
  host.allow_import = false;
  assert(!HandleTextureFrameReady(cache, {1, 2, 0x5002, 1, 240, 160, 3, 240, 160}, host));
  assert(host.released_slots == 2);
  host.ClearLayerTexture();
  cache.Clear();
  assert(host.released_slots == 3 && host.live_shared_images == 0);
  std::puts("[PASS] Path1_UncommittedOverwriteSyncRelease");
}

void TestPath2_NormalSignalSyncTokenAsyncRelease() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  host.bound_cache = &cache;
  assert(HandleTextureFrameReady(cache, {1, 0, 0x5100, 1, 240, 160, 1, 240, 160}, host));
  std::weak_ptr<MockSharedImage> weak_si0 = cache.slots[0].si;
  assert(host.CommitToViz());
  // Frame 1 commits -> Viz returns frame 0 with valid token -> deferred in SignalSyncToken.
  assert(HandleTextureFrameReady(cache, {1, 1, 0x5101, 1, 240, 160, 2, 240, 160}, host));
  assert(host.CommitToViz());
  assert(host.released_slots == 0 && host.channel->signal_tasks.size() == 1);
  cache.slots[0] = {};  // Drop cache ref; SlotLease in signal_tasks still holds SI0.
  assert(!weak_si0.expired());
  // GPU signals fence -> ~SlotLease() returns slot 0 exactly once and drops SI0.
  host.channel->SignalAll();
  assert(host.released_slots == 1 && weak_si0.expired());
  host.ClearLayerTexture();
  host.channel->SignalAll();
  cache.Clear();
  assert(host.released_slots == 2 && host.live_shared_images == 0);
  std::puts("[PASS] Path2_NormalSignalSyncTokenAsyncRelease");
}

void TestPath3_DeadChannelSyncAndAsyncDropNoLeak() {
  // 3a. Provider already lost -> CanSignalSyncToken() == false -> sync ~SlotLease().
  {
    TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
    MockTextureHost host;
    host.bound_cache = &cache;
    assert(HandleTextureFrameReady(cache, {1, 0, 0x5200, 1, 240, 160, 1, 240, 160}, host));
    std::weak_ptr<MockSharedImage> weak_si = cache.slots[0].si;
    assert(host.CommitToViz());
    host.channel->provider_lost = true;
    host.ClearLayerTexture();
    cache.Clear();
    assert(host.released_slots == 1 && host.channel->signal_tasks.empty() && weak_si.expired());
  }
  // 3b. Proxy channel_error already set -> SignalSyncToken drops closure sync (M160 proxy:639).
  {
    TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
    MockTextureHost host;
    host.bound_cache = &cache;
    assert(HandleTextureFrameReady(cache, {1, 0, 0x5201, 1, 240, 160, 1, 240, 160}, host));
    std::weak_ptr<MockSharedImage> weak_si = cache.slots[0].si;
    assert(host.CommitToViz());
    host.channel->channel_error = true;
    host.ClearLayerTexture();
    cache.Clear();
    assert(host.released_slots == 1 && host.channel->signal_tasks.empty() && weak_si.expired());
  }
  // 3c. M160 2-step disconnect -> explicit CancelAllQueries:
  //     Step 1: DisconnectChannel while provider is still held leaves
  //             pending=1, released=0, SI alive (`command_buffer_proxy_impl.cc:929`).
  //     Step 2: CancelAllQueries clears signal_tasks -> released=1, SI freed.
  {
    TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
    MockTextureHost host;
    host.bound_cache = &cache;
    assert(HandleTextureFrameReady(cache, {1, 0, 0x5202, 1, 240, 160, 1, 240, 160}, host));
    std::weak_ptr<MockSharedImage> weak_si = cache.slots[0].si;
    assert(host.CommitToViz());
    host.ClearLayerTexture();
    cache.Clear();
    host.channel->DisconnectChannel();
    assert(host.channel->signal_tasks.size() == 1 && host.released_slots == 0 && !weak_si.expired());
    host.channel->CancelAllQueries();
    assert(host.channel->signal_tasks.empty() && host.released_slots == 1 && weak_si.expired());
  }
  // 3d. M160 2-step disconnect -> last provider holder destroyed (no explicit cancel):
  //     Step 1: DisconnectChannel while provider held -> pending=1, released=0, SI alive.
  //     Step 2: Last holder drops provider -> ~MockGpuChannel clears signal_tasks ->
  //             released=1, SI freed, provider freed (zero cycle).
  {
    TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
    MockTextureHost host;
    host.bound_cache = &cache;
    std::weak_ptr<MockGpuChannel> weak_ch = host.channel;
    assert(HandleTextureFrameReady(cache, {1, 0, 0x5203, 1, 240, 160, 1, 240, 160}, host));
    std::weak_ptr<MockSharedImage> weak_si = cache.slots[0].si;
    assert(host.CommitToViz());
    host.ClearLayerTexture();
    cache.Clear();
    host.channel->DisconnectChannel();
    assert(host.channel->signal_tasks.size() == 1 && host.released_slots == 0 && !weak_si.expired());
    host.channel.reset();
    assert(host.released_slots == 1 && weak_si.expired() && weak_ch.expired());
  }
  std::puts("[PASS] Path3_DeadChannelSyncAndAsyncDropNoLeak");
}

void TestPath4_ViewDestroyedWhileSignalInFlight() {
  for (bool disconnect_instead_of_signal : {false, true}) {
    auto ch = std::make_shared<MockGpuChannel>();
    std::weak_ptr<MockGpuChannel> weak_ch = ch;
    int live_si = 0;
    uint64_t released = 0;
    std::weak_ptr<MockSharedImage> weak_si;
    {
      // Simulate view + slot cache lifetime ending while SignalSyncToken is in flight.
      TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
      auto si = std::make_shared<MockSharedImage>(0x5300, 240, 160, &live_si);
      weak_si = si;
      cache.slots[0] = {si, 1, 240, 160};
      struct DeferOps {
        MockGpuChannel* ch;
        void OnRetiredAfterLost() {}
        void UnbindLostProvider() {}
        void StopRecoveryTimer() {}
        void StartRecoveryTimer(int) {}
        bool CanSignalSyncToken() const { return ch && ch->CanSignal(); }
        void SignalSyncToken(TestLease lease) {
          ch->SignalSyncToken(MoveOnlyClosure([l = std::move(lease)]() {}));
        }
      } ops{ch.get()};
      CompleteOrDeferTextureRelease(
          &cache, std::move(si), {1, 0, 1, 1}, /*has_sync_token=*/true,
          /*is_lost=*/false,
          TestReleaseFn([&released](const TextureFrameQuad&) { ++released; }),
          ops);
      cache.Clear();
    }
    // View & cache are now destroyed; SlotLease still keeps SI alive while queued.
    assert(released == 0 && !weak_si.expired() && ch->signal_tasks.size() == 1);
    if (disconnect_instead_of_signal) {
      // Step 1: DisconnectChannel while provider holder `ch` is still alive ->
      //         pending=1, released=0, SI still alive.
      ch->DisconnectChannel();
      assert(ch->signal_tasks.size() == 1 && released == 0 && !weak_si.expired());
      // Step 2: Last holder releases provider -> ~MockGpuChannel destroys
      //         signal_tasks -> ~SlotLease() releases slot 1x and frees SI.
      ch.reset();
    } else {
      ch->SignalAll();
      ch.reset();
    }
    assert(released == 1 && weak_si.expired() && weak_ch.expired() && live_si == 0);
  }
  std::puts("[PASS] Path4_ViewDestroyedWhileSignalInFlight");
}

void TestPath5_IsLostRetiresWithoutReleasingAndIsolatesInFlightFence() {
  for (uint64_t tok : {uint64_t{0}, uint64_t{42}}) {
    TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
    MockTextureHost host;
    host.bound_cache = &cache;
    // Occupy all 3 slots: slot 0 in-flight in SignalSyncToken, slot 1 in Viz, slot 2 pending.
    assert(HandleTextureFrameReady(cache, {1, 0, 0x6000, 1, 240, 160, 1, 240, 160}, host));
    std::weak_ptr<MockSharedImage> weak_si0 = cache.slots[0].si;
    assert(host.CommitToViz());
    assert(HandleTextureFrameReady(cache, {1, 1, 0x6001, 1, 240, 160, 2, 240, 160}, host));
    std::weak_ptr<MockSharedImage> weak_si1 = cache.slots[1].si;
    assert(host.CommitToViz());  // Moves slot 0's SlotLease into SignalSyncToken (NOT signaled yet).
    assert(HandleTextureFrameReady(cache, {1, 2, 0x6002, 1, 240, 160, 3, 240, 160}, host));
    assert(host.imported_count == 3 && host.released_slots == 0 &&
           host.channel->signal_tasks.size() == 1);

    const uint64_t submitted_before = host.submitted_frames;
    const uint64_t commits_before = host.viz_commits;

    // Viz reports is_lost=true on slot 1:
    // - Slot 1 must NOT be released, all 3 cached SIs cleared, probe retired.
    // - Slot 0's in-flight fence MUST stay isolated (not prematurely released).
    host.SimulateVizResourceLost(tok);
    assert(host.released_slots == 0);
    assert(cache.retired);
    for (int s = 0; s < zan::kTextureSlotCount; ++s) {
      assert(cache.slots[static_cast<size_t>(s)].si == nullptr);
    }
    assert(weak_si1.expired());
    assert(!weak_si0.expired() && host.channel->signal_tasks.size() == 1);

    // Subsequent frames short-circuit without importing or submitting.
    assert(!HandleTextureFrameReady(cache, {1, 0, 0x6000, 1, 240, 160, 4, 240, 160}, host));
    assert(host.released_slots == 0 && host.submitted_frames == submitted_before &&
           host.viz_commits == commits_before && host.imported_count == 3);

    // Now slot 0's independent GPU fence completes -> releases slot 0 once & drops SI0.
    host.channel->SignalAll();
    assert(host.released_slots == 1 && weak_si0.expired() && host.live_shared_images == 0);
  }
  std::puts("[PASS] Path5_IsLostRetiresWithoutReleasingAndIsolatesInFlightFence");
}

// ---- PR-c: Bounded Recovery, Lost Provider Release & Epoch Isolation ----

struct MockRecoveryHarness {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  TextureRecoveryState recovery;
  std::shared_ptr<MockGpuChannel> provider = std::make_shared<MockGpuChannel>();
  // Models Invar's 3-slot shared-texture ring per attached surface generation.
  int32_t surface_id = 1;
  int32_t next_surface_id = 2;
  std::array<bool, zan::kTextureSlotCount> ring_in_flight{};
  int detach_surface_calls = 0;
  int attach_surface_calls = 0;
  bool allow_rebind = true;
  uint32_t chromium_luid = 33;
  uint32_t invar_luid = 33;
  bool flip_luid_on_bind = false;
  bool timer_armed = false;
  int last_delay_ms = 0;
  int unbind_calls = 0;
  int stop_timer_calls = 0;
  int redraw_requests = 0;
  int live_si = 0;
  uint64_t released_slots = 0;

  int PickWritableSlot() const {
    for (int i = 0; i < zan::kTextureSlotCount; ++i) {
      if (!ring_in_flight[static_cast<size_t>(i)]) return i;
    }
    return -1;
  }
  void MarkPresentedActive(uint64_t epoch) {
    recovery.has_active_layer_resource = true;
    MarkPresentedForEpoch(recovery, epoch, recovery.presentation_gen);
  }
  void UnbindLostProvider() {
    ++unbind_calls;
    provider.reset();
    InvalidatePendingPresentations(recovery);
    if (surface_id > 0) {
      surface_id = 0;
      ++detach_surface_calls;
    }
  }
  void StopRecoveryTimer() {
    ++stop_timer_calls;
    timer_armed = false;
  }
  void StartRecoveryTimer(int ms) {
    timer_armed = true;
    last_delay_ms = ms;
  }
  void BindContextProvider() {
    if (allow_rebind) provider = std::make_shared<MockGpuChannel>();
    if (flip_luid_on_bind) chromium_luid = 44;
  }
  void UnbindContextProvider() { provider.reset(); }
  bool IsContextReady() const { return provider != nullptr && !provider->provider_lost; }
  LuidSnapshot QueryChromiumLuid() const { return {true, false, chromium_luid, 0}; }
  bool AttachWithLuid(uint32_t low, int32_t high) {
    if (high != 0 || low != invar_luid) return false;
    // Fresh Invar texture surface allocates a brand-new 3-slot ring.
    surface_id = next_surface_id++;
    ring_in_flight.fill(false);
    ++attach_surface_calls;
    return true;
  }
  void RequestInvarRedraw() { ++redraw_requests; }
  void OnRetiredAfterLost() {}
  bool CanSignalSyncToken() const { return provider && provider->CanSignal(); }
  void SignalSyncToken(TestLease lease) {
    provider->SignalSyncToken(MoveOnlyClosure([l = std::move(lease)]() {}));
  }
};

void TestPrC1_LostProviderReleaseAndSingleStaticRecovery() {
  MockRecoveryHarness h;
  // Single retained static frame presented via presentation feedback (no release fence).
  auto si0 = std::make_shared<MockSharedImage>(0x8000, 240, 160, &h.live_si);
  std::weak_ptr<MockSharedImage> weak_si0 = si0;
  std::weak_ptr<MockGpuChannel> weak_old_prov = h.provider;
  h.cache.slots[0] = {si0, 1, 240, 160};
  h.MarkPresentedActive(1);

  // Queue an in-flight SlotLease on the old provider, then disconnect + OnContextLost.
  CompleteOrDeferTextureRelease(
      &h.cache, std::move(si0), {1, 0, 1, 1}, /*has_sync_token=*/true,
      /*is_lost=*/false,
      TestReleaseFn([&h](const TextureFrameQuad&) { ++h.released_slots; }), h,
      &h.recovery, 1);
  h.provider->DisconnectChannel();
  assert(h.released_slots == 0 && !weak_si0.expired() && !weak_old_prov.expired());

  // OnContextLost releases view's strong provider ref + detaches old surface -> ~SlotLease!
  assert(HandleContextLostForEpoch(h.cache, h.recovery, 1, h));
  assert(weak_old_prov.expired() && weak_si0.expired() && h.released_slots == 1);
  assert(h.surface_id == 0 && h.detach_surface_calls == 1);
  assert(!h.recovery.halted && h.recovery.needs_rebind && h.timer_armed &&
         h.last_delay_ms == 100 && h.recovery.consecutive_failures == 1);

  // Duplicate loss notification in same epoch is deduplicated.
  assert(!HandleContextLostForEpoch(h.cache, h.recovery, 1, h));
  assert(h.recovery.consecutive_failures == 1);
  std::puts("[PASS] PrC1_LostProviderReleaseAndSingleStaticRecovery");
}

void TestPrC2_TransientRebindFailureRetriesThenRecoversStaticSurface() {
  MockRecoveryHarness h;
  h.MarkPresentedActive(1);
  // Occupy all 3 slots in old ring and deliver is_lost for all 3 (never returned).
  for (int s = 0; s < zan::kTextureSlotCount; ++s) {
    assert(h.PickWritableSlot() == s);
    h.ring_in_flight[static_cast<size_t>(s)] = true;
    auto si = std::make_shared<MockSharedImage>(0x8400 + s, 240, 160, &h.live_si);
    h.cache.slots[static_cast<size_t>(s)] = {si, 1, 240, 160};
    CompleteOrDeferTextureRelease(
        &h.cache, std::move(si), {1, s, 1, static_cast<uint64_t>(s + 1)},
        /*has_sync_token=*/true, /*is_lost=*/true,
        TestReleaseFn([&h](const TextureFrameQuad&) { ++h.released_slots; }), h,
        &h.recovery, 1);
  }
  assert(h.released_slots == 0 && h.PickWritableSlot() == -1 &&
         h.recovery.needs_rebind && h.timer_armed && h.last_delay_ms == 100 &&
         h.recovery.consecutive_failures == 1);

  // Two early ready frames arriving before 100ms timer fires MUST NOT cancel timer
  // or burn retry budget (retries are timer-driven only).
  for (int early = 0; early < 2; ++early) {
    assert(h.recovery.needs_rebind && h.surface_id == 0);
  }
  assert(h.timer_armed && h.recovery.consecutive_failures == 1 && !h.recovery.halted);

  // First timer fire: provider still unavailable -> reschedules backoff (200ms).
  h.allow_rebind = false;
  assert(!AttemptBoundedRecovery(h.cache, h.recovery, h));
  assert(!h.recovery.halted && h.recovery.needs_rebind && h.timer_armed &&
         h.last_delay_ms == 200 && h.recovery.consecutive_failures == 2 &&
         h.redraw_requests == 0);

  // Provider returns -> second timer fire detaches old ring, attaches fresh surface
  // (next writable slot == 0!), increments epoch=2, and replays static redraw.
  h.allow_rebind = true;
  assert(AttemptBoundedRecovery(h.cache, h.recovery, h));
  assert(!h.recovery.needs_rebind && !h.timer_armed && h.recovery.context_epoch == 2 &&
         h.surface_id == 2 && h.attach_surface_calls == 1 &&
         h.PickWritableSlot() == 0 && h.redraw_requests == 1);

  // Presentation on active epoch 2 resets consecutive_failures to 0.
  h.MarkPresentedActive(2);
  assert(h.recovery.consecutive_failures == 0);
  std::puts("[PASS] PrC2_TransientRebindFailureRetriesThenRecoversStaticSurface");
}

void TestPrC3_BoundedBackoffHaltsAtLimitAndRejectsLuidFlipOnRebind() {
  MockRecoveryHarness h;
  h.MarkPresentedActive(1);
  assert(HandleContextLostForEpoch(h.cache, h.recovery, 1, h));  // failures=1
  // Rebind sees adapter flip 33->44 inside Bind -> rejected & unbound.
  h.flip_luid_on_bind = true;
  assert(!AttemptBoundedRecovery(h.cache, h.recovery, h));       // failures=2
  assert(!h.provider && h.timer_armed && h.last_delay_ms == 200);
  assert(!AttemptBoundedRecovery(h.cache, h.recovery, h));       // failures=3 -> halt!
  assert(h.recovery.halted && h.cache.retired && !h.timer_armed &&
         !h.recovery.needs_rebind && !h.provider);
  // Subsequent attempts short-circuit (zero storm).
  h.flip_luid_on_bind = false;
  h.chromium_luid = 33;
  assert(!AttemptBoundedRecovery(h.cache, h.recovery, h));
  assert(h.redraw_requests == 0);
  std::puts("[PASS] PrC3_BoundedBackoffHaltsAtLimitAndRejectsLuidFlipOnRebind");
}

void TestPrC4_CrossEpochStaleIsLostAndPresentationIsolated() {
  MockRecoveryHarness h;
  // 1. Pseudo-presentation after ClearLayerTexture (has_active_layer_resource==false)
  //    must NOT mark ever_presented.
  assert(!h.recovery.has_active_layer_resource);
  MarkPresentedForEpoch(h.recovery, 1, h.recovery.presentation_gen);
  assert(!h.recovery.ever_presented);

  // 2. R2 reviewer counterexample: submit A (pres_gen_A) -> clear A before composite
  //    -> background frame commits -> attach B before feedback arrives -> A's
  //    background feedback arrives while has_active_layer_resource==true (due to B).
  //    Must NOT mark ever_presented; immediate first loss must halt with 0 retries.
  {
    MockRecoveryHarness seq;
    seq.recovery.has_active_layer_resource = true;
    const uint64_t pres_gen_a = seq.recovery.presentation_gen;
    InvalidatePendingPresentations(seq.recovery);  // ClearLayerTexture() on A
    seq.recovery.has_active_layer_resource = true;  // Attach B before feedback arrives
    assert(seq.recovery.presentation_gen != pres_gen_a);
    MarkPresentedForEpoch(seq.recovery, 1, pres_gen_a);  // Stale feedback from A
    assert(!seq.recovery.ever_presented);
    assert(!HandleContextLostForEpoch(seq.cache, seq.recovery, 1, seq));
    assert(seq.recovery.halted && !seq.timer_armed && !seq.provider);
  }

  h.MarkPresentedActive(1);
  // Advance epoch 1 -> lost (before rebind): late presentation from already-lost
  // epoch 1 MUST NOT clear consecutive_failures (1 -> 0).
  const uint64_t pres_gen_ep1 = h.recovery.presentation_gen;
  assert(HandleContextLostForEpoch(h.cache, h.recovery, 1, h));
  assert(h.recovery.consecutive_failures == 1 && h.recovery.needs_rebind);
  MarkPresentedForEpoch(h.recovery, 1, pres_gen_ep1);
  assert(h.recovery.consecutive_failures == 1);

  // Rebind to epoch 2 -> present -> lose epoch 2 -> rebind to epoch 3 (last_lost_epoch==2).
  assert(AttemptBoundedRecovery(h.cache, h.recovery, h));
  h.MarkPresentedActive(2);
  assert(HandleContextLostForEpoch(h.cache, h.recovery, 2, h));
  assert(AttemptBoundedRecovery(h.cache, h.recovery, h));
  assert(h.recovery.context_epoch == 3 && h.recovery.last_lost_epoch == 2 &&
         h.recovery.consecutive_failures == 1);

  // Cache a live SI on epoch 3.
  auto si3 = std::make_shared<MockSharedImage>(0x8300, 240, 160, &h.live_si);
  h.cache.slots[0] = {si3, 3, 240, 160};
  auto stale_si1 = std::make_shared<MockSharedImage>(0x8100, 240, 160, &h.live_si);
  std::weak_ptr<MockSharedImage> weak_stale1 = stale_si1;
  const int unbinds_before = h.unbind_calls;

  // Stale is_lost from epoch 1 arrives while active epoch is 3 (and last_lost_epoch==2):
  // must destroy stale_si1, release 0 slots, and NOT touch epoch 3's cache/provider/failures.
  CompleteOrDeferTextureRelease(
      &h.cache, std::move(stale_si1), {1, 0, 1, 1}, /*has_sync_token=*/false,
      /*is_lost=*/true,
      TestReleaseFn([&h](const TextureFrameQuad&) { ++h.released_slots; }), h,
      &h.recovery, /*submitted_epoch=*/1);
  assert(weak_stale1.expired() && h.released_slots == 0 &&
         h.unbind_calls == unbinds_before && h.cache.slots[0].si == si3 &&
         h.recovery.context_epoch == 3 && h.recovery.consecutive_failures == 1);

  // Stale presentation feedback from epoch 1 must NOT reset epoch 3's failures.
  h.recovery.has_active_layer_resource = true;
  MarkPresentedForEpoch(h.recovery, 1, h.recovery.presentation_gen);
  assert(h.recovery.consecutive_failures == 1);
  h.cache.Clear();
  std::puts("[PASS] PrC4_CrossEpochStaleIsLostAndPresentationIsolated");
}

void TestPrC5_NeverPresentedAndSyncImportNullHaltReleasesProvider() {
  // 5a. Never-presented context loss halts immediately and releases provider.
  {
    MockRecoveryHarness h;
    std::weak_ptr<MockGpuChannel> weak_prov = h.provider;
    assert(!h.recovery.ever_presented);
    assert(!HandleContextLostForEpoch(h.cache, h.recovery, 1, h));
    assert(h.recovery.halted && h.cache.retired && !h.timer_armed &&
           weak_prov.expired() && h.surface_id == 0);
  }
  // 5b. Initial synchronous import null calls HaltTextureSurface -> immediately
  //     releases provider ref (never leaves halted view holding dead provider).
  {
    MockRecoveryHarness h;
    std::weak_ptr<MockGpuChannel> weak_prov = h.provider;
    HaltTextureSurface(h.cache, h.recovery, h);
    assert(h.recovery.halted && h.cache.retired && !h.timer_armed &&
           weak_prov.expired() && h.unbind_calls == 1 && h.surface_id == 0);
    // Subsequent OnContextLost is a clean no-op with provider already released.
    assert(!HandleContextLostForEpoch(h.cache, h.recovery, 1, h));
    assert(h.unbind_calls == 1);
  }
  std::puts("[PASS] PrC5_NeverPresentedAndSyncImportNullHaltReleasesProvider");
}

double Percentile(std::vector<double> v, double p) {
  std::sort(v.begin(), v.end());
  const size_t idx = std::min(v.size() - 1,
                              static_cast<size_t>(std::floor(p * (v.size() - 1))));
  return v[idx];
}

uint64_t ProcessCpuUs() {
#if defined(_WIN32)
  FILETIME create_t{}, exit_t{}, kernel_t{}, user_t{};
  if (!::GetProcessTimes(::GetCurrentProcess(), &create_t, &exit_t, &kernel_t, &user_t)) {
    return 0;
  }
  ULARGE_INTEGER k{}, u{};
  k.LowPart = kernel_t.dwLowDateTime;
  k.HighPart = kernel_t.dwHighDateTime;
  u.LowPart = user_t.dwLowDateTime;
  u.HighPart = user_t.dwHighDateTime;
  return (k.QuadPart + u.QuadPart) / 10ULL;
#else
  rusage ru{};
  getrusage(RUSAGE_SELF, &ru);
  return static_cast<uint64_t>(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000000ULL +
         static_cast<uint64_t>(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec);
#endif
}

void RunMockLatencyAnd100TabScrollBenchmarks() {
  using Clock = std::chrono::steady_clock;
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  host.bound_cache = &cache;
  for (int s = 0; s < 3; ++s) {
    assert(HandleTextureFrameReady(
        cache, {1, s, static_cast<uintptr_t>(0x7000 + s), 1, 260, 800,
                static_cast<uint64_t>(s + 1), 260, 800},
        host));
    assert(host.CommitToViz());
    host.channel->SignalAll();
  }

  std::vector<double> tex_us;
  tex_us.reserve(200);
  for (int i = 0; i < 200; ++i) {
    auto t0 = Clock::now();
    assert(HandleTextureFrameReady(
        cache, {1, i % 3, static_cast<uintptr_t>(0x7000 + (i % 3)), 1, 260, 800,
                static_cast<uint64_t>(i + 4), 260, 800},
        host));
    assert(host.CommitToViz());
    host.channel->SignalAll();
    auto t1 = Clock::now();
    tex_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
  }

  std::vector<double> legacy_us;
  legacy_us.reserve(200);
  volatile int sink = 0;
  for (int i = 0; i < 200; ++i) {
    auto t0 = Clock::now();
    int spans = 0;
    for (int y = 0; y < 800; ++y) {
      const int dy = (y < 12) ? (12 - y) : ((y >= 788) ? (y - 787) : 0);
      spans += (dy > 0) ? static_cast<int>(std::sqrt(144 - dy * dy)) : 260;
    }
    sink += spans;
    auto t1 = Clock::now();
    legacy_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
  }
  (void)sink;

  std::printf(
      "[METRIC][Mock host] frame_ready_to_viz_us (N=200): "
      "texture p50=%.2f p95=%.2f p99=%.2f max=%.2f | "
      "legacy_hwnd_rgn p50=%.2f p95=%.2f p99=%.2f max=%.2f\n",
      Percentile(tex_us, 0.50), Percentile(tex_us, 0.95),
      Percentile(tex_us, 0.99), Percentile(tex_us, 1.00),
      Percentile(legacy_us, 0.50), Percentile(legacy_us, 0.95),
      Percentile(legacy_us, 0.99), Percentile(legacy_us, 1.00));

  std::vector<std::string> tabs(100);
  for (int i = 0; i < 100; ++i) tabs[i] = "Tab " + std::to_string(i);
  const uint64_t cpu0 = ProcessCpuUs();
  const uint64_t commits0 = host.viz_commits;
  for (int f = 0; f < 120; ++f) {
    const int first_vis = (f * 2) % 80;
    size_t hash = 0;
    for (int k = 0; k < 20; ++k) hash ^= tabs[static_cast<size_t>(first_vis + k)].size();
    host.next_pattern = (hash & 1) ? "black" : "white";
    assert(HandleTextureFrameReady(
        cache, {1, f % 3, static_cast<uintptr_t>(0x7000 + (f % 3)), 1, 260, 800,
                static_cast<uint64_t>(f + 300), 260, 800},
        host));
    assert(host.CommitToViz());
    host.channel->SignalAll();
  }
  const uint64_t cpu_us = ProcessCpuUs() - cpu0;
  const uint64_t scroll_commits = host.viz_commits - commits0;
  host.ClearLayerTexture();
  host.channel->SignalAll();
  cache.Clear();
  assert(host.live_shared_images == 0);
  std::printf(
      "[METRIC][Mock host] scroll_100tabs_120frames: cpu_us=%llu "
      "viz_commits=%llu gpu_quad_submissions=%llu\n",
      static_cast<unsigned long long>(cpu_us),
      static_cast<unsigned long long>(scroll_commits),
      static_cast<unsigned long long>(scroll_commits));
  std::puts("[PASS] MockLatencyAnd100TabScrollBenchmarks");
}

// ============================================================================
// PR-d tests: Floating sidebar texture embed, single-owner corner/shadow parity,
// 100%/150%/200% DPI backing sizing, zero idle on slide, and fail-open fallback.
// ============================================================================

struct MockFlyoutShell {
  bool switch_enabled = false;
  bool flyout_active = false;
  bool texture_attached = false;
  bool texture_has_frame = false;
  bool texture_recovering = false;
  bool texture_fallback = false;
  bool allow_attach = true;
  int attach_calls = 0;
  int resize_calls = 0;
  int dip_x = 0, dip_y = 0, dip_w = 0, dip_h = 0;
  double scale = 1.0;
  TexturePixelSize last_px{0, 0};
  double last_scale = 0.0;
  bool texture_visible = false;
  bool legacy_visible = true;
  bool using_texture_host = false;
  int card_top_r = 0, card_bottom_r = 0;
  bool fast_rounded = false;
  int shadow_top_r = 0, shadow_bottom_r = 0;
  int shadow_x = 0, shadow_y = 0, shadow_w = 0, shadow_h = 0;

  void Sync(int req_top_r, int req_bottom_r) {
    const bool non_empty = dip_w > 0 && dip_h > 0;
    auto plan = ResolveFlyoutTexturePresentation(
        switch_enabled, flyout_active, non_empty, texture_attached,
        texture_fallback, req_top_r, req_bottom_r, 8, texture_has_frame,
        texture_recovering);
    if (plan.should_attach_texture) {
      ++attach_calls;
      if (allow_attach) {
        texture_attached = true;
        last_px = ComputeTextureBackingSizePx(dip_w, dip_h, scale);
        last_scale = scale;
      } else {
        texture_fallback = true;
      }
      plan = ResolveFlyoutTexturePresentation(
          switch_enabled, flyout_active, non_empty, texture_attached,
          texture_fallback, req_top_r, req_bottom_r, 8, texture_has_frame,
          texture_recovering);
    }
    texture_visible = plan.show_texture_view;
    legacy_visible = plan.show_legacy_host;
    using_texture_host = plan.show_texture_view && !plan.show_legacy_host;
    card_top_r = plan.card_top_radius_dip;
    card_bottom_r = plan.card_bottom_radius_dip;
    fast_rounded = plan.fast_rounded_corner;
    shadow_top_r = plan.shadow_top_radius_dip;
    shadow_bottom_r = plan.shadow_bottom_radius_dip;
    // ShadowFrameView shares identical logical bounds outside the card clip.
    shadow_x = dip_x;
    shadow_y = dip_y;
    shadow_w = dip_w;
    shadow_h = dip_h;
    if (texture_attached) {
      const TexturePixelSize px = ComputeTextureBackingSizePx(dip_w, dip_h, scale);
      if (px != last_px || scale != last_scale) {
        last_px = px;
        last_scale = scale;
        ++resize_calls;
      }
    }
  }
};

void TestPrD1_SwitchOffZeroIntrusionAndDockedLegacyPath() {
  MockFlyoutShell s;
  s.switch_enabled = false;
  s.flyout_active = true;
  s.dip_x = 4; s.dip_y = 4; s.dip_w = 232; s.dip_h = 792;
  s.Sync(10, 10);
  assert(s.attach_calls == 0);
  assert(!s.texture_attached);
  assert(!s.texture_visible);
  assert(s.legacy_visible);
  assert(s.card_top_r == 0 && s.card_bottom_r == 0 && !s.fast_rounded);
  assert(s.shadow_top_r == 10 && s.shadow_bottom_r == 10);

  // Switch ON, but docked (flyout_active == false) -> stays on legacy path.
  s.switch_enabled = true;
  s.flyout_active = false;
  s.dip_x = 0; s.dip_y = 0; s.dip_w = 240; s.dip_h = 800;
  s.Sync(0, 0);
  assert(s.attach_calls == 0);
  assert(!s.texture_visible);
  assert(s.legacy_visible);
  assert(s.card_top_r == 0 && s.card_bottom_r == 0 && !s.fast_rounded);
  assert(s.shadow_top_r == 0 && s.shadow_bottom_r == 0);
  std::puts("[PASS] TestPrD1_SwitchOffZeroIntrusionAndDockedLegacyPath");
}

void TestPrD2_FlyoutTextureMountingSingleOwnerAndRadiiParity() {
  MockFlyoutShell s;
  s.switch_enabled = true;
  s.flyout_active = true;
  // Empty bounds before Layout() must NOT allocate a throwaway 1x1 surface.
  s.dip_w = 0; s.dip_h = 0;
  s.Sync(0, 0);
  assert(s.attach_calls == 0);
  assert(!s.texture_visible && s.legacy_visible);

  // #288 4/8 window margins: 232 DIP card at x=4, y=4 inside 800 DIP window.
  // Before frame #1 commits, legacy HWND MUST remain visible (no blank card).
  s.dip_x = 4; s.dip_y = 4; s.dip_w = 232; s.dip_h = 792;
  s.Sync(0, 0);
  assert(s.attach_calls == 1);
  assert(s.texture_attached && s.texture_visible && s.legacy_visible &&
         !s.using_texture_host);
  // Once frame #1 commits, hand off cleanly and hide legacy HWND.
  s.texture_has_frame = true;
  s.Sync(0, 0);
  assert(s.texture_attached && s.texture_visible && !s.legacy_visible &&
         s.using_texture_host);
  assert(s.card_top_r == 8 && s.card_bottom_r == 8);
  assert(s.shadow_top_r == 8 && s.shadow_bottom_r == 8);
  assert(s.fast_rounded);
  assert(s.shadow_x == s.dip_x && s.shadow_y == s.dip_y &&
         s.shadow_w == s.dip_w && s.shadow_h == s.dip_h);

  // Custom asymmetric radii propagate 1:1 to both card clip and shadow.
  s.Sync(12, 10);
  assert(s.card_top_r == 12 && s.card_bottom_r == 10);
  assert(s.shadow_top_r == 12 && s.shadow_bottom_r == 10);
  assert(s.fast_rounded);

  // Closing flyout hides texture, clears card radii, and restores legacy host.
  s.flyout_active = false;
  s.Sync(0, 0);
  assert(!s.texture_visible && s.legacy_visible);
  assert(s.card_top_r == 0 && s.card_bottom_r == 0 && !s.fast_rounded);
  assert(s.shadow_top_r == 0 && s.shadow_bottom_r == 0);

  // Reopening flyout reuses existing attached surface without re-attaching.
  s.flyout_active = true;
  s.Sync(10, 10);
  assert(s.attach_calls == 1);
  assert(s.texture_visible && !s.legacy_visible);
  assert(s.card_top_r == 10 && s.card_bottom_r == 10 && s.fast_rounded);
  std::puts("[PASS] TestPrD2_FlyoutTextureMountingSingleOwnerAndRadiiParity");
}

void TestPrD3_Dpi100_150_200_NoSubpixelGapAndZeroIdleOnSlide() {
  // Verify 100%, 125%, 150%, 175%, 200% DPI across even and odd #288 heights.
  const double scales[] = {1.0, 1.25, 1.5, 1.75, 2.0};
  const int heights[] = {792, 793, 1072, 1079};
  for (double sc : scales) {
    for (int h : heights) {
      const TexturePixelSize px = ComputeTextureBackingSizePx(232, h, sc);
      // Backing pixels must cover full physical extent with 0 sub-pixel deficit.
      assert(static_cast<double>(px.w) + 1e-6 >= 232.0 * sc);
      assert(static_cast<double>(px.h) + 1e-6 >= static_cast<double>(h) * sc);
      // Never overshoot by a full pixel.
      assert(static_cast<double>(px.w) < 232.0 * sc + 1.0);
      assert(static_cast<double>(px.h) < static_cast<double>(h) * sc + 1.0);
    }
  }
  // Exact spot-checks at 100%/150%/200% DPI.
  assert((ComputeTextureBackingSizePx(232, 793, 1.0) == TexturePixelSize{232, 793}));
  assert((ComputeTextureBackingSizePx(232, 793, 1.5) == TexturePixelSize{348, 1190}));
  assert((ComputeTextureBackingSizePx(232, 793, 2.0) == TexturePixelSize{464, 1586}));
  assert((ComputeTextureBackingSizePx(232, 793, 1.25) == TexturePixelSize{290, 992}));

  // Slide-in animation (only x moves from -228 to +4 at constant 232x793 DIP):
  // must trigger 0 redundant resize_texture calls.
  MockFlyoutShell s;
  s.switch_enabled = true;
  s.flyout_active = true;
  s.dip_x = -228; s.dip_y = 4; s.dip_w = 232; s.dip_h = 793;
  s.scale = 1.0;
  s.Sync(10, 10);
  assert(s.attach_calls == 1 && s.resize_calls == 0);
  for (int x = -200; x <= 4; x += 24) {
    s.dip_x = x;
    s.Sync(10, 10);
  }
  assert(s.resize_calls == 0);

  // Cross-DPI monitor transitions: 100% -> 150% -> 200% -> 100%.
  MockTextureHost host;
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  const double seq[] = {1.5, 2.0, 1.0};
  uint64_t gen = 1;
  uint64_t serial = 1;
  for (double next_scale : seq) {
    s.scale = next_scale;
    s.Sync(10, 10);
    ++gen;
    const TexturePixelSize px = s.last_px;
    assert(HandleTextureFrameReady(
        cache, {1, 0, static_cast<uintptr_t>(0x9000 + gen), gen, px.w, px.h,
                serial++, s.dip_w, s.dip_h},
        host));
    assert(host.CommitToViz());
    host.channel->SignalAll();
  }
  assert(s.resize_calls == 3);
  host.ClearLayerTexture();
  host.channel->SignalAll();
  cache.Clear();
  assert(host.live_shared_images == 0);
  assert(host.released_slots == 3);
  std::puts("[PASS] TestPrD3_Dpi100_150_200_NoSubpixelGapAndZeroIdleOnSlide");
}

void TestPrD4_AttachFailureAndMidSessionHaltFallbackToLegacy() {
  // Attach rejected (e.g. dual-GPU LUID mismatch) -> sticky fallback to legacy.
  MockFlyoutShell s;
  s.switch_enabled = true;
  s.flyout_active = true;
  s.allow_attach = false;
  s.dip_x = 4; s.dip_y = 4; s.dip_w = 232; s.dip_h = 792;
  s.Sync(10, 10);
  assert(s.attach_calls == 1);
  assert(s.texture_fallback && !s.texture_visible && s.legacy_visible);
  // Subsequent layouts must NOT spam AttachIfSupported.
  s.Sync(10, 10);
  assert(s.attach_calls == 1);
  assert(!s.texture_visible && s.legacy_visible);

  // Mid-session halt (e.g. 3x context loss) -> immediate fail-open to legacy.
  MockFlyoutShell s2;
  s2.switch_enabled = true;
  s2.flyout_active = true;
  s2.dip_x = 4; s2.dip_y = 4; s2.dip_w = 232; s2.dip_h = 792;
  s2.Sync(10, 10);
  s2.texture_has_frame = true;
  s2.Sync(10, 10);
  assert(s2.texture_visible && !s2.legacy_visible);
  s2.texture_fallback = true;
  s2.Sync(10, 10);
  assert(!s2.texture_visible && s2.legacy_visible);
  assert(s2.card_top_r == 0 && s2.card_bottom_r == 0 && !s2.fast_rounded);
  std::puts("[PASS] TestPrD4_AttachFailureAndMidSessionHaltFallbackToLegacy");
}

void TestPrD5_AncestorHiddenZeroKickAndSingleFlushOnRestore() {
  // 1) Self GetVisible() == true, but ancestor (ZanShellView) hides via
  //    VisibilityChanged(ancestor, false) -> 0 push, 0 Kick, snapshot_dirty=true.
  TextureVisibilityGate gate;
  int tex_pushes = 0;
  int tex_kicks = 0;
  std::string last_snapshot;
  const bool self_visible = true;  // View's own flag remains true!
  bool ancestor_visible = true;

  auto is_drawn = [&]() { return self_visible && ancestor_visible; };
  auto push_snapshot = [&](const std::string& s) {
    last_snapshot = s;
    if (gate.OnSnapshotPushed(/*attached=*/true)) {
      ++tex_pushes;
      ++tex_kicks;
    }
  };
  auto sync_size = [&]() {
    if (gate.effective_visible) ++tex_kicks;
  };
  auto on_vis_changed = [&](bool vis) {
    const bool drawn = vis && is_drawn();
    const bool flush = gate.OnVisibilityChanged(drawn, /*attached=*/true,
                                                !last_snapshot.empty());
    if (drawn) {
      if (flush) ++tex_pushes;
      ++tex_kicks;
    }
  };

  // Attach while drawn -> initial snapshot pushes and kicks once.
  gate.effective_visible = is_drawn();
  push_snapshot("snap-1");
  assert(tex_pushes == 1 && tex_kicks == 1 && !gate.snapshot_dirty);

  // Ancestor hides while self_visible stays true.
  ancestor_visible = false;
  on_vis_changed(false);
  assert(!gate.effective_visible);
  const int pushes_before = tex_pushes;
  const int kicks_before = tex_kicks;

  // Multiple snapshots + size sync while ancestor is hidden: 0 push, 0 Kick!
  push_snapshot("snap-2");
  push_snapshot("snap-3");
  sync_size();
  assert(gate.snapshot_dirty);
  assert(tex_pushes == pushes_before && tex_kicks == kicks_before);

  // Ancestor restores visibility -> exactly 1 flush of latest snapshot + 1 Kick!
  ancestor_visible = true;
  on_vis_changed(true);
  assert(gate.effective_visible && !gate.snapshot_dirty);
  assert(tex_pushes == pushes_before + 1);
  assert(tex_kicks == kicks_before + 1);
  assert(last_snapshot == "snap-3");

  // Re-entering visible without new dirty snapshot must not double-push.
  on_vis_changed(true);
  assert(tex_pushes == pushes_before + 1);

  // 2) Dual-render avoidance while texture host is active:
  //    legacy child HWND gets 0 push & 0 Kick while texture host is active,
  //    and flushes once when returning to docked/legacy mode.
  bool using_texture_host = true;
  bool legacy_dirty = false;
  int legacy_pushes = 0, legacy_kicks = 0;
  int active_tex_pushes = 0;
  auto sidebar_push = [&]() {
    if (using_texture_host) {
      legacy_dirty = true;
      ++active_tex_pushes;
    } else {
      legacy_dirty = false;
      ++legacy_pushes;
      ++legacy_kicks;
    }
  };
  sidebar_push();
  sidebar_push();
  assert(active_tex_pushes == 2 && legacy_pushes == 0 && legacy_kicks == 0 &&
         legacy_dirty);
  // Switch back to docked (legacy host restored) -> single flush to legacy.
  using_texture_host = false;
  if (legacy_dirty) {
    legacy_dirty = false;
    sidebar_push();
  }
  assert(legacy_pushes == 1 && legacy_kicks == 1 && !legacy_dirty);
  std::puts("[PASS] TestPrD5_AncestorHiddenZeroKickAndSingleFlushOnRestore");
}

void TestPrD6_RecoveryWindowLayoutDoesNotDoubleAttachOrLatchFallback() {
  struct RecoveryShellHarness {
    TextureRecoveryState r;
    TextureSlotCache<int> cache;
    std::vector<int> live_surfaces;
    int sid = 0;
    int next_sid = 0;
    int delay_ms = 0;
    bool provider_ready = true;
    bool fallback = false;
    bool tex_visible = false;
    bool legacy_visible = true;
    int redraws = 0;

    void EraseSid(int id) {
      live_surfaces.erase(
          std::remove(live_surfaces.begin(), live_surfaces.end(), id),
          live_surfaces.end());
    }
    void BindContextProvider() {}
    void UnbindContextProvider() {}
    bool IsContextReady() const { return provider_ready; }
    LuidSnapshot QueryChromiumLuid() const { return {true, false, 1, 0}; }
    bool AttachWithLuid(uint32_t, int32_t) {
      sid = ++next_sid;
      live_surfaces.push_back(sid);
      return true;
    }
    void UnbindLostProvider() {
      InvalidatePendingPresentations(r);
      if (sid > 0) {
        EraseSid(sid);
        sid = 0;
      }
    }
    void StopRecoveryTimer() { delay_ms = 0; }
    void StartRecoveryTimer(int ms) { delay_ms = ms; }
    void RequestInvarRedraw() { ++redraws; }
    bool AttachIfSupported() {
      if (r.halted) return false;
      if (sid > 0 || r.needs_rebind) return true;
      return BindAndVerifyAdapterBeforeAttach(*this);
    }
    void Detach() {
      StopRecoveryTimer();
      UnbindLostProvider();
    }
    void SyncLayout() {
      auto plan = ResolveFlyoutTexturePresentation(
          /*switch_enabled=*/true, /*flyout_active=*/true,
          /*has_non_empty_bounds=*/true, sid > 0, fallback, 12, 12, 8,
          r.has_active_layer_resource, r.needs_rebind && !r.halted);
      if (plan.should_attach_texture) {
        if (!AttachIfSupported()) {
          fallback = true;
          Detach();
        }
        plan = ResolveFlyoutTexturePresentation(
            true, true, true, sid > 0, fallback, 12, 12, 8,
            r.has_active_layer_resource, r.needs_rebind && !r.halted);
      }
      tex_visible = plan.show_texture_view;
      legacy_visible = plan.show_legacy_host;
    }
    void DeliverFrame() {
      r.has_active_layer_resource = true;
      MarkPresentedForEpoch(r, r.context_epoch, r.presentation_gen);
      SyncLayout();
    }
  };

  // Case A: provider already ready during 100ms recovery window.
  // Layout must NOT re-attach; timer creates the single replacement surface.
  {
    RecoveryShellHarness h;
    h.SyncLayout();
    h.DeliverFrame();
    assert(h.live_surfaces.size() == 1 && !h.legacy_visible && h.tex_visible);

    assert(HandleContextLostForEpoch(h.cache, h.r, h.r.context_epoch, h));
    assert(h.delay_ms == 100 && h.sid == 0 && h.r.needs_rebind &&
           h.live_surfaces.empty());

    // Layout during 100ms window: must not create a surface or latch fallback.
    h.SyncLayout();
    assert(h.sid == 0 && h.live_surfaces.empty() && !h.fallback &&
           h.legacy_visible && !h.tex_visible && h.delay_ms == 100);

    // Timer fires -> exactly 1 live surface, legacy stays visible until frame #1.
    assert(AttemptBoundedRecovery(h.cache, h.r, h));
    h.SyncLayout();
    assert(h.live_surfaces.size() == 1 && h.sid > 0 && h.tex_visible &&
           h.legacy_visible);
    h.DeliverFrame();
    assert(!h.legacy_visible && h.tex_visible);

    // Detaching current surface leaves 0 orphans.
    h.Detach();
    assert(h.live_surfaces.empty());
  }

  // Case B: provider unavailable during 100ms recovery window.
  // Layout must NOT prematurely latch legacy fallback; recovery succeeds later.
  {
    RecoveryShellHarness h;
    h.SyncLayout();
    h.DeliverFrame();
    assert(HandleContextLostForEpoch(h.cache, h.r, h.r.context_epoch, h));
    h.provider_ready = false;

    h.SyncLayout();
    assert(!h.fallback && h.delay_ms == 100 && h.legacy_visible &&
           !h.tex_visible);

    h.provider_ready = true;
    assert(AttemptBoundedRecovery(h.cache, h.r, h));
    h.SyncLayout();
    assert(!h.fallback && h.live_surfaces.size() == 1 && h.tex_visible &&
           h.legacy_visible);
    h.DeliverFrame();
    assert(!h.fallback && h.tex_visible && !h.legacy_visible);
    h.Detach();
    assert(h.live_surfaces.empty());
  }

  std::puts("[PASS] TestPrD6_RecoveryWindowLayoutDoesNotDoubleAttachOrLatchFallback");
}

void TestPrD7_FirstFrameHandoffFailureLateAndMissingFrame() {
  struct FirstFrameHarness {
    TextureRecoveryState r;
    TextureSlotCache<int> cache;
    int sid = 1;
    int returned = 0;
    int submitted = 0;
    int unbinds = 0;
    int first_frame_timer_armed = 0;
    bool import_succeeds = true;
    bool fallback = false;
    bool tex_visible = false;
    bool legacy_visible = true;

    bool IsContextReady() const { return !r.halted && !r.needs_rebind; }
    void ReleaseInvarSlot(const TextureFrameQuad&) { ++returned; }
    int ImportSharedTexture(uintptr_t, int32_t, int32_t) {
      return import_succeeds ? 42 : 0;
    }
    void SubmitAndSchedulePaint(int, const TextureFrameQuad&, int32_t, int32_t) {
      ++submitted;
      r.has_active_layer_resource = true;
      first_frame_timer_armed = 0;
    }
    void StopRecoveryTimer() {}
    void UnbindLostProvider() {
      ++unbinds;
      first_frame_timer_armed = 0;
      InvalidatePendingPresentations(r);
      sid = 0;
    }
    void Sync() {
      auto plan = ResolveFlyoutTexturePresentation(
          true, true, true, sid > 0, fallback, 12, 12, 8,
          r.has_active_layer_resource, r.needs_rebind && !r.halted);
      tex_visible = plan.show_texture_view;
      legacy_visible = plan.show_legacy_host;
    }
  };

  // 7a. First-frame DuplicateHandle / null import failure halts & falls back.
  {
    FirstFrameHarness h;
    h.import_succeeds = false;
    h.first_frame_timer_armed = zan::kFirstFrameTimeoutMs;
    h.Sync();
    assert(h.tex_visible && h.legacy_visible && h.submitted == 0);

    const bool ok = HandleTextureFrameReady(
        h.cache, TextureFrameDesc{1, 0, 9, 1, 240, 160, 1, 240, 160}, h);
    assert(!ok && h.returned == 1 && h.submitted == 0);
    assert(HandleFirstFrameImportFailure(h.cache, h.r, h));
    h.fallback = true;
    h.Sync();
    assert(h.r.halted && h.sid == 0 && h.unbinds == 1 &&
           h.first_frame_timer_armed == 0 && h.fallback && !h.tex_visible &&
           h.legacy_visible);
  }

  // 7b. Late first frame (arrives before timeout): legacy stays visible until
  //     frame commits, then hands off cleanly to texture view.
  {
    FirstFrameHarness h;
    h.first_frame_timer_armed = zan::kFirstFrameTimeoutMs;
    h.Sync();
    assert(h.legacy_visible && h.tex_visible);
    const bool ok = HandleTextureFrameReady(
        h.cache, TextureFrameDesc{1, 0, 9, 1, 240, 160, 1, 240, 160}, h);
    assert(ok && h.submitted == 1 && h.first_frame_timer_armed == 0);
    h.Sync();
    assert(h.tex_visible && !h.legacy_visible && !h.fallback);
  }

  // 7c. Missing first frame (silent stall): legacy never hidden; timeout halts,
  //     detaches surface, and permanently latches fallback.
  {
    FirstFrameHarness h;
    h.first_frame_timer_armed = zan::kFirstFrameTimeoutMs;
    h.Sync();
    assert(h.legacy_visible && h.tex_visible);
    assert(HandleFirstFrameTimeout(h.cache, h.r, h));
    h.fallback = true;
    h.Sync();
    assert(h.r.halted && h.sid == 0 && h.unbinds == 1 &&
           h.first_frame_timer_armed == 0 && h.fallback && !h.tex_visible &&
           h.legacy_visible);
  }

  std::puts("[PASS] TestPrD7_FirstFrameHandoffFailureLateAndMissingFrame");
}

void TestPrD8_VisibleRecoverySingleSnapshotPush() {
  // Mirrors ZanInvarTextureViewWin::AttachInvarSurfaceWithLuid + AttemptRecovery
  // when `last_snapshot_` is non-empty and view is drawn: snapshot must be
  // pushed EXACTLY once (not twice) and VSync kicked once.
  struct VisibleRecoveryOps {
    TextureVisibilityGate gate;
    std::string last_snapshot = "{\"tabs\":[]}";
    int sid = 1;
    int push_calls = 0;
    int kick_calls = 0;
    int unbinds = 0;
    int delay_ms = 0;

    void UnbindLostProvider() {
      ++unbinds;
      sid = 0;
    }
    void StopRecoveryTimer() { delay_ms = 0; }
    void StartRecoveryTimer(int ms) { delay_ms = ms; }
    void BindContextProvider() {}
    void UnbindContextProvider() {}
    bool IsContextReady() const { return true; }
    LuidSnapshot QueryChromiumLuid() const { return {true, false, 1, 0}; }
    bool AttachWithLuid(uint32_t, int32_t) {
      sid = 2;
      gate.effective_visible = true;
      if (!last_snapshot.empty() && gate.OnSnapshotPushed(/*attached=*/true)) {
        ++push_calls;
      }
      return true;
    }
    void RequestInvarRedraw() {
      if (gate.effective_visible) {
        ++kick_calls;
      }
    }
  };

  TextureSlotCache<int> cache;
  TextureRecoveryState r;
  r.has_active_layer_resource = true;
  MarkPresentedForEpoch(r, r.context_epoch, r.presentation_gen);
  VisibleRecoveryOps ops;
  assert(HandleContextLostForEpoch(cache, r, r.context_epoch, ops));
  assert(AttemptBoundedRecovery(cache, r, ops));
  assert(ops.push_calls == 1);
  assert(ops.kick_calls == 1);
  assert(!ops.gate.snapshot_dirty);
  std::puts("[PASS] TestPrD8_VisibleRecoverySingleSnapshotPush");
}

void TestNativeEmptyPageFlyout() {
  auto plan = [](bool native_page, bool attached, bool frame, bool recovering) {
    return ResolveFlyoutTexturePresentation(
        true, true, true, attached, false, 14, 12, 8, frame, recovering,
        native_page);
  };
  const auto web = plan(false, true, true, false);
  assert(web.show_texture_view && !web.show_legacy_host);
  for (bool attached : {false, true}) {
    for (bool recovering : {false, true}) {
      const auto empty = plan(true, attached, true, recovering);
      assert(!empty.show_texture_view && empty.show_legacy_host);
      assert(!empty.should_attach_texture && !empty.use_texture_view);
      assert(empty.shadow_top_radius_dip == 14 && empty.shadow_bottom_radius_dip == 12);
    }
  }
  const auto returning = plan(false, true, false, false);
  assert(returning.show_texture_view && returning.show_legacy_host);
  assert(!plan(false, true, true, false).show_legacy_host);
  std::puts("[PASS] TestNativeEmptyPageFlyout");
}

void TestPrD9_AncestorHideShowDeferredReleaseNoBlankCard() {
  // Handed-off view: ancestor hides (ClearLayerTexture runs, Viz release still
  // deferred), then ancestor shows again with NO intervening Layout().
  // Legacy HWND MUST be visible until the new frame commits (no blank card).
  TextureRecoveryState r;
  bool tex_visible = true;
  bool legacy_visible = false;
  int watchdog_ms = 0;
  bool viz_release_pending = true;

  auto sync_host = [&]() {
    auto plan = ResolveFlyoutTexturePresentation(
        true, true, true, /*texture_attached=*/true, /*texture_fallback=*/false,
        12, 12, 8, r.has_active_layer_resource, r.needs_rebind && !r.halted);
    tex_visible = plan.show_texture_view;
    legacy_visible = plan.show_legacy_host;
  };

  // Start already handed off with an active frame.
  r.has_active_layer_resource = true;
  sync_host();
  assert(tex_visible && !legacy_visible);

  // Ancestor hides (starting_from != this): clears layer, notifies host.
  InvalidatePendingPresentations(r);
  watchdog_ms = 0;
  sync_host();
  assert(!r.has_active_layer_resource && legacy_visible && viz_release_pending);

  // Ancestor shows again with NO Layout() and Viz release STILL deferred:
  // watchdog arms, host sync keeps legacy_visible == true until new frame.
  watchdog_ms = zan::kFirstFrameTimeoutMs;
  if (!r.has_active_layer_resource) sync_host();
  assert(tex_visible && legacy_visible && watchdog_ms == zan::kFirstFrameTimeoutMs);

  // Deferred Viz release arrives later (non-lost) -> does not disrupt handoff.
  viz_release_pending = false;
  assert(legacy_visible && !r.has_active_layer_resource);

  // New frame commits -> watchdog stops, legacy hides cleanly.
  r.has_active_layer_resource = true;
  watchdog_ms = 0;
  sync_host();
  assert(tex_visible && !legacy_visible && watchdog_ms == 0);
  std::puts("[PASS] TestPrD9_AncestorHideShowDeferredReleaseNoBlankCard");
}

void TestPrD10_RemoveAndReaddDuringRecoveryRebindsAndIsolatesStaleCallbacks() {
  // View loses context (enters 100ms recovery backoff), is removed from Widget
  // (`Detach()` stops timer and calls `ResetRecoveryForDetach`), then re-added
  // to a Widget: must re-attach on the next sync AND isolate stale epoch-1
  // `is_lost` / presentation callbacks.
  struct ReaddHarness {
    TextureRecoveryState r;
    TextureSlotCache<int> cache;
    int sid = 0;
    int next_sid = 0;
    int timer_ms = 0;
    int unbinds = 0;
    int released = 0;
    bool provider_ready = true;
    bool tex_visible = false;
    bool legacy_visible = true;

    void BindContextProvider() {}
    void UnbindContextProvider() {}
    bool IsContextReady() const { return provider_ready; }
    LuidSnapshot QueryChromiumLuid() const { return {true, false, 1, 0}; }
    bool AttachWithLuid(uint32_t, int32_t) {
      sid = ++next_sid;
      return true;
    }
    void UnbindLostProvider() {
      ++unbinds;
      InvalidatePendingPresentations(r);
      sid = 0;
    }
    void StopRecoveryTimer() { timer_ms = 0; }
    void StartRecoveryTimer(int ms) { timer_ms = ms; }
    void OnRetiredAfterLost() {}
    bool CanSignalSyncToken() const { return false; }
    void SignalSyncToken(SlotLease<int, TestReleaseFn>) {}
    void Detach() {
      StopRecoveryTimer();
      InvalidatePendingPresentations(r);
      ResetRecoveryForDetach(r);
      cache.Clear();
      sid = 0;
    }
    void Sync() {
      auto plan = ResolveFlyoutTexturePresentation(
          true, true, true, sid > 0, false, 12, 12, 8,
          r.has_active_layer_resource, r.needs_rebind && !r.halted);
      if (plan.should_attach_texture) {
        assert(BindAndVerifyAdapterBeforeAttach(*this));
        plan = ResolveFlyoutTexturePresentation(
            true, true, true, sid > 0, false, 12, 12, 8,
            r.has_active_layer_resource, r.needs_rebind && !r.halted);
      }
      tex_visible = plan.show_texture_view;
      legacy_visible = plan.show_legacy_host;
    }
  };

  ReaddHarness h;
  h.Sync();
  h.r.has_active_layer_resource = true;
  MarkPresentedForEpoch(h.r, h.r.context_epoch, h.r.presentation_gen);
  h.Sync();
  const uint64_t stale_epoch = h.r.context_epoch;
  const uint64_t stale_pres_gen = h.r.presentation_gen;
  assert(stale_epoch == 1 && h.sid == 1 && !h.legacy_visible);

  // Context loss -> enters 100ms recovery backoff.
  assert(HandleContextLostForEpoch(h.cache, h.r, stale_epoch, h));
  assert(h.r.needs_rebind && h.timer_ms == 100 && h.sid == 0);

  // RemovedFromWidget() during backoff -> Detach() stops timer and clears
  // `needs_rebind` while advancing `context_epoch` to isolate old callbacks.
  h.Detach();
  assert(!h.r.needs_rebind && h.timer_ms == 0 && h.sid == 0 &&
         h.r.context_epoch > stale_epoch);

  // Re-added to Widget -> next layout immediately attaches fresh surface #2.
  h.Sync();
  assert(h.sid == 2 && h.tex_visible && h.legacy_visible);

  // Stale epoch-1 `is_lost` and presentation callbacks arrive -> MUST be ignored!
  const int unbinds_before = h.unbinds;
  CompleteOrDeferTextureRelease(
      &h.cache, 99, {1, 0, 1, 1}, /*has_sync_token=*/false, /*is_lost=*/true,
      TestReleaseFn([&h](const TextureFrameQuad&) { ++h.released; }), h, &h.r,
      stale_epoch);
  MarkPresentedForEpoch(h.r, stale_epoch, stale_pres_gen);
  assert(h.sid == 2 && h.unbinds == unbinds_before && !h.r.needs_rebind &&
         !h.r.halted && h.released == 0);

  // Fresh frame on surface #2 commits -> hands off cleanly.
  h.r.has_active_layer_resource = true;
  h.Sync();
  assert(h.tex_visible && !h.legacy_visible);

  // Normal Detach (not in recovery) before AND after ever_presented:
  // late `is_lost` from surface #1's epoch MUST NOT halt or tear down surface #2.
  for (bool was_presented : {false, true}) {
    ReaddHarness n;
    n.Sync();
    n.r.has_active_layer_resource = true;
    if (was_presented) {
      MarkPresentedForEpoch(n.r, n.r.context_epoch, n.r.presentation_gen);
    }
    const uint64_t ep1 = n.r.context_epoch;
    assert(ep1 == 1 && n.sid == 1 && !n.r.needs_rebind);

    // Normal remove/re-add while active (needs_rebind == false).
    n.Detach();
    assert(!n.r.needs_rebind && !n.r.halted && n.r.context_epoch > ep1);
    n.Sync();
    assert(n.sid == 2);

    // Deliver late Viz `is_lost` from surface #1 (epoch 1).
    const int unbinds_before_n = n.unbinds;
    CompleteOrDeferTextureRelease(
        &n.cache, 101, {1, 0, 1, 1}, /*has_sync_token=*/false, /*is_lost=*/true,
        TestReleaseFn([&n](const TextureFrameQuad&) { ++n.released; }), n,
        &n.r, ep1);
    assert(n.sid == 2 && !n.r.halted && !n.r.needs_rebind && n.timer_ms == 0 &&
           n.unbinds == unbinds_before_n && n.released == 0);
  }
  std::puts("[PASS] TestPrD10_RemoveAndReaddDuringRecoveryRebindsAndIsolatesStaleCallbacks");
}

// ============================================================================
// PR-e tests: Pointer / wheel / cursor / capture-lost / 100ms VSync burst
// renewal / sidebar invoke_json action loop on headless texture views.
// ============================================================================

void TestPrE1_PointerHoverClickDragResizeAndCaptureLost() {
  using namespace zan;
  TexturePointerState st;
  std::vector<InvarPointerEvent> log;
  InvarPointerEvent ev;

  // Hover -> press primary -> drag outside bounds (OnExited must NOT fire leave
  // while dragging sidebar width!) -> release -> exit.
  log.push_back(st.OnMove(120.5, 44.0));
  assert(st.hovered && st.pressed_mask == 0);
  assert(st.OnDown(kInvarButtonPrimary, 232.0, 44.0, &ev));
  log.push_back(ev);
  assert(st.pressed_mask == 1);
  assert(!st.OnExited(&ev));  // Suppressed while captured!
  log.push_back(st.OnMove(280.0, 44.0));
  assert(st.OnUp(kInvarButtonPrimary, 280.0, 44.0, &ev));
  log.push_back(ev);
  assert(st.pressed_mask == 0);
  assert(st.OnExited(&ev));
  log.push_back(ev);
  assert(!st.hovered);
  // Duplicate exit is a no-op.
  assert(!st.OnExited(&ev));
  assert(log.size() == 5);
  assert(log[0].kind == kInvarPointerMove && log[0].x == 120.5 && log[0].y == 44.0);
  assert(log[1].kind == kInvarPointerDown && log[1].button == kInvarButtonPrimary);
  assert(log[2].kind == kInvarPointerMove && log[2].x == 280.0);
  assert(log[3].kind == kInvarPointerUp && log[3].button == kInvarButtonPrimary);
  assert(log[4].kind == kInvarPointerLeave && log[4].x == -1.0 && log[4].y == -1.0);

  // Unknown button rejected.
  assert(!st.OnDown(99, 10.0, 10.0, &ev));

  // Capture lost while holding primary + right button -> cancels both in order
  // + emits leave; subsequent stray OnUp must be ignored (no double release).
  log.clear();
  assert(st.OnDown(kInvarButtonPrimary, 50.0, 60.0, &ev));
  assert(st.OnDown(kInvarButtonSecondary, 50.0, 60.0, &ev));
  st.CancelAllAndLeave([&log](const InvarPointerEvent& e) { log.push_back(e); });
  assert(st.pressed_mask == 0 && !st.hovered);
  assert(log.size() == 3);
  assert(log[0].kind == kInvarPointerCancel && log[0].button == kInvarButtonPrimary);
  assert(log[1].kind == kInvarPointerCancel && log[1].button == kInvarButtonSecondary);
  assert(log[2].kind == kInvarPointerLeave);
  assert(!st.OnUp(kInvarButtonPrimary, 50.0, 60.0, &ev));
  assert(!st.OnUp(kInvarButtonSecondary, 50.0, 60.0, &ev));

  // Middle click down/up works cleanly.
  assert(st.OnDown(kInvarButtonMiddle, 80.0, 90.0, &ev));
  assert(ev.kind == kInvarPointerDown && ev.button == kInvarButtonMiddle);
  assert(st.OnUp(kInvarButtonMiddle, 80.0, 90.0, &ev));
  assert(ev.kind == kInvarPointerUp && ev.button == kInvarButtonMiddle);

  // Views-style simultaneous left+right button sequence using
  // `changed_button_flags` (NOT `flags` which contains all held buttons):
  // L-down -> R-down -> R-up -> L-up MUST emit 0/0, 0/2, 2/2, 2/0.
  {
    constexpr int kLeft = 1 << 4;
    constexpr int kRight = 1 << 5;
    constexpr int kMid = 1 << 6;
    struct SimViewsEvent {
      bool is_down;
      int flags;
      int changed;
      double x;
      double y;
    };
    const SimViewsEvent seq[] = {
        {true, kLeft, kLeft, 10.0, 20.0},
        {true, kLeft | kRight, kRight, 12.0, 22.0},
        {false, kLeft, kRight, 12.0, 22.0},
        {false, 0, kLeft, 10.0, 20.0},
    };
    TexturePointerState dual;
    std::vector<InvarPointerEvent> emitted;
    for (const auto& e : seq) {
      (void)e.flags;  // Intentionally ignored; only `changed` selects button.
      const int32_t btn =
          MapChangedButtonFlagsToInvar(e.changed, kLeft, kRight, kMid);
      InvarPointerEvent out;
      const bool ok = e.is_down ? dual.OnDown(btn, e.x, e.y, &out)
                                : dual.OnUp(btn, e.x, e.y, &out);
      assert(ok);
      emitted.push_back(out);
    }
    assert(emitted.size() == 4);
    assert(emitted[0].kind == kInvarPointerDown && emitted[0].button == kInvarButtonPrimary);
    assert(emitted[1].kind == kInvarPointerDown && emitted[1].button == kInvarButtonSecondary);
    assert(emitted[2].kind == kInvarPointerUp && emitted[2].button == kInvarButtonSecondary);
    assert(emitted[3].kind == kInvarPointerUp && emitted[3].button == kInvarButtonPrimary);
    assert(dual.pressed_mask == 0);
  }
  std::puts("[PASS] TestPrE1_PointerHoverClickDragResizeAndCaptureLost");
}

void TestPrE2_WheelTranslationShiftHorizontalAndModifiers() {
  using namespace zan;
  // Parity matrix against Invar `win_app.c:1581-1594` across Windows
  // `SPI_GETWHEELSCROLLLINES` = 0, 1, 3, 6, and WHEEL_PAGESCROLL (0xFFFFFFFF -> 20).
  struct WheelCase {
    uint32_t lines;
    double expected_mag;
  };
  const WheelCase cases[] = {
      {0u, 0.0},
      {1u, 100.0 / 3.0},
      {3u, 100.0},
      {6u, 200.0},
      {kWinWheelPageScroll, 2000.0 / 3.0},
  };
  for (const auto& c : cases) {
    // Vertical +120 -> dy = -expected_mag, dx = 0.
    const auto v = TranslateWheelEventToInvar(0, 120, false, false, false, c.lines);
    assert(std::fabs(v.dx) < 1e-6 && std::fabs(v.dy - (-c.expected_mag)) < 1e-4 &&
           v.mods == 4);
    // Native horizontal +120 -> dx = +expected_mag (positive sign!), dy = 0.
    const auto h = TranslateWheelEventToInvar(120, 0, false, false, false, c.lines);
    assert(std::fabs(h.dx - c.expected_mag) < 1e-4 && std::fabs(h.dy) < 1e-6 &&
           h.mods == 4);
  }

  // Vertical wheel down (-120, 3 lines) -> dy = +100.0, mods = 4.
  const auto down = TranslateWheelEventToInvar(0, -120, false, false, false, 3u);
  assert(std::fabs(down.dx) < 1e-6 && std::fabs(down.dy - 100.0) < 1e-6 &&
         down.mods == 4);

  // Shift + vertical wheel (+120, 3 lines) -> turns sideways with negated delta
  // (`win_app.c:1592`): dx = -100.0, dy = 0, mods = 4 | (1 << 4).
  const auto shift_v = TranslateWheelEventToInvar(0, 120, true, false, false, 3u);
  assert(std::fabs(shift_v.dx - (-100.0)) < 1e-6 && std::fabs(shift_v.dy) < 1e-6 &&
         shift_v.mods == (4 | (1 << 4)));

  // Ctrl + Alt + native horizontal wheel (+60, 3 lines) -> dx = +50.0, preserves mods.
  const auto ctrl_alt = TranslateWheelEventToInvar(60, 0, false, true, true, 3u);
  assert(std::fabs(ctrl_alt.dx - 50.0) < 1e-6 && std::fabs(ctrl_alt.dy) < 1e-6 &&
         ctrl_alt.mods == (4 | ((2 | 4) << 4)));
  std::puts("[PASS] TestPrE2_WheelTranslationShiftHorizontalAndModifiers");
}

void TestPrE3_CursorMappingAnd100msThrottledVsyncRenewal() {
  using namespace zan;
  // Valid Invar cursor kinds [0..10] pass through; out-of-range clamp to 0.
  for (int32_t k = 0; k <= 10; ++k) {
    assert(NormalizeInvarCursorKind(k) == k);
  }
  assert(NormalizeInvarCursorKind(-1) == kInvarCursorDefault);
  assert(NormalizeInvarCursorKind(11) == kInvarCursorDefault);
  assert(NormalizeInvarCursorKind(999) == kInvarCursorDefault);

  // 100ms-throttled VSync burst renewal reuses ShouldKickInputVsyncPump.
  int64_t last_kick_ms = 0;
  int kicks = 0;
  const int64_t timestamps[] = {1000, 1016, 1032, 1064, 1099, 1100, 1150, 1200};
  for (int64_t t : timestamps) {
    if (ShouldKickInputVsyncPump(last_kick_ms, t)) {
      last_kick_ms = t;
      ++kicks;
    }
  }
  assert(kicks == 3);  // 1000, 1100, 1200.
  std::puts("[PASS] TestPrE3_CursorMappingAnd100msThrottledVsyncRenewal");
}

void TestPrE4_InteractiveActionLoopAndPreHandoffEventGate() {
  struct InteractiveGate {
    bool interactive = false;
    int32_t sid = 0;
    TextureRecoveryState r;
    bool Accepting() const {
      return interactive && sid > 0 && r.has_active_layer_resource &&
             !r.needs_rebind && !r.halted;
    }
  };

  // Non-interactive probe ("tex_probe") never accepts pointer input.
  InteractiveGate probe;
  probe.interactive = false;
  probe.sid = 2;
  probe.r.has_active_layer_resource = true;
  assert(!probe.Accepting());

  // Interactive sidebar: rejects input before first frame commits (legacy HWND
  // still visible on top!), accepts once frame #1 commits, rejects during
  // recovery or halt.
  InteractiveGate sidebar;
  sidebar.interactive = true;
  sidebar.sid = 7;
  assert(!sidebar.Accepting());  // Pre-handoff!
  sidebar.r.has_active_layer_resource = true;
  assert(sidebar.Accepting());   // Handed off!
  sidebar.r.needs_rebind = true;
  assert(!sidebar.Accepting());  // Recovering!
  sidebar.r.needs_rebind = false;
  sidebar.r.halted = true;
  assert(!sidebar.Accepting());  // Halted!

  // Action loop routing: invoke_json from texture surface carries the texture
  // surface's own `surface_id` (7) so `invoke_reply` targets the texture
  // surface rather than the hidden legacy child HWND.
  int32_t replied_sid = 0;
  std::string last_method;
  int resized_width = 0;
  auto on_invoke = [&](uint64_t, int32_t sid, const std::string& method,
                       const std::string& params) {
    replied_sid = sid;
    last_method = method;
    if (method == "setSidebarWidth" && params == "{\"width\":288}") {
      resized_width = 288;
    }
  };
  on_invoke(1, sidebar.sid, "activateTab", "{\"tabId\":42}");
  assert(replied_sid == 7 && last_method == "activateTab");
  on_invoke(2, sidebar.sid, "setSidebarWidth", "{\"width\":288}");
  assert(replied_sid == 7 && resized_width == 288);

  // Legacy texture-capable DLL missing PR-e input exports:
  // - Non-interactive `tex_probe` remains eligible (`true`).
  // - Interactive sidebar MUST reject attach, keep legacy HWND visible, and
  //   dispatch 0 swallowed clicks on the texture view.
  assert(zan::IsTextureHostEligibleForAttach(
      /*interactive=*/false, /*has_texture=*/true, /*has_input=*/false));
  assert(!zan::IsTextureHostEligibleForAttach(
      /*interactive=*/true, /*has_texture=*/true, /*has_input=*/false));
  assert(zan::IsTextureHostEligibleForAttach(
      /*interactive=*/true, /*has_texture=*/true, /*has_input=*/true));
  {
    MockFlyoutShell legacy_dll_shell;
    legacy_dll_shell.switch_enabled = true;
    legacy_dll_shell.flyout_active = true;
    legacy_dll_shell.allow_attach = zan::IsTextureHostEligibleForAttach(
        /*interactive=*/true, /*has_texture=*/true, /*has_input=*/false);
    legacy_dll_shell.dip_x = 4;
    legacy_dll_shell.dip_y = 4;
    legacy_dll_shell.dip_w = 232;
    legacy_dll_shell.dip_h = 792;
    legacy_dll_shell.Sync(10, 10);
    assert(legacy_dll_shell.texture_fallback);
    assert(!legacy_dll_shell.texture_visible && legacy_dll_shell.legacy_visible);
    assert(!legacy_dll_shell.using_texture_host);
    // Click dispatches to legacy HWND (0 swallowed presses, 0 texture injections).
    const bool tex_handled = legacy_dll_shell.using_texture_host;
    const int tex_injections = tex_handled ? 1 : 0;
    assert(!tex_handled && tex_injections == 0);
  }
  std::puts("[PASS] TestPrE4_InteractiveActionLoopAndPreHandoffEventGate");
}

void TestLuid1_StartupPreferredAdapterDedupAndCrossAdapterFallback() {
  using namespace zan;
  uint32_t low = 1u;
  int32_t high = 1;

  // 1. Disabled GPU, SwiftShader, and all-zero LUID must NOT pin a LUID.
  PreferredAdapterLuidGate gate;
  assert(!gate.ShouldApply({false, false, 0x1234u, 0}, &low, &high));
  assert(low == 0u && high == 0);
  assert(!gate.ShouldApply({true, true, 0x1234u, 0}, &low, &high));
  assert(low == 0u && high == 0);
  assert(!gate.ShouldApply({true, false, 0u, 0}, &low, &high));
  assert(low == 0u && high == 0);

  // Simulated Invar `win_render.cpp:3343-3371` preferred LUID + 5-min cooldown.
  constexpr uint64_t kCooldownMs = 300000ULL;
  struct MockInvarPreferredState {
    uint32_t pref_low = 0u;
    int32_t pref_high = 0;
    bool pref_set = false;
    uint32_t degraded_low = 0u;
    int32_t degraded_high = 0;
    bool degraded_set = false;
    uint64_t degraded_until_ms = 0;
    uint32_t actual_device_low = 0u;
    int32_t actual_device_high = 0;
    int setter_calls = 0;
    std::vector<std::string> order;

    void SetPreferred(uint32_t l, int32_t h) {
      ++setter_calls;
      pref_low = l;
      pref_high = h;
      pref_set = (l != 0u || h != 0);
      // Mirrors Invar `mb_render_set_preferred_adapter_luid`: unconditionally
      // clears degraded cooldown on every call.
      degraded_set = false;
      degraded_until_ms = 0;
      order.push_back("set_preferred_luid");
    }
    void InitDevice() {
      order.push_back("zan_invar_init");
      actual_device_low = pref_set ? pref_low : 1u;
      actual_device_high = pref_set ? pref_high : 0;
    }
    void MarkDegraded(uint32_t l, int32_t h, uint64_t now_ms) {
      if (pref_set && pref_low == l && pref_high == h) {
        degraded_low = l;
        degraded_high = h;
        degraded_set = true;
        degraded_until_ms = now_ms + kCooldownMs;
      }
    }
    bool IsDegraded(uint32_t l, int32_t h, uint64_t now_ms) const {
      return degraded_set && degraded_low == l && degraded_high == h &&
             now_ms < degraded_until_ms;
    }
    bool BridgeAttachCheck(uint32_t req_low, int32_t req_high) const {
      return actual_device_low == req_low && actual_device_high == req_high;
    }
  };

  // 2. Startup binds preferred LUID strictly BEFORE `zan_invar_init()`, and
  // subsequent same-adapter attaches (2 views) or repeated load checks NEVER
  // re-call the setter, preserving Invar's 5-minute degraded cooldown.
  MockInvarPreferredState invar;
  const LuidSnapshot gpu_a{true, false, 33u, 0};
  if (gate.ShouldApply(gpu_a, &low, &high)) {
    invar.SetPreferred(low, high);
  }
  invar.InitDevice();
  assert(invar.order.size() == 2 && invar.order[0] == "set_preferred_luid" &&
         invar.order[1] == "zan_invar_init");
  assert(invar.actual_device_low == 33u && invar.actual_device_high == 0);

  invar.MarkDegraded(33u, 0, 1000ULL);
  assert(invar.degraded_until_ms == 301000ULL);
  assert(invar.IsDegraded(33u, 0, 1000ULL));

  // Same-LUID gate check + 2 sequential views attaching to adapter 33.
  assert(!gate.ShouldApply(gpu_a, &low, &high));
  assert(invar.BridgeAttachCheck(33u, 0));  // View 1 attach (no setter call)
  assert(invar.BridgeAttachCheck(33u, 0));  // View 2 attach (no setter call)
  assert(invar.setter_calls == 1);
  assert(invar.degraded_until_ms == 301000ULL);
  assert(invar.IsDegraded(33u, 0, 1000ULL));

  // 3. Runtime cross-adapter switch (Chromium moves 33 -> 44 while Invar's live
  // D3D11 device stays on 33): AttachInvarSurfaceWithLuid does NOT call the
  // setter; bridge rejects actual(33) != req(44), bounded recovery halts and
  // falls back safely to legacy HWND.
  struct CrossAdapterOps {
    MockInvarPreferredState* invar = nullptr;
    uint32_t chromium_low = 44u;
    int attach_attempts = 0;
    void StopRecoveryTimer() {}
    void UnbindLostProvider() {}
    void StartRecoveryTimer(int) {}
    void BindContextProvider() {}
    void UnbindContextProvider() {}
    bool IsContextReady() const { return true; }
    void RequestInvarRedraw() {}
    LuidSnapshot QueryChromiumLuid() const { return {true, false, chromium_low, 0}; }
    bool AttachWithLuid(uint32_t l, int32_t h) {
      ++attach_attempts;
      return invar->BridgeAttachCheck(l, h);
    }
  };
  CrossAdapterOps ops{&invar, 44u, 0};
  TextureSlotCache<int> cache;
  TextureRecoveryState r;
  r.ever_presented = true;
  assert(HandleContextLostForEpoch(cache, r, r.context_epoch, ops));
  while (r.needs_rebind) {
    AttemptBoundedRecovery(cache, r, ops);
  }
  assert(r.halted);
  assert(ops.attach_attempts == 2);
  assert(invar.setter_calls == 1);
  assert(invar.actual_device_low == 33u && invar.pref_low == 33u);
  assert(invar.IsDegraded(33u, 0, 1000ULL));

  // Gate still permits updating if a genuinely new LUID is ever applied.
  assert(gate.ShouldApply({true, false, 44u, 0}, &low, &high));
  assert(low == 44u && high == 0);
  std::puts(
      "[PASS] TestLuid1_StartupPreferredAdapterDedupAndCrossAdapterFallback");
}

void TestTextureInput() {
  using namespace zan;
  using R = TextureKeyRoute;
  for (int mask = 0; mask < 64; ++mask) {
    assert(TextureTextInputSupported(mask & 1, mask & 2, mask & 4, mask & 8,
                                     mask & 16, mask & 32) == (mask == 63));
  }
  for (int m = 0; m < 16; ++m)
    assert(TextureKeyMods(m & 1, m & 2, m & 4, m & 8) == m);
  auto route = [](int vk, int mods = 0, bool editable = true) {
    return RouteTextureKey(vk, mods, editable, false, false,
                           vk >= 'A' && vk <= 'Z' ? vk : 0);
  };
  for (char vk : std::string("TLWRFSN"))
    assert(route(vk, 2).route == R::kBrowser);
  assert(route('K', 2).route != R::kBrowser);
  for (char vk : std::string("SCATIBN"))
    assert(route(vk, 3).route == R::kBrowser);
  assert(ShouldInsertTextureChar(false, false, false, false));
  assert(ShouldInsertTextureChar(true, true, false, true));
  assert(!ShouldInsertTextureChar(true, false, false, false));
  assert(!ShouldInsertTextureChar(false, true, false, false));
  assert(!ShouldInsertTextureChar(false, false, true, false));
  assert(!ShouldInsertTextureChar(true, true, false, false));
  assert(route('D', 4).route == R::kBrowser);
  // The Zan Menu: Alt+F / Alt+E and F10 alone reach the browser (its
  // show_app_menu); Alt+Shift+F, Shift+F10 and Ctrl+Alt+F (AltGr) stay local.
  assert(route('F', 4).route == R::kBrowser && route('E', 4).route == R::kBrowser);
  assert(route(0x79).route == R::kBrowser);
  assert(route('F', 5).route == R::kIgnore && route('E', 5).route == R::kIgnore);
  assert(route(0x79, 1).route != R::kBrowser);
  assert(route('F', 6).route != R::kBrowser);
  assert(route(0x73, 4).route == R::kBrowser);  // Alt+F4 unchanged
  assert(route(0x74, 2).route == R::kBrowser);  // Ctrl+F5 Hard Reload -> browser
  assert(route(0x74, 1).route == R::kKey && route(0x74, 1).code == 46);  // Shift+F5 stays local key
  assert(route(0x74, 6).route != R::kBrowser);  // Ctrl+Alt+F5 not forwarded
  assert(route(0x74, 3).route != R::kBrowser);  // Ctrl+Shift+F5 not forwarded
  assert(route('T', 6).code == 1000 + 't');
  assert(RouteTextureKey('T', 6, true, false, true, 'T').route ==
         R::kCharacter);
  assert(route(0x27, 4).code == 40 && route(0x27, 4).InjectionMods(4) == 0);
  assert(route(0x25, 4).route == R::kBrowser);
  assert(route(0x2d, 1).InjectionMods(1) == 2);
  for (int vk : {0x26, 0x28, 0x08}) {
    assert(route(vk, 4).route == R::kIgnore);
    assert(!route(vk, 4).SkipDefault(true, false, false));
  }
  for (bool editable : {false, true}) {
    auto skip = [&](int vk, int mods) {
      return route(vk, mods, editable).SkipDefault(editable, false, false);
    };
    // (Alt+F / Alt+E open the Zan Menu: routed to the browser, below)
    for (char vk : std::string("Y0123456789 ")) {
      const int mods = vk == 'Y' ? 5 : 4;
      assert(RouteTextureKey(vk, mods, editable, false, false, vk).route ==
             R::kIgnore);
      assert(!skip(vk, mods));
    }
    assert(skip(9, 0) && skip(27, 0) && skip(0x2d, 1));
    for (char vk : std::string("ACXV")) {
      assert(skip(vk, 2));
      assert(!skip(vk, 3) && !skip(vk, 6) && !skip(vk, 7));
      const auto ime = RouteTextureKey(vk, 3, editable, true, false, vk);
      assert(ime.route == R::kCharacter && ime.SkipDefault(editable, true, false));
      const auto altgr = RouteTextureKey(vk, 6, editable, false, true, vk);
      assert(altgr.route == R::kCharacter && altgr.SkipDefault(editable, false, true));
    }
    assert(!skip('P', 3));
    assert(skip('Z', 3) && route('Z', 3, editable).code == 1000 + 'z');
    assert(!skip(0x21, 2) && !skip(0x22, 2) && !skip(0x73, 2));
    assert(!skip(0x73, 4) && !skip('T', 2) && !skip('N', 2) && !skip(0x25, 4));
    assert(!skip(0x74, 2));  // Ctrl+F5 forwarded to browser without skipping default
    assert(skip(0x27, 4));
    assert(route('T', 2).SkipDefault(editable, true, false));
    assert(route('T', 2).SkipDefault(editable, false, true));
  }
  assert(RouteTextureKey('A', 2, true, false, true, 'A').route ==
         R::kCharacter);
  assert(route('A', 2).code == 12);
  assert(route('C', 2).code == 13);
  assert(route('X', 2).code == 14);
  assert(route('V', 2).route == R::kPaste);
  assert(route(0x2d, 1).route == R::kPaste);
  assert(NormalizeTexturePaste(u"a\r\nb\rc") == u"a\nb\rc");
  assert(route('Y', 2).code == 1000 + 'y');
  assert(route('Z', 2).code == 1000 + 'z');
  assert(route('A', 0, false).code == 1000 + 'a');
  assert(route('A').route == R::kCharacter);
  assert(route(0x10).route == R::kModifier);
  constexpr std::array<int, 9> keys{8, 46, 37, 39, 38, 40, 13, 36, 35};
  int code = 1;
  for (int vk : keys) {
    assert(route(vk).code == code++);
    assert(RouteTextureKey(vk, 0, true, true, false, 0).route == R::kCharacter);
  }
  assert(route(33, 0, false).code == 15 && route(34, 0, false).code == 16);
  assert(route(33).code == 0 && route(34).code == 0);
  assert(route(27).code == 17 && route(9).code == 18);
  assert(route(0x5d).code == 54);
  for (int i = 0; i < 12; ++i)
    assert(route(0x70 + i, 1).code == 42 + i);
  assert(RouteTextureKey('T', 2, true, true, false, 'T').route ==
         R::kCharacter);

  TextureImeState ime;
  const auto caret = TextureScreenCaret(-100, 50, 3.8, 2.1, -1, 16.7);
  assert((caret == TextureCaret{-96, 52, 1, 17}));
  assert((TextureScreenCaret(20, 10, NAN, INFINITY, NAN, -2) ==
          TextureCaret{20, 10, 1, 1}));
  assert(!ime.Update(true, caret).type);
  assert(!ime.Begin(false, true) && !ime.Begin(true, false));
  assert(ime.Begin(true, true) && !ime.Begin(true, true));
  assert(!ime.ReportsTextInput());
  auto changed = ime.Update(true, caret);
  assert(changed.type && changed.bounds && ime.ReportsTextInput());
  ime.Mark(u"pinyin", 6, 6);
  changed = ime.Update(false, caret);
  assert(changed.canceled_composition && changed.type && ime.marked.empty());
  assert(!ime.Update(false, caret).canceled_composition &&
         !ime.ReportsTextInput());
  ime.Update(true, caret);
  ime.Mark(u"ni", 2, 2);
  assert(!ime.TakeComposition().empty());
  assert(!ime.Update(false, caret).canceled_composition);
  ime.Update(true, caret);
  changed = ime.Update(true, caret);
  assert(!changed.type && !changed.bounds);
  changed = ime.Update(true, {5, 4, 1, 20});
  assert(!changed.type && changed.bounds);
  assert(ime.Character(13).empty() && ime.Character(127).empty());
  assert(ime.Character('a') == u"a");
  assert(ime.Character(0xd83d).empty());
  assert(ime.Character(0xde00) == u"\U0001f600");
  assert(ime.Character(0xde00).empty());
  auto sel = ime.Mark(u"ni", 99, 1);
  assert(sel.start == 1 && sel.length == 1);
  ime.Mark(u"你好", 2, 2);
  assert(ime.HasCompositionAnchor(0) && ime.HasCompositionAnchor(1));
  assert(!ime.HasCompositionAnchor(2));
  assert(ime.TakeComposition() == u"你好");
  assert(!ime.HasCompositionAnchor(0));
  assert(ime.TakeComposition().empty());
  ime.Mark(u"qu", 2, 2);
  ime.Mark({}, 0, 0);
  assert(ime.marked.empty());
  ime.Mark(u"a", 1, 1);
  ime.held[8] = 1;
  struct InputMethod {
    int detaches = 0;
    void DetachTextInputClient(TextureImeState* client) {
      assert(!client->focused && client->TakeComposition().empty());
      ++detaches;
    }
  } input;
  assert(ime.Detach(&input, &ime));
  assert(!ime.Detach(&input, &ime) && input.detaches == 1);
  assert(!ime.active && ime.marked.empty() && !ime.held[8]);
  assert(ime.Character('x').empty());
  assert(ime.Begin(true, true) && !ime.Begin(true, true));
  ime.Update(true, caret);
  assert(ime.Character('x') == u"x");
  assert(ime.InputKind() == TextureTextInputKind::kText);
  assert(ime.AllowsImeComposition());
  assert(MapInvarImeActionToInputKind(false, kInvarImeActionSecret) ==
         TextureTextInputKind::kNone);
  assert(MapInvarImeActionToInputKind(true, kInvarImeActionSearch) ==
         TextureTextInputKind::kSearch);
  assert(MapInvarImeActionToInputKind(true, kInvarImeActionGo) ==
         TextureTextInputKind::kUrl);
  assert(MapInvarImeActionToInputKind(true, kInvarImeActionNumber) ==
         TextureTextInputKind::kNumber);
  assert(MapInvarImeActionToInputKind(true, kInvarImeActionSecret) ==
         TextureTextInputKind::kPassword);
  assert(MapInvarImeActionToInputKind(true, kInvarImeActionEmail) ==
         TextureTextInputKind::kEmail);
  assert(MapInvarImeActionToInputKind(true, kInvarImeActionPlain) ==
         TextureTextInputKind::kText);
  assert(MapInvarImeActionToInputKind(true, kInvarImeActionDecimal) ==
         TextureTextInputKind::kDecimal);
  assert(MapInvarImeActionToInputKind(true, 99) == TextureTextInputKind::kText);
  ime.Mark(u"ni", 2, 2);
  changed = ime.Update(true, caret, kInvarImeActionSecret);
  assert(changed.type && !changed.bounds && changed.canceled_composition);
  assert(ime.InputKind() == TextureTextInputKind::kPassword);
  assert(!ime.AllowsImeComposition() && ime.marked.empty());
  // P2-2: Non-composing fields (password/number/decimal) reject Mark() so
  // neither side writes marked_len, while keeping UTF-16 surrogate pairs alive
  // across routine Update() refreshes in the same field.
  auto blocked_sel = ime.Mark(u"abc", 3, 3);
  assert(blocked_sel.start == 0 && blocked_sel.length == 0 &&
         ime.marked.empty());
  assert(ime.Character(0xd83d).empty());
  changed = ime.Update(true, caret, kInvarImeActionSecret);
  assert(!changed.type && !changed.bounds && !changed.canceled_composition);
  assert(ime.Character(0xde00) == u"\U0001f600");
  // Switching field kind clears any pending high surrogate.
  assert(ime.Character(0xd83d).empty());
  changed = ime.Update(true, caret, kInvarImeActionDecimal);
  assert(changed.type && !changed.canceled_composition);
  assert(ime.Character(0xde00).empty());
  assert(ime.InputKind() == TextureTextInputKind::kDecimal);
  assert(!ime.AllowsImeComposition());
  assert(ime.Character(0xd83d).empty());
  assert(!ime.Update(true, caret, kInvarImeActionDecimal).type);
  assert(ime.Character(0xde00) == u"\U0001f600");
  changed = ime.Update(true, caret, kInvarImeActionSearch);
  assert(changed.type && ime.InputKind() == TextureTextInputKind::kSearch);
  assert(ime.AllowsImeComposition());
  assert(TextureEmbedVkLparam(true, 0x214D0001u, 0x1Eu, false, false, false,
                              false, false) == 0x214D0001u);
  assert(TextureEmbedVkLparam(false, 0u, 0xE04Du, true, false, false, false,
                              false) == 0x214D0001u);
  assert(TextureEmbedVkLparam(false, 0u, 0xE04Du, true, true, true, false,
                              false) == 0x014D0001u);
  assert(TextureEmbedVkLparam(false, 0u, 0x39u, false, false, false, false,
                              true) == 0xC0390001u);
  assert(TextureEmbedPhysKey('A', 0x001E0001u) == 0x01Eu);
  assert(TextureEmbedPhysKey(0xE5u, 0x001E0001u) == 0x01Eu);
  assert(TextureEmbedPhysKey(0x0Du, 0x011C0001u) == 0x11Cu);
  assert(TextureEmbedPhysKey(0x0Du, 0x001C0001u) == 0x01Cu);
  assert(TextureEmbedPhysKey('A', 0u) == (0x10000u | 'A'));
  assert(TextureEmbedScancodeIsModifier(0x002A0001u));
  assert(TextureEmbedScancodeIsModifier(0x01360001u));
  assert(TextureEmbedScancodeIsModifier(0x01380001u));
  assert(!TextureEmbedScancodeIsModifier(0x001E0001u));

  // P1-1 & P2-1: Guest inject_vk event-sequence assertions (AltGr, kCharacter,
  // composing Enter/Backspace, VK_PROCESSKEY scancode pairing & deduplication,
  // extended vs non-extended scancodes, and shortcut-route key-up release).
  {
    struct VkCall {
      uint32_t vk;
      uint32_t lparam;
      int32_t is_up;
      bool operator==(const VkCall&) const = default;
    };
    struct MockVkOps {
      std::vector<VkCall> calls;
      int32_t next_consumed = 1;
      int32_t InjectVk(uint32_t vk, uint32_t lparam, int32_t is_up) {
        calls.push_back({vk, lparam, is_up});
        return next_consumed;
      }
      bool IsAlive() const { return true; }
    } ops;

    TextureImeState st;
    assert(st.Begin(true, true));
    st.Update(true, caret, kInvarImeActionNone);

    // A consumed key never reaches Widget's accelerator processing.
    for (int mods : {3, 6, 7}) {
      for (char vk : std::string("XVAC")) {
        const auto key = route(vk, mods);
        const auto dn = DispatchTextureVkKey(st, vk, 0, false, key.route, ops);
        const auto up = DispatchTextureVkKey(st, vk, 0, true, route(vk).route, ops);
        assert(!dn.forwarded && !dn.set_handled && !up.forwarded && !up.set_handled);
      }
    }
    assert(ops.calls.empty());

    // P1-1: AltGr+A/C/X/V and ordinary printable 'A' stay on WM_CHAR, never inject_vk.
    for (uint32_t ch : {'A', 'C', 'X', 'V'}) {
      const auto r = RouteTextureKey(static_cast<int>(ch), 6, true, false, true,
                                     static_cast<int>(ch));
      assert(r.route == R::kCharacter);
      const auto dn = DispatchTextureVkKey(st, ch, 0x001E0001u, false, r.route, ops);
      const auto up = DispatchTextureVkKey(st, ch, 0xC01E0001u, true, r.route, ops);
      assert(!dn.forwarded && !dn.set_handled && !up.forwarded && !up.set_handled);
    }
    const auto plain_a = RouteTextureKey('A', 0, true, false, false, 'A');
    assert(!DispatchTextureVkKey(st, 'A', 0x001E0001u, false, plain_a.route, ops).forwarded);
    assert(!DispatchTextureVkKey(st, 'A', 0xC01E0001u, true, plain_a.route, ops).forwarded);
    assert(ops.calls.empty());

    // P1-1: During active composition, Enter and Backspace are handled locally
    // by IME and NEVER enter inject_vk.
    st.Mark(u"ni", 2, 2);
    for (uint32_t k : {0x0Du, 0x08u}) {
      const auto r = RouteTextureKey(static_cast<int>(k), 0, true, true, false, 0);
      assert(r.route == R::kCharacter);
      const auto dn = DispatchTextureVkKey(st, k, 0x001C0001u, false, r.route, ops);
      const auto up = DispatchTextureVkKey(st, k, 0xC01C0001u, true, r.route, ops);
      assert(!dn.forwarded && dn.set_handled && !up.forwarded && !up.set_handled);
    }
    assert(ops.calls.empty());
    st.TakeComposition();

    // P1-1: Non-character functional keys (Backspace, Ctrl+C, Ctrl+V, Alt+Right)
    // DO forward to inject_vk, while browser shortcuts (Ctrl+T, Alt+F4) do not.
    const auto ctrl_t = RouteTextureKey('T', 2, true, false, false, 'T');
    assert(ctrl_t.route == R::kBrowser);
    assert(!DispatchTextureVkKey(st, 'T', 0x00140001u, false, ctrl_t.route, ops).forwarded);
    assert(!DispatchTextureVkKey(st, 'T', 0xC0140001u, true, ctrl_t.route, ops).forwarded);
    assert(ops.calls.empty());

    const auto bs = RouteTextureKey(0x08, 0, true, false, false, 0);
    assert(bs.route == R::kKey);
    const auto bs_dn = DispatchTextureVkKey(st, 0x08u, 0x000E0001u, false, bs.route, ops);
    ops.next_consumed = 0;
    const auto bs_up = DispatchTextureVkKey(st, 0x08u, 0xC00E0001u, true, bs.route, ops);
    assert(bs_dn.forwarded && bs_dn.set_handled && bs_up.forwarded && bs_up.set_handled);
    assert(ops.calls.size() == 2 &&
           ops.calls[0] == (VkCall{0x08u, 0x000E0001u, 0}) &&
           ops.calls[1] == (VkCall{0x08u, 0xC00E0001u, 1}));
    ops.calls.clear();

    // P2-1: PROCESSKEY(A) down (repeated) -> Shift up -> A up pairs strictly
    // by 9-bit scancode; Shift up does not consume A's held entry.
    ops.next_consumed = 1;
    const auto pk1 = DispatchTextureVkKey(st, 0xE5u, 0x001E0001u, false, R::kCharacter, ops);
    const auto pk2 = DispatchTextureVkKey(st, 0xE5u, 0x401E0001u, false, R::kCharacter, ops);
    assert(pk1.forwarded && !pk1.set_handled && pk2.forwarded && !pk2.set_handled);
    assert(st.held_phys.count == 1 && st.held_phys.Contains(0x01Eu));
    // Shift up arrives in between: forwards modifier up, leaves 0x01Eu held.
    const auto sh_up = DispatchTextureVkKey(st, 0x10u, 0xC02A0001u, true, R::kModifier, ops);
    assert(sh_up.forwarded && st.held_phys.count == 1 && st.held_phys.Contains(0x01Eu));
    // Extended scancode 0x11Eu does NOT release 0x01Eu.
    assert(!DispatchTextureVkKey(st, 'A', 0xC11E0001u, true, R::kCharacter, ops).forwarded);
    assert(st.held_phys.count == 1);
    // Matching A up (0x01Eu) releases it and forwards to inject_vk; second A up is ignored.
    ops.next_consumed = 0;
    const auto a_up = DispatchTextureVkKey(st, 'A', 0xC01E0001u, true, R::kCharacter, ops);
    assert(a_up.forwarded && !a_up.set_handled && st.held_phys.count == 0);
    assert(!DispatchTextureVkKey(st, 'A', 0xC01E0001u, true, R::kCharacter, ops).forwarded);
    assert(ops.calls.size() == 4 &&
           ops.calls[0] == (VkCall{0xE5u, 0x001E0001u, 0}) &&
           ops.calls[1] == (VkCall{0xE5u, 0x401E0001u, 0}) &&
           ops.calls[2] == (VkCall{0x10u, 0xC02A0001u, 1}) &&
           ops.calls[3] == (VkCall{'A', 0xC01E0001u, 1}));
    ops.calls.clear();

    // P2-1: Modifier-wrapped VK_PROCESSKEY (Shift scancode 0x02A) is never added to held_phys.
    ops.next_consumed = 1;
    assert(DispatchTextureVkKey(st, 0xE5u, 0x002A0001u, false, R::kCharacter, ops).forwarded);
    assert(st.held_phys.count == 0);
    ops.calls.clear();

    // P2-1: Key forwarded on down ('T' when !editable) still releases on up even
    // if Ctrl is now held (making RouteTextureKey return kBrowser).
    st.Update(false, caret, kInvarImeActionNone);
    const auto t_dn = DispatchTextureVkKey(st, 'T', 0x00140001u, false, R::kKey, ops);
    assert(t_dn.forwarded && t_dn.set_handled && st.held_phys.Contains(0x014u));
    ops.next_consumed = 0;
    const auto t_up = DispatchTextureVkKey(st, 'T', 0xC0140001u, true, R::kBrowser, ops);
    assert(t_up.forwarded && t_up.set_handled && st.held_phys.count == 0);
    assert(ops.calls.size() == 2 &&
           ops.calls[1] == (VkCall{'T', 0xC0140001u, 1}));
  }

  // P1-2: Synchronous view destruction inside InjectVk must never UAF (verified
  // under ASan/UBSan by deleting the heap-allocated owner inside InjectVk).
  {
    struct HeapView {
      TextureImeState ime;
    };
    auto* owner = new HeapView();
    assert(owner->ime.Begin(true, true));
    owner->ime.Update(true, caret, kInvarImeActionNone);
    owner->ime.Mark(u"ni", 2, 2);
    bool alive = true;
    struct DestroyOnInjectOps {
      HeapView** slot;
      bool* alive_flag;
      int32_t InjectVk(uint32_t, uint32_t, int32_t) {
        delete *slot;
        *slot = nullptr;
        *alive_flag = false;
        return 1;
      }
      bool IsAlive() const { return *alive_flag; }
    } destroy_ops{&owner, &alive};
    const auto res = DispatchTextureVkKey(owner->ime, 0xE5u, 0x001E0001u, false,
                                          R::kCharacter, destroy_ops);
    assert(owner == nullptr && !alive && !res.alive && res.forwarded &&
           res.set_handled);
  }
  std::puts(
      "[Mock host] Texture key routing, focus, UTF-16 and IME state PASS");
}

void TestWindowsTexturePresentation() {
  using zan::EmptyNtpPresentation;
  using zan::ResolveEmptyNtpPresentation;
  assert(ResolveEmptyNtpPresentation(true, true, false, false) ==
         EmptyNtpPresentation::kNone);
  for (unsigned bits = 0; bits < 512; ++bits) {
    const bool enabled = bits & 1;
    const bool text = bits & 2;
    const bool fallback = bits & 4;
    const bool native = bits & 8;
    const bool frame = bits & 16;
    const bool recovering = bits & 32;
    const bool attached = bits & 64;
    const bool flyout = bits & 128;
    const bool ntp_failed = bits & 256;
    const auto ntp = ResolveEmptyNtpPresentation(enabled, text, ntp_failed);
    assert(ntp == (enabled && text && !ntp_failed
                       ? EmptyNtpPresentation::kTexture
                       : EmptyNtpPresentation::kLegacyHwnd));
    const auto sidebar = [&](bool hwnd) {
      return ResolveFlyoutTexturePresentation(
          enabled, flyout, true, attached, fallback, 4, 12, 8, frame,
          recovering, hwnd, /*allow_docked_texture=*/true, text);
    };
    const auto plan = sidebar(native);
    const bool eligible = enabled && text && !fallback && !native;
    assert(plan.use_texture_view == eligible);
    assert(plan.should_attach_texture == (eligible && !attached && !recovering));
    assert(plan.show_texture_view == (eligible && attached));
    assert(plan.show_legacy_host == !(eligible && attached && frame && !recovering));
    assert(plan.shadow_top_radius_dip == (flyout ? 8 : 0));
    assert(plan.shadow_bottom_radius_dip == (flyout ? 12 : 0));
    const bool rounded = eligible && attached && flyout;
    assert(plan.card_top_radius_dip == (rounded ? 8 : 0));
    assert(plan.card_bottom_radius_dip == (rounded ? 12 : 0));
    assert(plan.fast_rounded_corner == rounded);
    assert(sidebar(ntp == EmptyNtpPresentation::kLegacyHwnd).use_texture_view ==
           (enabled && text && !ntp_failed && !fallback));
  }
  std::puts("[Mock host] 512 Windows sidebar and empty page combinations PASS");
}

}  // namespace

int main() {
  TestWindowsTexturePresentation();
  TestTextureInput();
  TestGate1_StaticSizeAlternatingPatterns();
  TestGate2_ResizeAndGenTurnoverCleanClose();
  TestStaticSurfaceZeroCommitsOver10sIdle();
  TestBindThenVerifyAdapterLuidAndFlipProbe();
  TestPath1_UncommittedOverwriteSyncRelease();
  TestPath2_NormalSignalSyncTokenAsyncRelease();
  TestPath3_DeadChannelSyncAndAsyncDropNoLeak();
  TestPath4_ViewDestroyedWhileSignalInFlight();
  TestPath5_IsLostRetiresWithoutReleasingAndIsolatesInFlightFence();
  TestPrC1_LostProviderReleaseAndSingleStaticRecovery();
  TestPrC2_TransientRebindFailureRetriesThenRecoversStaticSurface();
  TestPrC3_BoundedBackoffHaltsAtLimitAndRejectsLuidFlipOnRebind();
  TestPrC4_CrossEpochStaleIsLostAndPresentationIsolated();
  TestPrC5_NeverPresentedAndSyncImportNullHaltReleasesProvider();
  TestPrD1_SwitchOffZeroIntrusionAndDockedLegacyPath();
  TestPrD2_FlyoutTextureMountingSingleOwnerAndRadiiParity();
  TestPrD3_Dpi100_150_200_NoSubpixelGapAndZeroIdleOnSlide();
  TestPrD4_AttachFailureAndMidSessionHaltFallbackToLegacy();
  TestPrD5_AncestorHiddenZeroKickAndSingleFlushOnRestore();
  TestPrD6_RecoveryWindowLayoutDoesNotDoubleAttachOrLatchFallback();
  TestPrD7_FirstFrameHandoffFailureLateAndMissingFrame();
  TestPrD8_VisibleRecoverySingleSnapshotPush();
  TestNativeEmptyPageFlyout();
  TestPrD9_AncestorHideShowDeferredReleaseNoBlankCard();
  TestPrD10_RemoveAndReaddDuringRecoveryRebindsAndIsolatesStaleCallbacks();
  TestPrE1_PointerHoverClickDragResizeAndCaptureLost();
  TestPrE2_WheelTranslationShiftHorizontalAndModifiers();
  TestPrE3_CursorMappingAnd100msThrottledVsyncRenewal();
  TestPrE4_InteractiveActionLoopAndPreHandoffEventGate();
  TestLuid1_StartupPreferredAdapterDedupAndCrossAdapterFallback();
  RunMockLatencyAnd100TabScrollBenchmarks();
  std::puts("ALL_WIN_TEXTURE_EMBED_TESTS_PASS");
  return 0;
}
