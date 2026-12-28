#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_POOL_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_POOL_H_

#include <stddef.h>
#include <stdint.h>

#include <deque>
#include <utility>

#include "zan_remote_api.h"

namespace zan {

// Two scanout buffers, one each for Viz, cc and Metal, plus one spare.
// Allocate on demand. A full pool stalls draws until a release is acknowledged.
constexpr size_t kMaxRemoteBuffers = 6;

template <class Image, class Token>
class RemoteBufferPool {
 public:
  struct Buffer {
    uint64_t id = 0;
    Image image = {};
    Token token = {};
    ZanRemoteLease lease = {};
    bool in_use = false;
  };

  Buffer* Acquire(auto create) {
    for (auto& buffer : buffers_) {
      if (!buffer.in_use) {
        buffer.in_use = true;
        return &buffer;
      }
    }
    if (buffers_.size() >= kMaxRemoteBuffers)
      return nullptr;
    auto& buffer = buffers_.emplace_back();
    if (!create(buffer)) {
      buffers_.pop_back();
      return nullptr;
    }
    buffer.id = next_id_++;
    buffer.in_use = true;
    return &buffer;
  }

  Buffer* FindInUse(uint64_t id, ZanRemoteLease lease) {
    for (auto& buffer : buffers_) {
      const auto& key = buffer.lease;
      if (buffer.id == id && buffer.in_use && key.epoch == lease.epoch &&
          key.generation == lease.generation && key.serial == lease.serial &&
          key.surface == lease.surface && key.slot == lease.slot)
        return &buffer;
    }
    return nullptr;
  }

  bool ReleaseBuffer(uint64_t id, ZanRemoteLease lease, Token token) {
    auto* buffer = FindInUse(id, lease);
    if (!buffer)
      return false;
    buffer->token = std::move(token);
    buffer->in_use = false;
    buffer->lease = {};
    return true;
  }

  void Clear() { buffers_.clear(); }

 private:
  uint64_t next_id_ = 1;
  std::deque<Buffer> buffers_;
};

}  // namespace zan

#endif
