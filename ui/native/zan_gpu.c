#include "zan_gpu_api.h"
#include "iv_gpu.h"
#include "pion_gpu_host.h"

#include <stdlib.h>

_Static_assert(ZAN_MAX_FRAME == IV_MAX_BYTES, "wire limits must match");

typedef struct {
  iv_gpu* gpu;
  uint64_t epoch;
  uint32_t max_abi;
  uint32_t caps;
} ZanMacGpu;

static void* create_device(void* device, void* queue, uint64_t epoch,
                           uint32_t max_abi, uint32_t caps,
                           const void* gpu3d_api) {
  iv_gpu_device d = {sizeof(d), max_abi, caps, IV_GPU_METAL, epoch,
                     {.metal = {device, queue}}, gpu3d_api};
  iv_gpu* gpu = NULL;
  if (iv_gpu_create(&d, &gpu) != IV_OK || !gpu)
    return NULL;
  ZanMacGpu* handle = (ZanMacGpu*)calloc(1, sizeof(ZanMacGpu));
  if (!handle) {
    iv_gpu_destroy(gpu);
    return NULL;
  }
  handle->gpu = gpu;
  handle->epoch = epoch;
  handle->max_abi = max_abi;
  handle->caps = caps;
  return handle;
}

static void* create(void* device, void* queue, uint64_t epoch) {
  return create_device(device, queue, epoch, IV_WIRE_V1, 0, NULL);
}

static bool encode(void* handle, ZanLease key, void* buffer, void* target,
                   const uint8_t* bytes, size_t length) {
  ZanMacGpu* m = (ZanMacGpu*)handle;
  if (!m || !m->gpu || !bytes || !length || length > IV_MAX_BYTES ||
      !key.serial || key.slot >= IV_SLOTS || key.epoch != m->epoch)
    return false;
  iv_frame inspected = {0};
  inspected.struct_size = sizeof(inspected);
  if (iv_wire_inspect(bytes, length, &inspected) != IV_OK ||
      inspected.abi_version < IV_WIRE_V1 || inspected.abi_version > m->max_abi ||
      (inspected.capabilities & ~m->caps) != 0 ||
      inspected.epoch != key.epoch || inspected.surface != key.surface ||
      inspected.slot != key.slot || inspected.generation != key.generation ||
      inspected.serial != key.serial)
    return false;
  if (iv_gpu_bind(m->gpu, key.surface, key.generation) != IV_OK)
    return false;
  iv_gpu_pass pass = {sizeof(pass), IV_GPU_METAL, key.surface, key.slot, 0,
                      {.metal = {buffer, target, NULL}}};
  iv_gpu_lease actual;
  if (iv_gpu_encode(m->gpu, &pass, bytes, length, &actual) != IV_OK)
    return false;
  if (actual.serial != key.serial || actual.epoch != key.epoch ||
      actual.generation != key.generation || actual.surface != key.surface ||
      actual.slot != key.slot) {
    iv_gpu_retire(m->gpu, &actual);
    return false;
  }
  return true;
}

static bool retire(void* handle, ZanLease k) {
  ZanMacGpu* m = (ZanMacGpu*)handle;
  if (!m || !m->gpu || k.epoch != m->epoch)
    return false;
  iv_gpu_lease lease = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  return iv_gpu_retire(m->gpu, &lease) == IV_OK;
}

static bool unbind(void* handle, ZanLease k) {
  ZanMacGpu* m = (ZanMacGpu*)handle;
  if (!m || !m->gpu || k.epoch != m->epoch)
    return false;
  return iv_gpu_unbind(m->gpu, k.surface, k.generation) == IV_OK;
}

static bool settling(void* handle, uint32_t surface) {
  ZanMacGpu* m = (ZanMacGpu*)handle;
  if (!m || !m->gpu)
    return false;
  return iv_gpu_settling(m->gpu, surface) != 0;
}

static bool destroy(void* handle) {
  ZanMacGpu* m = (ZanMacGpu*)handle;
  if (!m)
    return false;
  if (!m->gpu) {
    free(m);
    return true;
  }
  if (iv_gpu_destroy(m->gpu) != IV_OK)
    return false;
  m->gpu = NULL;
  free(m);
  return true;
}

const ZanGpuApi* zan_gpu_v1(void) {
  static const ZanGpuApi api = {create, encode, retire, unbind, settling, destroy};
  return &api;
}

// What a host that returns reports lets the UI ask of the device. zan_remote.m
// grants the UI the same set (`ZAN_REMOTE_DEVICE_CAPS`).
_Static_assert(ZAN_MAX_REPORT == IV_REPORT_MAX, "report limits must match");

static void* create2(void* device, void* queue, uint64_t epoch) {
  return create_device(device, queue, epoch, IV_WIRE_V2,
                       IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D,
                       pion_gpu_host_api_v1());
}

static size_t take_report(void* handle, uint8_t* dst, size_t capacity) {
  ZanMacGpu* m = (ZanMacGpu*)handle;
  if (!m || !m->gpu)
    return 0;
  return iv_gpu_take_report(m->gpu, dst, capacity);
}

const ZanGpuApi2* zan_gpu_v2(void) {
  static const ZanGpuApi2 api = {
      sizeof(ZanGpuApi2),
      {create2, encode, retire, unbind, settling, destroy},
      take_report};
  return &api;
}
