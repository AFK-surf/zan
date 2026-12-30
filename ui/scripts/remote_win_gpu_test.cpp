// Real cross-DLL Windows WARP E2E + IV_DEVICE_LOST recovery + COM refcount
// gate for ADR-012 Phase B1 (`zan_remote.dll` + `zan_invar_gpu.dll`).
//
// Loads production `zan_remote.dll` and `zan_invar_gpu.dll` strictly through
// `LoadLibraryW` + `GetProcAddress` (zero static linking to internal symbols),
// plus `zan_invar_gpu_test.dll` for deterministic `IV_DEVICE_LOST` injection.
//
// Asserts 5 non-trivial invariants on D3D11 WARP:
//   1. Mount real `zan_shell` sidebar, push valid snapshot, tick -> non-empty
//      IV_WIRE packet -> replay via `zan_invar_gpu.dll` into BGRA8 target ->
//      staging readback confirms real rendered UI/text pixels (non-zero &
//      multi-color, not a solid clear).
//   2. Push state update (second frame, incremental damage) -> replay succeeds,
//      pixels change relative to frame 1 while untouched pixels stay intact,
//      and old lease retires cleanly.
//   3. Inject `IV_DEVICE_LOST` while slot 0 lease is in flight -> GPU reports
//      `zan_gpu_device_lost() == true` (sticky), permits `destroy` with
//      in-flight lease, COM refcounts return to baseline -> rebuild WARP device
//      and GPU at `epoch + 1`, call `zan_remote.dll` `restart(epoch + 1)` ->
//      replayed frame matches a cold frame pixel-for-pixel.
//   4. Invalid inputs / out-of-bounds packets / wrong-epoch leases are rejected
//      without crashing, without tripping device_lost, and without leaking.
//   5. `detach` + `unbind` + `destroy` returns COM refcounts of ID3D11Device,
//      ID3D11DeviceContext, and ID3D11Texture2D strictly to initial baselines.

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <objbase.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <set>
#include <string>
#include <vector>

#include "iv_gpu.h"
#include "iv_wire.h"
#include "remote_ops.h"
#include "zan_gpu_win_api.h"
#include "zan_remote_ax_tree.h"
#include "zan_remote_win_api.h"
#include "zan_remote_win_policy.h"
#include "zan_win_gpu_budget.h"

static_assert(kZanWinGpuLiveBytes == 512ULL * 1024ULL * 1024ULL,
              "Windows GPU live_bytes budget must be 512 MiB");
static_assert(kZanWinGpuLiveBytes >= static_cast<uint64_t>(IV_GPU_LIVE_BYTES) &&
                  kZanWinGpuLiveBytes <= static_cast<uint64_t>(IV_GPU_LIVE_BYTES_MAX),
              "Windows GPU live_bytes budget must stay within [IV_GPU_LIVE_BYTES, IV_GPU_LIVE_BYTES_MAX]");

namespace {

static uint64_t g_ivo_epoch = 1;
static double g_ivo_now_ms = 100.0;
static int g_ivo_outside_reset_calls = 0;

double ivo_test_now_ms() { return g_ivo_now_ms; }
uint64_t ivo_test_epoch() { return g_ivo_epoch; }
int ivo_test_surface_state(int wid) { return wid == 1 ? IVO_SURFACE_ACTIVE : IVO_SURFACE_NONE; }
int ivo_test_next_surface(int after) { return after < 1 ? 1 : 0; }
void ivo_test_arm_timer(int, double, uint64_t) {}
void ivo_test_schedule_any(int) {}
void ivo_test_schedule_surface(int) {}
void ivo_test_outside(int kind, int, int) {
  if (kind == 22) ++g_ivo_outside_reset_calls;
}

}  // namespace

extern "C" const ivo_host_fns ivo_host = {
    ivo_test_now_ms,
    ivo_test_epoch,
    ivo_test_surface_state,
    ivo_test_next_surface,
    ivo_test_arm_timer,
    ivo_test_schedule_any,
    ivo_test_schedule_surface,
    ivo_test_outside,
};

namespace {

constexpr int kWidth = 260;
constexpr int kHeight = 420;
constexpr double kScale = 1.0;
constexpr uint32_t kWireFullFrame = 1u << 0;
constexpr uint32_t kWireFullResources = 1u << 1;
constexpr int kFaultDeviceRemoved = 1;

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    g_checks++;                                                              \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", "remote_win_gpu_test.cpp", __LINE__, #cond);        \
      g_failed++;                                                            \
    }                                                                        \
  } while (0)

struct CapturedPacket {
  ZanRemoteLease lease;
  uint32_t flags;
  std::vector<uint8_t> bytes;
};

struct RemoteSinkState {
  std::atomic<int> wakes{0};
  std::vector<CapturedPacket> packets;
};

void on_wake(void* ctx) {
  auto* st = static_cast<RemoteSinkState*>(ctx);
  if (st) st->wakes.fetch_add(1, std::memory_order_relaxed);
}

int on_packet(void* ctx,
              ZanRemoteLease lease,
              const uint8_t* bytes,
              size_t length,
              uint32_t flags) {
  auto* st = static_cast<RemoteSinkState*>(ctx);
  if (!st || !bytes || length == 0) return 0;
  CapturedPacket pkt = {};
  pkt.lease = lease;
  pkt.flags = flags;
  pkt.bytes.assign(bytes, bytes + length);
  st->packets.push_back(std::move(pkt));
  return 1;
}

void on_invoke_json(void*, uint64_t, const char*, uint32_t, const char*,
                    uint32_t) {}
void on_set_drag_rects(void*, const ZanInvarRect*, uint32_t) {}

ZanLease to_gpu_lease(const ZanRemoteLease& l) {
  ZanLease out = {l.epoch, l.generation, l.serial, l.surface, l.slot};
  return out;
}

ULONG refs_of(IUnknown* obj) {
  obj->AddRef();
  return obj->Release();
}

struct WarpTarget {
  ID3D11Device* dev = nullptr;
  ID3D11DeviceContext* ctx = nullptr;
  ID3D11Texture2D* target = nullptr;
  ULONG dev_base = 0;
  ULONG ctx_base = 0;
  ULONG target_base = 0;
};

bool open_warp_target(WarpTarget& wt) {
  D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
  };
  HRESULT hr = D3D11CreateDevice(
      nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
      levels, 3, D3D11_SDK_VERSION, &wt.dev, nullptr, &wt.ctx);
  if (FAILED(hr) || !wt.dev || !wt.ctx) {
    fprintf(stderr, "FAIL: D3D11CreateDevice(WARP) failed hr=0x%08lx\n",
            static_cast<unsigned long>(hr));
    return false;
  }
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = kWidth;
  td.Height = kHeight;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  hr = wt.dev->CreateTexture2D(&td, nullptr, &wt.target);
  if (FAILED(hr) || !wt.target) {
    fprintf(stderr, "FAIL: CreateTexture2D(target) failed hr=0x%08lx\n",
            static_cast<unsigned long>(hr));
    return false;
  }
  wt.ctx->ClearState();
  wt.ctx->Flush();
  wt.dev_base = refs_of(wt.dev);
  wt.ctx_base = refs_of(wt.ctx);
  wt.target_base = refs_of(wt.target);
  return true;
}

void close_warp_target(WarpTarget& wt) {
  if (wt.target) {
    wt.target->Release();
    wt.target = nullptr;
  }
  if (wt.ctx) {
    wt.ctx->Release();
    wt.ctx = nullptr;
  }
  if (wt.dev) {
    wt.dev->Release();
    wt.dev = nullptr;
  }
}

void check_warp_refcounts(WarpTarget& wt, const char* stage) {
  wt.ctx->ClearState();
  wt.ctx->Flush();
  const ULONG dev_now = refs_of(wt.dev);
  const ULONG ctx_now = refs_of(wt.ctx);
  const ULONG target_now = refs_of(wt.target);
  printf("remote_win_gpu_test: [%s] COM refs dev=%lu/%lu ctx=%lu/%lu target=%lu/%lu\n",
         stage, static_cast<unsigned long>(dev_now),
         static_cast<unsigned long>(wt.dev_base),
         static_cast<unsigned long>(ctx_now),
         static_cast<unsigned long>(wt.ctx_base),
         static_cast<unsigned long>(target_now),
         static_cast<unsigned long>(wt.target_base));
  CHECK(dev_now == wt.dev_base);
  CHECK(ctx_now == wt.ctx_base);
  CHECK(target_now == wt.target_base);
}

bool readback_bgra(WarpTarget& wt, std::vector<uint8_t>& out) {
  D3D11_TEXTURE2D_DESC sd = {};
  sd.Width = kWidth;
  sd.Height = kHeight;
  sd.MipLevels = 1;
  sd.ArraySize = 1;
  sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc.Count = 1;
  sd.Usage = D3D11_USAGE_STAGING;
  sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Texture2D* staging = nullptr;
  HRESULT hr = wt.dev->CreateTexture2D(&sd, nullptr, &staging);
  if (FAILED(hr) || !staging) {
    return false;
  }
  wt.ctx->CopyResource(staging, wt.target);
  wt.ctx->Flush();
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  hr = wt.ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
  if (FAILED(hr)) {
    staging->Release();
    return false;
  }
  out.resize(static_cast<size_t>(kWidth) * kHeight * 4);
  const auto* src = static_cast<const uint8_t*>(mapped.pData);
  for (int y = 0; y < kHeight; ++y) {
    memcpy(out.data() + static_cast<size_t>(y) * kWidth * 4,
           src + static_cast<size_t>(y) * mapped.RowPitch,
           static_cast<size_t>(kWidth) * 4);
  }
  wt.ctx->Unmap(staging, 0);
  staging->Release();
  return true;
}

struct PixelStats {
  size_t non_zero = 0;
  size_t distinct_colors = 0;
};

PixelStats analyze_pixels(const std::vector<uint8_t>& bgra) {
  PixelStats st = {};
  std::set<uint32_t> colors;
  const size_t n = bgra.size() / 4;
  for (size_t i = 0; i < n; ++i) {
    uint32_t px = 0;
    memcpy(&px, bgra.data() + i * 4, 4);
    if ((px & 0x00FFFFFFu) != 0u) st.non_zero++;
    if (colors.size() < 256) colors.insert(px);
  }
  st.distinct_colors = colors.size();
  return st;
}

std::wstring widen_utf8(const char* s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  std::wstring out(n > 0 ? static_cast<size_t>(n - 1) : 0, L'\0');
  if (n > 1) {
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &out[0], n);
  }
  return out;
}

struct WireRect {
  uint32_t x, y, w, h;
};

struct WireHeaderInfo {
  uint32_t flags = 0;
  uint64_t serial = 0;
  uint64_t base_serial = 0;
  std::vector<WireRect> damage;
};

uint32_t rd32(const uint8_t* p) {
  uint32_t v = 0;
  memcpy(&v, p, sizeof(v));
  return v;
}

uint64_t rd64(const uint8_t* p) {
  uint64_t v = 0;
  memcpy(&v, p, sizeof(v));
  return v;
}

void wr32(uint8_t* p, uint32_t v) {
  memcpy(p, &v, sizeof(v));
}

void wr64(uint8_t* p, uint64_t v) {
  memcpy(p, &v, sizeof(v));
}

void wrf(uint8_t* p, float v) {
  memcpy(p, &v, sizeof(v));
}

// Builds a minimal, structurally valid IV_WIRE_V2 packet (168-byte header,
// 0 instances/damage/updates/ops) that passes iv_wire_inspect() so we can test
// that a v1 GPU device rejects it by abi_version BEFORE calling iv_gpu_bind().
std::vector<uint8_t> build_valid_v2_packet(const ZanLease& lease) {
  constexpr uint32_t kHeaderV2 = 168;
  std::vector<uint8_t> pkt(kHeaderV2, 0);
  memcpy(pkt.data(), "IVFR", 4);
  wr32(pkt.data() + 4, kHeaderV2);
  wr32(pkt.data() + 8, 2u);  // IV_WIRE_V2
  wr32(pkt.data() + 12, 0u);  // capabilities
  wr32(pkt.data() + 16, kHeaderV2);  // total length
  wr32(pkt.data() + 20, kWireFullFrame | kWireFullResources);
  wr64(pkt.data() + 24, lease.epoch);
  wr32(pkt.data() + 32, lease.surface);
  wr32(pkt.data() + 36, lease.slot);
  wr64(pkt.data() + 40, lease.generation);
  wr64(pkt.data() + 48, lease.serial);
  wr64(pkt.data() + 56, 0u);  // base_serial
  wr64(pkt.data() + 64, 0u);  // ticket
  wr32(pkt.data() + 72, 1u);  // atlas_generation
  wr32(pkt.data() + 76, static_cast<uint32_t>(kWidth));
  wr32(pkt.data() + 80, static_cast<uint32_t>(kHeight));
  wrf(pkt.data() + 84, static_cast<float>(kScale));
  wrf(pkt.data() + 88, 0.0f);
  wrf(pkt.data() + 92, 0.0f);
  wrf(pkt.data() + 96, static_cast<float>(kWidth));
  wrf(pkt.data() + 100, static_cast<float>(kHeight));
  wrf(pkt.data() + 104, 0.0f);
  wrf(pkt.data() + 108, 0.0f);
  wrf(pkt.data() + 112, 0.0f);
  wrf(pkt.data() + 116, 1.0f);
  wr32(pkt.data() + 120, 0u);  // backdrop
  wr32(pkt.data() + 124, 0u);  // instance_count
  wr32(pkt.data() + 128, 0u);  // damage_count
  wr32(pkt.data() + 132, 0u);  // update_count
  wr32(pkt.data() + 136, kHeaderV2);  // damage_off
  wr32(pkt.data() + 140, kHeaderV2);  // updates_off
  wr32(pkt.data() + 144, kHeaderV2);  // instances_off
  wr32(pkt.data() + 148, kHeaderV2);  // pixels_off
  wr32(pkt.data() + 152, 0u);  // op_count
  wr32(pkt.data() + 156, kHeaderV2);  // ops_off
  wr64(pkt.data() + 160, 0u);  // ops_first_seq
  return pkt;
}

// Builds a minimal, structurally valid IV_WIRE_V1 packet (152-byte header) with
// a non-zero backdrop id so we verify zan_gpu_win.cpp pre-rejects it before
// iv_gpu_bind() disturbs the live surface binding.
std::vector<uint8_t> build_valid_v1_backdrop_packet(const ZanLease& lease,
                                                    uint32_t backdrop_id) {
  constexpr uint32_t kHeaderV1 = 152;
  std::vector<uint8_t> pkt(kHeaderV1, 0);
  memcpy(pkt.data(), "IVFR", 4);
  wr32(pkt.data() + 4, kHeaderV1);
  wr32(pkt.data() + 8, 1u);  // IV_WIRE_V1
  wr32(pkt.data() + 12, IV_CAP_BACKDROP);  // required by iv_wire.c for non-zero backdrop
  wr32(pkt.data() + 16, kHeaderV1);  // total length
  wr32(pkt.data() + 20, kWireFullFrame | kWireFullResources);
  wr64(pkt.data() + 24, lease.epoch);
  wr32(pkt.data() + 32, lease.surface);
  wr32(pkt.data() + 36, lease.slot);
  wr64(pkt.data() + 40, lease.generation);
  wr64(pkt.data() + 48, lease.serial);
  wr64(pkt.data() + 56, 0u);  // base_serial
  wr64(pkt.data() + 64, 0u);  // ticket
  wr32(pkt.data() + 72, 1u);  // atlas_generation
  wr32(pkt.data() + 76, static_cast<uint32_t>(kWidth));
  wr32(pkt.data() + 80, static_cast<uint32_t>(kHeight));
  wrf(pkt.data() + 84, static_cast<float>(kScale));
  wrf(pkt.data() + 88, 0.0f);
  wrf(pkt.data() + 92, 0.0f);
  wrf(pkt.data() + 96, static_cast<float>(kWidth));
  wrf(pkt.data() + 100, static_cast<float>(kHeight));
  wrf(pkt.data() + 104, 0.0f);
  wrf(pkt.data() + 108, 0.0f);
  wrf(pkt.data() + 112, 0.0f);
  wrf(pkt.data() + 116, 1.0f);
  wr32(pkt.data() + 120, backdrop_id);
  wr32(pkt.data() + 124, 0u);  // instance_count
  wr32(pkt.data() + 128, 0u);  // damage_count
  wr32(pkt.data() + 132, 0u);  // update_count
  wr32(pkt.data() + 136, kHeaderV1);  // damage_off
  wr32(pkt.data() + 140, kHeaderV1);  // updates_off
  wr32(pkt.data() + 144, kHeaderV1);  // instances_off
  wr32(pkt.data() + 148, kHeaderV1);  // pixels_off
  return pkt;
}

