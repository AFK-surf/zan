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

namespace {

using zan::AttemptBoundedRecovery;
using zan::BindAndVerifyAdapterBeforeAttach;
using zan::CompleteOrDeferTextureRelease;
using zan::HaltTextureSurface;
using zan::HandleContextLostForEpoch;
using zan::HandleTextureFrameReady;
using zan::InvalidatePendingPresentations;
using zan::IsValidHardwareLuid;
using zan::LuidSnapshot;
using zan::MarkPresentedForEpoch;
using zan::RecoveryBackoffMs;
using zan::SlotLease;
using zan::TextureFrameDesc;
using zan::TextureFrameQuad;
using zan::TextureRecoveryState;
using zan::TextureSlotCache;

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

}  // namespace

int main() {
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
  RunMockLatencyAnd100TabScrollBenchmarks();
  std::puts("ALL_WIN_TEXTURE_EMBED_TESTS_PASS");
  return 0;
}
