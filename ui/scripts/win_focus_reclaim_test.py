#!/usr/bin/env python3
"""Mock host for Windows keyboard focus reclaim on web/host clicks and chrome actions.

Compiles and executes Zan's real patched Win32 focus-reclaim call sites directly from:
  - engine/patches/0004-sidebar-and-frame.patch
      (ReclaimParentWin32FocusIfNeeded, LegacyRenderWidgetHostHWND::OnMouseRange,
       LegacyRenderWidgetHostHWND::OnPointer)
  - engine/patches/0005-windows-compact-header.patch
      (BrowserDesktopWindowTreeHostWin::PreHandleMSG focus-reclaim + weak_factory_ guard)
  - engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc
      (CanFocusPopupWindowPlatform, ReclaimBrowserHostFocusPlatform)
  - engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc
      (ZanInvarSidebar::RestoreWinFocusAfterChromeAction)
against a fake Win32 HWND + Views FocusManager tree, verifying:
  - Re-entrant self-destruction inside ::SetFocus() aborts cleanly in OnMouseRange,
    OnPointer, PreHandleMSG, and RestoreWinFocusAfterChromeAction (removing any
    WeakPtr guard fails this test red);
  - Synchronous reparenting / hiding inside ::SetFocus() uses the new parent for
    MapWindowPoints & event routing in OnMouseRange and aborts before mutating
    down_pointers_before_hide_ in OnPointer;
  - Restored legitimate non-page Views controls (e.g. docked DevTools / Find Bar)
    are preserved after HWND reclaim while passive Texture/Remote Invar views or
    nullptr focus fall back to the active WebContents;
  - Split header non-activating actions delegate to RestoreWinFocusAfterChromeAction
    and never steal focus to an inactive split pane;
  - Route D WS_CHILD members resolve via GA_ROOT in CanFocusPopupWindowPlatform
    and ReclaimBrowserHostFocusPlatform.
"""
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, upto
from patch_sources import patch_source

LEGACY = patch_source("content/browser/renderer_host/legacy_render_widget_host_win.cc")
TREE_HOST = patch_source("chrome/browser/ui/views/frame/browser_desktop_window_tree_host_win.cc")
VIEW_WIN = (ZAN_DIR / "zan_invar_view_win.cc").read_text(encoding="utf-8")
SIDEBAR = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SPLIT_HDR = (ZAN_DIR / "zan_invar_split_header.cc").read_text(encoding="utf-8")
SHELL_VIEW = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
REMOTE_GPU = (ZAN_DIR / "zan_remote_gpu_win.cc").read_text(encoding="utf-8")
OVERLAY = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")

# Extract real patched helper + real OnMouseRange / OnPointer reclaim guards from 0004.
legacy_helper = upto(LEGACY, "void ReclaimParentWin32FocusIfNeeded(HWND host)", "}  // namespace")
on_mouse_slice = LEGACY[
    LEGACY.index("LRESULT LegacyRenderWidgetHostHWND::OnMouseRange("):
    LEGACY.index("? parent_before_hide_")
]
on_mouse_guard = upto(
    on_mouse_slice,
    "  base::WeakPtr<LegacyRenderWidgetHostHWND> ref(",
    "  // The offsets for WM_NCXXX",
)
on_pointer_guard = upto(
    LEGACY[LEGACY.index("? parent_before_hide_"):],
    "  base::WeakPtr<LegacyRenderWidgetHostHWND> ref(",
    "  auto* event_target = GetWindowEventTarget(parent);",
)
assert "if (!ref)" in on_mouse_guard
assert "if (!ref || parent_before_hide_ || GetParent() != parent)" in on_pointer_guard

# Extract real patched PreHandleMSG reclaim block (including weak_factory_ guard) from 0005.
pre_handle_block = upto(
    TREE_HOST,
    "  if (zan::IsWinMouseOrPointerDownMessage(message)) {",
    "  switch (message) {",
)
assert "weak_factory_.GetWeakPtr()" in pre_handle_block
assert "if (!weak)" in pre_handle_block

# Extract real CanFocusPopupWindowPlatform + ReclaimBrowserHostFocusPlatform from zan_invar_view_win.cc.
can_focus_fn = extract_braced(VIEW_WIN, "bool CanFocusPopupWindowPlatform(")
reclaim_fn = extract_braced(VIEW_WIN, "bool ReclaimBrowserHostFocusPlatform(")

# Extract real ZanInvarSidebar::RestoreWinFocusAfterChromeAction &
# FocusActiveWebContents from zan_invar_sidebar.cc.
restore_fn = extract_braced(SIDEBAR, "void ZanInvarSidebar::RestoreWinFocusAfterChromeAction()")
focus_active_wc_fn = extract_braced(SIDEBAR, "void ZanInvarSidebar::FocusActiveWebContents()")

