#!/usr/bin/env python3
"""Contract and offline production-source C++20 tests for Windows ADR-012 Phase B2b GPU service."""

from __future__ import annotations

import pathlib
import unittest

from cpp_host_harness import compile_and_run

ROOT = pathlib.Path(__file__).resolve().parents[2]
GPU = ROOT / "engine/overlay/gpu"
PATCH = (ROOT / "engine/patches/0012-mac-gpu.patch").read_text(encoding="utf-8")
RECEIPT_PATCH = (ROOT / "engine/patches/0013-mac-frame-receipt.patch").read_text(encoding="utf-8")
D3D11_H = (GPU / "command_buffer/service/shared_image/zan/zan_d3d11.h").read_text(encoding="utf-8")
D3D11_CC = (GPU / "command_buffer/service/shared_image/zan/zan_d3d11.cc").read_text(encoding="utf-8")
SERVICE = (GPU / "ipc/service/zan/zan_gpu_service_win.cc").read_text(encoding="utf-8")
GPU_SERVICE_H = (GPU / "ipc/service/zan/zan_gpu_service.h").read_text(encoding="utf-8")
GPU_API_H = (GPU / "ipc/service/zan/zan_gpu_api.h").read_text(encoding="utf-8")
SUBMISSIONS_H = (GPU / "ipc/service/zan/zan_submissions.h").read_text(encoding="utf-8")


def _strip_includes(text: str) -> str:
    out: list[str] = []
    for line in text.splitlines():
        s = line.lstrip()
        if s.startswith("#include "):
            continue
        out.append(line)
    return "\n".join(out) + "\n"


