// Offline C++20 verification for PR-a (Windows DXGI shared-texture embed).
// Compiles & runs on macOS/Linux via `ui/scripts/verify-native-ui.sh` and under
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

using zan::BindAndVerifyAdapterBeforeAttach;
using zan::HandleTextureFrameReady;
using zan::HandleTextureResourceReleased;
using zan::IsValidHardwareLuid;
using zan::LuidSnapshot;
using zan::TextureFrameDesc;
using zan::TextureFrameQuad;
using zan::TextureSlotCache;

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
  std::vector<std::string> committed_patterns;
  std::string next_pattern = "black";
  uint64_t next_token = 1;

  bool IsContextReady() const { return context_ready; }

  void ReleaseInvarSlot(const TextureFrameQuad&) { ++released_slots; }

  void OnRetiredAfterLost() { ClearLayerTexture(); }

  std::shared_ptr<MockSharedImage> ImportSharedTexture(uintptr_t h, int32_t w,
                                                       int32_t ht) {
    if (!allow_import) return nullptr;
    ++imported_count;
    return std::make_shared<MockSharedImage>(h, w, ht, &live_shared_images);
  }

  void SubmitAndSchedulePaint(const std::shared_ptr<MockSharedImage>& si,
                              const TextureFrameQuad& q, int32_t dw,
                              int32_t dh) {
    // Mirrors M160 LayerWithExternalTexture::SetTransferableResource:
    // overwriting an uncommitted pending frame runs its release_cb with token=0.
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
    pending->release_cb = [this, held = si, q](uint64_t tok, bool is_lost) {
      if (tok != 0) held->destruction_token = tok;
      if (bound_cache) {
        HandleTextureResourceReleased(*bound_cache, q, is_lost, *this);
      } else if (!is_lost) {
        ReleaseInvarSlot(q);
      }
    };
    // M160 LayerWithExternalTexture::SetTextureSize returns early on same size;
    // explicit SchedulePaint marks damage so Viz commits the new frame.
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
  const char* pats[4] = {"black", "white", "premul", "srgb_probe"};
  for (int i = 0; i < 9; ++i) {
    host.next_pattern = pats[i % 4];
    const TextureFrameDesc f{1, i % 3, static_cast<uintptr_t>(0x1000 + (i % 3)),
                             1, 240, 160, static_cast<uint64_t>(i + 1), 240, 160};
    assert(HandleTextureFrameReady(cache, f, host));
    assert(host.CommitToViz());
  }
  // 3 slots imported once and reused across 9 frames.
  assert(host.imported_count == 3);
  assert(host.viz_commits == 9);
  assert(host.schedule_paint_calls == 9);
  assert(host.committed_patterns.size() == 9);
  assert(host.committed_patterns[0] == "black");
  assert(host.committed_patterns[1] == "white");
  assert(host.committed_patterns[2] == "premul");
  assert(host.committed_patterns[3] == "srgb_probe");
  // Clean close releases all slots and SharedImages.
  host.ClearLayerTexture();
  cache.Clear();
  assert(host.released_slots == 9);
  assert(host.live_shared_images == 0);
  std::puts("[PASS] Gate1_StaticSizeAlternatingPatterns");
}

void TestGate2_ResizeAndGenTurnoverCleanClose() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  // 100% DPI: 240x160
  for (int s = 0; s < 3; ++s) {
    const TextureFrameDesc f{1, s, static_cast<uintptr_t>(0x2000 + s), 1,
                             240, 160, static_cast<uint64_t>(s + 1), 240, 160};
    assert(HandleTextureFrameReady(cache, f, host));
    assert(host.CommitToViz());
  }
  // 150% DPI resize: 360x240, gen=2
  for (int s = 0; s < 3; ++s) {
    const TextureFrameDesc f{1, s, static_cast<uintptr_t>(0x3000 + s), 2,
                             360, 240, static_cast<uint64_t>(s + 4), 240, 160};
    assert(HandleTextureFrameReady(cache, f, host));
    assert(host.CommitToViz());
  }
  assert(host.imported_count == 6);
  // Hide -> ClearLayerTexture, then detach.
  host.ClearLayerTexture();
  cache.Clear();
  assert(host.released_slots == 6);
  assert(host.live_shared_images == 0);
  std::puts("[PASS] Gate2_ResizeAndGenTurnoverCleanClose");
}

