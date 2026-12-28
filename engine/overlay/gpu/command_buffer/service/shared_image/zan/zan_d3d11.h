#ifndef GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_ZAN_ZAN_D3D11_H_
#define GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_ZAN_ZAN_D3D11_H_

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include "base/functional/function_ref.h"
#include "base/memory/raw_ptr.h"
#include "gpu/command_buffer/service/shared_image/shared_image_representation.h"
#include "gpu/gpu_gles2_export.h"

namespace gpu {
class D3DImageBacking;

class GPU_GLES2_EXPORT ZanD3D11Write final : public SharedImageRepresentation {
 public:
  using SharedImageRepresentation::SharedImageRepresentation;
  ~ZanD3D11Write() override;

  bool Begin(Microsoft::WRL::ComPtr<ID3D11Device> device,
             base::FunctionRef<bool(ID3D11Texture2D*)> encode);
  void End(bool completed);

 private:
  raw_ptr<D3DImageBacking> d3d_backing_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D11Device> access_device_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> target_;
};
}  // namespace gpu

#endif  // GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_ZAN_ZAN_D3D11_H_
