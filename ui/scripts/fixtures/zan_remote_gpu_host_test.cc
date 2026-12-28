// Compiled by remote_resize_test.py against the production RemoteHost methods.
void TestPeekReplacementBeforeCommit() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.watch = std::make_unique<RailPresentation>();
  s.Resize({40, 132});
  h.Rebind(s, 1, true);

  const Lease key{1, 1, 1, 1, 0};
  const auto ticket = s.watch->ticket();
  assert(s.flow.Push(key, true, 1, 0, ticket));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {13});
  assert(s.watch->begins == 1 && s.layer.pending == 13);

  h.Watch(1, base::RepeatingClosure{[] {}});
  assert(s.dirty && s.watch && s.watch->ticket() != ticket);
  int resource = 0;
  assert(!s.layer.PrepareTransferableResource(resource));
  assert(!resource && h.sent.back().action == Action::kRelease && !h.api.retired);

  h.Rebind(s, 1, true);
  h.Resolve(h.sent.back(), true, false, {});
  h.Rebind(s, 1, true);
  const Lease fresh{1, 2, 1, 1, 0};
  assert(s.flow.Push(fresh, true, 1, 0, s.watch->ticket()));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {14});
  assert(s.layer.PrepareTransferableResource(resource) && resource == 14);
  assert(!s.layer.PrepareTransferableResource(resource));

  // Once presented, resetting the rail issues a new ticket. Drop any
  // unsampled update that still belongs to the previous presentation.
  s.watch->requested = 0;
  const Lease update{1, 2, 2, 1, 1};
  assert(s.flow.Push(update, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {15});
  assert(s.layer.pending == 15);
  s.Resize({40, 140});
  h.Rebind(s, 1, true);
  assert(s.dirty && s.watch->ticket() == 11);
  assert(!s.layer.PrepareTransferableResource(resource));
}

void TestScanoutPressure() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);
  auto queue = [&](unsigned i) {
    assert(s.flow.Push({1, 1, i, 1, (i - 1) % 3}, i == 1, i, 0, 0));
    h.SubmitNext(s);
  };
  auto deliver = [&](int i) {
    auto draw = h.sent.back();
    assert(draw.action == Action::kDraw && int(draw.key.serial) == i);
    h.Resolve(draw, true, false, {i});
    int resource = 0;
    assert(s.layer.PrepareTransferableResource(resource) && resource == i);
    assert(h.api.retired == i && !s.NeedsBind());
  };
  for (unsigned i = 1; i <= 6; ++i) {
    queue(i);
    deliver(i);
  }
  for (unsigned i = 7; i <= 9; ++i)
    queue(i);
  assert(h.sent.size() == 6 && s.flow.ready() && !s.NeedsBind());

  // Return frame 4 before frame 1. Both and pending frame 7 use slot 0.
  s.layer.returns[3]({40}, false);
  const auto release = h.sent.back();
  assert(release.action == Action::kRelease && !release.retire_on_release);
  assert(s.flow.ready() && h.api.retired == 6);
  h.Resolve(release, true, false, {41});
  const auto resumed = h.sent.back();
  assert(resumed.buffer_id == release.buffer_id && s.flow.busy());
  assert(s.pool.FindInUse(resumed.buffer_id, resumed.key)->token.value == 41);
  h.Resolve(release, true, false, {99});
  assert(s.pool.FindInUse(resumed.buffer_id, resumed.key)->token.value == 41);
  deliver(7);
  for (unsigned i = 8; i <= 20; ++i) {
    if (i >= 10)
      queue(i);
    // Release oldest first, skipping the fourth frame returned above.
    const unsigned index = i < 11 ? i - 8 : i - 7;
    s.layer.returns[index]({50}, false);
    assert(h.sent.back().action == Action::kRelease);
    h.Resolve(h.sent.back(), true, false, {51});
    deliver(i);
  }
  assert(!s.flow.ready() && !s.flow.busy() && h.api.retired == 20);

  // A discarded draw never went through Viz and still owns its lease.
  queue(21);
  s.layer.returns[14]({60}, false);
  h.Resolve(h.sent.back(), true, false, {61});
  assert(h.sent.back().action == Action::kDraw);
  h.Resolve(h.sent.back(), true, false, {});
  assert(h.sent.back().action == Action::kRelease);
  assert(h.sent.back().retire_on_release && h.api.retired == 20);
  h.Resolve(h.sent.back(), true, false, {62});
  assert(h.api.retired == 21 && s.dirty);
}

void TestWakeSchedulesZeroDelay() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);

  // Wake() must schedule 0ms immediately, never 8ms.
  RemoteHost::Wake(&h);
  assert(h.timer_.IsRunning() && h.delay == 0);
  h.timer_.Fire();
  assert(h.ticks == 1 && !h.timer_.IsRunning());

  // Wake() must preempt an already-running delayed timer (e.g. VSync fallback).
  h.Schedule(RemoteHost::kVsyncFallbackMs);
  assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);
  RemoteHost::Wake(&h);
  assert(h.timer_.IsRunning() && h.delay == 0);
  h.timer_.Fire();
  assert(h.ticks == 2 && !h.timer_.IsRunning());

  // Watch() also schedules 0ms immediately.
  h.Watch(1, base::RepeatingClosure{[] {}});
  assert(h.timer_.IsRunning() && h.delay == 0);
}

void TestParallelVerifyBeforeDone() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);

  const Lease key{1, 1, 1, 1, 0};
  assert(s.flow.Push(key, true, 1, 0, 0));
  h.next_draw_unverified = true;
  h.SubmitNext(s);
  assert(h.sent.size() == 1 && h.sent.back().action == Action::kDraw);
  assert(h.pending_verifies.size() == 1);
  assert(s.draw_verify.active && !s.draw_verify.verified && !s.draw_verify.done);

  // Parallel VerifySyncToken finishes before GPU Done().
  auto [reply, unverified] = h.pending_verifies.back();
  h.pending_verifies.pop_back();
  assert(!unverified.verified_flush());
  h.OnSyncTokenVerified(reply, {77});
  assert(s.draw_verify.active && s.draw_verify.verified && !s.draw_verify.done);
  assert(s.layer.returns.empty() && s.layer.pending == 0 && h.api.retired == 0);

  // Done() now resolves synchronously with zero extra thread hops.
  h.HandleDone(reply, true, false);
  assert(!s.draw_verify.active && h.pending_verifies.empty());
  assert(s.layer.returns.size() == 1 && s.layer.pending == 77);
  assert(h.api.retired == 1 && !h.timer_.IsRunning());
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 77);
}

void TestDoneBeforeParallelVerifyAndStaleDiscard() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.ObserveVisibility();
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);

  // Case 1: Done(true, settling=true) arrives before VerifySyncToken completes.
  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.next_draw_unverified = true;
  h.SubmitNext(s);
  assert(h.pending_verifies.size() == 1);
  auto [r1, tok1] = h.pending_verifies.back();
  h.pending_verifies.pop_back();
  assert(!tok1.verified_flush());

  h.HandleDone(r1, true, true);
  assert(s.layer.returns.empty() && s.layer.pending == 0);
  assert(s.draw_verify.active && s.draw_verify.done && !s.draw_verify.verified);

  h.OnSyncTokenVerified(r1, {88});
  assert(!s.draw_verify.active && s.layer.returns.size() == 1);
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 88);
  assert(h.api.retired == 1 && h.api.invalidated == 1);
  assert(s.layer.compositor.anim_observer == &h);
  s.layer.compositor.Step();
  assert(!s.layer.compositor.anim_observer && !h.timer_.IsRunning());

  // Case 2: Done(true) arrives before verify, then surface hides before verify completes.
  // Must cleanly discard and release without leaking the lease or buffer.
  const Lease k2{1, 1, 2, 1, 1};
  assert(s.flow.Push(k2, true, 1, 0, 0));
  h.next_draw_unverified = true;
  h.SubmitNext(s);
  auto [r2, tok2] = h.pending_verifies.back();
  h.pending_verifies.pop_back();
  h.HandleDone(r2, true, false);
  assert(s.draw_verify.done && s.layer.returns.size() == 1);
  s.layer.compositor.visible = false;
  h.OnSyncTokenVerified(r2, {89});
  assert(!s.draw_verify.active && s.layer.returns.size() == 1);
  assert(h.sent.back().action == Action::kRelease && h.sent.back().retire_on_release);
  h.Resolve(h.sent.back(), true, false, {90});
  assert(h.api.retired == 2);

  // Case 3: Done(true) arrives before verify, then epoch changes (Lost) before verify returns.
  s.layer.compositor.visible = true;
  h.Rebind(s, 1, true);
  h.Resolve(h.sent.back(), true, false, {});
  h.Rebind(s, 1, true);
  const Lease k3{1, 2, 1, 1, 0};
  assert(s.flow.Push(k3, true, 1, 0, 0));
  h.next_draw_unverified = true;
  h.SubmitNext(s);
  auto [r3, tok3] = h.pending_verifies.back();
  h.pending_verifies.pop_back();
  h.HandleDone(r3, true, false);
  ++h.epoch_;
  const auto returns_before = s.layer.returns.size();
  const auto sent_before = h.sent.size();
  h.OnSyncTokenVerified(r3, {91});
  assert(s.layer.returns.size() == returns_before && h.sent.size() == sent_before);

  // Case 4: Done(false) arrives before verify -> resolves failure immediately, late verify ignored.
  RemoteHost h2;
  auto& s2 = h2.surfaces_[1];
  s2.visible = true;
  s2.Resize({240, 840});
  h2.Rebind(s2, 1, true);
  const Lease k4{1, 1, 1, 1, 0};
  assert(s2.flow.Push(k4, true, 1, 0, 0));
  h2.next_draw_unverified = true;
  h2.SubmitNext(s2);
  auto [r4, tok4] = h2.pending_verifies.back();
  h2.pending_verifies.pop_back();
  h2.HandleDone(r4, false, false);
  assert(!s2.draw_verify.active && s2.dirty && h2.api.retired == 1);
  assert(h2.timer_.IsRunning() && h2.delay == 100);
  h2.OnSyncTokenVerified(r4, {92});
  assert(s2.layer.returns.empty() && h2.api.retired == 1);
}