bool parse_wire_header(const std::vector<uint8_t>& pkt, WireHeaderInfo& out) {
  out = {};
  if (pkt.size() < 152 || memcmp(pkt.data(), "IVFR", 4) != 0) return false;
  const uint32_t header_bytes = rd32(pkt.data() + 4);
  if (header_bytes < 152 || header_bytes > pkt.size()) return false;
  out.flags = rd32(pkt.data() + 20);
  out.serial = rd64(pkt.data() + 48);
  out.base_serial = rd64(pkt.data() + 56);
  const uint32_t damage_count = rd32(pkt.data() + 128);
  if (damage_count > 64 || header_bytes + static_cast<size_t>(damage_count) * 16 > pkt.size()) {
    return false;
  }
  out.damage.resize(damage_count);
  for (uint32_t i = 0; i < damage_count; ++i) {
    const uint8_t* rp = pkt.data() + header_bytes + static_cast<size_t>(i) * 16;
    out.damage[i] = {rd32(rp), rd32(rp + 4), rd32(rp + 8), rd32(rp + 12)};
  }
  return true;
}

bool find_pixel_outside_damage(const std::vector<WireRect>& damage, uint32_t& ox, uint32_t& oy) {
  for (uint32_t y = 0; y < static_cast<uint32_t>(kHeight); ++y) {
    for (uint32_t x = 0; x < static_cast<uint32_t>(kWidth); ++x) {
      bool hit = false;
      for (const auto& r : damage) {
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
          hit = true;
          break;
        }
      }
      if (!hit) {
        ox = x;
        oy = y;
        return true;
      }
    }
  }
  return false;
}

enum class TickStatus { kPacket, kIdle, kError };

// Matches Invar's `ivr_now()` (`packages/host_remote/native/remote_win.cpp:245-251`)
// so synthetic tick timestamps share the remote host's QPC clock domain.
double qpc_now_ms() {
  static LARGE_INTEGER hz = {};
  LARGE_INTEGER t = {};
  if (!hz.QuadPart) QueryPerformanceFrequency(&hz);
  QueryPerformanceCounter(&t);
  return static_cast<double>(t.QuadPart) * 1000.0 / static_cast<double>(hz.QuadPart);
}

TickStatus tick_once(const ZanRemoteWinApi* remote,
                     RemoteSinkState& sink,
                     double& now_ms,
                     CapturedPacket& out) {
  const size_t before = sink.packets.size();
  now_ms += 16.0;
  if (!remote->tick(now_ms)) return TickStatus::kError;
  if (sink.packets.size() > before) {
    out = sink.packets.back();
    return TickStatus::kPacket;
  }
  return TickStatus::kIdle;
}

bool tick_for_packet(const ZanRemoteWinApi* remote,
                     RemoteSinkState& sink,
                     double& now_ms,
                     CapturedPacket& out) {
  for (int i = 0; i < 8; ++i) {
    const TickStatus st = tick_once(remote, sink, now_ms, out);
    if (st == TickStatus::kError) return false;
    if (st == TickStatus::kPacket) return true;
  }
  return false;
}

struct ReuseProbeCtx {
  const ZanRemoteWinApi* remote = nullptr;
  bool armed = false;
  int sid_b = -1;
  int reused_sid = -1;
  int invokes = 0;
  int sync_attach_b = 0;
  ZanInvarHostVtable vt_new = {};
  int* ctx_b_new = nullptr;
};

void on_invoke_reuse_a(void* ctx, uint64_t, const char*, uint32_t, const char*, uint32_t) {
  auto* p = static_cast<ReuseProbeCtx*>(ctx);
  if (!p || !p->armed) return;
  p->invokes++;
  if (p->invokes == 1 && p->remote && p->sid_b > 0) {
    p->remote->detach(p->sid_b);
    p->reused_sid = p->remote->attach("sidebar", 7, 0, &p->vt_new, p->ctx_b_new);
    if (p->ctx_b_new) {
      // Any invoke fired synchronously inside attach() belongs to the new surface;
      // reset counter so post-attach invokes strictly test g_pending misrouting.
      p->sync_attach_b = *p->ctx_b_new;
      *p->ctx_b_new = 0;
    }
  }
}

void on_invoke_count(void* ctx, uint64_t, const char*, uint32_t, const char*, uint32_t) {
  auto* count = static_cast<int*>(ctx);
  if (count) (*count)++;
}

static const char kSnapshot1[] =
    "{\"activeProfileId\":\"Default\",\"activeTabId\":1,"
    "\"tabs\":[{\"id\":1,\"title\":\"Alpha Workspace\",\"url\":\"https://alpha.test/\"}]}";

static const char kSnapshot2[] =
    "{\"activeProfileId\":\"Default\",\"activeTabId\":2,"
    "\"tabs\":["
    "{\"id\":1,\"title\":\"Alpha Workspace\",\"url\":\"https://alpha.test/\"},"
    "{\"id\":2,\"title\":\"Beta Navigation\",\"url\":\"https://beta.test/\"},"
    "{\"id\":3,\"title\":\"Gamma Inspector\",\"url\":\"https://gamma.test/\"}"
    "]}";

static const char kSnapshot3[] =
    "{\"activeProfileId\":\"Default\",\"activeTabId\":3,"
    "\"tabs\":["
    "{\"id\":1,\"title\":\"Alpha Workspace\",\"url\":\"https://alpha.test/\"},"
    "{\"id\":2,\"title\":\"Beta Navigation\",\"url\":\"https://beta.test/\"},"
    "{\"id\":3,\"title\":\"Gamma Inspector\",\"url\":\"https://gamma.test/\"},"
    "{\"id\":4,\"title\":\"Delta Telemetry\",\"url\":\"https://delta.test/\"}"
    "]}";

