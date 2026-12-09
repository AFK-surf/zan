#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#include <windows.h>

#include <cmath>

#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {

namespace {

void PositionChildHwnd(views::NativeViewHost* host, HWND child) {
  if (!host || !child || !IsWindow(child)) {
    return;
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!parent || GetParent(child) != parent) {
    return;
  }
  const gfx::Rect dip_bounds = host->ConvertRectToWidget(host->GetLocalBounds());
  if (!host->IsDrawn() || dip_bounds.IsEmpty()) {
    ShowWindow(child, SW_HIDE);
    return;
  }
  const UINT dpi = GetDpiForWindow(parent);
  const double scale = dpi > 0 ? static_cast<double>(dpi) / 96.0 : 1.0;
  const ScaledPixelRect px = ComputeScaledChildRect(
      dip_bounds.x(), dip_bounds.y(), dip_bounds.width(), dip_bounds.height(),
      scale);
  if (px.w <= 0 || px.h <= 0) {
    ShowWindow(child, SW_HIDE);
    return;
  }
  SetWindowPos(child, HWND_TOP, px.x, px.y, px.w, px.h,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

}  // namespace

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view) {
  if (!host || !native_view) {
    return false;
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  HWND child = static_cast<HWND>(native_view);
  if (!parent || !IsWindow(parent) || !IsWindow(child)) {
    return false;
  }
  SetLastError(0);
  HWND prev = SetParent(child, parent);
  if (!prev && GetLastError() != 0) {
    return false;
  }
  if (GetParent(child) != parent) {
    return false;
  }
  PositionChildHwnd(host, child);
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view) {
  if (!host || !native_view) {
    return;
  }
  PositionChildHwnd(host, static_cast<HWND>(native_view));
}

void DetachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* native_view) {
  if (!native_view) {
    return;
  }
  HWND child = static_cast<HWND>(native_view);
  ShowWindow(child, SW_HIDE);
  // Park back on HWND_MESSAGE so parent Chromium Widget teardown never
  // cascades DestroyWindow onto the Invar child HWND before mb_embed_detach.
  SetParent(child, HWND_MESSAGE);
}

void FocusInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                  void* native_view) {
  if (!native_view) {
    return;
  }
  HWND child = static_cast<HWND>(native_view);
  if (IsWindow(child) && GetFocus() != child) {
    SetFocus(child);
  }
}

}  // namespace zan