void TestVsyncPacingIdleDetachAndFailOpen() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.ObserveVisibility();
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);
  // Simulate iv_remote_invalidate synchronously invoking Wake().
  h.api.on_invalidate = [&](int) { RemoteHost::Wake(&h); };

  // Settling draw aligns to CompositorAnimationObserver + arms fail-open fallback,
  // and suppresses synchronous Wake(0) from api_->invalidate().
  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, true, {101});
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 101);
  assert(h.api.invalidated == 1);
  assert(s.layer.compositor.anim_observer == &h);
  assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);

  // VSync OnAnimationStep detaches observer, cancels fallback timer, and ticks.
  s.layer.compositor.Step();
  assert(h.ticks == 1 && !s.layer.compositor.anim_observer && !h.timer_.IsRunning());

  // Non-settling (idle) frame leaves observer detached and timer stopped (0% idle CPU).
  const Lease k2{1, 1, 2, 1, 1};
  assert(s.flow.Push(k2, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {102});
  assert(s.layer.PrepareTransferableResource(resource) && resource == 102);
  assert(!s.layer.compositor.anim_observer && !h.timer_.IsRunning());

  // Fail-open: stalled compositor never fires OnAnimationStep -> fallback timer ticks
  // and detaches the observer without deadlocking.
  const Lease k3{1, 1, 3, 1, 2};
  assert(s.flow.Push(k3, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, true, {103});
  assert(s.layer.PrepareTransferableResource(resource) && resource == 103);
  assert(s.layer.compositor.anim_observer == &h && h.timer_.IsRunning());
  h.timer_.Fire();
  assert(h.ticks == 2 && !s.layer.compositor.anim_observer && !h.timer_.IsRunning());

  // Compositor shutdown while observing detaches cleanly and schedules 0ms.
  const Lease k4{1, 1, 4, 1, 0};
  assert(s.flow.Push(k4, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, true, {104});
  assert(s.layer.PrepareTransferableResource(resource) && resource == 104);
  assert(s.layer.compositor.anim_observer == &h);
  s.layer.compositor.ShutdownAnimation();
  assert(!s.layer.compositor.anim_observer && h.timer_.IsRunning() && h.delay == 0);
}

void TestBusyKeypressWakeDoesNotFreeze() {
  RemoteHost h;
  assert(!h.check_active_duration);
  auto& s = h.surfaces_[1];
  s.ObserveVisibility();
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);

  // Frame 1 is in flight on GPU (s.flow.busy() == true).
  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.SubmitNext(s);
  assert(s.flow.busy());

  // External keypress arrives while GPU is busy: Wake() sets wake_pending_ + wake_immediate_ and schedules 0ms.
  RemoteHost::Wake(&h);
  assert(h.wake_pending_ && h.wake_immediate_ && h.timer_.IsRunning() && h.delay == 0);

  // Tick() runs at 0ms, sees s.flow.busy() -> can_tick == false -> returns WITHOUT
  // calling api_->tick() and WITHOUT clearing wake_pending_ / wake_immediate_.
  h.timer_.Fire();
  assert(h.ticks == 1 && h.api.ticked == 0 && h.wake_pending_ && h.wake_immediate_ &&
         !h.timer_.IsRunning());

  // Frame 1 finishes in Resolve(). Even though api_->retire() does NOT re-call Wake()
  // (because Invar's scheduled flag is still YES), Resolve() sees wake_pending_ + wake_immediate_
  // and immediately schedules 0ms instead of freezing!
  h.Resolve(h.sent.back(), true, false, {201});
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 201);
  assert(h.timer_.IsRunning() && h.delay == 0 && !s.layer.compositor.anim_observer);

  // Next 0ms Tick() now runs api_->tick() and clears wake_pending_ / wake_immediate_.
  h.timer_.Fire();
  assert(h.ticks == 2 && h.api.ticked == 1 && !h.wake_pending_ && !h.wake_immediate_);
}

void TestContinuousPionAnimationVsyncNoFreeze() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.ObserveVisibility();
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);

  // Tick 1: Pion continuous animation calls Wake() synchronously inside api_->tick()
  // (in_tick_ == true) and submits frame 1 (settling = false).
  // Tick 2: animation finishes (no Wake()), submits frame 2 (settling = false).
  h.api.on_tick = [&] {
    if (h.api.ticked == 1) {
      RemoteHost::Wake(&h);
      assert(h.wake_pending_ && !h.wake_immediate_ && !h.timer_.IsRunning());
      const Lease k1{1, 1, 1, 1, 0};
      assert(s.flow.Push(k1, true, 1, 0, 0));
      h.SubmitNext(s);
    } else if (h.api.ticked == 2) {
      const Lease k2{1, 1, 2, 1, 1};
      assert(s.flow.Push(k2, true, 1, 0, 0));
      h.SubmitNext(s);
    }
  };

  RemoteHost::Wake(&h);
  assert(h.timer_.IsRunning() && h.delay == 0);
  h.timer_.Fire();
  assert(h.api.ticked == 1 && s.flow.busy() && h.wake_pending_ && !h.wake_immediate_);
  assert(!s.layer.compositor.anim_observer && !h.timer_.IsRunning());

  // Frame 1 Resolve(settling=false) must attach CompositorAnimationObserver (VSync-aligned,
  // neither 0ms spin nor frozen!).
  h.Resolve(h.sent.back(), true, false, {301});
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 301);
  assert(s.layer.compositor.anim_observer == &h);
  assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);

  // VSync OnAnimationStep fires -> drives Tick 2, submits frame 2, animation stops.
  s.layer.compositor.Step();
  assert(h.api.ticked == 2 && s.flow.busy() && !h.wake_pending_ && !h.wake_immediate_);
  assert(!s.layer.compositor.anim_observer && !h.timer_.IsRunning());

  // Frame 2 Resolve(settling=false) leaves observer detached and timer stopped (0% idle CPU).
  h.Resolve(h.sent.back(), true, false, {302});
  assert(s.layer.PrepareTransferableResource(resource) && resource == 302);
  assert(!s.layer.compositor.anim_observer && !h.timer_.IsRunning());

  // If api_->tick() requests another frame via Wake() without submitting a packet (!any_busy),
  // Tick() itself attaches VSync immediately so it never freezes.
  h.api.on_tick = [&] { RemoteHost::Wake(&h); };
  RemoteHost::Wake(&h);
  h.timer_.Fire();
  assert(h.api.ticked == 3 && !s.flow.busy() && h.wake_pending_ && !h.wake_immediate_);
  assert(s.layer.compositor.anim_observer == &h);
  assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);

  // Subsequent VSync steps under Chromium's ObserverListPolicy::ALL must run at
  // most one tick per BeginMainFrame without remove+re-add self-reentrancy, and
  // cleanly detach once Wake() stops.
  int remaining_wakes = 2;
  h.api.on_tick = [&] {
    if (remaining_wakes-- > 0) RemoteHost::Wake(&h);
  };
  const uint64_t gen_before = s.layer.compositor.anim_gen;
  s.layer.compositor.Step();
  assert(h.api.ticked == 4 && s.layer.compositor.anim_observer == &h);
  assert(s.layer.compositor.anim_gen == gen_before);
  assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);

  s.layer.compositor.Step();
  assert(h.api.ticked == 5 && s.layer.compositor.anim_observer == &h);
  assert(s.layer.compositor.anim_gen == gen_before);
  assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);

  s.layer.compositor.Step();
  assert(h.api.ticked == 6 && !s.layer.compositor.anim_observer && !h.timer_.IsRunning());
}

void TestParkPreservesBindingAndPoolOnReopen() {
  RemoteHost h;
  views::NativeViewHost host;
  host.size_ = {900, 600};

  // Initial mount and first frame.
  h.Sync(1, &host, 0);
  auto& s = h.surfaces_[1];
  assert(s.layer.parent() == host.layer() && !s.parked);
  h.timer_.Fire();
  assert(!s.NeedsBind() && h.api.resized == 1 && h.api.ticked == 1);

  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.SubmitNext(s);
  assert(h.sent.back().action == Action::kDraw);
  h.Resolve(h.sent.back(), true, false, {401});
  assert(s.layer.pending == 401 && h.created_buffers == 1);

  // Park(1) while idle (no pending packets): clears texture, preserves binding/pool/target.
  const int clears_before_park = s.layer.clears;
  const size_t sent_before_park = h.sent.size();
  h.Park(1);
  assert(s.parked && !s.visible && !s.Showing() && !s.NeedsBind());
  assert(s.layer.parent() == host.layer() && s.layer.pending == 0 &&
         s.layer.clears == clears_before_park + 1);
  assert(s.target == gfx::Rect({900, 600}) && s.binding.generation == 1 && s.binding.serial == 1);
  // Clearing the pending texture returned the buffer via kRelease (zero kUnbind).
  assert(h.sent.size() == sent_before_park + 1 && h.sent.back().action == Action::kRelease);
  h.Resolve(h.sent.back(), true, false, {402});
  assert(!s.dirty && !s.unbinding);

  // Compositor hides while parked: must NOT mark dirty or trigger kUnbind.
  s.layer.compositor.Show(false);
  assert(!s.dirty && !s.Showing());
  const int ticked_while_hidden = h.api.ticked;
  h.Tick();
  assert(h.api.ticked == ticked_while_hidden && !s.dirty && !s.unbinding);
  assert(h.sent.back().action == Action::kRelease);

  // Reopen (Show): SyncBounds calls Sync before widget_->ShowInactive() makes compositor visible.
  const int invalidates_before = h.api.invalidated;
  h.Sync(1, &host, 0);
  assert(!s.parked && !s.dirty && !s.NeedsBind());
  assert(h.api.invalidated == invalidates_before + 1);
  assert(h.timer_.IsRunning() && h.delay == 0);
  s.layer.compositor.Show(true);
  assert(!s.dirty && s.Showing());

  // Single Tick() reuses the existing generation and buffer pool with zero kUnbind / resize.
  h.api.on_tick = [&] {
    const Lease k2{1, 1, 2, 1, 1};
    assert(s.flow.Push(k2, false, 1, 0, 0));
    h.SubmitNext(s);
  };
  h.timer_.Fire();
  assert(h.api.ticked == ticked_while_hidden + 1);
  assert(h.api.resized == 1 && h.api.resized_regions == 0);
  assert(!s.dirty && !s.unbinding && s.binding.generation == 1 && s.binding.serial == 2);
  assert(h.sent.back().action == Action::kDraw);
  assert(h.created_buffers == 1);
  h.Resolve(h.sent.back(), true, false, {403});
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 403);

  // If a pending packet is queued when Park() runs, it is retired and marks dirty so
  // no serial gap can reach the GPU decoder on reopen.
  const Lease k3{1, 1, 3, 1, 2};
  assert(s.flow.Push(k3, false, 1, 0, 0));
  const int retired_before = h.api.retired;
  h.Park(1);
  assert(s.parked && !s.flow.has_pending() && h.api.retired == retired_before + 1 && s.dirty);
}

