#include "gpu/ipc/service/zan/zan_gpu_service.h"

#import <Metal/Metal.h>
#include "skia/buildflags.h"
#if BUILDFLAG(SKIA_USE_DAWN)
#include <dawn/native/MetalBackend.h>
#endif
#include <dlfcn.h>

#include <atomic>
#include <optional>
#include <vector>

#include "base/apple/bundle_locations.h"
#include "base/memory/weak_ptr.h"
#include "base/task/bind_post_task.h"
#if BUILDFLAG(SKIA_USE_DAWN)
#include "gpu/command_buffer/service/dawn_context_provider.h"
#endif
#include "gpu/command_buffer/service/shared_context_state.h"
#include "gpu/command_buffer/service/shared_image/shared_image_factory.h"
#include "gpu/command_buffer/service/shared_image/zan/zan_metal.h"
#include "gpu/ipc/service/zan/zan_gpu_api.h"
#include "gpu/ipc/service/zan/zan_submissions.h"
#include "mojo/public/cpp/bindings/remote.h"

namespace gpu {
namespace {
using Client = mojo::Remote<mojom::ZanFrameClient>;

// The renderer is process-wide. A replacement browser channel must wait for
// the previous context to drain before allocating another queue.
std::atomic_flag active;

#if BUILDFLAG(SKIA_USE_DAWN)
struct Api {
  raw_ptr<const ZanGpuApi> calls = nullptr;
  // Null for a library with `zan_gpu_v1` alone: its device makes no reports.
  size_t (*take_report)(void* gpu, uint8_t* dst, size_t capacity) = nullptr;
};

Api LoadApi() {
  static const Api api = []() -> Api {
    auto path = base::apple::OuterBundlePath().AppendASCII(
        "Contents/Frameworks/libzan_invar_gpu.dylib");
    void* handle = dlopen(path.value().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle)
      return {};
    if (auto get2 = reinterpret_cast<const ZanGpuApi2* (*)()>(
            dlsym(handle, "zan_gpu_v2"))) {
      const ZanGpuApi2* v2 = get2();
      if (v2 && v2->struct_size >= sizeof(ZanGpuApi2) && v2->take_report)
        return {&v2->calls, v2->take_report};
    }
    auto get = reinterpret_cast<const ZanGpuApi* (*)()>(
        dlsym(handle, "zan_gpu_v1"));
    return {get ? get() : nullptr, nullptr};
  }();
  return api;
}

#endif

struct Slot {
  ZanLease key;
  std::unique_ptr<ZanMetalWrite> write;
  id<MTLCommandBuffer> buffer;
  Client client;
  bool cancelled = false;
};

class Service final : public ZanGpuService,
                      public SharedContextState::ContextLostObserver {
  auto Retire() {
    return [this](ZanLease key) { return api_->retire(gpu_, key); };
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
    weak_.InvalidateWeakPtrs();
    // Only drain on GPU sequence teardown, never on a browser thread.
    CHECK(slots_.Drain(Retire(), [](Slot& slot) {
      [slot.buffer waitUntilCompleted];
    }));
    if (gpu_) {
      CHECK(api_->destroy(gpu_.ExtractAsDangling()));
      queue_ = nil;
      active.clear();
    }
  }

  void Register(const Mailbox& box) override { slots_.Register(box); }

  void Forget(const Mailbox& box) override {
    slots_.Forget(box);
  }

  void Submit(mojom::ZanFramePtr f) override {
    Client client(std::move(f->client));
    ZanLease key{f->epoch, f->generation, f->serial, f->surface, f->slot};
    if (context_->context_lost() || !key.epoch || (gpu_ && key.epoch != epoch_)) {
      client->Done(false, false, std::nullopt);
      return;
    }
    switch (f->action) {
      case mojom::ZanFrameAction::kUnbind:
        client->Done(gpu_ && api_->unbind(gpu_, key), false, std::nullopt);
        return;
      case mojom::ZanFrameAction::kRelease:
        client->Done(slots_.Release(f->mailbox, key), false, std::nullopt);
        return;
      case mojom::ZanFrameAction::kDraw:
        if (!Draw(*f, key, client))
          client->Done(false, false, std::nullopt);
        return;
    }
  }

 private:
  bool Start(uint64_t epoch) {
#if BUILDFLAG(SKIA_USE_DAWN)
    if (gpu_)
      return true;
    if (!context_->IsGraphiteDawnMetal() || !context_->dawn_context_provider())
      return false;
    auto* provider = context_->dawn_context_provider();
    if (!provider->GetDevice())
      return false;
    id<MTLDevice> device =
        dawn::native::metal::GetMTLDevice(provider->GetDevice().Get());
    const Api api = LoadApi();
    api_ = api.calls;
    take_report_ = api.take_report;
    if (!api_ || !device || active.test_and_set())
      return false;
    queue_ = [device newCommandQueue];
    gpu_ = api_->create((__bridge void*)device, (__bridge void*)queue_, epoch);
    if (!gpu_) {
      queue_ = nil;
      active.clear();
      return false;
    }
    epoch_ = epoch;
    return true;
#else
    return false;
#endif
  }

  bool Draw(const mojom::ZanFrame& f, ZanLease key, Client& client) {
    const auto& box = f.mailbox;
    if (!slots_.Available(box) || !f.packet.IsValid() ||
        !f.packet.GetSize() || f.packet.GetSize() > ZAN_MAX_FRAME)
      return false;
    auto bytes = f.packet.Map();
    auto write = factory_->ProduceZanMetal(box);
    if (!bytes.IsValid() || !write || !Start(key.epoch))
      return false;
    id<MTLCommandBuffer> cb = [queue_ commandBuffer];
    if (!cb || !write->Begin((__bridge void*)cb, [&](void* target) {
          return api_->encode(gpu_, key, (__bridge void*)cb, target,
                              bytes.GetMemoryAs<uint8_t>(), bytes.size());
        })) {
      Forget(box);
      return false;
    }
    slots_.Add(box, Slot{key, std::move(write), cb, std::move(client)});
    __block auto done = base::BindPostTaskToCurrentDefault(
        base::BindOnce(&Service::Finish, weak_.GetWeakPtr(), box));
    [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
      std::move(done).Run();
    }];
    [cb commit];
    return true;
  }

