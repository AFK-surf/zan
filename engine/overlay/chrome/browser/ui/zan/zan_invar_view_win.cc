#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_invar_mount.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_window_backdrop.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "base/i18n/rtl.h"
#include "base/no_destructor.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "chrome/browser/ui/zan/zan_win_flyout_region.h"
#include "ui/display/win/screen_win.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {

namespace {

constexpr UINT_PTR kZanPeekRailClickThroughSubclassId = 0x5A414E50;

// Fractional-DPI right-edge flush compensation must follow the sidebar's
// visual side (right-side LTR or left-side RTL), not raw `IsRTL()` alone.
bool IsHostFlushToVisualRightEdge(views::NativeViewHost* host) {
  bool right_side_active = false;
  if (host && host->parent() && host->parent()->GetID() == kZanShellViewId) {
    right_side_active =
        static_cast<const ZanShellView*>(host->parent())->IsRightSideActive();
  }
  return IsSidebarOnVisualRightEdge(right_side_active, base::i18n::IsRTL());
}

// Click-through subclass for Chromium's own top-level `TYPE_POPUP` parent HWND
// (not an Invar gap): without WS_EX_LAYERED, Win32's DefWindowProc returns
// HTCLIENT for `parent` even with WS_EX_TRANSPARENT set. Returning
// HTTRANSPARENT passes hit-testing through to the underlying Peek/Browser
// window while preserving DComp alpha. The embedded Invar child HWND itself is
// handled natively by Invar Order #1 (`MB_EMBED_NON_ACTIVATING |
// MB_EMBED_CLICK_THROUGH`).
LRESULT CALLBACK ZanPeekRailParentClickThroughSubclassProc(
    HWND hwnd,
    UINT msg,
    WPARAM wparam,
    LPARAM lparam,
    UINT_PTR u_id_subclass,
    DWORD_PTR /*dw_ref_data*/) {
  if (msg == WM_NCDESTROY) {
    RemoveWindowSubclass(hwnd, ZanPeekRailParentClickThroughSubclassProc,
                         u_id_subclass);
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  if (msg == WM_NCHITTEST) {
    return HTTRANSPARENT;
  }
  if (msg == WM_MOUSEACTIVATE) {
    return MA_NOACTIVATEANDEAT;
  }
  return DefSubclassProc(hwnd, msg, wparam, lparam);
}

struct FlyoutRgnState {
  int w = 0;
  int h = 0;
  int top_radius_px = 0;
  int bottom_radius_px = 0;
  bool is_rtl = false;
  bool coverage = false;
  int caption_width = 0;
  int caption_height = 0;
  bool operator==(const FlyoutRgnState&) const = default;
};

std::map<uintptr_t, FlyoutRgnState>& ChildFlyoutRegions() {
  static base::NoDestructor<std::map<uintptr_t, FlyoutRgnState>> regions;
  return *regions;
}

void SyncChildFlyoutRegion(HWND child,
                           int px_w,
                           int px_h,
                           int top_radius_px,
                           int bottom_radius_px,
                           bool is_rtl,
                           bool coverage,
                           int caption_width = 0,
                           int caption_height = 0) {
  const int mid_y = px_h / 2;
  const int tr = std::clamp(top_radius_px, 0, (std::min)(px_w / 2, mid_y));
  const int br = std::clamp(bottom_radius_px, 0, std::min(px_w / 2, px_h - mid_y));
  const uintptr_t key = reinterpret_cast<uintptr_t>(child);
  auto& regions = ChildFlyoutRegions();

  if (tr <= 0 && br <= 0 && !caption_width) {
    if (regions.contains(key)) {
      if (SetWindowRgn(child, nullptr, TRUE) != 0) {
        regions.erase(key);
      }
    }
    return;
  }

  const FlyoutRgnState next{px_w, px_h, tr, br, is_rtl, coverage,
                            caption_width, caption_height};
  if (auto it = regions.find(key); it != regions.end() && it->second == next) {
    return;
  }

  // Round all four corners of the floating flyout card (supporting independent
  // top/bottom radii while remaining symmetric across LTR and RTL). A child
  // drawn transparent antialiases its own corners: its region only keeps the
  // pixels they touch (zan_win_flyout_region.h).
  HRGN top_half = ZanFlyoutRegionHalf(px_w, 0, mid_y, tr,
                                       /*is_top=*/1, coverage);
  HRGN bot_half =
      ZanFlyoutRegionHalf(px_w, mid_y, px_h, br, /*is_top=*/0, coverage);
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
  // Keep the DWM caption controls outside the child even with the menu up.
  if (caption_width) {
    HRGN clip = CreateRectRgn(caption_width < 0 ? 0 : px_w - caption_width, 0,
                              caption_width < 0 ? -caption_width : px_w,
                              caption_height);
    const bool ok = clip && CombineRgn(top_half, top_half, clip, RGN_DIFF) != ERROR;
    if (clip) {
      DeleteObject(clip);
    }
    if (!ok) {
      DeleteObject(top_half);
      return;
    }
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
                       bool force_raise = false,
                       bool coverage = false,
                       int topbar_bottom_dip = 0,
                       int caption_width_dip = 0);

// LegacyRenderWidgetHostHWND::SetBounds (0004) and the native empty page
// must insert below the same sidebar, before Windows can compose the move.
// A queued EVENT_OBJECT_REORDER can only repair the order after the fact.
constexpr wchar_t kFlyoutProperty[] = L"Zan.FlyoutSidebar";

void ClearFlyoutProperty(HWND parent, HWND child) {
  if (parent && GetPropW(parent, kFlyoutProperty) == child) {
    RemovePropW(parent, kFlyoutProperty);
  }
}

struct DesiredChildPlacement {
  uintptr_t parent_key = 0;
  ChildHwndPlacement placement;
  int top_r_px = 0;
  int bottom_r_px = 0;
  bool is_rtl = false;
  bool force_raise = false;
  bool coverage = false;
  bool empty_page = false;
  int caption_width = 0;
  int caption_height = 0;
};

struct ChildHwndSyncState {
  uintptr_t parent_key = 0;
  bool has_applied = false;
  ChildHwndPlacement applied;
  bool in_flight = false;
  DesiredChildPlacement active;
  bool has_pending = false;
  DesiredChildPlacement pending;
};

std::map<uintptr_t, ChildHwndSyncState>& ChildHwndStates() {
  static base::NoDestructor<std::map<uintptr_t, ChildHwndSyncState>> states;
  return *states;
}

std::map<uintptr_t, uint64_t>& HostMemberZEpochs() {
  static base::NoDestructor<std::map<uintptr_t, uint64_t>> epochs;
  return *epochs;
}

constexpr int kMaxChildSyncPasses = 16;
constexpr int kMaxFlyoutWinEventDepth = 4;

HWINEVENTHOOK g_flyout_winevent_hook = nullptr;
int g_flyout_winevent_depth = 0;

bool HasActiveWinFlyoutChild() {
  for (const auto& [child_key, entry] : ChildHwndStates()) {
    if (!IsWindow(reinterpret_cast<HWND>(child_key))) {
      continue;
    }
    if (entry.has_applied && entry.applied.visible && entry.applied.flyout) {
      return true;
    }
    if (entry.has_pending && entry.pending.placement.visible &&
        entry.pending.placement.flyout) {
      return true;
    }
    if (entry.in_flight && entry.active.placement.visible &&
        entry.active.placement.flyout) {
      return true;
    }
  }
  return false;
}

bool IsFlyoutChildOccludedBySibling(HWND flyout_child, bool allow_hidden) {
  if (!IsWindow(flyout_child)) {
    return false;
  }
  if (!allow_hidden && !IsWindowVisible(flyout_child)) {
    return false;
  }
  const auto& states = ChildHwndStates();
  // In Win32 Z-order, GW_HWNDPREV walks strictly above flyout_child within the
  // same parent. If any visible non-tracked sibling (e.g.
  // LegacyRenderWidgetHostHWND) sits above flyout_child, it needs HWND_TOP.
  for (HWND above = GetWindow(flyout_child, GW_HWNDPREV); above;
       above = GetWindow(above, GW_HWNDPREV)) {
    if (IsWindowVisible(above) &&
        !states.contains(reinterpret_cast<uintptr_t>(above))) {
      return true;
    }
  }
  return false;
}

HWND ResolveOccludedFlyoutHostForWinEvent(DWORD event, HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd)) {
    return nullptr;
  }
  const auto& states = ChildHwndStates();
  if (states.contains(reinterpret_cast<uintptr_t>(hwnd))) {
    return nullptr;
  }
  auto has_occluded_flyout = [&](HWND candidate_parent) -> bool {
    if (!candidate_parent) {
      return false;
    }
    const uintptr_t pkey = reinterpret_cast<uintptr_t>(candidate_parent);
    for (const auto& [child_key, entry] : states) {
      if (entry.parent_key != pkey) {
        continue;
      }
      const bool in_flight_flyout =
          entry.in_flight &&
          ((entry.has_pending && entry.pending.placement.visible &&
            entry.pending.placement.flyout) ||
           (!entry.has_pending && entry.active.placement.visible &&
            entry.active.placement.flyout));
      const bool applied_flyout =
          entry.has_applied && entry.applied.visible && entry.applied.flyout;
      if (!applied_flyout && !in_flight_flyout) {
        continue;
      }
      HWND child = reinterpret_cast<HWND>(child_key);
      if (IsFlyoutChildOccludedBySibling(child, in_flight_flyout)) {
        return true;
      }
    }
    return false;
  };
  // EVENT_OBJECT_REORDER targets the parent container whose children were
  // reordered (e.g. host_hwnd when LegacyRenderWidgetHostHWND::SetBounds calls
  // SetWindowPos), while EVENT_OBJECT_SHOW targets the child (or grandchild).
  if (event == EVENT_OBJECT_REORDER && has_occluded_flyout(hwnd)) {
    return hwnd;
  }
  HWND parent = GetParent(hwnd);
  if (has_occluded_flyout(parent)) {
    return parent;
  }
  if (parent) {
    HWND grandparent = GetParent(parent);
    if (has_occluded_flyout(grandparent)) {
      return grandparent;
    }
  }
  return nullptr;
}

void CALLBACK ZanFlyoutSiblingWinEventProc(HWINEVENTHOOK /*hook*/,
                                           DWORD event,
                                           HWND hwnd,
                                           LONG id_object,
                                           LONG id_child,
                                           DWORD /*id_event_thread*/,
                                           DWORD /*event_time_ms*/) {
  if (id_child != CHILDID_SELF) {
    return;
  }
  if (event == EVENT_OBJECT_SHOW) {
    if (id_object != OBJID_WINDOW) {
      return;
    }
  } else if (event == EVENT_OBJECT_REORDER) {
    // Windows delivers child Z-order reorder notifications on the parent with
    // either OBJID_CLIENT (client-area child reorder) or OBJID_WINDOW.
    if (id_object != OBJID_WINDOW && id_object != OBJID_CLIENT) {
      return;
    }
  } else {
    return;
  }
  if (g_flyout_winevent_depth >= kMaxFlyoutWinEventDepth) {
    return;
  }
  HWND host_hwnd = ResolveOccludedFlyoutHostForWinEvent(event, hwnd);
  if (!host_hwnd) {
    return;
  }
  ++g_flyout_winevent_depth;
  NotifyMemberWindowRaisedPlatform(host_hwnd);
  --g_flyout_winevent_depth;
}

void SyncFlyoutWinEventHook() {
  const bool need = HasActiveWinFlyoutChild();
  if (need && !g_flyout_winevent_hook) {
    g_flyout_winevent_hook = SetWinEventHook(
        EVENT_OBJECT_SHOW, EVENT_OBJECT_REORDER, nullptr,
        ZanFlyoutSiblingWinEventProc, GetCurrentProcessId(), 0,
        WINEVENT_OUTOFCONTEXT);
  } else if (!need && g_flyout_winevent_hook) {
    HWINEVENTHOOK hook = g_flyout_winevent_hook;
    g_flyout_winevent_hook = nullptr;
    UnhookWinEvent(hook);
  }
}

struct FlyoutWinEventHookGuard {
  ~FlyoutWinEventHookGuard() { SyncFlyoutWinEventHook(); }
};

struct ChildInputConfig {
  bool forward_shortcuts = false;
  uint64_t vsync_surface_key = 0;
  PopupPointerFocus<bool> pointer_focus{};
  UINT32 touch_id = 0;
  int64_t last_vsync_kick_ms = -1;
  base::RepeatingCallback<void*()> popup_target{};
  base::RepeatingClosure blur{};
  int top_resize_passthrough_dip = 0;
};

std::map<uintptr_t, ChildInputConfig>& ChildInputConfigs() {
  static base::NoDestructor<std::map<uintptr_t, ChildInputConfig>> configs;
  return *configs;
}

std::map<uintptr_t, ForwardedChildKeyTracker>& ForwardedChildKeys() {
  static base::NoDestructor<std::map<uintptr_t, ForwardedChildKeyTracker>>
      trackers;
  return *trackers;
}

constexpr UINT_PTR kZanInvarShortcutSubclassId = 0x5A414E53;

HWND ShortcutForwardTarget(HWND hwnd) {
  HWND target = GetAncestor(hwnd, GA_ROOT);
  if (!target || target == hwnd) {
    target = GetParent(hwnd);
  }
  return (target && target != hwnd && IsWindow(target)) ? target : nullptr;
}

LRESULT CALLBACK ZanInvarShortcutSubclassProc(HWND hwnd,
                                              UINT msg,
                                              WPARAM wparam,
                                              LPARAM lparam,
                                              UINT_PTR u_id_subclass,
                                              DWORD_PTR /*dw_ref_data*/) {
  const uintptr_t child_key = reinterpret_cast<uintptr_t>(hwnd);
  if (msg == WM_NCDESTROY) {
    ForwardedChildKeys().erase(child_key);
    ChildInputConfigs().erase(child_key);
    RemoveWindowSubclass(hwnd, ZanInvarShortcutSubclassProc, u_id_subclass);
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  const bool mouse_down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN ||
                          msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN;
  auto config = ChildInputConfigs().find(child_key);
  if (msg == WM_NCHITTEST && config != ChildInputConfigs().end() &&
      config->second.top_resize_passthrough_dip > 0) {
    // INFRA-WORKAROUND(invar): Invar's legacy Win32 WS_CHILD embed (win_app.c)
    // returns HTCLIENT across its full client area, preventing WM_NCHITTEST
    // along the top resize band from reaching the parent frame. Retire with
    // ADR-012 Phase C once windowless compositing replaces WS_CHILD embeds
    // (LittleZanFrame::GetNonClientComponent already handles the windowless
    // path directly).
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root && root != hwnd && IsWindow(root)) {
      POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      if (ScreenToClient(root, &pt)) {
        UINT dpi = GetDpiForWindow(root);
        if (dpi == 0) {
          dpi = 96;
        }
        const int raw_band = MulDiv(config->second.top_resize_passthrough_dip,
                                    static_cast<int>(dpi), 96);
        const int band_px = raw_band > 1 ? raw_band : 1;
        const bool maximized = IsZoomed(root) != 0;
        const bool can_resize =
            (GetWindowLongW(root, GWL_STYLE) & WS_THICKFRAME) != 0;
        if (LittleZanChildShouldPassTopResizeHitTest(
                pt.y, band_px, maximized, /*fullscreen=*/false, can_resize)) {
          return HTTRANSPARENT;
        }
      }
    }
  }
  if (config != ChildInputConfigs().end() && config->second.forward_shortcuts) {
    auto& input = config->second;
    const UINT32 pointer = GET_POINTERID_WPARAM(wparam);
    const bool contact = msg == WM_POINTERDOWN && !input.touch_id;
    if (contact || (mouse_down && !input.touch_id)) {
      input.pointer_focus.Begin(InvarNativeViewHasFocusPlatform(hwnd));
      if (contact)
        input.touch_id = pointer;
    } else if ((pointer == input.touch_id &&
                (msg == WM_POINTERUP || msg == WM_POINTERCAPTURECHANGED)) ||
               msg == WM_CANCELMODE || msg == WM_KILLFOCUS) {
      input.touch_id = 0;
      input.pointer_focus.pressed.reset();
    }
  }
  if (msg == WM_MOUSEACTIVATE) {
    const LRESULT res = DefSubclassProc(hwnd, msg, wparam, lparam);
    // Only turn MA_ACTIVATEANDEAT into MA_ACTIVATE so normal clicks reach Invar
    // without being eaten; strictly preserve MA_NOACTIVATEANDEAT so a parent
    // requesting no activation is never activated via Invar's button-down SetFocus.
    if (res == MA_ACTIVATEANDEAT) {
      return MA_ACTIVATE;
    }
    return res;
  }
  bool forward_shortcuts = false;
  base::RepeatingCallback<void*()> popup_target;
  uint64_t vsync_key_to_kick = 0;
  if (auto cfg_it = ChildInputConfigs().find(child_key);
      cfg_it != ChildInputConfigs().end()) {
    popup_target = cfg_it->second.popup_target;
    forward_shortcuts = cfg_it->second.forward_shortcuts || popup_target;
    if (cfg_it->second.vsync_surface_key != 0 &&
        IsVsyncKickInputMessage(static_cast<uint32_t>(msg))) {
      const int64_t now_ms =
          (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds();
      if (ShouldKickInputVsyncPump(cfg_it->second.last_vsync_kick_ms, now_ms)) {
        cfg_it->second.last_vsync_kick_ms = now_ms;
        vsync_key_to_kick = cfg_it->second.vsync_surface_key;
      }
    }
  }
  if (vsync_key_to_kick != 0) {
    ZanWinVsyncPump::Get()->Kick(vsync_key_to_kick);
  }
  if (msg == WM_KILLFOCUS || msg == WM_SETFOCUS) {
    if (msg == WM_KILLFOCUS) {
      HWND next = reinterpret_cast<HWND>(wparam);
      auto live = ChildInputConfigs().find(child_key);
      if (live != ChildInputConfigs().end() && live->second.blur &&
          next != hwnd && !::IsChild(hwnd, next)) {
        // A synchronous snapshot may detach the child and erase its config.
        auto blur = live->second.blur;
        blur.Run();
      }
    }
    // wParam names the other window on both sides of a focus transfer.
    // Only the browser which received the down can bridge the round trip.
    auto& trackers = ForwardedChildKeys();
    auto it = trackers.find(child_key);
    if (it != trackers.end()) {
      it->second.KeepTarget(wparam);
      if (it->second.empty())
        trackers.erase(it);
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  const bool key_up = msg == WM_KEYUP || msg == WM_SYSKEYUP;
  const bool fresh_down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) &&
                          !(lparam & (1L << 30));
  // The browser may already have received the release while the child was
  // unfocused. A new physical press starts a new pair even in the editor.
  if (key_up || fresh_down) {
    auto& trackers = ForwardedChildKeys();
    auto it = trackers.find(child_key);
    if (it != trackers.end()) {
      HWND target = reinterpret_cast<HWND>(
          it->second.ConsumeForwardedUp(static_cast<uint32_t>(wparam)));
      if (it->second.empty())
        trackers.erase(it);
      if (key_up && target) {
        if (IsWindow(target))
          SendMessageW(target, msg, wparam, lparam);
        return 0;
      }
    }
    if (key_up)
      return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  if (!forward_shortcuts) {
    return DefSubclassProc(hwnd, msg, wparam, lparam);
  }
  if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt =
        (GetKeyState(VK_MENU) & 0x8000) != 0 || ((lparam & (1 << 29)) != 0);
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool is_syskey = (msg == WM_SYSKEYDOWN);
    const uint32_t vk = static_cast<uint32_t>(wparam);
    if (ShouldForwardChildHwndKeyToParent(vk, ctrl, alt, shift, is_syskey)) {
      HWND target = popup_target ? static_cast<HWND>(popup_target.Run())
                                 : ShortcutForwardTarget(hwnd);
      if (target) {
        // The forwarded handler can synchronously transfer focus.
        ForwardedChildKeys()[child_key].RecordForwardedDown(
            vk, reinterpret_cast<uintptr_t>(target));
        SendMessageW(target, msg, wparam, lparam);
        return 0;
      }
      if (popup_target)
        return 0;
    }
  } else if (msg == WM_SYSCHAR) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt =
        (GetKeyState(VK_MENU) & 0x8000) != 0 || ((lparam & (1 << 29)) != 0);
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    uint32_t ch = static_cast<uint32_t>(wparam);
    if (ch >= 'a' && ch <= 'z') {
      ch -= ('a' - 'A');
    }
    if (!ctrl && alt &&
        ShouldForwardChildHwndKeyToParent(ch, false, true, shift, true)) {
      return 0;
    }
  }
  const LRESULT result = DefSubclassProc(hwnd, msg, wparam, lparam);
  // The native handler may have destroyed the child or replaced its attachment.
  if (mouse_down) {
    auto live = ChildInputConfigs().find(child_key);
    if (live != ChildInputConfigs().end() && !live->second.touch_id)
      live->second.pointer_focus.pressed.reset();
  }
  return result;
}

void PositionChildHwnd(views::NativeViewHost* host,
                       HWND child,
                       int flyout_top_radius_dip,
                       int flyout_bottom_radius_dip,
                       bool flyout_active,
                       bool force_raise,
                       bool coverage,
                       int topbar_bottom_dip,
                       int caption_width_dip) {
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

  const auto& epochs = HostMemberZEpochs();
  auto eit = epochs.find(parent_key);
  const uint64_t member_z_epoch = eit != epochs.end() ? eit->second : 0;

  const gfx::Rect dip_bounds = host->ConvertRectToWidget(host->GetLocalBounds());
  DesiredChildPlacement desired;
  desired.parent_key = parent_key;
  desired.placement.member_z_epoch = member_z_epoch;
  desired.is_rtl = base::i18n::IsRTL();
  desired.force_raise = force_raise;
  desired.coverage = coverage;
  desired.empty_page = host->GetID() == kZanEmptyNtpHostViewId;
  if (host->IsDrawn() && !dip_bounds.IsEmpty()) {
    const UINT dpi = GetDpiForWindow(parent);
    const double scale = dpi > 0 ? static_cast<double>(dpi) / 96.0 : 1.0;
    ScaledPixelRect px;
    if (flyout_active) {
      auto* screen = display::win::GetScreenWin();
      const gfx::Rect bounds = screen->DIPToClientRect(parent, dip_bounds);
      px = {bounds.x(), bounds.y(), bounds.width(), bounds.height()};
      // At fractional DPI a client can end between integral Views DIPs.
      // Preserve the bottom and mirrored leading margins at the native edge.
      RECT client;
      if (GetClientRect(parent, &client)) {
        const auto root = screen->DIPToClientRect(parent, widget->GetRootView()->GetLocalBounds());
        px.h += client.bottom - root.height();
        if (IsHostFlushToVisualRightEdge(host)) {
          px.x += client.right - root.width();
        }
      }
    } else {
      px = ComputeScaledChildRect(dip_bounds.x(), dip_bounds.y(),
                                  dip_bounds.width(), dip_bounds.height(), scale);
    }
    if (px.w > 0 && px.h > 0) {
      desired.placement.visible = true;
      // The windowed NTP uses the same rounded clip and DPI math as a flyout, but
      // belongs to the page. Never include it in sidebar re-raises.
      desired.placement.flyout = flyout_active && !desired.empty_page;
      desired.placement.x = px.x;
      desired.placement.y = px.y;
      desired.placement.w = px.w;
      desired.placement.h = px.h;
      // A transparent child draws its arc at the exact scaled radius; its
      // region rounds down so it never cuts a pixel the arc touches.
      const auto radius_px = [&](int dip) {
        const double px = static_cast<double>(dip) * scale;
        return dip <= 0 ? 0
                        : static_cast<int>(coverage ? std::floor(px)
                                                    : std::lround(px));
      };
      if (caption_width_dip) {
        desired.caption_width = caption_width_dip < 0
                                    ? -radius_px(-caption_width_dip)
                                    : radius_px(caption_width_dip);
        desired.caption_height = radius_px(topbar_bottom_dip);
      }
      desired.top_r_px = radius_px(flyout_top_radius_dip);
      desired.bottom_r_px = radius_px(flyout_bottom_radius_dip);
    }
  }

  // Per-HWND single-owner desired-state serializer:
  // Any re-entrant layout call for THIS child while a Win32 call (SetWindowRgn,
  // ShowWindow, SetWindowPos) is in flight only updates `pending` and returns
  // immediately without nesting Win32 calls or blocking other child HWNDs.
  auto& states = ChildHwndStates();
  auto& st = states[key];
  if (st.parent_key != parent_key) {
    ClearFlyoutProperty(reinterpret_cast<HWND>(st.parent_key), child);
    st.in_flight = false;
    st.parent_key = parent_key;
    st.has_applied = false;
    st.has_pending = false;
  }
  const bool keep_force_raise = st.has_pending && st.pending.force_raise;
  st.pending = desired;
  if (keep_force_raise && desired.placement.visible &&
      desired.placement.flyout) {
    st.pending.force_raise = true;
  }
  st.has_pending = true;
  SyncFlyoutWinEventHook();
  if (st.in_flight) {
    return;
  }
  st.in_flight = true;
  FlyoutWinEventHookGuard hook_guard;

  for (int pass = 0;; ++pass) {
    auto it = states.find(key);
    if (it == states.end() || it->second.parent_key != parent_key ||
        !IsWindow(child) || GetParent(child) != parent) {
      if (it != states.end() && it->second.parent_key == parent_key) {
        it->second.in_flight = false;
        it->second.has_pending = false;
        it->second.has_applied = false;
      }
      if (it == states.end()) {
        ChildFlyoutRegions().erase(key);
      }
      return;
    }
    if (!it->second.has_pending) {
      it->second.in_flight = false;
      return;
    }
    if (pass >= kMaxChildSyncPasses) {
      ClearFlyoutProperty(parent, child);
      // Safety cap against pathological infinite re-entry: invalidate applied
      // placement and poison the region cache with a sentinel (instead of
      // erasing) so the next docked sync still unclips any native HRGN while
      // the next flyout sync always re-applies its rounded HRGN.
      it->second.has_applied = false;
      it->second.has_pending = false;
      it->second.in_flight = false;
      ChildFlyoutRegions()[key] = FlyoutRgnState{-1, -1, -1, -1, false};
      return;
    }

    const DesiredChildPlacement req = it->second.pending;
    it->second.active = req;
    it->second.has_pending = false;
    const bool has_prev = it->second.has_applied;
    const ChildHwndPlacement prev = it->second.applied;

    if (req.placement.visible) {
      SyncChildFlyoutRegion(child, req.placement.w, req.placement.h,
                            req.top_r_px, req.bottom_r_px, req.is_rtl,
                            req.coverage, req.caption_width,
                            req.caption_height);
      it = states.find(key);
      if (it == states.end() || it->second.parent_key != parent_key ||
          !IsWindow(child) || GetParent(child) != parent) {
        if (it != states.end() && it->second.parent_key == parent_key) {
          it->second.in_flight = false;
          it->second.has_pending = false;
          it->second.has_applied = false;
        }
        if (it == states.end()) {
          ChildFlyoutRegions().erase(key);
        }
        return;
      }
      if (it->second.has_pending) {
        // Newer layout arrived during SetWindowRgn: skip stale ShowWindow /
        // SetWindowPos and immediately apply the newer pending state.
        continue;
      }
    }

    const ChildHwndMoveAction action =
        PlanChildHwndMove(has_prev, prev, req.placement, req.force_raise);
    bool applied_ok = false;
    switch (action) {
      case ChildHwndMoveAction::kNone:
        applied_ok = false;
        break;
      case ChildHwndMoveAction::kHide:
        ShowWindow(child, SW_HIDE);
        applied_ok = true;
        break;
      case ChildHwndMoveAction::kMoveOnly:
        applied_ok =
            SetWindowPos(child, nullptr, req.placement.x, req.placement.y,
                         req.placement.w, req.placement.h,
                         SWP_NOACTIVATE | SWP_NOZORDER) != 0;
        break;
      case ChildHwndMoveAction::kShowAndRaise: {
        HWND after = HWND_TOP;
        if (req.empty_page) {
          HWND flyout = static_cast<HWND>(GetPropW(parent, kFlyoutProperty));
          if (flyout && flyout != child && GetParent(flyout) == parent &&
              IsWindowVisible(flyout)) {
            after = flyout;
          }
        }
        applied_ok =
            SetWindowPos(child, after, req.placement.x, req.placement.y,
                         req.placement.w, req.placement.h,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW) != 0;
        break;
      }
    }

    it = states.find(key);
    if (it == states.end() || it->second.parent_key != parent_key ||
        !IsWindow(child) || GetParent(child) != parent) {
      if (it != states.end() && it->second.parent_key == parent_key) {
        it->second.in_flight = false;
        it->second.has_pending = false;
        it->second.has_applied = false;
      }
      if (it == states.end()) {
        ChildFlyoutRegions().erase(key);
      }
      return;
    }
    if (applied_ok) {
      it->second.applied = req.placement;
      it->second.has_applied = true;
      if (req.placement.visible && req.placement.flyout) {
        if (action == ChildHwndMoveAction::kShowAndRaise) {
          SetPropW(parent, kFlyoutProperty, child);
        }
      } else {
        ClearFlyoutProperty(parent, child);
      }
    }
  }
}

}  // namespace

void SetInvarPopupShortcutTarget(void* native_view,
                                 base::RepeatingCallback<void*()> target) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    SetWinRemotePopupShortcutTarget(handle.remote_surface_id(),
                                    std::move(target));
    return;
  }
  const auto key = reinterpret_cast<uintptr_t>(handle.local_raw_handle());
  auto it = ChildInputConfigs().find(key);
  if (it != ChildInputConfigs().end())
    it->second.popup_target = std::move(target);
}

