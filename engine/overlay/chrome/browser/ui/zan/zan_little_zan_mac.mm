#include "ui/views/widget/native_widget_mac.h"

#import <Cocoa/Cocoa.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "base/functional/callback.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "components/remote_cocoa/common/native_widget_ns_window.mojom.h"
#include "ui/gfx/native_ui_types.h"

#import "components/remote_cocoa/app_shim/native_widget_mac_nswindow.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/events/keycodes/keyboard_codes.h"
#import "ui/base/cocoa/default_command_dispatcher_delegate.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/widget/widget.h"

// Embedded Invar forwards command equivalents to the application menu.
// Reserve the window commands before either native first responder.
@interface ZanLittleCommands : DefaultCommandDispatcherDelegate
@end
@implementation ZanLittleCommands
- (ui::PerformKeyEquivalentResult)prePerformKeyEquivalent:(NSEvent*)event
                                                   window:(NSWindow*)window {
  auto flags = event.modifierFlags &
               (NSEventModifierFlagCommand | NSEventModifierFlagOption |
                NSEventModifierFlagControl | NSEventModifierFlagShift);
  NSString* key = event.charactersIgnoringModifiers.lowercaseString;
  // (Cmd+[ and Cmd+]: this window's history, not the Back and Forward of the
  // History menu, which act on a browser window; Cmd+R / Cmd+Shift+R: reload
  // this window; Cmd+L / Cmd+Shift+C / Cmd+Plus / Cmd+Minus / Cmd+0: act on
  // this window rather than the parent browser menu)
  ui::KeyboardCode code = ui::VKEY_UNKNOWN;
  int mods = ui::EF_NONE;
  if (flags == NSEventModifierFlagCommand) {
    if (event.keyCode == 69 /* kVK_ANSI_KeypadPlus */) {
      code = ui::VKEY_ADD;
    } else if (event.keyCode == 78 /* kVK_ANSI_KeypadMinus */) {
      code = ui::VKEY_SUBTRACT;
    } else if (event.keyCode == 82 /* kVK_ANSI_Keypad0 */) {
      code = ui::VKEY_NUMPAD0;
    } else {
      code = [key isEqual:@"w"]   ? ui::VKEY_W
             : [key isEqual:@"o"] ? ui::VKEY_O
             : [key isEqual:@"l"] ? ui::VKEY_L
             : [key isEqual:@"["] ? ui::VKEY_OEM_4
             : [key isEqual:@"]"] ? ui::VKEY_OEM_6
             : [key isEqual:@"r"] ? ui::VKEY_R
             : ([key isEqual:@"="] || [key isEqual:@"+"]) ? ui::VKEY_OEM_PLUS
             : ([key isEqual:@"-"] || [key isEqual:@"_"]) ? ui::VKEY_OEM_MINUS
             : [key isEqual:@"0"] ? ui::VKEY_0
                                  : ui::VKEY_UNKNOWN;
    }
    mods = ui::EF_COMMAND_DOWN;
  } else if (flags == (NSEventModifierFlagCommand | NSEventModifierFlagShift)) {
    code = [key isEqual:@"r"]                           ? ui::VKEY_R
           : [key isEqual:@"c"]                         ? ui::VKEY_C
           : ([key isEqual:@"+"] || [key isEqual:@"="]) ? ui::VKEY_OEM_PLUS
           : ([key isEqual:@"_"] || [key isEqual:@"-"]) ? ui::VKEY_OEM_MINUS
                                                        : ui::VKEY_UNKNOWN;
    mods = ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN;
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
    code = [key isEqual:@"f"]   ? ui::VKEY_F
           : [key isEqual:@"p"] ? ui::VKEY_P
           : [key isEqual:@"s"] ? ui::VKEY_S
                                : ui::VKEY_UNKNOWN;
    mods = ui::EF_COMMAND_DOWN;
  } else if (flags == (NSEventModifierFlagCommand | NSEventModifierFlagShift)) {
    if ([key isEqual:@"s"]) {
      code = ui::VKEY_S;
      mods = ui::EF_COMMAND_DOWN | ui::EF_SHIFT_DOWN;
    }
  } else if (flags ==
             (NSEventModifierFlagCommand | NSEventModifierFlagOption)) {
    code = [key isEqual:@"i"]   ? ui::VKEY_I
           : [key isEqual:@"j"] ? ui::VKEY_J
                                : ui::VKEY_UNKNOWN;
    mods = ui::EF_COMMAND_DOWN | ui::EF_ALT_DOWN;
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

void PrepareLittleZanExternalOpenWindow();
void RegisterLittleZanWindow(NSWindow* window);
void PresentLittleZanWindow(NSWindow* window, bool from_outside);
void ReleaseLittleZanFrontWindow(NSWindow* window);

bool DismissLittleZanWindow(NSWindow* window, void (^done)());

void PrepareLittleZanExternalOpen() {
  PrepareLittleZanExternalOpenWindow();
}

void RegisterLittleZan(views::Widget* widget) {
  if (widget) {
    RegisterLittleZanWindow(widget->GetNativeWindow().GetNativeNSWindow());
  }
}

bool DismissLittleZan(views::Widget* widget, base::RepeatingClosure done) {
  return DismissLittleZanWindow(widget->GetNativeWindow().GetNativeNSWindow(),
                                ^{
                                  done.Run();
                                });
}

void PresentLittleZan(views::Widget* widget, bool from_outside) {
  PresentLittleZanWindow(widget->GetNativeWindow().GetNativeNSWindow(),
                         from_outside);
}

void ReleaseLittleZanFront(views::Widget* widget) {
  if (widget && !widget->IsClosed()) {
    ReleaseLittleZanFrontWindow(widget->GetNativeWindow().GetNativeNSWindow());
  }
}

class LittleZanNativeWidget final : public views::NativeWidgetMac {
 public:
  LittleZanNativeWidget(views::Widget* widget,
                        base::RepeatingClosure on_fullscreen_complete)
      : NativeWidgetMac(widget),
        on_fullscreen_complete_(std::move(on_fullscreen_complete)) {}

  NativeWidgetMacNSWindow* CreateNSWindow(
      const remote_cocoa::mojom::CreateWindowParams* params) override {
    auto* window = NativeWidgetMac::CreateNSWindow(params);
    window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
    static ZanLittleCommands* commands = [[ZanLittleCommands alloc] init];
    [window setCommandDispatcherDelegate:commands];
    return window;
  }

  void OnWindowFullscreenTransitionComplete() override {
    NativeWidgetMac::OnWindowFullscreenTransitionComplete();
    if (on_fullscreen_complete_) {
      on_fullscreen_complete_.Run();
    }
  }

  void PopulateCreateWindowParams(
      const views::Widget::InitParams& widget_params,
      remote_cocoa::mojom::CreateWindowParams* params) override {
    NativeWidgetMac::PopulateCreateWindowParams(widget_params, params);
    // Chromium's browser frame honors GetWindowFrameTitlebarHeight and keeps
    // the standard AppKit controls above the full-size content view.
    params->window_class = remote_cocoa::mojom::WindowClass::kBrowser;
    params->style_mask |= NSWindowStyleMaskFullSizeContentView;
    params->titlebar_appears_transparent = true;
    params->window_title_hidden = true;
  }

  void GetWindowFrameTitlebarHeight(bool* override_height,
                                    float* height) override {
    *override_height = true;
    *height = kLittleZanBarHeight;
  }

 private:
  base::RepeatingClosure on_fullscreen_complete_;
};

views::NativeWidget* CreateLittleZanNativeWidget(
    views::Widget* widget,
    base::RepeatingClosure on_fullscreen_complete) {
  return new LittleZanNativeWidget(widget, std::move(on_fullscreen_complete));
}

std::pair<int, int> LittleZanCaptionInsets(views::Widget* widget) {
  NSWindow* window = widget->GetNativeWindow().GetNativeNSWindow();
  NSView* content = window.contentView;
  bool right = window.windowTitlebarLayoutDirection ==
               NSUserInterfaceLayoutDirectionRightToLeft;
  CGFloat edge = 0;
  for (NSWindowButton type :
       {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
    NSButton* button = [window standardWindowButton:type];
    if (!button.superview) {
      continue;
    }
    NSRect rect = [content convertRect:button.bounds fromView:button];
    CGFloat inset =
        right ? NSWidth(content.bounds) - NSMinX(rect) : NSMaxX(rect);
    edge = std::max(edge, inset);
  }
  return LittleZanInsets(edge > 0 ? static_cast<int>(std::ceil(edge)) + 10 : 80,
                         right);
}

}  // namespace zan
