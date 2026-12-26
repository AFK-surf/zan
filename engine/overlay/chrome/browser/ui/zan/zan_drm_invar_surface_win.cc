#include <windows.h>

#include "chrome/browser/ui/zan/zan_drm_invar_surface.h"
#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"

namespace zan {

bool AttachDrmInvarViewPlatform(void* native_parent_view, void* native_view) {
  HWND parent = static_cast<HWND>(native_parent_view);
  HWND child = static_cast<HWND>(native_view);
  if (!parent || !child || !::IsWindow(parent) || !::IsWindow(child)) {
    return false;
  }
  ::ShowWindow(child, SW_HIDE);
  ::SetLastError(0);
  HWND prev = ::SetParent(child, parent);
  if (!prev && ::GetLastError() != 0) {
    return false;
  }
  return ::GetParent(child) == parent;
}

void PlaceDrmInvarViewPlatform(void* native_parent_view,
                               void* native_view,
                               const DrmContainerBounds& bounds,
                               bool visible) {
  HWND parent = static_cast<HWND>(native_parent_view);
  HWND child = static_cast<HWND>(native_view);
  if (!parent || !child || !::IsWindow(parent) || !::IsWindow(child)) {
    return;
  }
  const UINT dpi = ::GetDpiForWindow(parent);
  RECT client{};
  const bool has_client = ::GetClientRect(parent, &client) != 0;
  const DrmInvarPixelRect px = DrmDipToWinPixels(
      bounds, dpi, has_client ? static_cast<int>(client.right) : 0,
      has_client ? static_cast<int>(client.bottom) : 0);
  HWND flyout = visible ? reinterpret_cast<HWND>(
                              ::GetPropW(parent, kDrmWinFlyoutSidebarProp))
                        : nullptr;
  const bool flyout_is_window = flyout && ::IsWindow(flyout);
  const DrmWinPlaceDecision decision = ComputeDrmWinPlaceDecision(
      visible, flyout != nullptr, flyout != child, flyout_is_window,
      flyout_is_window && ::GetParent(flyout) == parent,
      flyout_is_window && ::IsWindowVisible(flyout));
  const UINT flags =
      SWP_NOACTIVATE |
      (decision.show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW) |
      (decision.no_zorder ? SWP_NOZORDER : 0u);
  HWND insert_after =
      decision.no_zorder ? nullptr
                         : (decision.insert_after_flyout ? flyout : HWND_TOP);
  ::SetWindowPos(child, insert_after, px.x, px.y, px.width, px.height, flags);
}

void DetachDrmInvarViewPlatform(void* /*native_parent_view*/,
                                void* native_view) {
  HWND child = static_cast<HWND>(native_view);
  if (!child || !::IsWindow(child)) {
    return;
  }
  ::ShowWindow(child, SW_HIDE);
  // Park on HWND_MESSAGE so browser widget teardown never cascades
  // DestroyWindow onto the Invar child HWND before mb_embed_detach.
  ::SetParent(child, HWND_MESSAGE);
}

}  // namespace zan
