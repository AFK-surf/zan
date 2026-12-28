#include "gpu/command_buffer/service/shared_image/zan/zan_d3d11.h"

#include <utility>

#include "base/logging.h"
#include "gpu/command_buffer/service/dxgi_shared_handle_manager.h"
#include "gpu/command_buffer/service/shared_image/compound_image_backing.h"
#include "gpu/command_buffer/service/shared_image/d3d_access_object.h"
#include "gpu/command_buffer/service/shared_image/d3d_image_backing.h"
#include "ui/gfx/geometry/rect.h"

namespace gpu {

ZanD3D11Write::~ZanD3D11Write() {
  CHECK(!d3d_backing_);
}

bool ZanD3D11Write::Begin(Microsoft::WRL::ComPtr<ID3D11Device> device,
                          base::FunctionRef<bool(ID3D11Texture2D*)> encode) {
  CHECK(!d3d_backing_);
  if (!device) {
    return false;
  }
  CompoundImageBacking* compound = nullptr;
  D3DImageBacking* inner = nullptr;
  if (backing()->GetType() == SharedImageBackingType::kCompound) {
    compound = static_cast<CompoundImageBacking*>(backing());
    CompoundImageBacking::AutoLock lock(compound);
    if (compound->elements_.size() != 1) {
      LOG(WARNING) << "[zan-d3d11] unexpected compound elements="
                   << compound->elements_.size();
      return false;
    }
    auto* only = compound->elements_.front().GetBacking();
    if (!only || only->GetType() != SharedImageBackingType::kD3D) {
      LOG(WARNING) << "[zan-d3d11] compound inner is not kD3D";
      return false;
    }
    inner = static_cast<D3DImageBacking*>(only);
  } else if (backing()->GetType() == SharedImageBackingType::kD3D) {
    inner = static_cast<D3DImageBacking*>(backing());
  } else {
    LOG(WARNING) << "[zan-d3d11] unsupported backing type";
    return false;
  }
  if (compound && !compound->NotifyBeginAccess(
                      inner, AccessMode::kWrite,
                      SharedImageAccessStream::kSkia)) {
    LOG(WARNING) << "[zan-d3d11] compound NotifyBeginAccess failed";
    return false;
  }

  scoped_refptr<DXGISharedHandleState> shared_handle_state;
  {
    D3DImageBacking::AutoLock lock(inner);
    shared_handle_state = inner->dxgi_shared_handle_state_;
  }
  if (!shared_handle_state) {
    LOG(WARNING) << "[zan-d3d11] missing dxgi_shared_handle_state";
    if (compound) {
      compound->NotifyEndAccess(inner, AccessMode::kWrite);
    }
    return false;
  }
  auto target = shared_handle_state->GetOrCreateD3D11Texture(device);
  if (!target) {
    LOG(WARNING) << "[zan-d3d11] GetOrCreateD3D11Texture failed";
    if (compound) {
      compound->NotifyEndAccess(inner, AccessMode::kWrite);
    }
    return false;
  }
  if (!inner->BeginAccessD3D(D3DAccessObject(device),
                             /*write_access=*/true,
                             /*is_overlay_access=*/false)) {
    LOG(WARNING) << "[zan-d3d11] BeginAccessD3D failed";
    target.Reset();
    if (compound) {
      compound->NotifyEndAccess(inner, AccessMode::kWrite);
    }
    return false;
  }

  d3d_backing_ = inner;
  access_device_ = std::move(device);
  target_ = std::move(target);
  if (!encode(target_.Get())) {
    LOG(WARNING) << "[zan-d3d11] encode failed";
    End(false);
    return false;
  }
  return true;
}

void ZanD3D11Write::End(bool completed) {
  auto* inner = d3d_backing_.get();
  auto device = std::move(access_device_);
  target_.Reset();

  {
    D3DImageBacking::AutoLock lock(inner);
    if (completed) {
      inner->SetClearedInternal();
    } else {
      inner->SetClearedRectInternal(gfx::Rect());
    }
  }
  inner->EndAccessD3D(D3DAccessObject(std::move(device)),
                      /*is_overlay_access=*/false);
  if (backing()->GetType() == SharedImageBackingType::kCompound) {
    static_cast<CompoundImageBacking*>(backing())->NotifyEndAccess(
        inner, AccessMode::kWrite);
  }
  d3d_backing_ = nullptr;
}

}  // namespace gpu