int run_v2_report_probe(const char* remote_dll_utf8, const char* gpu_dll_utf8) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  HMODULE remote_mod = LoadLibraryW(widen_utf8(remote_dll_utf8).c_str());
  HMODULE gpu_mod = LoadLibraryW(widen_utf8(gpu_dll_utf8).c_str());
  CHECK(remote_mod != nullptr && gpu_mod != nullptr);
  if (!remote_mod || !gpu_mod) return 1;

  auto remote_v1_fn = reinterpret_cast<zan_remote_win_v1_fn>(
      GetProcAddress(remote_mod, "zan_remote_v1"));
  auto gpu_v2_fn = reinterpret_cast<zan_gpu_v2_fn>(
      GetProcAddress(gpu_mod, "zan_gpu_v2"));
  auto gpu_lost_fn = reinterpret_cast<zan_gpu_device_lost_fn>(
      GetProcAddress(gpu_mod, "zan_gpu_device_lost"));
  CHECK(remote_v1_fn != nullptr && gpu_v2_fn != nullptr && gpu_lost_fn != nullptr);
  if (g_failed) return 1;

  const ZanRemoteWinApi* remote = remote_v1_fn();
  const ZanGpuApi2* gpu_api2 = gpu_v2_fn();
  CHECK(remote && remote->struct_size == sizeof(ZanRemoteWinApi) && remote->report &&
        remote->capabilities && remote->webview_api &&
        (remote->capabilities() & ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL) != 0u);
  const ZanWebViewApi* wv_api = remote->webview_api();
  CHECK(wv_api && wv_api->struct_size == sizeof(ZanWebViewApi) &&
        wv_api->abi_version == ZAN_WEBVIEW_API_V1 && wv_api->capabilities &&
        wv_api->store_open && wv_api->store_close && wv_api->cookies_for_url &&
        wv_api->cookies_set && wv_api->cookies_delete && wv_api->create &&
        wv_api->destroy && wv_api->set_place && wv_api->set_visible);
  CHECK(gpu_api2 && gpu_api2->struct_size == sizeof(ZanGpuApi2) && gpu_api2->take_report);

  // Start producer with ZAN_REMOTE_DEVICE_REPORTS -> MUST negotiate level 7 (IV_WIRE_V2).
  RemoteSinkState sink = {};
  double now_ms = qpc_now_ms();
  constexpr uint64_t kEpochV2 = 1;
  const int level = remote->start(
      &sink, on_wake, on_packet, kEpochV2,
      ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY | ZAN_REMOTE_DEVICE_REPORTS);
  CHECK(level == ZAN_REMOTE_WITH_REPORTS);

  ZanInvarHostVtable vt = {};
  vt.struct_size = sizeof(vt);
  vt.invoke_json = on_invoke_json;
  vt.set_drag_rects = on_set_drag_rects;
  const int sid = remote->attach("sidebar", 7, 0, &vt, nullptr);
  CHECK(sid > 0 && remote->resize(sid, kWidth, kHeight, kScale) == 1);

  WarpTarget wt = {};
  CHECK(open_warp_target(wt));
  void* gpu_v2 = gpu_api2->calls.create(wt.dev, wt.ctx, kEpochV2);
  CHECK(gpu_v2 != nullptr && !gpu_lost_fn(gpu_v2));

  // Real sidebar frame emitted by level-7 producer MUST be IV_WIRE_V2 with
  // SHADER | LAYER | MESH | GPU3D (4/5 parity with macOS).
  constexpr uint32_t kGrantedV2Caps =
      IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D;
  remote->snapshot(sid, kSnapshot1, static_cast<uint32_t>(strlen(kSnapshot1)));
  CapturedPacket pkt = {};
  CHECK(tick_for_packet(remote, sink, now_ms, pkt));
  CHECK(pkt.bytes.size() >= IV_WIRE_V2_HEADER_BYTES);
  CHECK(rd32(pkt.bytes.data() + 8) == IV_WIRE_V2);
  CHECK((rd32(pkt.bytes.data() + 12) & kGrantedV2Caps) == kGrantedV2Caps);
  CHECK(gpu_api2->calls.encode(gpu_v2, to_gpu_lease(pkt.lease), wt.ctx, wt.target,
                               pkt.bytes.data(), pkt.bytes.size()));
  // With IV_CAP_GPU3D granted, iv_gpu_create flags report_dirty so the first
  // take_report delivers a 56B IV_REPORT_V3 carrying runtime gpu3d_caps.
  uint8_t rep_buf[ZAN_MAX_REPORT] = {};
  const size_t init_rlen = gpu_api2->take_report(gpu_v2, rep_buf, sizeof(rep_buf));
  CHECK(init_rlen == IV_REPORT_HEADER_BYTES);
  CHECK(rd32(rep_buf + 0) == IV_REPORT_V3 && rd32(rep_buf + 4) == 0u);
  const uint32_t dev_g3d_caps = rd32(rep_buf + 12);
  CHECK((dev_g3d_caps & IV_G3D_CAP_SUPPORTED) != 0u);
  CHECK(rd64(rep_buf + 16) == kEpochV2 && rd64(rep_buf + 32) == 0u && rd64(rep_buf + 48) == 0u);
  CHECK(gpu_api2->calls.retire(gpu_v2, to_gpu_lease(pkt.lease)));
  CHECK(gpu_api2->take_report(gpu_v2, rep_buf, sizeof(rep_buf)) == 0);
  // Deliver the initial 56B IV_REPORT_V3 carrying runtime gpu3d_caps to the
  // real production zan_remote.dll producer as well.
  remote->report(rep_buf, init_rlen);
  std::vector<uint8_t> px_v2;
  CHECK(readback_bgra(wt, px_v2));
  const PixelStats st_v2 = analyze_pixels(px_v2);
  CHECK(st_v2.non_zero > 1000 && st_v2.distinct_colors >= 8);
  remote->retire(pkt.lease, 0);

  // Normal-ack round-trip: real Invar `remote_ops.c` producer queue <-> real
  // `zan_invar_gpu.dll` (`zan_gpu_v2` D3D11) exercising SHADER + LAYER + MESH +
  // GPU3D. Mirror production (`zan_remote_win.cpp:92-94`) by starting with
  // gpu3d_caps == 0 and verifying the first IV_REPORT_V3 promotes caps
  // 0 -> dev_g3d_caps with exactly one event-22 notification, while a duplicate
  // unchanged report emits zero additional notifications.
  g_ivo_epoch = kEpochV2;
  g_ivo_now_ms = 100.0;
  g_ivo_outside_reset_calls = 0;
  ivo_configure(IV_WIRE_V2, IV_SHADER_LANG_HLSL, kGrantedV2Caps,
                0u, kZanWinGpuLiveBytes, true);
  CHECK(ivo_gpu3d_caps() == 0);
  CHECK(g_ivo_outside_reset_calls == 0);
  ivo_report(rep_buf, init_rlen);
  CHECK(ivo_gpu3d_caps() == static_cast<int>(dev_g3d_caps));
  CHECK(g_ivo_outside_reset_calls == 1);
  ivo_report(rep_buf, init_rlen);
  CHECK(ivo_gpu3d_caps() == static_cast<int>(dev_g3d_caps));
  CHECK(g_ivo_outside_reset_calls == 1);
  const uint64_t gen_before = ivo_g.stream_gen;
  const int notify_after_init = g_ivo_outside_reset_calls;

  const char* kTestHlsl =
      "float4 invar_frag(float2 uv) { return float4(0.0, 1.0, 0.0, 1.0); }";
  CHECK(ivo_shader_create(1, 10, kTestHlsl, static_cast<int>(strlen(kTestHlsl))) == 1);
  CHECK(ivo_shader_run(1, 10, 1, 16, 16, nullptr, 0, nullptr, 0, 0) == 1);
  CHECK(ivo_layer_render_commit(1, 2, 16, 16, 1.0, 1, 0, nullptr) == 1);
  const float mesh_verts[16] = {
      0.0f, 0.0f, 0.0f, 0.0f,
      16.0f, 0.0f, 1.0f, 0.0f,
      16.0f, 16.0f, 1.0f, 1.0f,
      0.0f, 16.0f, 0.0f, 1.0f,
  };
  const int32_t mesh_indices[6] = {0, 1, 2, 0, 2, 3};
  float mesh_cmd[IV_MESH_CMD_FLOATS] = {};
  mesh_cmd[1] = 6.0f;
  mesh_cmd[7] = 1.0f;
  mesh_cmd[8] = 8.0f;
  mesh_cmd[9] = 8.0f;
  mesh_cmd[10] = 1.0f / 8.0f;
  mesh_cmd[11] = 1.0f / 8.0f;
  mesh_cmd[20] = 0.2f;
  mesh_cmd[21] = 0.8f;
  mesh_cmd[22] = 0.4f;
  CHECK(ivo_mesh_draw_batch(1, 3, 16, 16, 1, mesh_verts, 4, mesh_indices, 6, mesh_cmd, 1) == 1);

  auto put_i32 = [](std::vector<uint8_t>& b, int32_t v) {
    uint8_t tmp[4];
    memcpy(tmp, &v, 4);
    b.insert(b.end(), tmp, tmp + 4);
  };
  auto put_f32 = [](std::vector<uint8_t>& b, float v) {
    uint8_t tmp[4];
    memcpy(tmp, &v, 4);
    b.insert(b.end(), tmp, tmp + 4);
  };
  auto put_str = [&](std::vector<uint8_t>& b, const char* s) {
    const int32_t len = static_cast<int32_t>(strlen(s));
    put_i32(b, len);
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(s),
             reinterpret_cast<const uint8_t*>(s) + len);
  };

  const float tri_verts[6] = {-0.75f, -0.75f, 0.75f, -0.75f, 0.0f, 0.75f};
  const float u_color[4] = {0.2f, 0.6f, 0.95f, 1.0f};
  const char* kG3dHlsl =
      "cbuffer U : register(b0) { float4 u_col; };\n"
      "float4 vs_main(float2 pos : ATTR0) : SV_Position { return float4(pos, 0.5, 1.0); }\n"
      "float4 ps_main() : SV_Target { return u_col; }\n";
  std::vector<uint8_t> g3d_pipe;
  for (int i = 0; i < 5; ++i) put_str(g3d_pipe, "");
  put_i32(g3d_pipe, 1);
  put_i32(g3d_pipe, 0);
  put_str(g3d_pipe, "U");
  put_i32(g3d_pipe, 0);
  put_i32(g3d_pipe, 8);
  put_i32(g3d_pipe, 1);
  put_i32(g3d_pipe, 0);
  put_i32(g3d_pipe, 1);  // PION_GPU_VF_FLOAT32X2
  put_i32(g3d_pipe, 0);
  put_i32(g3d_pipe, 7);  // PION_GPU_FMT_BGRA8_UNORM
  put_i32(g3d_pipe, 0);  // has_depth
  put_i32(g3d_pipe, 1);  // samples
  put_i32(g3d_pipe, 0);  // PION_GPU_TOPO_TRIANGLES
  put_i32(g3d_pipe, 0);  // PION_GPU_CULL_NONE
  put_i32(g3d_pipe, 0);  // PION_GPU_FRONT_CCW
  put_i32(g3d_pipe, 0);  // depth_test
  put_i32(g3d_pipe, 0);  // depth_write
  put_i32(g3d_pipe, 8);  // PION_GPU_CMP_ALWAYS
  put_i32(g3d_pipe, 0);  // blend_enabled
  put_i32(g3d_pipe, 1);  // PION_GPU_BLEND_ONE
  put_i32(g3d_pipe, 0);  // PION_GPU_BLEND_ZERO
  put_i32(g3d_pipe, 0);  // PION_GPU_OP_ADD
  put_i32(g3d_pipe, 1);  // PION_GPU_BLEND_ONE
  put_i32(g3d_pipe, 0);  // PION_GPU_BLEND_ZERO
  put_i32(g3d_pipe, 0);  // PION_GPU_OP_ADD
  put_i32(g3d_pipe, 0);  // polygon_offset
  put_f32(g3d_pipe, 0.0f);
  put_f32(g3d_pipe, 0.0f);
  put_i32(g3d_pipe, 1);  // n_streams
  put_i32(g3d_pipe, 8);  // stream 0 stride
  put_i32(g3d_pipe, 0);  // PION_GPU_STEP_VERTEX
  put_i32(g3d_pipe, 0);  // attr 0 stream
  put_str(g3d_pipe, kG3dHlsl);
  put_str(g3d_pipe, "vs_main");
  put_str(g3d_pipe, "ps_main");

  std::vector<uint8_t> g3d_pass;
  put_i32(g3d_pass, 1);  // has_clear_color
  put_f32(g3d_pass, 0.1f);
  put_f32(g3d_pass, 0.15f);
  put_f32(g3d_pass, 0.25f);
  put_f32(g3d_pass, 1.0f);
  put_i32(g3d_pass, 0);  // has_clear_depth
  put_f32(g3d_pass, 1.0f);
  put_i32(g3d_pass, 0);
  put_i32(g3d_pass, 0);
  put_i32(g3d_pass, 16);
  put_i32(g3d_pass, 16);
  put_i32(g3d_pass, 1);  // n_draws
  put_i32(g3d_pass, 1);  // pipeline id
  put_i32(g3d_pass, 1);  // n_vb
  put_i32(g3d_pass, 1);  // vb id
  put_i32(g3d_pass, 0);  // index buffer
  put_i32(g3d_pass, 0);  // index_is_u32
  put_i32(g3d_pass, 3);  // vertex count
  put_i32(g3d_pass, 0);  // first
  put_i32(g3d_pass, 1);  // instance_count
  put_i32(g3d_pass, 1);  // n_uniforms
  put_i32(g3d_pass, 0);  // slot 0
  put_i32(g3d_pass, 2);  // ub id
  put_i32(g3d_pass, 0);  // n_textures
  for (int i = 0; i < 5; ++i) put_i32(g3d_pass, 0);  // scissor

  CHECK(ivo_gpu3d_buffer_create(1, 1, 0, reinterpret_cast<const uint8_t*>(tri_verts),
                                static_cast<int>(sizeof(tri_verts))) == 1);
  CHECK(ivo_gpu3d_buffer_create(1, 2, 3, reinterpret_cast<const uint8_t*>(u_color),
                                static_cast<int>(sizeof(u_color))) == 1);
  CHECK(ivo_gpu3d_pipeline_create(1, 1, g3d_pipe.data(), static_cast<int>(g3d_pipe.size())) == 1);
  // The device compiles the pipeline on another thread. Until its report says that it is ready, a pass
  // with it is refused with MB_GPU3D_ERR_WAITS (4), for the app to draw later.
  CHECK((dev_g3d_caps & IV_G3D_CAP_LATE_PIPELINES) != 0u);
  CHECK(ivo_gpu3d_pipeline_status(1) == IVO_G3D_PIPELINE_PENDING);
  CHECK(ivo_gpu3d_pass_run(1, 4, 16, 16, 0, g3d_pass.data(),
                           static_cast<int>(g3d_pass.size())) == 0);
  CHECK(ivo_gpu3d_last_error() == 4);  // MB_GPU3D_ERR_WAITS
  CHECK(ivo_g.next_op_seq == 7u && ivo_g.unacked_ops.count == 7u && ivo_g.acked_op_seq == 0u);

  auto encode_v2_ops = [&](const ZanLease& lease, uint64_t first_seq,
                           const iv_op* op_list, uint32_t op_count,
                           std::vector<uint8_t>& out_pkt) -> bool {
    iv_frame f = {};
    f.struct_size = sizeof(f);
    f.abi_version = IV_WIRE_V2;
    f.capabilities = kGrantedV2Caps;
    f.flags = IV_FULL_FRAME | IV_FULL_RESOURCES;
    f.epoch = lease.epoch;
    f.generation = lease.generation;
    f.serial = lease.serial;
    f.surface = lease.surface;
    f.slot = lease.slot;
    f.atlas_generation = 1;
    f.width = static_cast<uint32_t>(kWidth);
    f.height = static_cast<uint32_t>(kHeight);
    f.scale = static_cast<float>(kScale);
    f.logical_width = static_cast<float>(kWidth);
    f.logical_height = static_cast<float>(kHeight);
    f.clear[3] = 1.0f;
    f.ops_first_seq = first_seq;
    f.op_count = op_count;
    f.ops = op_list;
    out_pkt.resize(65536);
    size_t written = 0;
    if (iv_wire_encode(&f, nullptr, 0, out_pkt.data(), out_pkt.size(), &written) != IV_OK) {
      return false;
    }
    out_pkt.resize(written);
    return true;
  };

  ivo_present_batch batch1 = {};
  ivo_fill(&batch1);
  CHECK(batch1.ops_first_seq == 1u && batch1.op_count == 7u);
  const ZanLease v2_op1 = {kEpochV2, 1, 1, 99, 0};
  std::vector<uint8_t> op_pkt1;
  CHECK(encode_v2_ops(v2_op1, batch1.ops_first_seq, batch1.ops, batch1.op_count, op_pkt1));
  ivo_sent(&batch1, batch1.op_count, 1);
  ivo_fill_end(&batch1);
  CHECK(ivo_g.unacked_ops.count == 7u && ivo_g.sent_op_seq == 7u);

  CHECK(gpu_api2->calls.encode(gpu_v2, v2_op1, wt.ctx, wt.target,
                               op_pkt1.data(), op_pkt1.size()));
  // The post-encode report acknowledges all 7 ops with no failure. The compile may have ended already, so
  // here and below a report may also carry the pipeline's one READY record.
  uint32_t ready_records = 0;
  auto take_ready_report = [&]() -> size_t {
    const size_t len = gpu_api2->take_report(gpu_v2, rep_buf, sizeof(rep_buf));
    if (!len) return 0;
    CHECK(len >= IV_REPORT_HEADER_BYTES && rd32(rep_buf + 0) == IV_REPORT_V3);
    const uint32_t count = rd32(rep_buf + 4);
    CHECK(len == IV_REPORT_HEADER_BYTES + static_cast<size_t>(count) * IV_REPORT_RECORD_BYTES);
    for (size_t at = IV_REPORT_HEADER_BYTES; at + IV_REPORT_RECORD_BYTES <= len;
         at += IV_REPORT_RECORD_BYTES) {
      CHECK(rd32(rep_buf + at) == IV_OP_G3D_PIPELINE_READY);
      CHECK(rd32(rep_buf + at + 8) == IV_G3D_OBJ_PIPELINE && rd32(rep_buf + at + 12) == 1u);
    }
    ready_records += count;
    CHECK(rd32(rep_buf + 12) == dev_g3d_caps && rd64(rep_buf + 16) == kEpochV2);
    CHECK(rd64(rep_buf + 32) == 7u && rd64(rep_buf + 48) == ready_records);
    ivo_report(rep_buf, len);
    return len;
  };
  CHECK(take_ready_report() != 0);
  CHECK(ivo_g.unacked_ops.count == 0u && ivo_g.acked_op_seq == 7u);
  CHECK(gpu_api2->calls.retire(gpu_v2, v2_op1));
  // Ready without another frame. A minute is for WARP on a busy runner.
  const ULONGLONG ready_until = GetTickCount64() + 60000;
  while (ivo_gpu3d_pipeline_status(1) == IVO_G3D_PIPELINE_PENDING && GetTickCount64() < ready_until) {
    if (!take_ready_report()) Sleep(2);
  }
  CHECK(ivo_gpu3d_pipeline_status(1) == IVO_G3D_PIPELINE_READY);
  CHECK(ready_records == 1u && ivo_g.dev_fail_total == 1u);  // fail_total counts READY too
  CHECK(ivo_g.stream_gen == gen_before);
  CHECK(g_ivo_outside_reset_calls == notify_after_init);

  // The pass is taken now, and drawn from the next packet.
  CHECK(ivo_gpu3d_pass_run(1, 4, 16, 16, 0, g3d_pass.data(),
                           static_cast<int>(g3d_pass.size())) == 1);
  CHECK(ivo_g.next_op_seq == 8u && ivo_g.unacked_ops.count == 1u);
  ivo_present_batch pass_batch = {};
  ivo_fill(&pass_batch);
  CHECK(pass_batch.ops_first_seq == 8u && pass_batch.op_count == 1u);
  const ZanLease v2_pass = {kEpochV2, 1, 2, 99, 0};
  std::vector<uint8_t> pass_pkt;
  CHECK(encode_v2_ops(v2_pass, pass_batch.ops_first_seq, pass_batch.ops, pass_batch.op_count, pass_pkt));
  ivo_sent(&pass_batch, pass_batch.op_count, 1);
  ivo_fill_end(&pass_batch);
  CHECK(gpu_api2->calls.encode(gpu_v2, v2_pass, wt.ctx, wt.target,
                               pass_pkt.data(), pass_pkt.size()));
  // Two-phase take_report: post-encode gets the 56B ok report, post-retire is empty.
  const size_t rlen1 = gpu_api2->take_report(gpu_v2, rep_buf, sizeof(rep_buf));
  CHECK(rlen1 == IV_REPORT_HEADER_BYTES);
  CHECK(rd32(rep_buf + 0) == IV_REPORT_V3 && rd32(rep_buf + 4) == 0u);
  CHECK(rd32(rep_buf + 12) == dev_g3d_caps);
  CHECK(rd64(rep_buf + 16) == kEpochV2 && rd64(rep_buf + 32) == 8u && rd64(rep_buf + 48) == 1u);
  CHECK(gpu_api2->calls.retire(gpu_v2, v2_pass));
  uint8_t retire_rep_buf[ZAN_MAX_REPORT] = {};
  CHECK(gpu_api2->take_report(gpu_v2, retire_rep_buf, sizeof(retire_rep_buf)) == 0);
  // Feed it into producer op-queue: normal ack drains unacked_ops to 0 with 0 resets.
  ivo_report(rep_buf, rlen1);
  CHECK(ivo_g.unacked_ops.count == 0u);
  CHECK(ivo_g.acked_op_seq == 8u);
  CHECK(ivo_g.dev_fail_total == 1u);
  CHECK(ivo_g.stream_gen == gen_before);
  CHECK(g_ivo_outside_reset_calls == notify_after_init);

  // Batch 2: real compile-failure IV_OP_PROGRAM queued by producer -> 72B IV_REPORT_V3
  // (IV_OP_FAIL_COMPILE for program 11) -> normal failure ack with 0 stream resets.
  const char* kBadHlsl = "not valid hlsl syntax {{{";
  CHECK(ivo_shader_create(1, 11, kBadHlsl, static_cast<int>(strlen(kBadHlsl))) == 1);
  CHECK(ivo_g.next_op_seq == 9u && ivo_g.unacked_ops.count == 1u);
  ivo_present_batch batch2 = {};
  ivo_fill(&batch2);
  CHECK(batch2.ops_first_seq == 9u && batch2.op_count == 1u);
  const ZanLease v2_op2 = {kEpochV2, 1, 3, 99, 0};
  std::vector<uint8_t> op_pkt2;
  CHECK(encode_v2_ops(v2_op2, batch2.ops_first_seq, batch2.ops, batch2.op_count, op_pkt2));
  ivo_sent(&batch2, batch2.op_count, 1);
  ivo_fill_end(&batch2);

  CHECK(gpu_api2->calls.encode(gpu_v2, v2_op2, wt.ctx, wt.target,
                               op_pkt2.data(), op_pkt2.size()));
  const size_t rlen2 = gpu_api2->take_report(gpu_v2, rep_buf, sizeof(rep_buf));
  CHECK(rlen2 == IV_REPORT_HEADER_BYTES + IV_REPORT_RECORD_BYTES);
  CHECK(rd32(rep_buf + 0) == IV_REPORT_V3 && rd32(rep_buf + 4) == 1u);
  CHECK(rd64(rep_buf + 32) == 9u && rd64(rep_buf + 48) == 2u);
  CHECK(rd32(rep_buf + IV_REPORT_HEADER_BYTES + 0) == IV_OP_FAIL_COMPILE);
  CHECK(rd32(rep_buf + IV_REPORT_HEADER_BYTES + 12) == 11u);
  CHECK(gpu_api2->calls.retire(gpu_v2, v2_op2));
  CHECK(gpu_api2->take_report(gpu_v2, retire_rep_buf, sizeof(retire_rep_buf)) == 0);
  ivo_report(rep_buf, rlen2);
  CHECK(ivo_g.unacked_ops.count == 0u);
  CHECK(ivo_g.acked_op_seq == 9u);
  CHECK(ivo_g.dev_fail_total == 2u);
  CHECK(ivo_u32_set_has(&ivo_g.failed_programs, 11u));
  CHECK(ivo_g.stream_gen == gen_before);
  CHECK(g_ivo_outside_reset_calls == notify_after_init);

  // Reset-recovery check on live level-7 `zan_remote.dll`: sidebar has queued 0 ops
  // (`next_op_seq == 0`), so feeding `ops=9` exercises `iv_remote_ops_report` past the
  // v1 guard (`handle_device_restart`), and a subsequent snapshot still emits IV_WIRE_V2.
  remote->report(rep_buf, rlen2);

  // Verify level-7 producer continues ticking cleanly after reset-recovery.
  remote->snapshot(sid, kSnapshot2, static_cast<uint32_t>(strlen(kSnapshot2)));
  CapturedPacket pkt2 = {};
  CHECK(tick_for_packet(remote, sink, now_ms, pkt2));
  CHECK(rd32(pkt2.bytes.data() + 8) == IV_WIRE_V2);
  CHECK(gpu_api2->calls.encode(gpu_v2, to_gpu_lease(pkt2.lease), wt.ctx, wt.target,
                               pkt2.bytes.data(), pkt2.bytes.size()));
  CHECK(gpu_api2->calls.retire(gpu_v2, to_gpu_lease(pkt2.lease)));
  remote->retire(pkt2.lease, 0);

  // Ungranted IMPORT MUST still be rejected pre-bind without device loss.
  const ZanLease v2_bad = {kEpochV2, 2, 1, 99, 0};
  {
    std::vector<uint8_t> bad_pkt = build_valid_v2_packet(v2_bad);
    wr32(bad_pkt.data() + 12, IV_CAP_SHADER | IV_CAP_IMPORT);
    CHECK(!gpu_api2->calls.encode(gpu_v2, v2_bad, wt.ctx, wt.target,
                                  bad_pkt.data(), bad_pkt.size()));
  }
  CHECK(!gpu_lost_fn(gpu_v2));
  remote->detach(sid);
  CHECK(gpu_api2->calls.unbind(gpu_v2, to_gpu_lease(pkt2.lease)));
  CHECK(gpu_api2->calls.unbind(gpu_v2, v2_op1));
  CHECK(gpu_api2->calls.destroy(gpu_v2));
  check_warp_refcounts(wt, "v2_probe_destroy");
  close_warp_target(wt);
  FreeLibrary(gpu_mod);
  CoUninitialize();
  if (g_failed) {
    fprintf(stderr, "remote_win_gpu_test --v2-probe: FAILED (%d/%d)\n", g_failed, g_checks);
    return 1;
  }
  printf("REMOTE_WIN_GPU_V2_PROBE_OK: %d/%d checks passed (level=7 IV_WIRE_V2 SHADER|LAYER + normal-ack 0-reset + reset-recovery)\n",
         g_checks, g_checks);
  return 0;
}

struct LiveAxCapture {
  int calls = 0;
  int last_sid = 0;
  zan::RemoteAxTree tree;
};