void TestParkInFlightDrawReleasesWithoutDirty() {
  RemoteHost h;
  views::NativeViewHost host;
  host.size_ = {900, 600};
  h.Sync(1, &host, 0);
  auto& s = h.surfaces_[1];
  h.timer_.Fire();

  // Start an in-flight kDraw, then Park(1) before GPU Done arrives.
  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.SubmitNext(s);
  const auto draw = h.sent.back();
  assert(draw.action == Action::kDraw && s.flow.busy());

  h.Park(1);
  assert(s.parked && !s.dirty && !s.Showing());

  // In-flight kDraw completes while parked: must kRelease (retire_on_release=true),
  // never install the texture, and keep !s.dirty.
  const size_t returns_before = s.layer.returns.size();
  h.Resolve(draw, true, false, {501});
  assert(s.layer.returns.size() == returns_before && s.layer.pending == 0);
  assert(!s.dirty && !s.NeedsBind());
  assert(h.sent.back().action == Action::kRelease && h.sent.back().retire_on_release);

  // Release completes: buffer is returned to pool, lease retired, still !s.dirty.
  h.Resolve(h.sent.back(), true, false, {502});
  assert(!s.dirty && h.api.retired == 1);

  // Reopen reuses the exact same generation and buffer with zero rebind.
  h.Sync(1, &host, 0);
  assert(!s.parked && !s.NeedsBind() && h.api.resized == 1);
  h.api.on_tick = [&] {
    const Lease k2{1, 1, 2, 1, 1};
    assert(s.flow.Push(k2, true, 1, 0, 0));
    h.SubmitNext(s);
  };
  h.timer_.Fire();
  assert(h.sent.back().action == Action::kDraw && h.created_buffers == 1);
  assert(h.api.resized == 1 && h.api.resized_regions == 0);
}

void TestParkThenDestroyUnbindsAndErases() {
  RemoteHost h;
  views::NativeViewHost host;
  host.size_ = {900, 600};
  h.Sync(1, &host, 0);
  auto& s = h.surfaces_[1];
  h.timer_.Fire();

  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {601});
  assert(s.binding.serial == 1);

  // Park(1) keeps binding warm.
  h.Park(1);
  assert(s.parked && !s.dirty && h.surfaces_.count(1) == 1);
  // Complete kRelease triggered by ClearTexture().
  assert(h.sent.back().action == Action::kRelease);
  h.Resolve(h.sent.back(), true, false, {602});

  // DestroyWidget / ReleaseHiddenInvarOverlay calls Sync(1, nullptr, 0).
  h.Sync(1, nullptr, 0);
  assert(!s.parked && s.dirty && !s.layer.parent() && h.timer_.IsRunning());
  h.timer_.Fire();
  assert(h.sent.back().action == Action::kUnbind && s.unbinding);
  assert(h.surfaces_.count(1) == 1);

  // Resolve kUnbind clears pool & binding, next Tick erases surface entry.
  h.Resolve(h.sent.back(), true, false, {});
  assert(!s.unbinding && s.binding.serial == 0 && h.timer_.IsRunning());
  h.timer_.Fire();
  assert(h.surfaces_.count(1) == 0);
}

void TestParkTargetChangedOnReopenRebindsCleanly() {
  RemoteHost h;
  views::NativeViewHost host;
  host.size_ = {1200, 800};
  h.Sync(1, &host, 0);
  auto& s = h.surfaces_[1];
  h.timer_.Fire();

  // First open: Cmd+T card at initial region.
  const gfx::Rect cmd_t_rect(300, 120, 600, 360);
  s.target = cmd_t_rect;
  s.dirty = true;
  h.Tick();
  assert(h.api.resized_regions == 1 && !s.NeedsBind());
  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {701});
  assert(s.layer.bounds == cmd_t_rect);

  // Park(1) preserves target rect and binding.
  h.Park(1);
  assert(s.parked && s.target == cmd_t_rect && !s.dirty);
  assert(h.sent.back().action == Action::kRelease);
  h.Resolve(h.sent.back(), true, false, {702});

  // Reopen with a different overlay (e.g. Cmd+, Settings) whose first packet reports a new target.
  h.Sync(1, &host, 0);
  assert(!s.parked && !s.NeedsBind());
  const gfx::Rect settings_rect(180, 60, 840, 640);
  h.api.on_tick = [&] {
    // Mirror Packet() detecting target != s.target on the first frame after reopen.
    if (s.target != settings_rect) {
      s.target = settings_rect;
      s.dirty = true;
      h.Schedule(0);
      return;
    }
    const Lease k2{1, 2, 1, 1, 0};
    assert(s.flow.Push(k2, true, 1, 0, 0));
    h.SubmitNext(s);
  };
  h.timer_.Fire();
  assert(s.dirty && s.target == settings_rect && h.timer_.IsRunning());

  // Next Tick unbinds old generation, then rebinds with resize_region for the new target.
  h.timer_.Fire();
  assert(h.sent.back().action == Action::kUnbind && s.unbinding);
  h.Resolve(h.sent.back(), true, false, {});
  h.timer_.Fire();
  assert(h.api.resized_regions == 2 && !s.NeedsBind());
  assert(h.api.last_region.x == 180 && h.api.last_region.y == 60 &&
         h.api.last_region.width == 840 && h.api.last_region.height == 640);
  assert(h.sent.back().action == Action::kDraw);
  h.Resolve(h.sent.back(), true, false, {703});
  assert(s.layer.bounds == settings_rect);
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 703);
}

void TestParkMultiSurfaceSidebarTickNoDesync() {
  // 1. Verify RemoteFlow::Push allows full=true with serial > last_.serial on the same
  // generation, while rejecting non-contiguous delta (full=false) frames.
  {
    RemoteFlow<base::ReadOnlySharedMemoryRegion> flow;
    assert(flow.Push({1, 1, 1, 2, 0}, true, 1, 0, 0));
    auto& f1 = flow.Start();
    assert(flow.Finish(f1.key));
    assert(!flow.Push({1, 1, 4, 2, 1}, false, 1, 0, 0));
    assert(!flow.Push({1, 1, 1, 2, 1}, true, 1, 0, 0));
    assert(flow.Push({1, 1, 4, 2, 1}, true, 1, 0, 0));
    auto& f4 = flow.Start();
    assert(f4.key.serial == 4 && flow.Finish(f4.key));
  }

  // 2. Multi-surface scenario: surface 1 (sidebar) stays visible while surface 2 (overlay)
  // is parked. Sidebar Tick() causes Invar to emit skipped packets for parked surface 2.
  RemoteHost h;
  views::NativeViewHost sidebar_host;
  sidebar_host.size_ = {240, 800};
  views::NativeViewHost overlay_host;
  overlay_host.size_ = {900, 600};

  h.Sync(1, &sidebar_host, 0);
  h.Sync(2, &overlay_host, 0);
  auto& s1 = h.surfaces_[1];
  auto& s2 = h.surfaces_[2];
  h.timer_.Fire();
  assert(!s1.NeedsBind() && !s2.NeedsBind());

  // Render first frame on overlay (surface 2) so binding & pool are warm.
  NSData payload{64};
  assert(RemoteHost::Packet(&h, {1, 1, 1, 2, 0}, &payload, 3) == 1);
  assert(h.sent.back().action == Action::kDraw && h.sent.back().key.surface == 2);
  h.Resolve(h.sent.back(), true, false, {801});
  const int buffers_after_first_draw = h.created_buffers;
  assert(buffers_after_first_draw == 1 && s2.binding.serial == 1);

  // Park overlay (surface 2); complete kRelease from ClearTexture().
  h.Park(2);
  assert(s2.parked && !s2.dirty && !s2.Showing() && s1.Showing());
  assert(h.sent.back().action == Action::kRelease && h.sent.back().key.surface == 2);
  h.Resolve(h.sent.back(), true, false, {802});
  s2.layer.compositor.Show(false);
  assert(!s2.dirty);

  // Sidebar Tick() runs api_->tick(), during which Invar emits 2 packets (serial=2, serial=3)
  // for parked surface 2.
  h.api.retire_log.clear();
  const size_t sent_before_sidebar_tick = h.sent.size();
  h.api.on_tick = [&] {
    assert(RemoteHost::Packet(&h, {1, 1, 2, 2, 1}, &payload, 1) == 1);
    assert(RemoteHost::Packet(&h, {1, 1, 3, 2, 2}, &payload, 1) == 1);
  };
  h.Tick();

  // serial=2 must be retired with canceled=0 (IV_RELEASED, no wakeup);
  // serial=3 stays stashed in parked_cancel; zero IV_CANCELED, zero dirty, zero kUnbind.
  assert(h.api.retire_log.size() == 1);
  assert(h.api.retire_log[0].first.surface == 2 &&
         h.api.retire_log[0].first.serial == 2 &&
         h.api.retire_log[0].second == 0);
  assert(s2.parked_cancel.has_value() && s2.parked_cancel->serial == 3);
  assert(!s2.dirty && !s2.unbinding && h.sent.size() == sent_before_sidebar_tick);

  // Unpark overlay (surface 2): Sync() must retire serial=3 with canceled=1 (IV_CANCELED)
  // instead of invalidate(), triggering Invar's same-generation full-frame replay.
  const int invalidates_before = h.api.invalidated;
  h.api.retire_log.clear();
  h.Sync(2, &overlay_host, 0);
  assert(!s2.parked && !s2.dirty && !s2.parked_cancel.has_value());
  assert(h.api.invalidated == invalidates_before);
  assert(h.api.retire_log.size() == 1);
  assert(h.api.retire_log[0].first.surface == 2 &&
         h.api.retire_log[0].first.serial == 3 &&
         h.api.retire_log[0].second == 1);
  s2.layer.compositor.Show(true);
  assert(!s2.dirty && s2.Showing());

  // Next Tick() receives Invar's full frame (flags=3, serial=4) on the same generation:
  // RemoteFlow::Push and SubmitNext accept it directly with zero rebind and zero new buffers.
  const int resizes_before = h.api.resized;
  const int region_resizes_before = h.api.resized_regions;
  h.api.on_tick = [&] {
    assert(RemoteHost::Packet(&h, {1, 1, 4, 2, 0}, &payload, 3) == 1);
  };
  h.timer_.Fire();
  assert(!s2.dirty && !s2.unbinding);
  assert(h.api.resized == resizes_before && h.api.resized_regions == region_resizes_before);
  assert(h.sent.back().action == Action::kDraw && h.sent.back().key.surface == 2 &&
         h.sent.back().key.generation == 1 && h.sent.back().key.serial == 4);
  assert(h.created_buffers == buffers_after_first_draw);
  h.Resolve(h.sent.back(), true, false, {803});
  int resource = 0;
  assert(s2.layer.PrepareTransferableResource(resource) && resource == 803);

  // 3. Park(2) with a stashed parked_cancel followed by Sync(2, nullptr, 0) destroy:
  // must retire the stashed lease with canceled=0 (no wakeup) and cleanly unbind/erase.
  h.Park(2);
  s2.layer.returns.back()({804}, false);
  assert(h.sent.back().action == Action::kRelease);
  h.Resolve(h.sent.back(), true, false, {805});
  h.api.on_tick = [&] {
    assert(RemoteHost::Packet(&h, {1, 1, 5, 2, 1}, &payload, 1) == 1);
  };
  h.Tick();
  assert(s2.parked_cancel.has_value() && s2.parked_cancel->serial == 5);

  h.api.retire_log.clear();
  h.api.on_tick = {};
  h.Sync(2, nullptr, 0);
  assert(!s2.parked && !s2.parked_cancel.has_value() && s2.dirty);
  assert(h.api.retire_log.size() == 1);
  assert(h.api.retire_log[0].first.surface == 2 &&
         h.api.retire_log[0].first.serial == 5 &&
         h.api.retire_log[0].second == 0);
  h.timer_.Fire();
  assert(h.sent.back().action == Action::kUnbind && h.sent.back().key.surface == 2);
  h.Resolve(h.sent.back(), true, false, {});
  h.timer_.Fire();
  assert(h.surfaces_.count(2) == 0 && h.surfaces_.count(1) == 1);
}

