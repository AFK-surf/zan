// Offline C++20 unit test for Zan's Windows DXGI shared-texture embed policy
// (`zan_texture_embed_policy.h`).
// Models M160's real async semantics:
// - `ClearLayerTexture` synchronously releases ONLY uncommitted pending frames;
//   already-committed Viz frames arrive asynchronously later (including after
//   `Detach()` and controller destruction).
// - `CreateSharedImage` succeeds locally while GPU-side import may fail
//   asynchronously later (`OnContextLost`).
// - `TryReacquireContext` enforces hardware acceleration + non-zero LUID match.
// - Invar KeyedMutex invariant forbids writing a slot before prior frame release.

#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace zan;

struct VizPresentedFrame {
  SharedImageId si = 0;
  int32_t dip_w = 0, dip_h = 0;
  std::string pattern;
};

struct PendingVizRelease {
  TextureFrameQuad quad;
  SharedImageId si = 0;
  FrameReleaseDoneCallback on_done;
};

struct PendingGpuFence {
  TextureFrameQuad quad;
  FrameReleaseDoneCallback on_done;
  std::shared_ptr<bool> finished;
};

class MockTextureEmbedBackend final : public TextureEmbedBackend {
 public:
  bool context_ready = true;
  bool allow_reacquire = true;
  bool hardware_luid_valid_and_matching = true;
  bool fail_next_import = false;
  int fail_release_count = 0;

  // Per-slot simulated Invar KeyedMutex ownership tracking.
  std::array<bool, kTextureSlotCount> slot_in_flight = {false, false, false};
  std::array<uint64_t, kTextureSlotCount> slot_active_serial = {0, 0, 0};

  // SharedImage & call counters.
  SharedImageId next_si_id = 100;
  std::set<SharedImageId> live_sis;
  uint64_t created_si_count = 0;
  uint64_t destroyed_si_count = 0;
  uint64_t submit_count = 0;
  uint64_t schedule_paint_count = 0;
  uint64_t redraw_requests = 0;
  uint64_t scheduled_recoveries = 0;
  bool pending_recovery_task = false;

  // Simulated LayerWithExternalTexture state.
  int32_t layer_dip_w = 0, layer_dip_h = 0;
  bool layer_needs_display = false;
  bool has_pending_resource = false;
  SharedImageId pending_si = 0;
  TextureFrameQuad pending_quad;
  std::string pending_pattern;
  FrameReleaseDoneCallback pending_on_done;

  // Already-committed Viz resources (released asynchronously on next commit or
  // via `DeliverDeferredVizRelease`, NEVER synchronously in `ClearLayerTexture`).
  std::vector<PendingVizRelease> viz_held;
  std::vector<VizPresentedFrame> viz_frames;

  // Active GPU `SignalSyncToken` waits (flushed on dead context, signaled on GPU).
  std::vector<PendingGpuFence> pending_fences;

  std::vector<TextureFrameQuad> released_quads;
  std::string next_pattern_tag;

  TextureFrameDesc ProduceInvarFrame(int32_t sid, int32_t slot_idx, uint64_t gen,
                                     int32_t pw, int32_t ph, int32_t dip_w,
                                     int32_t dip_h, uint64_t serial,
                                     std::string pattern) {
    assert(slot_idx >= 0 && slot_idx < kTextureSlotCount);
    assert(!slot_in_flight.at(static_cast<size_t>(slot_idx)) &&
           "KeyedMutex invariant violated: Invar wrote to slot still in-flight");
    slot_in_flight.at(static_cast<size_t>(slot_idx)) = true;
    slot_active_serial.at(static_cast<size_t>(slot_idx)) = serial;
    next_pattern_tag = std::move(pattern);
    return TextureFrameDesc{
        sid, slot_idx,
        static_cast<uintptr_t>(0x1000u + gen * 16u + static_cast<uint64_t>(slot_idx)),
        gen, pw, ph, serial, dip_w, dip_h};
  }

