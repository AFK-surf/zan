#include "gpu/ipc/service/zan/zan_gpu_service.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <optional>
#include <utility>
#include <vector>

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/path_service.h"
#include "gpu/command_buffer/service/shared_context_state.h"
#include "gpu/command_buffer/service/shared_image/shared_image_factory.h"
#include "gpu/command_buffer/service/shared_image/zan/zan_d3d11.h"
#include "gpu/ipc/service/zan/zan_gpu_api.h"
#include "gpu/ipc/service/zan/zan_submissions.h"
#include "mojo/public/cpp/bindings/remote.h"

namespace gpu {
namespace {

using Client = mojo::Remote<mojom::ZanFrameClient>;
using ZanGpuDeviceLostFn = bool (*)(void* gpu);

// The replay renderer is process-wide. A replacement browser channel must wait
// for the previous context to drain before allocating another D3D11 device.
std::atomic_flag active;

struct Api {
  raw_ptr<const ZanGpuApi> calls = nullptr;
  size_t (*take_report)(void* gpu, uint8_t* dst, size_t capacity) = nullptr;
  ZanGpuDeviceLostFn device_lost = nullptr;
};

Api LoadApi() {
  static const Api api = []() -> Api {
    base::FilePath exe_dir;
    if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
      return {};
    }
    const base::FilePath dll_path = exe_dir.AppendASCII("zan_invar_gpu.dll");
    // Keep DLL resident for process lifetime. Must be preloaded before
    // Windows GPU sandbox LowerToken() via ZanGpuService::PreloadWindowsDll().
    HMODULE mod = ::LoadLibraryW(dll_path.value().c_str());
    if (!mod) {
      LOG(WARNING) << "[zan-gpu-win] LoadLibraryW failed err="
                   << ::GetLastError();
      return {};
    }
    auto lost_fn = reinterpret_cast<ZanGpuDeviceLostFn>(
        ::GetProcAddress(mod, "zan_gpu_device_lost"));
    if (auto get_v2 = reinterpret_cast<const ZanGpuApi2* (*)()>(
            ::GetProcAddress(mod, "zan_gpu_v2"))) {
      const ZanGpuApi2* v2 = get_v2();
      if (v2 && v2->struct_size >= sizeof(ZanGpuApi2) && v2->take_report) {
        return {&v2->calls, v2->take_report, lost_fn};
      }
    }
    auto get_v1 = reinterpret_cast<const ZanGpuApi* (*)()>(
        ::GetProcAddress(mod, "zan_gpu_v1"));
    return {get_v1 ? get_v1() : nullptr, nullptr, lost_fn};
  }();
  return api;
}

bool SameLuid(LUID a, LUID b) {
  return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

bool QueryDeviceAdapter(ID3D11Device* device,
                        Microsoft::WRL::ComPtr<IDXGIAdapter>& out_adapter,
                        LUID* out_luid) {
  if (!device || !out_luid) {
    return false;
  }
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device))) ||
      !dxgi_device) {
    return false;
  }
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (FAILED(dxgi_device->GetAdapter(&adapter)) || !adapter) {
    return false;
  }
  DXGI_ADAPTER_DESC desc = {};
  if (FAILED(adapter->GetDesc(&desc))) {
    return false;
  }
  out_adapter = std::move(adapter);
  *out_luid = desc.AdapterLuid;
  return true;
}

struct Slot {
  ZanLease key;
  std::unique_ptr<ZanD3D11Write> write;
  Client client;
  bool cancelled = false;
};

