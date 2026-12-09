#import <Cocoa/Cocoa.h>

#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/controls/native/native_view_host.h"

namespace zan {

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool /*forward_browser_shortcuts*/) {
  if (!host || !native_view || !host->GetWidget()) {
    return false;
  }
  NSView* ns_view = (__bridge NSView*)native_view;
  host->Attach(gfx::NativeView(ns_view));
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* /*host*/,
                                       void* /*native_view*/,
                                       int /*flyout_top_radius_dip*/,
                                       int /*flyout_bottom_radius_dip*/,
                                       bool /*flyout_active*/) {}

void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* /*native_view*/) {
  if (host) {
    host->Detach();
  }
}

void FocusInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                  void* native_view) {
  if (!native_view) {
    return;
  }
  NSView* box = (__bridge NSView*)native_view;
  NSView* target = box.subviews.lastObject ?: box;
  if (target.window && target.window.firstResponder != target) {
    [target.window makeFirstResponder:target];
  }
}

void EnsureFlyoutInvarOnTopPlatform(views::NativeViewHost* /*host*/,
                                    void* /*native_view*/) {}

}  // namespace zan