  // Models `TextureLayer::Update`: only commits if `layer_needs_display` is set.
  bool CommitToViz() {
    if (!layer_needs_display || !has_pending_resource) return false;
    layer_needs_display = false;
    has_pending_resource = false;

    // Previously displayed Viz resource is returned asynchronously with a SyncToken.
    if (!viz_held.empty()) {
      DeliverDeferredVizRelease(/*with_sync_token=*/true, /*is_lost=*/false);
    }
    viz_frames.push_back(
        VizPresentedFrame{pending_si, layer_dip_w, layer_dip_h, pending_pattern});
    viz_held.push_back(
        PendingVizRelease{pending_quad, pending_si, std::move(pending_on_done)});
    return true;
  }

  // Models M160 `cc::TextureLayer` async release callback arriving on UI thread
  // (may arrive after `Detach()` and controller destruction).
  void DeliverDeferredVizRelease(bool with_sync_token, bool is_lost) {
    assert(!viz_held.empty());
    PendingVizRelease held = std::move(viz_held.front());
    viz_held.erase(viz_held.begin());
    if (is_lost || !with_sync_token || !context_ready) {
      ReleaseInvarSlot(held.quad);
      held.on_done(/*gpu_confirmed_ok=*/false, is_lost);
      return;
    }
    pending_fences.push_back(PendingGpuFence{
        held.quad, std::move(held.on_done), std::make_shared<bool>(false)});
  }

  void SignalNextGpuFence() {
    assert(!pending_fences.empty());
    PendingGpuFence f = std::move(pending_fences.front());
    pending_fences.erase(pending_fences.begin());
    if (*f.finished) return;
    *f.finished = true;
    ReleaseInvarSlot(f.quad);
    f.on_done(/*gpu_confirmed_ok=*/true, /*is_lost=*/false);
  }

  void SignalAllGpuFences() {
    while (!pending_fences.empty()) SignalNextGpuFence();
  }

  void SimulateGpuProcessCrash(TextureSurfaceController* ctrl) {
    context_ready = false;
    // Deliver `is_lost=true` for any Viz-held resource (same epoch as OnContextLost).
    while (!viz_held.empty()) {
      DeliverDeferredVizRelease(/*with_sync_token=*/false, /*is_lost=*/true);
    }
    ctrl->OnContextLost();
  }

  // TextureEmbedBackend:
  bool IsContextReady() override { return context_ready; }

  bool TryReacquireContext() override {
    if (!allow_reacquire || !hardware_luid_valid_and_matching) return false;
    context_ready = true;
    return true;
  }

  SharedImageId ImportSharedTexture(uintptr_t nt_handle, int32_t pw,
                                    int32_t ph) override {
    assert(nt_handle != 0 && pw > 0 && ph > 0);
    if (fail_next_import) {
      fail_next_import = false;
      return 0;
    }
    const SharedImageId id = ++next_si_id;
    live_sis.insert(id);
    created_si_count++;
    return id;
  }

  void SubmitSharedImageFrame(SharedImageId si, const TextureFrameQuad& quad,
                              int32_t dip_w, int32_t dip_h,
                              FrameReleaseDoneCallback on_done) override {
    assert(live_sis.count(si) == 1);
    submit_count++;
    // Overwriting an uncommitted frame synchronously invokes release with empty token.
    if (has_pending_resource && pending_on_done) {
      auto prev_done = std::move(pending_on_done);
      TextureFrameQuad prev_quad = pending_quad;
      has_pending_resource = false;
      ReleaseInvarSlot(prev_quad);
      prev_done(/*gpu_confirmed_ok=*/false, /*is_lost=*/false);
    }
    pending_si = si;
    pending_quad = quad;
    pending_pattern = next_pattern_tag;
    pending_on_done = std::move(on_done);
    has_pending_resource = true;
    if (layer_dip_w != dip_w || layer_dip_h != dip_h) {
      layer_dip_w = dip_w;
      layer_dip_h = dip_h;
      layer_needs_display = true;
    }
  }

  void SchedulePaintFullCard(int32_t dip_w, int32_t dip_h) override {
    assert(dip_w > 0 && dip_h > 0);
    schedule_paint_count++;
    layer_needs_display = true;
  }

