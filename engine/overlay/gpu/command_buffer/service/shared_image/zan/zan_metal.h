#ifndef GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_ZAN_ZAN_METAL_H_
#define GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_ZAN_ZAN_METAL_H_

#include "gpu/command_buffer/service/shared_image/shared_image_representation.h"

namespace gpu {
class IOSurfaceImageBacking;

class GPU_GLES2_EXPORT ZanMetalWrite final : public SharedImageRepresentation {
 public:
  using SharedImageRepresentation::SharedImageRepresentation;
  ~ZanMetalWrite() override;
  bool Begin(void* buffer, base::FunctionRef<bool(void*)> encode);
  void End(bool completed);

 private:
  gfx::MTLSharedEventFence signal_;
  raw_ptr<IOSurfaceImageBacking> surface_ = nullptr;
};
}  // namespace gpu

#endif