  // The deferred token orders submission only. Only Done(true) authorizes
  // sampling. Neither completion nor consumer release is a presentation.
  void Finish(Mailbox box) {
    CHECK(slots_.Finish(
        box,
        [](const Slot& slot) {
          return slot.buffer.status == MTLCommandBufferStatusCompleted;
        },
        Retire(),
        [this](uint32_t surface) { return api_->settling(gpu_, surface); },
        [this] { return TakeReport(); }));
  }

  std::optional<std::vector<uint8_t>> TakeReport() {
    if (!take_report_ || !gpu_)
      return std::nullopt;
    std::vector<uint8_t> bytes(ZAN_MAX_REPORT);
    bytes.resize(take_report_(gpu_, bytes.data(), bytes.size()));
    if (bytes.empty())
      return std::nullopt;
    return bytes;
  }

  const raw_ptr<SharedContextState> context_;
  const raw_ptr<SharedImageFactory> factory_;
  ZanSubmissions<Mailbox, Slot> slots_;
  uint64_t epoch_ = 0;
  raw_ptr<const ZanGpuApi> api_;
  size_t (*take_report_)(void*, uint8_t*, size_t) = nullptr;
  raw_ptr<void> gpu_;
  id<MTLCommandQueue> queue_ = nil;
  base::WeakPtrFactory<Service> weak_{this};
};
}  // namespace

std::unique_ptr<ZanGpuService> ZanGpuService::Create(SharedContextState* context,
                                                    SharedImageFactory* factory) {
  return std::make_unique<Service>(context, factory);
}
}  // namespace gpu
