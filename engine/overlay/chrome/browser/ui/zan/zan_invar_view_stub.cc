#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

namespace zan {

bool AttachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* /*native_view*/) {
  return false;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* /*host*/,
                                       void* /*native_view*/) {}

void DetachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* /*native_view*/) {}

void FocusInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                  void* /*native_view*/) {}

}  // namespace zan
