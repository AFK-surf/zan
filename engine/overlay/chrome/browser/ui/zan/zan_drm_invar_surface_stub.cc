#include "chrome/browser/ui/zan/zan_drm_invar_surface.h"

namespace zan {

bool AttachDrmInvarViewPlatform(void* /*native_parent_view*/,
                                void* /*native_view*/) {
  return false;
}

void PlaceDrmInvarViewPlatform(void* /*native_parent_view*/,
                               void* /*native_view*/,
                               const DrmContainerBounds& /*bounds*/,
                               bool /*visible*/) {}

void DetachDrmInvarViewPlatform(void* /*native_parent_view*/,
                                void* /*native_view*/) {}

}  // namespace zan