HARNESS_PREAMBLE = r"""
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#define BUILDFLAG_INTERNAL_IS_WIN() (1)
#define BUILDFLAG(flag) (BUILDFLAG_INTERNAL_##flag())
#define GPU_GLES2_EXPORT
#define CHECK(x) assert(x)
#define LOG(lvl) if (true) {} else std::cerr
#include <iostream>

using UINT = unsigned int;
using ULONG = unsigned long;
using DWORD = unsigned long;
using HRESULT = long;
using HMODULE = void*;
inline DWORD GetLastError() { return 0; }
constexpr HRESULT S_OK = 0;
constexpr HRESULT E_FAIL = -1;
constexpr HRESULT DXGI_ERROR_DEVICE_REMOVED = static_cast<HRESULT>(0x887A0005L);
inline bool FAILED(HRESULT hr) { return hr < 0; }
inline bool SUCCEEDED(HRESULT hr) { return hr >= 0; }

struct LUID {
  uint32_t LowPart = 0;
  int32_t HighPart = 0;
};
struct DXGI_ADAPTER_DESC {
  LUID AdapterLuid = {};
};
enum D3D_DRIVER_TYPE { D3D_DRIVER_TYPE_UNKNOWN = 0 };
enum D3D_FEATURE_LEVEL {
  D3D_FEATURE_LEVEL_11_1 = 0xb100,
  D3D_FEATURE_LEVEL_11_0 = 0xb000,
  D3D_FEATURE_LEVEL_10_1 = 0xa100,
  D3D_FEATURE_LEVEL_10_0 = 0xa000,
};
constexpr UINT D3D11_CREATE_DEVICE_BGRA_SUPPORT = 0x20;
constexpr UINT D3D11_SDK_VERSION = 7;

static int g_live_refs = 0;

struct FakeRef {
  int refs = 1;
  FakeRef() { ++g_live_refs; }
  virtual ~FakeRef() { --g_live_refs; }
  ULONG AddRef() { return ++refs; }
  ULONG Release() {
    ULONG r = --refs;
    if (r == 0) delete this;
    return r;
  }
};

namespace Microsoft::WRL {
template <class T>
class ComPtr {
 public:
  ComPtr() = default;
  ComPtr(std::nullptr_t) {}
  ComPtr(T* p) : ptr_(p) { if (ptr_) ptr_->AddRef(); }
  ComPtr(const ComPtr& o) : ptr_(o.ptr_) { if (ptr_) ptr_->AddRef(); }
  ComPtr(ComPtr&& o) noexcept : ptr_(std::exchange(o.ptr_, nullptr)) {}
  ~ComPtr() { Reset(); }
  ComPtr& operator=(const ComPtr& o) {
    if (this != std::addressof(o)) {
      Reset();
      ptr_ = o.ptr_;
      if (ptr_) ptr_->AddRef();
    }
    return *this;
  }
  ComPtr& operator=(ComPtr&& o) noexcept {
    if (this != std::addressof(o)) {
      Reset();
      ptr_ = std::exchange(o.ptr_, nullptr);
    }
    return *this;
  }
  T* Get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }
  T** operator&() { Reset(); return &ptr_; }
  void Attach(T* p) {
    Reset();
    ptr_ = p;
  }
  void Reset() {
    if (ptr_) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }
  bool operator==(const ComPtr& o) const { return ptr_ == o.ptr_; }
 private:
  T* ptr_ = nullptr;
};
template <class T>
ComPtr<T> MakeCom() {
  ComPtr<T> out;
  out.Attach(new T());
  return out;
}
}  // namespace Microsoft::WRL

#define IID_PPV_ARGS(pp) (pp)

struct IDXGIAdapter : FakeRef {
  LUID luid = {};
  HRESULT GetDesc(DXGI_ADAPTER_DESC* d) {
    d->AdapterLuid = luid;
    return S_OK;
  }
};

struct ID3D11Texture2D : FakeRef {
  int tag = 0;
};

struct ID3D11DeviceContext : FakeRef {
  int flush_count = 0;
  std::function<void()> on_flush;
  void Flush() {
    ++flush_count;
    if (on_flush) on_flush();
  }
};

struct IDXGIDevice : FakeRef {
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  HRESULT GetAdapter(IDXGIAdapter** out) {
    if (!adapter) return E_FAIL;
    *out = adapter.Get();
    (*out)->AddRef();
    return S_OK;
  }
};

struct ID3D11Device : FakeRef {
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
  HRESULT removed_reason = S_OK;
  bool fail_qi = false;

  HRESULT QueryInterface(IDXGIDevice** out) {
    if (fail_qi) return E_FAIL;
    auto* d = new IDXGIDevice();
    d->adapter = adapter;
    *out = d;
    return S_OK;
  }
  void GetImmediateContext(ID3D11DeviceContext** out) {
    *out = ctx.Get();
    if (*out) (*out)->AddRef();
  }
  HRESULT GetDeviceRemovedReason() const { return removed_reason; }
};

namespace base {
template <class T>
using FunctionRef = std::function<T>;

template <class T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(std::nullptr_t) {}
  raw_ptr(T* p) : p_(p) {}
  T* get() const { return p_; }
  T* operator->() const { return p_; }
  operator T*() const { return p_; }
  explicit operator bool() const { return p_ != nullptr; }
  T* ExtractAsDangling() { return std::exchange(p_, nullptr); }
 private:
  T* p_ = nullptr;
};

class FilePath {
 public:
  FilePath() = default;
  explicit FilePath(std::wstring s) : s_(std::move(s)) {}
  FilePath AppendASCII(const char* name) const {
    std::wstring out = s_;
    for (const char* p = name; *p; ++p) out.push_back(static_cast<wchar_t>(*p));
    return FilePath(out);
  }
  const std::wstring& value() const { return s_; }
 private:
  std::wstring s_;
};

enum { DIR_EXE = 1 };
struct PathService {
  static bool Get(int, FilePath* out) {
    *out = FilePath(L"C:\\Zan\\");
    return true;
  }
};
}  // namespace base

using base::raw_ptr;

template <class T>
using scoped_refptr = std::shared_ptr<T>;

namespace gfx {
struct Rect {
  int w = 0, h = 0;
  bool IsEmpty() const { return w <= 0 || h <= 0; }
};
}  // namespace gfx

namespace gpu {
using Mailbox = int;

struct SharedImageBackingType {
  enum Kind { kCompound, kD3D, kOther };
};

enum class AccessMode { kRead, kWrite };
enum class SharedImageAccessStream { kSkia };

struct SharedImageBacking {
  virtual ~SharedImageBacking() = default;
  virtual SharedImageBackingType::Kind GetType() const = 0;
};

struct SharedImageRepresentation {
  SharedImageRepresentation(void*, SharedImageBacking* b, void*) : backing_(b) {}
  virtual ~SharedImageRepresentation() = default;
  SharedImageBacking* backing() const { return backing_; }
 private:
  SharedImageBacking* backing_ = nullptr;
};

struct DXGISharedHandleState {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  int open_count = 0;
  Microsoft::WRL::ComPtr<ID3D11Device> last_device;
  std::vector<ID3D11Device*> registered_devices;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> GetOrCreateD3D11Texture(
      Microsoft::WRL::ComPtr<ID3D11Device> dev) {
    ++open_count;
    last_device = dev;
    if (texture && dev) {
      registered_devices.push_back(dev.Get());
    }
    return texture;
  }
  bool HasDevice(ID3D11Device* dev) const {
    for (auto* d : registered_devices) {
      if (d == dev) return true;
    }
    return false;
  }
};

using D3DAccessObject = std::variant<Microsoft::WRL::ComPtr<ID3D11Device>>;

class D3DImageBacking : public SharedImageBacking {
 public:
  struct AutoLock { explicit AutoLock(D3DImageBacking*) {} };
  SharedImageBackingType::Kind kind = SharedImageBackingType::kD3D;
  scoped_refptr<DXGISharedHandleState> dxgi_shared_handle_state_;
  bool allow_begin = true;
  bool in_access = false;
  bool cleared = false;
  int begin_count = 0;
  int end_count = 0;
  std::vector<std::string> events;
  std::function<void()> on_end_access;
  Microsoft::WRL::ComPtr<ID3D11Device> last_begin_device;
  Microsoft::WRL::ComPtr<ID3D11Device> last_end_device;

  SharedImageBackingType::Kind GetType() const override { return kind; }

  bool BeginAccessD3D(const D3DAccessObject& obj, bool write_access, bool is_overlay) {
    assert(write_access && !is_overlay);
    auto dev = std::get<Microsoft::WRL::ComPtr<ID3D11Device>>(obj);
    // Simulate DXGISharedHandleState::AcquireKeyedMutex CHECK(found) on
    // non-monitored-fence adapters: device MUST be registered first via
    // GetOrCreateD3D11Texture(device).
    assert(dxgi_shared_handle_state_ && dxgi_shared_handle_state_->HasDevice(dev.Get()));
    ++begin_count;
    events.push_back("begin_d3d");
    if (!allow_begin) return false;
    in_access = true;
    last_begin_device = std::move(dev);
    return true;
  }
  void EndAccessD3D(const D3DAccessObject& obj, bool is_overlay) {
    assert(!is_overlay && in_access);
    ++end_count;
    in_access = false;
    last_end_device = std::get<Microsoft::WRL::ComPtr<ID3D11Device>>(obj);
    events.push_back("end_d3d");
    if (on_end_access) on_end_access();
  }
  void SetClearedInternal() {
    cleared = true;
    events.push_back("set_cleared");
  }
  void SetClearedRectInternal(const gfx::Rect&) {
    cleared = false;
    events.push_back("clear_rect_empty");
  }
};

struct CompoundImageBacking : SharedImageBacking {
  struct AutoLock { explicit AutoLock(CompoundImageBacking*) {} };
  struct Element {
    SharedImageBacking* b = nullptr;
    SharedImageBacking* GetBacking() const { return b; }
  };
  std::vector<Element> elements_;
  bool allow_notify_begin = true;
  int notify_begin_count = 0;
  int notify_end_count = 0;
  SharedImageBackingType::Kind GetType() const override { return SharedImageBackingType::kCompound; }
  bool NotifyBeginAccess(SharedImageBacking*, AccessMode, SharedImageAccessStream) {
    ++notify_begin_count;
    return allow_notify_begin;
  }
  void NotifyEndAccess(SharedImageBacking*, AccessMode) {
    ++notify_end_count;
  }
};

struct PacketMapping {
  std::vector<uint8_t> data;
  bool IsValid() const { return !data.empty(); }
  template <class T>
  const T* GetMemoryAs() const { return reinterpret_cast<const T*>(data.data()); }
  size_t size() const { return data.size(); }
};

struct FakePacketRegion {
  std::vector<uint8_t> data;
  size_t reported_size = 0;
  bool valid = false;
  bool map_fail = false;
  bool IsValid() const { return valid; }
  size_t GetSize() const { return reported_size; }
  PacketMapping Map() const {
    if (map_fail) return {};
    return {data};
  }
};

struct DoneRecord {
  bool success = false;
  bool settling = false;
  bool has_report = false;
  std::vector<uint8_t> report;
};

namespace mojom {
enum class ZanFrameAction { kDraw, kRelease, kUnbind };
struct ZanFrameClient {
  std::vector<DoneRecord>* log = nullptr;
  void Done(bool success, bool settling, std::optional<std::vector<uint8_t>> report) {
    if (log) {
      log->push_back({success, settling, report.has_value(),
                      report ? *report : std::vector<uint8_t>{}});
    }
  }
};
struct ZanFrame {
  ZanFrameAction action = ZanFrameAction::kDraw;
  Mailbox mailbox = 0;
  uint64_t epoch = 0, generation = 0, serial = 0;
  uint32_t surface = 0, slot = 0;
  FakePacketRegion packet;
  ZanFrameClient* client = nullptr;
};
using ZanFramePtr = std::unique_ptr<ZanFrame>;
}  // namespace mojom
}  // namespace gpu

namespace mojo {
template <class T>
class Remote {
 public:
  Remote() = default;
  explicit Remote(T* p) : p_(p) {}
  T* operator->() const { return p_; }
  bool is_connected() const { return p_ != nullptr; }
 private:
  T* p_ = nullptr;
};
}  // namespace mojo

namespace gpu {
class ZanD3D11Write;
class SharedContextState {
 public:
  struct ContextLostObserver {
    virtual ~ContextLostObserver() = default;
    virtual void OnContextLost() = 0;
  };
  bool lost = false;
  Microsoft::WRL::ComPtr<ID3D11Device> host_device;
  ContextLostObserver* observer = nullptr;
  void AddContextLostObserver(ContextLostObserver* o) { observer = o; }
  void RemoveContextLostObserver(ContextLostObserver* o) {
    if (observer == o) observer = nullptr;
  }
  bool context_lost() const { return lost; }
  Microsoft::WRL::ComPtr<ID3D11Device> GetD3D11Device() const { return host_device; }
};

class SharedImageFactory {
 public:
  std::map<Mailbox, CompoundImageBacking*> backings;
  std::unique_ptr<ZanD3D11Write> ProduceZanD3D11(const Mailbox& box);
};
}  // namespace gpu
"""

