#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FLYOUT_FRAME_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FLYOUT_FRAME_H_

namespace gfx {
class Insets;
}
namespace ui {
template <typename T>
struct ClassProperty;
}

namespace zan {
inline constexpr int kZanSinglePageFrameInsetDip = 6;
// Windowed single-page content margins in logical tab-strip coordinates.
extern const ui::ClassProperty<gfx::Insets*>* const kFlyoutFrameInsets;
}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FLYOUT_FRAME_H_
