#include <assert.h>

#include <memory>
#include <utility>

#include "chrome/browser/ui/zan/zan_remote_flow.h"

int main() {
  using Flow = zan::RemoteFlow<std::unique_ptr<int>>;
  Flow stalled;
  Flow peer;
  auto push = [](Flow& flow, ZanRemoteLease key, bool full = false) {
    return flow.Push(key, full, std::make_unique<int>(key.serial),
                     static_cast<uint8_t>(key.serial), key.serial + 10);
  };
  ZanRemoteLease key{1, 2, 1, 3, 0};
  assert(!push(stalled, key));
  assert(push(stalled, key, true));
  auto& first = stalled.Start();
  assert(first.packet && *first.packet == 1 && !stalled.ready());
  assert(!push(stalled, key));
  assert(!push(stalled, {1, 2, 3, 3, 2}));
  assert(!push(stalled, {1, 2, 2, 3, 0}));
  assert(push(stalled, {1, 2, 2, 3, 1}));
  assert(!push(stalled, {1, 2, 3, 3, 1}));
  assert(push(stalled, {1, 2, 3, 3, 2}));
  assert(!push(stalled, {1, 2, 4, 3, 0}));
  for (unsigned i = 1; i <= 40; ++i) {
    assert(push(peer, {1, 4, i, 5, i % 3}, i == 1));
    assert(peer.ready() && !stalled.ready());
    auto& current = peer.Start();
    assert(!stalled.Finish(current.key));
    assert(peer.Finish(current.key));
  }
  auto done = stalled.Finish(key);
  assert(done && done->shade == 1 && done->ticket == 11);
  assert(!stalled.Finish(key));
  auto& second = stalled.Start();
  assert(*second.packet == 2);
  int discarded = 0;
  stalled.DiscardPending([&](auto k) {
    assert(k.serial == 3);
    ++discarded;
  });
  assert(discarded == 1 && stalled.busy());
  assert(stalled.Finish(second.key));
  assert(!stalled.ready());
  assert(push(stalled, {1, 9, 1, 3, 0}, true));
  auto rebound = stalled.Start().key;
  assert(!stalled.Finish(key));
  assert(stalled.Finish(rebound));
  stalled = {};
  assert(push(stalled, {2, 9, 1, 3, 0}, true));
  auto& replay = stalled.Start();
  assert(!stalled.Finish(rebound));
  assert(stalled.Finish(replay.key));

  Flow blocked;
  assert(push(blocked, key, true));
  assert(push(blocked, {1, 2, 2, 3, 1}));
  assert(push(blocked, {1, 2, 3, 3, 2}));
  assert(!push(blocked, {1, 2, 4, 3, 0}));
  assert(blocked.ready() && !blocked.busy());
  for (unsigned i = 1; i <= 3; ++i) {
    auto& frame = blocked.Start();
    assert(frame.key.serial == i && *frame.packet == static_cast<int>(i));
    assert(blocked.Finish(frame.key));
  }
  // Same-generation full frame may skip canceled serials; delta frames must stay contiguous.
  assert(!push(blocked, {1, 2, 5, 3, 1}, false));
  assert(!push(blocked, {1, 2, 3, 3, 1}, true));
  assert(push(blocked, {1, 2, 5, 3, 1}, true));
  assert(blocked.has_pending() && blocked.ready());
  auto& resumed = blocked.Start();
  assert(resumed.key.serial == 5 && blocked.Finish(resumed.key));
  assert(push(blocked, {1, 2, 6, 3, 2}, false));
  auto& next = blocked.Start();
  assert(next.key.serial == 6 && blocked.Finish(next.key));

  // Pre-show compositor lock state machine tests.
  struct FakePreShowSurface {
    bool parked = true;
    bool has_parent = true;
    bool layout_empty = false;
    bool has_compositor = true;
    bool compositor_visible = false;
    bool layer_visible = false;  // root_layer->SetVisible(false) on widget_->Hide()
    bool preparing = false;
    bool show_lock_held = false;
    bool dirty = false;
    bool unbinding = false;
    uint32_t binding_serial = 1;
    int wake_calls = 0;
    Flow flow;

    bool Showing() const {
      return !parked && has_parent && !layout_empty && has_compositor &&
             compositor_visible && layer_visible;
    }
    bool CanProduceFrame() const {
      return zan::CanRemoteSurfaceProduceFrame(
          parked, has_parent, layout_empty, has_compositor, compositor_visible,
          layer_visible, preparing);
    }
    void ReleaseShowLock() {
      preparing = false;
      show_lock_held = false;
    }
    void Prepare(bool has_host, bool start_draw, bool start_unbind,
                 bool target_rebind = false) {
      parked = false;
      if (!has_host) {
        ReleaseShowLock();
        return;
      }
      if (zan::ShouldHoldShowLockOnPrepare(Showing(), has_host, has_parent,
                                           layout_empty, has_compositor)) {
        show_lock_held = true;
        preparing = true;
      }
      if (start_unbind) {
        unbinding = true;
      } else if (target_rebind) {
        dirty = true;
      } else if (start_draw) {
        assert(CanProduceFrame());
        ZanRemoteLease k{1, 2, 1, 3, 0};
        assert(flow.Push(k, true, std::make_unique<int>(1), 0, 0));
        flow.Start();
      }
      if (zan::ShouldReleaseShowLockAfterPrepareTick(preparing, flow.busy(),
                                                     unbinding, dirty)) {
        ReleaseShowLock();
      }
    }
    void OnCompositorVisibilityChanged(bool is_visible) {
      if (parked)
        return;
      if (zan::ShouldSkipVisibilityDirtyWhilePreparing(is_visible, preparing))
        return;
      if (!is_visible || !binding_serial)
        dirty = true;
      ++wake_calls;
    }
    void ResolveDraw(ZanRemoteLease k) {
      assert(CanProduceFrame());
      assert(flow.Finish(k).has_value());
      ReleaseShowLock();
    }
    void ResolveUnbind() {
      unbinding = false;
      binding_serial = 0;
      if (zan::ShouldReleaseShowLockOnUnbindDone(preparing, CanProduceFrame()))
        ReleaseShowLock();
    }
    void Park() {
      ReleaseShowLock();
      parked = true;
    }
    void Lost() {
      ReleaseShowLock();
      flow = {};
      unbinding = false;
      dirty = true;
    }
    void OnCompositingShuttingDown() {
      ReleaseShowLock();
      dirty = true;
      ++wake_calls;
    }
    void SyncDetach() { ReleaseShowLock(); }
    void RebindHidden() { ReleaseShowLock(); }
  };

  // 1) Normal pre-show: hidden root_layer makes layer_visible == false before
  //    ShowInactive(); Prepare() still acquires lock & dispatches draw,
  //    ShowInactive visibility callback does not dirty/rebind, ResolveDraw
  //    installs texture and releases lock.
  {
    FakePreShowSurface s;
    assert(!s.layer_visible && !s.compositor_visible);
    assert(!s.Showing() && !s.CanProduceFrame());
    s.Prepare(/*has_host=*/true, /*start_draw=*/true, /*start_unbind=*/false);
    assert(s.preparing && s.show_lock_held && s.flow.busy());
    assert(s.CanProduceFrame() && !s.Showing());
    s.layer_visible = true;
    s.compositor_visible = true;
    s.OnCompositorVisibilityChanged(true);
    assert(!s.dirty && s.wake_calls == 0);
    s.ResolveDraw({1, 2, 1, 3, 0});
    assert(!s.preparing && !s.show_lock_held && !s.flow.busy());
    assert(s.Showing() && s.CanProduceFrame());
  }

  // 2) Fail-open guard: Prepare() tick produces no in-flight draw or unbind ->
  //    immediately releases show_lock without waiting 16ms.
  {
    FakePreShowSurface s;
    s.Prepare(/*has_host=*/true, /*start_draw=*/false, /*start_unbind=*/false);
    assert(!s.preparing && !s.show_lock_held && !s.flow.busy());
  }

  // 3) Unbind in flight during Prepare(): holds lock until unbind finishes;
  //    stays held if still preparing & producible, releases if detached/parked.
  {
    FakePreShowSurface s;
    s.Prepare(/*has_host=*/true, /*start_draw=*/false, /*start_unbind=*/true);
    assert(s.preparing && s.show_lock_held && s.unbinding);
    s.ResolveUnbind();
    assert(s.preparing && s.show_lock_held && !s.unbinding);
    s.unbinding = true;
    s.has_parent = false;
    s.ResolveUnbind();
    assert(!s.preparing && !s.show_lock_held);
  }

  // 3b) Target region changed inside Prepare()'s synchronous Tick() (e.g.
  //     Settings -> hide -> Cmd+T at same host size): Packet() sets dirty=true
  //     (NeedsBind()==true) and schedules async rebind without starting a draw.
  //     Prepare() must keep show_lock held instead of releasing it early.
  {
    FakePreShowSurface s;
    s.Prepare(/*has_host=*/true, /*start_draw=*/false, /*start_unbind=*/false,
              /*target_rebind=*/true);
    assert(s.dirty && s.preparing && s.show_lock_held && !s.flow.busy() &&
           !s.unbinding);
    // Once rebind clears dirty and Tick() produces no draw, fail-open releases.
    s.dirty = false;
    assert(zan::ShouldReleaseShowLockAfterPrepareTick(
        s.preparing, s.flow.busy(), s.unbinding, s.dirty));
    s.ReleaseShowLock();
    assert(!s.preparing && !s.show_lock_held);
  }

  // 4) Park / Lost / ShuttingDown / Sync(nullptr) / Rebind(show=false) all
  //    unconditionally release show_lock.
  {
    FakePreShowSurface s;
    s.Prepare(true, true, false);
    assert(s.show_lock_held);
    s.Park();
    assert(!s.preparing && !s.show_lock_held);
  }
  {
    FakePreShowSurface s;
    s.Prepare(true, true, false);
    assert(s.show_lock_held);
    s.Lost();
    assert(!s.preparing && !s.show_lock_held);
  }
  {
    FakePreShowSurface s;
    s.Prepare(true, true, false);
    assert(s.show_lock_held);
    s.OnCompositingShuttingDown();
    assert(!s.preparing && !s.show_lock_held);
  }
  {
    FakePreShowSurface s;
    s.Prepare(true, true, false);
    assert(s.show_lock_held);
    s.SyncDetach();
    assert(!s.preparing && !s.show_lock_held);
  }
  {
    FakePreShowSurface s;
    s.Prepare(true, true, false);
    assert(s.show_lock_held);
    s.RebindHidden();
    assert(!s.preparing && !s.show_lock_held);
  }

  // 5) Visibility change when not preparing (or hiding) still wakes/dirties.
  {
    FakePreShowSurface s;
    s.parked = false;
    s.binding_serial = 0;
    s.OnCompositorVisibilityChanged(true);
    assert(s.dirty && s.wake_calls == 1);
  }
  {
    FakePreShowSurface s;
    s.Prepare(true, true, false);
    s.OnCompositorVisibilityChanged(false);
    assert(s.dirty && s.wake_calls == 1);
  }

  // 6) Windows Remote GPU pre-show cloak policy helpers.
  assert(zan::kWinRemotePreShowCloakTimeoutMs > 0);
  assert(zan::ShouldKeepPreShowCloakOnDirtyResolve(true, true, true));
  assert(!zan::ShouldKeepPreShowCloakOnDirtyResolve(false, true, true));
  assert(!zan::ShouldKeepPreShowCloakOnDirtyResolve(true, false, true));
  assert(!zan::ShouldKeepPreShowCloakOnDirtyResolve(true, true, false));

  assert(zan::ShouldReleasePreShowCloakAfterTick(true, false, false, false));
  assert(!zan::ShouldReleasePreShowCloakAfterTick(false, false, false, false));
  assert(!zan::ShouldReleasePreShowCloakAfterTick(true, true, false, false));
  assert(!zan::ShouldReleasePreShowCloakAfterTick(true, false, true, false));
  assert(!zan::ShouldReleasePreShowCloakAfterTick(true, false, false, true));
}