void NotifyMemberWindowRaisedPlatform(void* host_hwnd_ptr) {
  HWND host_hwnd = static_cast<HWND>(host_hwnd_ptr);
  if (!host_hwnd) {
    return;
  }
  const uintptr_t host_key = reinterpret_cast<uintptr_t>(host_hwnd);
  const uint64_t next_epoch = ++HostMemberZEpochs()[host_key];
  auto queue_in_flight_raise = [&](ChildHwndSyncState& entry) {
    if (entry.has_pending) {
      if (entry.pending.placement.visible && entry.pending.placement.flyout) {
        entry.pending.placement.member_z_epoch = next_epoch;
        entry.pending.force_raise = true;
      }
      return;
    }
    if (entry.active.placement.visible && entry.active.placement.flyout) {
      entry.pending = entry.active;
      entry.pending.placement.member_z_epoch = next_epoch;
      entry.pending.force_raise = true;
      entry.has_pending = true;
    }
  };
  std::vector<uintptr_t> candidates;
  for (auto& [child_key, entry] : ChildHwndStates()) {
    if (entry.parent_key != host_key) {
      continue;
    }
    if (entry.in_flight) {
      queue_in_flight_raise(entry);
      continue;
    }
    if (entry.has_applied && entry.applied.visible && entry.applied.flyout) {
      candidates.push_back(child_key);
    }
  }
  for (uintptr_t child_key : candidates) {
    auto& states = ChildHwndStates();
    auto it = states.find(child_key);
    if (it == states.end() || it->second.parent_key != host_key) {
      continue;
    }
    if (it->second.in_flight) {
      queue_in_flight_raise(it->second);
      continue;
    }
    if (!it->second.has_applied || !it->second.applied.visible ||
        !it->second.applied.flyout) {
      continue;
    }
    HWND child = reinterpret_cast<HWND>(child_key);
    if (!IsWindow(child) || GetParent(child) != host_hwnd) {
      continue;
    }
    if (SetWindowPos(child, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
      if (auto post_it = states.find(child_key);
          post_it != states.end() && post_it->second.parent_key == host_key &&
          post_it->second.has_applied) {
        post_it->second.applied.member_z_epoch = next_epoch;
      }
    }
  }
  SyncFlyoutWinEventHook();
}

void RaiseFlyoutAboveSiblingsPlatform(views::NativeViewHost* host) {
  if (!host || !HasActiveWinFlyoutChild()) {
    return;
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!parent || !IsWindow(parent)) {
    return;
  }
  NotifyMemberWindowRaisedPlatform(parent);
}

void SetInvarChildBlurCallback(void* native_view, base::RepeatingClosure blur) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    SetWinRemoteBlurCallback(handle.remote_surface_id(), std::move(blur));
    return;
  }
  auto it = ChildInputConfigs().find(
      reinterpret_cast<uintptr_t>(handle.local_raw_handle()));
  if (it != ChildInputConfigs().end())
    it->second.blur = std::move(blur);
}

