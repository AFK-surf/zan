#include "gpu/command_buffer/service/shared_image/zan/zan_metal.h"

#include "gpu/command_buffer/service/shared_image/compound_image_backing.h"
#include "gpu/command_buffer/service/shared_image/iosurface_image_backing.h"
#include "gpu/command_buffer/service/shared_image/zan/zan_target.h"

namespace gpu {
ZanMetalWrite::~ZanMetalWrite() {
  CHECK(!surface_);
}

bool ZanMetalWrite::Begin(void* buffer, base::FunctionRef<bool(void*)> encode) {
  CHECK(!surface_);
  auto* compound = static_cast<CompoundImageBacking*>(backing());
  IOSurfaceImageBacking* inner;
  {
    CompoundImageBacking::AutoLock lock(compound);
    if (compound->elements_.size() != 1)
      return false;
    auto* only = compound->elements_.front().GetBacking();
    if (!only || only->GetType() != SharedImageBackingType::kIOSurface)
      return false;
    inner = static_cast<IOSurfaceImageBacking*>(only);
  }
  if (!compound->NotifyBeginAccess(inner, AccessMode::kWrite,
                                   SharedImageAccessStream::kSkia))
    return false;

  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)buffer;
  {
    IOSurfaceImageBacking::AutoLock lock(inner);
    if (!inner->purgeable_ && inner->BeginAccess(false)) {
      surface_ = inner;
      inner->WaitForCommandsToBeScheduled(cb.device);
      for (auto& [event, value] : inner->exclusive_shared_events_)
        [cb encodeWaitForEvent:event.get() value:value];
      for (auto& [event, value] : inner->non_exclusive_shared_events_)
        [cb encodeWaitForEvent:event.get() value:value];
    }
  }
  if (!surface_) {
    compound->NotifyEndAccess(inner, AccessMode::kWrite);
    return false;
  }

  base::apple::scoped_nsprotocol<id<MTLTexture>> target(
      ZanTarget(cb.device, inner->io_surface_.get()));
  base::apple::scoped_nsprotocol<id<MTLSharedEvent>> event([cb.device newSharedEvent]);
  if (!target || !event || !encode((__bridge void*)target.get())) {
    End(false);
    return false;
  }
  signal_ = gfx::MTLSharedEventFence(event.get(), 1);
  [cb encodeSignalEvent:signal_.GetSharedEvent() value:1];
  return true;
}

// Keep write access exclusive through scheduling and completion. On failure
// the mailbox is discarded, never exported with an unsignalled dependency.
void ZanMetalWrite::End(bool completed) {
  auto* inner = surface_.get();
  {
    IOSurfaceImageBacking::AutoLock lock(inner);
    if (completed) {
      inner->exclusive_shared_events_.clear();
      inner->non_exclusive_shared_events_.clear();
      inner->AddSharedEventForEndAccess(signal_.GetSharedEvent(), 1, false);
      inner->SetClearedInternal();
    } else {
      inner->SetClearedRectInternal(gfx::Rect());
    }
    inner->EndAccess(false);
  }
  static_cast<CompoundImageBacking*>(backing())->NotifyEndAccess(
      inner, AccessMode::kWrite);
  surface_ = nullptr;
}
}  // namespace gpu