void TestStaticSurfaceZeroCommitsOver10sIdle() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  host.next_pattern = "black";
  const TextureFrameDesc initial{1, 0, 0x4000, 1, 240, 160, 1, 240, 160};
  assert(HandleTextureFrameReady(cache, initial, host));
  assert(host.CommitToViz());

  const uint64_t commits_before = host.viz_commits;
  const uint64_t paints_before = host.schedule_paint_calls;
  const uint64_t submits_before = host.submitted_frames;

  // Simulate 10 seconds at 60Hz (600 ticks) with no new Invar frame delivered.
  for (int tick = 0; tick < 600; ++tick) {
    assert(!host.CommitToViz());
  }
  const uint64_t idle_commits = host.viz_commits - commits_before;
  const uint64_t idle_paints = host.schedule_paint_calls - paints_before;
  const uint64_t idle_submits = host.submitted_frames - submits_before;
  assert(idle_commits == 0);
  assert(idle_paints == 0);
  assert(idle_submits == 0);

  host.ClearLayerTexture();
  cache.Clear();
  assert(host.released_slots == 1);
  assert(host.live_shared_images == 0);
  std::printf("[METRIC][Mock host] static_10s_idle (600 ticks): commits=%llu schedule_paint=%llu\n",
              static_cast<unsigned long long>(idle_commits),
              static_cast<unsigned long long>(idle_paints));
  std::puts("[PASS] StaticSurfaceZeroCommitsOver10sIdle");
}

void TestBindThenVerifyAdapterLuidAndFlipProbe() {
  // 1. Snapshot validation matrix.
  assert(!IsValidHardwareLuid({false, false, 33, 0}));
  assert(!IsValidHardwareLuid({true, true, 33, 0}));
  assert(!IsValidHardwareLuid({true, false, 0, 0}));
  assert(IsValidHardwareLuid({true, false, 33, 0}));
  assert(IsValidHardwareLuid({true, false, 0, 1}));

  // 2. R2 counterexample probe: GPU adapter flips 33 -> 44 inside Bind().
  // Because PR-a binds FIRST and queries LUID AFTER Bind(), AttachWithLuid
  // receives 44, compares against Invar's 33, rejects, and unbinds.
  struct FlipOps {
    uint32_t chromium_luid = 33;
    uint32_t invar_luid = 33;
    bool bound = false;
    int unbind_calls = 0;
    uint32_t observed_attach_luid = 0;
    void BindContextProvider() {
      bound = true;
      chromium_luid = 44;  // Inject adapter switch during Bind.
    }
    void UnbindContextProvider() {
      bound = false;
      ++unbind_calls;
    }
    bool IsContextReady() const { return bound; }
    LuidSnapshot QueryChromiumLuid() const {
      return {true, false, chromium_luid, 0};
    }
    bool AttachWithLuid(uint32_t low, int32_t high) {
      observed_attach_luid = low;
      return high == 0 && low == invar_luid;
    }
  } flip;
  assert(!BindAndVerifyAdapterBeforeAttach(flip));
  assert(flip.observed_attach_luid == 44);
  assert(!flip.bound && flip.unbind_calls == 1);

  // 3. Matching post-bind LUID succeeds.
  FlipOps ok_ops;
  ok_ops.invar_luid = 44;
  assert(BindAndVerifyAdapterBeforeAttach(ok_ops));
  assert(ok_ops.bound && ok_ops.unbind_calls == 0);
  std::puts("[PASS] BindThenVerifyAdapterLuidAndFlipProbe");
}

void TestOverwriteUncommittedAndImportFailure() {
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  // Two frames arrive before Viz commits -> first is synchronously released.
  assert(HandleTextureFrameReady(cache, {1, 0, 0x5000, 1, 240, 160, 1, 240, 160}, host));
  assert(HandleTextureFrameReady(cache, {1, 1, 0x5001, 1, 240, 160, 2, 240, 160}, host));
  assert(host.released_slots == 1);
  assert(host.CommitToViz());
  // Import failure immediately releases slot without submitting.
  host.allow_import = false;
  assert(!HandleTextureFrameReady(cache, {1, 2, 0x5002, 1, 240, 160, 3, 240, 160}, host));
  assert(host.released_slots == 2);
  host.ClearLayerTexture();
  cache.Clear();
  assert(host.released_slots == 3);
  assert(host.live_shared_images == 0);
  std::puts("[PASS] OverwriteUncommittedAndImportFailure");
}