void SetInvarChildTopResizePassthroughDip(void* native_view, int dip) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_null()) {
    return;
  }
  if (handle.is_remote()) {
    SetWinRemoteTopResizePassthroughDip(handle.remote_surface_id(), dip);
    return;
  }
  auto it = ChildInputConfigs().find(
      reinterpret_cast<uintptr_t>(handle.local_raw_handle()));
  if (it != ChildInputConfigs().end()) {
    it->second.top_resize_passthrough_dip = dip > 0 ? dip : 0;
  }
}

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts,
                                   uint64_t vsync_surface_key,
                                   bool /*wrap_shadow_room_passthrough*/) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || handle.is_null()) {
    return false;
  }
  if (handle.is_remote()) {
    return AttachWinRemoteSurfaceView(host, handle.remote_surface_id(),
                                      forward_browser_shortcuts);
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  HWND child = handle.local_hwnd();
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
  RemoveWindowSubclass(child, ZanInvarShortcutSubclassProc,
                       kZanInvarShortcutSubclassId);
  const uintptr_t child_key = reinterpret_cast<uintptr_t>(child);
  ForwardedChildKeys().erase(child_key);
  ChildInputConfigs().erase(child_key);
  if (forward_browser_shortcuts || vsync_surface_key != 0) {
    ChildInputConfigs()[child_key] =
        ChildInputConfig{.forward_shortcuts = forward_browser_shortcuts,
                         .vsync_surface_key = vsync_surface_key};
    if (!SetWindowSubclass(child, ZanInvarShortcutSubclassProc,
                           kZanInvarShortcutSubclassId, 0)) {
      ChildInputConfigs().erase(child_key);
      SetParent(child, prev);
      return false;
    }
  }
  auto& states = ChildHwndStates();
  if (auto it = states.find(child_key); it != states.end()) {
    ClearFlyoutProperty(reinterpret_cast<HWND>(it->second.parent_key), child);
    states.erase(it);
  }
  // Mark any prior native clip region unknown/dirty so PositionChildHwnd ->
  // SyncChildFlyoutRegion owns clearing it (and retries on subsequent syncs
  // if SetWindowRgn(child, nullptr, TRUE) returns 0).
  ChildFlyoutRegions()[reinterpret_cast<uintptr_t>(child)] =
      FlyoutRgnState{-1, -1, -1, -1, false};
  // The empty page is sized and presented by its controller after the
  // initial snapshot. Do not expose the unpainted, unclipped child here.
  if (host->GetID() != kZanEmptyNtpHostViewId) {
    PositionChildHwnd(host, child, /*flyout_top_radius_dip=*/0,
                      /*flyout_bottom_radius_dip=*/0, /*flyout_active=*/false,
                      /*force_raise=*/true);
  }
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view,
                                       int flyout_top_radius_dip,
                                       int flyout_bottom_radius_dip,
                                       bool flyout_active,
                                       bool composited_corners,
                                       bool force_raise,
                                       int caption_width_dip,
                                       int caption_height_dip) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || handle.is_null()) {
    return;
  }
  if (handle.is_remote()) {
    SyncWinRemoteSurfaceBounds(host, handle.remote_surface_id());
    return;
  }
  PositionChildHwnd(host, handle.local_hwnd(),
                    flyout_top_radius_dip, flyout_bottom_radius_dip,
                    flyout_active, force_raise, composited_corners,
                    caption_height_dip, caption_width_dip);
}

