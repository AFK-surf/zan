#include "gpu/ipc/service/zan/zan_gpu_service.h"

#import <Metal/Metal.h>
#include "skia/buildflags.h"
#if BUILDFLAG(SKIA_USE_DAWN)
#include <dawn/native/MetalBackend.h>
#endif
#include <dlfcn.h>

#include <atomic>
#include <map>
#include <set>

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
#include "mojo/public/cpp/bindings/remote.h"

namespace gpu {
namespace {
using Client = mojo::Remote<mojom::ZanFrameClient>;

// The renderer is process-wide. A replacement browser channel must wait for
// the previous context to drain before allocating another queue.
std::atomic_flag active;

#if BUILDFLAG(SKIA_USE_DAWN)
const ZanGpuApi* LoadApi() {
  static const ZanGpuApi* api = []() -> const ZanGpuApi* {
    auto path = base::apple::OuterBundlePath().AppendASCII(
        "Contents/Frameworks/libzan_invar_gpu.dylib");
    void* handle = dlopen(path.value().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle)
      return nullptr;
    auto get = reinterpret_cast<const ZanGpuApi* (*)()>(
        dlsym(handle, "zan_gpu_v1"));
    return get ? get() : nullptr;
  }();
  return api;
}

#endif

struct Slot {
  ZanLease key;
  std::unique_ptr<ZanMetalWrite> write;
  id<MTLCommandBuffer> buffer;
  Client client;
  std::shared_ptr<std::atomic_bool> scheduled;
  bool cancelled = false;
};

class Service final : public ZanGpuService,
                      public SharedContextState::ContextLostObserver {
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
    for (auto& [box, slot] : slots_) {
      if (slot.write) {
        [slot.buffer waitUntilCompleted];
        slot.write->End(false);
      }
      CHECK(api_->retire(gpu_, slot.key));
    }
    slots_.clear();
    owned_.clear();
    if (gpu_) {
      CHECK(api_->destroy(gpu_.ExtractAsDangling()));
      queue_ = nil;
      active.clear();
    }
  }

  void Register(const Mailbox& box) override { owned_.insert(box); }

  void Forget(const Mailbox& box) override {
    owned_.erase(box);
    auto it = slots_.find(box);
    if (it != slots_.end() && !it->second.write)
      Release(box, it->second.key);
  }

  void Submit(mojom::ZanFramePtr f) override {
    Client client(std::move(f->client));
    ZanLease key{f->epoch, f->generation, f->serial, f->surface, f->slot};
    if (context_->context_lost() || !key.epoch || (gpu_ && key.epoch != epoch_)) {
      client->Done(false, false);
      return;
    }
    switch (f->action) {
      case mojom::ZanFrameAction::kUnbind:
        client->Done(gpu_ && api_->unbind(gpu_, key), false);
        return;
      case mojom::ZanFrameAction::kRelease:
        client->Done(Release(f->mailbox, key), false);
        return;
      case mojom::ZanFrameAction::kDraw:
        if (!Draw(*f, key, client))
          client->Done(false, false);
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
    id<MTLDevice> device =
        dawn::native::metal::GetMTLDevice(provider->GetDevice().Get());
    api_ = LoadApi();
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
    if (!owned_.contains(box) || slots_.contains(box) || !f.packet.IsValid() ||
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
      owned_.erase(box);
      return false;
    }
    auto scheduled = std::make_shared<std::atomic_bool>(false);
    slots_.emplace(box, Slot{key, std::move(write), cb, std::move(client), scheduled});
    [cb addScheduledHandler:^(id<MTLCommandBuffer>) {
      scheduled->store(true);
    }];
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
    auto& slot = slots_.at(box);
    bool ok = owned_.contains(box) && slot.scheduled->load() &&
              slot.buffer.status == MTLCommandBufferStatusCompleted;
    slot.write->End(ok);
    slot.write.reset();
    bool deliver = ok && !slot.cancelled && slot.client.is_connected();
    slot.cancelled = false;
    slot.client->Done(deliver, deliver && api_->settling(gpu_, slot.key.surface));
    slot.client.reset();
    if (!ok) {
      Forget(box);
    } else if (!deliver) {
      Release(box, slot.key);
    }
  }

  bool Release(const Mailbox& box, ZanLease key) {
    auto it = slots_.find(box);
    if (it == slots_.end() || it->second.key != key || it->second.cancelled)
      return false;
    if (it->second.write) {
      it->second.cancelled = true;
      return true;
    }
    if (!api_->retire(gpu_, key))
      return false;
    slots_.erase(it);
    return true;
  }

  const raw_ptr<SharedContextState> context_;
  const raw_ptr<SharedImageFactory> factory_;
  std::set<Mailbox> owned_;
  std::map<Mailbox, Slot> slots_;
  uint64_t epoch_ = 0;
  raw_ptr<const ZanGpuApi> api_;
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
