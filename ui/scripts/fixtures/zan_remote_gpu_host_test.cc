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
  assert(h2.timer_.IsRunning() && h2.delay == 0);
  h2.OnSyncTokenVerified(r4, {92});
  assert(s2.layer.returns.empty() && h2.api.retired == 1);
}

void TestVsyncPacingIdleDetachAndFailOpen() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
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
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);

  // Frame 1 is in flight on GPU (s.flow.busy() == true).
  const Lease k1{1, 1, 1, 1, 0};
  assert(s.flow.Push(k1, true, 1, 0, 0));
  h.SubmitNext(s);
  assert(s.flow.busy());

  // External keypress arrives while GPU is busy: Wake() sets immediate_wake_ and schedules 0ms.
  RemoteHost::Wake(&h);
  assert(h.immediate_wake_ && h.timer_.IsRunning() && h.delay == 0);

  // Tick() runs at 0ms, sees s.flow.busy() -> can_tick == false -> returns WITHOUT
  // calling api_->tick() and WITHOUT clearing immediate_wake_.
  h.timer_.Fire();
  assert(h.ticks == 1 && h.api.ticked == 0 && h.immediate_wake_ && !h.timer_.IsRunning());

  // Frame 1 finishes in Resolve(). Even though api_->retire() does NOT re-call Wake()
  // (because Invar's scheduled flag is still YES), Resolve() consumes immediate_wake_
  // and immediately schedules 0ms instead of freezing!
  h.Resolve(h.sent.back(), true, false, {201});
  int resource = 0;
  assert(s.layer.PrepareTransferableResource(resource) && resource == 201);
  assert(h.timer_.IsRunning() && h.delay == 0 && !s.layer.compositor.anim_observer);

  // Next 0ms Tick() now runs api_->tick() and clears immediate_wake_.
  h.timer_.Fire();
  assert(h.ticks == 2 && h.api.ticked == 1 && !h.immediate_wake_);
}

void TestContinuousPionAnimationVsyncNoFreeze() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);

  // Tick 1: Pion continuous animation calls Wake() synchronously inside api_->tick()
  // (in_tick_ == true) and submits frame 1 (settling = false).
  // Tick 2: animation finishes (no Wake()), submits frame 2 (settling = false).
  h.api.on_tick = [&] {
    if (h.api.ticked == 1) {
      RemoteHost::Wake(&h);
      assert(h.vsync_wake_ && !h.immediate_wake_ && !h.timer_.IsRunning());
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
  assert(h.api.ticked == 1 && s.flow.busy() && h.vsync_wake_ && !h.immediate_wake_);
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
  assert(h.api.ticked == 2 && s.flow.busy() && !h.vsync_wake_ && !h.immediate_wake_);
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
  assert(h.api.ticked == 3 && !s.flow.busy() && h.vsync_wake_);
  assert(s.layer.compositor.anim_observer == &h);
  assert(h.timer_.IsRunning() && h.delay == RemoteHost::kVsyncFallbackMs);
}