void SyncEmptyNtpBoundsPlatform(views::NativeViewHost* host,
                                void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    SyncWinRemoteSurfaceBounds(host, handle.remote_surface_id());
    return;
  }
  views::Widget* widget = host ? host->GetWidget() : nullptr;
  const bool fullscreen = widget && widget->IsFullscreen();
  // The empty page is a card as a web page is: the same corners, square in
  // fullscreen. (A windowed child is above the corner tiles, so it is cut.)
  const int radius = fullscreen ? 0 : static_cast<int>(kZanInsetCornerRadius);
  PositionChildHwnd(host, handle.local_hwnd(), radius, radius,
                    /*flyout_active=*/!fullscreen, /*force_raise=*/false,
                    /*coverage=*/false, /*topbar_bottom_dip=*/0);
}

WinFlyoutPresentProbeState QueryWinFlyoutPresentStatePlatform(
    views::NativeViewHost* host,
    void* native_view) {
  WinFlyoutPresentProbeState state;
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || handle.is_null()) {
    return state;
  }
  if (handle.is_remote()) {
    views::Widget* widget = host->GetWidget();
    HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
    state.parent_visible_and_not_iconic =
        parent && IsWindowVisible(parent) != 0 && IsIconic(parent) == 0;
    state.host_drawn_and_non_empty =
        host->IsDrawn() && !host->GetLocalBounds().IsEmpty();
    state.child_currently_visible =
        IsWinRemoteSurfaceVisible(host, handle.remote_surface_id());
    return state;
  }
  HWND child = handle.local_hwnd();
  if (!IsWindow(child)) {
    return state;
  }
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!parent || GetParent(child) != parent) {
    return state;
  }
  state.parent_visible_and_not_iconic =
      IsWindowVisible(parent) != 0 && IsIconic(parent) == 0;
  const gfx::Rect dip_bounds =
      host->ConvertRectToWidget(host->GetLocalBounds());
  state.host_drawn_and_non_empty = host->IsDrawn() && !dip_bounds.IsEmpty();
  const auto& states = ChildHwndStates();
  auto it = states.find(reinterpret_cast<uintptr_t>(child));
  if (it != states.end() &&
      it->second.parent_key == reinterpret_cast<uintptr_t>(parent)) {
    state.hwnd_sync_in_flight = it->second.in_flight;
    if (it->second.has_applied && it->second.applied.visible) {
      state.child_currently_visible = true;
    }
  }
  if (IsWindowVisible(child) != 0) {
    state.child_currently_visible = true;
  }
  return state;
}

