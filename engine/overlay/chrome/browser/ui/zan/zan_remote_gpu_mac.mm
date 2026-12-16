#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"

#import <Foundation/Foundation.h>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <utility>

#include "base/apple/bundle_locations.h"
#include "base/logging.h"
#include "base/memory/read_only_shared_memory_region.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "components/viz/common/gpu/context_lost_observer.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "components/viz/common/resources/transferable_resource.h"
#include "content/public/browser/gpu_utils.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "gpu/command_buffer/client/shared_image_interface.h"
#include "gpu/ipc/client/gpu_channel_host.h"
#include "gpu/ipc/common/gpu_channel.mojom.h"
#include "gpu/ipc/common/zan/zan_ui_features.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/compositor/layer_with_external_texture.h"
#include "ui/gfx/geometry/size_conversions.h"
#include "ui/views/controls/native/native_view_host.h"

namespace zan {
namespace {

uint32_t EnabledKinds() {
  if (!gpu::ZanUIEnabled())
    return 0;
  // Add a kind here only when its Views host has migrated.
  constexpr uint32_t kMigrated =
      ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY | ZAN_REMOTE_LITTLE_ZAN |
      ZAN_REMOTE_NTP;
  return gpu::ZanAllSurfacesEnabled() ? kMigrated : ZAN_REMOTE_SIDEBAR;
}

using Action = gpu::mojom::ZanFrameAction;
using Lease = ZanRemoteLease;
using Image = scoped_refptr<gpu::ClientSharedImage>;

struct Reply {
  Lease key;
  Action action;
};

struct Slot {
  Image image;
  gpu::SyncToken token;
  uint8_t shade = 0;
};

struct Surface {
  ui::LayerWithExternalTexture layer;
  gfx::Size layout;
  gfx::Rect target;
  std::array<std::unique_ptr<ui::LayerSolidColor>, 4> surround;
  float scale = 0;
  bool dirty = true;
  bool visible = false;
  bool unbinding = false;
  Lease binding = {};
  RemoteFlow<base::ReadOnlySharedMemoryRegion> flow;
  int outstanding = 0;
  std::array<Slot, 3> slots;

  void Clear() {
    surround = {};
    layer.ClearTexture();
  }