HARNESS_MID = r"""
// Global mocks for LoadLibraryW / GetProcAddress / D3D11CreateDevice.
struct FakeGpuState {
  uint64_t epoch = 0;
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* ctx = nullptr;
  bool lost = false;
  bool fail_next_encode = false;
  bool trigger_loss_on_encode = false;
  bool settling_val = false;
  int create_calls = 0;
  int encode_calls = 0;
  int retire_calls = 0;
  int unbind_calls = 0;
  int destroy_calls = 0;
  int take_report_calls = 0;
  int d3d_create_calls = 0;
  bool fail_d3d_create = false;
  std::vector<uint8_t> next_report;
  std::vector<uint8_t> next_retire_report;
  std::vector<std::string> call_order;
  Microsoft::WRL::ComPtr<ID3D11Device> last_created_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> last_created_ctx;
} g_fake;

static const ZanGpuApi* FakeGetV1();
static const ZanGpuApi2* FakeGetV2();
static bool FakeDeviceLost(void* handle);

HMODULE LoadLibraryW(const wchar_t*) { return reinterpret_cast<HMODULE>(0x1); }
void* GetProcAddress(HMODULE, const char* name) {
#ifndef FAKE_DISABLE_V2
  if (std::strcmp(name, "zan_gpu_v2") == 0) return reinterpret_cast<void*>(&FakeGetV2);
#endif
  if (std::strcmp(name, "zan_gpu_v1") == 0) return reinterpret_cast<void*>(&FakeGetV1);
  if (std::strcmp(name, "zan_gpu_device_lost") == 0) return reinterpret_cast<void*>(&FakeDeviceLost);
  return nullptr;
}
HRESULT D3D11CreateDevice(IDXGIAdapter* adapter,
                          D3D_DRIVER_TYPE driver_type,
                          HMODULE,
                          UINT flags,
                          const D3D_FEATURE_LEVEL*,
                          UINT,
                          UINT,
                          ID3D11Device** out_dev,
                          D3D_FEATURE_LEVEL*,
                          ID3D11DeviceContext** out_ctx) {
  ++g_fake.d3d_create_calls;
  assert(adapter != nullptr);
  assert(driver_type == D3D_DRIVER_TYPE_UNKNOWN);
  assert((flags & D3D11_CREATE_DEVICE_BGRA_SUPPORT) != 0);
  if (g_fake.fail_d3d_create) return E_FAIL;
  auto* dev = new ID3D11Device();
  auto* ctx = new ID3D11DeviceContext();
  dev->adapter = adapter;
  dev->ctx = ctx;
  g_fake.last_created_device = dev;
  g_fake.last_created_ctx = ctx;
  *out_dev = dev;
  *out_ctx = ctx;
  return S_OK;
}
"""

