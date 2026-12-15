#ifndef GPU_IPC_SERVICE_ZAN_ZAN_GPU_API_H_
#define GPU_IPC_SERVICE_ZAN_ZAN_GPU_API_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ZanLease {
  uint64_t epoch, generation, serial;
  uint32_t surface, slot;
#ifdef __cplusplus
  bool operator==(const ZanLease&) const = default;
#endif
} ZanLease;

enum { ZAN_MAX_FRAME = 8 * 1024 * 1024 };

typedef struct {
  void* (*create)(void* device, void* queue, uint64_t epoch);
  bool (*encode)(void* gpu, ZanLease key, void* buffer, void* target,
                 const uint8_t* bytes, size_t length);
  bool (*retire)(void* gpu, ZanLease key);
  bool (*unbind)(void* gpu, ZanLease key);
  bool (*settling)(void* gpu, uint32_t surface);
  bool (*destroy)(void* gpu);
} ZanGpuApi;

#ifdef __cplusplus
template <typename Client>
constexpr bool ZanAllowed(Client client, bool enabled) {
  return enabled && client == Client::kBrowser;
}
#endif

#endif
