#include "chrome/browser/ui/zan/zan_drm_tab_helper.h"

#include "ui/gfx/native_ui_types.h"

namespace zan {

void* DrmMacNativeViewHandle(gfx::NativeView view) {
  return (__bridge void*)view.GetNativeNSView();
}

}  // namespace zan