HARNESS_FOOTER = r"""
static void* FakeCreate(void* dev, void* ctx, uint64_t epoch) {
  ++g_fake.create_calls;
  g_fake.epoch = epoch;
  g_fake.device = static_cast<ID3D11Device*>(dev);
  g_fake.ctx = static_cast<ID3D11DeviceContext*>(ctx);
  g_fake.lost = false;
  return &g_fake;
}
static bool FakeEncode(void* h, ZanLease, void* ctx, void* target, const uint8_t* bytes, size_t len) {
  auto* s = static_cast<FakeGpuState*>(h);
  ++s->encode_calls;
  s->call_order.push_back("encode");
  assert(ctx == s->ctx);
  assert(target != nullptr);
  assert(bytes != nullptr && len > 0);
  if (s->trigger_loss_on_encode) {
    s->trigger_loss_on_encode = false;
    s->lost = true;
    return false;
  }
  if (s->fail_next_encode) {
    s->fail_next_encode = false;
    return false;
  }
  return true;
}
static bool FakeRetire(void* h, ZanLease) {
  auto* s = static_cast<FakeGpuState*>(h);
  ++s->retire_calls;
  s->call_order.push_back("retire");
  if (!s->next_retire_report.empty()) {
    s->next_report = std::move(s->next_retire_report);
    s->next_retire_report.clear();
  }
  return true;
}
static bool FakeUnbind(void* h, ZanLease) {
  ++static_cast<FakeGpuState*>(h)->unbind_calls;
  return true;
}
static bool FakeSettling(void* h, uint32_t) {
  return static_cast<FakeGpuState*>(h)->settling_val;
}
static bool FakeDestroy(void* h) {
  ++static_cast<FakeGpuState*>(h)->destroy_calls;
  static_cast<FakeGpuState*>(h)->device = nullptr;
  static_cast<FakeGpuState*>(h)->ctx = nullptr;
  return true;
}
static size_t FakeTakeReport(void* h, uint8_t* dst, size_t cap) {
  auto* s = static_cast<FakeGpuState*>(h);
  ++s->take_report_calls;
  s->call_order.push_back("take_report");
  if (s->next_report.empty() || !dst || !cap) return 0;
  const size_t n = std::min(s->next_report.size(), cap);
  std::memcpy(dst, s->next_report.data(), n);
  s->next_report.clear();
  return n;
}
static const ZanGpuApi* FakeGetV1() {
  static const ZanGpuApi api = {
      FakeCreate, FakeEncode, FakeRetire, FakeUnbind, FakeSettling, FakeDestroy,
  };
  return &api;
}
static const ZanGpuApi2* FakeGetV2() {
  static const ZanGpuApi2 api = {
      sizeof(ZanGpuApi2),
      {FakeCreate, FakeEncode, FakeRetire, FakeUnbind, FakeSettling, FakeDestroy},
      FakeTakeReport,
  };
  return &api;
}
static bool FakeDeviceLost(void* h) {
  return h ? static_cast<FakeGpuState*>(h)->lost : false;
}

namespace gpu {
std::unique_ptr<ZanD3D11Write> SharedImageFactory::ProduceZanD3D11(const Mailbox& box) {
  auto it = backings.find(box);
  if (it == backings.end()) return nullptr;
  return std::make_unique<ZanD3D11Write>(nullptr, it->second, nullptr);
}
}  // namespace gpu

static gpu::mojom::ZanFramePtr MakeFrame(gpu::mojom::ZanFrameAction act,
                                         gpu::Mailbox box,
                                         uint64_t epoch,
                                         uint64_t serial,
                                         gpu::mojom::ZanFrameClient* client,
                                         size_t bytes_len = 64) {
  auto f = std::make_unique<gpu::mojom::ZanFrame>();
  f->action = act;
  f->mailbox = box;
  f->epoch = epoch;
  f->generation = 1;
  f->serial = serial;
  f->surface = 1;
  f->slot = 0;
  f->client = client;
  if (act == gpu::mojom::ZanFrameAction::kDraw && bytes_len > 0) {
    f->packet.valid = true;
    f->packet.reported_size = bytes_len;
    if (bytes_len <= ZAN_MAX_FRAME) {
      f->packet.data.assign(bytes_len, 0xAB);
    }
  }
  return f;
}

int main() {
  using namespace gpu;

  // 1. Direct ZanD3D11Write tests: ordering, flush-before-EndAccess, error unwind.
  {
    auto adapter = Microsoft::WRL::MakeCom<IDXGIAdapter>();
    adapter->luid = {0x1234, 0};
    auto dev = Microsoft::WRL::MakeCom<ID3D11Device>();
    auto ctx = Microsoft::WRL::MakeCom<ID3D11DeviceContext>();
    dev->adapter = adapter;
    dev->ctx = ctx;

    D3DImageBacking inner;
    auto tex = Microsoft::WRL::MakeCom<ID3D11Texture2D>();
    tex->tag = 77;
    auto sh = std::make_shared<DXGISharedHandleState>();
    sh->texture = tex;
    inner.dxgi_shared_handle_state_ = sh;
    CompoundImageBacking compound;
    compound.elements_.push_back({&inner});

    ZanD3D11Write write(nullptr, &compound, nullptr);
    bool encoded = false;
    assert(write.Begin(dev, [&](ID3D11Texture2D* t) {
      encoded = (t == tex.Get());
      return true;
    }));
    assert(encoded && inner.in_access && sh->open_count == 1);
    write.End(true);
    assert(!inner.in_access && inner.cleared);
    assert(ctx->flush_count == 0);
    assert(compound.notify_begin_count == 1 && compound.notify_end_count == 1);
    // Ordering: begin_d3d -> set_cleared -> end_d3d
    assert(inner.events.size() == 3);
    assert(inner.events[0] == "begin_d3d");
    assert(inner.events[1] == "set_cleared");
    assert(inner.events[2] == "end_d3d");

    // Encode failure: End(false) clears rect, does NOT flush, balances notify.
    inner.events.clear();
    assert(!write.Begin(dev, [](ID3D11Texture2D*) { return false; }));
    assert(!inner.in_access && !inner.cleared);
    assert(ctx->flush_count == 0);
    assert(compound.notify_begin_count == 2 && compound.notify_end_count == 2);
    assert(inner.events == (std::vector<std::string>{"begin_d3d", "clear_rect_empty", "end_d3d"}));

    // GetOrCreateD3D11Texture returning null unwinds NotifyEndAccess without
    // calling BeginAccessD3D or EndAccessD3D.
    sh->texture.Reset();
    const int prev_begin = inner.begin_count;
    const int prev_end = inner.end_count;
    assert(!write.Begin(dev, [](ID3D11Texture2D*) { return true; }));
    assert(compound.notify_begin_count == 3 && compound.notify_end_count == 3);
    assert(inner.begin_count == prev_begin && inner.end_count == prev_end);
    sh->texture = tex;

    // Missing shared handle state rejected cleanly.
    inner.dxgi_shared_handle_state_.reset();
    assert(!write.Begin(dev, [](ID3D11Texture2D*) { return true; }));
    assert(compound.notify_begin_count == 4 && compound.notify_end_count == 4);
    assert(inner.begin_count == 2);

    // Non-kD3D element rejected cleanly.
    inner.dxgi_shared_handle_state_ = sh;
    inner.kind = SharedImageBackingType::kOther;
    assert(!write.Begin(dev, [](ID3D11Texture2D*) { return true; }));
    assert(compound.notify_begin_count == 4);
  }

  // 2. ZanGpuService (Windows) full lifecycle, LUID switch, and IV_DEVICE_LOST recovery.
  {
    auto adapter1 = Microsoft::WRL::MakeCom<IDXGIAdapter>();
    adapter1->luid = {0xAAAA, 1};
    auto host_dev1 = Microsoft::WRL::MakeCom<ID3D11Device>();
    host_dev1->adapter = adapter1;
    host_dev1->ctx = Microsoft::WRL::MakeCom<ID3D11DeviceContext>();

    SharedContextState ctx_state;
    ctx_state.host_device = host_dev1;

    D3DImageBacking inner;
    auto sh = std::make_shared<DXGISharedHandleState>();
    sh->texture = Microsoft::WRL::MakeCom<ID3D11Texture2D>();
    inner.dxgi_shared_handle_state_ = sh;
    CompoundImageBacking compound;
    compound.elements_.push_back({&inner});

    SharedImageFactory factory;
    factory.backings[1] = &compound;

    auto svc = ZanGpuService::Create(&ctx_state, &factory);
    svc->Register(1);

    std::vector<DoneRecord> log;
    mojom::ZanFrameClient client{&log};

    // Happy draw at epoch 1 creates dedicated device on adapter1 (distinct from host_dev1).
    g_fake.settling_val = true;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 1, 1, 1, &client));
    assert(log.size() == 1 && log[0].success && log[0].settling && !log[0].has_report);
    assert(g_fake.create_calls == 1 && g_fake.encode_calls == 1 && g_fake.retire_calls == 1);
    assert(g_fake.last_created_device.Get() != host_dev1.Get());
    assert(g_fake.last_created_ctx->flush_count == 1);

    // Second draw before kRelease is rejected; mailbox remains busy.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 1, 1, 2, &client));
    assert(log.size() == 2 && !log[1].success);

    // Oversized packet rejected without touching GPU.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 1, 1, 1, &client));
    assert(log.size() == 3 && log[2].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 1, 1, 2, &client, ZAN_MAX_FRAME + 1));
    assert(log.size() == 4 && !log[3].success && g_fake.encode_calls == 1);

    // Unbind succeeds on matching epoch.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kUnbind, 1, 1, 1, &client));
    assert(log.size() == 5 && log[4].success && g_fake.unbind_calls == 1);

    // P1-2 Case A: browser bumps epoch while GpuChannelHost stays alive.
    // Pre-register M2 before kDraw(epoch=2, M2): epoch 1 tears down cleanly
    // without wiping unleased M2, rebuilds epoch 2, and draws M2 successfully.
    svc->Register(20);
    factory.backings[20] = &compound;
    g_fake.settling_val = false;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 20, 2, 1, &client));
    assert(log.size() == 6 && log[5].success && !log[5].settling);
    assert(g_fake.destroy_calls == 1 && g_fake.create_calls == 2 && g_fake.epoch == 2);

    // P1-2 Case B: retired epoch 1 requests are permanently rejected and never revive epoch 1.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 1, 1, 3, &client));
    assert(log.size() == 7 && !log[6].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 1, 1, 1, &client));
    assert(log.size() == 8 && !log[7].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kUnbind, 1, 1, 1, &client));
    assert(log.size() == 9 && !log[8].success);
    assert(g_fake.create_calls == 2 && g_fake.destroy_calls == 1 && g_fake.epoch == 2);

    // P1-2 Case C: future-epoch kRelease / kUnbind while epoch 2 is live return
    // Done(false) and do NOT tear down epoch 2.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 20, 3, 1, &client));
    assert(log.size() == 10 && !log[9].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kUnbind, 20, 3, 1, &client));
    assert(log.size() == 11 && !log[10].success);
    assert(g_fake.destroy_calls == 1 && g_fake.epoch == 2);

    // P2-1: device loss occurring during Flush() reports Done(false), not Done(true),
    // and tears down gpu_.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 20, 2, 1, &client));
    assert(log.size() == 12 && log[11].success);
    ID3D11Device* dev_ep2 = g_fake.last_created_device.Get();
    g_fake.last_created_ctx->on_flush = [dev_ep2]() {
      dev_ep2->removed_reason = DXGI_ERROR_DEVICE_REMOVED;
    };
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 20, 2, 2, &client));
    assert(log.size() == 13 && !log[12].success);
    assert(g_fake.destroy_calls == 2);
    assert(!inner.cleared);

    // IV_DEVICE_LOST during encode at epoch 3 tears down GPU cleanly and allows rebuild at epoch 4.
    svc->Register(2);
    factory.backings[2] = &compound;
    g_fake.trigger_loss_on_encode = true;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 2, 3, 1, &client));
    assert(log.size() == 14 && !log[13].success);
    assert(g_fake.destroy_calls == 3 && g_fake.create_calls == 3);

    // Register a fresh mailbox and rebuild at epoch 4.
    svc->Register(3);
    factory.backings[3] = &compound;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 3, 4, 1, &client));
    assert(log.size() == 15 && log[14].success);
    assert(g_fake.create_calls == 4 && g_fake.epoch == 4);

    // Adapter LUID switch on host device tears down epoch 4 and rejects draw until browser bumps epoch.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 3, 4, 1, &client));
    assert(log.size() == 16 && log[15].success);
    auto adapter2 = Microsoft::WRL::MakeCom<IDXGIAdapter>();
    adapter2->luid = {0xBBBB, 2};
    auto host_dev2 = Microsoft::WRL::MakeCom<ID3D11Device>();
    host_dev2->adapter = adapter2;
    host_dev2->ctx = Microsoft::WRL::MakeCom<ID3D11DeviceContext>();
    ctx_state.host_device = host_dev2;

    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 3, 4, 2, &client));
    assert(log.size() == 17 && !log[16].success);
    assert(g_fake.destroy_calls == 4);

    // Rebuild at epoch 5 on adapter2 succeeds.
    svc->Register(4);
    factory.backings[4] = &compound;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 4, 5, 1, &client));
    assert(log.size() == 18 && log[17].success);
    assert(g_fake.create_calls == 5 && g_fake.epoch == 5);
    assert(g_fake.last_created_device->adapter.Get() == adapter2.Get());

    // Direct D3D11 GetDeviceRemovedReason() != S_OK tears down before next draw.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 4, 5, 1, &client));
    assert(log.size() == 19 && log[18].success);
    g_fake.last_created_device->removed_reason = DXGI_ERROR_DEVICE_REMOVED;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 4, 5, 2, &client));
    assert(log.size() == 20 && !log[19].success);
    assert(g_fake.destroy_calls == 5);

    // Rebuild at epoch 6 and verify OnContextLost tears down cleanly.
    svc->Register(5);
    factory.backings[5] = &compound;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 5, 6, 1, &client));
    assert(log.size() == 21 && log[20].success && g_fake.create_calls == 6);

    // Context lost observer tears down cleanly.
    ctx_state.lost = true;
    ctx_state.observer->OnContextLost();
    assert(g_fake.destroy_calls == 6);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 5, 6, 2, &client));
    assert(log.size() == 22 && !log[21].success);

    // P2-1 regression: Flush() succeeds, then EndAccessD3D triggers DEVICE_REMOVED.
    // Must still retire lease, deliver Done(false), and tear down gpu_.
    ctx_state.lost = false;
    svc->Register(6);
    factory.backings[6] = &compound;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 6, 7, 1, &client));
    assert(log.size() == 23 && log[22].success && g_fake.create_calls == 7);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 6, 7, 1, &client));
    assert(log.size() == 24 && log[23].success);
    ID3D11Device* dev_ep7 = g_fake.last_created_device.Get();
    const int retire_before = g_fake.retire_calls;
    const int destroy_before = g_fake.destroy_calls;
    inner.on_end_access = [dev_ep7]() {
      dev_ep7->removed_reason = DXGI_ERROR_DEVICE_REMOVED;
    };
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 6, 7, 2, &client));
    inner.on_end_access = nullptr;
    assert(log.size() == 25 && !log[24].success);
    assert(g_fake.retire_calls == retire_before + 1);
    assert(g_fake.destroy_calls == destroy_before + 1);

    // P2-2 regression: rebuild to epoch 8 fails in D3D11CreateDevice (gpu_ == nullptr).
    // kRelease (same/future epoch) and kUnbind must return Done(false) while gpu_ is null;
    // once D3D11CreateDevice recovers, retrying kDraw at epoch 8 succeeds.
    svc->Register(7);
    factory.backings[7] = &compound;
    g_fake.fail_d3d_create = true;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 1, &client));
    assert(log.size() == 26 && !log[25].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 7, 8, 1, &client));
    assert(log.size() == 27 && !log[26].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 7, 9, 1, &client));
    assert(log.size() == 28 && !log[27].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kUnbind, 7, 8, 1, &client));
    assert(log.size() == 29 && !log[28].success);
    g_fake.fail_d3d_create = false;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 2, &client));
    assert(log.size() == 30 && log[29].success && g_fake.epoch == 8);

#ifndef FAKE_DISABLE_V2
    // Wire v2 report delivery: two-phase encode -> take_report -> retire -> take_report
    // on normal draw, single take_report on non-lost encode failure (preserving device
    // and mailbox slot), and omitted on backing or device loss.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 7, 8, 2, &client));
    assert(log.size() == 31 && log[30].success);
    g_fake.call_order.clear();
    g_fake.next_report = {0x52, 0x50, 0x54, 0x01};
    g_fake.next_retire_report = {0x52, 0x50, 0x54, 0x02};
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 3, &client));
    assert(log.size() == 32 && log[31].success && log[31].has_report);
    assert(g_fake.call_order ==
           (std::vector<std::string>{"encode", "take_report", "retire", "take_report"}));
    assert(log[31].report ==
           (std::vector<uint8_t>{0x52, 0x50, 0x54, 0x01, 0x52, 0x50, 0x54, 0x02}));
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 7, 8, 3, &client));
    assert(log.size() == 33 && log[32].success);

    // Ordinary encode failure WITH non-empty report: keeps device AND mailbox 7 alive.
    const int destroys_before_ord = g_fake.destroy_calls;
    g_fake.fail_next_encode = true;
    g_fake.next_report = {0xFA, 0x11};
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 4, &client));
    assert(log.size() == 34 && !log[33].success && log[33].has_report);
    assert(log[33].report == (std::vector<uint8_t>{0xFA, 0x11}));
    assert(g_fake.destroy_calls == destroys_before_ord && g_fake.epoch == 8);

    // Retry on the SAME mailbox 7 at the SAME epoch 8 succeeds immediately.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 5, &client));
    assert(log.size() == 35 && log[34].success && !log[34].has_report);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 7, 8, 5, &client));
    assert(log.size() == 36 && log[35].success);

    // Ordinary encode failure WITH 0-byte report still sends an engaged empty optional
    // so browser distinguishes it from device/backing loss, and keeps mailbox 7 alive.
    g_fake.fail_next_encode = true;
    g_fake.next_report.clear();
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 6, &client));
    assert(log.size() == 37 && !log[36].success && log[36].has_report && log[36].report.empty());
    assert(g_fake.destroy_calls == destroys_before_ord && g_fake.epoch == 8);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 7, &client));
    assert(log.size() == 38 && log[37].success);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 7, 8, 7, &client));
    assert(log.size() == 39 && log[38].success);

    // BeginAccessD3D failure BEFORE encode sends std::nullopt (backing failure).
    inner.allow_begin = false;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 8, &client));
    inner.allow_begin = true;
    assert(log.size() == 40 && !log[39].success && !log[39].has_report);

    // Device lost on encode must NOT deliver a stale report and must tear down.
    svc->Register(8);
    factory.backings[8] = &compound;
    g_fake.trigger_loss_on_encode = true;
    g_fake.next_report = {0xDE, 0xAD};
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 8, 8, 9, &client));
    assert(log.size() == 41 && !log[40].success && !log[40].has_report);
    assert(g_fake.destroy_calls == destroys_before_ord + 1);
    g_fake.next_report.clear();
#else
    assert(g_fake.take_report_calls == 0);
    // Legacy v1 DLL: ordinary encode failure sends engaged empty optional and keeps mailbox alive.
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kRelease, 7, 8, 2, &client));
    assert(log.size() == 31 && log[30].success);
    const int destroys_before_v1_ord = g_fake.destroy_calls;
    g_fake.fail_next_encode = true;
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 3, &client));
    assert(log.size() == 32 && !log[31].success && log[31].has_report && log[31].report.empty());
    assert(g_fake.destroy_calls == destroys_before_v1_ord);
    svc->Submit(MakeFrame(mojom::ZanFrameAction::kDraw, 7, 8, 4, &client));
    assert(log.size() == 33 && log[32].success);
#endif

    svc.reset();
    assert(ctx_state.observer == nullptr);
    g_fake.last_created_device.Reset();
    g_fake.last_created_ctx.Reset();
  }
  assert(g_live_refs == 0);
  return 0;
}
"""


