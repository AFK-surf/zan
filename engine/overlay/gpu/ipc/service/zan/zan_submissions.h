#ifndef GPU_IPC_SERVICE_ZAN_ZAN_SUBMISSIONS_H_
#define GPU_IPC_SERVICE_ZAN_ZAN_SUBMISSIONS_H_

#include <map>
#include <type_traits>
#include <utility>

#include "gpu/ipc/service/zan/zan_gpu_api.h"

namespace gpu {

// Platform-independent submission tracker shared by macOS Metal and Windows
// D3D11 GPU services. Mailbox ownership may end before completion. Keep both
// the representation and lease alive until the submission has finished,
// including on cancellation.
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

  // `completed`: either a bool (synchronous backends such as D3D11 immediate
  // context) or a predicate `bool(const Slot&)` evaluated against the finished
  // slot (asynchronous backends such as Metal command buffers).
  // `report`: the device's pending report, taken once the buffer has finished
  // so that it covers this frame's operations. It goes back with every
  // completion, delivered or not: the UI reads reports in the order taken.
  template <class Completed>
    requires(std::is_same_v<std::remove_cvref_t<Completed>, bool> ||
             std::is_invocable_r_v<bool, Completed, const Slot&>)
  bool Finish(const Box& box,
              Completed&& completed,
              auto retire,
              auto settling,
              auto report) {
    auto node = slots_.extract(box);
    if (node.empty())
      return false;
    auto& slot = node.mapped();
    bool ok = owned_.contains(box);
    if (ok) {
      if constexpr (std::is_same_v<std::remove_cvref_t<Completed>, bool>) {
        ok = completed;
      } else {
        ok = completed(slot);
      }
    }
    slot.write->End(ok);
    slot.write.reset();
    // The GPU backend has finished with the target. Viz owns a separate read
    // lifetime: keep the mailbox unavailable, but never pin the encoder
    // generation.
    bool retired = retire(slot.key);
    bool deliver = ok && retired && !slot.cancelled && slot.client.is_connected();
    if (deliver)
      owned_.at(box) = slot.key;
    else if (!ok || !retired)
      Forget(box);
    slot.client->Done(deliver, deliver && settling(slot.key.surface), report());
    return retired;
  }

  bool Drain(auto retire, auto wait) {
    bool ok = true;
    for (auto& [box, slot] : slots_) {
      wait(slot);
      slot.write->End(false);
      if (!retire(slot.key))
        ok = false;
    }
    slots_.clear();
    owned_.clear();
    return ok;
  }

  bool Drain(auto retire) {
    return Drain(std::move(retire), [](Slot&) {});
  }

  bool DrainActiveEpoch(auto retire) {
    bool ok = true;
    for (auto& [box, slot] : slots_) {
      slot.write->End(false);
      if (!retire(slot.key))
        ok = false;
    }
    slots_.clear();
    for (auto it = owned_.begin(); it != owned_.end();) {
      if (it->second.serial != 0)
        it = owned_.erase(it);
      else
        ++it;
    }
    return ok;
  }

 private:
  std::map<Box, ZanLease> owned_;
  std::map<Box, Slot> slots_;
};

}  // namespace gpu

#endif