bool PrepareHiddenFlyoutChildHwndPlatform(
    views::NativeViewHost* host,
    void* native_view,
    int32_t surface_id,
    zan_invar_set_bounds_fn set_bounds_fn) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || handle.is_null() || handle.is_remote()) {
    return false;
  }
  HWND child = handle.local_hwnd();
  views::Widget* widget = host->GetWidget();
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!parent || !IsWindow(child) || GetParent(child) != parent) {
    return false;
  }
  if (!IsWindowVisible(parent) || IsIconic(parent) || IsWindowVisible(child)) {
    return false;
  }
  const auto& states = ChildHwndStates();
  if (auto it = states.find(reinterpret_cast<uintptr_t>(child));
      it != states.end() &&
      it->second.parent_key == reinterpret_cast<uintptr_t>(parent) &&
      (it->second.in_flight ||
       (it->second.has_applied && it->second.applied.visible))) {
    return false;
  }
  const gfx::Rect dip_bounds =
      host->ConvertRectToWidget(host->GetLocalBounds());
  if (!host->IsDrawn() || dip_bounds.IsEmpty()) {
    return false;
  }
  auto* screen = display::win::GetScreenWin();
  const gfx::Rect bounds = screen->DIPToClientRect(parent, dip_bounds);
  ScaledPixelRect px{bounds.x(), bounds.y(), bounds.width(), bounds.height()};
  RECT client;
  if (GetClientRect(parent, &client)) {
    const auto root = screen->DIPToClientRect(
        parent, widget->GetRootView()->GetLocalBounds());
    px.h += client.bottom - root.height();
    if (IsHostFlushToVisualRightEdge(host)) {
      px.x += client.right - root.width();
    }
  }
  if (px.w <= 0 || px.h <= 0) {
    return false;
  }
  // Size and position the child HWND while still hidden (no SWP_SHOWWINDOW, no
  // `st.in_flight` lock) via Invar's `mb_embed_set_bounds` so
  // `zan_invar_present_now*()` renders at the exact target flyout size before
  // `PositionChildHwnd()` reveals and raises it.
  if (set_bounds_fn != nullptr) {
    if (surface_id <= 0 ||
        set_bounds_fn(surface_id, px.x, px.y, px.w, px.h) == 0) {
      return false;
    }
  } else if (!SetWindowPos(child, nullptr, px.x, px.y, px.w, px.h,
                           SWP_NOACTIVATE | SWP_NOZORDER)) {
    // Legacy compatibility fallback for older hot-loaded DLLs that do not
    // export `zan_invar_set_bounds`.
    return false;
  }
  return IsWindow(child) != 0 && GetParent(child) == parent &&
         IsWindowVisible(child) == 0;
}