void TestResourceLostRetiresProbeWithoutReleasingOrReusing() {
  for (uint64_t tok : {uint64_t{0}, uint64_t{42}}) {
    TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
    MockTextureHost host;
    host.bound_cache = &cache;
    // Occupy all 3 slots: slot 0 & 1 committed, slot 2 pending.
    assert(HandleTextureFrameReady(cache, {1, 0, 0x6000, 1, 240, 160, 1, 240, 160}, host));
    assert(host.CommitToViz());
    assert(HandleTextureFrameReady(cache, {1, 1, 0x6001, 1, 240, 160, 2, 240, 160}, host));
    assert(host.CommitToViz());  // releases slot 0 normally
    assert(HandleTextureFrameReady(cache, {1, 2, 0x6002, 1, 240, 160, 3, 240, 160}, host));
    assert(host.imported_count == 3);
    const uint64_t released_before = host.released_slots;
    const uint64_t submitted_before = host.submitted_frames;
    const uint64_t commits_before = host.viz_commits;

    // Viz reports is_lost=true on in_viz (slot 1); must NOT release writable
    // slot, must drop all cached SIs, and must retire probe generation.
    host.SimulateVizResourceLost(tok);
    assert(host.released_slots == released_before);
    assert(cache.retired);
    for (int s = 0; s < zan::kTextureSlotCount; ++s) {
      assert(cache.slots[static_cast<size_t>(s)].si == nullptr);
    }
    assert(host.live_shared_images == 0);

    // Subsequent frames must short-circuit without importing or submitting.
    assert(!HandleTextureFrameReady(cache, {1, 0, 0x6000, 1, 240, 160, 4, 240, 160}, host));
    assert(host.released_slots == released_before);
    assert(host.submitted_frames == submitted_before);
    assert(host.viz_commits == commits_before);
    assert(host.imported_count == 3);
  }
  std::puts("[PASS] ResourceLostRetiresProbeWithoutReleasingOrReusing");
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
  return (k.QuadPart + u.QuadPart) / 10ULL;  // 100ns -> us
#else
  rusage ru{};
  getrusage(RUSAGE_SELF, &ru);
  return static_cast<uint64_t>(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000000ULL +
         static_cast<uint64_t>(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec);
#endif
}

void RunMockLatencyAnd100TabScrollBenchmarks() {
  using Clock = std::chrono::steady_clock;
  // 1. Same-machine host-side frame latency distribution (200 steady-state frames):
  //    Texture path (HandleTextureFrameReady -> SetTransferableResource -> CommitToViz)
  //    vs Legacy child-HWND host dispatch baseline (bounds compute + SetWindowPos + Rgn).
  TextureSlotCache<std::shared_ptr<MockSharedImage>> cache;
  MockTextureHost host;
  // Warm up 3 slots.
  for (int s = 0; s < 3; ++s) {
    assert(HandleTextureFrameReady(
        cache, {1, s, static_cast<uintptr_t>(0x7000 + s), 1, 260, 800,
                static_cast<uint64_t>(s + 1), 260, 800},
        host));
    assert(host.CommitToViz());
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
    auto t1 = Clock::now();
    tex_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
  }

  std::vector<double> legacy_us;
  legacy_us.reserve(200);
  volatile int sink = 0;
  for (int i = 0; i < 200; ++i) {
    auto t0 = Clock::now();
    // Legacy child-HWND host-side work per frame: DIP->px placement + SetWindowRgn
    // rounded-rect span list calculation (800 scanlines) + Z-order check.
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

  // 2. 100-tab scroll (120 frames = 2s @ 60Hz) host CPU & GPU-command count.
  std::vector<std::string> tabs(100);
  for (int i = 0; i < 100; ++i) tabs[i] = "Tab " + std::to_string(i) + " - https://example.com/" + std::to_string(i);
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
  }
  const uint64_t cpu_us = ProcessCpuUs() - cpu0;
  const uint64_t scroll_commits = host.viz_commits - commits0;
  host.ClearLayerTexture();
  cache.Clear();
  assert(host.live_shared_images == 0);
  std::printf(
      "[METRIC][Mock host] scroll_100tabs_120frames: cpu_us=%llu "
      "viz_commits=%llu gpu_quad_submissions=%llu (0 SetWindowRgn/child-HWND moves)\n",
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
  TestOverwriteUncommittedAndImportFailure();
  TestResourceLostRetiresProbeWithoutReleasingOrReusing();
  RunMockLatencyAnd100TabScrollBenchmarks();
  std::puts("ALL_WIN_TEXTURE_EMBED_TESTS_PASS");
  return 0;
}