  // Matches M160 `LayerWithExternalTexture::ClearTexture`: synchronously releases
  // ONLY uncommitted pending resource; already-committed Viz resources stay in
  // `viz_held` until delivered asynchronously.
  void ClearLayerTexture() override {
    if (has_pending_resource && pending_on_done) {
      auto done = std::move(pending_on_done);
      TextureFrameQuad q = pending_quad;
      has_pending_resource = false;
      ReleaseInvarSlot(q);
      done(/*gpu_confirmed_ok=*/false, /*is_lost=*/false);
    }
  }

  void FlushDeadContextFences() override {
    auto flushed = std::move(pending_fences);
    pending_fences.clear();
    for (auto& f : flushed) {
      if (*f.finished) continue;
      *f.finished = true;
      ReleaseInvarSlot(f.quad);
      f.on_done(/*gpu_confirmed_ok=*/false, /*is_lost=*/true);
    }
  }

  void DestroySharedImage(SharedImageId si) override {
    const size_t erased = live_sis.erase(si);
    assert(erased == 1 && "double or unknown SharedImage destroy");
    destroyed_si_count++;
  }

  bool ReleaseInvarSlot(const TextureFrameQuad& quad) override {
    if (fail_release_count > 0) {
      fail_release_count--;
      return false;
    }
    released_quads.push_back(quad);
    if (quad.slot_idx >= 0 && quad.slot_idx < kTextureSlotCount) {
      const size_t idx = static_cast<size_t>(quad.slot_idx);
      if (slot_active_serial.at(idx) == quad.frame_serial) {
        slot_in_flight.at(idx) = false;
      }
    }
    return true;
  }

  void RequestInvarRedraw() override { redraw_requests++; }

  void ScheduleContextRecovery() override {
    scheduled_recoveries++;
    pending_recovery_task = true;
  }
};

void TestGate1StaticSizeAlternatingPatterns() {
  MockTextureEmbedBackend mock;
  auto ctrl = std::make_unique<TextureSurfaceController>(1, &mock);
  auto acct = ctrl->accounting();

  const std::array<std::string, 4> patterns = {"black", "white", "premul",
                                               "srgb_probe"};
  for (size_t i = 0; i < patterns.size(); ++i) {
    const int32_t slot = static_cast<int32_t>(i % 3);
    const uint64_t serial = static_cast<uint64_t>(i + 1);
    assert(ctrl->OnFrameReady(mock.ProduceInvarFrame(
        1, slot, 10 + slot, 360, 240, 240, 160, serial, patterns.at(i))));
    assert(mock.CommitToViz());
    mock.SignalAllGpuFences();
  }
  assert(mock.viz_frames.size() == 4);
  for (size_t i = 0; i < patterns.size(); ++i) {
    assert(mock.viz_frames.at(i).pattern == patterns.at(i));
  }
  assert(mock.created_si_count == 3);
  assert(mock.schedule_paint_count == 4);

  ctrl->Detach();
  ctrl.reset();
  // Deliver the final Viz-held frame asynchronously after Detach/dtor.
  mock.DeliverDeferredVizRelease(/*with_sync_token=*/true, /*is_lost=*/false);
  mock.SignalAllGpuFences();
  assert(mock.live_sis.empty());
  assert(acct->ready_frames == 4 && acct->returned_frames == 4);
  assert(acct->outstanding_releases == 0);
  std::cout << "[PASS] Gate1_StaticSizeAlternatingPatterns\n";
}

void TestGate2ResizeGenTurnover() {
  MockTextureEmbedBackend mock;
  auto ctrl = std::make_unique<TextureSurfaceController>(2, &mock);
  auto acct = ctrl->accounting();

  assert(ctrl->OnFrameReady(
      mock.ProduceInvarFrame(2, 0, 1, 360, 240, 240, 160, 1, "black")));
  assert(mock.CommitToViz());
  assert(ctrl->OnFrameReady(
      mock.ProduceInvarFrame(2, 1, 2, 360, 240, 240, 160, 2, "white")));
  assert(mock.CommitToViz());
  mock.SignalAllGpuFences();

  // Resize -> new generation (gen=11) destroys old slot 0 SI.
  assert(ctrl->OnFrameReady(
      mock.ProduceInvarFrame(2, 0, 11, 480, 320, 320, 213, 3, "premul")));
  assert(mock.CommitToViz());
  mock.SignalAllGpuFences();
  assert(mock.destroyed_si_count == 1);

  ctrl->Detach();
  ctrl.reset();
  mock.DeliverDeferredVizRelease(true, false);
  mock.SignalAllGpuFences();
  assert(mock.live_sis.empty());
  assert(mock.created_si_count == 3 && mock.destroyed_si_count == 3);
  assert(acct->ready_frames == 3 && acct->returned_frames == 3);
  std::cout << "[PASS] Gate2_ResizeGenTurnover\n";
}

