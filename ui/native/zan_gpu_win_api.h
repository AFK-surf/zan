#ifndef UI_NATIVE_ZAN_GPU_WIN_API_H_
#define UI_NATIVE_ZAN_GPU_WIN_API_H_

#include "zan_gpu_api.h"

#ifdef __cplusplus
extern "C" {
#endif

// Windows D3D11 remote GPU replay DLL (`zan_invar_gpu.dll`) exports:
//   1. `zan_gpu_v1`: standard `ZanGpuApi` table where
//      - `create(ID3D11Device*, ID3D11DeviceContext*, uint64_t epoch)` builds
//        an `IV_GPU_D3D11` replay service with `IV_WIRE_V1` (capabilities = 0;
//        backdrop unsupported).
//      - `encode(gpu, lease, ID3D11DeviceContext*, ID3D11Texture2D* target, bytes, length)`
//        replays a packet into a BGRA8Unorm render-target/SRV texture.
//      - `retire`, `unbind`, `settling`, `destroy` map 1:1 to `iv_gpu_*`.
//   2. `zan_gpu_v2`: `ZanGpuApi2` table whose `create` builds an `IV_GPU_D3D11`
//      replay service with `IV_WIRE_V2` (`IV_CAP_SHADER | IV_CAP_LAYER |
//      IV_CAP_MESH | IV_CAP_GPU3D`) and whose `take_report` drains the pending
//      ops report (`iv_gpu_take_report`).
//   3. `zan_gpu_device_lost`: returns true once `encode` observes `IV_DEVICE_LOST`
//      (sticky until `destroy`), distinguishing device removal/reset from ordinary
//      packet/resource errors so the B2 GPU service can tear down with in-flight
//      leases, rebuild the D3D11 device, and restart the UI host at `epoch + 1`.
//
// Threading (aligned with `iv_gpu.h`): all `ZanGpuApi` / `ZanGpuApi2` calls and
// `zan_gpu_device_lost` on a given `gpu` handle must be externally serialized
// by the caller (e.g. Chromium GPU main thread / D3D11 immediate-context thread).
typedef const ZanGpuApi* (*zan_gpu_v1_fn)(void);
typedef const ZanGpuApi2* (*zan_gpu_v2_fn)(void);
typedef bool (*zan_gpu_device_lost_fn)(void* gpu);

// Test-only fault hook exported ONLY when built with `-DIV_D3D11_TEST`
// (`zan_invar_gpu_test.dll`, never present in production `zan_invar_gpu.dll`).
typedef void (*zan_gpu_test_fault_fn)(int at, long hr);

#ifdef __cplusplus
}
#endif

#endif  // UI_NATIVE_ZAN_GPU_WIN_API_H_
