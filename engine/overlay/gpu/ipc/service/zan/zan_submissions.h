#ifndef GPU_IPC_SERVICE_ZAN_ZAN_SUBMISSIONS_H_
#define GPU_IPC_SERVICE_ZAN_ZAN_SUBMISSIONS_H_

#import <Metal/Metal.h>

#include <map>
#include <set>
#include <utility>

#include "gpu/ipc/service/zan/zan_gpu_api.h"

namespace gpu {

// Mailbox ownership may end before completion. Keep both the representation
// and lease alive until the buffer has finished, including on cancellation.
template <class Box, class Slot>
class ZanSubmissions {
 public:
  void Register(const Box& box) { owned_.insert(box); }

  bool Available(const Box& box) const {
    return owned_.contains(box) && !slots_.contains(box);
  }

  void Add(const Box& box, Slot slot) {
    slots_.emplace(box, std::move(slot));
  }

  bool Forget(const Box& box, auto retire) {
    owned_.erase(box);
    auto it = slots_.find(box);
    return it == slots_.end() || it->second.write ||
           Release(box, it->second.key, retire);
  }

  bool Release(const Box& box, ZanLease key, auto retire) {
    auto it = slots_.find(box);
    if (it == slots_.end() || it->second.key != key || it->second.cancelled)
      return false;
    if (it->second.write) {
      it->second.cancelled = true;
      return true;
    }
    if (!retire(key))
      return false;
    slots_.erase(it);
    return true;
  }

  bool Finish(const Box& box, auto retire, auto settling) {
    auto& slot = slots_.at(box);
    // Completed implies scheduled even if a scheduled handler is still running.
    bool ok = owned_.contains(box) &&
              slot.buffer.status == MTLCommandBufferStatusCompleted;
    slot.write->End(ok);
    slot.write.reset();
    bool deliver = ok && !slot.cancelled && slot.client.is_connected();
    slot.cancelled = false;
    slot.client->Done(deliver, deliver && settling(slot.key.surface));
    slot.client.reset();
    if (!ok)
      return Forget(box, retire);
    return deliver || Release(box, slot.key, retire);
  }

  bool Drain(auto retire) {
    for (auto& [box, slot] : slots_) {
      if (slot.write) {
        [slot.buffer waitUntilCompleted];
        slot.write->End(false);
      }
      if (!retire(slot.key))
        return false;
    }
    slots_.clear();
    owned_.clear();
    return true;
  }

 private:
  std::set<Box> owned_;
  std::map<Box, Slot> slots_;
};

}  // namespace gpu

#endif
