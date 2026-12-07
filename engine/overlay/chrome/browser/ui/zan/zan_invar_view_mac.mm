#import <Cocoa/Cocoa.h>

#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/controls/native/native_view_host.h"

namespace zan {

void AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view) {
  if (!host || !native_view) {
    return;
  }
  NSView* ns_view = (__bridge NSView*)native_view;
  host->Attach(gfx::NativeView(ns_view));
}

}  // namespace zan
