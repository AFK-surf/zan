"""Mock host. Run the compositor observer with reordered Viz and GPU events."""

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced

MOCK = r"""
#include <cassert>
#include <cstdio>
#include <functional>
#include <iostream>
#define VLOG(x) if (false) std::clog
#include <vector>
#include "chrome/browser/ui/zan/zan_remote_receipt.h"
#include "chrome/browser/ui/zan/zan_peek_rail_policy.h"
#define FROM_HERE 0
#define CHECK assert
template<class T> using raw_ptr = T*;
namespace gpu { using SyncToken = unsigned; }
namespace gfx {
struct PresentationFeedback {
  bool bad = false;
  struct Stamp { bool empty = false; bool is_null() const { return empty; } } timestamp;
  bool failed() const { return bad; }
};
}
namespace viz {
struct LocalSurfaceId {
  int value = 0;
  bool is_valid() const { return value > 0; }
  bool operator==(const LocalSurfaceId&) const = default;
};
struct Resource {
  std::shared_ptr<int> image;
  unsigned sync;
  auto shared_image() const { return image; }
  unsigned sync_token() const { return sync; }
};
struct CompositorFrame {
  struct { unsigned frame_token; } metadata;
  std::vector<Resource> resource_list;
};
}
namespace ui {
struct Compositor;
struct CompositorObserver {
  virtual ~CompositorObserver() = default;
  virtual void OnDidPresentCompositorFrame(Compositor*, uint32_t,
                                          const gfx::PresentationFeedback&) = 0;
  virtual void OnCompositorVisibilityChanging(Compositor*, bool) = 0;
  virtual void OnCompositingShuttingDown(Compositor*) = 0;
};
struct Compositor {
  CompositorObserver* observer = nullptr;
  viz::LocalSurfaceId source{33};
  bool visible = true;
  bool IsVisible() { return visible; }
  auto local_surface_id_from_parent() const { return source; }
  void Tell(uint32_t token, bool failed = false, bool empty = false) {
    if (observer)
      observer->OnDidPresentCompositorFrame(this, token, {failed, {empty}});
  }
};
struct LayerWithExternalTexture {
  Compositor* compositor;
  bool visible = true;
  bool IsVisible() { return visible; }
  auto GetCompositor() { return compositor; }
};
}
namespace base {
struct RepeatingClosure : std::function<void()> { using std::function<void()>::function; void Run() const { (*this)(); } };
template<class C, class O> struct ScopedObservation {
  O* observer;
  C* source = nullptr;
  void Observe(C* c) { assert(!source && !c->observer); source = c; c->observer=observer; }
  void Reset() { if (source) source->observer = nullptr; source = nullptr; }
};
int Milliseconds(int t) { return t; }
struct OneShotTimer {
  static inline RepeatingClosure expire;
  template<class T> void Start(int, int, T* p, void(T::*fn)()) {
    expire = [=] { (p->*fn)(); };
  }
  void Stop() { expire = {}; }
};
struct SingleThreadTaskRunner {
  static inline std::vector<RepeatingClosure> tasks;
  static SingleThreadTaskRunner* GetCurrentDefault() {
    static SingleThreadTaskRunner runner;
    return &runner;
  }
  void PostTask(int, RepeatingClosure cb) { tasks.push_back(cb); }
  static void Drain() { for (auto& cb : std::exchange(tasks, {})) cb(); }
};
}
namespace zan {
using Image = std::shared_ptr<int>;
using Lease = ZanRemoteLease;
"""