void TestOverwriteUncommittedAndKeyedMutexFenceGating() {
  MockTextureEmbedBackend mock;
  TextureSurfaceController ctrl(3, &mock);
  auto acct = ctrl.accounting();

  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(3, 0, 1, 240, 160, 240, 160, 1, "black")));
  assert(mock.slot_in_flight.at(0));

  // Overwriting uncommitted frame 1 releases slot 0 immediately.
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(3, 1, 2, 240, 160, 240, 160, 2, "white")));
  assert(!mock.slot_in_flight.at(0));
  assert(mock.released_quads.size() == 1);
  assert(mock.released_quads.at(0) == (TextureFrameQuad{3, 0, 1, 1}));

  assert(mock.CommitToViz());
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(3, 2, 3, 240, 160, 240, 160, 3, "premul")));
  assert(mock.CommitToViz());
  // Frame 2 MUST stay in-flight until GPU fence signals.
  assert(mock.slot_in_flight.at(1));
  assert(mock.pending_fences.size() == 1);

  mock.SignalNextGpuFence();
  assert(!mock.slot_in_flight.at(1));

  ctrl.Detach();
  mock.DeliverDeferredVizRelease(true, false);
  mock.SignalAllGpuFences();
  assert(acct->ready_frames == 3 && acct->returned_frames == 3);
  std::cout << "[PASS] OverwriteUncommittedAndKeyedMutexFenceGating\n";
}

void TestGpuProcessCrashInFlightRecovery() {
  MockTextureEmbedBackend mock;
  TextureSurfaceController ctrl(4, &mock);
  auto acct = ctrl.accounting();

  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(4, 0, 1, 240, 160, 240, 160, 1, "black")));
  assert(mock.CommitToViz());
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(4, 1, 2, 240, 160, 240, 160, 2, "white")));
  assert(mock.CommitToViz());
  mock.SignalAllGpuFences();  // Frame 1 confirmed presented.
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(4, 2, 3, 240, 160, 240, 160, 3, "premul")));
  assert(mock.CommitToViz());
  assert(mock.pending_fences.size() == 1);

  mock.SimulateGpuProcessCrash(&ctrl);
  // Same-epoch is_lost + OnContextLost must deduplicate to 1 failure.
  assert(ctrl.consecutive_failures() == 1);
  assert(ctrl.state() == TextureSurfaceState::kNeedsRebind);
  assert(mock.pending_fences.empty());
  assert(!mock.slot_in_flight.at(1) && !mock.slot_in_flight.at(2));
  assert(mock.live_sis.empty());
  assert(acct->ready_frames == acct->returned_frames);

  // Recovery task reacquires context and requests redraw.
  assert(mock.pending_recovery_task);
  mock.pending_recovery_task = false;
  assert(ctrl.TryRecoverFromContextLoss(true));
  assert(mock.redraw_requests == 1);
  assert(ctrl.state() == TextureSurfaceState::kActive);

  ctrl.Detach();
  std::cout << "[PASS] GpuProcessCrashInFlightRecovery\n";
}

void TestFirstFrameImportFailureHaltsWithoutRetryLoop() {
  MockTextureEmbedBackend mock;
  TextureSurfaceController ctrl(5, &mock);
  auto acct = ctrl.accounting();

  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(5, 0, 1, 240, 160, 240, 160, 1, "black")));
  mock.SimulateGpuProcessCrash(&ctrl);
  assert(ctrl.state() == TextureSurfaceState::kHaltedBlank);
  assert(mock.scheduled_recoveries == 0);
  assert(acct->ready_frames == acct->returned_frames);

  const uint64_t imports_before = mock.created_si_count;
  assert(!ctrl.OnFrameReady(
      mock.ProduceInvarFrame(5, 0, 2, 240, 160, 240, 160, 2, "white")));
  assert(mock.created_si_count == imports_before);
  assert(acct->ready_frames == acct->returned_frames);
  ctrl.Detach();
  std::cout << "[PASS] FirstFrameImportFailureHaltsWithoutRetryLoop\n";
}

