#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include "iv_gpu.h"
#include "pion_gpu_host.h"
#include "zan_gpu_win_api.h"
#include "zan_win_gpu_budget.h"

static_assert(static_cast<size_t>(ZAN_MAX_FRAME) == static_cast<size_t>(IV_MAX_BYTES),
              "wire limits must match");
static_assert(static_cast<size_t>(ZAN_MAX_REPORT) == static_cast<size_t>(IV_REPORT_MAX),
              "report limits must match");
static_assert(kZanWinGpuLiveBytes >= static_cast<uint64_t>(IV_GPU_LIVE_BYTES) &&
                  kZanWinGpuLiveBytes <= static_cast<uint64_t>(IV_GPU_LIVE_BYTES_MAX),
              "Windows GPU live_bytes budget must stay within [IV_GPU_LIVE_BYTES, IV_GPU_LIVE_BYTES_MAX]");
static_assert(sizeof(iv_gpu_device) >=
                  offsetof(iv_gpu_device, live_bytes) + sizeof(iv_gpu_device::live_bytes),
              "iv_gpu_device.struct_size must cover live_bytes");

#ifdef IV_D3D11_TEST
extern "C" void iv_d3d11_test_fault(int at, long hr);
#endif

namespace {

struct ZanWinGpu {
  iv_gpu* gpu;
  uint64_t epoch;
  uint32_t max_abi;
  uint32_t capabilities;
  uint32_t err_log_count;
  bool device_lost;
};

const char* iv_result_name(iv_result rc) {
  switch (rc) {
    case IV_OK:
      return "IV_OK";
    case IV_INVALID:
      return "IV_INVALID";
    case IV_UNSUPPORTED:
      return "IV_UNSUPPORTED";
    case IV_LIMIT:
      return "IV_LIMIT";
    case IV_NO_SPACE:
      return "IV_NO_SPACE";
    case IV_STALE:
      return "IV_STALE";
    case IV_NEED_FULL:
      return "IV_NEED_FULL";
    case IV_DEVICE_LOST:
      return "IV_DEVICE_LOST";
    case IV_BUSY:
      return "IV_BUSY";
    default:
      return "IV_UNKNOWN";
  }
}

bool should_log_error(ZanWinGpu* w, bool always) {
  if (!w) {
    return true;
  }
  const uint32_t n = ++w->err_log_count;
  return always || n <= 16u || (n % 64u) == 0u;
}

#ifdef IV_D3D11_TEST
uint64_t resolve_test_live_bytes() {
  char buf[32] = {};
  const DWORD n = GetEnvironmentVariableA("ZAN_GPU_TEST_LIVE_BYTES", buf, sizeof(buf));
  if (n == 0 || n >= sizeof(buf)) {
    return kZanWinGpuLiveBytes;
  }
  char* end = nullptr;
  const unsigned long long val = strtoull(buf, &end, 10);
  if (end == buf || *end != '\0') {
    return kZanWinGpuLiveBytes;
  }
  return static_cast<uint64_t>(val);
}
#endif

void* win_create_device(void* device,
                        void* queue,
                        uint64_t epoch,
                        uint32_t max_abi,
                        uint32_t caps,
                        const void* gpu3d_api) {
  if (!device || !queue) {
    return nullptr;
  }
  iv_gpu_device d = {};
  d.struct_size = sizeof(d);
  d.abi_version = max_abi;
  d.capabilities = caps;
  d.backend = IV_GPU_D3D11;
  d.epoch = epoch;
  d.native.d3d11.device = device;
  d.native.d3d11.context = queue;
  d.gpu3d_api = gpu3d_api;
#ifdef IV_D3D11_TEST
  d.live_bytes = resolve_test_live_bytes();
#else
  d.live_bytes = kZanWinGpuLiveBytes;
#endif

  iv_gpu* gpu = nullptr;
  const iv_result create_rc = iv_gpu_create(&d, &gpu);
  if (create_rc != IV_OK || !gpu) {
    fprintf(stderr,
            "[zan-d3d11] iv_gpu_create failed rc=%d(%s) abi=%u caps=0x%x epoch=%llu\n",
            static_cast<int>(create_rc), iv_result_name(create_rc),
            static_cast<unsigned>(max_abi), static_cast<unsigned>(caps),
            static_cast<unsigned long long>(epoch));
    return nullptr;
  }
  auto* handle = static_cast<ZanWinGpu*>(calloc(1, sizeof(ZanWinGpu)));
  if (!handle) {
    iv_gpu_destroy(gpu);
    return nullptr;
  }
  handle->gpu = gpu;
  handle->epoch = epoch;
  handle->max_abi = max_abi;
  handle->capabilities = caps;
  handle->device_lost = false;
  return handle;
}

void* win_create(void* device, void* queue, uint64_t epoch) {
  return win_create_device(device, queue, epoch, IV_WIRE_V1, 0, nullptr);
}

void* win_create2(void* device, void* queue, uint64_t epoch) {
  return win_create_device(
      device, queue, epoch, IV_WIRE_V2,
      IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D,
      pion_gpu_host_api_v1());
}

size_t win_take_report(void* handle, uint8_t* dst, size_t capacity) {
  auto* w = static_cast<ZanWinGpu*>(handle);
  if (!w || !w->gpu || w->device_lost) {
    return 0;
  }
  return iv_gpu_take_report(w->gpu, dst, capacity);
}

bool win_encode(void* handle,
                ZanLease key,
                void* buffer,
                void* target,
                const uint8_t* bytes,
                size_t length) {
  auto* w = static_cast<ZanWinGpu*>(handle);
  if (!w || !w->gpu || w->device_lost) {
    return false;
  }
  if (!bytes || !length || length > IV_MAX_BYTES || !key.serial ||
      key.slot >= IV_SLOTS || key.epoch != w->epoch) {
    return false;
  }
  iv_frame inspected = {};
  inspected.struct_size = sizeof(inspected);
  const iv_result inspect_rc = iv_wire_inspect(bytes, length, &inspected);
  if (inspect_rc != IV_OK) {
    if (should_log_error(w, false)) {
      fprintf(stderr,
              "[zan-d3d11] iv_wire_inspect failed rc=%d(%s) surface=%u gen=%llu ser=%llu len=%zu\n",
              static_cast<int>(inspect_rc), iv_result_name(inspect_rc),
              static_cast<unsigned>(key.surface),
              static_cast<unsigned long long>(key.generation),
              static_cast<unsigned long long>(key.serial), length);
    }
    return false;
  }
  if (inspected.abi_version < IV_WIRE_V1 || inspected.abi_version > w->max_abi ||
      (inspected.capabilities & ~w->capabilities) != 0 ||
      inspected.backdrop != 0 ||
      inspected.epoch != key.epoch || inspected.surface != key.surface ||
      inspected.slot != key.slot || inspected.generation != key.generation ||
      inspected.serial != key.serial) {
    if (should_log_error(w, false)) {
      fprintf(stderr,
              "[zan-d3d11] wire header mismatch surface=%u gen=%llu ser=%llu "
              "abi=%u/%u caps=0x%x/0x%x backdrop=%u\n",
              static_cast<unsigned>(key.surface),
              static_cast<unsigned long long>(key.generation),
              static_cast<unsigned long long>(key.serial),
              static_cast<unsigned>(inspected.abi_version),
              static_cast<unsigned>(w->max_abi),
              static_cast<unsigned>(inspected.capabilities),
              static_cast<unsigned>(w->capabilities),
              static_cast<unsigned>(inspected.backdrop));
    }
    return false;
  }
  const iv_result bind_rc = iv_gpu_bind(w->gpu, key.surface, key.generation);
  if (bind_rc != IV_OK) {
    const bool lost = (bind_rc == IV_DEVICE_LOST);
    if (lost) {
      w->device_lost = true;
    }
    if (should_log_error(w, lost)) {
      fprintf(stderr,
              "[zan-d3d11] iv_gpu_bind failed rc=%d(%s) surface=%u gen=%llu ser=%llu\n",
              static_cast<int>(bind_rc), iv_result_name(bind_rc),
              static_cast<unsigned>(key.surface),
              static_cast<unsigned long long>(key.generation),
              static_cast<unsigned long long>(key.serial));
    }
    return false;
  }

  iv_gpu_pass pass = {};
  pass.struct_size = sizeof(pass);
  pass.backend = IV_GPU_D3D11;
  pass.surface = key.surface;
  pass.slot = key.slot;
  pass.backdrop_id = 0;
  pass.native.d3d11.context = buffer;
  pass.native.d3d11.target = target;
  pass.native.d3d11.backdrop = nullptr;

  iv_gpu_lease actual = {};
  const iv_result rc = iv_gpu_encode(w->gpu, &pass, bytes, length, &actual);
  if (rc != IV_OK) {
    const bool lost = (rc == IV_DEVICE_LOST);
    if (lost) {
      w->device_lost = true;
    }
    if (should_log_error(w, lost)) {
      fprintf(stderr,
              "[zan-d3d11] iv_gpu_encode failed rc=%d(%s) surface=%u gen=%llu ser=%llu slot=%u len=%zu\n",
              static_cast<int>(rc), iv_result_name(rc),
              static_cast<unsigned>(key.surface),
              static_cast<unsigned long long>(key.generation),
              static_cast<unsigned long long>(key.serial),
              static_cast<unsigned>(key.slot), length);
    }
#ifdef IV_D3D11_TEST
    SetLastError(static_cast<DWORD>(kZanGpuTestLastRcMask) | static_cast<DWORD>(rc));
#endif
    return false;
  }
  if (actual.serial != key.serial || actual.epoch != key.epoch ||
      actual.generation != key.generation || actual.surface != key.surface ||
      actual.slot != key.slot) {
    iv_gpu_retire(w->gpu, &actual);
    return false;
  }
  return true;
}

bool win_retire(void* handle, ZanLease k) {
  auto* w = static_cast<ZanWinGpu*>(handle);
  if (!w || !w->gpu || k.epoch != w->epoch) {
    return false;
  }
  iv_gpu_lease lease = {k.epoch, k.generation, k.serial, k.surface, k.slot};
  return iv_gpu_retire(w->gpu, &lease) == IV_OK;
}

bool win_unbind(void* handle, ZanLease k) {
  auto* w = static_cast<ZanWinGpu*>(handle);
  if (!w || !w->gpu || k.epoch != w->epoch) {
    return false;
  }
  return iv_gpu_unbind(w->gpu, k.surface, k.generation) == IV_OK;
}

bool win_settling(void* handle, uint32_t surface) {
  auto* w = static_cast<ZanWinGpu*>(handle);
  if (!w || !w->gpu) {
    return false;
  }
  return iv_gpu_settling(w->gpu, surface) != 0;
}

bool win_destroy(void* handle) {
  auto* w = static_cast<ZanWinGpu*>(handle);
  if (!w) {
    return false;
  }
  if (!w->gpu) {
    free(w);
    return true;
  }
  const iv_result rc = iv_gpu_destroy(w->gpu);
  if (rc != IV_OK) {
    return false;
  }
  w->gpu = nullptr;
  free(w);
  return true;
}

}  // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(hinst);
  }
  return TRUE;
}

__declspec(dllexport) const ZanGpuApi* zan_gpu_v1(void) {
  static const ZanGpuApi api = {
      win_create, win_encode, win_retire, win_unbind, win_settling, win_destroy,
  };
  return &api;
}

__declspec(dllexport) const ZanGpuApi2* zan_gpu_v2(void) {
  static const ZanGpuApi2 api = {
      sizeof(ZanGpuApi2),
      {win_create2, win_encode, win_retire, win_unbind, win_settling, win_destroy},
      win_take_report,
  };
  return &api;
}

__declspec(dllexport) bool zan_gpu_device_lost(void* handle) {
  auto* w = static_cast<ZanWinGpu*>(handle);
  return w ? w->device_lost : false;
}

#ifdef IV_D3D11_TEST
__declspec(dllexport) void zan_gpu_test_fault(int at, long hr) {
  iv_d3d11_test_fault(at, hr);
}
#endif

}  // extern "C"