# Extract real ZanOverlayWidget Win32 focus-restore block from HideInternal(),
# Show() reset, and HandleInvarInvoke() tail from zan_overlay_widget.cc.
overlay_hide_win_block = upto(
    OVERLAY[OVERLAY.index("bool ZanOverlayWidget::HideInternal("):],
    "    views::Widget* restore_target = nullptr;",
    "#else",
)
overlay_invoke_fn = extract_braced(OVERLAY, "void ZanOverlayWidget::HandleInvarInvoke(")
overlay_invoke_tail = overlay_invoke_fn[
    overlay_invoke_fn.rindex("  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();"):
    overlay_invoke_fn.rindex("\n}")
]
overlay_show_fn = extract_braced(OVERLAY, "bool ZanOverlayWidget::Show(")
overlay_show_reset = upto(
    overlay_show_fn,
    "  const auto revision = ++root_revision_;",
    "  const base::TimeTicks now = base::TimeTicks::Now();",
)
assert "OverlayInvokeCommitsNavigation(method)" in overlay_invoke_tail
assert "std::exchange(focus_active_web_contents_on_hide_, false)" in OVERLAY
assert "invar_sidebar_->FocusActiveWebContents();" in overlay_hide_win_block
assert "focus_active_web_contents_on_hide_ = false;" in overlay_show_reset

# Verify structural invariants across split header, sidebar, shell view, remote GPU, and overlay.
assert "INFRA-WORKAROUND(invar): https://github.com/AFK-surf/invar/issues/2574" in SIDEBAR
assert "sidebar_->RestoreWinFocusAfterChromeAction();" in SPLIT_HDR
assert "wc->Focus()" not in SPLIT_HDR
assert "IsWinRemoteInputView(focused_view)" in SHELL_VIEW
assert "WinRemoteInputViewHasActiveTextInput(focused_view)" in SHELL_VIEW
assert "bool IsWinRemoteInputView(const views::View* view)" in REMOTE_GPU
assert "bool WinRemoteInputViewHasActiveTextInput(const views::View* view)" in REMOTE_GPU
assert "focus_stuck_on_member_root" in OVERLAY

