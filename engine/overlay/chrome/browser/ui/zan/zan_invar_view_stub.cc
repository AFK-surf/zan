#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

namespace zan {

bool AttachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* /*native_view*/,
                                   bool /*forward_browser_shortcuts*/) {
  return false;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* /*host*/,
                                       void* /*native_view*/,
                                       int /*flyout_top_radius_dip*/,
                                       int /*flyout_bottom_radius_dip*/,
                                       bool /*flyout_active*/) {}

void DetachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* /*native_view*/) {}

void FocusInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                  void* /*native_view*/) {}

void EnsureFlyoutInvarOnTopPlatform(views::NativeViewHost* /*host*/,
                                    void* /*native_view*/) {}

}  // namespace zan