bool MountPeekRailViewPlatform(views::NativeViewHost* host, void* view) {
  if (!AttachInvarNativeViewPlatform(host, view)) {
    return false;
  }
  views::Widget* widget = host ? host->GetWidget() : nullptr;
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!parent || !::IsWindow(parent)) {
    UnmountPeekRailViewPlatform(host, view);
    return false;
  }
  // Layer boundary: `parent` is Chromium's own TYPE_POPUP HWND (not an Invar
  // gap) and must return HTTRANSPARENT to pass clicks through without breaking
  // DComp alpha; `child` is Invar's embedded HWND and is handled natively by
  // Invar Order #1 (`MB_EMBED_NON_ACTIVATING | MB_EMBED_CLICK_THROUGH`).
  ::SetWindowLongPtrW(parent, GWL_EXSTYLE,
                      ::GetWindowLongPtrW(parent, GWL_EXSTYLE) |
                          WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
  ::SetWindowPos(parent, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                     SWP_FRAMECHANGED);
  if (!::SetWindowSubclass(parent, ZanPeekRailParentClickThroughSubclassProc,
                           kZanPeekRailClickThroughSubclassId, 0)) {
    UnmountPeekRailViewPlatform(host, view);
    return false;
  }
  return true;
}

bool PeekRailViewMountedPlatform(views::NativeViewHost* host, void* view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(view);
  if (handle.is_remote()) {
    return WinRemoteSurfaceMounted(host, handle.remote_surface_id());
  }
  struct Os {
    bool Alive(HWND hwnd) const { return ::IsWindow(hwnd); }
    HWND ParentOf(HWND hwnd) const { return ::GetParent(hwnd); }
  };
  views::Widget* widget = host ? host->GetWidget() : nullptr;
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  HWND child = handle.local_hwnd();
  // Mounted by SetParent() alone: the host holds no view to compare.
  return InvarViewMounted(child, parent, std::optional<HWND>(), Os());
}