// P1 #1 regression: after historical presentation succeeds, repeated
// "reacquire + local OnFrameReady submit -> async GPU channel crash" MUST NOT
// reset failure count on local submit and MUST halt blank at 3 failures.
void TestAsyncImportFailureAfterPresentationHaltsWithoutLoop() {
  MockTextureEmbedBackend mock;
  TextureSurfaceController ctrl(6, &mock);
  auto acct = ctrl.accounting();

  // Establish 1 confirmed GPU presentation.
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(6, 0, 1, 240, 160, 240, 160, 1, "black")));
  assert(mock.CommitToViz());
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(6, 1, 2, 240, 160, 240, 160, 2, "white")));
  assert(mock.CommitToViz());
  mock.SignalAllGpuFences();  // ever_presented_ = true

  // 3 consecutive async GPU import failures interleaved with local submits.
  for (int round = 1; round <= kMaxConsecutiveContextLosses; ++round) {
    mock.SimulateGpuProcessCrash(&ctrl);
    assert(ctrl.consecutive_failures() == round);
    if (round < kMaxConsecutiveContextLosses) {
      assert(ctrl.state() == TextureSurfaceState::kNeedsRebind);
      assert(ctrl.TryRecoverFromContextLoss(false));
      // Local submit succeeds synchronously, but GPU has NOT confirmed yet.
      assert(ctrl.OnFrameReady(mock.ProduceInvarFrame(
          6, 0, static_cast<uint64_t>(10 + round), 240, 160, 240, 160,
          static_cast<uint64_t>(10 + round), "premul")));
      assert(ctrl.consecutive_failures() == round);
    } else {
      assert(ctrl.state() == TextureSurfaceState::kHaltedBlank);
    }
  }
  assert(acct->ready_frames == acct->returned_frames);
  ctrl.Detach();
  std::cout << "[PASS] AsyncImportFailureAfterPresentationHaltsWithoutLoop\n";
}

// P1 #1 static-surface regression: static probe (no timer / no external input)
// recovers autonomously after OnContextLost via scheduled rebind + redraw request.
void TestStaticSurfaceRecoversAfterContextLostWithoutExternalInput() {
  MockTextureEmbedBackend mock;
  TextureSurfaceController ctrl(7, &mock);

  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(7, 0, 1, 240, 160, 240, 160, 1, "black")));
  assert(mock.CommitToViz());
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(7, 1, 2, 240, 160, 240, 160, 2, "black")));
  assert(mock.CommitToViz());
  mock.SignalAllGpuFences();

  mock.SimulateGpuProcessCrash(&ctrl);
  assert(ctrl.state() == TextureSurfaceState::kNeedsRebind);
  assert(mock.pending_recovery_task);

  // Run scheduled UI recovery task -> must rebind and request Invar redraw.
  mock.pending_recovery_task = false;
  assert(ctrl.TryRecoverFromContextLoss(true));
  assert(mock.redraw_requests == 1);

  // Invar responds to redraw request with a fresh frame.
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(7, 0, 3, 240, 160, 240, 160, 3, "black")));
  assert(mock.CommitToViz());
  assert(mock.viz_frames.size() == 3);

  ctrl.Detach();
  mock.DeliverDeferredVizRelease(true, false);
  mock.SignalAllGpuFences();
  std::cout << "[PASS] StaticSurfaceRecoversAfterContextLostWithoutExternalInput\n";
}

