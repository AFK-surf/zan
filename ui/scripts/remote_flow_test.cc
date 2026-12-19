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
}