mock = r'''#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

using UINT = unsigned int;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using LRESULT = intptr_t;
using BOOL = int;
using DWORD = uint32_t;
constexpr BOOL FALSE = 0;
constexpr BOOL TRUE = 1;
constexpr int GA_ROOT = 2;

constexpr UINT WM_MOUSEFIRST = 0x0200;
constexpr UINT WM_MOUSEMOVE = 0x0200;
constexpr UINT WM_LBUTTONDOWN = 0x0201;
constexpr UINT WM_LBUTTONDBLCLK = 0x0203;
constexpr UINT WM_RBUTTONDOWN = 0x0204;
constexpr UINT WM_RBUTTONDBLCLK = 0x0206;
constexpr UINT WM_MBUTTONDOWN = 0x0207;
constexpr UINT WM_MBUTTONDBLCLK = 0x0209;
constexpr UINT WM_MOUSEWHEEL = 0x020A;
constexpr UINT WM_XBUTTONDOWN = 0x020B;
constexpr UINT WM_XBUTTONDBLCLK = 0x020D;
constexpr UINT WM_MOUSEHWHEEL = 0x020E;
constexpr UINT WM_MOUSELAST = 0x020E;
constexpr UINT WM_POINTERDOWN = 0x0246;
constexpr UINT WM_POINTERUP = 0x0247;

struct POINT { int x; int y; };
static int GET_X_LPARAM(LPARAM lp) { return static_cast<int16_t>(lp & 0xFFFF); }
static int GET_Y_LPARAM(LPARAM lp) { return static_cast<int16_t>((lp >> 16) & 0xFFFF); }
static LPARAM MAKELPARAM(int x, int y) { return (static_cast<LPARAM>(y & 0xFFFF) << 16) | (x & 0xFFFF); }
static uint32_t GET_POINTERID_WPARAM(WPARAM wp) { return static_cast<uint32_t>(wp & 0xFFFF); }

struct FakeWindow {
  FakeWindow* parent = nullptr;
  bool enabled = true;
  bool alive = true;
  int offset_x = 0;
  int offset_y = 0;
};
using HWND = FakeWindow*;

static HWND g_active = nullptr;
static HWND g_foreground = nullptr;
static HWND g_focus = nullptr;
static int g_set_focus_calls = 0;
static std::function<void(HWND)> g_on_set_focus;
static std::function<void()> g_on_widget_activate;

BOOL IsWindow(HWND w) { return (w && w->alive) ? TRUE : FALSE; }
BOOL IsWindowEnabled(HWND w) { return (w && w->alive && w->enabled) ? TRUE : FALSE; }
BOOL IsChild(HWND parent, HWND child) {
  if (!parent || !child || !parent->alive || !child->alive) return FALSE;
  for (HWND cur = child->parent; cur; cur = cur->parent) {
    if (cur == parent) return TRUE;
  }
  return FALSE;
}
HWND GetAncestor(HWND w, int flag) {
  if (flag != GA_ROOT || !w || !w->alive) return nullptr;
  while (w->parent) w = w->parent;
  return w;
}
HWND GetActiveWindow() { return g_active; }
HWND GetForegroundWindow() { return g_foreground; }
HWND GetFocus() { return g_focus; }
HWND SetFocus(HWND w) {
  ++g_set_focus_calls;
  HWND prev = g_focus;
  g_focus = w;
  if (g_on_set_focus) g_on_set_focus(w);
  return prev;
}
int MapWindowPoints(HWND, HWND to, POINT* pts, UINT count) {
  for (UINT i = 0; i < count; ++i) {
    if (to) {
      pts[i].x += to->offset_x;
      pts[i].y += to->offset_y;
    }
  }
  return 0;
}

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "CHECK failed: %s\n", #cond); std::exit(2); } } while (0)
#define BUILDFLAG_INTERNAL_IS_WIN() 1
#define BUILDFLAG(X) BUILDFLAG_INTERNAL_##X()

namespace base {
template <class T>
struct WeakPtr {
  std::shared_ptr<bool> alive;
  T* ptr = nullptr;
  explicit operator bool() const { return alive && *alive && ptr != nullptr; }
  T* get() const { return (*this) ? ptr : nullptr; }
  T* operator->() const { return get(); }
};
template <class T>
struct WeakPtrFactory {
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  T* ptr = nullptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() const { return WeakPtr<T>{alive, ptr}; }
};
}  // namespace base

struct FakeEventTarget {
  HWND owner = nullptr;
  int mouse_calls = 0;
  int pointer_calls = 0;
  LPARAM last_mouse_lparam = 0;
  HWND focus_at_dispatch = nullptr;
  LRESULT HandleMouseMessage(UINT, WPARAM, LPARAM lp, bool* handled) {
    ++mouse_calls;
    last_mouse_lparam = lp;
    focus_at_dispatch = g_focus;
    *handled = true;
    return 1;
  }
  LRESULT HandlePointerMessage(UINT, WPARAM, LPARAM, bool* handled) {
    ++pointer_calls;
    focus_at_dispatch = g_focus;
    *handled = true;
    return 1;
  }
};

static std::function<FakeEventTarget*(HWND)> g_target_lookup;
FakeEventTarget* GetWindowEventTarget(HWND h) {
  return g_target_lookup ? g_target_lookup(h) : nullptr;
}

''' + legacy_helper + r'''

class LegacyRenderWidgetHostHWND {
 public:
  LegacyRenderWidgetHostHWND(HWND self, HWND parent) : self_(self), parent_(parent) {}
  ~LegacyRenderWidgetHostHWND() { destroyed = true; }
  HWND hwnd() const { return self_; }
  HWND GetParent() const { return parent_; }
  void SetParentHwnd(HWND p) { parent_ = p; }
  void SetMsgHandled(BOOL h) { msg_handled_ = h != FALSE; }
  LRESULT OnMouseRange(UINT message, WPARAM w_param, LPARAM l_param);
  LRESULT OnPointer(UINT message, WPARAM w_param, LPARAM l_param);

  HWND self_ = nullptr;
  HWND parent_ = nullptr;
  HWND parent_before_hide_ = nullptr;
  bool mouse_tracking_enabled_ = false;
  bool msg_handled_ = false;
  bool destroyed = false;
  std::set<uint32_t> down_pointers_before_hide_;
  base::WeakPtrFactory<LegacyRenderWidgetHostHWND> msg_handler_weak_factory_{this};
};

LRESULT LegacyRenderWidgetHostHWND::OnMouseRange(UINT message,
                                                 WPARAM w_param,
                                                 LPARAM l_param) {
''' + on_mouse_guard + r'''
  if ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) &&
      (message != WM_MOUSEWHEEL && message != WM_MOUSEHWHEEL)) {
    POINT mouse_coords{GET_X_LPARAM(l_param), GET_Y_LPARAM(l_param)};
    ::MapWindowPoints(hwnd(), GetParent(), &mouse_coords, 1);
    l_param = MAKELPARAM(mouse_coords.x, mouse_coords.y);
  }
  auto* event_target = GetWindowEventTarget(GetParent());
  if (!event_target) return 0;
  bool msg_handled = false;
  LRESULT ret = event_target->HandleMouseMessage(message, w_param, l_param, &msg_handled);
  if (!ref) return 0;
  SetMsgHandled(msg_handled);
  return ret;
}

LRESULT LegacyRenderWidgetHostHWND::OnPointer(UINT message,
                                              WPARAM w_param,
                                              LPARAM l_param) {
  const uint32_t pointer_id = GET_POINTERID_WPARAM(w_param);
  const HWND parent =
      (parent_before_hide_ && down_pointers_before_hide_.contains(pointer_id))
          ? parent_before_hide_
          : GetParent();
''' + on_pointer_guard + r'''
  auto* event_target = GetWindowEventTarget(parent);
  if (!event_target) return 0;
  if (message == WM_POINTERDOWN) {
    CHECK(!parent_before_hide_);
    down_pointers_before_hide_.insert(pointer_id);
  }
  bool msg_handled = false;
  LRESULT ret = event_target->HandlePointerMessage(message, w_param, l_param, &msg_handled);
  if (!ref) return 0;
  SetMsgHandled(msg_handled);
  if (message == WM_POINTERUP) down_pointers_before_hide_.erase(pointer_id);
  return ret;
}

class FakeTreeHost {
 public:
  explicit FakeTreeHost(HWND h) : host_(h) {}
  HWND GetHWND() const { return host_; }
  bool PreHandleMSG(UINT message, LRESULT* result) {
''' + pre_handle_block + r'''
    ++base_pre_handle_calls;
    *result = 42;
    return false;
  }
  HWND host_ = nullptr;
  int base_pre_handle_calls = 0;
  base::WeakPtrFactory<FakeTreeHost> weak_factory_{this};
};

namespace views {
struct View {};
struct FocusManager {
  const View* focused = nullptr;
  const View* GetFocusedView() const { return focused; }
};
struct Widget {
  HWND hwnd = nullptr;
  FocusManager* fm = nullptr;
  bool visible = true;
  bool minimized = false;
  int activate_calls = 0;
  FocusManager* GetFocusManager() const { return fm; }
  bool IsVisible() const { return visible; }
  bool IsMinimized() const { return minimized; }
  void Activate() {
    ++activate_calls;
    g_foreground = hwnd;
    g_active = hwnd;
    if (g_on_widget_activate) g_on_widget_activate();
  }
};
HWND HWNDForWidget(Widget* w) { return w ? w->hwnd : nullptr; }
}  // namespace views

namespace content {
struct WebContents {
  bool empty_placeholder = false;
  int focus_calls = 0;
  void Focus() { ++focus_calls; }
};
}  // namespace content

struct TabStripModel {
  content::WebContents* active = nullptr;
  content::WebContents* GetActiveWebContents() const { return active; }
};

struct BrowserWindowInterface {
  TabStripModel model;
  TabStripModel* GetTabStripModel() { return &model; }
};

struct BrowserView {
  views::Widget* widget = nullptr;
  views::Widget* GetWidget() const { return widget; }
  static std::function<BrowserView*(BrowserWindowInterface*)> lookup;
  static BrowserView* GetBrowserViewForBrowser(BrowserWindowInterface* b) {
    return lookup ? lookup(b) : nullptr;
  }
};
std::function<BrowserView*(BrowserWindowInterface*)> BrowserView::lookup;

namespace zan {
''' + can_focus_fn + "\n" + reclaim_fn + r'''

static const views::View* g_remote_view = nullptr;
static bool g_remote_active_ime = false;
bool IsWinRemoteInputView(const views::View* v) { return v && v == g_remote_view; }
bool WinRemoteInputViewHasActiveTextInput(const views::View* v) {
  return IsWinRemoteInputView(v) && g_remote_active_ime;
}
bool IsEmptyPlaceholderTab(const content::WebContents* wc) {
  return wc && wc->empty_placeholder;
}

struct ZanShellView {
  views::FocusManager* fm = nullptr;
  const views::View* sidebar_view = nullptr;
  bool keep_flyout_open = false;
  views::FocusManager* GetFocusManager() const { return fm; }
  bool Contains(const views::View* v) const { return v && v == sidebar_view; }
  bool ShouldKeepFlyoutOpenForFocus(const views::View*) const { return keep_flyout_open; }
};

class ZanInvarSidebar {
 public:
  BrowserWindowInterface* active_browser = nullptr;
  ZanShellView* shell_view_ = nullptr;
  bool next_overlay_invoke_ok = true;
  bool last_overlay_nav_committed = false;
  BrowserWindowInterface* GetActiveBrowser() const { return active_browser; }
  bool ConsumeOverlayNavigationCommitted() {
    return std::exchange(last_overlay_nav_committed, false);
  }
  void HandleOverlayInvokeJson(uint64_t, int32_t, const std::string&, const std::string&) {
    last_overlay_nav_committed = next_overlay_invoke_ok;
  }
  void RestoreWinFocusAfterChromeAction();
  void FocusActiveWebContents();
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};
};

''' + restore_fn + "\n" + focus_active_wc_fn + r'''

struct ZanWindowGroup {
  views::Widget* active_member = nullptr;
  views::Widget* GetActiveMemberWidget() const { return active_member; }
};
struct ZanWindowGroupManager {
  static ZanWindowGroupManager* inst;
  ZanWindowGroup* group = nullptr;
  static ZanWindowGroupManager* GetInstance() { return inst; }
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface*) const { return group; }
};
ZanWindowGroupManager* ZanWindowGroupManager::inst = nullptr;

class ZanOverlayWidget {
 public:
  struct PopupOwner { int generation = 0; };
  struct Surface { int32_t slot = 1; };
  BrowserWindowInterface* browser_ = nullptr;
  views::Widget* browser_widget_ = nullptr;
  ZanInvarSidebar* invar_sidebar_ = nullptr;
  bool showing_ = false;
  PopupOwner popup_owner_;
  uint64_t root_revision_ = 1;
  bool focus_active_web_contents_on_hide_ = false;
  base::WeakPtrFactory<ZanOverlayWidget> weak_factory_{this};

  views::Widget* GetBrowserWidget() const { return browser_widget_; }
  bool IsShowing() const { return showing_; }
  Surface surface() const { return {1}; }
  void KickVsyncPump() {}

  void Show() {
''' + overlay_show_reset + r'''
    (void)revision;
    showing_ = true;
  }

  void HandleInvoke(const std::string& method) {
    const uint64_t req_id = 1;
    const std::string params_json = "{}";
''' + overlay_invoke_tail + r'''
  }

  bool HideWin(bool restore_member_focus, bool overlay_owned_focus, HWND overlay_hwnd) {
    auto weak_self = weak_factory_.GetWeakPtr();
    const auto revision = root_revision_;
    const bool focus_web_contents =
        std::exchange(focus_active_web_contents_on_hide_, false);
    showing_ = false;
    if (restore_member_focus) {
''' + overlay_hide_win_block + r'''
    }
    return true;
  }
};
using FakeOverlayHideHost = ZanOverlayWidget;
}  // namespace zan

#define EXPECT(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); return 1; } } while (0)

int main() {
  FakeWindow browser, toolbar{&browser}, split_hdr{&browser}, legacy_sb{&browser};
  FakeWindow browser2{nullptr, true, true, 100, 200};
  FakeWindow member{&browser}, page_hwnd{&browser}, member_page_hwnd{&member};
  FakeWindow overlay, external_app;
  FakeEventTarget target_browser{&browser}, target_browser2{&browser2}, target_member{&member};
  g_target_lookup = [&](HWND h) -> FakeEventTarget* {
    if (h == &browser) return &target_browser;
    if (h == &browser2) return &target_browser2;
    if (h == &member) return &target_member;
    return nullptr;
  };

  // 1. Real LegacyRenderWidgetHostHWND::OnMouseRange reclaims Win32 focus from Top Toolbar
  //    BEFORE HandleMouseMessage runs.
  g_active = &browser;
  g_foreground = &browser;
  g_focus = &toolbar;
  g_set_focus_calls = 0;
  {
    LegacyRenderWidgetHostHWND rwh(&page_hwnd, &browser);
    EXPECT(rwh.OnMouseRange(WM_MOUSEMOVE, 0, MAKELPARAM(10, 20)) == 1);
    EXPECT(g_focus == &toolbar && g_set_focus_calls == 0);
    EXPECT(rwh.OnMouseRange(WM_LBUTTONDOWN, 0, MAKELPARAM(15, 25)) == 1);
    EXPECT(g_focus == &browser && g_set_focus_calls == 1);
    EXPECT(target_browser.focus_at_dispatch == &browser);
    EXPECT(target_browser.last_mouse_lparam == MAKELPARAM(15, 25));
  }

  // 2. Real LegacyRenderWidgetHostHWND::OnMouseRange self-destruction inside ::SetFocus()
  //    (removing `if (!ref) return 0;` would call HandleMouseMessage on destroyed `this`).
  g_active = &browser;
  g_focus = &toolbar;
  {
    auto rwh = std::make_unique<LegacyRenderWidgetHostHWND>(&page_hwnd, &browser);
    int before_mouse = target_browser.mouse_calls;
    g_on_set_focus = [&](HWND) { rwh.reset(); };
    EXPECT(rwh->OnMouseRange(WM_LBUTTONDOWN, 0, MAKELPARAM(5, 6)) == 0);
    g_on_set_focus = nullptr;
    EXPECT(!rwh && target_browser.mouse_calls == before_mouse);
  }

  // 3. Real LegacyRenderWidgetHostHWND::OnMouseRange synchronous reparent inside ::SetFocus()
  //    remaps coordinates and dispatches to the NEW parent (browser2, offset 100,200).
  g_active = &browser;
  g_focus = &toolbar;
  {
    LegacyRenderWidgetHostHWND rwh(&page_hwnd, &browser);
    g_on_set_focus = [&](HWND) { rwh.SetParentHwnd(&browser2); };
    EXPECT(rwh.OnMouseRange(WM_LBUTTONDOWN, 0, MAKELPARAM(7, 8)) == 1);
    g_on_set_focus = nullptr;
    EXPECT(target_browser2.mouse_calls == 1);
    EXPECT(target_browser2.last_mouse_lparam == MAKELPARAM(107, 208));
  }

  // 4. Real LegacyRenderWidgetHostHWND::OnPointer(WM_POINTERDOWN):
  //    a) normal reclaim succeeds before HandlePointerMessage;
  //    b) self-destruction inside ::SetFocus() aborts before down_pointers_before_hide_ or dispatch;
  //    c) reparenting/hiding inside ::SetFocus() aborts before mutating down_pointers_before_hide_.
  g_active = &browser;
  g_focus = &browser;  // Route D host holds focus while member page receives WM_POINTERDOWN
  {
    LegacyRenderWidgetHostHWND rwh(&member_page_hwnd, &member);
    EXPECT(rwh.OnPointer(WM_POINTERDOWN, 77, 0) == 1);
    EXPECT(g_focus == &member && target_member.pointer_calls == 1);
    EXPECT(target_member.focus_at_dispatch == &member);
    EXPECT(rwh.down_pointers_before_hide_.contains(77));
  }
  g_focus = &toolbar;
  {
    auto rwh = std::make_unique<LegacyRenderWidgetHostHWND>(&page_hwnd, &browser);
    int before_ptr = target_browser.pointer_calls;
    g_on_set_focus = [&](HWND) { rwh.reset(); };
    EXPECT(rwh->OnPointer(WM_POINTERDOWN, 88, 0) == 0);
    g_on_set_focus = nullptr;
    EXPECT(!rwh && target_browser.pointer_calls == before_ptr);
  }
  g_focus = &toolbar;
  {
    LegacyRenderWidgetHostHWND rwh(&page_hwnd, &browser);
    int before_ptr = target_browser.pointer_calls;
    g_on_set_focus = [&](HWND) { rwh.SetParentHwnd(&browser2); };
    EXPECT(rwh.OnPointer(WM_POINTERDOWN, 99, 0) == 0);
    g_on_set_focus = nullptr;
    EXPECT(target_browser.pointer_calls == before_ptr);
    EXPECT(rwh.down_pointers_before_hide_.empty());
  }

  // 5. Real BrowserDesktopWindowTreeHostWin::PreHandleMSG (0005):
  //    a) non-button message does not reclaim;
  //    b) button down reclaims focus from split_hdr / legacy_sb / host->member;
  //    c) synchronous destruction inside ::SetFocus() sets *result = 0 and returns true
  //       without calling base PreHandleMSG (removing `if (!weak)` fails this test).
  g_active = &browser;
  g_focus = &split_hdr;
  {
    FakeTreeHost th(&browser);
    LRESULT res = -1;
    EXPECT(!th.PreHandleMSG(WM_MOUSEMOVE, &res) && g_focus == &split_hdr && th.base_pre_handle_calls == 1);
    EXPECT(!th.PreHandleMSG(WM_POINTERUP, &res) && g_focus == &split_hdr && th.base_pre_handle_calls == 2);
    EXPECT(!th.PreHandleMSG(WM_LBUTTONDOWN, &res) && g_focus == &browser && th.base_pre_handle_calls == 3);
  }
  g_focus = &legacy_sb;
  {
    auto th = std::make_unique<FakeTreeHost>(&browser);
    LRESULT res = -1;
    g_on_set_focus = [&](HWND) { th.reset(); };
    EXPECT(th->PreHandleMSG(WM_LBUTTONDOWN, &res) == true);
    g_on_set_focus = nullptr;
    EXPECT(!th && res == 0);
  }

  // 6. Negative guards: inactive root, disabled root/host, external focus.
  g_active = &overlay;
  g_focus = &toolbar;
  {
    int before_calls = g_set_focus_calls;
    ReclaimParentWin32FocusIfNeeded(&browser);
    EXPECT(g_focus == &toolbar && g_set_focus_calls == before_calls);
  }
  g_active = &browser;
  browser.enabled = false;
  {
    int before_calls = g_set_focus_calls;
    ReclaimParentWin32FocusIfNeeded(&member);
    EXPECT(g_focus == &toolbar && g_set_focus_calls == before_calls);
  }
  browser.enabled = true;
  g_focus = &external_app;
  {
    int before_calls = g_set_focus_calls;
    ReclaimParentWin32FocusIfNeeded(&browser);
    EXPECT(g_focus == &external_app && g_set_focus_calls == before_calls);
  }

  // 7. Route D GA_ROOT CanFocusPopupWindowPlatform + ReclaimBrowserHostFocusPlatform.
  views::Widget browser_w{&browser, nullptr}, member_w{&member, nullptr}, overlay_w{&overlay, nullptr};
  g_foreground = &browser;
  EXPECT(zan::CanFocusPopupWindowPlatform(&browser_w));
  EXPECT(zan::CanFocusPopupWindowPlatform(&member_w));
  EXPECT(!zan::CanFocusPopupWindowPlatform(&overlay_w));
  member.enabled = false;
  EXPECT(!zan::CanFocusPopupWindowPlatform(&member_w));
  member.enabled = true;

  // 8. Real ZanInvarSidebar::RestoreWinFocusAfterChromeAction:
  //    a) Restored non-page control (e.g. docked DevTools / Find Bar): reclaims Win32 HWND
  //       focus but NEVER calls wc->Focus() (does not clobber Chromium's RestoreFocus()).
  //    b) Passive Texture sidebar or passive Remote Host view or nullptr: falls back to
  //       active WebContents::Focus() (and never focuses an inactive split pane).
  //    c) Remote Host view with active IME: keeps focus, zero wc->Focus().
  //    d) Synchronous destruction of ZanInvarSidebar inside ::SetFocus(): exits cleanly.
  {
    views::View devtools_view, tex_sidebar_view, remote_toolbar_view;
    views::FocusManager fm;
    views::Widget bw{&browser, &fm};
    BrowserView bv{&bw};
    BrowserWindowInterface bwi;
    content::WebContents active_wc, inactive_pane_wc;
    bwi.model.active = &active_wc;
    BrowserView::lookup = [&](BrowserWindowInterface* b) { return b == &bwi ? &bv : nullptr; };

    zan::ZanShellView shell{&fm, &tex_sidebar_view, false};
    zan::ZanInvarSidebar sb;
    sb.active_browser = &bwi;
    sb.shell_view_ = &shell;

    // (a) DevTools restored after tab switch: HWND reclaimed from toolbar, wc->Focus() NOT called!
    g_active = &browser;
    g_focus = &toolbar;
    fm.focused = &devtools_view;
    sb.RestoreWinFocusAfterChromeAction();
    EXPECT(g_focus == &browser && active_wc.focus_calls == 0 && inactive_pane_wc.focus_calls == 0);

    // (b1) Passive docked Texture sidebar still focused -> falls back to active_wc->Focus().
    g_focus = &toolbar;
    fm.focused = &tex_sidebar_view;
    shell.keep_flyout_open = false;
    sb.RestoreWinFocusAfterChromeAction();
    EXPECT(g_focus == &browser && active_wc.focus_calls == 1 && inactive_pane_wc.focus_calls == 0);

    // (b2) Passive Remote Host view (top toolbar / split header / sidebar) -> falls back to active_wc->Focus().
    zan::g_remote_view = &remote_toolbar_view;
    zan::g_remote_active_ime = false;
    fm.focused = &remote_toolbar_view;
    sb.RestoreWinFocusAfterChromeAction();
    EXPECT(active_wc.focus_calls == 2 && inactive_pane_wc.focus_calls == 0);

    // (c) Active IME on Remote Host view -> does NOT steal focus!
    zan::g_remote_active_ime = true;
    fm.focused = &remote_toolbar_view;
    sb.RestoreWinFocusAfterChromeAction();
    EXPECT(active_wc.focus_calls == 2);
    zan::g_remote_active_ime = false;
    zan::g_remote_view = nullptr;

    // (d) Synchronous destruction of ZanInvarSidebar inside ::SetFocus() -> 0 UAF, 0 wc->Focus().
    auto dyn_sb = std::make_unique<zan::ZanInvarSidebar>();
    dyn_sb->active_browser = &bwi;
    dyn_sb->shell_view_ = &shell;
    g_focus = &toolbar;
    fm.focused = nullptr;
    g_on_set_focus = [&](HWND) { dyn_sb.reset(); };
    dyn_sb->RestoreWinFocusAfterChromeAction();
    g_on_set_focus = nullptr;
    EXPECT(!dyn_sb && active_wc.focus_calls == 2);

    // 9. Real ZanOverlayWidget Win32 HideInternal focus handoff + FocusActiveWebContents:
    //    a) Navigation commit (navigate/createTab/activateTab/restoreArchivedTab) -> wc->Focus() called.
    //    b) Escape cancel (no navigation invoke) -> wc->Focus() NOT called (preserves prior stored focus).
    //    c) Stale flag cleared on HideInternal(restore=false) and on Show() -> subsequent Escape does NOT steal focus.
    //    d) External foreground -> neither Activate() nor wc->Focus() called.
    //    e) Empty placeholder tab -> wc->Focus() NOT called.
    //    f) Re-entrant revision bump or destruction inside Activate() -> 0 UAF, 0 wc->Focus().
    active_wc.focus_calls = 0;
    zan::FakeOverlayHideHost ov;
    ov.browser_ = &bwi;
    ov.browser_widget_ = &bw;
    ov.invar_sidebar_ = &sb;
    bw.activate_calls = 0;

    // (a) Commit navigate -> focuses active_wc
    for (const char* method : {"navigate", "createTab", "activateTab", "restoreArchivedTab"}) {
      int before_wc = active_wc.focus_calls;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      ov.HandleInvoke(method);
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(g_foreground == &browser && g_focus == &browser);
      EXPECT(active_wc.focus_calls == before_wc + 1);
    }

    // (b) Escape cancel -> Activate & SetFocus restore browser, wc->Focus() NOT called
    {
      int before_wc = active_wc.focus_calls;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      ov.HandleInvoke("omniboxQuery");
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(g_foreground == &browser && g_focus == &browser);
      EXPECT(active_wc.focus_calls == before_wc);
    }

    // (c) Stale navigation flag cleared by restore=false hide AND by Show()
    {
      int before_wc = active_wc.focus_calls;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      ov.HandleInvoke("navigate");
      EXPECT(ov.HideWin(/*restore_member_focus=*/false, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(active_wc.focus_calls == before_wc);
      // Next overlay open + Escape must NOT inherit prior flag
      ov.Show();
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(active_wc.focus_calls == before_wc);
    }

    // (d) External app owns foreground -> never steals foreground or focuses wc
    {
      int before_wc = active_wc.focus_calls;
      int before_act = bw.activate_calls;
      g_foreground = &external_app;
      g_focus = &external_app;
      ov.Show();
      ov.HandleInvoke("navigate");
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(g_foreground == &external_app && bw.activate_calls == before_act);
      EXPECT(active_wc.focus_calls == before_wc);
    }

    // (e) Empty placeholder tab -> wc->Focus() NOT called
    {
      int before_wc = active_wc.focus_calls;
      active_wc.empty_placeholder = true;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      ov.HandleInvoke("navigate");
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(active_wc.focus_calls == before_wc);
      active_wc.empty_placeholder = false;
    }

    // (f) Synchronous destruction inside Activate() -> 0 UAF, 0 wc->Focus()
    {
      int before_wc = active_wc.focus_calls;
      auto dyn_ov = std::make_unique<zan::FakeOverlayHideHost>();
      dyn_ov->browser_ = &bwi;
      dyn_ov->browser_widget_ = &bw;
      dyn_ov->invar_sidebar_ = &sb;
      g_foreground = &overlay;
      g_focus = &overlay;
      dyn_ov->Show();
      dyn_ov->HandleInvoke("navigate");
      g_on_widget_activate = [&]() { dyn_ov.reset(); };
      EXPECT(dyn_ov->HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      g_on_widget_activate = nullptr;
      EXPECT(!dyn_ov && active_wc.focus_calls == before_wc);
    }

    // (g) Mutation M10: Show() resets stale focus_active_web_contents_on_hide_ without HideWin()!
    {
      int before_wc = active_wc.focus_calls;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      ov.HandleInvoke("navigate");
      EXPECT(ov.focus_active_web_contents_on_hide_);
      ov.Show();
      EXPECT(!ov.focus_active_web_contents_on_hide_);
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(active_wc.focus_calls == before_wc);
    }

    // (h) Mutation M11: Popup menu (popup_owner_.generation > 0) MUST NOT set navigation focus flag!
    {
      int before_wc = active_wc.focus_calls;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      ov.popup_owner_.generation = 1;
      ov.HandleInvoke("navigate");
      EXPECT(!ov.focus_active_web_contents_on_hide_);
      ov.popup_owner_.generation = 0;
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(active_wc.focus_calls == before_wc);
    }

    // (i) P2 failed navigation invoke clears focus_active_web_contents_on_hide_ so later Esc preserves prior focus!
    {
      int before_wc = active_wc.focus_calls;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      sb.next_overlay_invoke_ok = false;
      ov.HandleInvoke("navigate");
      sb.next_overlay_invoke_ok = true;
      EXPECT(!ov.focus_active_web_contents_on_hide_);
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      EXPECT(active_wc.focus_calls == before_wc);
    }

    // (j) Mutation M13: Re-entrant revision bump inside Activate() aborts without calling wc->Focus()!
    {
      int before_wc = active_wc.focus_calls;
      g_foreground = &overlay;
      g_focus = &overlay;
      ov.Show();
      ov.HandleInvoke("navigate");
      g_on_widget_activate = [&]() { ++ov.root_revision_; };
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/true, &overlay));
      g_on_widget_activate = nullptr;
      EXPECT(active_wc.focus_calls == before_wc);
    }

    // (k) Mutation N3: overlay_owned_focus == false && focus_web_contents == true while browser
    //     already owns foreground -> skips Activate() AND still focuses active_wc!
    {
      int before_wc = active_wc.focus_calls;
      int before_act = bw.activate_calls;
      g_foreground = &browser;
      g_focus = &browser;
      ov.Show();
      ov.HandleInvoke("navigate");
      EXPECT(ov.HideWin(/*restore_member_focus=*/true, /*overlay_owned_focus=*/false, &overlay));
      EXPECT(bw.activate_calls == before_act && active_wc.focus_calls == before_wc + 1);
    }
  }

  std::printf("win_focus_reclaim_test: PASS (real OnMouseRange/OnPointer/PreHandleMSG re-entrancy & reparent, DevTools preserve vs passive Texture/Remote fallback, overlay navigation focus handoff vs Escape preserve, Route D GA_ROOT)\n");
  return 0;
}
'''

compile_and_run(mock, "win_focus_reclaim")