void TestSettleWakeDoesNotStallAllSurfaces() {
  // Regression test for P1 wake-loss deadlock:
  // When pacing_settling_ is true during HandleDone(settling=true), Invar emits
  // its single sink.wake (scheduled_external=true). Dropping that wake without
  // arming vsync_wake_ leaves the host idle while Invar stays latched off once
  // all in-flight draws across multiple surfaces finish with settling=false.
  struct InvarModel {
    RemoteHost& h;
    bool ticking = false;
    bool scheduled_external = false;
    bool scheduled_in_tick = false;
    std::map<int, bool> pending;
    std::map<int, uint64_t> serial;
    int wakes_sent = 0;
    int frames = 0;
    NSData payload{64};
    explicit InvarModel(RemoteHost& host) : h(host) {
      h.api.on_invalidate = [this](int id) { Schedule(id); };
      h.api.on_tick = [this] { Tick(); };
    }
    void Schedule(int id) {
      pending[id] = true;
      bool& flag = ticking ? scheduled_in_tick : scheduled_external;
      if (!flag) {
        flag = true;
        ++wakes_sent;
        RemoteHost::Wake(&h);
      }
    }
    void Tick() {
      ticking = true;
      scheduled_in_tick = scheduled_external = false;
      for (auto& [id, want] : pending) {
        if (!want) continue;
        want = false;
        const uint64_t n = ++serial[id];
        const Lease key{1, 1, n, unsigned(id), unsigned((n - 1) % 3)};
        assert(RemoteHost::Packet(&h, key, &payload, n == 1 ? 3 : 1) == 1);
        ++frames;
      }
      ticking = false;
    }
  };

  auto last_draw = [](RemoteHost& h, unsigned surface) -> Reply {
    for (auto it = h.sent.rbegin(); it != h.sent.rend(); ++it) {
      if (it->action == Action::kDraw && it->key.surface == surface)
        return *it;
    }
    assert(false);
    return {};
  };

  RemoteHost h;
  views::NativeViewHost sidebar_host;
  views::NativeViewHost overlay_host;
  sidebar_host.size_ = {240, 800};
  overlay_host.size_ = {900, 600};
  h.Sync(1, &sidebar_host, 0);  // B = sidebar
  h.Sync(2, &overlay_host, 0);  // A = overlay
  auto& B = h.surfaces_[1];
  auto& A = h.surfaces_[2];
  h.timer_.Fire();
  assert(!A.NeedsBind() && !B.NeedsBind());
  InvarModel iv(h);
  int res = 0;
  auto pump = [&] {
    if (A.layer.compositor.anim_observer) {
      A.layer.compositor.Step();
      return true;
    }
    if (B.layer.compositor.anim_observer) {
      B.layer.compositor.Step();
      return true;
    }
    if (h.timer_.IsRunning()) {
      h.timer_.Fire();
      return true;
    }
    return false;
  };

  // 1. Overlay keystroke -> A1 in flight.
  iv.Schedule(2);
  h.timer_.Fire();
  assert(A.flow.busy() && iv.frames == 1 && !iv.scheduled_external);
  const Reply a1 = last_draw(h, 2);

  // 2. Concurrent invalidations hit overlay + sidebar -> A2 queued, B1 in flight.
  iv.Schedule(2);
  iv.Schedule(1);
  h.timer_.Fire();
  assert(A.flow.busy() && A.flow.has_pending() && B.flow.busy());
  assert(!h.wake_pending_ && !h.wake_immediate_ && !iv.scheduled_external);
  const Reply b1 = last_draw(h, 1);

  // 3. A1 finishes with settling=true -> HandleDone sets pacing_settling_ and
  // calls invalidate(2), which triggers Invar's single sink.wake.
  const int wakes_before = iv.wakes_sent;
  h.Resolve(a1, true, true, {901});
  assert(A.layer.PrepareTransferableResource(res) && res == 901);
  assert(iv.wakes_sent == wakes_before + 1 && iv.scheduled_external && iv.pending[2]);
  assert(A.flow.busy());
  const Reply a2 = last_draw(h, 2);
  assert(a2.key.serial == 2);

  // 4. VSync fires while A2 + B1 are both still in flight.
  const int api_ticks = h.api.ticked;
  assert(pump());
  assert(h.api.ticked == api_ticks);

  // 5. Both draws finish with settling=false: preserved vsync_wake_ must drain
  // Invar's pending tick instead of leaving scheduled_external permanently latched.
  h.Resolve(a2, true, false, {902});
  assert(A.layer.PrepareTransferableResource(res) && res == 902);
  h.Resolve(b1, true, false, {903});
  assert(B.layer.PrepareTransferableResource(res) && res == 903);
  int pumps = 0;
  while (h.api.ticked == api_ticks && pumps < 8 && pump())
    ++pumps;

  assert(h.api.ticked > api_ticks);
  assert(!iv.scheduled_external);
  assert(!iv.pending[2]);
}

void TestStalePreHideFrameDiscardedAfterQuickReopen() {
  // Regression test for P2-1 + P2-6:
  // When an overlay is parked while a pre-hide draw is still in flight and
  // quickly reopened in production Show() order (SyncBounds -> Sync, then
  // Prepare, then ShowInactive -> Sync), the pre-hide frame must NEVER be
  // installed into the layer or release the show lock; its buffer/slot must be
  // released cleanly and the post-reopen frame installed instead.
  RemoteHost h;
  views::NativeViewHost host;
  host.size_ = {900, 600};
  h.Sync(2, &host, 0);
  auto& s = h.surfaces_[2];
  h.timer_.Fire();
  assert(!s.NeedsBind() && h.api.resized == 1);

  NSData payload{64};
  assert(RemoteHost::Packet(&h, {1, 1, 1, 2, 0}, &payload, 3) == 1);
  h.Resolve(h.sent.back(), true, false, {1});
  int res = 0;
  assert(s.layer.PrepareTransferableResource(res) && res == 1);
  assert(h.api.retired == 1);

  // Frame 2 (pre-hide content) is in flight when the overlay is parked/hidden.
  assert(RemoteHost::Packet(&h, {1, 1, 2, 2, 1}, &payload, 1) == 1);
  const Reply stale = h.sent.back();
  assert(stale.action == Action::kDraw && stale.key.serial == 2 && s.flow.busy());
  h.Park(2);
  host.layer_.SetVisible(false);
  s.layer.compositor.visible = false;
  assert(s.parked && s.parked_serial == 2 && s.layer.pending == 0);

  // Quick reopen before frame 2 resolves, following production Show() order:
  // SyncBounds() -> Sync(), then Prepare(), then ShowInactive() -> Sync().
  h.Sync(2, &host, 0);
  assert(!s.parked && !s.NeedsBind());
  h.Prepare(2, &host, 0);
  assert(!s.parked && s.preparing && s.show_lock &&
         s.layer.compositor.active_locks == 1 && s.flow.busy());
  host.layer_.SetVisible(true);
  s.layer.compositor.Show(true);
  h.Sync(2, &host, 0);
  assert(!s.dirty && !s.NeedsBind());

  // Pre-hide frame 2 resolves: must NOT be installed, must NOT release show_lock,
  // must release buffer with retire_on_release=true, keep !dirty, and schedule 0ms.
  const int retired_before_stale = h.api.retired;
  h.Resolve(stale, true, false, {2});
  assert(!s.layer.PrepareTransferableResource(res));
  assert(s.layer.pending == 0);
  assert(s.preparing && s.show_lock && s.layer.compositor.active_locks == 1);
  assert(!s.dirty && !s.NeedsBind() && !s.flow.busy());
  const Reply release_stale = h.sent.back();
  assert(release_stale.action == Action::kRelease &&
         release_stale.retire_on_release && release_stale.key.serial == 2);
  assert(h.timer_.IsRunning() && h.delay == 0);

  // Complete kRelease for stale frame 2: slot/lease is retired with zero leak.
  h.Resolve(release_stale, true, false, {20});
  assert(h.api.retired == retired_before_stale + 1);

  // Next 0ms Tick produces the fresh post-reopen frame (serial=3 > parked_serial=2).
  h.api.on_tick = [&] {
    assert(RemoteHost::Packet(&h, {1, 1, 3, 2, 2}, &payload, 1) == 1);
  };
  h.timer_.Fire();
  assert(h.api.resized == 1 && !s.dirty && !s.NeedsBind());
  const Reply fresh = h.sent.back();
  assert(fresh.action == Action::kDraw && fresh.key.serial == 3);

  // Fresh post-reopen frame resolves: installed into layer and releases show_lock.
  h.Resolve(fresh, true, false, {3});
  assert(s.layer.PrepareTransferableResource(res) && res == 3);
  assert(!s.preparing && !s.show_lock && s.layer.compositor.active_locks == 0);
  assert(h.api.retired == retired_before_stale + 2);

  // Fail-open check: if a stale pre-hide frame is discarded while preparing and
  // the subsequent Tick produces no new frame, show_lock is released immediately.
  assert(RemoteHost::Packet(&h, {1, 1, 4, 2, 0}, &payload, 1) == 1);
  const Reply stale2 = h.sent.back();
  h.Park(2);
  host.layer_.SetVisible(false);
  s.layer.compositor.visible = false;
  h.Sync(2, &host, 0);
  h.Prepare(2, &host, 0);
  assert(s.preparing && s.show_lock && s.flow.busy());
  h.Resolve(stale2, true, false, {4});
  assert(!s.layer.PrepareTransferableResource(res));
  assert(s.preparing && s.show_lock && h.timer_.IsRunning() && h.delay == 0);
  h.Resolve(h.sent.back(), true, false, {40});
  h.api.on_tick = {};
  h.timer_.Fire();
  assert(!s.preparing && !s.show_lock && s.layer.compositor.active_locks == 0);
}

