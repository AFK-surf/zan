#ifndef GPU_IPC_SERVICE_ZAN_ZAN_GPU_SERVICE_H_
#define GPU_IPC_SERVICE_ZAN_ZAN_GPU_SERVICE_H_

#include "build/build_config.h"
#include "gpu/ipc/common/gpu_channel.mojom.h"

namespace gpu {
class SharedContextState;
class SharedImageFactory;

class ZanGpuService {
 public:
#if BUILDFLAG(IS_WIN)
  static void PreloadWindowsDll();
#endif
  static std::unique_ptr<ZanGpuService> Create(SharedContextState* context,
                                               SharedImageFactory* factory);
  virtual ~ZanGpuService() = default;
  virtual void Register(const Mailbox& mailbox) = 0;
  virtual void Forget(const Mailbox& mailbox) = 0;
  virtual void Submit(mojom::ZanFramePtr frame) = 0;
};
}  // namespace gpu

#endif
