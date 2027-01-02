#import <Cocoa/Cocoa.h>

#include "base/apple/foundation_util.h"
#import "components/remote_cocoa/app_shim/native_widget_mac_nswindow.h"
#include "ui/base/accelerators/accelerator.h"
#import "ui/base/cocoa/default_command_dispatcher_delegate.h"
#include "ui/events/event_constants.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/rect.h"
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
    if (event.keyCode == 69 /* kVK_ANSI_KeypadPlus */) {
      code = ui::VKEY_ADD;
    } else if (event.keyCode == 78 /* kVK_ANSI_KeypadMinus */) {
      code = ui::VKEY_SUBTRACT;
    } else if (event.keyCode == 82 /* kVK_ANSI_Keypad0 */) {
      code = ui::VKEY_NUMPAD0;
    } else if ([key isEqual:@"w"]) {
      code = ui::VKEY_W;
    } else if ([key isEqual:@"o"]) {
      code = ui::VKEY_O;
    } else if ([key isEqual:@"r"]) {
      code = ui::VKEY_R;
    } else if ([key isEqual:@"["]) {
      code = ui::VKEY_OEM_4;
    } else if ([key isEqual:@"]"]) {
      code = ui::VKEY_OEM_6;
    } else if ([key isEqual:@"="] || [key isEqual:@"+"]) {
      code = ui::VKEY_OEM_PLUS;
    } else if ([key isEqual:@"-"] || [key isEqual:@"_"]) {
      code = ui::VKEY_OEM_MINUS;
    } else if ([key isEqual:@"0"]) {
      code = ui::VKEY_0;
    }
    if (code != ui::VKEY_UNKNOWN) {
      mods = ui::EF_COMMAND_DOWN;
    }
  } else if (flags == (NSEventModifierFlagCommand | NSEventModifierFlagShift)) {
    if ([key isEqual:@"c"]) {
      code = ui::VKEY_C;
    } else if ([key isEqual:@"r"]) {
      code = ui::VKEY_R;
    } else if ([key isEqual:@"+"] || [key isEqual:@"="]) {
      code = ui::VKEY_OEM_PLUS;
    } else if ([key isEqual:@"_"] || [key isEqual:@"-"]) {
      code = ui::VKEY_OEM_MINUS;
    }
    if (code != ui::VKEY_UNKNOWN) {
      mods = ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN;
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
  // Peek child window must not let parent browser window's
  // IDC_TOGGLE_VERTICAL_TABS pre-empt Cmd+S before RenderWidgetHostViewCocoa
  // (and Peek's postPerformKeyEquivalent: Save Page handler) sees the event.
  if (flags == NSEventModifierFlagCommand && [key isEqual:@"s"]) {
    return ui::PerformKeyEquivalentResult::kUnhandled;
  }
  return [super prePerformKeyEquivalent:event window:window];
}

- (ui::PerformKeyEquivalentResult)postPerformKeyEquivalent:(NSEvent*)event
                                                    window:(NSWindow*)window
                                              isRedispatch:(BOOL)isRedispatch {
  const NSEventModifierFlags flags =
      event.modifierFlags &
      (NSEventModifierFlagCommand | NSEventModifierFlagOption |
       NSEventModifierFlagControl | NSEventModifierFlagShift);
  NSString* key = event.charactersIgnoringModifiers.lowercaseString;
  ui::KeyboardCode code = ui::VKEY_UNKNOWN;
  int mods = ui::EF_NONE;
  if (flags == NSEventModifierFlagCommand) {
    if ([key isEqual:@"f"]) {
      code = ui::VKEY_F;
    } else if ([key isEqual:@"p"]) {
      code = ui::VKEY_P;
    } else if ([key isEqual:@"s"]) {
      code = ui::VKEY_S;
    }
    if (code != ui::VKEY_UNKNOWN) {
      mods = ui::EF_COMMAND_DOWN;
    }
  } else if (flags == (NSEventModifierFlagCommand | NSEventModifierFlagShift)) {
    if ([key isEqual:@"s"]) {
      code = ui::VKEY_S;
      mods = ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN;
    }
  } else if (flags ==
             (NSEventModifierFlagCommand | NSEventModifierFlagOption)) {
    if ([key isEqual:@"i"]) {
      code = ui::VKEY_I;
    } else if ([key isEqual:@"j"]) {
      code = ui::VKEY_J;
    }
    if (code != ui::VKEY_UNKNOWN) {
      mods = ui::EF_COMMAND_DOWN | ui::EF_ALT_DOWN;
    }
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
  }
  return [super postPerformKeyEquivalent:event
                                  window:window
                            isRedispatch:isRedispatch];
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

// INFRA-WORKAROUND(invar): a remote surface takes the mouse in all of its native
// view; goes once a surface can leave a part of itself to the views under it.
// The header's native view lies over all of the window's views, and would take
// the mouse from the address field drawn on top of it. A plain view above it
// takes nothing: the event goes on to the window's own view, which knows its
// views.
void ShieldPeekField(views::Widget* widget, const gfx::Rect& field) {
  static NSString* const kShield = @"ZanPeekFieldShield";
  NSView* content =
      widget ? widget->GetNativeWindow().GetNativeNSWindow().contentView : nil;
  NSView* shield = nil;
  for (NSView* view in content.subviews) {
    if ([view.identifier isEqualToString:kShield]) {
      shield = view;
    }
  }
  if (field.IsEmpty() || !content) {
    [shield removeFromSuperview];
    return;
  }
  if (!shield) {
    shield = [[NSView alloc] initWithFrame:NSZeroRect];
    shield.identifier = kShield;
  }
  shield.frame = NSMakeRect(
      field.x(),
      content.flipped ? field.y() : NSHeight(content.bounds) - field.bottom(),
      field.width(), field.height());
  [content addSubview:shield positioned:NSWindowAbove relativeTo:nil];
}

}  // namespace zan