  void Shade(uint8_t alpha) {
    if (!alpha || target == gfx::Rect(layout)) {
      surround = {};
      return;
    }
    // The texture already contains the dimmer behind its glass.
    const std::array<gfx::Rect, 4> bands = {
        gfx::Rect(0, 0, layout.width(), target.y()),
        gfx::Rect(0, target.bottom(), layout.width(), layout.height() - target.bottom()),
        gfx::Rect(0, target.y(), target.x(), target.height()),
        gfx::Rect(target.right(), target.y(), layout.width() - target.right(), target.height())};
    for (size_t i = 0; i < bands.size(); ++i) {
      auto& band = surround[i];
      if (!band) {
        band = std::make_unique<ui::LayerSolidColor>();
        layer.parent()->Add(band.get());
        layer.parent()->StackBelow(band.get(), &layer);
      }
      band->SetBounds(bands[i]);
      band->SetColor(SkColor4f{0, 0, 0, alpha / 255.0f});
    }
  }
};

class RemoteHost final : public gpu::mojom::ZanFrameClient,
                      public gpu::GpuChannelLostObserver,
                      public viz::ContextLostObserver {
 public:
  static RemoteHost& Get() {
    static base::NoDestructor<RemoteHost> instance;
    return *instance;
  }

  const ZanRemoteApi* Start(uint32_t kinds) {
    auto path = base::apple::OuterBundlePath().AppendASCII(
        "Contents/Frameworks/libzan_remote.dylib");
    void* library = dlopen(path.value().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
      LOG(ERROR) << "RemoteHost library: " << dlerror();
      return nullptr;
    }
    auto get = reinterpret_cast<const ZanRemoteApi* (*)()>(
        dlsym(library, "zan_remote_v1"));
    auto* api = get ? get() : nullptr;
    if (!api || !api->start(this, Wake, Packet, epoch_, kinds))
      return nullptr;
    api_ = api;
    replies_.set_disconnect_handler(
        base::BindRepeating(&RemoteHost::Lost, base::Unretained(this)));
    return api;
  }

  void Sync(int id, views::NativeViewHost* host, int radius) {
    if (!api_ || id <= 0)
      return;
    auto& s = surfaces_[id];
    auto* parent = host ? host->layer() : nullptr;
    if (parent != s.layer.parent()) {
      if (auto* old = s.layer.parent()) {
        s.dirty = true;
        old->Remove(&s.layer);
        s.Clear();
      }
      if (parent) {
        parent->Add(&s.layer);
        s.layer.SetFillsBoundsOpaquely(false);
      }
      s.dirty = true;
    }
    gfx::Size size = host ? host->size() : gfx::Size();
    if (size != s.layout) {
      s.layout = size;
      s.target = gfx::Rect(size);
      s.dirty = true;
    }
    s.layer.SetRoundedCornerRadius(gfx::RoundedCornersF(std::max(0, radius)));
    if (s.dirty || s.visible != s.layer.IsVisible())
      Schedule();
  }

 private:
  static void Wake(void* context) {
    static_cast<RemoteHost*>(context)->Schedule();
  }

  void Schedule(int delay = 8) {
    if (!delay || !timer_.IsRunning())
      timer_.Start(FROM_HERE, base::Milliseconds(delay), this, &RemoteHost::Tick);
  }

  void Tick() {
    bool can_tick = false;
    for (auto it = surfaces_.begin(); it != surfaces_.end();) {
      auto& [id, s] = *it;
      auto* compositor = s.layer.GetCompositor();
      bool mounted = s.layer.parent() && !s.layout.IsEmpty();
      bool show = mounted && compositor && s.layer.IsVisible();

      if (show != s.visible) {
        s.visible = show;
        s.dirty = true;
      }
      if (show && !provider_) {
        provider_ = compositor->context_factory()->SharedMainThreadRasterContextProvider();
        if (provider_)
          provider_->AddObserver(this);
      }
      if (s.scale != s.layer.device_scale_factor() || !mounted)
        s.dirty = true;
      if (s.dirty) {
        s.flow.DiscardPending([this](Lease key) { api_->retire(key, 1); });
        // Without damage Viz can retain the last image until the window closes.
        if (show && s.layer.HasTransferableResource())
          compositor->ScheduleFullRedraw();
        s.Clear();
        if (s.outstanding || s.unbinding) {
          ++it;
          continue;
        }
        if (s.binding.serial) {
          s.unbinding = true;
          Send(s, Action::kUnbind, s.binding, {});
        } else if (!s.layer.parent()) {
          it = surfaces_.erase(it);
          continue;
        } else if (show) {
          s.scale = s.layer.device_scale_factor();
          s.layer.SetBounds(s.target);
          const auto& t = s.target;
          s.dirty = t == gfx::Rect(s.layout)
                        ? !api_->resize(id, t.width(), t.height(), s.scale)
                        : !api_->resize_region(id, s.layout.width(), s.layout.height(),
                                               s.scale, {t.x(), t.y(), t.width(), t.height(), 0});
        }
      }
      can_tick |= show && !s.dirty && !s.flow.busy();
      ++it;
    }
    if (!can_tick)
      return;
    if (!channel_) {
      if (!connecting_) {
        connecting_ = true;
        content::GetGpuChannelEstablishFactory()->EstablishGpuChannel(
            base::BindOnce(&RemoteHost::Connected, base::Unretained(this), epoch_));
      }
      return;
    }
    if (channel_->IsLost()) {
      Lost();
      return;
    }
    api_->tick(NSProcessInfo.processInfo.systemUptime * 1000);
    for (auto key : std::exchange(skipped_, {}))
      api_->retire(key, 0);
  }

  void Connected(uint64_t epoch, scoped_refptr<gpu::GpuChannelHost> channel) {
    if (epoch != epoch_)
      return;
    connecting_ = false;
    if (!channel || !channel->AddObserverIfNotAlreadyLost(this)) {
      Schedule(200);
      return;
    }
    channel_ = std::move(channel);
    images_ = channel_->CreateClientSharedImageInterface();
    Schedule();
  }

  void OnGpuChannelLost() override {
    ui_->PostTask(FROM_HERE, base::BindOnce([] {
      auto& host = Get();
      if (host.channel_ && host.channel_->IsLost())
        host.Lost();
    }));
  }

  void OnContextLost() override { Lost(); }

  void Lost() {
    ++epoch_;
    if (provider_) {
      provider_->RemoveObserver(this);
      provider_.reset();
    }
    if (channel_)
      channel_->RemoveObserver(this);
    replies_.Clear();
    connecting_ = false;
    for (auto& [id, s] : surfaces_) {
      s.Clear();
      s.binding = {};
      s.slots = {};
      s.flow = {};
      s.outstanding = 0;
      s.dirty = true;
      s.unbinding = false;
    }
    images_.reset();
    channel_.reset();
    CHECK(api_->restart(epoch_));
    VLOG(1) << "RemoteHost channel lost. Replay epoch=" << epoch_;
    Schedule(100);
  }

  static int Packet(void* context, Lease key, void* data, uint32_t flags) {
    NSData* bytes = (__bridge NSData*)data;
    size_t size = bytes.length;
    auto& self = *static_cast<RemoteHost*>(context);
    auto it = self.surfaces_.find(key.surface);
    if (it == self.surfaces_.end() || it->second.dirty ||
        !it->second.visible || !it->second.layer.IsVisible()) {
      if (it != self.surfaces_.end())
        it->second.dirty = true;
      self.skipped_.push_back(key);
      return 1;
    }
    auto& s = it->second;
    if (key.epoch != self.epoch_ || key.slot >= s.slots.size() ||
        !bytes || !size || size > 8 * 1024 * 1024)
      return 0;
    const auto region = self.api_->region(key.surface);
    gfx::Rect target(s.layout);
    if (region.width) {
      target = gfx::Rect(region.x, region.y, region.width, region.height);
      if (target.IsEmpty() || !gfx::Rect(s.layout).Contains(target))
        return self.Reject(s);
    }
    if (target != s.target) {
      // The first layout (or a changed card) is CPU-only. Rebind before
      // allocating an image. No packet can cross the generation boundary.
      s.target = target;
      s.dirty = true;
      self.skipped_.push_back(key);
      self.Schedule(0);
      return 1;
    }
    auto packet = base::ReadOnlySharedMemoryRegion::Create(size);
    if (!packet.IsValid())
      return self.Reject(s);
    [bytes getBytes:packet.mapping.data() length:size];
    auto& slot = s.slots[key.slot];
    slot.shade = region.shade;
    if (!slot.image) {
      gpu::SharedImageInfo info(viz::SinglePlaneFormat::kBGRA_8888,
          gfx::ScaleToCeiledSize(s.target.size(), s.scale), gfx::ColorSpace::CreateSRGB(),
          kTopLeft_GrSurfaceOrigin, kPremul_SkAlphaType,
          gpu::SHARED_IMAGE_USAGE_DISPLAY_READ | gpu::SHARED_IMAGE_USAGE_WEBGPU_WRITE,
          gpu::kZanUISharedImage);
      slot.image = self.images_->CreateSharedImage(info, gpu::kNullSurfaceHandle);
      if (!slot.image)
        return self.Reject(s);
      slot.token = slot.image->creation_sync_token();
    }
    VLOG(1) << "RemoteHost packet epoch=" << key.epoch << " flags=" << flags
            << " bytes=" << size << " scale=" << s.scale
            << " target=" << s.target.ToString() << " shade=" << int(slot.shade);
    if (!s.flow.Push(key, flags == 3, std::move(packet.region)))
      return self.Reject(s);
    self.SubmitNext(s);
    return 1;
  }

  int Reject(Surface& s) {
    s.dirty = true;
    Schedule();
    return 0;
  }

  void SubmitNext(Surface& s) {
    if (s.dirty || !s.flow.ready())
      return;
    auto frame = s.flow.Start();
    s.binding = frame.key;
    ++s.outstanding;
    Send(s, Action::kDraw, frame.key, std::move(frame.packet));
  }

  void Send(Surface& s, Action action, Lease key,
            base::ReadOnlySharedMemoryRegion packet) {
    auto& slot = s.slots[key.slot];
    auto f = gpu::mojom::ZanFrame::New();
    f->action = action;
    f->mailbox = slot.image->mailbox();
    f->epoch = key.epoch;
    f->generation = key.generation;
    f->serial = key.serial;
    f->surface = key.surface;
    f->slot = key.slot;
    f->packet = std::move(packet);
    replies_.Add(this, f->client.InitWithNewPipeAndPassReceiver(), Reply{key, action});
    std::vector<gpu::SyncToken> deps;
    if (slot.token.HasData())
      deps.push_back(slot.token);
    slot.token = channel_->SubmitZanFrame(std::move(f), std::move(deps));
    slot.image->UpdateDestructionSyncToken(slot.token);
  }

  void Done(bool success, bool settling) override {
    Reply reply = replies_.current_context();
    replies_.Remove(replies_.current_receiver());
    auto key = reply.key;
    auto token = surfaces_.at(key.surface).slots[key.slot].token;
    if (success && reply.action == Action::kDraw && !token.verified_flush()) {
      // Verification may issue synchronous IPC. Never block the UI on it.
      base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
          base::BindOnce([](scoped_refptr<gpu::SharedImageInterface> images,
                            gpu::SyncToken sync) {
            images->VerifySyncToken(sync);
            return sync;
          }, images_, token),
          base::BindOnce(&RemoteHost::Resolve, base::Unretained(this), reply,
                         true, settling));
      return;
    }
    Resolve(reply, success, settling, token);
  }