static void on_set_ax_tree(void* ctx, int sid, const uint8_t* bytes, size_t len) {
  auto* cap = static_cast<LiveAxCapture*>(ctx);
  if (!cap || !bytes || len == 0) return;
  if (cap->tree.ApplyWireUpdate(std::string_view(reinterpret_cast<const char*>(bytes), len))) {
    cap->calls++;
    cap->last_sid = sid;
  }
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc >= 4 && strcmp(argv[1], "--v2-probe") == 0) {
    return run_v2_report_probe(argv[2], argv[3]);
  }
  if (argc < 4) {
    fprintf(stderr,
            "usage: remote_win_gpu_test <zan_remote.dll> <zan_invar_gpu.dll> <zan_invar_gpu_test.dll>\n");
    return 2;
  }
  // Exercise the production reset threshold with synthetic timestamps.
  zan::WinRemoteWinPolicy policy;
  zan::WinRemoteEnvConfig env;
  env.shell_enabled = true;
  env.gpu_compositing_available = true;
  CHECK(policy.EvaluateStart(env, {1u, 0}).action == zan::WinRemoteAction::kUseRemote);
  CHECK(policy.OnDeviceLost(1000).action == zan::WinRemoteAction::kRebuildRemote);
  for (int i = 1; i <= 60; ++i)
    CHECK(!policy.OnPresentSuccess(1000 + i * 16));
  CHECK(!policy.OnPresentSuccess(30'999));
  CHECK(policy.OnPresentSuccess(31'000));
  CHECK(policy.recent_loss_count() == 0u);

  CoInitializeEx(nullptr, COINIT_MULTITHREADED);

  const std::wstring remote_path = widen_utf8(argv[1]);
  const std::wstring gpu_path = widen_utf8(argv[2]);
  const std::wstring gpu_test_path = widen_utf8(argv[3]);
  const bool use_hardware_cross_device =
      argc >= 5 && strcmp(argv[4], "--hardware") == 0;

  HMODULE remote_mod = LoadLibraryW(remote_path.c_str());
  HMODULE gpu_mod = LoadLibraryW(gpu_path.c_str());
  HMODULE gpu_test_mod = LoadLibraryW(gpu_test_path.c_str());
  CHECK(remote_mod != nullptr);
  CHECK(gpu_mod != nullptr);
  CHECK(gpu_test_mod != nullptr);
  if (!remote_mod || !gpu_mod || !gpu_test_mod) {
    fprintf(stderr, "FAIL: LoadLibraryW failed (err=%lu)\n",
            static_cast<unsigned long>(GetLastError()));
    return 1;
  }

  auto remote_v1_fn = reinterpret_cast<zan_remote_win_v1_fn>(
      GetProcAddress(remote_mod, "zan_remote_v1"));
  auto gpu_v1_fn = reinterpret_cast<zan_gpu_v1_fn>(
      GetProcAddress(gpu_mod, "zan_gpu_v1"));
  auto gpu_v2_fn = reinterpret_cast<zan_gpu_v2_fn>(
      GetProcAddress(gpu_mod, "zan_gpu_v2"));
  auto gpu_lost_fn = reinterpret_cast<zan_gpu_device_lost_fn>(
      GetProcAddress(gpu_mod, "zan_gpu_device_lost"));
  // Production zan_invar_gpu.dll MUST NOT export zan_gpu_test_fault.
  CHECK(GetProcAddress(gpu_mod, "zan_gpu_test_fault") == nullptr);

  auto gpu_test_v1_fn = reinterpret_cast<zan_gpu_v1_fn>(
      GetProcAddress(gpu_test_mod, "zan_gpu_v1"));
  auto gpu_test_v2_fn = reinterpret_cast<zan_gpu_v2_fn>(
      GetProcAddress(gpu_test_mod, "zan_gpu_v2"));
  auto gpu_test_lost_fn = reinterpret_cast<zan_gpu_device_lost_fn>(
      GetProcAddress(gpu_test_mod, "zan_gpu_device_lost"));
  auto gpu_test_fault_fn = reinterpret_cast<zan_gpu_test_fault_fn>(
      GetProcAddress(gpu_test_mod, "zan_gpu_test_fault"));

  CHECK(remote_v1_fn != nullptr);
  CHECK(gpu_v1_fn != nullptr);
  CHECK(gpu_v2_fn != nullptr);
  CHECK(gpu_lost_fn != nullptr);
  CHECK(gpu_test_v1_fn != nullptr);
  CHECK(gpu_test_v2_fn != nullptr);
  CHECK(gpu_test_lost_fn != nullptr);
  CHECK(gpu_test_fault_fn != nullptr);
  if (g_failed) return 1;

  const ZanRemoteWinApi* remote = remote_v1_fn();
  const ZanGpuApi* gpu_api = gpu_v1_fn();
  const ZanGpuApi2* gpu_api2 = gpu_v2_fn();
  const ZanGpuApi* gpu_test_api = gpu_test_v1_fn();
  const ZanGpuApi2* gpu_test_api2 = gpu_test_v2_fn();
  CHECK(remote != nullptr && remote->struct_size == sizeof(ZanRemoteWinApi));
  CHECK(remote->report != nullptr && remote->capabilities != nullptr &&
        remote->input_ax_action != nullptr &&
        (remote->capabilities() & ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL) != 0u);
  CHECK(gpu_api != nullptr && gpu_api->create != nullptr && gpu_api->encode != nullptr);
  CHECK(gpu_api2 != nullptr && gpu_api2->struct_size == sizeof(ZanGpuApi2) &&
        gpu_api2->calls.create != nullptr && gpu_api2->take_report != nullptr);
  CHECK(gpu_test_api != nullptr && gpu_test_api->create != nullptr);
  CHECK(gpu_test_api2 != nullptr && gpu_test_api2->struct_size == sizeof(ZanGpuApi2) &&
        gpu_test_api2->calls.create != nullptr && gpu_test_api2->take_report != nullptr);

  RemoteSinkState sink = {};
  double now_ms = qpc_now_ms();
  constexpr uint64_t kEpoch1 = 1;
  const int start_level = remote->start(
      &sink, on_wake, on_packet, kEpoch1,
      ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY | ZAN_REMOTE_CONTEXT_MENU |
          ZAN_REMOTE_TOP_TOOLBAR);
  CHECK(start_level == ZAN_REMOTE_WITH_SPLIT_HEADER);

  LiveAxCapture ax_cap = {};
  ZanRemoteWinInputCallbacks input_cb = {};
  input_cb.struct_size = sizeof(input_cb);
  input_cb.abi_version = ZAN_REMOTE_WIN_INPUT_ABI_V1;
  input_cb.context = &ax_cap;
  input_cb.set_ax_tree = on_set_ax_tree;
  CHECK(remote->set_input_callbacks(&input_cb) == 1);

  ZanInvarHostVtable vt = {};
  vt.struct_size = sizeof(vt);
  vt.invoke_json = on_invoke_json;
  vt.set_drag_rects = on_set_drag_rects;

  const int sid = remote->attach("sidebar", 7, 0, &vt, nullptr);
  CHECK(sid > 0);
  CHECK(remote->view(sid) == nullptr);  // Windowless logical surface on Windows.
  CHECK(remote->resize(sid, kWidth, kHeight, kScale) == 1);

  // ---- 1. Cold frame render + WARP readback on production zan_invar_gpu.dll ----
  WarpTarget wt1 = {};
  CHECK(open_warp_target(wt1));
  void* gpu1 = gpu_api->create(wt1.dev, wt1.ctx, kEpoch1);
  CHECK(gpu1 != nullptr);
  CHECK(!gpu_lost_fn(gpu1));

  remote->snapshot(sid, kSnapshot1, static_cast<uint32_t>(strlen(kSnapshot1)));
  CapturedPacket pkt1 = {};
  CHECK(tick_for_packet(remote, sink, now_ms, pkt1));
  CHECK(!pkt1.bytes.empty());
  CHECK(pkt1.lease.epoch == kEpoch1);
  CHECK(pkt1.lease.surface == static_cast<uint32_t>(sid));
  CHECK((pkt1.flags & (kWireFullFrame | kWireFullResources)) ==
        (kWireFullFrame | kWireFullResources));
  iv_frame pkt1_inspected = {};
  pkt1_inspected.struct_size = sizeof(pkt1_inspected);
  CHECK(iv_wire_inspect(pkt1.bytes.data(), pkt1.bytes.size(), &pkt1_inspected) == IV_OK);
  CHECK(pkt1_inspected.abi_version == IV_WIRE_V1);
  CHECK((pkt1_inspected.capabilities & IV_CAP_BACKDROP) == 0u);
  // Windows Remote upgrades legacy clear=0 sidebar attaches to transparent clear_bg=1
  // so shadowRoom and unpin-collapse regions reveal the webpage underneath.
  CHECK(pkt1_inspected.clear[0] == 0.0f && pkt1_inspected.clear[1] == 0.0f &&
        pkt1_inspected.clear[2] == 0.0f && pkt1_inspected.clear[3] == 0.0f);

  // Verify live zan_remote.dll emits a parseable UIA accessibility tree via set_ax_tree
  // containing the Sidebar landmark and invocable controls, and accepts input_ax_action.
  CHECK(ax_cap.calls >= 1 && ax_cap.last_sid == sid && !ax_cap.tree.empty());
  bool saw_sidebar_nav = false;
  bool saw_address_bar = false;
  bool saw_create_new = false;
  bool saw_zan_menu = false;
  int32_t invocable_widget = 0;
  std::vector<int32_t> ax_stack = ax_cap.tree.ShownChildren(0);
  while (!ax_stack.empty()) {
    const int32_t nid = ax_stack.back();
    ax_stack.pop_back();
    if (const auto* n = ax_cap.tree.Find(nid)) {
      if (n->label == "Sidebar" && (n->role == "Navigation" || n->role == "Group")) {
        const auto rb = ax_cap.tree.ResolveBounds(nid);
        if (!rb.offscreen && rb.w > 0.0 && rb.h > 0.0) saw_sidebar_nav = true;
      }
      if (n->label == "Address Bar") saw_address_bar = true;
      if (n->label == "Create New" && n->role == "Button") saw_create_new = true;
      if (n->label == "Zan Menu" && n->role == "Button") saw_zan_menu = true;
      if (invocable_widget == 0 && n->widget != 0 && n->HasAction('a')) invocable_widget = n->widget;
      for (int32_t child : ax_cap.tree.ShownChildren(nid)) ax_stack.push_back(child);
    }
  }
  CHECK(saw_sidebar_nav);
  CHECK(saw_address_bar);
  CHECK(saw_create_new);
  CHECK(saw_zan_menu);
  CHECK(invocable_widget != 0);
  CHECK(remote->set_input_callbacks(nullptr) == 1);
  CHECK(pkt1_inspected.backdrop == 0u);

  CHECK(gpu_api->encode(gpu1, to_gpu_lease(pkt1.lease), wt1.ctx, wt1.target,
                        pkt1.bytes.data(), pkt1.bytes.size()));
  CHECK(!gpu_lost_fn(gpu1));
  CHECK(refs_of(wt1.target) == wt1.target_base + 1);

  std::vector<uint8_t> px1;
  CHECK(readback_bgra(wt1, px1));
  const PixelStats st1 = analyze_pixels(px1);
  printf("remote_win_gpu_test: [frame1] bytes=%zu non_zero=%zu distinct_colors=%zu\n",
         pkt1.bytes.size(), st1.non_zero, st1.distinct_colors);
  CHECK(st1.non_zero > 5000);
  CHECK(st1.distinct_colors > 16);

  CHECK(gpu_api->retire(gpu1, to_gpu_lease(pkt1.lease)));
  remote->retire(pkt1.lease, 0);
  CHECK(refs_of(wt1.target) == wt1.target_base);

  // Settle any initial entrance/theme transition so frame 1 is a steady baseline.
  // Explicitly distinguish kIdle from kError (never swallow tick failures).
  now_ms = std::max(now_ms, qpc_now_ms()) + 2000.0;
  for (int s = 0; s < 2; ++s) {
    CapturedPacket settle_pkt = {};
    const TickStatus st = tick_once(remote, sink, now_ms, settle_pkt);
    CHECK(st != TickStatus::kError);
    if (st != TickStatus::kPacket) break;
    CHECK(gpu_api->encode(gpu1, to_gpu_lease(settle_pkt.lease), wt1.ctx,
                          wt1.target, settle_pkt.bytes.data(),
                          settle_pkt.bytes.size()));
    CHECK(!gpu_lost_fn(gpu1));
    CHECK(readback_bgra(wt1, px1));
    CHECK(gpu_api->retire(gpu1, to_gpu_lease(settle_pkt.lease)));
    remote->retire(settle_pkt.lease, 0);
    CHECK(refs_of(wt1.target) == wt1.target_base);
    pkt1 = std::move(settle_pkt);
  }

  // ---- 2. Incremental sidebar state update (transparent clear_bg=1) ----
  remote->snapshot(sid, kSnapshot2, static_cast<uint32_t>(strlen(kSnapshot2)));
  CapturedPacket pkt2 = {};
  CHECK(tick_for_packet(remote, sink, now_ms, pkt2));
  CHECK(!pkt2.bytes.empty());
  CHECK(pkt2.lease.serial > pkt1.lease.serial);
  CHECK((pkt2.flags & kWireFullFrame) == 0u);
  CHECK((pkt2.flags & kWireFullResources) == 0u);

  WireHeaderInfo hdr2 = {};
  CHECK(parse_wire_header(pkt2.bytes, hdr2));
  CHECK(hdr2.serial == pkt2.lease.serial);
  CHECK(hdr2.base_serial == pkt1.lease.serial);
  CHECK(!hdr2.damage.empty());

  CHECK(gpu_api->encode(gpu1, to_gpu_lease(pkt2.lease), wt1.ctx, wt1.target,
                        pkt2.bytes.data(), pkt2.bytes.size()));
  CHECK(!gpu_lost_fn(gpu1));
  std::vector<uint8_t> px2;
  CHECK(readback_bgra(wt1, px2));
  size_t diff_px = 0;
  size_t same_px = 0;
  for (size_t i = 0; i < px1.size(); i += 4) {
    if (memcmp(px1.data() + i, px2.data() + i, 4) == 0) same_px++;
    else diff_px++;
  }
  printf("remote_win_gpu_test: [frame2] bytes=%zu flags=%u damage_rects=%zu diff_px=%zu same_px=%zu\n",
         pkt2.bytes.size(), pkt2.flags, hdr2.damage.size(), diff_px, same_px);
  CHECK(diff_px > 500);
  CHECK(same_px > 5000);

  CHECK(gpu_api->retire(gpu1, to_gpu_lease(pkt2.lease)));
  remote->retire(pkt2.lease, 0);
  CHECK(refs_of(wt1.target) == wt1.target_base);

  // ---- 4. Invalid inputs / single-field lease tampering on a FRESH unconsumed packet ----
  remote->snapshot(sid, kSnapshot3, static_cast<uint32_t>(strlen(kSnapshot3)));
  CapturedPacket pkt3 = {};
  CHECK(tick_for_packet(remote, sink, now_ms, pkt3));
  CHECK(!pkt3.bytes.empty());
  CHECK(pkt3.lease.serial > pkt2.lease.serial);

  std::vector<uint8_t> px_before_invalid;
  CHECK(readback_bgra(wt1, px_before_invalid));

  // Mutate ONLY epoch (must reject before touching iv_gpu_* or wt1.target).
  ZanLease bad_epoch = to_gpu_lease(pkt3.lease);
  bad_epoch.epoch = kEpoch1 + 99;
  CHECK(!gpu_api->encode(gpu1, bad_epoch, wt1.ctx, wt1.target,
                         pkt3.bytes.data(), pkt3.bytes.size()));
  CHECK(!gpu_api->retire(gpu1, bad_epoch));
  CHECK(!gpu_api->unbind(gpu1, bad_epoch));

  // Mutate ONLY slot.
  ZanLease bad_slot = to_gpu_lease(pkt3.lease);
  bad_slot.slot = 99;
  CHECK(!gpu_api->encode(gpu1, bad_slot, wt1.ctx, wt1.target,
                         pkt3.bytes.data(), pkt3.bytes.size()));
  CHECK(!gpu_api->retire(gpu1, bad_slot));

  // Mutate ONLY generation.
  ZanLease bad_gen = to_gpu_lease(pkt3.lease);
  bad_gen.generation = pkt3.lease.generation + 77;
  CHECK(!gpu_api->encode(gpu1, bad_gen, wt1.ctx, wt1.target,
                         pkt3.bytes.data(), pkt3.bytes.size()));
  CHECK(!gpu_api->unbind(gpu1, bad_gen));

  // Mutate ONLY serial.
  ZanLease bad_serial = to_gpu_lease(pkt3.lease);
  bad_serial.serial = pkt3.lease.serial + 1;
  CHECK(!gpu_api->encode(gpu1, bad_serial, wt1.ctx, wt1.target,
                         pkt3.bytes.data(), pkt3.bytes.size()));

  // Truncated packet with valid higher-generation header & matching outer lease:
  // iv_wire_inspect MUST reject before iv_gpu_bind so original generation binding survives.
  CHECK(pkt3.bytes.size() > 160);
  std::vector<uint8_t> trunc_high_gen(pkt3.bytes.begin(), pkt3.bytes.begin() + 160);
  const uint32_t full_flags = kWireFullFrame | kWireFullResources;
  const uint64_t next_gen = pkt3.lease.generation + 1;
  memcpy(trunc_high_gen.data() + 20, &full_flags, sizeof(full_flags));
  memcpy(trunc_high_gen.data() + 40, &next_gen, sizeof(next_gen));
  ZanLease high_gen_lease = to_gpu_lease(pkt3.lease);
  high_gen_lease.generation = next_gen;
  CHECK(!gpu_api->encode(gpu1, high_gen_lease, wt1.ctx, wt1.target,
                         trunc_high_gen.data(), trunc_high_gen.size()));

  // Structurally valid higher-generation wire v2 packet sent to a v1 device:
  // prove iv_wire_inspect accepts it first, then verify abi_version != IV_WIRE_V1
  // rejects BEFORE iv_gpu_bind so the original generation binding survives.
  ZanLease high_gen_v2_lease = high_gen_lease;
  high_gen_v2_lease.serial = 1;
  const std::vector<uint8_t> valid_high_gen_v2 =
      build_valid_v2_packet(high_gen_v2_lease);
  iv_frame v2_inspected = {};
  v2_inspected.struct_size = sizeof(v2_inspected);
  CHECK(iv_wire_inspect(valid_high_gen_v2.data(), valid_high_gen_v2.size(),
                        &v2_inspected) == IV_OK);
  CHECK(v2_inspected.abi_version == IV_WIRE_V2);
  CHECK(!gpu_api->encode(gpu1, high_gen_v2_lease, wt1.ctx, wt1.target,
                         valid_high_gen_v2.data(), valid_high_gen_v2.size()));

  // Structurally valid higher-generation wire v1 packet with non-zero backdrop:
  // prove iv_wire_inspect accepts it (with IV_CAP_BACKDROP), then verify
  // zan_gpu_win.cpp rejects BEFORE iv_gpu_bind so original binding survives.
  const std::vector<uint8_t> valid_high_gen_backdrop =
      build_valid_v1_backdrop_packet(high_gen_v2_lease, 1u);
  iv_frame bd_inspected = {};
  bd_inspected.struct_size = sizeof(bd_inspected);
  CHECK(iv_wire_inspect(valid_high_gen_backdrop.data(),
                        valid_high_gen_backdrop.size(),
                        &bd_inspected) == IV_OK);
  CHECK(bd_inspected.abi_version == IV_WIRE_V1);
  CHECK(bd_inspected.capabilities == IV_CAP_BACKDROP);
  CHECK(bd_inspected.backdrop == 1u);
  CHECK(!gpu_api->encode(gpu1, high_gen_v2_lease, wt1.ctx, wt1.target,
                         valid_high_gen_backdrop.data(),
                         valid_high_gen_backdrop.size()));

  // Structurally valid higher-generation wire v1 packet claiming ungranted
  // IV_CAP_BACKDROP with backdrop == 0: zan_gpu_win.cpp does not advertise
  // IV_CAP_BACKDROP, so it MUST pre-reject by capabilities before iv_gpu_bind.
  const std::vector<uint8_t> valid_high_gen_backdrop_cap =
      build_valid_v1_backdrop_packet(high_gen_v2_lease, 0u);
  iv_frame bd_cap_inspected = {};
  bd_cap_inspected.struct_size = sizeof(bd_cap_inspected);
  CHECK(iv_wire_inspect(valid_high_gen_backdrop_cap.data(),
                        valid_high_gen_backdrop_cap.size(),
                        &bd_cap_inspected) == IV_OK);
  CHECK(bd_cap_inspected.abi_version == IV_WIRE_V1);
  CHECK(bd_cap_inspected.capabilities == IV_CAP_BACKDROP);
  CHECK(bd_cap_inspected.backdrop == 0u);
  CHECK(!gpu_api->encode(gpu1, high_gen_v2_lease, wt1.ctx, wt1.target,
                         valid_high_gen_backdrop_cap.data(),
                         valid_high_gen_backdrop_cap.size()));

  // Null / zero / oversized / malformed wire payloads.
  CHECK(!gpu_api->encode(gpu1, to_gpu_lease(pkt3.lease), wt1.ctx, wt1.target,
                         nullptr, 64));
  CHECK(!gpu_api->encode(gpu1, to_gpu_lease(pkt3.lease), wt1.ctx, wt1.target,
                         pkt3.bytes.data(), 0));
  CHECK(!gpu_api->encode(gpu1, to_gpu_lease(pkt3.lease), wt1.ctx, wt1.target,
                         pkt3.bytes.data(), ZAN_MAX_FRAME + 1));
  const uint8_t garbage[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  CHECK(!gpu_api->encode(gpu1, to_gpu_lease(pkt3.lease), wt1.ctx, wt1.target,
                         garbage, sizeof(garbage)));

  // Target pixels, device_lost state, and COM refcounts MUST remain untouched.
  std::vector<uint8_t> px_after_invalid;
  CHECK(readback_bgra(wt1, px_after_invalid));
  CHECK(px_after_invalid == px_before_invalid);
  CHECK(!gpu_lost_fn(gpu1));
  CHECK(refs_of(wt1.target) == wt1.target_base);

  // Replaying the unmodified fresh packet pkt3 MUST still succeed (no state corruption).
  CHECK(gpu_api->encode(gpu1, to_gpu_lease(pkt3.lease), wt1.ctx, wt1.target,
                        pkt3.bytes.data(), pkt3.bytes.size()));
  CHECK(!gpu_lost_fn(gpu1));
  CHECK(gpu_api->retire(gpu1, to_gpu_lease(pkt3.lease)));
  remote->retire(pkt3.lease, 0);
  CHECK(refs_of(wt1.target) == wt1.target_base);

  // ---- 4b. Overlay surface at fractional 1.5x DPI: full resize, zan_remote_card, and resize_region ----
  // Regression for positional iv_bounds initialization putting scale into left and zeroing scale.
  {
    const int ov_sid = remote->attach("overlay", 7, 1, &vt, nullptr);
    CHECK(ov_sid > 0);
    constexpr double kOvW = 960.0;
    constexpr double kOvH = 680.0;
    constexpr double kOvScale = 1.5;
    CHECK(remote->resize(ov_sid, kOvW, kOvH, kOvScale) == 1);
    static const char kOvSnap[] =
        R"({"overlay":{"open":true,"seq":1,"intent":"settings"}})";
    remote->snapshot(ov_sid, kOvSnap, static_cast<uint32_t>(strlen(kOvSnap)));

    CapturedPacket ov_pkt = {};
    bool got_ov = false;
    for (int step = 0; step < 30 && !got_ov; ++step) {
      now_ms += 16.0;
      CHECK(remote->tick(now_ms) == 1);
      for (auto it = sink.packets.begin(); it != sink.packets.end();) {
        if (it->lease.surface == static_cast<uint32_t>(ov_sid)) {
          ov_pkt = std::move(*it);
          sink.packets.erase(it);
          got_ov = true;
          break;
        }
        remote->retire(it->lease, 1);
        it = sink.packets.erase(it);
      }
    }
    CHECK(got_ov);
    iv_frame ov_ins = {};
    ov_ins.struct_size = sizeof(ov_ins);
    CHECK(iv_wire_inspect(ov_pkt.bytes.data(), ov_pkt.bytes.size(), &ov_ins) == IV_OK);
    const uint32_t expected_ov_w =
        static_cast<uint32_t>(ZanRemotePixelExtent(0.0, kOvW, kOvScale));
    const uint32_t expected_ov_h =
        static_cast<uint32_t>(ZanRemotePixelExtent(0.0, kOvH, kOvScale));
    CHECK(ov_ins.width == expected_ov_w);
    CHECK(ov_ins.height == expected_ov_h);
    CHECK(fabsf(ov_ins.scale - static_cast<float>(kOvScale)) < 1e-4f);

    D3D11_TEXTURE2D_DESC ov_desc = {};
    ov_desc.Width = expected_ov_w;
    ov_desc.Height = expected_ov_h;
    ov_desc.MipLevels = 1;
    ov_desc.ArraySize = 1;
    ov_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    ov_desc.SampleDesc.Count = 1;
    ov_desc.Usage = D3D11_USAGE_DEFAULT;
    ov_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* ov_tex = nullptr;
    CHECK(SUCCEEDED(wt1.dev->CreateTexture2D(&ov_desc, nullptr, &ov_tex)) && ov_tex != nullptr);
    CHECK(gpu_api->encode(gpu1, to_gpu_lease(ov_pkt.lease), wt1.ctx, ov_tex,
                          ov_pkt.bytes.data(), ov_pkt.bytes.size()));
    CHECK(gpu_api->retire(gpu1, to_gpu_lease(ov_pkt.lease)));
    remote->retire(ov_pkt.lease, 0);
    if (ov_tex) ov_tex->Release();

    // Settings overlay reports a card region; box.scale must be non-zero for zan_remote_card to accept it.
    const ZanRemoteRegion card_reg = remote->region(ov_sid);
    CHECK(card_reg.width > 0 && card_reg.height > 0);
    CHECK(card_reg.x >= 0 && card_reg.y >= 0);
    CHECK(card_reg.x + card_reg.width <= static_cast<int>(kOvW));
    CHECK(card_reg.y + card_reg.height <= static_cast<int>(kOvH));
    CHECK(remote->resize_region(ov_sid, kOvW, kOvH, kOvScale, card_reg) == 1);

    CapturedPacket reg_pkt = {};
    bool got_reg = false;
    for (int step = 0; step < 30 && !got_reg; ++step) {
      now_ms += 16.0;
      CHECK(remote->tick(now_ms) == 1);
      for (auto it = sink.packets.begin(); it != sink.packets.end();) {
        if (it->lease.surface == static_cast<uint32_t>(ov_sid)) {
          reg_pkt = std::move(*it);
          sink.packets.erase(it);
          got_reg = true;
          break;
        }
        remote->retire(it->lease, 1);
        it = sink.packets.erase(it);
      }
    }
    CHECK(got_reg);
    iv_frame reg_ins = {};
    reg_ins.struct_size = sizeof(reg_ins);
    CHECK(iv_wire_inspect(reg_pkt.bytes.data(), reg_pkt.bytes.size(), &reg_ins) == IV_OK);
    const uint32_t expected_reg_w = static_cast<uint32_t>(
        ZanRemotePixelExtent(card_reg.x, card_reg.width, kOvScale));
    const uint32_t expected_reg_h = static_cast<uint32_t>(
        ZanRemotePixelExtent(card_reg.y, card_reg.height, kOvScale));
    CHECK(reg_ins.width == expected_reg_w);
    CHECK(reg_ins.height == expected_reg_h);

    D3D11_TEXTURE2D_DESC reg_desc = ov_desc;
    reg_desc.Width = expected_reg_w;
    reg_desc.Height = expected_reg_h;
    ID3D11Texture2D* reg_tex = nullptr;
    CHECK(SUCCEEDED(wt1.dev->CreateTexture2D(&reg_desc, nullptr, &reg_tex)) && reg_tex != nullptr);
    CHECK(gpu_api->encode(gpu1, to_gpu_lease(reg_pkt.lease), wt1.ctx, reg_tex,
                          reg_pkt.bytes.data(), reg_pkt.bytes.size()));
    CHECK(gpu_api->retire(gpu1, to_gpu_lease(reg_pkt.lease)));
    remote->retire(reg_pkt.lease, 0);
    if (reg_tex) reg_tex->Release();

    CHECK(gpu_api->unbind(gpu1, to_gpu_lease(reg_pkt.lease)));
    remote->detach(ov_sid);
  }

  // ---- 5. Clean unbind + destroy on production zan_invar_gpu.dll -> 0 COM leak ----
  CHECK(gpu_api->unbind(gpu1, to_gpu_lease(pkt3.lease)));
  CHECK(gpu_api->destroy(gpu1));
  gpu1 = nullptr;
  check_warp_refcounts(wt1, "prod_destroy");
  close_warp_target(wt1);

  // ---- 3. IV_DEVICE_LOST with in-flight lease + epoch+1 restart + cold pixel parity ----
  // Advance past tab-switch transitions and wait for either idle or 2 consecutive
  // pixel-identical frames on epoch 2 (never swallowing tick errors) before
  // capturing `px_cold_ref` and holding `held_pkt` in flight.
  now_ms = std::max(now_ms, qpc_now_ms()) + 5000.0;
  constexpr uint64_t kEpoch2 = 2;
  constexpr uint64_t kEpoch3 = 3;
  WarpTarget wt_lost = {};
  CHECK(open_warp_target(wt_lost));
  void* gpu_lost = gpu_test_api->create(wt_lost.dev, wt_lost.ctx, kEpoch2);
  CHECK(gpu_lost != nullptr);
  CHECK(!gpu_test_lost_fn(gpu_lost));
  CHECK(remote->restart(kEpoch2) == 1);

  CapturedPacket held_pkt = {};
  std::vector<uint8_t> px_cold_ref;
  bool have_held = false;
  bool baseline_stable = false;
  int consecutive_compares = 0;
  for (int i = 0; i < 16; ++i) {
    CapturedPacket cur_pkt = {};
    const TickStatus st = tick_once(remote, sink, now_ms, cur_pkt);
    CHECK(st != TickStatus::kError);
    if (st == TickStatus::kError) break;
    if (st == TickStatus::kIdle) {
      if (have_held && consecutive_compares > 0) {
        baseline_stable = true;
        break;
      }
      continue;
    }
    CHECK(cur_pkt.lease.epoch == kEpoch2);
    if (have_held) {
      // Retire previous in-flight lease BEFORE re-encoding into the same `wt_lost.target`.
      CHECK(gpu_test_api->retire(gpu_lost, to_gpu_lease(held_pkt.lease)));
      remote->retire(held_pkt.lease, 0);
      CHECK(refs_of(wt_lost.target) == wt_lost.target_base);
    }
    CHECK(gpu_test_api->encode(gpu_lost, to_gpu_lease(cur_pkt.lease), wt_lost.ctx,
                               wt_lost.target, cur_pkt.bytes.data(),
                               cur_pkt.bytes.size()));
    std::vector<uint8_t> px_cur;
    CHECK(readback_bgra(wt_lost, px_cur));
    if (have_held) {
      consecutive_compares++;
      const bool identical = (px_cur == px_cold_ref);
      held_pkt = std::move(cur_pkt);
      px_cold_ref = std::move(px_cur);
      if (identical) {
        baseline_stable = true;
        break;
      }
    } else {
      held_pkt = std::move(cur_pkt);
      px_cold_ref = std::move(px_cur);
      have_held = true;
      // Force a second consecutive frame to exercise retire-before-encode + pixel parity.
      remote->invalidate(sid);
    }
  }
  printf("remote_win_gpu_test: [baseline_stable] compares=%d\n", consecutive_compares);
  CHECK(have_held && baseline_stable && consecutive_compares >= 1);

  // Keep slot 0 lease IN-FLIGHT: non-lost destroy MUST fail.
  CHECK(refs_of(wt_lost.target) == wt_lost.target_base + 1);
  CHECK(!gpu_test_api->destroy(gpu_lost));

  // Produce next packet on another slot and trigger IV_DEVICE_LOST.
  remote->invalidate(sid);
  CapturedPacket lost_pkt = {};
  CHECK(tick_for_packet(remote, sink, now_ms, lost_pkt));
  CHECK(lost_pkt.lease.slot != held_pkt.lease.slot);

  gpu_test_fault_fn(kFaultDeviceRemoved, static_cast<long>(DXGI_ERROR_DEVICE_REMOVED));
  CHECK(!gpu_test_api->encode(gpu_lost, to_gpu_lease(lost_pkt.lease), wt_lost.ctx,
                              wt_lost.target, lost_pkt.bytes.data(),
                              lost_pkt.bytes.size()));
  gpu_test_fault_fn(0, 0);
  CHECK(gpu_test_lost_fn(gpu_lost));
  // Sticky device-lost state: subsequent encodes fail even after fault disarmed.
  CHECK(!gpu_test_api->encode(gpu_lost, to_gpu_lease(lost_pkt.lease), wt_lost.ctx,
                              wt_lost.target, lost_pkt.bytes.data(),
                              lost_pkt.bytes.size()));
  CHECK(gpu_test_lost_fn(gpu_lost));

  // Destroy MUST succeed even while held_pkt's lease is still in flight.
  CHECK(gpu_test_api->destroy(gpu_lost));
  gpu_lost = nullptr;
  remote->retire(held_pkt.lease, 1);
  remote->retire(lost_pkt.lease, 1);
  check_warp_refcounts(wt_lost, "device_lost_destroy");
  close_warp_target(wt_lost);

  // Rebuild fresh WARP device + production GPU at epoch + 1, restart remote host.
  WarpTarget wt_recovered = {};
  CHECK(open_warp_target(wt_recovered));
  void* gpu_rec = gpu_api->create(wt_recovered.dev, wt_recovered.ctx, kEpoch3);
  CHECK(gpu_rec != nullptr);
  CHECK(remote->restart(kEpoch3) == 1);

  CapturedPacket rec_pkt = {};
  CHECK(tick_for_packet(remote, sink, now_ms, rec_pkt));
  CHECK(rec_pkt.lease.epoch == kEpoch3);
  CHECK((rec_pkt.flags & (kWireFullFrame | kWireFullResources)) ==
        (kWireFullFrame | kWireFullResources));
  CHECK(gpu_api->encode(gpu_rec, to_gpu_lease(rec_pkt.lease), wt_recovered.ctx,
                        wt_recovered.target, rec_pkt.bytes.data(),
                        rec_pkt.bytes.size()));
  std::vector<uint8_t> px_recovered;
  CHECK(readback_bgra(wt_recovered, px_recovered));
  CHECK(px_recovered.size() == px_cold_ref.size());
  const bool rec_eq =
      (px_recovered.size() == px_cold_ref.size() &&
       memcmp(px_recovered.data(), px_cold_ref.data(), px_cold_ref.size()) == 0);
  if (!rec_eq) {
    size_t rec_diff_px = 0;
    int max_delta = 0;
    int shown = 0;
    printf("remote_win_gpu_test: [rec_mismatch] rec_flags=%u rec_bytes=%zu\n",
           rec_pkt.flags, rec_pkt.bytes.size());
    for (int y = 0; y < kHeight; ++y) {
      for (int x = 0; x < kWidth; ++x) {
        const size_t off = (static_cast<size_t>(y) * kWidth + x) * 4;
        if (off + 4 > px_recovered.size() || off + 4 > px_cold_ref.size()) continue;
        if (memcmp(px_recovered.data() + off, px_cold_ref.data() + off, 4) != 0) {
          rec_diff_px++;
          for (int c = 0; c < 4; ++c) {
            int d = static_cast<int>(px_recovered[off + c]) - static_cast<int>(px_cold_ref[off + c]);
            if (d < 0) d = -d;
            if (d > max_delta) max_delta = d;
          }
          if (shown < 5) {
            printf("remote_win_gpu_test: [rec_diff %d] (%d,%d) ref=%02x%02x%02x%02x rec=%02x%02x%02x%02x\n",
                   shown, x, y,
                   px_cold_ref[off], px_cold_ref[off + 1], px_cold_ref[off + 2], px_cold_ref[off + 3],
                   px_recovered[off], px_recovered[off + 1], px_recovered[off + 2], px_recovered[off + 3]);
            shown++;
          }
        }
      }
    }
    printf("remote_win_gpu_test: [rec_mismatch_summary] diff_px=%zu max_delta=%d\n",
           rec_diff_px, max_delta);
  }
  CHECK(memcmp(px_recovered.data(), px_cold_ref.data(), px_cold_ref.size()) == 0);

  CHECK(gpu_api->retire(gpu_rec, to_gpu_lease(rec_pkt.lease)));
  remote->retire(rec_pkt.lease, 0);

  // Dispatch a real accessibility activate action into live zan_remote.dll after
  // IV_DEVICE_LOST recovery parity so activating a menu opener (e.g. Create New)
  // cannot arm a 240 ms real-clock POPUP_HOLD_MS fallback timer across px_cold_ref
  // and px_recovered (`view_logic_at` samples real QPC `ivr_now()`, not synthetic `now_ms`).
  const std::string ax_act =
      zan::RemoteAxTree::FormatActionJson(sid, invocable_widget, "activate");
  CHECK(!ax_act.empty());
  remote->input_ax_action(sid, ax_act.data(), ax_act.size());
  {
    const size_t before_ax = sink.packets.size();
    now_ms += 16.0;
    CHECK(remote->tick(now_ms) == 1);
    for (size_t i = before_ax; i < sink.packets.size(); ++i) {
      remote->retire(sink.packets[i].lease, 1);
    }
    sink.packets.resize(before_ax);
  }

  remote->detach(sid);
  CHECK(gpu_api->unbind(gpu_rec, to_gpu_lease(rec_pkt.lease)));
  CHECK(gpu_api->destroy(gpu_rec));
  gpu_rec = nullptr;
  check_warp_refcounts(wt_recovered, "recovered_destroy");
  close_warp_target(wt_recovered);

  // ---- 6. Deferred invoke anti-misrouting when detach + attach reuses same sid ----
  int old_b_invokes = 0;
  int new_b_invokes = 0;
  ReuseProbeCtx probe_a = {};
  probe_a.remote = remote;
  probe_a.vt_new.struct_size = sizeof(probe_a.vt_new);
  probe_a.vt_new.invoke_json = on_invoke_count;
  probe_a.vt_new.set_drag_rects = on_set_drag_rects;
  probe_a.ctx_b_new = &new_b_invokes;

  ZanInvarHostVtable vt_a = {};
  vt_a.struct_size = sizeof(vt_a);
  vt_a.invoke_json = on_invoke_reuse_a;
  vt_a.set_drag_rects = on_set_drag_rects;

  ZanInvarHostVtable vt_b_old = {};
  vt_b_old.struct_size = sizeof(vt_b_old);
  vt_b_old.invoke_json = on_invoke_count;
  vt_b_old.set_drag_rects = on_set_drag_rects;

  const int sid_a = remote->attach("sidebar", 7, 0, &vt_a, &probe_a);
  const int sid_b = remote->attach("sidebar", 7, 0, &vt_b_old, &old_b_invokes);
  CHECK(sid_a > 0 && sid_b > 0 && sid_a != sid_b);
  probe_a.sid_b = sid_b;
  CHECK(remote->resize(sid_a, kWidth, kHeight, kScale) == 1);
  CHECK(remote->resize(sid_b, kWidth, kHeight, kScale) == 1);
  remote->snapshot(sid_a, kSnapshot1, static_cast<uint32_t>(strlen(kSnapshot1)));
  remote->snapshot(sid_b, kSnapshot1, static_cast<uint32_t>(strlen(kSnapshot1)));

  // Arm only after both snapshots so detach+reattach fires inside tick()'s g_pending drain.
  old_b_invokes = 0;
  new_b_invokes = 0;
  probe_a.invokes = 0;
  probe_a.armed = true;

  const size_t pkts_before_reuse = sink.packets.size();
  for (int i = 0; i < 4 && probe_a.invokes == 0; ++i) {
    now_ms += 16.0;
    CHECK(remote->tick(now_ms) == 1);
  }
  for (size_t i = pkts_before_reuse; i < sink.packets.size(); ++i) {
    remote->retire(sink.packets[i].lease, 1);
  }
  printf("remote_win_gpu_test: [sid_reuse] sid_b=%d reused_sid=%d a_invokes=%d old_b=%d sync_attach_b=%d post_attach_new_b=%d\n",
         sid_b, probe_a.reused_sid, probe_a.invokes, old_b_invokes, probe_a.sync_attach_b, new_b_invokes);
  CHECK(probe_a.invokes > 0);
  CHECK(probe_a.reused_sid == sid_b);
  CHECK(old_b_invokes == 0);
  CHECK(new_b_invokes == 0);
  remote->detach(sid_a);
  if (probe_a.reused_sid > 0) remote->detach(probe_a.reused_sid);

  // ---- 7. Cross-device shared-texture NT handle + ID3D11Fence E2E ----
  // Mirrors Chromium GPU process: Device A (Chromium D3DImageBackingFactory)
  // creates a BGRA8 shared NT-handle texture; Device B (ZanGpuService's
  // dedicated same-adapter ID3D11Device) opens it via OpenSharedResource1,
  // replays via production zan_invar_gpu.dll, flushes & signals a cross-device
  // ID3D11Fence, and Device A waits on the fence and reads back pixels.
  {
    constexpr uint64_t kEpoch4 = 4;
    D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    ID3D11Device* dev_a = nullptr;
    ID3D11DeviceContext* ctx_a = nullptr;
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        use_hardware_cross_device ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP,
        nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 4, D3D11_SDK_VERSION,
        &dev_a, nullptr, &ctx_a);
    CHECK(SUCCEEDED(hr) && dev_a && ctx_a);

    IDXGIDevice* dxgi_a = nullptr;
    IDXGIAdapter* adapter_a = nullptr;
    if (dev_a) {
      hr = dev_a->QueryInterface(IID_PPV_ARGS(&dxgi_a));
      CHECK(SUCCEEDED(hr) && dxgi_a);
    }
    if (dxgi_a) {
      hr = dxgi_a->GetAdapter(&adapter_a);
      CHECK(SUCCEEDED(hr) && adapter_a);
    }
    DXGI_ADAPTER_DESC adesc = {};
    if (adapter_a) {
      CHECK(SUCCEEDED(adapter_a->GetDesc(&adesc)));
      printf("remote_win_gpu_test: [cross_device] mode=%s adapter_luid=%08lx:%08lx\n",
             use_hardware_cross_device ? "HARDWARE" : "WARP",
             static_cast<unsigned long>(adesc.AdapterLuid.HighPart),
             static_cast<unsigned long>(adesc.AdapterLuid.LowPart));
    }

    // Create Device B on the exact same IDXGIAdapter as Device A.
    ID3D11Device* dev_b = nullptr;
    ID3D11DeviceContext* ctx_b = nullptr;
    if (adapter_a) {
      hr = D3D11CreateDevice(
          adapter_a, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
          D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 4, D3D11_SDK_VERSION,
          &dev_b, nullptr, &ctx_b);
      CHECK(SUCCEEDED(hr) && dev_b && ctx_b);
    }

    ID3D11Device5* dev_a5 = nullptr;
    ID3D11Device5* dev_b5 = nullptr;
    ID3D11DeviceContext4* ctx_a4 = nullptr;
    ID3D11DeviceContext4* ctx_b4 = nullptr;
    ID3D11Device1* dev_b1 = nullptr;
    if (dev_a && ctx_a && dev_b && ctx_b) {
      CHECK(SUCCEEDED(dev_a->QueryInterface(IID_PPV_ARGS(&dev_a5))));
      CHECK(SUCCEEDED(ctx_a->QueryInterface(IID_PPV_ARGS(&ctx_a4))));
      CHECK(SUCCEEDED(dev_b->QueryInterface(IID_PPV_ARGS(&dev_b5))));
      CHECK(SUCCEEDED(ctx_b->QueryInterface(IID_PPV_ARGS(&ctx_b4))));
      CHECK(SUCCEEDED(dev_b->QueryInterface(IID_PPV_ARGS(&dev_b1))));
    }

    ID3D11Texture2D* tex_a = nullptr;
    ID3D11Texture2D* tex_b = nullptr;
    HANDLE tex_handle = nullptr;
    ID3D11Fence* fence_a = nullptr;
    ID3D11Fence* fence_b = nullptr;
    HANDLE fence_handle = nullptr;
    if (dev_a5 && dev_b5 && dev_b1 && ctx_a4 && ctx_b4) {
      D3D11_TEXTURE2D_DESC td = {};
      td.Width = kWidth;
      td.Height = kHeight;
      td.MipLevels = 1;
      td.ArraySize = 1;
      td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      td.SampleDesc.Count = 1;
      td.Usage = D3D11_USAGE_DEFAULT;
      td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
      CHECK(SUCCEEDED(dev_a->CreateTexture2D(&td, nullptr, &tex_a)) && tex_a);

      IDXGIResource1* dxgi_res = nullptr;
      if (tex_a) {
        CHECK(SUCCEEDED(tex_a->QueryInterface(IID_PPV_ARGS(&dxgi_res))) && dxgi_res);
      }
      if (dxgi_res) {
        CHECK(SUCCEEDED(dxgi_res->CreateSharedHandle(
            nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
            nullptr, &tex_handle)) && tex_handle);
        dxgi_res->Release();
      }
      if (tex_handle) {
        CHECK(SUCCEEDED(dev_b1->OpenSharedResource1(
            tex_handle, IID_PPV_ARGS(&tex_b))) && tex_b);
      }

      CHECK(SUCCEEDED(dev_a5->CreateFence(
          0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence_a))) && fence_a);
      if (fence_a) {
        CHECK(SUCCEEDED(fence_a->CreateSharedHandle(
            nullptr, GENERIC_ALL, nullptr, &fence_handle)) && fence_handle);
      }
      if (fence_handle) {
        CHECK(SUCCEEDED(dev_b5->OpenSharedFence(
            fence_handle, IID_PPV_ARGS(&fence_b))) && fence_b);
      }
    }

    if (tex_a && tex_b && fence_a && fence_b) {
      ctx_b->ClearState();
      ctx_b->Flush();
      const ULONG dev_b_base = refs_of(dev_b);
      const ULONG ctx_b_base = refs_of(ctx_b);
      const ULONG tex_b_base = refs_of(tex_b);

      void* gpu_shared = gpu_api->create(dev_b, ctx_b, kEpoch4);
      CHECK(gpu_shared != nullptr);
      CHECK(remote->restart(kEpoch4) == 1);

      ZanInvarHostVtable vt_x = {};
      vt_x.struct_size = sizeof(vt_x);
      vt_x.invoke_json = on_invoke_json;
      vt_x.set_drag_rects = on_set_drag_rects;
      const int sid_x = remote->attach("sidebar", 7, 0, &vt_x, nullptr);
      CHECK(sid_x > 0);
      CHECK(remote->resize(sid_x, kWidth, kHeight, kScale) == 1);
      remote->snapshot(sid_x, kSnapshot1, static_cast<uint32_t>(strlen(kSnapshot1)));

      CapturedPacket xpkt = {};
      CHECK(tick_for_packet(remote, sink, now_ms, xpkt));
      CHECK(xpkt.lease.epoch == kEpoch4);
      CHECK(gpu_api->encode(gpu_shared, to_gpu_lease(xpkt.lease), ctx_b, tex_b,
                            xpkt.bytes.data(), xpkt.bytes.size()));
      ctx_b->Flush();
      CHECK(SUCCEEDED(ctx_b4->Signal(fence_b, 1)));
      CHECK(SUCCEEDED(ctx_a4->Wait(fence_a, 1)));

      // Read back from Device A's texture to prove cross-device shared memory + fence sync.
      WarpTarget wt_a = {dev_a, ctx_a, tex_a, 0, 0, 0};
      std::vector<uint8_t> px_shared;
      CHECK(readback_bgra(wt_a, px_shared));
      const PixelStats st_x = analyze_pixels(px_shared);
      printf("remote_win_gpu_test: [cross_device] non_zero=%zu distinct_colors=%zu\n",
             st_x.non_zero, st_x.distinct_colors);
      CHECK(st_x.non_zero > 1000);
      CHECK(st_x.distinct_colors >= 8);

      // Verify Device B readback matches Device A readback bit-for-bit.
      WarpTarget wt_b = {dev_b, ctx_b, tex_b, 0, 0, 0};
      std::vector<uint8_t> px_b;
      CHECK(readback_bgra(wt_b, px_b));
      CHECK(px_shared == px_b);

      CHECK(gpu_api->retire(gpu_shared, to_gpu_lease(xpkt.lease)));
      remote->retire(xpkt.lease, 0);
      remote->detach(sid_x);
      CHECK(gpu_api->unbind(gpu_shared, to_gpu_lease(xpkt.lease)));
      CHECK(gpu_api->destroy(gpu_shared));
      gpu_shared = nullptr;

      ctx_b->ClearState();
      ctx_b->Flush();
      CHECK(refs_of(dev_b) == dev_b_base);
      CHECK(refs_of(ctx_b) == ctx_b_base);
      CHECK(refs_of(tex_b) == tex_b_base);
    }

    if (fence_b) fence_b->Release();
    if (fence_a) fence_a->Release();
    if (fence_handle) CloseHandle(fence_handle);
    if (tex_b) tex_b->Release();
    if (tex_a) tex_a->Release();
    if (tex_handle) CloseHandle(tex_handle);
    if (dev_b1) dev_b1->Release();
    if (ctx_b4) ctx_b4->Release();
    if (dev_b5) dev_b5->Release();
    if (ctx_a4) ctx_a4->Release();
    if (dev_a5) dev_a5->Release();
    if (ctx_b) ctx_b->Release();
    if (dev_b) dev_b->Release();
    if (adapter_a) adapter_a->Release();
    if (dxgi_a) dxgi_a->Release();
    if (ctx_a) ctx_a->Release();
    if (dev_a) dev_a->Release();
  }

  // ---- 7b. Windowless backdrop callback forwarding + mixed-size input ABI ----
  {
    struct BackdropCapture {
      int accept = 1;
      int rect_calls = 0;
      int clear_calls = 0;
      int last_sid = 0;
      int last_side = -1;
      double last_w = 0.0;
      double last_h = 0.0;
      double last_r = 0.0;
    };
    auto on_backdrop_rect = [](void* ctx, int id, int side, double, double,
                               double w, double h, double r) -> int {
      auto* cap = static_cast<BackdropCapture*>(ctx);
      cap->last_sid = id;
      cap->last_side = side;
      if (w > 0.0 && h > 0.0) {
        ++cap->rect_calls;
        cap->last_w = w;
        cap->last_h = h;
        cap->last_r = r;
        return cap->accept;
      }
      ++cap->clear_calls;
      return 1;
    };
    auto on_backdrop_opacity = [](void*, int, double) -> int { return 1; };

    // Older host struct_size (truncated at request_drag) remains accepted.
    ZanRemoteWinInputCallbacks legacy_cb = {};
    legacy_cb.struct_size = static_cast<uint32_t>(
        offsetof(ZanRemoteWinInputCallbacks, request_drag) +
        sizeof(legacy_cb.request_drag));
    legacy_cb.abi_version = ZAN_REMOTE_WIN_INPUT_ABI_V1;
    CHECK(remote->set_input_callbacks(&legacy_cb) == 1);

    BackdropCapture cap = {};
    ZanRemoteWinInputCallbacks full_cb = {};
    full_cb.struct_size = sizeof(full_cb);
    full_cb.abi_version = ZAN_REMOTE_WIN_INPUT_ABI_V1;
    full_cb.context = &cap;
    full_cb.set_backdrop_rect = on_backdrop_rect;
    full_cb.set_backdrop_opacity = on_backdrop_opacity;
    CHECK(remote->set_input_callbacks(&full_cb) == 1);

    const int menu_sid = remote->attach_ex(
        "context_menu", 12, /*clear_bg=*/1, ZAN_INVAR_EMBED_NON_ACTIVATING,
        &vt, nullptr);
    CHECK(menu_sid > 0);
    CHECK(remote->resize(menu_sid, 236.0, 140.0, 1.5) == 1);
    static constexpr const char* kMenuSnap =
        R"({"pageMenuOnly":true,"menu":{"epoch":1,"level":0,"pivotX":0.0,"pivotY":0.0,"items":[{"type":"command","id":33000,"label":"Back","accel":"","enabled":true,"checked":false,"icon":""},{"type":"command","id":33002,"label":"Reload","accel":"","enabled":true,"checked":false,"icon":""}],"path":[],"subRect":[0,0,0,0],"iconScope":"","darkMode":false}})";
    remote->snapshot(menu_sid, kMenuSnap, static_cast<uint32_t>(strlen(kMenuSnap)));
    CapturedPacket mpkt = {};
    CHECK(tick_for_packet(remote, sink, now_ms, mpkt));
    CHECK(mpkt.lease.surface == static_cast<uint32_t>(menu_sid));
    CHECK(cap.rect_calls >= 1);
    CHECK(cap.last_sid == menu_sid && cap.last_side == 0);
    // PAGE_MENU_MIN_W is 196 DIP; first unfolding frame requests 0.9x (~176.4 DIP).
    fprintf(stderr, "remote_win_gpu_test: [backdrop] sid=%d side=%d w=%.1f h=%.1f r=%.1f\n",
            cap.last_sid, cap.last_side, cap.last_w, cap.last_h, cap.last_r);
    CHECK(cap.last_w >= 170.0 && cap.last_w <= 236.0 &&
          cap.last_h >= 40.0 && cap.last_r > 0.0);
    remote->retire(mpkt.lease, 0);

    // Clearing the menu via empty snapshot clears the backdrop rect synchronously.
    static constexpr const char* kEmptyMenuSnap =
        R"({"pageMenuOnly":true,"menu":{"epoch":0,"level":0,"pivotX":0.0,"pivotY":0.0,"items":[],"path":[],"subRect":[0,0,0,0],"iconScope":""}})";
    remote->snapshot(menu_sid, kEmptyMenuSnap,
                     static_cast<uint32_t>(strlen(kEmptyMenuSnap)));
    for (int i = 0; i < 4 && cap.clear_calls == 0; ++i) {
      CapturedPacket cpkt = {};
      if (tick_once(remote, sink, now_ms, cpkt) == TickStatus::kPacket) {
        remote->retire(cpkt.lease, 0);
      }
    }
    CHECK(cap.clear_calls >= 1);

    // Refusal (WARP / software / unsupported) falls back cleanly with zero crash.
    cap.accept = 0;
    cap.rect_calls = 0;
    static constexpr const char* kMenuSnap2 =
        R"({"pageMenuOnly":true,"menu":{"epoch":2,"level":0,"pivotX":0.0,"pivotY":0.0,"items":[{"type":"command","id":33000,"label":"Back","accel":"","enabled":true,"checked":false,"icon":""}],"path":[],"subRect":[0,0,0,0],"iconScope":"","darkMode":true}})";
    remote->snapshot(menu_sid, kMenuSnap2, static_cast<uint32_t>(strlen(kMenuSnap2)));
    CapturedPacket mpkt2 = {};
    CHECK(tick_for_packet(remote, sink, now_ms, mpkt2));
    CHECK(mpkt2.lease.surface == static_cast<uint32_t>(menu_sid));
    CHECK(cap.rect_calls >= 1);
    remote->retire(mpkt2.lease, 0);

    remote->detach(menu_sid);
    CHECK(remote->set_input_callbacks(nullptr) == 1);
  }

  // ---- 7c. Opaque non-sidebar surface (clear=0 -> clear[3]==1.0f) partial-damage kept sentinel ----
  // Non-sidebar surfaces attached with clear=0 stay opaque so D3D11 partial-damage
  // target reuse (`kept == 1` in iv_d3d11.cpp) preserves pixels strictly outside damage rects.
  {
    constexpr uint64_t kEpoch5 = 5;
    WarpTarget wt_opaque = {};
    CHECK(open_warp_target(wt_opaque));
    void* gpu_opaque = gpu_api->create(wt_opaque.dev, wt_opaque.ctx, kEpoch5);
    CHECK(gpu_opaque != nullptr);
    CHECK(!gpu_lost_fn(gpu_opaque));
    CHECK(remote->restart(kEpoch5) == 1);

    const int tb_sid = remote->attach("top_toolbar", 11, 0, &vt, nullptr);
    CHECK(tb_sid > 0);
    CHECK(remote->resize(tb_sid, kWidth, kHeight, kScale) == 1);

    static constexpr const char* kTopToolbarSnap1 =
        R"({"activeTabId":"tab-1","url":"https://alpha.test/","host":"alpha.test","path":"/","canGoBack":false,"canGoForward":false,"isSecure":true,"darkMode":false,"isPaper":false,"paperNoise":false,"frameBg":"#F5F5F7"})";
    static constexpr const char* kTopToolbarSnap2 =
        R"({"activeTabId":"tab-1","url":"https://beta.test/inspector","host":"beta.test","path":"/inspector","canGoBack":true,"canGoForward":false,"isSecure":true,"darkMode":false,"isPaper":false,"paperNoise":false,"frameBg":"#F5F5F7"})";

    remote->snapshot(tb_sid, kTopToolbarSnap1, static_cast<uint32_t>(strlen(kTopToolbarSnap1)));
    CapturedPacket tb_pkt1 = {};
    CHECK(tick_for_packet(remote, sink, now_ms, tb_pkt1));
    CHECK(tb_pkt1.lease.epoch == kEpoch5);
    CHECK(tb_pkt1.lease.surface == static_cast<uint32_t>(tb_sid));
    iv_frame tb_f1 = {};
    tb_f1.struct_size = sizeof(tb_f1);
    CHECK(iv_wire_inspect(tb_pkt1.bytes.data(), tb_pkt1.bytes.size(), &tb_f1) == IV_OK);
    CHECK(tb_f1.clear[3] == 1.0f);

    CHECK(gpu_api->encode(gpu_opaque, to_gpu_lease(tb_pkt1.lease), wt_opaque.ctx, wt_opaque.target,
                          tb_pkt1.bytes.data(), tb_pkt1.bytes.size()));
    CHECK(!gpu_lost_fn(gpu_opaque));
    std::vector<uint8_t> tb_px1;
    CHECK(readback_bgra(wt_opaque, tb_px1));
    CHECK(gpu_api->retire(gpu_opaque, to_gpu_lease(tb_pkt1.lease)));
    remote->retire(tb_pkt1.lease, 0);
    CHECK(refs_of(wt_opaque.target) == wt_opaque.target_base);

    // Settle any initial transition so tb_pkt1 is a steady baseline.
    now_ms = std::max(now_ms, qpc_now_ms()) + 2000.0;
    for (int s = 0; s < 2; ++s) {
      CapturedPacket sp = {};
      const TickStatus st = tick_once(remote, sink, now_ms, sp);
      CHECK(st != TickStatus::kError);
      if (st != TickStatus::kPacket) break;
      CHECK(gpu_api->encode(gpu_opaque, to_gpu_lease(sp.lease), wt_opaque.ctx, wt_opaque.target,
                            sp.bytes.data(), sp.bytes.size()));
      CHECK(!gpu_lost_fn(gpu_opaque));
      CHECK(readback_bgra(wt_opaque, tb_px1));
      CHECK(gpu_api->retire(gpu_opaque, to_gpu_lease(sp.lease)));
      remote->retire(sp.lease, 0);
      CHECK(refs_of(wt_opaque.target) == wt_opaque.target_base);
      tb_pkt1 = std::move(sp);
    }

    remote->snapshot(tb_sid, kTopToolbarSnap2, static_cast<uint32_t>(strlen(kTopToolbarSnap2)));
    CapturedPacket tb_pkt2 = {};
    CHECK(tick_for_packet(remote, sink, now_ms, tb_pkt2));
    CHECK(tb_pkt2.lease.epoch == kEpoch5);
    CHECK(tb_pkt2.lease.surface == static_cast<uint32_t>(tb_sid));
    CHECK(tb_pkt2.lease.serial > tb_pkt1.lease.serial);
    CHECK((tb_pkt2.flags & kWireFullFrame) == 0u);
    CHECK((tb_pkt2.flags & kWireFullResources) == 0u);

    iv_frame tb_f2 = {};
    tb_f2.struct_size = sizeof(tb_f2);
    CHECK(iv_wire_inspect(tb_pkt2.bytes.data(), tb_pkt2.bytes.size(), &tb_f2) == IV_OK);
    CHECK(tb_f2.clear[3] == 1.0f);

    WireHeaderInfo tb_hdr2 = {};
    CHECK(parse_wire_header(tb_pkt2.bytes, tb_hdr2));
    CHECK(tb_hdr2.serial == tb_pkt2.lease.serial);
    CHECK(tb_hdr2.base_serial == tb_pkt1.lease.serial);
    CHECK(!tb_hdr2.damage.empty());
    uint32_t out_x = 0, out_y = 0;
    CHECK(find_pixel_outside_damage(tb_hdr2.damage, out_x, out_y));

    // Paint a sentinel pixel strictly outside the partial damage rects; replay MUST preserve it.
    const uint8_t sentinel_bgra[4] = {0xFF, 0x00, 0xFE, 0xFF};
    const D3D11_BOX sentinel_box = {out_x, out_y, 0, out_x + 1, out_y + 1, 1};
    wt_opaque.ctx->UpdateSubresource(wt_opaque.target, 0, &sentinel_box, sentinel_bgra, 4, 4);

    CHECK(gpu_api->encode(gpu_opaque, to_gpu_lease(tb_pkt2.lease), wt_opaque.ctx, wt_opaque.target,
                          tb_pkt2.bytes.data(), tb_pkt2.bytes.size()));
    CHECK(!gpu_lost_fn(gpu_opaque));
    std::vector<uint8_t> tb_px2;
    CHECK(readback_bgra(wt_opaque, tb_px2));
    const size_t sentinel_off = (static_cast<size_t>(out_y) * kWidth + out_x) * 4;
    CHECK(memcmp(tb_px2.data() + sentinel_off, sentinel_bgra, 4) == 0);
    size_t tb_diff_px = 0;
    size_t tb_same_px = 0;
    for (size_t i = 0; i < tb_px1.size(); i += 4) {
      if (i == sentinel_off) continue;
      if (memcmp(tb_px1.data() + i, tb_px2.data() + i, 4) == 0) tb_same_px++;
      else tb_diff_px++;
    }
    printf("remote_win_gpu_test: [opaque_kept] bytes=%zu flags=%u damage_rects=%zu sentinel=(%u,%u) diff_px=%zu same_px=%zu\n",
           tb_pkt2.bytes.size(), tb_pkt2.flags, tb_hdr2.damage.size(), out_x, out_y, tb_diff_px, tb_same_px);
    CHECK(tb_diff_px > 20);
    CHECK(tb_same_px > 5000);

    CHECK(gpu_api->retire(gpu_opaque, to_gpu_lease(tb_pkt2.lease)));
    remote->retire(tb_pkt2.lease, 0);
    CHECK(gpu_api->unbind(gpu_opaque, to_gpu_lease(tb_pkt2.lease)));
    remote->detach(tb_sid);
    CHECK(gpu_api->destroy(gpu_opaque));
    gpu_opaque = nullptr;
    check_warp_refcounts(wt_opaque, "opaque_kept_destroy");
    close_warp_target(wt_opaque);
  }

  // ---- 7d. Compact non-square glyph atlas (#1801): 4 concurrent surfaces cross x=2048 under default live_bytes=0 (128 MiB) ----
  // Verifies that `zan_invar_gpu.dll` keeps the D3D11 glyph atlas compact across bound surfaces
  // (non-square single-page IV_ATLAS_MASK) so 4 concurrent surfaces growing IV_ATLAS_MASK
  // (IV_BGRA8_PREMUL, fmt=2) past x=2048 with y<512 never trip IV_LIMIT under the default
  // 128 MiB live_bytes budget, including with unretired in-flight frames, subsequent
  // incremental updates, and unbind+rebind.
  {
    constexpr uint64_t kEpoch6 = 6;
    constexpr uint32_t kSurfCount = 4;
    constexpr uint32_t kCapsV2 =
        IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D;

    WarpTarget wt_atlas = {};
    CHECK(open_warp_target(wt_atlas));
    void* gpu_atlas = gpu_api2->calls.create(wt_atlas.dev, wt_atlas.ctx, kEpoch6);
    CHECK(gpu_atlas != nullptr);
    CHECK(!gpu_lost_fn(gpu_atlas));

    // Create 2 distinct target textures per surface so slot 1 and slot 2 leases can remain
    // simultaneously in flight across all 4 surfaces without colliding on target reuse.
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = kWidth;
    td.Height = kHeight;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    ID3D11Texture2D* targets_a[kSurfCount] = {};
    ID3D11Texture2D* targets_b[kSurfCount] = {};
    bool targets_ok = true;
    for (uint32_t i = 0; i < kSurfCount; ++i) {
      if (FAILED(wt_atlas.dev->CreateTexture2D(&td, nullptr, &targets_a[i])) || !targets_a[i] ||
          FAILED(wt_atlas.dev->CreateTexture2D(&td, nullptr, &targets_b[i])) || !targets_b[i]) {
        targets_ok = false;
      }
    }
    CHECK(targets_ok);

    auto encode_atlas_pkt = [&](const ZanLease& lease,
                                uint64_t base_serial,
                                uint32_t flags,
                                iv_rect rect,
                                uint8_t fill_byte,
                                std::vector<uint8_t>& out_pkt) -> bool {
      const size_t px_bytes = static_cast<size_t>(rect.width) * rect.height * 4u;
      std::vector<uint8_t> pixels(px_bytes, fill_byte);
      iv_frame f = {};
      f.struct_size = sizeof(f);
      f.abi_version = IV_WIRE_V2;
      f.capabilities = kCapsV2;
      f.flags = flags;
      f.epoch = lease.epoch;
      f.generation = lease.generation;
      f.serial = lease.serial;
      f.base_serial = base_serial;
      f.surface = lease.surface;
      f.slot = lease.slot;
      f.atlas_generation = 1;
      f.width = static_cast<uint32_t>(kWidth);
      f.height = static_cast<uint32_t>(kHeight);
      f.scale = static_cast<float>(kScale);
      f.logical_width = static_cast<float>(kWidth);
      f.logical_height = static_cast<float>(kHeight);
      f.clear[3] = 1.0f;
      if ((flags & IV_FULL_FRAME) == 0u) {
        f.damage_count = 1;
        f.damage[0] = {0u, 0u, 16u, 16u};
      }
      f.update_count = 1;
      f.updates[0].id = IV_ATLAS_MASK;
      f.updates[0].format = IV_BGRA8_PREMUL;
      f.updates[0].rect = rect;
      f.updates[0].length = static_cast<uint32_t>(px_bytes);
      f.updates[0].pixels = pixels.data();

      out_pkt.resize(IV_WIRE_V2_HEADER_BYTES + 1024u + px_bytes);
      size_t written = 0;
      if (iv_wire_encode(&f, nullptr, 0, out_pkt.data(), out_pkt.size(), &written) != IV_OK) {
        return false;
      }
      out_pkt.resize(written);
      return true;
    };

    if (gpu_atlas && targets_ok) {
      // Phase A: all 4 surfaces start with <= 2048 atlas updates and retire cleanly.
      for (uint32_t s = 1; s <= kSurfCount; ++s) {
        ZanLease l1 = {kEpoch6, 1u, 1u, s, 0u};
        std::vector<uint8_t> pkt;
        CHECK(encode_atlas_pkt(l1, 0u, IV_FULL_FRAME | IV_FULL_RESOURCES,
                               {0u, (s - 1u) * 24u, 128u, 22u}, 0x40u, pkt));
        CHECK(gpu_api2->calls.encode(gpu_atlas, l1, wt_atlas.ctx, targets_a[s - 1u],
                                     pkt.data(), pkt.size()));
        CHECK(!gpu_lost_fn(gpu_atlas));
        CHECK(gpu_api2->calls.retire(gpu_atlas, l1));
      }

      // Phase B: all 4 surfaces cross x=2048 (rect=(2048,0 128x22), BGRA8) while keeping
      // every serial=2 lease unretired in flight.
      ZanLease inflight_s2[kSurfCount] = {};
      for (uint32_t s = 1; s <= kSurfCount; ++s) {
        ZanLease l2 = {kEpoch6, 1u, 2u, s, 1u};
        inflight_s2[s - 1u] = l2;
        std::vector<uint8_t> pkt;
        CHECK(encode_atlas_pkt(l2, 1u, 0u, {2048u, 0u, 128u, 22u}, 0x80u, pkt));
        CHECK(gpu_api2->calls.encode(gpu_atlas, l2, wt_atlas.ctx, targets_a[s - 1u],
                                     pkt.data(), pkt.size()));
        CHECK(!gpu_lost_fn(gpu_atlas));
      }

      // Phase C: subsequent incremental atlas updates across x=2048 on all 4 surfaces while
      // serial=2 leases are still unretired in flight.
      ZanLease inflight_s3[kSurfCount] = {};
      for (uint32_t s = 1; s <= kSurfCount; ++s) {
        ZanLease l3 = {kEpoch6, 1u, 3u, s, 2u};
        inflight_s3[s - 1u] = l3;
        std::vector<uint8_t> pkt;
        CHECK(encode_atlas_pkt(l3, 2u, 0u, {2176u, (s - 1u) * 24u, 64u, 22u}, 0xC0u, pkt));
        CHECK(gpu_api2->calls.encode(gpu_atlas, l3, wt_atlas.ctx, targets_b[s - 1u],
                                     pkt.data(), pkt.size()));
        CHECK(!gpu_lost_fn(gpu_atlas));
      }

      // Retire all in-flight serial=2 and serial=3 leases, then unbind all 4 surfaces.
      for (uint32_t i = 0; i < kSurfCount; ++i) {
        CHECK(gpu_api2->calls.retire(gpu_atlas, inflight_s2[i]));
        CHECK(gpu_api2->calls.retire(gpu_atlas, inflight_s3[i]));
        CHECK(gpu_api2->calls.unbind(gpu_atlas, inflight_s3[i]));
      }

      // Phase D: rebind all 4 surfaces at generation=2 and encode cross-2048 updates again.
      for (uint32_t s = 1; s <= kSurfCount; ++s) {
        ZanLease l4 = {kEpoch6, 2u, 1u, s, 0u};
        std::vector<uint8_t> pkt;
        CHECK(encode_atlas_pkt(l4, 0u, IV_FULL_FRAME | IV_FULL_RESOURCES,
                               {2048u, 24u * (s - 1u), 128u, 22u}, 0xE0u, pkt));
        CHECK(gpu_api2->calls.encode(gpu_atlas, l4, wt_atlas.ctx, targets_a[s - 1u],
                                     pkt.data(), pkt.size()));
        CHECK(!gpu_lost_fn(gpu_atlas));
        CHECK(gpu_api2->calls.retire(gpu_atlas, l4));
        CHECK(gpu_api2->calls.unbind(gpu_atlas, l4));
      }

      printf("remote_win_gpu_test: [compact_atlas_1801] 4 surfaces x cross-2048 + in-flight + rebind OK\n");
    }

    if (gpu_atlas) {
      CHECK(gpu_api2->calls.destroy(gpu_atlas));
      gpu_atlas = nullptr;
    }
    for (uint32_t i = 0; i < kSurfCount; ++i) {
      if (targets_b[i]) targets_b[i]->Release();
      if (targets_a[i]) targets_a[i]->Release();
    }
    check_warp_refcounts(wt_atlas, "compact_atlas_1801_destroy");
    close_warp_target(wt_atlas);
  }

  // ---- 7e. Multi-window ring-fill glyph atlas overflow (#1801): 128 MiB red control vs 512 MiB green acceptance ----
  // Proves two properties on real D3D11 WARP:
  //   (1) Red control (live_bytes = 0 -> 128 MiB default via zan_invar_gpu_test.dll):
  //       Growing surfaces to 4096x2048 (32 MiB/surface via y>=1024 then x=2048) fills
  //       128 MiB across surfaces 1..4 and returns exact IV_LIMIT (not IV_INVALID) on surface 5.
  //   (2) Green acceptance (production zan_invar_gpu.dll with kZanWinGpuLiveBytes = 512 MiB):
  //       6 surfaces x 4096x2048 (192 MiB) and 9 surfaces x 2048x2048 (144 MiB) all encode
  //       with 0 IV_LIMIT, 0 device_lost, and 0 COM leaks.
  {
    constexpr uint32_t kCapsV2 =
        IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D;
    CHECK(kZanWinGpuLiveBytes == 512ULL * 1024ULL * 1024ULL);
    CHECK(kZanWinGpuLiveBytes >= static_cast<uint64_t>(IV_GPU_LIVE_BYTES));
    CHECK(kZanWinGpuLiveBytes <= static_cast<uint64_t>(IV_GPU_LIVE_BYTES_MAX));

    auto encode_atlas_pkt = [&](const ZanLease& lease,
                                uint64_t base_serial,
                                uint32_t flags,
                                iv_rect rect,
                                uint8_t fill_byte,
                                std::vector<uint8_t>& out_pkt) -> bool {
      const size_t px_bytes = static_cast<size_t>(rect.width) * rect.height * 4u;
      std::vector<uint8_t> pixels(px_bytes, fill_byte);
      iv_frame f = {};
      f.struct_size = sizeof(f);
      f.abi_version = IV_WIRE_V2;
      f.capabilities = kCapsV2;
      f.flags = flags;
      f.epoch = lease.epoch;
      f.generation = lease.generation;
      f.serial = lease.serial;
      f.base_serial = base_serial;
      f.surface = lease.surface;
      f.slot = lease.slot;
      f.atlas_generation = 1;
      f.width = static_cast<uint32_t>(kWidth);
      f.height = static_cast<uint32_t>(kHeight);
      f.scale = static_cast<float>(kScale);
      f.logical_width = static_cast<float>(kWidth);
      f.logical_height = static_cast<float>(kHeight);
      f.clear[3] = 1.0f;
      if ((flags & IV_FULL_FRAME) == 0u) {
        f.damage_count = 1;
        f.damage[0] = {0u, 0u, 16u, 16u};
      }
      f.update_count = 1;
      f.updates[0].id = IV_ATLAS_MASK;
      f.updates[0].format = IV_BGRA8_PREMUL;
      f.updates[0].rect = rect;
      f.updates[0].length = static_cast<uint32_t>(px_bytes);
      f.updates[0].pixels = pixels.data();

      out_pkt.resize(IV_WIRE_V2_HEADER_BYTES + 1024u + px_bytes);
      size_t written = 0;
      if (iv_wire_encode(&f, nullptr, 0, out_pkt.data(), out_pkt.size(), &written) != IV_OK) {
        return false;
      }
      out_pkt.resize(written);
      return true;
    };

    // (1) Red control: live_bytes = 0 (default 128 MiB) MUST hit exact IV_LIMIT on surface 5.
    {
      constexpr uint64_t kEpochRed = 7;
      WarpTarget wt_red = {};
      CHECK(open_warp_target(wt_red));
      CHECK(SetEnvironmentVariableW(L"ZAN_GPU_TEST_LIVE_BYTES", L"0") != 0);
      void* gpu_red = gpu_test_api2->calls.create(wt_red.dev, wt_red.ctx, kEpochRed);
      CHECK(SetEnvironmentVariableW(L"ZAN_GPU_TEST_LIVE_BYTES", nullptr) != 0);
      CHECK(gpu_red != nullptr);
      CHECK(!gpu_test_lost_fn(gpu_red));

      if (gpu_red) {
        bool hit_limit = false;
        uint32_t bound_count = 0;
        for (uint32_t s = 1; s <= 6; ++s) {
          // Step 1: y=1024 grows IV_ATLAS_MASK to 2048x2048 (16 MiB).
          ZanLease l1 = {kEpochRed, 1u, 1u, s, 0u};
          std::vector<uint8_t> pkt1;
          CHECK(encode_atlas_pkt(l1, 0u, IV_FULL_FRAME | IV_FULL_RESOURCES,
                                 {0u, 1024u, 128u, 22u}, 0x40u, pkt1));
          SetLastError(0);
          const bool ok1 = gpu_test_api2->calls.encode(gpu_red, l1, wt_red.ctx, wt_red.target,
                                                       pkt1.data(), pkt1.size());
          bound_count = s;
          if (s <= 4) {
            CHECK(ok1);
            CHECK(!gpu_test_lost_fn(gpu_red));
            CHECK(gpu_test_api2->calls.retire(gpu_red, l1));
          } else {
            const DWORD err = GetLastError();
            CHECK(!ok1);
            CHECK(err == (static_cast<DWORD>(kZanGpuTestLastRcMask) | static_cast<DWORD>(IV_LIMIT)));
            CHECK(!gpu_test_lost_fn(gpu_red));
            hit_limit = true;
            break;
          }

          // Step 2: x=2048 grows IV_ATLAS_MASK to 4096x2048 (32 MiB/surface; 4 surfaces = 128 MiB).
          ZanLease l2 = {kEpochRed, 1u, 2u, s, 1u};
          std::vector<uint8_t> pkt2;
          CHECK(encode_atlas_pkt(l2, 1u, 0u, {2048u, 0u, 128u, 22u}, 0x80u, pkt2));
          CHECK(gpu_test_api2->calls.encode(gpu_red, l2, wt_red.ctx, wt_red.target,
                                            pkt2.data(), pkt2.size()));
          CHECK(!gpu_test_lost_fn(gpu_red));
          CHECK(gpu_test_api2->calls.retire(gpu_red, l2));
        }
        CHECK(hit_limit);
        for (uint32_t s = 1; s <= bound_count; ++s) {
          ZanLease lu = {kEpochRed, 1u, 1u, s, 0u};
          CHECK(gpu_test_api2->calls.unbind(gpu_red, lu));
        }
        CHECK(gpu_test_api2->calls.destroy(gpu_red));
        gpu_red = nullptr;
        printf("remote_win_gpu_test: [multi_win_atlas_red_128m] surface 5 tripped exact IV_LIMIT OK\n");
      }
      check_warp_refcounts(wt_red, "multi_win_atlas_red_128m_destroy");
      close_warp_target(wt_red);
    }

    // (2a) Green acceptance: production zan_invar_gpu.dll (512 MiB) handles 6 surfaces x 4096x2048 (192 MiB).
    {
      constexpr uint64_t kEpochGreen6 = 8;
      WarpTarget wt_6 = {};
      CHECK(open_warp_target(wt_6));
      void* gpu_6 = gpu_api2->calls.create(wt_6.dev, wt_6.ctx, kEpochGreen6);
      CHECK(gpu_6 != nullptr);
      CHECK(!gpu_lost_fn(gpu_6));

      if (gpu_6) {
        for (uint32_t s = 1; s <= 6; ++s) {
          ZanLease l1 = {kEpochGreen6, 1u, 1u, s, 0u};
          std::vector<uint8_t> pkt1;
          CHECK(encode_atlas_pkt(l1, 0u, IV_FULL_FRAME | IV_FULL_RESOURCES,
                                 {0u, 1024u, 128u, 22u}, 0x50u, pkt1));
          CHECK(gpu_api2->calls.encode(gpu_6, l1, wt_6.ctx, wt_6.target,
                                       pkt1.data(), pkt1.size()));
          CHECK(!gpu_lost_fn(gpu_6));
          CHECK(gpu_api2->calls.retire(gpu_6, l1));

          ZanLease l2 = {kEpochGreen6, 1u, 2u, s, 1u};
          std::vector<uint8_t> pkt2;
          CHECK(encode_atlas_pkt(l2, 1u, 0u, {2048u, 0u, 128u, 22u}, 0x90u, pkt2));
          CHECK(gpu_api2->calls.encode(gpu_6, l2, wt_6.ctx, wt_6.target,
                                       pkt2.data(), pkt2.size()));
          CHECK(!gpu_lost_fn(gpu_6));
          CHECK(gpu_api2->calls.retire(gpu_6, l2));
        }
        for (uint32_t s = 1; s <= 6; ++s) {
          ZanLease lu = {kEpochGreen6, 1u, 2u, s, 1u};
          CHECK(gpu_api2->calls.unbind(gpu_6, lu));
        }
        CHECK(gpu_api2->calls.destroy(gpu_6));
        gpu_6 = nullptr;
        printf("remote_win_gpu_test: [multi_win_atlas_6x4096x2048] 192 MiB under 512 MiB budget OK\n");
      }
      check_warp_refcounts(wt_6, "multi_win_atlas_6x4096x2048_destroy");
      close_warp_target(wt_6);
    }

    // (2b) Green acceptance: production zan_invar_gpu.dll (512 MiB) handles 9 surfaces x 2048x2048 (144 MiB).
    {
      constexpr uint64_t kEpochGreen9 = 9;
      WarpTarget wt_9 = {};
      CHECK(open_warp_target(wt_9));
      void* gpu_9 = gpu_api2->calls.create(wt_9.dev, wt_9.ctx, kEpochGreen9);
      CHECK(gpu_9 != nullptr);
      CHECK(!gpu_lost_fn(gpu_9));

      if (gpu_9) {
        for (uint32_t s = 1; s <= 9; ++s) {
          ZanLease l1 = {kEpochGreen9, 1u, 1u, s, 0u};
          std::vector<uint8_t> pkt1;
          CHECK(encode_atlas_pkt(l1, 0u, IV_FULL_FRAME | IV_FULL_RESOURCES,
                                 {0u, 1024u, 128u, 22u}, 0x60u, pkt1));
          CHECK(gpu_api2->calls.encode(gpu_9, l1, wt_9.ctx, wt_9.target,
                                       pkt1.data(), pkt1.size()));
          CHECK(!gpu_lost_fn(gpu_9));
          CHECK(gpu_api2->calls.retire(gpu_9, l1));
        }
        for (uint32_t s = 1; s <= 9; ++s) {
          ZanLease lu = {kEpochGreen9, 1u, 1u, s, 0u};
          CHECK(gpu_api2->calls.unbind(gpu_9, lu));
        }
        CHECK(gpu_api2->calls.destroy(gpu_9));
        gpu_9 = nullptr;
        printf("remote_win_gpu_test: [multi_win_atlas_9x2048x2048] 144 MiB under 512 MiB budget OK\n");
      }
      check_warp_refcounts(wt_9, "multi_win_atlas_9x2048x2048_destroy");
      close_warp_target(wt_9);
    }
  }

  // ---- 8. Wire v2 (`zan_gpu_v2` + level-7 `ZAN_REMOTE_WITH_REPORTS`) in fresh child process ----
  {
    wchar_t exe_path[MAX_PATH] = {};
    const DWORD exe_len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    CHECK(exe_len > 0 && exe_len < MAX_PATH);
    std::wstring cmd = L"\"";
    cmd += exe_path;
    cmd += L"\" --v2-probe \"";
    cmd += remote_path;
    cmd += L"\" \"";
    cmd += gpu_path;
    cmd += L"\"";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    CHECK(CreateProcessW(exe_path, cmd.data(), nullptr, nullptr, TRUE, 0,
                         nullptr, nullptr, &si, &pi) != 0);
    if (pi.hProcess) {
      CHECK(WaitForSingleObject(pi.hProcess, 60000) == WAIT_OBJECT_0);
      DWORD child_rc = 1;
      CHECK(GetExitCodeProcess(pi.hProcess, &child_rc) && child_rc == 0);
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    }
  }

  FreeLibrary(gpu_test_mod);
  FreeLibrary(gpu_mod);
  // Keep `zan_remote.dll` resident until process exit (`frame_log` owns a
  // process-lifetime background thread; see `zan_invar_abi.h` / `zan_remote_win_api.h`).
  CoUninitialize();

  if (g_failed) {
    fprintf(stderr, "remote_win_gpu_test: FAILED (%d/%d checks failed)\n",
            g_failed, g_checks);
    return 1;
  }
  printf("REMOTE_WIN_GPU_E2E_OK: %d/%d checks passed (WARP cold+incremental+device_lost+invalid+0_com_leak)\n",
         g_checks, g_checks);
  return 0;
}
