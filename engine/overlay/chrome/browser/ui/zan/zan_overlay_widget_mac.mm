#include "chrome/browser/ui/zan/zan_overlay_widget.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <optional>

#include "chrome/browser/ui/views/frame/browser_frame_view.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_overlay_corner_policy.h"
#include "chrome/browser/ui/zan/zan_window_corner_radius.h"
#include "ui/gfx/native_ui_types.h"

namespace zan {
namespace {

void ClipOverlay(NSWindow* overlay,
                 NSWindow* parent,
                 bool is_popup,
                 bool is_fullscreen,
                 double frame_radius) {
  if (!overlay || !parent)
    return;
  NSView* cv = overlay.contentView;
  if (!cv)
    return;
  cv.wantsLayer = YES;
  CALayer* layer = cv.layer;
  if (!layer)
    return;

  // Chromium puts its compositor view under the bridged content view.
  // Clip that common ancestor once: a second circular ui::Layer clip
  // would cut into the continuous curve, and clipping the card alone
  // would miss its four sibling scrim bands.
  const CGSize size = layer.bounds.size;
  const CGFloat radius = OverlayCornerRadius(
      is_popup, is_fullscreen,
      SystemWindowCornerRadius(gfx::NativeWindow(parent)), frame_radius,
      parent.backingScaleFactor, std::min(size.width, size.height));
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  layer.cornerCurve = kCACornerCurveContinuous;
  layer.cornerRadius = radius;
  layer.masksToBounds = radius > 0;
  [CATransaction commit];
}

}  // namespace

void ZanOverlayWidget::ApplyMacWindowCorners(views::Widget* browser_widget) {
  auto* view = BrowserView::GetBrowserViewForBrowser(browser_.get());
  auto* frame = view && view->browser_widget() == browser_widget
                    ? view->browser_widget()->GetFrameView()
                    : nullptr;
  ClipOverlay(widget_->GetNativeWindow().GetNativeNSWindow(),
              browser_widget->GetNativeWindow().GetNativeNSWindow(),
              ShouldUseFloatingWindowStyle(popup_owner_.generation != 0,
                                           IsFloatingBoost(),
                                           IsMruSwitcher()),
              browser_widget->IsFullscreen(),
              frame ? frame->GetRestoredWindowCornerRadius() : 0);
}

}  // namespace zan
