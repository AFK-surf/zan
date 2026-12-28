#include "chrome/browser/ui/zan/zan_download_drag_platform.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_window_backdrop.h"

#include <windows.h>
#include <commctrl.h>

#include <cstdint>
#include <map>
#include <utility>

#include "base/no_destructor.h"
#include "ui/display/win/screen_win.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {

namespace {

constexpr UINT_PTR kZanPeekRailClickThroughSubclassId = 0x5A414E50;

// Click-through subclass for Chromium's own top-level `TYPE_POPUP` parent HWND
// (not an Invar gap): without WS_EX_LAYERED, Win32's DefWindowProc returns
// HTCLIENT for `parent` even with WS_EX_TRANSPARENT set. Returning
// HTTRANSPARENT passes hit-testing through to the underlying Peek/Browser
// window while preserving DComp alpha.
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

}  // namespace

void SetInvarPopupShortcutTarget(void* native_view,
                                 base::RepeatingCallback<void*()> target) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    SetWinRemotePopupShortcutTarget(handle.remote_surface_id(),
                                    std::move(target));
  }
}

void NotifyMemberWindowRaisedPlatform(void* /*host_hwnd_ptr*/) {}

void RaiseFlyoutAboveSiblingsPlatform(views::NativeViewHost* /*host*/) {}

void SetInvarChildBlurCallback(void* native_view, base::RepeatingClosure blur) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    SetWinRemoteBlurCallback(handle.remote_surface_id(), std::move(blur));
  }
}

void SetInvarPointerGestureCallbackPlatform(
    void* native_view,
    base::RepeatingCallback<void(bool left_down)> callback) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    SetWinRemotePointerGestureCallback(handle.remote_surface_id(),
                                       std::move(callback));
  }
}

void SetInvarChildTopResizePassthroughDip(void* native_view, int dip) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    SetWinRemoteTopResizePassthroughDip(handle.remote_surface_id(), dip);
  }
}

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts,
                                   uint64_t /*vsync_surface_key*/,
                                   bool /*wrap_shadow_room_passthrough*/) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || !handle.is_remote()) {
    return false;
  }
  return AttachWinRemoteSurfaceView(host, handle.remote_surface_id(),
                                    forward_browser_shortcuts);
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view,
                                       int /*flyout_top_radius_dip*/,
                                       int /*flyout_bottom_radius_dip*/,
                                       bool /*flyout_active*/,
                                       bool /*composited_corners*/,
                                       bool /*force_raise*/,
                                       int /*caption_width_dip*/,
                                       int /*caption_height_dip*/) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || !handle.is_remote()) {
    return;
  }
  SyncWinRemoteSurfaceBounds(host, handle.remote_surface_id());
}

void SyncEmptyNtpBoundsPlatform(views::NativeViewHost* host,
                                void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || !handle.is_remote()) {
    return;
  }
  SyncWinRemoteSurfaceBounds(host, handle.remote_surface_id());
}

WinFlyoutPresentProbeState QueryWinFlyoutPresentStatePlatform(
    views::NativeViewHost* host,
    void* native_view) {
  WinFlyoutPresentProbeState state;
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (!host || !handle.is_remote()) {
    return state;
  }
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

bool PrepareHiddenFlyoutChildHwndPlatform(
    views::NativeViewHost* /*host*/,
    void* native_view,
    int32_t /*surface_id*/,
    zan_invar_set_bounds_fn /*set_bounds_fn*/) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    return false;
  }
  return false;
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
  return false;
}

void UnmountPeekRailViewPlatform(views::NativeViewHost* host, void* view) {
  views::Widget* widget = host ? host->GetWidget() : nullptr;
  HWND parent = widget ? views::HWNDForWidget(widget) : nullptr;
  if (parent && ::IsWindow(parent)) {
    ::RemoveWindowSubclass(parent, ZanPeekRailParentClickThroughSubclassProc,
                           kZanPeekRailClickThroughSubclassId);
  }
  if (view) {
    DetachInvarNativeViewPlatform(host, view);
  }
}

void SetSidebarShadowRoomPassthroughPlatform(views::NativeViewHost* /*host*/,
                                             int /*shadow_room_dip*/,
                                             bool /*visual_right_side*/) {}

void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    DetachWinRemoteSurfaceView(host, handle.remote_surface_id());
  }
}

void FocusInvarNativeViewPlatform(views::NativeViewHost* host,
                                  void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    FocusWinRemoteSurface(host, handle.remote_surface_id());
  }
}

bool InvarNativeViewHasFocusPlatform(void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    return WinRemoteSurfaceHasFocus(handle.remote_surface_id());
  }
  return false;
}

bool PointerStartedInSidebarPlatform(void* native_view, bool keyboard) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    return WinRemotePointerStartedInSidebar(handle.remote_surface_id(),
                                            keyboard);
  }
  return keyboard;
}

void NotePopupPointerRequestPlatform(void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    WinRemoteNotePopupPointerRequest(handle.remote_surface_id());
  }
}

bool FinishPopupPointerPlatform(void* native_view, bool /*restore_previous*/) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    WinRemoteFinishPopupPointer(handle.remote_surface_id());
    return true;
  }
  return true;
}

void ResetPopupPointerPlatform(void* native_view) {
  const auto handle = WinNativeSurfaceHandle::FromRaw(native_view);
  if (handle.is_remote()) {
    WinRemoteResetPopupPointer(handle.remote_surface_id());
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