namespace {
struct EdgeProbeInvar {
  RemoteHost& h;
  bool ticking = false;
  bool scheduled_external = false;
  bool scheduled_in_tick = false;
  std::map<int, bool> pending;
  std::map<int, uint64_t> serial;
  int wakes_sent = 0;
  int frames = 0;
  NSData payload{64};

  explicit EdgeProbeInvar(RemoteHost& host) : h(host) {
    h.api.on_invalidate = [this](int id) { Schedule(id); };
    h.api.on_tick = [this] { Tick(); };
    h.api.on_unpause = [this](int id) {
      if (pending[id])
        Schedule(id);
    };
  }

  void Schedule(int id) {
    pending[id] = true;
    if (h.api.paused[id])
      return;
    bool& flag = ticking ? scheduled_in_tick : scheduled_external;
    if (!flag) {
      flag = true;
      ++wakes_sent;
      RemoteHost::Wake(&h);
    }
  }

  void Tick() {
    ticking = true;
    scheduled_in_tick = scheduled_external = false;
    for (auto& [id, want] : pending) {
      if (!want || h.api.paused[id])
        continue;
      want = false;
      const uint64_t n = ++serial[id];
      const Lease key{h.epoch_, 1, n, unsigned(id), unsigned((n - 1) % 3)};
      assert(RemoteHost::Packet(&h, key, &payload, n == 1 ? 3 : 1) == 1);
      ++frames;
    }
    ticking = false;
  }
};

Reply LastSent(RemoteHost& h, unsigned surface, Action action) {
  for (auto it = h.sent.rbegin(); it != h.sent.rend(); ++it) {
    if (it->action == action && it->key.surface == surface)
      return *it;
  }
  assert(false);
  return {};
}
}  // namespace

void TestGpuChannelLossResetsParkedSerialAndAcceptsNewEpochFrames() {
  // Regression test for GPU channel loss (Lost()):
  // Lost() must clear parked_serial, binding, parked_cancel, wake/pacing flags,
  // and restart the remote API with the incremented epoch. If parked_serial
  // were left at 5 across channel loss, new-epoch frames serial 1..5 would be
  // misclassified as stale pre-hide frames and silently dropped.
  RemoteHost h;
  views::NativeViewHost host;
  host.size_ = {900, 600};
  h.Sync(2, &host, 0);
  auto& s = h.surfaces_[2];
  h.timer_.Fire();
  assert(!s.NeedsBind() && h.api.resized == 1);

  NSData payload{64};
  int res = 0;
  for (uint64_t serial = 1; serial <= 5; ++serial) {
    const Lease k{1, 1, serial, 2, unsigned((serial - 1) % 3)};
    assert(RemoteHost::Packet(&h, k, &payload, serial == 1 ? 3 : 1) == 1);
    h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {int(serial)});
    assert(s.layer.PrepareTransferableResource(res) && res == int(serial));
  }
  assert(s.binding.serial == 5);

  // Park surface at serial 5; also leave wake/pacing flags set before loss.
  h.Park(2);
  assert(s.parked && s.parked_serial == 5);
  h.wake_pending_ = true;
  h.wake_immediate_ = true;
  h.pacing_settling_ = true;

  // Trigger production Lost() via Tick() observing channel_->IsLost().
  auto lost_channel = h.channel_;
  lost_channel->lost = true;
  h.Tick();

  assert(h.epoch_ == 2);
  assert(h.api.restarted == 1 && h.api.last_restart_epoch == 2);
  assert(lost_channel->removed == 1 && !h.channel_ && !h.provider_);
  assert(h.replies_.clears == 1 && h.images_.resets == 1);
  assert(!h.wake_pending_ && !h.wake_immediate_ && !h.pacing_settling_ && !h.in_tick_);
  assert(s.parked_serial == 0);
  assert(s.binding.epoch == 0 && s.binding.generation == 0 && s.binding.serial == 0);
  assert(!s.parked_cancel.has_value() && !s.unbinding && !s.resizing && s.dirty);
  assert(h.timer_.IsRunning() && h.delay == 100);

  // Reconnect GPU channel and reopen overlay; new-epoch serial=1 must install.
  h.channel_ = std::make_shared<RemoteHost::Channel>();
  h.Sync(2, &host, 0);
  assert(!s.parked && s.NeedsBind());
  h.timer_.Fire();
  assert(!s.NeedsBind() && h.api.resized == 2);

  const Lease new_epoch_frame{2, 1, 1, 2, 0};
  assert(RemoteHost::Packet(&h, new_epoch_frame, &payload, 3) == 1);
  const Reply draw = LastSent(h, 2, Action::kDraw);
  assert(draw.key.epoch == 2 && draw.key.generation == 1 && draw.key.serial == 1);
  h.Resolve(draw, true, false, {201});
  assert(s.layer.PrepareTransferableResource(res) && res == 201);
  assert(s.binding.epoch == 2 && s.binding.serial == 1);
}

void TestPrepareShowLockSurvivesResizeUnbindAndTargetChange() {
  // Regression test for N1:
  // Reopening after a host resize while hidden triggers kUnbind -> rebind.
  // If the first packet after kUnbind only updates s.target (leaving NeedsBind()
  // true and flow idle), Tick() must keep show_lock held for the rebind tick
  // instead of releasing it 1 tick early, and still fail-open if no frame draws
  // once !NeedsBind().
  RemoteHost h;
  views::NativeViewHost over;
  over.size_ = {900, 600};
  NSData payload{64};
  h.Sync(2, &over, 0);
  auto& s = h.surfaces_[2];
  h.timer_.Fire();
  assert(RemoteHost::Packet(&h, {1, 1, 1, 2, 0}, &payload, 3) == 1);
  h.Resolve(h.sent.back(), true, false, {1});

  h.Park(2);
  if (h.sent.back().action == Action::kRelease)
    h.Resolve(h.sent.back(), true, false, {10});
  over.layer_.SetVisible(false);
  s.layer.compositor.visible = false;

  // Browser resized while overlay was hidden.
  over.size_ = {1000, 700};
  h.Sync(2, &over, 0);
  h.Prepare(2, &over, 0);
  assert(s.unbinding && s.preparing && s.show_lock &&
         s.layer.compositor.active_locks == 1);

  // kUnbind completes; show_lock remains held for the rebind tick.
  h.Resolve(h.sent.back(), true, false, {});
  assert(!s.unbinding && s.preparing && s.show_lock &&
         s.layer.compositor.active_locks == 1 && h.timer_.IsRunning());

  // First tick after kUnbind receives a packet with a new target region:
  // Packet() sets dirty=true and schedules 0ms without starting a draw.
  // Because NeedsBind() is true, show_lock must remain held.
  h.api.regions[2] = {100, 100, 400, 300, 0};
  h.api.on_tick = [&] {
    assert(RemoteHost::Packet(&h, {1, 2, 1, 2, 0}, &payload, 3) == 1);
  };
  h.timer_.Fire();
  assert(s.NeedsBind() && s.dirty && !s.flow.busy());
  assert(s.preparing && s.show_lock && s.layer.compositor.active_locks == 1);
  assert(h.timer_.IsRunning() && h.delay == 0);

  // Next tick rebinds to the new target region and submits the first frame.
  h.api.on_tick = [&] {
    assert(RemoteHost::Packet(&h, {1, 3, 1, 2, 0}, &payload, 3) == 1);
  };
  h.timer_.Fire();
  assert(!s.NeedsBind() && s.flow.busy());
  assert(s.preparing && s.show_lock && s.layer.compositor.active_locks == 1);
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {301});
  int res = 0;
  assert(s.layer.PrepareTransferableResource(res) && res == 301);
  assert(!s.preparing && !s.show_lock && s.layer.compositor.active_locks == 0);

  // Fail-open: once !NeedsBind() after rebind, if Tick() produces no draw,
  // show_lock must still be released immediately.
  h.Park(2);
  over.layer_.SetVisible(false);
  s.layer.compositor.visible = false;
  over.size_ = {1100, 760};
  h.api.regions.erase(2);
  h.api.on_tick = {};
  h.Sync(2, &over, 0);
  h.Prepare(2, &over, 0);
  assert(s.unbinding && s.preparing && s.show_lock);
  h.Resolve(h.sent.back(), true, false, {});
  assert(!s.unbinding && s.preparing && s.show_lock);
  h.timer_.Fire();
  assert(!s.NeedsBind() && !s.flow.busy());
  assert(!s.preparing && !s.show_lock && s.layer.compositor.active_locks == 0);

  // Target-region change during Prepare()'s synchronous Tick() at UNCHANGED
  // host size (e.g., Settings 832x720 -> Park -> Cmd+T 960x272 on 1280x820):
  // Packet() marks dirty=true and schedules 0ms rebind without starting a draw.
  // Prepare() MUST keep show_lock held through the async kUnbind -> resize ->
  // kDraw cycle instead of releasing it immediately after Tick().
  {
    RemoteHost th;
    views::NativeViewHost ov;
    ov.size_ = {1280, 820};
    th.Sync(2, &ov, 0);
    auto& ts = th.surfaces_[2];
    th.timer_.Fire();
    th.api.regions[2] = {224, 64, 832, 720, 102};
    assert(RemoteHost::Packet(&th, {1, 1, 1, 2, 0}, &payload, 3) == 1);
    assert(ts.dirty);
    th.timer_.Fire();
    assert(!ts.NeedsBind() && th.api.resized_regions == 1);
    assert(RemoteHost::Packet(&th, {1, 2, 1, 2, 0}, &payload, 3) == 1);
    th.Resolve(LastSent(th, 2, Action::kDraw), true, false, {401});
    int r = 0;
    assert(ts.layer.PrepareTransferableResource(r) && r == 401);

    // Hide Settings (same host size 1280x820).
    th.Park(2);
    ov.layer_.SetVisible(false);
    ts.layer.compositor.visible = false;

    // Reopen as Cmd+T (960x272, shade=0): Prepare()'s Tick() hits target mismatch.
    th.api.regions[2] = {160, 64, 960, 272, 0};
    th.api.on_tick = [&] {
      assert(RemoteHost::Packet(&th, {1, 2, 2, 2, 1}, &payload, 3) == 1);
    };
    th.Sync(2, &ov, 0);
    th.Prepare(2, &ov, 0);
    assert(ts.NeedsBind() && ts.dirty && !ts.flow.busy() && !ts.unbinding);
    assert(ts.preparing && ts.show_lock && ts.layer.compositor.active_locks == 1);
    assert(th.timer_.IsRunning() && th.delay == 0);

    // ShowInactive makes compositor visible; must not dirty or drop show_lock.
    ov.layer_.SetVisible(true);
    ts.layer.compositor.Show(true);
    assert(ts.preparing && ts.show_lock && ts.layer.compositor.active_locks == 1);

    // 0ms timer -> kUnbind -> Resolve(kUnbind) -> 0ms timer -> resize_region -> kDraw.
    th.api.on_tick = {};
    th.timer_.Fire();
    assert(ts.unbinding && ts.preparing && ts.show_lock);
    th.Resolve(LastSent(th, 2, Action::kUnbind), true, false, {});
    assert(!ts.unbinding && ts.preparing && ts.show_lock && th.timer_.IsRunning());
    th.api.on_tick = [&] {
      assert(RemoteHost::Packet(&th, {1, 3, 1, 2, 0}, &payload, 3) == 1);
    };
    th.timer_.Fire();
    assert(!ts.NeedsBind() && ts.flow.busy() && ts.preparing && ts.show_lock);
    th.Resolve(LastSent(th, 2, Action::kDraw), true, false, {402});
    assert(ts.layer.PrepareTransferableResource(r) && r == 402);
    assert(!ts.preparing && !ts.show_lock && ts.layer.compositor.active_locks == 0);
  }
}

