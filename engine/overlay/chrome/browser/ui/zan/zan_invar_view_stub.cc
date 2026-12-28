#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

namespace zan {

bool InvarNativeViewHasFocusPlatform(void* /*native_view*/) {
  return false;
}

bool PointerStartedInSidebarPlatform(void*, bool keyboard) {
  return keyboard;
}
void NotePopupPointerRequestPlatform(void*) {}
bool FinishPopupPointerPlatform(void*, bool) { return true; }
void ResetPopupPointerPlatform(void*) {}

bool CanFocusPopupWindowPlatform(views::Widget* /*widget*/) {
  return false;
}

void SetSidebarShadowRoomPassthroughPlatform(views::NativeViewHost* /*host*/,
                                             int /*shadow_room_dip*/,
                                             bool /*visual_right_side*/) {}

bool AttachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* /*native_view*/,
                                   bool /*forward_browser_shortcuts*/,
                                   uint64_t /*vsync_surface_key*/,
                                   bool /*wrap_shadow_room_passthrough*/) {
  return false;
}

void SetWindowUnseenPlatform(views::Widget* /*widget*/, bool /*unseen*/) {}
void SetOverlayFrameCloakedPlatform(views::Widget* /*widget*/, bool /*cloaked*/) {}
void SetUnderDockShadePlatform(int /*x*/,
                               int /*y*/,
                               int /*width*/,
                               int /*height*/,
                               int /*rgb*/,
                               double /*alpha*/) {}
bool SetWindowPointerGatePlatform(views::Widget* /*widget*/,
                                  void* /*native_view*/,
                                  int /*x*/,
                                  int /*y*/,
                                  int width,
                                  int height) {
  return width <= 0 || height <= 0;
}

void SetWindowGlassRegionPlatform(views::Widget* /*widget*/,
                                  int /*x*/,
                                  int /*y*/,
                                  int /*width*/,
                                  int /*height*/,
                                  int /*radius*/,
                                  bool /*dark*/,
                                  double /*alpha*/,
                                  int /*layers*/) {}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* /*host*/,
                                       void* /*native_view*/,
                                       int /*flyout_top_radius_dip*/,
                                       int /*flyout_bottom_radius_dip*/,
                                       bool /*flyout_active*/,
                                       bool /*composited_corners*/,
                                       bool /*force_raise*/,
                                       int /*caption_width_dip*/,
                                       int /*caption_height_dip*/) {}

void DetachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* /*native_view*/) {}

void FocusInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                  void* /*native_view*/) {}

bool MountPeekRailViewPlatform(views::NativeViewHost*, void*) {
  return false;
}
bool PeekRailViewMountedPlatform(views::NativeViewHost*, void*) {
  return false;
}
void UnmountPeekRailViewPlatform(views::NativeViewHost*, void*) {}

}  // namespace zan
