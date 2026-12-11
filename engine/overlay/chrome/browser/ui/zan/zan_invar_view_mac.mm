#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>

#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/controls/native/native_view_host.h"

namespace zan {

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool /*forward_browser_shortcuts*/,
                                   uint64_t /*vsync_surface_key*/) {
  if (!host || !native_view || !host->GetWidget()) {
    return false;
  }
  NSView* ns_view = (__bridge NSView*)native_view;
  host->Attach(gfx::NativeView(ns_view));
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* /*host*/,
                                       void* native_view,
                                       int flyout_top_radius_dip,
                                       int flyout_bottom_radius_dip,
                                       bool flyout_active,
                                       bool /*composited_corners*/) {
  if (!native_view) {
    return;
  }
  NSView* ns_view = (__bridge NSView*)native_view;
  const int r = flyout_active
                    ? std::max(0, std::max(flyout_top_radius_dip,
                                           flyout_bottom_radius_dip))
                    : 0;
  ns_view.wantsLayer = YES;
  if (ns_view.layer) {
    ns_view.layer.cornerRadius = static_cast<CGFloat>(r);
    ns_view.layer.masksToBounds = (r > 0);
  }
}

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

}  // namespace zan
