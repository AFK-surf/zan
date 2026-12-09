#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>

#include "base/i18n/rtl.h"
#include "base/no_destructor.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {

namespace {

struct FlyoutRgnState {
  int w = 0;
  int h = 0;
  int top_radius_px = 0;
  int bottom_radius_px = 0;
  bool is_rtl = false;
  bool operator==(const FlyoutRgnState&) const = default;
};

std::map<uintptr_t, FlyoutRgnState>& ChildFlyoutRegions() {
  static base::NoDestructor<std::map<uintptr_t, FlyoutRgnState>> regions;
  return *regions;
}

HRGN CreateHalfTrailingRoundedRgn(int px_w,
                                  int y0,
                                  int y1,
                                  int radius_px,
                                  bool is_top,
                                  bool is_rtl) {
  if (radius_px <= 0) {
    return CreateRectRgn(0, y0, px_w, y1);
  }
  const int left = is_rtl ? 0 : -radius_px;
  const int right = is_rtl ? (px_w + radius_px + 1) : (px_w + 1);
  const int top = is_top ? y0 : (y0 - radius_px);
  const int bottom = is_top ? (y1 + radius_px + 1) : (y1 + 1);
  HRGN rounded =
      CreateRoundRectRgn(left, top, right, bottom, radius_px * 2, radius_px * 2);
  HRGN clip = CreateRectRgn(0, y0, px_w, y1);
  if (!rounded || !clip) {
    if (rounded) {
      DeleteObject(rounded);
    }
    if (clip) {
      DeleteObject(clip);
    }
    return nullptr;
  }
  const int combined = CombineRgn(rounded, rounded, clip, RGN_AND);
  DeleteObject(clip);
  if (combined == ERROR) {
    DeleteObject(rounded);
    return nullptr;
  }
  return rounded;
}

void SyncChildFlyoutRegion(HWND child,
                           int px_w,
                           int px_h,
                           int top_radius_px,
                           int bottom_radius_px,
                           bool is_rtl) {
  const int mid_y = px_h / 2;
  const int tr = std::clamp(top_radius_px, 0, std::min(px_w, mid_y));
  const int br = std::clamp(bottom_radius_px, 0, std::min(px_w, px_h - mid_y));
  const uintptr_t key = reinterpret_cast<uintptr_t>(child);
  auto& regions = ChildFlyoutRegions();
  auto it = regions.find(key);

  if (tr <= 0 && br <= 0) {
    if (it != regions.end()) {
      if (SetWindowRgn(child, nullptr, TRUE) != 0) {
        regions.erase(it);
      }
    }
    return;
  }

  const FlyoutRgnState next{px_w, px_h, tr, br, is_rtl};
  if (it != regions.end() && it->second == next) {
    return;
  }

  // Round only the trailing corners facing the webpage (supporting independent
  // top/bottom radii to match M159 CustomCornersBackground's kTopCorner and
  // kBottomCorner); keep the leading edge flush against the window border.
  HRGN top_half =
      CreateHalfTrailingRoundedRgn(px_w, 0, mid_y, tr, /*is_top=*/true, is_rtl);
  HRGN bot_half = CreateHalfTrailingRoundedRgn(px_w, mid_y, px_h, br,
                                               /*is_top=*/false, is_rtl);
  if (!top_half || !bot_half) {
    if (top_half) {
      DeleteObject(top_half);
    }
    if (bot_half) {
      DeleteObject(bot_half);
    }
    return;
  }
  const int combined = CombineRgn(top_half, top_half, bot_half, RGN_OR);
  DeleteObject(bot_half);
  if (combined == ERROR) {
    DeleteObject(top_half);
    return;
  }
  if (!SetWindowRgn(child, top_half, TRUE)) {
    DeleteObject(top_half);
    return;
  }
  regions[key] = next;
}

void PositionChildHwnd(views::NativeViewHost* host,
                       HWND child,
                       int flyout_top_radius_dip,
                       int flyout_bottom_radius_dip) {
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
  const int top_r_px =
      flyout_top_radius_dip > 0
          ? static_cast<int>(
                std::lround(static_cast<double>(flyout_top_radius_dip) * scale))
          : 0;
  const int bottom_r_px =
      flyout_bottom_radius_dip > 0
          ? static_cast<int>(std::lround(
                static_cast<double>(flyout_bottom_radius_dip) * scale))
          : 0;
  SyncChildFlyoutRegion(child, px.w, px.h, top_r_px, bottom_r_px,
                        base::i18n::IsRTL());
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
  PositionChildHwnd(host, child, /*flyout_top_radius_dip=*/0,
                    /*flyout_bottom_radius_dip=*/0);
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view,
                                       int flyout_top_radius_dip,
                                       int flyout_bottom_radius_dip) {
  if (!host || !native_view) {
    return;
  }
  PositionChildHwnd(host, static_cast<HWND>(native_view),
                    flyout_top_radius_dip, flyout_bottom_radius_dip);
}

void DetachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* native_view) {
  if (!native_view) {
    return;
  }
  HWND child = static_cast<HWND>(native_view);
  ChildFlyoutRegions().erase(reinterpret_cast<uintptr_t>(child));
  if (IsWindow(child)) {
    SetWindowRgn(child, nullptr, FALSE);
  }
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
