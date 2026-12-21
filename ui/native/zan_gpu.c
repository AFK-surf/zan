#include "zan_gpu_api.h"
#include "iv_gpu.h"
#include "pion_gpu_host.h"

_Static_assert(ZAN_MAX_FRAME == IV_MAX_BYTES, "wire limits must match");

static void* create(void* device, void* queue, uint64_t epoch) {
  iv_gpu_device d = {sizeof(d), IV_WIRE_V1, 0, IV_GPU_METAL, epoch,
                     {.metal = {device, queue}}};
  iv_gpu* gpu = NULL;
  return iv_gpu_create(&d, &gpu) == IV_OK ? gpu : NULL;
}

static bool encode(void* gpu, ZanLease key, void* buffer, void* target,
                   const uint8_t* bytes, size_t length) {
  if (!length || length > IV_MAX_BYTES || !key.serial || key.slot >= IV_SLOTS ||
      iv_gpu_bind(gpu, key.surface, key.generation) != IV_OK)
    return false;
  iv_gpu_pass pass = {sizeof(pass), IV_GPU_METAL, key.surface, key.slot, 0,
                      {.metal = {buffer, target, NULL}}};
  iv_gpu_lease actual;
  if (iv_gpu_encode(gpu, &pass, bytes, length, &actual) != IV_OK)
    return false;
  if (actual.serial != key.serial || actual.epoch != key.epoch ||
      actual.generation != key.generation) {
    iv_gpu_retire(gpu, &actual);
    return false;
  }
  return true;
}

static bool retire(void* gpu, ZanLease k) {
  iv_gpu_lease lease = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  return iv_gpu_retire(gpu, &lease) == IV_OK;
}

static bool unbind(void* gpu, ZanLease k) {
  return iv_gpu_unbind(gpu, k.surface, k.generation) == IV_OK;
}

static bool settling(void* gpu, uint32_t surface) {
  return iv_gpu_settling(gpu, surface) != 0;
}

static bool destroy(void* gpu) {
  return iv_gpu_destroy(gpu) == IV_OK;
}

const ZanGpuApi* zan_gpu_v1(void) {
  static const ZanGpuApi api = {create, encode, retire, unbind, settling, destroy};
  return &api;
}

// What a host that returns reports lets the UI ask of the device. zan_remote.m
// grants the UI the same set (`ZAN_REMOTE_DEVICE_CAPS`).
_Static_assert(ZAN_MAX_REPORT == IV_REPORT_MAX, "report limits must match");

static void* create2(void* device, void* queue, uint64_t epoch) {
  iv_gpu_device d = {sizeof(d), IV_WIRE_V2,
                     IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D,
                     IV_GPU_METAL, epoch, {.metal = {device, queue}},
                     pion_gpu_host_api_v1()};
  iv_gpu* gpu = NULL;
  return iv_gpu_create(&d, &gpu) == IV_OK ? gpu : NULL;
}

static size_t take_report(void* gpu, uint8_t* dst, size_t capacity) {
  return iv_gpu_take_report(gpu, dst, capacity);
}

const ZanGpuApi2* zan_gpu_v2(void) {
  static const ZanGpuApi2 api = {
      sizeof(ZanGpuApi2),
      {create2, encode, retire, unbind, settling, destroy},
      take_report};
  return &api;
}