  void Resolve(Reply reply, bool success, bool settling, gpu::SyncToken token) {
    auto [key, action] = reply;
    if (key.epoch != epoch_)
      return;
    if (channel_->IsLost()) {
      Lost();
      return;
    }
    auto it = surfaces_.find(key.surface);
    if (it == surfaces_.end() || it->second.binding.generation != key.generation)
      return;
    auto& s = it->second;
    if (action == Action::kDraw && !s.flow.Finish(key))
      return;
    auto& slot = s.slots[key.slot];
    slot.token = token;
    if (action == Action::kUnbind) {
      s.unbinding = false;
      s.binding = {};
      s.slots = {};
    } else if (action == Action::kRelease) {
      --s.outstanding;
      api_->retire(key, !success);
      if (!success)
        s.dirty = true;
    } else {
      if (!success) {
        LOG(ERROR) << "RemoteHost draw rejected epoch=" << epoch_;
        --s.outstanding;
        s.dirty = true;
        api_->retire(key, 1);
      } else if (s.dirty || !s.layer.IsVisible() || !token.verified_flush()) {
        s.dirty = true;
        Send(s, Action::kRelease, key, {});
      } else {
        auto res = viz::TransferableResource::Make(
            slot.image, viz::TransferableResource::ResourceSource::kUI, slot.token);
        res.synchronization_type =
            viz::TransferableResource::SynchronizationType::kGpuCommandsCompleted;
        s.layer.SetTransferableResource(
            res, base::BindOnce(&RemoteHost::Release, base::Unretained(this), key,
                                slot.image), s.target.size());
        s.Shade(slot.shade);
        s.layer.SchedulePaint(gfx::Rect(s.target.size()));
        VLOG(1) << "RemoteHost queued frame epoch=" << epoch_
                << " generation=" << key.generation << " serial=" << key.serial
                << " surface=" << key.surface << " slot=" << key.slot;
        if (settling)
          api_->invalidate(key.surface);
      }
      SubmitNext(s);
    }
    Schedule(s.dirty ? 0 : 8);
  }

