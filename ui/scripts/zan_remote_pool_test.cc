#include <array>
#include <cassert>
#include <cstdio>
#include <deque>
#include <memory>

#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "chrome/browser/ui/zan/zan_remote_pool.h"
#include "chrome/browser/ui/zan/zan_remote_receipt.h"

namespace {

using Pool = zan::RemoteBufferPool<std::shared_ptr<int>, int>;
using Lease = ZanRemoteLease;

bool Create(Pool::Buffer& buffer) {
  buffer.image = std::make_shared<int>(1);
  buffer.token = 1;
  return true;
}

void TestScanout(unsigned held) {
  Pool pool;
  zan::RemoteFlow<int> flow;
  std::deque<Pool::Buffer*> visible;
  std::array<bool, 3> leased{};
  for (unsigned i = 0; i < 20; ++i) {
    const Lease key{1, 1, i + 1, 1, i % 3};
    assert(!leased[key.slot]);
    leased[key.slot] = true;
    assert(flow.Push(key, i == 0, i, 0, 0));
    auto* buffer = pool.Acquire(Create);
    assert(buffer);
    for (auto* old : visible)
      assert(old->image != buffer->image);
    buffer->lease = flow.Start().key;
    assert(flow.Finish(key));
    leased[key.slot] = false;
    visible.push_back(buffer);
    if (visible.size() > held) {
      auto* old = visible.front();
      visible.pop_front();
      assert(pool.ReleaseBuffer(old->id, old->lease, 2));
    }
  }
  assert(visible.size() == held);
}

void TestBackpressure() {
  static_assert(zan::kMaxRemoteBuffers == 6);
  Pool pool;
  assert(!pool.Acquire([](Pool::Buffer&) { return false; }));
  zan::RemoteFlow<int> flow;
  std::array<Pool::Buffer*, zan::kMaxRemoteBuffers> buffers{};
  for (unsigned i = 0; i < buffers.size(); ++i) {
    buffers[i] = pool.Acquire(Create);
    assert(buffers[i]);
    assert(flow.Push({1, 1, i + 1, 1, i % 3}, i == 0, i, 0, 0));
    buffers[i]->lease = flow.Start().key;
    assert(flow.Finish(buffers[i]->lease));
  }
  for (unsigned i = 0; i < 3; ++i) {
    assert(flow.Push({1, 1, i + 7, 1, i}, false, i, 0, 0));
    assert(!pool.Acquire([](Pool::Buffer&) { assert(false); return true; }));
    assert(flow.ready() && !flow.busy());
  }
  auto* old = buffers[3];
  const auto id = old->id;
  const auto key = old->lease;
  assert(!pool.ReleaseBuffer(id, buffers[0]->lease, 90));
  assert(!pool.ReleaseBuffer(buffers[0]->id, key, 91));
  assert(pool.ReleaseBuffer(id, key, 42));
  assert(!pool.ReleaseBuffer(id, key, 92));
  auto* next = pool.Acquire(Create);
  assert(next == old && next->token == 42);
  next->lease = flow.Start().key;
  assert(next->lease.serial == 7 && flow.busy());
  assert(!pool.ReleaseBuffer(id, key, 93));
  assert(next->in_use && next->token == 42);
  assert(pool.FindInUse(id, next->lease) == next);
  assert(!pool.FindInUse(id, {2, 1, 7, 1, 0}));
  assert(!pool.FindInUse(id, {1, 2, 7, 1, 0}));
  assert(!pool.FindInUse(id, {1, 1, 7, 2, 0}));
  assert(!pool.FindInUse(id, {1, 1, 7, 1, 1}));
}

void TestRebind() {
  Pool pool;
  auto* old = pool.Acquire(Create);
  const Lease key{1, 1, 1, 1, 0};
  old->lease = key;
  const auto id = old->id;
  const auto retained = old->image;
  pool.Clear();
  auto* fresh = pool.Acquire(Create);
  fresh->lease = {1, 2, 1, 1, 0};
  assert(fresh->id > id && fresh->image != retained);
  assert(!pool.ReleaseBuffer(id, key, 55));
  assert(!pool.ReleaseBuffer(fresh->id, key, 55));
  assert(fresh->in_use && fresh->token == 1);
}

void TestReceipt() {
  Pool pool;
  auto* buffer = pool.Acquire(Create);
  const Lease key{1, 1, 1, 1, 0};
  buffer->lease = key;
  zan::RemoteReceipt receipt;
  receipt.Begin(key);
  static int retired = 0;
  ZanRemoteApi api{};
  api.retire = [](Lease, int canceled) { assert(!canceled); ++retired; };
  api.presented = [](Lease) { assert(!retired); return uint64_t{7}; };
  uint64_t ticket = 7;
  assert(pool.ReleaseBuffer(buffer->id, key, 3));
  assert(receipt.DeferRelease(key) && !retired);
  receipt.Finish(api, true, ticket);
  assert(!ticket && retired == 1);
}

}  // namespace

int main() {
  for (unsigned held = 3; held <= 5; ++held)
    TestScanout(held);
  TestBackpressure();
  TestRebind();
  TestReceipt();
  puts("zan_remote_pool_test: PASS 20 frames per hold depth (3-5), pressure, reuse, rebind, receipt");
}
