#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_RECEIPT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_RECEIPT_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

#include "zan_remote_api.h"

namespace zan {

// Hold only the requested surface's first candidate until presentation or
// abandonment. Invar must see presented() before retire(), even if Viz has
// already returned the texture. A redraw can submit the same texture again.
class RemoteReceipt {
 public:
  bool waiting() const { return key_.serial != 0; }

  void Begin(ZanRemoteLease key) { key_ = key; }

  void Submitted(uint32_t token) {
    if (waiting() && token && !released_) {
      tokens_[next_] = token;
      next_ = (next_ + 1) % tokens_.size();
    }
  }

  bool Matches(uint32_t token) const {
    return token && std::ranges::find(tokens_, token) != tokens_.end();
  }

  bool DeferRelease(ZanRemoteLease key) {
    if (!waiting() || key_.epoch != key.epoch ||
        key_.generation != key.generation || key_.serial != key.serial ||
        key_.surface != key.surface || key_.slot != key.slot)
      return false;
    released_ = true;
    return true;
  }

  template <class Api>
  void Finish(const Api& api, bool presented, uint64_t& ticket) {
    auto old = std::exchange(*this, {});
    if (!old.waiting())
      return;
    if (presented && ticket && api.presented(old.key_) == ticket)
      ticket = 0;
    if (old.released_)
      api.retire(old.key_, 0);
  }

 private:
  ZanRemoteLease key_ = {};
  std::array<uint32_t, 8> tokens_ = {};
  std::size_t next_ = 0;
  bool released_ = false;
};

}  // namespace zan

#endif
