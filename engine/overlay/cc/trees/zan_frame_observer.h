#ifndef CC_TREES_ZAN_FRAME_OBSERVER_H_
#define CC_TREES_ZAN_FRAME_OBSERVER_H_

#include "cc/cc_export.h"

namespace viz {
class CompositorFrame;
class LocalSurfaceId;
}  // namespace viz

namespace cc {
// UI compositors run on the registering thread. Observe only the immutable
// submission here. Presentation feedback arrives separately from Viz.
using ZanFrameObserver = void (*)(const viz::LocalSurfaceId&,
                                  const viz::CompositorFrame&);
CC_EXPORT void SetZanFrameObserver(ZanFrameObserver observer);
}  // namespace cc

#endif