void TestStalePreHideWithSidebarQueuedFreshFrame() {
  // Legacy (< ZAN_REMOTE_WITH_PAUSED) compatibility path:
  // When sidebar keeps can_tick true during overlay Prepare(), the reopened
  // frame is queued behind an in-flight pre-hide draw. Discarding the stale
  // draw must immediately dispatch the queued fresh frame via SubmitNext().
  RemoteHost h;
  h.paused_api_ = false;
  EdgeProbeInvar iv(h);
  views::NativeViewHost side;
  views::NativeViewHost over;
  side.size_ = {240, 800};
  over.size_ = {900, 600};
  h.Sync(1, &side, 0);
  h.Sync(2, &over, 0);
  auto& A = h.surfaces_[1];
  auto& B = h.surfaces_[2];
  h.timer_.Fire();
  iv.Schedule(1);
  iv.Schedule(2);
  h.timer_.Fire();
  assert(A.flow.busy() && B.flow.busy());
  h.Resolve(LastSent(h, 1, Action::kDraw), true, false, {11});
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {21});
  int res = 0;
  assert(B.layer.PrepareTransferableResource(res) && res == 21);

  // Overlay frame 2 is in flight when hidden/parked.
  iv.Schedule(2);
  h.timer_.Fire();
  const Reply stale = LastSent(h, 2, Action::kDraw);
  assert(stale.key.serial == 2 && B.flow.busy());
  h.Park(2);
  over.layer_.SetVisible(false);
  B.layer.compositor.visible = false;
  assert(B.parked_serial == 2);

  // Quick reopen: sidebar idle -> api tick runs -> overlay serial 3 queued.
  h.Sync(2, &over, 0);
  h.Prepare(2, &over, 0);
  assert(B.flow.busy() && B.flow.has_pending() && B.preparing && B.show_lock);
  over.layer_.SetVisible(true);
  B.layer.compositor.Show(true);
  h.Sync(2, &over, 0);

  // Stale serial 2 resolves -> discarded, SubmitNext() immediately sends serial 3.
  h.Resolve(stale, true, false, {22});
  assert(!B.layer.PrepareTransferableResource(res));
  assert(B.preparing && B.show_lock && B.flow.busy() && !B.flow.has_pending());
  const Reply fresh = LastSent(h, 2, Action::kDraw);
  assert(fresh.key.serial == 3);

  // 0ms tick fires while fresh frame is in flight; show_lock must survive.
  assert(h.timer_.IsRunning() && h.delay == 0);
  h.timer_.Fire();
  assert(B.preparing && B.show_lock);
  h.Resolve(LastSent(h, 2, Action::kRelease), true, false, {220});
  h.Resolve(fresh, true, false, {23});
  assert(B.layer.PrepareTransferableResource(res) && res == 23);
  assert(!B.preparing && !B.show_lock && B.layer.compositor.active_locks == 0);
}

void TestStalePreHideResolvesWhileParkedThenReopen() {
  // Stale in-flight draw resolves while still parked; subsequent reopen must
  // accept the new frame cleanly without dirtying or discarding it.
  RemoteHost h;
  EdgeProbeInvar iv(h);
  views::NativeViewHost over;
  over.size_ = {900, 600};
  h.Sync(2, &over, 0);
  auto& B = h.surfaces_[2];
  h.timer_.Fire();
  iv.Schedule(2);
  h.timer_.Fire();
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {1});

  iv.Schedule(2);
  h.timer_.Fire();
  const Reply inflight = LastSent(h, 2, Action::kDraw);
  h.Park(2);
  over.layer_.SetVisible(false);
  B.layer.compositor.visible = false;
  h.Resolve(inflight, true, false, {2});
  assert(!B.dirty && h.sent.back().action == Action::kRelease);
  h.Resolve(h.sent.back(), true, false, {20});
  assert(B.parked_serial == 2 && B.binding.serial == 2);

  h.Sync(2, &over, 0);
  h.Prepare(2, &over, 0);
  assert(B.flow.busy() && B.preparing);
  const Reply fresh = LastSent(h, 2, Action::kDraw);
  assert(fresh.key.serial == 3);
  over.layer_.SetVisible(true);
  B.layer.compositor.Show(true);
  h.Resolve(fresh, true, false, {3});
  int res = 0;
  assert(B.layer.PrepareTransferableResource(res) && res == 3 && !B.preparing);
}

void TestStalePreHideSyncOnlyReopen() {
  // Sync-only reopen (without Prepare) while a pre-hide draw is still in flight:
  // stale draw is discarded cleanly without dirtying, and schedules 0ms tick
  // for the fresh post-reopen frame.
  RemoteHost h;
  EdgeProbeInvar iv(h);
  views::NativeViewHost over;
  over.size_ = {900, 600};
  h.Sync(2, &over, 0);
  auto& B = h.surfaces_[2];
  h.timer_.Fire();
  iv.Schedule(2);
  h.timer_.Fire();
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {1});

  iv.Schedule(2);
  h.timer_.Fire();
  const Reply stale = LastSent(h, 2, Action::kDraw);
  h.Park(2);
  h.Sync(2, &over, 0);  // Compositor stays visible; no Prepare().
  h.timer_.Fire();      // Tick: visible=true, busy -> no api tick.
  assert(B.visible && B.flow.busy());
  const int ticked = h.api.ticked;

  h.Resolve(stale, true, false, {2});
  int res = 0;
  assert(!B.layer.PrepareTransferableResource(res) && !B.dirty);
  assert(h.timer_.IsRunning() && h.delay == 0);
  h.timer_.Fire();
  assert(h.api.ticked == ticked + 1 && B.flow.busy());
  const Reply fresh = LastSent(h, 2, Action::kDraw);
  assert(fresh.key.serial == 3);
  h.Resolve(fresh, true, false, {3});
  assert(B.layer.PrepareTransferableResource(res) && res == 3);
}

