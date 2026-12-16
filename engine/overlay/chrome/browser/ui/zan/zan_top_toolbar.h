#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_H_

class BrowserView;
namespace gfx {
class Canvas;
}
namespace views {
class View;
}

namespace zan {

// Called with Chromium's own rounded path and cutouts already clipped.
bool PaintTopToolbarBackground(gfx::Canvas* canvas,
                               const views::View* view,
                               const BrowserView* browser_view);
void ScheduleTopToolbarPaint(BrowserView* browser_view);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_H_
