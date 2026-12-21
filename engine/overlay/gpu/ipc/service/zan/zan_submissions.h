#ifndef GPU_IPC_SERVICE_ZAN_ZAN_SUBMISSIONS_H_
#define GPU_IPC_SERVICE_ZAN_ZAN_SUBMISSIONS_H_

#import <Metal/Metal.h>

#include <map>
#include <utility>

#include "gpu/ipc/service/zan/zan_gpu_api.h"

namespace gpu {

// Mailbox ownership may end before completion. Keep both the representation
// and lease alive until the buffer has finished, including on cancellation.
template <class Box, class Slot>
class ZanSubmissions {
 public:
  void Register(const Box& box) { owned_.try_emplace(box); }

  bool Available(const Box& box) const {
    auto it = owned_.find(box);
    return it != owned_.end() && !it->second.serial && !slots_.contains(box);
  }

  void Add(const Box& box, Slot slot) {
    slots_.emplace(box, std::move(slot));
  }

  void Forget(const Box& box) {
    owned_.erase(box);
    if (auto it = slots_.find(box); it != slots_.end())
      it->second.cancelled = true;
  }

  bool Release(const Box& box, ZanLease key) {
    if (auto it = slots_.find(box); it != slots_.end()) {
      if (it->second.key != key)
        return false;
      it->second.cancelled = true;
      return true;
    }
    auto it = owned_.find(box);
    if (it == owned_.end() || (it->second.serial && it->second != key))
      return false;
    it->second = {};
    return true;
  }

  // `report`: the device's pending report, taken once the buffer has finished
  // so that it covers this frame's operations. It goes back with every
  // completion, delivered or not: the UI reads reports in the order taken.
  bool Finish(const Box& box, auto retire, auto settling, auto report) {
    auto node = slots_.extract(box);
    if (node.empty())
      return false;
    auto& slot = node.mapped();
    bool ok = owned_.contains(box) &&
              slot.buffer.status == MTLCommandBufferStatusCompleted;
    slot.write->End(ok);
    slot.write.reset();
    // Metal has finished with the target. Viz owns a separate read lifetime:
    // keep the mailbox unavailable, but never pin the encoder generation.
    bool retired = retire(slot.key);
    bool deliver = ok && retired && !slot.cancelled && slot.client.is_connected();
    if (deliver)
      owned_.at(box) = slot.key;
    else if (!ok || !retired)
      Forget(box);
    slot.client->Done(deliver, deliver && settling(slot.key.surface), report());
    return retired;
  }

  bool Drain(auto retire) {
    bool ok = true;
    for (auto& [box, slot] : slots_) {
      [slot.buffer waitUntilCompleted];
      slot.write->End(false);
      if (!retire(slot.key))
        ok = false;
    }
    slots_.clear();
    owned_.clear();
    return ok;
  }

 private:
  std::map<Box, ZanLease> owned_;
  std::map<Box, Slot> slots_;
};

}  // namespace gpu

#endif