void TestBusyOverlayPausedWhileIdleSidebarTicks() {
  // Regression test for Track 9 (Slot starvation on surface=2 Overlay):
  // When surface 2 (Overlay) is busy drawing while surface 1 (Sidebar) is idle,
  // repeated ticks driven by Sidebar must keep surface 2 paused so Invar never
  // drains its remaining slots into B.flow.pending_. Once surface 2 resolves,
  // it unpauses automatically and immediately drives its next frame.
  RemoteHost h;
  EdgeProbeInvar iv(h);
  views::NativeViewHost side;
  views::NativeViewHost over;
  side.size_ = {240, 800};
  over.size_ = {900, 600};
  h.Sync(1, &side, 0);
  h.Sync(2, &over, 0);
  auto& A = h.surfaces_[1];
  auto& B = h.surfaces_[2];
  h.timer_.Fire();
  assert(!A.NeedsBind() && !B.NeedsBind());

  // Start Overlay frame 1; after Tick(), B is busy and paused while A stays unpaused.
  iv.Schedule(2);
  h.timer_.Fire();
  assert(B.flow.busy() && h.api.paused[2]);
  assert(!A.flow.busy() && !h.api.paused[1]);
  const Reply b1 = LastSent(h, 2, Action::kDraw);
  assert(b1.key.serial == 1);

  // While Overlay frame 1 is still in flight, invalidate both surfaces repeatedly
  // and tick Sidebar 4 times: Sidebar presents 4 frames, Overlay queues 0 extra frames.
  int res = 0;
  for (int i = 1; i <= 4; ++i) {
    iv.Schedule(2);
    iv.Schedule(1);
    assert(h.timer_.IsRunning());
    h.timer_.Fire();
    assert(A.flow.busy() && h.api.paused[1]);
    assert(B.flow.busy() && !B.flow.has_pending() && h.api.paused[2]);
    assert(iv.serial[2] == 1 && iv.serial[1] == uint64_t(i));
    h.Resolve(LastSent(h, 1, Action::kDraw), true, false, {100 + i});
    assert(A.layer.PrepareTransferableResource(res) && res == 100 + i);
    assert(!h.api.paused[1]);
  }
  assert(B.flow.busy() && !B.flow.has_pending() && iv.pending[2]);

  // Overlay frame 1 resolves: automatically unpauses, triggers Wake -> 0ms timer,
  // and next Tick immediately draws and presents Overlay serial 2.
  h.Resolve(b1, true, false, {201});
  assert(B.layer.PrepareTransferableResource(res) && res == 201);
  assert(!h.api.paused[2]);
  assert(h.timer_.IsRunning() && h.delay == 0);
  h.timer_.Fire();
  assert(B.flow.busy() && h.api.paused[2]);
  const Reply b2 = LastSent(h, 2, Action::kDraw);
  assert(b2.key.serial == 2);
  h.Resolve(b2, true, false, {202});
  assert(B.layer.PrepareTransferableResource(res) && res == 202);
  assert(!h.api.paused[2]);
}

void TestUnpauseInResolvePreservesVsyncPacing() {
  // Case 1: Resolve(settling=true) unpauses under pacing_settling_=true so
  // Invar's unpause Wake() preserves VSync pacing instead of 0ms spin.
  {
    RemoteHost h;
    EdgeProbeInvar iv(h);
    views::NativeViewHost over;
    over.size_ = {900, 600};
    h.Sync(2, &over, 0);
    auto& B = h.surfaces_[2];
    h.timer_.Fire();

    iv.Schedule(2);
    h.timer_.Fire();
    assert(B.flow.busy() && h.api.paused[2]);
    const Reply d1 = LastSent(h, 2, Action::kDraw);
    // Pending work arrives while paused; Resolve(settling=true) unpauses.
    iv.Schedule(2);
    h.Resolve(d1, true, /*settling=*/true, {301});
    int res = 0;
    assert(B.layer.PrepareTransferableResource(res) && res == 301);
    assert(!h.api.paused[2]);
    assert(!h.wake_immediate_);
    assert(B.layer.compositor.anim_observer == &h);
    assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);

    B.layer.compositor.Step();
    assert(B.flow.busy() && LastSent(h, 2, Action::kDraw).key.serial == 2);
  }

  // Case 2: Continuous in-tick animation (wake_pending_ && !wake_immediate_)
  // resolving with settling=false also preserves VSync pacing on unpause.
  {
    RemoteHost h;
    views::NativeViewHost over;
    over.size_ = {900, 600};
    h.Sync(2, &over, 0);
    auto& B = h.surfaces_[2];
    h.timer_.Fire();

    NSData payload{64};
    bool pending_anim = false;
    h.api.on_unpause = [&](int id) {
      if (id == 2 && pending_anim)
        RemoteHost::Wake(&h);
    };
    h.api.on_tick = [&] {
      if (h.api.ticked == 2) {
        RemoteHost::Wake(&h);
        pending_anim = true;
        assert(RemoteHost::Packet(&h, {1, 1, 1, 2, 0}, &payload, 3) == 1);
      }
    };
    RemoteHost::Wake(&h);
    h.timer_.Fire();
    assert(B.flow.busy() && h.api.paused[2]);
    assert(h.wake_pending_ && !h.wake_immediate_);

    h.Resolve(LastSent(h, 2, Action::kDraw), true, /*settling=*/false, {302});
    int res = 0;
    assert(B.layer.PrepareTransferableResource(res) && res == 302);
    assert(!h.api.paused[2]);
    assert(!h.wake_immediate_);
    assert(B.layer.compositor.anim_observer == &h);
    assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);
  }
}

void TestParkAndResetGpuPauseSurfaces() {
  RemoteHost h;
  EdgeProbeInvar iv(h);
  views::NativeViewHost side;
  views::NativeViewHost over;
  side.size_ = {240, 800};
  over.size_ = {900, 600};
  h.Sync(1, &side, 0);
  h.Sync(2, &over, 0);
  auto& A = h.surfaces_[1];
  auto& B = h.surfaces_[2];
  h.timer_.Fire();

  iv.Schedule(1);
  iv.Schedule(2);
  h.timer_.Fire();
  h.Resolve(LastSent(h, 1, Action::kDraw), true, false, {401});
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {402});
  assert(!h.api.paused[1] && !h.api.paused[2]);

  // Park(2) immediately pauses surface 2 while leaving surface 1 unpaused.
  h.Park(2);
  assert(h.api.paused[2]);
  assert(!h.api.paused[1]);

  // ResetGpu() via Lost() pauses all surfaces so starvation timers stop during backoff.
  h.Lost();
  assert(h.api.paused[1] && h.api.paused[2]);

  // Reconnect channel and reopen; Sync + Prepare unpauses inside in_tick_
  // without arming a spurious 0ms timer after the frame draws.
  h.channel_ = std::make_shared<RemoteHost::Channel>();
  h.retry_pending_ = false;
  h.timer_.Stop();
  iv.serial.clear();
  iv.pending[2] = true;
  h.Sync(1, &side, 0);
  h.Sync(2, &over, 0);
  h.Prepare(2, &over, 0);
  assert(!A.NeedsBind() && !B.NeedsBind());
  assert(!h.api.paused[1]);
  assert(!h.timer_.IsRunning());
  assert(B.flow.busy() && h.api.paused[2]);

  // Circuit breaker trip pauses all surfaces via FinishTrip() -> ResetGpu().
  h.TripCircuitBreaker(MacRemoteRejectReason::kChannelLostBudgetExceeded);
  assert(h.api.paused[1] && h.api.paused[2]);
}

void TestStalePreHideWithSetPausedDefersFreshFrame() {
  // With paused_api_=true, quick reopen while a pre-hide draw is still in flight
  // keeps B paused during Sidebar's tick (no premature pending queue). Once the
  // stale draw resolves and is discarded, show_lock is preserved and B unpauses
  // immediately to draw serial 3.
  RemoteHost h;
  assert(h.paused_api_);
  EdgeProbeInvar iv(h);
  views::NativeViewHost side;
  views::NativeViewHost over;
  side.size_ = {240, 800};
  over.size_ = {900, 600};
  h.Sync(1, &side, 0);
  h.Sync(2, &over, 0);
  auto& B = h.surfaces_[2];
  h.timer_.Fire();
  iv.Schedule(1);
  iv.Schedule(2);
  h.timer_.Fire();
  h.Resolve(LastSent(h, 1, Action::kDraw), true, false, {11});
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {21});
  int res = 0;
  assert(B.layer.PrepareTransferableResource(res) && res == 21);

  // Overlay frame 2 is in flight when parked.
  iv.Schedule(2);
  h.timer_.Fire();
  const Reply stale = LastSent(h, 2, Action::kDraw);
  assert(stale.key.serial == 2 && B.flow.busy() && h.api.paused[2]);
  h.Park(2);
  over.layer_.SetVisible(false);
  B.layer.compositor.visible = false;

  // Quick reopen while Sidebar is idle: api_->tick() runs for Sidebar,
  // but B stays paused and does NOT enqueue serial 3 behind stale serial 2.
  h.Sync(2, &over, 0);
  h.Prepare(2, &over, 0);
  assert(!h.api.paused[1] && h.api.paused[2]);
  assert(B.flow.busy() && !B.flow.has_pending() && B.preparing && B.show_lock);
  assert(iv.serial[2] == 2 && iv.pending[2]);
  over.layer_.SetVisible(true);
  B.layer.compositor.Show(true);
  h.Sync(2, &over, 0);

  // Stale serial 2 resolves -> discarded, show_lock preserved, B unpauses & schedules 0ms.
  h.Resolve(stale, true, false, {22});
  assert(!B.layer.PrepareTransferableResource(res));
  assert(B.preparing && B.show_lock && !B.flow.busy() && !h.api.paused[2]);
  assert(h.timer_.IsRunning() && h.delay == 0);
  h.Resolve(LastSent(h, 2, Action::kRelease), true, false, {220});

  // Next 0ms tick immediately pulls serial 3 and presents it.
  h.timer_.Fire();
  const Reply fresh = LastSent(h, 2, Action::kDraw);
  assert(fresh.key.serial == 3 && B.flow.busy() && h.api.paused[2]);
  h.Resolve(fresh, true, false, {23});
  assert(B.layer.PrepareTransferableResource(res) && res == 23);
  assert(!B.preparing && !B.show_lock && B.layer.compositor.active_locks == 0);
  assert(!h.api.paused[2]);
}

void TestWatchWaitingPausesSurface() {
  // When s.watch->waiting() is true (awaiting Viz presentation receipt),
  // the watched surface is paused so another surface's tick cannot drain its slots.
  RemoteHost h;
  EdgeProbeInvar iv(h);
  views::NativeViewHost side;
  views::NativeViewHost rail;
  side.size_ = {240, 800};
  rail.size_ = {720, 41};
  h.Sync(1, &side, 0);
  h.Sync(2, &rail, 0);
  auto& A = h.surfaces_[1];
  auto& B = h.surfaces_[2];
  B.watch = std::make_unique<RailPresentation>();
  h.timer_.Fire();
  assert(!A.NeedsBind() && !B.NeedsBind());

  B.watch->is_waiting = true;
  iv.Schedule(2);
  iv.Schedule(1);
  h.timer_.Fire();
  assert(A.flow.busy() && iv.serial[1] == 1);
  assert(h.api.paused[2] && iv.serial[2] == 0 && !B.flow.busy() && !B.flow.has_pending());
  h.Resolve(LastSent(h, 1, Action::kDraw), true, false, {501});

  // Once presentation receipt finishes, surface 2 unpauses and ticks cleanly.
  B.watch->is_waiting = false;
  h.Schedule(0);
  h.timer_.Fire();
  assert(B.flow.busy() && iv.serial[2] == 1);
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {502});
  int res = 0;
  assert(B.layer.PrepareTransferableResource(res) && res == 502);
  assert(!h.api.paused[2]);
}