class Service final : public ZanGpuService,
                      public SharedContextState::ContextLostObserver {
  auto Retire() {
    return [this](ZanLease key) { return api_ && gpu_ && api_->retire(gpu_, key); };
  }

 public:
  Service(SharedContextState* context, SharedImageFactory* factory)
      : context_(context), factory_(factory) {
    context_->AddContextLostObserver(this);
  }

  ~Service() override {
    context_->RemoveContextLostObserver(this);
    OnContextLost();
  }

  void OnContextLost() override {
    TearDownGpu(/*keep_unleased_mailboxes=*/false);
  }

  void Register(const Mailbox& box) override { slots_.Register(box); }

  void Forget(const Mailbox& box) override { slots_.Forget(box); }

  void Submit(mojom::ZanFramePtr f) override {
    Client client(std::move(f->client));
    ZanLease key{f->epoch, f->generation, f->serial, f->surface, f->slot};
    if (context_->context_lost() || !key.epoch || key.epoch <= retired_epoch_) {
      client->Done(false, false, std::nullopt);
      return;
    }
    if (gpu_ && key.epoch < epoch_) {
      client->Done(false, false, std::nullopt);
      return;
    }
    if (gpu_ && key.epoch > epoch_) {
      if (f->action != mojom::ZanFrameAction::kDraw) {
        client->Done(false, false, std::nullopt);
        return;
      }
      TearDownGpu(/*keep_unleased_mailboxes=*/true);
    }
    switch (f->action) {
      case mojom::ZanFrameAction::kUnbind:
        client->Done(gpu_ && api_->unbind(gpu_, key), false, std::nullopt);
        return;
      case mojom::ZanFrameAction::kRelease:
        client->Done(
            gpu_ && key.epoch == epoch_ && slots_.Release(f->mailbox, key),
            false, std::nullopt);
        return;
      case mojom::ZanFrameAction::kDraw:
        if (!Draw(*f, key, client)) {
          client->Done(false, false, std::nullopt);
        }
        return;
    }
  }

 private:
  bool IsGpuLost() const {
    if (!gpu_ || !device_) {
      return false;
    }
    if (device_lost_fn_ && device_lost_fn_(gpu_)) {
      return true;
    }
    return device_->GetDeviceRemovedReason() != S_OK;
  }

  void TearDownGpu(bool keep_unleased_mailboxes) {
    const bool drained = keep_unleased_mailboxes
                             ? slots_.DrainActiveEpoch(Retire())
                             : slots_.Drain(Retire());
    if (!drained) {
      LOG(WARNING) << "[zan-gpu-win] Drain failed while tearing down epoch="
                   << epoch_;
    }
    if (epoch_ > retired_epoch_) {
      retired_epoch_ = epoch_;
    }
    if (gpu_) {
      if (!api_->destroy(gpu_.ExtractAsDangling())) {
        LOG(WARNING) << "[zan-gpu-win] zan_gpu destroy returned false for epoch="
                     << epoch_;
      }
      imm_ctx_.Reset();
      device_.Reset();
      epoch_ = 0;
      luid_ = {};
      active.clear();
    }
  }

  bool Start(uint64_t epoch) {
    Microsoft::WRL::ComPtr<ID3D11Device> host_device =
        context_->GetD3D11Device();
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    LUID host_luid = {};
    if (!QueryDeviceAdapter(host_device.Get(), adapter, &host_luid)) {
      if (gpu_) {
        TearDownGpu(/*keep_unleased_mailboxes=*/true);
      }
      return false;
    }
    if (gpu_) {
      if (IsGpuLost() || !SameLuid(luid_, host_luid)) {
        TearDownGpu(/*keep_unleased_mailboxes=*/true);
        return false;
      }
      return true;
    }

    const Api api = LoadApi();
    api_ = api.calls;
    take_report_ = api.take_report;
    device_lost_fn_ = api.device_lost;
    if (!api_ || active.test_and_set()) {
      return false;
    }

    // Dedicated D3D11 device on Chromium's exact adapter LUID isolates iv_d3d11
    // immediate-context pipeline state from ANGLE / Skia / Dawn.
    static constexpr std::array<D3D_FEATURE_LEVEL, 4> kFeatureLevels = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    HRESULT hr = ::D3D11CreateDevice(
        adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, kFeatureLevels.data(),
        static_cast<UINT>(kFeatureLevels.size()), D3D11_SDK_VERSION, &device_,
        nullptr, &imm_ctx_);
    if (FAILED(hr) || !device_ || !imm_ctx_) {
      LOG(WARNING) << "[zan-gpu-win] D3D11CreateDevice failed hr=0x" << std::hex
                   << static_cast<unsigned long>(hr) << std::dec;
      imm_ctx_.Reset();
      device_.Reset();
      active.clear();
      return false;
    }

    gpu_ = api_->create(device_.Get(), imm_ctx_.Get(), epoch);
    if (!gpu_) {
      LOG(WARNING) << "[zan-gpu-win] zan_gpu_v1::create failed";
      imm_ctx_.Reset();
      device_.Reset();
      active.clear();
      return false;
    }
    epoch_ = epoch;
    luid_ = host_luid;
    LOG(INFO) << "[zan-gpu-win] started replay device epoch=" << epoch_
              << " luid=" << luid_.HighPart << ":" << luid_.LowPart;
    return true;
  }

  bool Draw(const mojom::ZanFrame& f, ZanLease key, Client& client) {
    const auto& box = f.mailbox;
    if (!slots_.Available(box) || !f.packet.IsValid() || !f.packet.GetSize() ||
        f.packet.GetSize() > ZAN_MAX_FRAME) {
      return false;
    }
    auto bytes = f.packet.Map();
    auto write = factory_->ProduceZanD3D11(box);
    if (!bytes.IsValid() || !write || !Start(key.epoch)) {
      LOG(WARNING) << "[zan-gpu-win] Draw precondition failed bytes="
                   << bytes.IsValid() << " write=" << !!write
                   << " epoch=" << key.epoch;
      return false;
    }
    bool encode_called = false;
    if (!write->Begin(device_, [&](ID3D11Texture2D* target) {
          encode_called = true;
          return api_->encode(gpu_, key, imm_ctx_.Get(), target,
                              bytes.GetMemoryAs<uint8_t>(), bytes.size());
        })) {
      const bool lost = IsGpuLost();
      if (lost || !encode_called) {
        Forget(box);
        if (lost) {
          TearDownGpu(/*keep_unleased_mailboxes=*/true);
        }
        client->Done(false, false, std::nullopt);
        return true;
      }
      // Ordinary encode failure (IV_LIMIT / IV_NO_SPACE / IV_NEED_FULL): keep
      // the D3D11 device and mailbox slot alive, and send an engaged optional
      // (possibly empty) so the browser distinguishes device-preserving failure
      // from device/backing loss (`std::nullopt`).
      client->Done(false, false,
                   TakeReport().value_or(std::vector<uint8_t>{}));
      return true;
    }
    imm_ctx_->Flush();
    const bool completed = !IsGpuLost();
    // D3D11 wire v2 host contract (iv_gpu.h:69-79): take pending reports after
    // iv_gpu_encode AND again after iv_gpu_retire, preserving take order.
    std::optional<std::vector<uint8_t>> encode_report =
        completed ? TakeReport() : std::nullopt;
    slots_.Add(box, Slot{key, std::move(write), std::move(client)});
    // D3D11 immediate-context replay + Flush() + EndAccessD3D fence signal
    // complete synchronously on the GPU sequence.
    bool retired_ok = false;
    const bool retired = slots_.Finish(
        box, completed,
        [this, &retired_ok](ZanLease k) {
          const bool ok = api_ && gpu_ && api_->retire(gpu_, k);
          retired_ok = ok && !IsGpuLost();
          return retired_ok;
        },
        [this](uint32_t surface) { return api_->settling(gpu_, surface); },
        [this, completed, &retired_ok,
         &encode_report]() -> std::optional<std::vector<uint8_t>> {
          if (!completed || !retired_ok || IsGpuLost()) {
            return std::nullopt;
          }
          std::optional<std::vector<uint8_t>> retire_report = TakeReport();
          if (encode_report && retire_report) {
            encode_report->insert(encode_report->end(), retire_report->begin(),
                                  retire_report->end());
            return std::move(encode_report);
          }
          return retire_report ? std::move(retire_report)
                               : std::move(encode_report);
        });
    if (!completed || !retired || IsGpuLost()) {
      TearDownGpu(/*keep_unleased_mailboxes=*/true);
    }
    return true;
  }

  std::optional<std::vector<uint8_t>> TakeReport() {
    if (!take_report_ || !gpu_ || IsGpuLost()) {
      return std::nullopt;
    }
    std::vector<uint8_t> bytes(ZAN_MAX_REPORT);
    const size_t n = take_report_(gpu_, bytes.data(), bytes.size());
    bytes.resize(std::min(n, bytes.size()));
    if (bytes.empty()) {
      return std::nullopt;
    }
    return bytes;
  }

  const raw_ptr<SharedContextState> context_;
  const raw_ptr<SharedImageFactory> factory_;
  ZanSubmissions<Mailbox, Slot> slots_;
  uint64_t epoch_ = 0;
  uint64_t retired_epoch_ = 0;
  LUID luid_ = {};
  raw_ptr<const ZanGpuApi> api_ = nullptr;
  size_t (*take_report_)(void*, uint8_t*, size_t) = nullptr;
  ZanGpuDeviceLostFn device_lost_fn_ = nullptr;
  raw_ptr<void> gpu_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> imm_ctx_;
};

}  // namespace

void ZanGpuService::PreloadWindowsDll() {
  (void)LoadApi();
}

std::unique_ptr<ZanGpuService> ZanGpuService::Create(
    SharedContextState* context,
    SharedImageFactory* factory) {
  return std::make_unique<Service>(context, factory);
}

}  // namespace gpu
