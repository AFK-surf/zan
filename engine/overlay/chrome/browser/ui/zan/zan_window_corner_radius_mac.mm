#include "chrome/browser/ui/zan/zan_window_corner_radius.h"

#import <Cocoa/Cocoa.h>

// Allow hosts built with older SDKs to use the public macOS 27 API.
#ifndef __MAC_27_0
@protocol ZanViewCornerRadii
@property(readonly) CGFloat topLeft;
@end
@interface NSView (ZanWindowCorners)
@property(readonly) NSObject<ZanViewCornerRadii>* effectiveCornerRadii;
@end
#endif

namespace zan {

std::optional<double> SystemWindowCornerRadius(gfx::NativeWindow window) {
  NSWindow* ns_window = window.GetNativeNSWindow();
  if (!ns_window) {
    return std::nullopt;
  }
  if (@available(macOS 27, *)) {
    // The full-size content view has the frame's four equal radii, even
    // when its backing layer reports a zero cornerRadius.
    NSView* content = ns_window.contentView;
    if ([content respondsToSelector:@selector(effectiveCornerRadii)]) {
      if (auto* radii = content.effectiveCornerRadii) {
        return radii.topLeft;
      }
    }
  }
  return std::nullopt;
}

}  // namespace zan