// P1 #2 regression: rebind refuses zero/mismatched hardware LUID.
void TestRebindRejectsZeroOrMismatchedAdapterLuid() {
  MockTextureEmbedBackend mock;
  TextureSurfaceController ctrl(8, &mock);

  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(8, 0, 1, 240, 160, 240, 160, 1, "black")));
  assert(mock.CommitToViz());
  assert(ctrl.OnFrameReady(
      mock.ProduceInvarFrame(8, 1, 2, 240, 160, 240, 160, 2, "white")));
  assert(mock.CommitToViz());
  mock.SignalAllGpuFences();

  mock.hardware_luid_valid_and_matching = false;
  mock.SimulateGpuProcessCrash(&ctrl);
  assert(!ctrl.TryRecoverFromContextLoss(true));
  assert(mock.redraw_requests == 0);
  // Subsequent frame also rejected while adapter LUID does not match.
  assert(!ctrl.OnFrameReady(
      mock.ProduceInvarFrame(8, 0, 3, 240, 160, 240, 160, 3, "premul")));
  assert(ctrl.state() == TextureSurfaceState::kHaltedBlank);

  ctrl.Detach();
  std::cout << "[PASS] RebindRejectsZeroOrMismatchedAdapterLuid\n";
}

// P1 #3 regression: late async Viz release arriving AFTER Detach() and
// controller destruction still releases Invar slot and balances accounting.
void TestLateAsyncReleaseAfterDetachAndDestructionBalances() {
  MockTextureEmbedBackend mock;
  bool finalized_called = false;
  uint64_t final_ready = 0, final_returned = 0, final_outstanding = 99;

  std::shared_ptr<TextureAccounting> acct;
  {
    auto ctrl = std::make_unique<TextureSurfaceController>(9, &mock);
    acct = ctrl->accounting();
    acct->on_finalized = [&](const TextureAccounting& a) {
      finalized_called = true;
      final_ready = a.ready_frames;
      final_returned = a.returned_frames;
      final_outstanding = a.outstanding_releases;
    };

    assert(ctrl->OnFrameReady(
        mock.ProduceInvarFrame(9, 0, 1, 240, 160, 240, 160, 1, "srgb_probe")));
    assert(mock.CommitToViz());
    ctrl->Detach();
    // Viz still holds the committed frame: MUST NOT be finalized yet.
    assert(!finalized_called);
    assert(acct->outstanding_releases == 1);
    assert(acct->returned_frames == 0);
    assert(mock.slot_in_flight.at(0));
  }  // TextureSurfaceController destroyed here!

  // Now cc::TextureLayer's deferred release arrives on UI thread.
  mock.DeliverDeferredVizRelease(/*with_sync_token=*/true, /*is_lost=*/false);
  assert(!finalized_called);
  mock.SignalAllGpuFences();

  assert(finalized_called);
  assert(!mock.slot_in_flight.at(0));
  assert(final_ready == 1 && final_returned == 1 && final_outstanding == 0);
  assert(mock.live_sis.empty());
  std::cout << "[PASS] LateAsyncReleaseAfterDetachAndDestructionBalances\n";
}

void TestRetryQueueWhenOffThreadReleaseRingFull() {
  MockTextureEmbedBackend mock;
  TextureSurfaceController ctrl(10, &mock);
  auto acct = ctrl.accounting();

  mock.fail_release_count = 1;
  // Invalid handle triggers immediate ReleaseImmediateOrQueue -> queued.
  TextureFrameDesc bad{10, 0, 0, 1, 240, 160, 1, 240, 160};
  assert(!ctrl.OnFrameReady(bad));
  assert(ctrl.pending_retry_release_count() == 1);

  ctrl.RetryPendingReleases();
  assert(ctrl.pending_retry_release_count() == 0);
  assert(acct->ready_frames == 1 && acct->returned_frames == 1);
  ctrl.Detach();
  std::cout << "[PASS] RetryQueueWhenOffThreadReleaseRingFull\n";
}

}  // namespace

int main() {
  TestGate1StaticSizeAlternatingPatterns();
  TestGate2ResizeGenTurnover();
  TestOverwriteUncommittedAndKeyedMutexFenceGating();
  TestGpuProcessCrashInFlightRecovery();
  TestFirstFrameImportFailureHaltsWithoutRetryLoop();
  TestAsyncImportFailureAfterPresentationHaltsWithoutLoop();
  TestStaticSurfaceRecoversAfterContextLostWithoutExternalInput();
  TestRebindRejectsZeroOrMismatchedAdapterLuid();
  TestLateAsyncReleaseAfterDetachAndDestructionBalances();
  TestRetryQueueWhenOffThreadReleaseRingFull();
  std::cout << "ALL_WIN_TEXTURE_EMBED_TESTS_PASS\n";
  return 0;
}
