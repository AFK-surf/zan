#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_LAYER_FIT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_LAYER_FIT_H_

#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/geometry/transform.h"

namespace zan {

inline void ApplyRemoteFramePixelFit(ui::Layer& layer,
                                     const RemoteFramePixelFit& fit) {
  if (fit.IsIdentity()) {
    layer.SetTransform(gfx::Transform());
    return;
  }
  gfx::Transform transform;
  if (fit.HasOffset()) {
    transform.Translate(static_cast<float>(fit.offset_x),
                        static_cast<float>(fit.offset_y));
  }
  if (fit.HasScale()) {
    transform.Scale(static_cast<float>(fit.scale_x),
                    static_cast<float>(fit.scale_y));
  }
  layer.SetTransform(transform);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_LAYER_FIT_H_
