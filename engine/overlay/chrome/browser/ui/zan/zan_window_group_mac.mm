#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_window_group.h"

#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget.h"

namespace zan {

bool AttachAndConfigureMemberWindowPlatform(views::Widget* member_widget,
                                            views::Widget* host_widget) {
  if (!member_widget || !host_widget) {
    return false;
  }
  member_widget->Reparent(host_widget);
  NSWindow* win = member_widget->GetNativeWindow().GetNativeNSWindow();
  if (!win) {
    return false;
  }
  // Strip OS titlebar, traffic lights, and shadow while preserving
  // NSWindowStyleMaskFullSizeContentView so BrowserWindowFrame (NSThemeFrame)
  // does not reserve a 32px titlebar strip at the top of contentView.
  [win setStyleMask:NSWindowStyleMaskBorderless |
                    NSWindowStyleMaskFullSizeContentView];
  [win setHasShadow:NO];
  [win setMovable:NO];
  [win setMovableByWindowBackground:NO];
  [win setOpaque:NO];
  [win setBackgroundColor:[NSColor clearColor]];
  [win setTitleVisibility:NSWindowTitleHidden];
  [win setTitlebarAppearsTransparent:YES];
  if (NSView* cv = [win contentView]) {
    [cv setWantsLayer:YES];
    if (CALayer* layer = [cv layer]) {
      layer.cornerRadius = 0.0;
      layer.masksToBounds = YES;
    }
  }
  for (NSWindowButton btn : {NSWindowCloseButton, NSWindowMiniaturizeButton,
                             NSWindowZoomButton}) {
    if (NSButton* b = [win standardWindowButton:btn]) {
      [b setHidden:YES];
    }
  }
  [win setCollectionBehavior:NSWindowCollectionBehaviorMoveToActiveSpace |
                             NSWindowCollectionBehaviorFullScreenAuxiliary |
                             NSWindowCollectionBehaviorIgnoresCycle |
                             NSWindowCollectionBehaviorTransient];
  return true;
}

void SyncMemberWindowBoundsPlatform(views::Widget* member_widget,
                                    views::Widget* /*host_widget*/,
                                    const gfx::Rect& bounds_in_screen) {
  if (!member_widget || bounds_in_screen.IsEmpty()) {
    return;
  }
  member_widget->SetBounds(bounds_in_screen);
}

bool IsMemberAttachedToHostPlatform(views::Widget* member_widget,
                                    views::Widget* host_widget) {
  if (!member_widget || !host_widget) {
    return false;
  }
  NSWindow* win = member_widget->GetNativeWindow().GetNativeNSWindow();
  NSWindow* host_win = host_widget->GetNativeWindow().GetNativeNSWindow();
  return win && host_win && [win parentWindow] == host_win;
}

void DetachMemberWindowPlatform(views::Widget* member_widget,
                                views::Widget* /*host_widget*/) {
  if (!member_widget) {
    return;
  }
  NSWindow* win = member_widget->GetNativeWindow().GetNativeNSWindow();
  if (!win) {
    return;
  }
  member_widget->Reparent(nullptr);
  if (NSWindow* parent = [win parentWindow]) {
    [parent removeChildWindow:win];
  }
  [win setStyleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                    NSWindowStyleMaskMiniaturizable |
                    NSWindowStyleMaskResizable |
                    NSWindowStyleMaskFullSizeContentView];
  [win setHasShadow:YES];
  [win setMovable:YES];
  [win setOpaque:YES];
  [win setCollectionBehavior:NSWindowCollectionBehaviorDefault];
  for (NSWindowButton btn : {NSWindowCloseButton, NSWindowMiniaturizeButton,
                             NSWindowZoomButton}) {
    if (NSButton* b = [win standardWindowButton:btn]) {
      [b setHidden:NO];
    }
  }
  member_widget->Show();
  member_widget->Activate();
}

}  // namespace zan