class WinGpuServiceContract(unittest.TestCase):
    def test_patch_widens_mojom_and_gpu_pipeline_to_windows(self):
        self.assertIn('enabled_features = [ "zan_remote_gpu" ]', PATCH)
        self.assertEqual(PATCH.count("[EnableIf=zan_remote_gpu]"), 4)
        self.assertIn("friend class ZanD3D11Write;", PATCH)
        self.assertIn("ProduceZanD3D11(", PATCH)
        self.assertIn("zan/zan_gpu_service_win.cc", PATCH)
        self.assertIn("shared_image/zan/zan_d3d11.cc", PATCH)
        self.assertIn("#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)", RECEIPT_PATCH)
        # Windows SharedImage usage must NOT require SCANOUT so WARP and non-DCompTexture machines work.
        win_block = PATCH.split("SharedImageManager::ProduceZanD3D11(", 1)[1].split("#endif", 1)[0]
        self.assertIn("SHARED_IMAGE_USAGE_DISPLAY_READ", win_block)
        self.assertIn("SHARED_IMAGE_USAGE_WEBGPU_WRITE", win_block)
        self.assertNotIn("SHARED_IMAGE_USAGE_SCANOUT", win_block)
        # Both legacy gpu_init.cc and M159 gpu_init_2.cc must preload zan_invar_gpu.dll before sandbox.
        gpu_init_block = PATCH.split("diff --git a/gpu/ipc/service/gpu_init.cc", 1)[1].split("diff --git a/", 1)[0]
        gpu_init_2_block = PATCH.split("diff --git a/gpu/ipc/service/gpu_init_2.cc", 1)[1].split("diff --git a/", 1)[0]
        self.assertIn("ZanGpuService::PreloadWindowsDll();", gpu_init_block)
        self.assertIn("ZanGpuService::PreloadWindowsDll();", gpu_init_2_block)

    def test_d3d11_write_and_service_invariants(self):
        self.assertLess(D3D11_CC.index("NotifyBeginAccess("), D3D11_CC.index("GetOrCreateD3D11Texture("))
        self.assertLess(D3D11_CC.index("GetOrCreateD3D11Texture("), D3D11_CC.index("BeginAccessD3D("))
        self.assertNotIn("Flush()", D3D11_CC)
        self.assertLess(SERVICE.index("imm_ctx_->Flush()"), SERVICE.index("slots_.Finish("))
        self.assertLess(D3D11_CC.index("SetClearedInternal()"), D3D11_CC.index("EndAccessD3D("))
        self.assertLess(SERVICE.index("GetSize() > ZAN_MAX_FRAME"), SERVICE.index("packet.Map()"))
        self.assertIn("D3D11CreateDevice(", SERVICE)
        self.assertIn("zan_gpu_device_lost", SERVICE)
        self.assertIn("SameLuid(", SERVICE)
        self.assertNotIn("zan-invar-lib", SERVICE)

    def test_production_d3d11_write_and_service_behavior(self):
        program = (
            HARNESS_PREAMBLE
            + _strip_includes(GPU_API_H)
            + _strip_includes(GPU_SERVICE_H)
            + HARNESS_MID
            + _strip_includes(SUBMISSIONS_H)
            + _strip_includes(D3D11_H)
            + _strip_includes(D3D11_CC)
            + _strip_includes(SERVICE)
            + HARNESS_FOOTER
        )
        compile_and_run(
            program,
            "win_gpu_service_v2",
            include_overlay=False,
            extra_flags=["-Wno-unused-function"],
        )
        compile_and_run(
            program,
            "win_gpu_service_v1_fallback",
            include_overlay=False,
            extra_flags=["-Wno-unused-function", "-DFAKE_DISABLE_V2"],
        )


if __name__ == "__main__":
    unittest.main()