void TestRemountAfterHostEraseUnpausesInvarSurface() {
  // Regression test for P1 remount desync:
  // Sync(2, nullptr, 0) unbinds, pauses Invar surface 2, and erases surfaces_[2]
  // while the Invar IVSurface stays alive (paused=true). Remounting the same id
  // must unconditionally send set_paused(2, 0) so the surface resumes rendering.
  RemoteHost h;
  EdgeProbeInvar iv(h);
  views::NativeViewHost over;
  over.size_ = {900, 600};
  h.Sync(2, &over, 0);
  h.timer_.Fire();
  iv.Schedule(2);
  h.timer_.Fire();
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {601});
  int res = 0;
  assert(h.surfaces_[2].layer.PrepareTransferableResource(res) && res == 601);
  assert(!h.api.paused[2]);

  // Unmount host layer without detaching Invar surface: kUnbind + pause + erase.
  h.Sync(2, nullptr, 0);
  h.timer_.Fire();
  assert(LastSent(h, 2, Action::kUnbind).key.surface == 2);
  assert(h.api.paused[2]);
  h.Resolve(LastSent(h, 2, Action::kUnbind), true, false, {});
  h.timer_.Fire();
  assert(h.surfaces_.count(2) == 0);
  assert(h.api.paused[2]);

  // Remount same id=2: fresh host Surface must unpause Invar and render cleanly.
  iv.serial[2] = 0;
  iv.Schedule(2);
  h.Sync(2, &over, 0);
  h.timer_.Fire();
  assert(h.surfaces_.count(2) == 1);
  assert(!h.surfaces_[2].NeedsBind() && h.surfaces_[2].flow.busy());
  const Reply draw = LastSent(h, 2, Action::kDraw);
  assert(draw.key.serial == 1);
  h.Resolve(draw, true, false, {602});
  assert(h.surfaces_[2].layer.PrepareTransferableResource(res) && res == 602);
  assert(!h.api.paused[2]);
}

void TestReuseSidBeforeHostErasePausesNewInvarSurface() {
  // Regression test for P1 sid-reuse desync:
  // If Invar detaches old surface 2 and creates a fresh IVSurface with the same
  // id=2 (default paused=false) before RemoteHost erases its old unbinding entry,
  // the next Tick() must still send set_paused(2, 1) so Sidebar's tick cannot
  // encode packets for the unready reused surface.
  RemoteHost h;
  EdgeProbeInvar iv(h);
  views::NativeViewHost side;
  views::NativeViewHost over;
  side.size_ = {240, 800};
  over.size_ = {900, 600};
  h.Sync(1, &side, 0);
  h.Sync(2, &over, 0);
  h.timer_.Fire();
  iv.Schedule(2);
  h.timer_.Fire();
  h.Resolve(LastSent(h, 2, Action::kDraw), true, false, {701});

  // Start unbinding surface 2; old entry remains in surfaces_ until kUnbind completes.
  h.Sync(2, nullptr, 0);
  h.timer_.Fire();
  assert(h.surfaces_[2].unbinding && h.api.paused[2]);

  // Invar detaches old surface 2 and reuses sid=2 with paused=false before host erase.
  h.api.paused[2] = false;
  iv.serial[2] = 0;
  iv.Schedule(2);
  iv.Schedule(1);
  h.timer_.Fire();

  assert(h.api.paused[2]);
  assert(iv.serial[1] == 1 && h.surfaces_[1].flow.busy());
  assert(iv.serial[2] == 0);
}

void TestMixedVersionWebViewApiLevelGate() {
  // Mixed-version ABI gate (ZAN_REMOTE_WITH_WEBVIEW = 11):
  // Older UI dylib reporting level 10 must leave webview_api_getter_ unset
  // (HasWebViewApi() == false, GetWebViewApi() == nullptr) without invoking
  // any getter; level 11 exposes HasWebViewApi() == true with zero side
  // effects until GetWebViewApi() lazily initializes and caches the table.
  static int getter_calls = 0;
  static uint32_t fake_caps = IV_WEB_CAN_SHOW;
  static ZanWebViewApi fake_wv = {};
  fake_wv.struct_size = sizeof(ZanWebViewApi);
  fake_wv.abi_version = ZAN_WEBVIEW_API_V1;
  fake_wv.capabilities = []() -> uint32_t { return fake_caps; };
  auto ok_getter = []() -> const ZanWebViewApi* {
    ++getter_calls;
    return &fake_wv;
  };
  auto fail_getter = []() -> const ZanWebViewApi* {
    ++getter_calls;
    return nullptr;
  };

  ZanRemoteApi raw = {};
  raw.webview_api = ok_getter;

  // Level 10 (< ZAN_REMOTE_WITH_WEBVIEW): webview API stays invisible.
  {
    RemoteHost old_ui;
    const int level = ZAN_REMOTE_WITH_WEBVIEW - 1;
    old_ui.webview_api_getter_ =
        (level >= ZAN_REMOTE_WITH_WEBVIEW) ? raw.webview_api : nullptr;
    getter_calls = 0;
    assert(old_ui.GetWebViewApi() == nullptr);
    assert(getter_calls == 0);
  }

  // Level 11 (== ZAN_REMOTE_WITH_WEBVIEW): lazy init and cache.
  {
    RemoteHost new_ui;
    const int level = ZAN_REMOTE_WITH_WEBVIEW;
    new_ui.webview_api_getter_ =
        (level >= ZAN_REMOTE_WITH_WEBVIEW) ? raw.webview_api : nullptr;
    getter_calls = 0;
    assert(new_ui.GetWebViewApi() == &fake_wv);
    assert(getter_calls == 1);
    assert(new_ui.GetWebViewApi() == &fake_wv);
    assert(getter_calls == 1);
  }

  // Init failure latches webview_api_init_failed_.
  {
    RemoteHost failed_ui;
    failed_ui.webview_api_getter_ = fail_getter;
    getter_calls = 0;
    assert(failed_ui.GetWebViewApi() == nullptr);
    assert(getter_calls == 1);
    assert(failed_ui.GetWebViewApi() == nullptr);
    assert(getter_calls == 1);
  }
}

struct AppliedLayerFit {
  const ui::LayerWithExternalTexture* layer = nullptr;
  zan::RemoteFramePixelFit fit;
};

static std::vector<AppliedLayerFit> g_applied_fits;

namespace zan {
void ApplyRemoteFramePixelFit(const ui::LayerWithExternalTexture& layer,
                              const RemoteFramePixelFit& fit) {
  g_applied_fits.push_back({&layer, fit});
}
}  // namespace zan

void QueueDraw(RemoteHost& h, Lease key) {
  auto& s = h.surfaces_[key.surface];
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, key.surface, true);
  assert(s.flow.Push(key, true, 1, 0, 0));
  h.SubmitNext(s);
  assert(h.sent.back().action == Action::kDraw);
}

void TestFractionalDpiFrameScaleCaptureAndClear() {
  auto near = [](double a, double b) { return std::abs(a - b) < 1e-4; };
  RemoteHost h;
  views::NativeViewHost host;
  host.size_ = {271, 144};
  h.Sync(1, &host, 0);
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.layer.scale = 1.5f;
  h.Rebind(s, 1, true);
  assert(s.scale == 1.5f);
  assert(s.flow.Push({1, 1, 1, 1, 0}, true, 1, 0, 0));
  h.SubmitNext(s);
  assert(s.frame_scale == 1.5f);

  // Mutating s.scale while the draw is in flight must not corrupt the
  // in-flight frame's physical geometry when InstallFrameBounds() runs.
  g_applied_fits.clear();
  s.scale = 2.0f;
  s.InstallFrameBounds();
  assert(g_applied_fits.size() == 1 && g_applied_fits.back().layer == &s.layer);
  {
    const auto& fit = g_applied_fits.back().fit;
    const double px_x0 = (s.layer.bounds.x() + fit.offset_x) * 1.5;
    const double px_y0 = (s.layer.bounds.y() + fit.offset_y) * 1.5;
    const double px_x1 = px_x0 + s.layer.bounds.width() * fit.scale_x * 1.5;
    const double px_y1 = px_y0 + s.layer.bounds.height() * fit.scale_y * 1.5;
    assert(near(px_x0, 0.0) && near(px_y0, 0.0));
    assert(near(px_x1, 407.0) && near(px_y1, 216.0));
  }

  // Right-aligned Sync widening 271 -> 272 at 1.5x keeps the stale 407px
  // texture anchored to the physical right edge (408.0 px == host_px_w).
  host.size_ = {272, 144};
  h.Sync(1, &host, 0, /*align_right=*/true);
  assert(s.layer.bounds == gfx::Rect(1, 0, 271, 144));
  assert(g_applied_fits.size() == 2 && g_applied_fits.back().layer == &s.layer);
  {
    const auto& fit = g_applied_fits.back().fit;
    const double px_x0 = (s.layer.bounds.x() + fit.offset_x) * 1.5;
    const double px_x1 = px_x0 + s.layer.bounds.width() * fit.scale_x * 1.5;
    assert(near(px_x0, 1.0) && near(px_x1, 408.0));
  }

  // Cropped fractional origin (101, 51, 201, 101) @ 1.5x aligns both edges.
  s.frame_layout = {800, 600};
  s.frame_target = {101, 51, 201, 101};
  s.InstallFrameBounds();
  assert(g_applied_fits.size() == 3 && g_applied_fits.back().layer == &s.layer);
  {
    const auto& fit = g_applied_fits.back().fit;
    const double px_x0 = (s.layer.bounds.x() + fit.offset_x) * 1.5;
    const double px_y0 = (s.layer.bounds.y() + fit.offset_y) * 1.5;
    const double px_x1 = px_x0 + s.layer.bounds.width() * fit.scale_x * 1.5;
    const double px_y1 = px_y0 + s.layer.bounds.height() * fit.scale_y * 1.5;
    assert(near(px_x0, 151.0) && near(px_y0, 76.0));
    assert(near(px_x1, 453.0) && near(px_y1, 228.0));
  }

  // Clear() resets placement and applies identity fit.
  s.Clear();
  assert(g_applied_fits.size() == 4 && g_applied_fits.back().layer == &s.layer);
  assert(g_applied_fits.back().fit.IsIdentity());
}
