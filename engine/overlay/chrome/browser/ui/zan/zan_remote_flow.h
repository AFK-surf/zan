#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_FLOW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_FLOW_H_

#include <deque>
#include <utility>

#include "zan_remote_api.h"

namespace zan {

// A host tick can produce one packet for every surface. A slow surface may
// queue its two remaining leases, but only one draw awaits a reply at a time.
template <class Packet>
class RemoteFlow {
 public:
  struct Frame {
    ZanRemoteLease key;
    Packet packet;
  };

  bool Push(ZanRemoteLease key, bool full, Packet packet) {
    if (pending_.size() >= 2 || !key.serial || !key.generation ||
        !key.epoch || !key.surface || key.slot >= 3)
      return false;
    if (busy() && active_.slot == key.slot)
      return false;
    for (const auto& frame : pending_) {
      if (frame.key.slot == key.slot)
        return false;
    }
    if (last_.serial) {
      if (key.epoch != last_.epoch || key.surface != last_.surface ||
          key.generation != last_.generation || key.serial != last_.serial + 1)
        return false;
    } else if (!full || key.serial != 1) {
      return false;
    }
    last_ = key;
    pending_.push_back({key, std::move(packet)});
    return true;
  }

  bool ready() const { return !busy() && !pending_.empty(); }
  bool busy() const { return active_.serial != 0; }

  Frame Start() {
    auto frame = std::move(pending_.front());
    pending_.pop_front();
    active_ = frame.key;
    return frame;
  }

  bool Finish(ZanRemoteLease key) {
    if (!busy() || key.epoch != active_.epoch ||
        key.generation != active_.generation || key.serial != active_.serial ||
        key.surface != active_.surface || key.slot != active_.slot)
      return false;
    active_ = {};
    return true;
  }

  void DiscardPending(auto retire) {
    for (auto& frame : pending_)
      retire(frame.key);
    pending_.clear();
    last_ = {};
  }

 private:
  ZanRemoteLease last_ = {};
  ZanRemoteLease active_ = {};
  std::deque<Frame> pending_;
};

}  // namespace zan

#endif
