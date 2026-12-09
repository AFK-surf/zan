#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#include <windows.h>
#include <commctrl.h>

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
                       int flyout_bottom_radius_dip,
                       bool flyout_active = false,
                       bool force_raise = false);

struct CachedChildHwndEntry {
  uintptr_t parent_key = 0;
  ChildHwndPlacement placement;
};

std::map<uintptr_t, CachedChildHwndEntry>& ChildHwndPlacements() {
  static base::NoDestructor<std::map<uintptr_t, CachedChildHwndEntry>>
      placements;
  return *placements;
}

std::map<uintptr_t, uint64_t>& HostMemberZEpochs() {
  static base::NoDestructor<std::map<uintptr_t, uint64_t>> epochs;
  return *epochs;
}

constexpr UINT_PTR kZanSidebarShortcutSubclassId = 0x5A414E53u;

struct SidebarShortcutSubclassState {
  bool suppress_next_syschar = false;
  base::RepeatingClosure on_toggle_sidebar;
};

std::map<uintptr_t, SidebarShortcutSubclassState>& SidebarShortcutStates() {
  static base::NoDestructor<std::map<uintptr_t, SidebarShortcutSubclassState>>
      states;
  return *states;
}

LRESULT CALLBACK ZanSidebarShortcutSubclassProc(HWND hwnd,
                                                UINT msg,
                                                WPARAM wparam,
                                                LPARAM lparam,
                                                UINT_PTR subclass_id,
                                                DWORD_PTR /*ref_data*/) {
  const uintptr_t key = reinterpret_cast<uintptr_t>(hwnd);
  if (msg == WM_NCDESTROY) {
    SidebarShortcutStates().erase(key);
    RemoveWindowSubclass(hwnd, ZanSidebarShortcutSubclassProc, subclass_id);
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  if (msg == WM_SYSCHAR) {
    auto& states = SidebarShortcutStates();
    if (auto it = states.find(key);
        it != states.end() && it->second.suppress_next_syschar) {
      it->second.suppress_next_syschar = false;
      return 0;
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const ChildHwndKeyAction action = ClassifyChildHwndKey(
        static_cast<uint32_t>(wparam), ctrl, alt, shift, msg == WM_SYSKEYDOWN);
    if (action == ChildHwndKeyAction::kToggleSidebar) {
      // Ignore Win32 key auto-repeat (bit 30 of lparam) so one press toggles once.
      const bool is_repeat = (static_cast<uint64_t>(lparam) & 0x40000000ULL) != 0;
      if (!is_repeat) {
        base::RepeatingClosure cb;
        if (auto it = SidebarShortcutStates().find(key);
            it != SidebarShortcutStates().end()) {
          cb = it->second.on_toggle_sidebar;
        }
        if (cb) {
          cb.Run();
        }
      }
      return 0;
    }
    if (action == ChildHwndKeyAction::kForwardToParent) {
      HWND parent = GetParent(hwnd);
      if (parent && parent != HWND_MESSAGE && IsWindow(parent)) {
        if (msg == WM_SYSKEYDOWN) {
          SidebarShortcutStates()[key].suppress_next_syschar = true;
        }
        return SendMessageW(parent, msg, wparam, lparam);
      }
    }
  }
  return DefSubclassProc(hwnd, msg, wparam, lparam);
}

void PositionChildHwnd(views::NativeViewHost* host,
                       HWND child,
                       int flyout_top_radius_dip,
                       int flyout_bottom_radius_dip,
                       bool flyout_active,
                       bool force_raise) {
  if (!host || !child || !IsWindow(child)) {
    return;
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!parent || GetParent(child) != parent) {
    return;
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(child);
  const uintptr_t parent_key = reinterpret_cast<uintptr_t>(parent);
  auto& placements = ChildHwndPlacements();
  auto pit = placements.find(key);
  const bool has_prev =
      pit != placements.end() && pit->second.parent_key == parent_key;
  const ChildHwndPlacement prev =
      has_prev ? pit->second.placement : ChildHwndPlacement{};

  const auto& epochs = HostMemberZEpochs();
  auto eit = epochs.find(parent_key);
  const uint64_t member_z_epoch = eit != epochs.end() ? eit->second : 0;

  const gfx::Rect dip_bounds = host->ConvertRectToWidget(host->GetLocalBounds());
  ChildHwndPlacement next;
  next.member_z_epoch = member_z_epoch;
  int top_r_px = 0;
  int bottom_r_px = 0;
  if (host->IsDrawn() && !dip_bounds.IsEmpty()) {
    const UINT dpi = GetDpiForWindow(parent);
    const double scale = dpi > 0 ? static_cast<double>(dpi) / 96.0 : 1.0;
    const ScaledPixelRect px = ComputeScaledChildRect(
        dip_bounds.x(), dip_bounds.y(), dip_bounds.width(), dip_bounds.height(),
        scale);
    if (px.w > 0 && px.h > 0) {
      next.visible = true;
      next.flyout = flyout_active || flyout_top_radius_dip > 0 ||
                    flyout_bottom_radius_dip > 0;
      next.x = px.x;
      next.y = px.y;
      next.w = px.w;
      next.h = px.h;
      top_r_px =
          flyout_top_radius_dip > 0
              ? static_cast<int>(std::lround(
                    static_cast<double>(flyout_top_radius_dip) * scale))
              : 0;
      bottom_r_px =
          flyout_bottom_radius_dip > 0
              ? static_cast<int>(std::lround(
                    static_cast<double>(flyout_bottom_radius_dip) * scale))
              : 0;
    }
  }

  if (next.visible) {
    SyncChildFlyoutRegion(child, next.w, next.h, top_r_px, bottom_r_px,
                          base::i18n::IsRTL());
  }

  const ChildHwndMoveAction action =
      PlanChildHwndMove(has_prev, prev, next, force_raise);
  switch (action) {
    case ChildHwndMoveAction::kNone:
      return;
    case ChildHwndMoveAction::kHide:
      ShowWindow(child, SW_HIDE);
      placements[key] = CachedChildHwndEntry{parent_key, next};
      return;
    case ChildHwndMoveAction::kMoveOnly:
      if (SetWindowPos(child, nullptr, next.x, next.y, next.w, next.h,
                       SWP_NOACTIVATE | SWP_NOZORDER)) {
        placements[key] = CachedChildHwndEntry{parent_key, next};
      }
      return;
    case ChildHwndMoveAction::kShowAndRaise:
      if (SetWindowPos(child, HWND_TOP, next.x, next.y, next.w, next.h,
                       SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
        placements[key] = CachedChildHwndEntry{parent_key, next};
      }
      return;
  }
}

}  // namespace

void NotifyMemberWindowRaisedPlatform(void* host_hwnd_ptr) {
  HWND host_hwnd = static_cast<HWND>(host_hwnd_ptr);
  if (!host_hwnd) {
    return;
  }
  const uintptr_t host_key = reinterpret_cast<uintptr_t>(host_hwnd);
  const uint64_t next_epoch = ++HostMemberZEpochs()[host_key];
  for (auto& [child_key, entry] : ChildHwndPlacements()) {
    if (entry.parent_key != host_key || !entry.placement.visible ||
        !entry.placement.flyout) {
      continue;
    }
    HWND child = reinterpret_cast<HWND>(child_key);
    if (!IsWindow(child)) {
      continue;
    }
    if (SetWindowPos(child, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
      entry.placement.member_z_epoch = next_epoch;
    }
  }
}

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts,
                                   base::RepeatingClosure on_toggle_sidebar) {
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
  const uintptr_t child_key = reinterpret_cast<uintptr_t>(child);
  if (forward_browser_shortcuts) {
    SidebarShortcutSubclassState st;
    st.on_toggle_sidebar = std::move(on_toggle_sidebar);
    SidebarShortcutStates()[child_key] = std::move(st);
    SetWindowSubclass(child, ZanSidebarShortcutSubclassProc,
                      kZanSidebarShortcutSubclassId, 0);
  } else {
    SidebarShortcutStates().erase(child_key);
    RemoveWindowSubclass(child, ZanSidebarShortcutSubclassProc,
                         kZanSidebarShortcutSubclassId);
  }
  ChildHwndPlacements().erase(child_key);
  PositionChildHwnd(host, child, /*flyout_top_radius_dip=*/0,
                    /*flyout_bottom_radius_dip=*/0, /*flyout_active=*/false,
                    /*force_raise=*/true);
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view,
                                       int flyout_top_radius_dip,
                                       int flyout_bottom_radius_dip,
                                       bool flyout_active) {
  if (!host || !native_view) {
    return;
  }
  PositionChildHwnd(host, static_cast<HWND>(native_view),
                    flyout_top_radius_dip, flyout_bottom_radius_dip,
                    flyout_active);
}

void DetachInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                   void* native_view) {
  if (!native_view) {
    return;
  }
  HWND child = static_cast<HWND>(native_view);
  ChildFlyoutRegions().erase(reinterpret_cast<uintptr_t>(child));
  auto& placements = ChildHwndPlacements();
  uintptr_t detached_parent = 0;
  if (auto it = placements.find(reinterpret_cast<uintptr_t>(child));
      it != placements.end()) {
    detached_parent = it->second.parent_key;
    placements.erase(it);
  }
  if (detached_parent != 0) {
    bool parent_still_used = false;
    for (const auto& [k, entry] : placements) {
      if (entry.parent_key == detached_parent) {
        parent_still_used = true;
        break;
      }
    }
    if (!parent_still_used) {
      HostMemberZEpochs().erase(detached_parent);
    }
  }
  if (IsWindow(child)) {
    RemoveWindowSubclass(child, ZanSidebarShortcutSubclassProc,
                         kZanSidebarShortcutSubclassId);
    SetWindowRgn(child, nullptr, FALSE);
  }
  SidebarShortcutStates().erase(reinterpret_cast<uintptr_t>(child));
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
