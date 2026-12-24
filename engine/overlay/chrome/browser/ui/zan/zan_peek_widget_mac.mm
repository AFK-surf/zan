#import <Cocoa/Cocoa.h>

#include "base/apple/foundation_util.h"
#import "components/remote_cocoa/app_shim/native_widget_mac_nswindow.h"
#include "ui/base/accelerators/accelerator.h"
#import "ui/base/cocoa/default_command_dispatcher_delegate.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/widget/widget.h"

// Reserve Peek's Cmd+W, Cmd+O and Esc before the macOS main menu claims
// Close Tab / Open File for the parent browser window.
@interface ZanPeekCommands : DefaultCommandDispatcherDelegate
@end

@implementation ZanPeekCommands
- (ui::PerformKeyEquivalentResult)prePerformKeyEquivalent:(NSEvent*)event
                                                   window:(NSWindow*)window {
  const NSEventModifierFlags flags =
      event.modifierFlags &
      (NSEventModifierFlagCommand | NSEventModifierFlagOption |
       NSEventModifierFlagControl | NSEventModifierFlagShift);
  NSString* key = event.charactersIgnoringModifiers.lowercaseString;
  ui::KeyboardCode code = ui::VKEY_UNKNOWN;
  int mods = ui::EF_NONE;
  if (flags == NSEventModifierFlagCommand) {
    if ([key isEqual:@"w"]) {
      code = ui::VKEY_W;
      mods = ui::EF_COMMAND_DOWN;
    } else if ([key isEqual:@"o"]) {
      code = ui::VKEY_O;
      mods = ui::EF_COMMAND_DOWN;
    }
  } else if (flags == 0 && event.keyCode == 53 /* kVK_Escape */) {
    code = ui::VKEY_ESCAPE;
    mods = ui::EF_NONE;
  }
  if (code != ui::VKEY_UNKNOWN) {
    auto* widget =
        views::Widget::GetWidgetForNativeWindow(gfx::NativeWindow(window));
    if (widget && widget->GetFocusManager() &&
        (event.isARepeat ||
         widget->GetFocusManager()->ProcessAccelerator(
             ui::Accelerator(code, mods)))) {
      return ui::PerformKeyEquivalentResult::kHandled;
    }
    if (code == ui::VKEY_ESCAPE) {
      // The input method's: a key down here, never the browser window's Stop.
      return ui::PerformKeyEquivalentResult::kPassToMainMenu;
    }
  }
  return [super prePerformKeyEquivalent:event window:window];
}
@end

namespace zan {

void InstallPeekMacCommands(views::Widget* widget) {
  if (!widget) {
    return;
  }
  NSWindow* ns_window = widget->GetNativeWindow().GetNativeNSWindow();
  NativeWidgetMacNSWindow* mac_window =
      base::apple::ObjCCast<NativeWidgetMacNSWindow>(ns_window);
  if (!mac_window) {
    return;
  }
  // Set at all, it makes AppKit give the window the clicks on its see-through
  // parts too (beside the card), instead of the browser window under it.
  mac_window.ignoresMouseEvents = NO;
  static ZanPeekCommands* commands = [[ZanPeekCommands alloc] init];
  [mac_window setCommandDispatcherDelegate:commands];
}

}  // namespace zan