void UnmountPeekRailViewPlatform(views::NativeViewHost* host, void* view) {
  views::Widget* widget = host ? host->GetWidget() : nullptr;
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (parent && ::IsWindow(parent)) {
    ::RemoveWindowSubclass(parent, ZanPeekRailParentClickThroughSubclassProc,
                           kZanPeekRailClickThroughSubclassId);
  }
  if (view) {
    DetachInvarNativeViewPlatform(host, view);  // parked, out of the popup
  }
}

void SetSidebarShadowRoomPassthroughPlatform(views::NativeViewHost* /*host*/,
                                             int /*shadow_room_dip*/,
                                             bool /*visual_right_side*/) {}

void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_null()) {
    return;
  }
  if (handle.is_remote()) {
    DetachWinRemoteSurfaceView(host, handle.remote_surface_id());
    return;
  }
  HWND child = handle.local_hwnd();
  ChildFlyoutRegions().erase(reinterpret_cast<uintptr_t>(child));
  auto& states = ChildHwndStates();
  uintptr_t detached_parent = 0;
  if (auto it = states.find(reinterpret_cast<uintptr_t>(child));
      it != states.end()) {
    detached_parent = it->second.parent_key;
    ClearFlyoutProperty(reinterpret_cast<HWND>(detached_parent), child);
    states.erase(it);
  }
  SyncFlyoutWinEventHook();
  if (detached_parent != 0) {
    bool parent_still_used = false;
    for (const auto& [k, entry] : states) {
      if (entry.parent_key == detached_parent) {
        parent_still_used = true;
        break;
      }
    }
    if (!parent_still_used) {
      HostMemberZEpochs().erase(detached_parent);
    }
  }
  ForwardedChildKeys().erase(reinterpret_cast<uintptr_t>(child));
  ChildInputConfigs().erase(reinterpret_cast<uintptr_t>(child));
  if (IsWindow(child)) {
    RemoveWindowSubclass(child, ZanInvarShortcutSubclassProc,
                         kZanInvarShortcutSubclassId);
    SetWindowRgn(child, nullptr, FALSE);
  }
  ShowWindow(child, SW_HIDE);
  // Park back on HWND_MESSAGE so parent Chromium Widget teardown never
  // cascades DestroyWindow onto the Invar child HWND before mb_embed_detach.
  SetParent(child, HWND_MESSAGE);
  SyncFlyoutWinEventHook();
}

void FocusInvarNativeViewPlatform(views::NativeViewHost* host,
                                  void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_null()) {
    return;
  }
  if (handle.is_remote()) {
    FocusWinRemoteSurface(host, handle.remote_surface_id());
    return;
  }
  HWND child = handle.local_hwnd();
  if (IsWindow(child) && GetFocus() != child) {
    SetFocus(child);
  }
}

bool InvarNativeViewHasFocusPlatform(void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    return WinRemoteSurfaceHasFocus(handle.remote_surface_id());
  }
  HWND child = handle.local_hwnd();
  HWND focused = GetFocus();
  return child && focused && (focused == child || IsChild(child, focused));
}

bool PointerStartedInSidebarPlatform(void* native_view, bool keyboard) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    return WinRemotePointerStartedInSidebar(handle.remote_surface_id(),
                                            keyboard);
  }
  auto it = ChildInputConfigs().find(
      reinterpret_cast<uintptr_t>(handle.local_raw_handle()));
  const bool current = keyboard || InvarNativeViewHasFocusPlatform(native_view);
  return it == ChildInputConfigs().end() ? current :
      it->second.pointer_focus.Open(current, keyboard);
}

void NotePopupPointerRequestPlatform(void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    WinRemoteNotePopupPointerRequest(handle.remote_surface_id());
    return;
  }
  auto it = ChildInputConfigs().find(
      reinterpret_cast<uintptr_t>(handle.local_raw_handle()));
  if (it != ChildInputConfigs().end())
    it->second.pointer_focus.Request();
}

bool FinishPopupPointerPlatform(void* native_view, bool /*restore_previous*/) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    WinRemoteFinishPopupPointer(handle.remote_surface_id());
    return true;
  }
  auto it = ChildInputConfigs().find(
      reinterpret_cast<uintptr_t>(handle.local_raw_handle()));
  if (it != ChildInputConfigs().end())
    it->second.pointer_focus.open.reset();
  return true;
}

void ResetPopupPointerPlatform(void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    WinRemoteResetPopupPointer(handle.remote_surface_id());
    return;
  }
  auto it = ChildInputConfigs().find(
      reinterpret_cast<uintptr_t>(handle.local_raw_handle()));
  if (it != ChildInputConfigs().end()) {
    it->second.pointer_focus = {};
    it->second.touch_id = 0;
  }
}

bool CanFocusPopupWindowPlatform(views::Widget* widget) {
  HWND window = widget ? views::HWNDForWidget(widget) : nullptr;
  HWND root = window ? GetAncestor(window, GA_ROOT) : nullptr;
  return root && IsWindowEnabled(window) && IsWindowEnabled(root) &&
         GetForegroundWindow() == root;
}

bool ReclaimBrowserHostFocusPlatform(views::Widget* widget) {
  HWND host = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!host || !IsWindow(host)) {
    return false;
  }
  HWND root = GetAncestor(host, GA_ROOT);
  const bool root_active = root != nullptr && GetActiveWindow() == root;
  const bool enabled =
      IsWindowEnabled(host) != FALSE && (!root || IsWindowEnabled(root) != FALSE);
  HWND focused = GetFocus();
  if (focused == host) {
    return root_active && enabled;
  }
  if (!ShouldReclaimWinHostFocusOnInput(
          /*host_valid=*/true, enabled, root_active,
          /*focused_equals_host=*/false,
          /*focused_null_or_same_root=*/!focused ||
              GetAncestor(focused, GA_ROOT) == root)) {
    return false;
  }
  SetFocus(host);
  return GetFocus() == host;
}

