#include "gpu/ipc/common/zan/zan_ui_features.h"

#include "base/feature_list.h"

namespace gpu {
namespace {

BASE_FEATURE(kZanSidebarGPU, "ZanSidebarGPU", base::FEATURE_DISABLED_BY_DEFAULT);
BASE_FEATURE(kZanInvarGPU, "ZanInvarGPU", base::FEATURE_DISABLED_BY_DEFAULT);

}  // namespace

bool ZanUIEnabled() {
  return ZanAllSurfacesEnabled() || base::FeatureList::IsEnabled(kZanSidebarGPU);
}

bool ZanAllSurfacesEnabled() {
  return base::FeatureList::IsEnabled(kZanInvarGPU);
}

}  // namespace gpu
