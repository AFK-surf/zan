#include "zan_gpu_api.h"
#include "iv_gpu.h"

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
