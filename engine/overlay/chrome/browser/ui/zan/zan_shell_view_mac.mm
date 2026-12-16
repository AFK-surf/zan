#include "chrome/browser/ui/zan/zan_shell_view.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <array>

#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_mac_sidebar_policy.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

// The observer runs synchronously on the AppKit thread. Each slot stays at a
// fixed address until Reset() unregisters it, including on button replacement.
struct WindowButton {
  WindowButton() = default;
  WindowButton(const WindowButton&) = delete;
  WindowButton& operator=(const WindowButton&) = delete;

  __weak NSButton* button = nil;
  id frame_observer = nil;
  bool hidden_by_us = false;
  MacWindowButtonsState placement;

  void UpdateTranslation(NSButton* current) {
    // AppKit lays out the native frame again on resize. Translate only its
    // layer so that every frame stays relative to the current titlebar.
    if (!current.wantsLayer) {
      current.wantsLayer = YES;
    }
    const int dy = current.superview.isFlipped ? placement.offset_y_dip
                                              : -placement.offset_y_dip;
    const CATransform3D target =
        CATransform3DMakeTranslation(placement.offset_x_dip, dy, 0);
    if (!CATransform3DEqualToTransform(current.layer.transform, target)) {
      current.layer.transform = target;
    }
  }

  void Apply(MacWindowButtonsState state) {
    NSButton* current = button;
    if (!current) {
      return;
    }
    placement = state;
    UpdateTranslation(current);
    // Restore only buttons we hid. AppKit owns their fullscreen visibility.
    if (state.hidden && !current.hidden) {
      hidden_by_us = true;
      current.hidden = YES;
    } else if (!state.hidden && hidden_by_us) {
      hidden_by_us = false;
      current.hidden = NO;
    }
  }

  void Reset() {
    if (frame_observer) {
      [NSNotificationCenter.defaultCenter removeObserver:frame_observer];
      frame_observer = nil;
    }
    Apply({});
    button = nil;
    hidden_by_us = false;
  }

  CGFloat Bind(NSButton* current, bool rtl) {
    if (button != current) {
      Reset();
      button = current;
      if (current) {
        // AppKit clears the layer transform when it moves a button (e.g.
        // on RTL resize). Reapply synchronously, before the next Views pass.
        frame_observer = [NSNotificationCenter.defaultCenter
            addObserverForName:NSViewFrameDidChangeNotification
                        object:current
                         queue:nil
                    usingBlock:^(NSNotification* notification) {
                      [CATransaction begin];
                      [CATransaction setDisableActions:YES];
                      UpdateTranslation(notification.object);
                      [CATransaction commit];
                    }];
      }
    }
    if (!current.superview) {
      return 0;
    }
    // The frame deliberately excludes our layer translation.
    NSRect rect = [current.superview convertRect:current.frame toView:nil];
    return rtl ? NSWidth(current.window.frame) - NSMinX(rect) : NSMaxX(rect);
  }
};

}  // namespace

struct ZanShellView::MacWindowButtons {
  std::array<WindowButton, 3> buttons;
};

void ZanShellView::RestoreMacWindowButtons::operator()(
    MacWindowButtons* buttons) const {
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  for (auto& button : buttons->buttons) {
    button.Reset();
  }
  [CATransaction commit];
  delete buttons;
}

void ZanShellView::SyncMacWindowButtons(bool normal_host, bool fullscreen) {
  // BrowserView calls this after LayoutZanSidebar has set both the bounds
  // and visibility, including the frame that first reveals a hover flyout.
  const bool follow = MacWindowButtonsFollowSidebar(
      normal_host, fullscreen, IsTopToolbarHiddenForBrowser(browser_),
      SidebarModeForBrowser(browser_), IsSidebarOnRightForBrowser(browser_));
  const bool visible =
      GetVisible() && parent() && parent()->GetVisible() && !bounds().IsEmpty();
  if (!follow || (visible && bounds().origin().IsOrigin()) || !GetWidget()) {
    mac_window_buttons_.reset();
    return;
  }
  NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow();
  if (!window) {
    mac_window_buttons_.reset();
    return;
  }
  if (!mac_window_buttons_) {
    mac_window_buttons_.reset(new MacWindowButtons);
  }
  const bool rtl = window.windowTitlebarLayoutDirection ==
                   NSUserInterfaceLayoutDirectionRightToLeft;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  CGFloat span = 0;
  size_t index = 0;
  for (NSWindowButton type : {NSWindowCloseButton, NSWindowMiniaturizeButton,
                              NSWindowZoomButton}) {
    auto& button = mac_window_buttons_->buttons[index++];
    span = std::max(span, button.Bind([window standardWindowButton:type], rtl));
  }
  const auto state = ComputeMacWindowButtonsState(
      follow, visible, bounds().x(), bounds().y(), rtl, span);
  for (auto& button : mac_window_buttons_->buttons) {
    button.Apply(state);
  }
  [CATransaction commit];
}

}  // namespace zan