namespace {

constexpr UINT_PTR kZanOnboardingPointerGateTimerId = 0x5A414E60u;

struct WinPointerGateState {
  HWND overlay = nullptr;
  HWND child = nullptr;
  RECT gate_px{0, 0, 0, 0};
  POINT last_cursor{-1, -1};
  LONG_PTR orig_ex = 0;
  bool has_last = false;
  bool click_through = false;
  bool dragging_card = false;
};

std::map<uintptr_t, WinPointerGateState>& PointerGates() {
  static base::NoDestructor<std::map<uintptr_t, WinPointerGateState>> kMap;
  return *kMap;
}

void ApplyPointerGateClickThrough(WinPointerGateState& gate, bool through) {
  if (!gate.overlay || !IsWindow(gate.overlay)) {
    gate.click_through = false;
    return;
  }
  if (gate.click_through == through)
    return;
  gate.click_through = through;
  if (through) {
    const LONG_PTR next = gate.orig_ex | WS_EX_LAYERED | WS_EX_TRANSPARENT;
    SetWindowLongPtrW(gate.overlay, GWL_EXSTYLE, next);
    if ((gate.orig_ex & WS_EX_NOREDIRECTIONBITMAP) == 0 &&
        (gate.orig_ex & WS_EX_LAYERED) == 0) {
      SetLayeredWindowAttributes(gate.overlay, 0, 255, LWA_ALPHA);
    }
  } else {
    SetWindowLongPtrW(gate.overlay, GWL_EXSTYLE, gate.orig_ex);
  }
}

void CALLBACK OnboardingPointerGateTimerProc(HWND hwnd,
                                             UINT /*msg*/,
                                             UINT_PTR id,
                                             DWORD /*time*/) {
  auto& gates = PointerGates();
  const uintptr_t key = reinterpret_cast<uintptr_t>(hwnd);
  auto it = gates.find(key);
  if (it == gates.end() || !it->second.overlay || it->second.overlay != hwnd ||
      !IsWindow(hwnd)) {
    KillTimer(hwnd, id);
    if (it != gates.end())
      gates.erase(it);
    return;
  }
  auto& gate = it->second;
  POINT pt{0, 0};
  if (!GetCursorPos(&pt))
    return;
  const bool inside = PtInRect(&gate.gate_px, pt) != 0;
  const bool lbtn = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
  if (lbtn && inside && !gate.dragging_card) {
    gate.dragging_card = true;
  } else if (!lbtn && gate.dragging_card) {
    gate.dragging_card = false;
  }
  ApplyPointerGateClickThrough(gate, !inside && !gate.dragging_card);
  if (inside || !gate.child || !IsWindow(gate.child))
    return;
  if (gate.has_last && pt.x == gate.last_cursor.x &&
      pt.y == gate.last_cursor.y) {
    return;
  }
  gate.last_cursor = pt;
  gate.has_last = true;
  POINT client = pt;
  if (ScreenToClient(gate.child, &client)) {
    PostMessageW(gate.child, WM_MOUSEMOVE, 0,
                 MAKELPARAM(static_cast<short>(client.x),
                            static_cast<short>(client.y)));
  }
}

std::map<uintptr_t, LONG_PTR>& UnseenSavedExStyles() {
  static base::NoDestructor<std::map<uintptr_t, LONG_PTR>> kMap;
  return *kMap;
}

}  // namespace

// Windows remote surfaces are cloaked across Prepare() -> first presentation
// directly inside RemoteHostWin (DWMWA_CLOAK), so the overlay widget cloak is a
// no-op on Windows.
void SetOverlayFrameCloakedPlatform(views::Widget* /*widget*/, bool /*cloaked*/) {}

void SetWindowUnseenPlatform(views::Widget* widget, bool unseen) {
  auto& saved = UnseenSavedExStyles();
  for (auto it = saved.begin(); it != saved.end();) {
    if (!IsWindow(reinterpret_cast<HWND>(it->first)))
      it = saved.erase(it);
    else
      ++it;
  }
  HWND hwnd = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!hwnd || !IsWindow(hwnd))
    return;
  const uintptr_t key = reinterpret_cast<uintptr_t>(hwnd);
  if (unseen) {
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (saved.find(key) == saved.end())
      saved[key] = ex;
    // Windows 11 propagates DWMWA_CLOAK from an owner HWND to its owned
    // top-level overlay HWND, hiding the onboarding stage itself. Layering the
    // browser HWND to alpha=0 + WS_EX_TRANSPARENT hides and passes input
    // through it while keeping the owned overlay uncloaked and visible.
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE,
                      ex | WS_EX_LAYERED | WS_EX_TRANSPARENT);
    SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                     SWP_FRAMECHANGED);
  } else {
    auto it = saved.find(key);
    if (it == saved.end())
      return;
    const LONG_PTR orig_ex = it->second;
    saved.erase(it);
    if (widget->IsClosed())
      return;
    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, orig_ex);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                     SWP_FRAMECHANGED);
    RedrawWindow(hwnd, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    WakeNativeWindowOcclusionWin(hwnd);
  }
}

void SetUnderDockShadePlatform(int /*x*/,
                               int /*y*/,
                               int /*width*/,
                               int /*height*/,
                               int /*rgb*/,
                               double /*alpha*/) {}

bool SetWindowPointerGatePlatform(views::Widget* widget,
                                  void* native_view,
                                  int x,
                                  int y,
                                  int width,
                                  int height) {
  auto& gates = PointerGates();
  for (auto it = gates.begin(); it != gates.end();) {
    if (!IsWindow(reinterpret_cast<HWND>(it->first)))
      it = gates.erase(it);
    else
      ++it;
  }
  HWND overlay = widget ? views::HWNDForWidget(widget) : nullptr;
  const bool clearing = width <= 0 || height <= 0;
  if (!overlay || !IsWindow(overlay))
    return clearing;

  const uintptr_t key = reinterpret_cast<uintptr_t>(overlay);
  auto existing = gates.find(key);
  if (clearing) {
    if (existing != gates.end()) {
      KillTimer(overlay, kZanOnboardingPointerGateTimerId);
      ApplyPointerGateClickThrough(existing->second, false);
      gates.erase(existing);
    }
    return true;
  }

  auto* screen = display::win::GetScreenWin();
  if (!screen) {
    if (existing != gates.end()) {
      KillTimer(overlay, kZanOnboardingPointerGateTimerId);
      ApplyPointerGateClickThrough(existing->second, false);
      gates.erase(existing);
    }
    return false;
  }

  LONG_PTR orig_ex = 0;
  bool was_dragging = false;
  if (existing != gates.end()) {
    orig_ex = existing->second.orig_ex;
    was_dragging = existing->second.dragging_card;
    KillTimer(overlay, kZanOnboardingPointerGateTimerId);
    ApplyPointerGateClickThrough(existing->second, false);
    gates.erase(existing);
  } else {
    orig_ex = GetWindowLongPtrW(overlay, GWL_EXSTYLE);
  }

  const gfx::Rect px =
      screen->DIPToScreenRect(overlay, gfx::Rect(x, y, width, height));
  WinPointerGateState next;
  next.overlay = overlay;
  next.child = WinNativeSurfaceHandle::FromRaw(native_view).local_hwnd();
  next.gate_px = RECT{px.x(), px.y(), px.right(), px.bottom()};
  next.orig_ex = orig_ex;
  next.dragging_card = was_dragging;
  gates[key] = next;

  if (SetTimer(overlay, kZanOnboardingPointerGateTimerId, 16,
               &OnboardingPointerGateTimerProc) == 0) {
    gates.erase(key);
    return false;
  }

  OnboardingPointerGateTimerProc(overlay, WM_TIMER,
                                 kZanOnboardingPointerGateTimerId, 0);
  return true;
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

}  // namespace zan
