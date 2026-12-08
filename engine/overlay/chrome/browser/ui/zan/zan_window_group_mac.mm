#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/message.h>

#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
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

@interface ZanMacSettingsMenuTarget : NSObject <NSMenuItemValidation>
- (instancetype)initWithOrigTarget:(id)origTarget origAction:(SEL)origAction;
- (IBAction)showPreferences:(id)sender;
@end

@implementation ZanMacSettingsMenuTarget {
  __weak id _origTarget;
  SEL _origAction;
}

- (instancetype)initWithOrigTarget:(id)origTarget origAction:(SEL)origAction {
  if ((self = [super init])) {
    _origTarget = origTarget;
    _origAction = origAction;
  }
  return self;
}

- (BOOL)validateMenuItem:(NSMenuItem*)item {
  id orig = _origTarget;
  if ([orig respondsToSelector:@selector(validateUserInterfaceItem:)]) {
    return [(id<NSUserInterfaceValidations>)orig
        validateUserInterfaceItem:item];
  }
  return YES;
}

- (IBAction)showPreferences:(id)sender {
  if (NSWindow* key_win = [NSApp keyWindow]) {
    BrowserView* bv = BrowserView::GetBrowserViewForNativeWindow(
        gfx::NativeWindow(key_win));
    if (!bv) {
      // When Zan's own overlay or peek child Widget holds focus (e.g. Cmd+K
      // command palette is open), resolve its parent Host BrowserView; keep
      // popups, system sheets, and non-Zan child windows on native behavior.
      views::Widget* w = views::Widget::GetWidgetForNativeWindow(
          gfx::NativeWindow(key_win));
      if (w) {
        const std::string name = w->GetName();
        if (name == "ZanOverlayWidget" || name == "ZanPeekWidget") {
          if (NSWindow* parent_win = [key_win parentWindow]) {
            bv = BrowserView::GetBrowserViewForNativeWindow(
                gfx::NativeWindow(parent_win));
          }
        }
      }
    }
    if (bv && zan::TryHandleBrowserShortcut(bv->browser(), IDC_OPTIONS)) {
      return;
    }
  }
  id orig = _origTarget;
  if (orig && _origAction) {
    reinterpret_cast<void (*)(id, SEL, id)>(objc_msgSend)(orig, _origAction,
                                                          sender);
  }
}

@end

namespace zan {

void EnsureMacSettingsMenuRouting() {
  if (!IsShellEnabled()) {
    return;
  }
  NSMenu* main_menu = [NSApp mainMenu];
  if (!main_menu || [main_menu numberOfItems] == 0) {
    return;
  }
  NSMenu* app_submenu = [[main_menu itemAtIndex:0] submenu];
  if (!app_submenu) {
    return;
  }
  NSMenuItem* settings_item = [app_submenu itemWithTag:IDC_OPTIONS];
  SEL show_prefs = @selector(showPreferences:);
  if (!settings_item || [settings_item action] != show_prefs) {
    return;
  }
  static ZanMacSettingsMenuTarget* g_settings_menu_target = nil;
  if ([settings_item target] == g_settings_menu_target) {
    return;
  }
  id orig_target = [settings_item target];
  if (!orig_target) {
    return;
  }
  g_settings_menu_target =
      [[ZanMacSettingsMenuTarget alloc] initWithOrigTarget:orig_target
                                                origAction:show_prefs];
  [settings_item setTarget:g_settings_menu_target];
}

}  // namespace zan
