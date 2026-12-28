#include "chrome/browser/ui/zan/zan_top_toolbar.h"

#include "chrome/browser/ui/color/chrome_color_id.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_top_toolbar.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_policy.h"
#include "third_party/skia/include/core/SkPath.h"
#include "ui/color/color_provider.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/scoped_canvas.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/highlight_path_generator.h"
#include "ui/views/view_class_properties.h"

namespace zan {
namespace {

// Include nested actions, but never enter the omnibox. Its opaque native
// background and URL, editing, selection and security colors stay paired.
void PaintIconBackings(gfx::Canvas* canvas,
                       const views::View* parent,
                       const views::View* location_bar,
                       const FrameThemeSpec& theme,
                       SkColor icon,
                       const gfx::Point& toolbar_origin,
                       const gfx::Size& size) {
  for (const views::View* child : parent->children()) {
    if (child == location_bar || !child->GetVisible() ||
        child->size().IsEmpty()) {
      continue;
    }
    gfx::ScopedCanvas scoped(canvas);
    const auto bounds = child->GetMirroredBounds();
    canvas->Translate(bounds.OffsetFromOrigin());
    const auto origin = toolbar_origin + bounds.OffsetFromOrigin();
    if (!views::Button::AsButton(child)) {
      PaintIconBackings(canvas, child, location_bar, theme, icon, origin, size);
      continue;
    }
    auto* generator = child->GetProperty(views::kHighlightPathGeneratorKey);
    if (!generator) {
      continue;
    }
    const double w = size.width();
    const double h = size.height();
    const SkColor backing = ToolbarIconBacking(
        theme, icon, origin.x() / w, origin.y() / h,
        (origin.x() + child->width()) / w, (origin.y() + child->height()) / h);
    if (backing) {
      canvas->ClipPath(generator->GetHighlightPath(child), true);
      canvas->DrawColor(backing);
    }
  }
}

}  // namespace

bool PaintTopToolbarBackground(gfx::Canvas* canvas,
                               const views::View* view,
                               const BrowserView* browser_view) {
  const auto* toolbar = browser_view ? browser_view->toolbar() : nullptr;
  if (!toolbar || (view != toolbar && view != toolbar->parent()) ||
      !IsShellEnabled() ||
      !UseToolbarFrame(browser_view->ShouldDrawVerticalTabStrip(),
                       browser_view->IsToolbarVisible(),
                       browser_view->IsFullscreen())) {
    return false;
  }
  const auto theme = GetFrameThemeForBrowser(browser_view->browser());
  if (!theme) {
    return false;
  }

  gfx::Point origin;
  gfx::Size size;
  GetViewWindowCoordinates(view, &origin, &size);
  if (size.IsEmpty()) {
    return false;
  }
  // Cover the fractional-scale allowance from BrowserViewLayoutImpl. The
  // caller's CustomCorners path still clips the result at the window edge.
  // In translucent mode BrowserView already paints the single tint layer over
  // the OS backdrop, so avoid painting a second layer here.
  if (!theme->IsTranslucent()) {
    auto bounds = view->GetLocalBounds();
    bounds.Outset(1);
    PaintZanFrameTheme(canvas, *theme, origin, size, bounds);
  }
  if (view == toolbar) {
    PaintIconBackings(canvas, toolbar, toolbar->location_bar_view(), *theme,
                      view->GetColorProvider()->GetColor(kColorToolbarButtonIcon),
                      origin, size);
  }
  return true;
}

void ScheduleTopToolbarPaint(BrowserView* browser_view) {
  auto* toolbar = browser_view->toolbar();
  RefreshTopToolbar(browser_view->browser());
  if (toolbar && browser_view->IsToolbarVisible()) {
    toolbar->SchedulePaint();
    if (toolbar->parent()) {
      toolbar->parent()->SchedulePaint();
    }
  }
}

}  // namespace zan
