#include "chrome/browser/ui/zan/zan_window_group.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>

#include "ui/display/win/screen_win.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {

namespace {

constexpr UINT_PTR kMemberNcSubclassId = 0x5A414E31;  // 'ZAN1'

LRESULT CALLBACK MemberZeroNcInsetsSubclassProc(HWND hwnd,
                                                UINT msg,
                                                WPARAM wparam,
                                                LPARAM lparam,
                                                UINT_PTR subclass_id,
                                                DWORD_PTR /*ref_data*/) {
  if (msg == WM_NCCALCSIZE) {
    // Bypass BrowserDesktopWindowTreeHostWin::GetClientAreaInsets(), which
    // subtracts 7px L/R/B non-client resize borders even on WS_CHILD members.
    // Leaving the rect untouched gives exact 0px client insets on all 4 edges.
    return 0;
  }
  if (msg == WM_NCDESTROY) {
    ::RemoveWindowSubclass(hwnd, MemberZeroNcInsetsSubclassProc, subclass_id);
  }
  return ::DefSubclassProc(hwnd, msg, wparam, lparam);
}

}  // namespace

bool AttachAndConfigureMemberWindowPlatform(views::Widget* member_widget,
                                            views::Widget* host_widget) {
  if (!member_widget || !host_widget) {
    return false;
  }
  HWND hwnd = views::HWNDForWidget(member_widget);
  HWND host_hwnd = views::HWNDForWidget(host_widget);
  if (!hwnd || !host_hwnd) {
    return false;
  }

  // Set WS_CHILD BEFORE Widget::Reparent so M159's HWNDMessageHandler
  // SetParentOrOwner dispatches ::SetParent AND syncs the Views Widget tree.
  LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
  style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
             WS_SYSMENU | WS_BORDER | WS_DLGFRAME | WS_POPUP | WS_CHILD);
  style |= WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
  ::SetWindowLongPtrW(hwnd, GWL_STYLE, style);
  member_widget->Reparent(host_widget);

  LONG_PTR ex_style = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  ex_style &= ~WS_EX_APPWINDOW;
  ex_style |= WS_EX_TOOLWINDOW;
  ::SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style);

  const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
  ::DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner,
                          sizeof(corner));
  const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
  ::DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &policy,
                          sizeof(policy));

  ::SetWindowSubclass(hwnd, MemberZeroNcInsetsSubclassProc,
                      kMemberNcSubclassId, 0);

  ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  return IsMemberAttachedToHostPlatform(member_widget, host_widget);
}

void SyncMemberWindowBoundsPlatform(views::Widget* member_widget,
                                    views::Widget* host_widget,
                                    const gfx::Rect& bounds_in_screen) {
  if (!member_widget || !host_widget || bounds_in_screen.IsEmpty()) {
    return;
  }
  HWND hwnd = views::HWNDForWidget(member_widget);
  HWND host_hwnd = views::HWNDForWidget(host_widget);
  if (!hwnd || !host_hwnd) {
    member_widget->SetBounds(bounds_in_screen);
    return;
  }

  // Use Chromium's multi-monitor mixed-DPI screen conversion instead of
  // multiplying desktop DIP coordinates by a single monitor scale factor.
  const gfx::Rect screen_px =
      display::win::GetScreenWin()->DIPToScreenRect(host_hwnd,
                                                    bounds_in_screen);
  POINT tl = {screen_px.x(), screen_px.y()};
  ::ScreenToClient(host_hwnd, &tl);
  ::SetWindowPos(hwnd, HWND_TOP, tl.x, tl.y, screen_px.width(),
                 screen_px.height(), SWP_NOACTIVATE);
  NotifyMemberWindowRaisedPlatform(host_hwnd);
}

bool IsMemberAttachedToHostPlatform(views::Widget* member_widget,
                                    views::Widget* host_widget) {
  if (!member_widget || !host_widget) {
    return false;
  }
  HWND hwnd = views::HWNDForWidget(member_widget);
  HWND host_hwnd = views::HWNDForWidget(host_widget);
  if (!hwnd || !host_hwnd) {
    return false;
  }
  const bool is_child_style =
      (::GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) != 0;
  return is_child_style && ::GetAncestor(hwnd, GA_PARENT) == host_hwnd;
}

void DetachMemberWindowPlatform(views::Widget* member_widget,
                                views::Widget* /*host_widget*/) {
  if (!member_widget) {
    return;
  }
  HWND hwnd = views::HWNDForWidget(member_widget);
  if (!hwnd) {
    return;
  }
  RECT screen_rect{};
  const bool has_rect = ::GetWindowRect(hwnd, &screen_rect) != FALSE;
  ::RemoveWindowSubclass(hwnd, MemberZeroNcInsetsSubclassProc,
                         kMemberNcSubclassId);
  member_widget->Reparent(nullptr);
  ::SetParent(hwnd, nullptr);

  LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
  style &= ~WS_CHILD;
  style |= WS_OVERLAPPEDWINDOW | WS_VISIBLE;
  ::SetWindowLongPtrW(hwnd, GWL_STYLE, style);

  LONG_PTR ex_style = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  ex_style &= ~WS_EX_TOOLWINDOW;
  ex_style |= WS_EX_APPWINDOW;
  ::SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style);

  const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DEFAULT;
  ::DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner,
                          sizeof(corner));
  const DWMNCRENDERINGPOLICY policy = DWMNCRP_ENABLED;
  ::DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &policy,
                          sizeof(policy));

  if (has_rect) {
    ::SetWindowPos(hwnd, HWND_TOP, screen_rect.left, screen_rect.top,
                   screen_rect.right - screen_rect.left,
                   screen_rect.bottom - screen_rect.top,
                   SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  } else {
    ::SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                   SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
  }
  member_widget->Show();
  member_widget->Activate();
}

}  // namespace zan