TEST = r"""
struct ZanInvarLoader {
  static ZanInvarLoader* RemoteIfLoaded() { static ZanInvarLoader loader; return &loader; }
};
struct RemoteHost {
  static RemoteHost& Get() { static RemoteHost host; return host; }
  int sync = 0, park = 0, watch = 0;
  void Sync(int, void*, int) { ++sync; }
  void Park(int) { ++park; }
  void Watch(int, base::RepeatingClosure) { ++watch; }
  bool Presented(int) { return true; }
};
}
namespace views { struct NativeViewHost {}; }
namespace zan {
@OWNER@
}
int main() {
  using namespace zan;
  auto* remote = ZanInvarLoader::RemoteIfLoaded();
  ZanInvarLoader local;
  SyncRemoteLayer(&local, 1, nullptr, 0);
  ParkRemoteLayer(&local, 1);
  WatchRemotePresentation(&local, 1, {});
  assert(!RemoteLayerPresented(&local, 1));
  SyncRemoteLayer(remote, 1, nullptr, 0);
  ParkRemoteLayer(remote, 0);
  ParkRemoteLayer(remote, 1);
  WatchRemotePresentation(remote, 1, {});
  assert(RemoteLayerPresented(remote, 1));
  assert(RemoteHost::Get().sync == 1 && RemoteHost::Get().park == 1 &&
         RemoteHost::Get().watch == 1);

  static uint64_t seq = 0, due = 0;
  static int presented = 0, retired = 0, canceled = 0, retried = 0;
  ZanRemoteApi api{};
  api.request = [](int) { return due = ++seq; };
  api.cancel = [](int, uint64_t ticket) { assert(ticket == due); due = 0; ++canceled; };
  api.presented = [](Lease k) {
    assert(k.surface == 1 && k.serial == 3 && k.slot == 2);
    ++presented;
    return std::exchange(due, uint64_t{0});
  };
  api.retire = [](Lease, int) { ++retired; };
  api.invalidate = [](int) { ++retried; };
  ui::Compositor c;
  ui::LayerWithExternalTexture layer{&c};
  Lease k{1, 2, 3, 1, 2};
  auto image = std::make_shared<int>(5);
  PeekRailMode mode;
  mode.OnAttached();
  RailPresentation* current = nullptr;
  auto sync = [&] {
    mode.SetRemotePresented(current && current->presented());
    mode.Sync(true);
  };
  {
    RailPresentation w(&api, 1, sync, []{});
    current = &w;
    auto begin = [&] { w.Begin(k, layer, image, 12, due); assert(w.waiting()); };
    auto submit = [&](unsigned token) { w.Submitted({33}, {{token}, {{image, 12}}}); };
    w.Begin(k, layer, image, 12, 0);
    assert(!w.waiting());
    begin();
    w.Submitted({22}, {{8}, {{image, 12}}});
    w.Submitted({33}, {{9}, {}});
    w.Submitted({33}, {{10}, {{image, 13}}});
    w.Submitted({33}, {{11}, {{std::make_shared<int>(5), 12}}});
    for (unsigned i = 8; i <= 11; ++i) c.Tell(i);
    assert(!presented && w.waiting());
    submit(12);
    assert(!w.DeferRelease({2,2,3,1,2}) && !w.DeferRelease({1,3,3,1,2}));
    assert(!w.DeferRelease({1,2,4,1,2}) && !w.DeferRelease({1,2,3,2,2}));
    assert(!w.DeferRelease({1,2,3,1,0}));
    assert(w.DeferRelease(k) && !retired && !presented);
    c.Tell(13);
    assert(!retired && !presented);
    c.Tell(12);
    assert(retired == 1 && presented == 1 && !w.waiting() && !mode.transparent());
    base::SingleThreadTaskRunner::Drain();
    assert(mode.transparent());
    w.Reset();
    base::SingleThreadTaskRunner::Drain();
    assert(!mode.transparent() && due == 2);
    k.epoch++;
    begin();
    submit(20);
    c.Tell(12);
    c.Tell(20, true);
    c.Tell(21);
    assert(!w.presented() && retried == 1 && presented == 1);
    begin();
    submit(22);
    c.Tell(22, false, true);
    assert(retried == 2 && !w.presented());
    begin();
    submit(23);
    c.observer->OnCompositorVisibilityChanging(&c, false);
    c.Tell(23);
    assert(retried == 3 && !w.presented());
    begin();
    submit(24);
    auto expire = base::OneShotTimer::expire;
    expire();
    c.Tell(24);
    assert(retried == 4 && !w.presented());
    begin();
    submit(25);
    c.source.value++;
    c.Tell(25);
    assert(!w.presented());
    c.source.value--;
    begin();
    submit(26);
    submit(27);
    c.Tell(26);
    assert(w.presented() && !w.DeferRelease(k));
    api.retire(k, 0);
    assert(retired == 2 && presented == 2);
    w.Reset();
    base::SingleThreadTaskRunner::Drain();
    assert(!mode.transparent());
    begin();
    submit(28);
    assert(w.DeferRelease(k));
    w.Reset();
    c.Tell(28);
    assert(!w.waiting() && retired == 3 && presented == 2);
    begin();
    submit(29);
    assert(w.DeferRelease(k));
  }
  current = nullptr;
  c.Tell(29);
  assert(!c.observer && canceled == 1 && retired == 4 && presented == 2);
  puts("remote_receipt_test: PASS owner isolation, quad identity, both release orders, failure, cancel, replay");
}
"""

if __name__ == "__main__":
    src = (ZAN_DIR / "zan_remote_gpu_mac.mm").read_text(encoding="utf-8")
    owner = "\n".join(extract_braced(src, name) for name in (
        "void SyncRemoteLayer(", "void ParkRemoteLayer(",
        "void WatchRemotePresentation(", "bool RemoteLayerPresented("))
    compile_and_run("#include <memory>\n" + MOCK +
                    extract_braced(src, "class RailPresentation final") + ";\n" +
                    TEST.replace("@OWNER@", owner), "remote_receipt_test")
