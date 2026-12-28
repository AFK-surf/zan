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

// `zan_gpu_v2`: the same calls on a device that also runs what the UI's
// custom shaders, layer renders, meshes and 3D passes ask of it. After each
// encode the host takes the device's report (at most ZAN_MAX_REPORT bytes, 0:
// none) and returns it to the UI with that frame's completion. A library
// without the symbol is driven through `zan_gpu_v1` and grants none of these.
enum { ZAN_MAX_REPORT = 8192 };

typedef struct {
  uint32_t struct_size;
  ZanGpuApi calls;
  size_t (*take_report)(void* gpu, uint8_t* dst, size_t capacity);
} ZanGpuApi2;

#ifdef __cplusplus
template <typename Client>
constexpr bool ZanAllowed(Client client) {
  return client == Client::kBrowser;
}
#endif

#endif
