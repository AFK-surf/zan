#ifndef GPU_IPC_COMMON_ZAN_ZAN_UI_FEATURES_H_
#define GPU_IPC_COMMON_ZAN_ZAN_UI_FEATURES_H_

#include "gpu/ipc/common/gpu_ipc_common_export.h"

namespace gpu {

inline constexpr char kZanUISharedImage[] = "ZanUI";

GPU_IPC_COMMON_EXPORT bool ZanUIEnabled();
GPU_IPC_COMMON_EXPORT bool ZanAllSurfacesEnabled();

}  // namespace gpu

#endif
