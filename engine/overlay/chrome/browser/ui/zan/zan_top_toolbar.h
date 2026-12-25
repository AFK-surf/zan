#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_H_

#include <optional>

class BrowserView;
class BrowserWindowInterface;
namespace gfx {
class Canvas;
}
namespace views {
class View;
}

namespace zan {

void InstallTopToolbar(views::View* container, BrowserWindowInterface* browser);
views::View* PrepareTopToolbar(views::View* container, bool vertical,
                               bool visible, bool fullscreen,
                               int leading, int trailing,
                               bool defer_insets = false);
views::View* AdjustTopToolbarForCollapsedLeading(views::View* container,
                                                 int browser_leading,
                                                 int browser_trailing);
int TopToolbarHeight(views::View* container, int fallback);
enum class ToolbarHit { kClient, kCaption, kPassThrough };
// No result outside the mounted surface. Chromium retains normal hit testing.
std::optional<ToolbarHit> TopToolbarNonClientHitTest(
    views::View* container, views::View* source, int x, int y);

// Called with Chromium's own rounded path and cutouts already clipped.
bool PaintTopToolbarBackground(gfx::Canvas* canvas,
                               const views::View* view,
                               const BrowserView* browser_view);
void ScheduleTopToolbarPaint(BrowserView* browser_view);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_H_
