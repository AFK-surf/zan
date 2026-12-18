#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_CORNER_RADIUS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_CORNER_RADIUS_H_

#include <optional>

#include "ui/gfx/native_ui_types.h"

namespace zan {

// The corner radius (DIP) the system gives `window`'s frame, where the system
// reports one: macOS 27 and later. A square window reports a valid zero.
std::optional<double> SystemWindowCornerRadius(gfx::NativeWindow window);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_CORNER_RADIUS_H_