  void Release(Lease key, Image image, const gpu::SyncToken& token, bool lost) {
    if (token.HasData())
      image->UpdateDestructionSyncToken(token);
    if (key.epoch != epoch_)
      return;
    auto it = surfaces_.find(key.surface);
    if (it == surfaces_.end() || it->second.binding.generation != key.generation)
      return;
    auto& s = it->second;
    if (lost)
      s.dirty = true;
    s.slots[key.slot].token = token;
    Send(s, Action::kRelease, key, {});
  }

  const scoped_refptr<base::SingleThreadTaskRunner> ui_ =
      base::SingleThreadTaskRunner::GetCurrentDefault();
  raw_ptr<const ZanRemoteApi> api_ = nullptr;
  scoped_refptr<viz::RasterContextProvider> provider_;
  scoped_refptr<gpu::GpuChannelHost> channel_;
  scoped_refptr<gpu::SharedImageInterface> images_;
  mojo::ReceiverSet<gpu::mojom::ZanFrameClient, Reply> replies_;
  std::map<int, Surface> surfaces_;
  std::vector<Lease> skipped_;
  uint64_t epoch_ = 1;
  bool connecting_ = false;
  base::OneShotTimer timer_;
};
}  // namespace

ZanInvarLoader* ZanInvarLoader::Remote() {
  static base::NoDestructor<ZanInvarLoader> loader;
  return loader.get();
}

ZanInvarLoader* ZanInvarLoader::RemoteIfLoaded() {
  return Remote()->is_loaded() ? Remote() : nullptr;
}

ZanInvarLoader* ZanInvarLoader::ForSurface(std::string_view kind) {
  const uint32_t mask = EnabledKinds();
  if (!std::ranges::any_of(kZanRemoteKinds, [kind, mask](const auto& entry) {
        return (mask & entry.bit) && kind == entry.name;
      }))
    return Get();
  auto* loader = Remote();
  if (!loader->attempted_) {
    loader->attempted_ = true;
    if (auto* api = RemoteHost::Get().Start(mask)) {
      loader->capabilities_ = ZAN_INVAR_CAP_OVERLAY_DELTA;
      loader->attach_ = api->attach;
      loader->attach_ex_ = api->attach_ex;
      loader->native_view_ = api->view;
      loader->push_snapshot_ = api->snapshot;
      loader->invoke_reply_ = api->reply;
      loader->set_insets_ = api->insets;
      loader->put_site_icon_ = api->icon;
      loader->detach_ = api->detach;
      if (mask & ZAN_REMOTE_LITTLE_ZAN)
        loader->capabilities_ |= ZAN_INVAR_CAP_LITTLE_ZAN_BAR;
      loader->loaded_ = true;
    }
  }
  return loader;
}

void SyncRemoteLayer(ZanInvarLoader* owner,
                     int id,
                     views::NativeViewHost* host,
                     int radius) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded())
    RemoteHost::Get().Sync(id, host, radius);
}

}  // namespace zan
