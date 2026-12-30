#ifndef UI_NATIVE_ZAN_WIN_GPU_BUDGET_H_
#define UI_NATIVE_ZAN_WIN_GPU_BUDGET_H_

#include <stdint.h>

// Shared service-wide D3D11 remote GPU live resource budget for Windows
// (`zan_invar_gpu.dll` `iv_gpu_device.live_bytes` and `zan_remote.dll`
// `iv_remote_sink.live_bytes`).
//
// Invar's D3D11 remote device allocates a separate `IV_ATLAS_MASK` per bound
// surface (`w * h * 4` bytes) under one shared process-wide `live_bytes` cap
// (valid range `[IV_GPU_LIVE_BYTES (128 MiB), IV_GPU_LIVE_BYTES_MAX (1 GiB)]`).
// Under multi-window ring-buffer glyph fill, 3 windows x 3 surfaces at
// 2048x2048 (16 MiB x 9 = 144 MiB) or 2 windows x 3 surfaces at 4096x2048
// (32 MiB x 6 = 192 MiB) exceed the default 128 MiB cap and trip `IV_LIMIT`
// (leading to permanent circuit-breaker trip after 8 consecutive failures).
//
// Both producer (`zan_remote_win.cpp`) and replay device (`zan_gpu_win.cpp`)
// MUST pass this exact same value so the guest budget matches the device cap
// (a mismatch triggers `IV_OP_FAIL_LAYER_BUDGET` 2s->64s backoff).
inline constexpr uint64_t kZanWinGpuLiveBytes = 512ULL * 1024ULL * 1024ULL;

// Test-only Win32 LastError bitmask used exclusively by `zan_invar_gpu_test.dll`
// (`-DIV_D3D11_TEST`) to report the exact `iv_result` from `iv_gpu_encode`
// without altering DLL exports. Bit 29 is reserved for application-defined codes.
inline constexpr uint32_t kZanGpuTestLastRcMask = 0x20000000u;

#endif  // UI_NATIVE_ZAN_WIN_GPU_BUDGET_H_
