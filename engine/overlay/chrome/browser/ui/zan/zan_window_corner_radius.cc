#include "chrome/browser/ui/zan/zan_window_corner_radius.h"

namespace zan {

std::optional<double> SystemWindowCornerRadius(gfx::NativeWindow /*window*/) {
  return std::nullopt;
}

}  // namespace zan
