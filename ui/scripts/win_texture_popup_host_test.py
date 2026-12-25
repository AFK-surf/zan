#!/usr/bin/env python3
"""Compile and run real Windows texture-host popup routing methods from zan_invar_sidebar.cc.

Verifies under BUILDFLAG(IS_WIN) == 1 with clang++ -std=c++20 -Wall -Wextra -Werror:
  1. Active texture host supplies CurrentPopupOrigin(), PopupWorkArea(),
     PopupScreenWorkArea(), SidebarOriginInScreen(), AddressAnchorInOverlay(),
     and SidebarAnchorInOverlay() even while legacy host_view_ is hidden.
  2. Focus restoration (Escape / outside / action / kPrevious) uses
     invar_texture_view_->RequestFocus() and pushes popupClosed receipts to the
     texture host without touching hidden legacy host_view_.
  3. Switching to legacy fallback or bumping texture surface_epoch() invalidates
     the previous PopupOrigin and prevents stale focus/receipt cross-talk.
  4. Static wiring invariants in zan_invar_sidebar.cc, zan_shell_view.cc, and
     zan_invar_texture_view_win.cc.

Evidence tier: Mock host (real extracted production C++ methods; no Chromium).
"""

from __future__ import annotations

import pathlib

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run

SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SHELL_CC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
SHELL_H = (ZAN_DIR / "zan_shell_view.h").read_text(encoding="utf-8")
TEX_CC = (ZAN_DIR / "zan_invar_texture_view_win.cc").read_text(encoding="utf-8")


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(f"WIN_TEXTURE_POPUP_HOST_FAIL: {msg}")


def check_static_wiring() -> None:
    # spaceTipShow must query ActiveSidebarHostView() instead of hidden host_view_.
    tip_start = SIDEBAR_CC.index('method == "spaceTipShow"')
    tip_end = SIDEBAR_CC.index('if (method == "popupGeometry"', tip_start)
    tip_block = SIDEBAR_CC[tip_start:tip_end]
    assert_true(
        "self->ActiveSidebarHostView()" in tip_block,
        "spaceTipShow must use ActiveSidebarHostView()",
    )
    assert_true(
        "self->host_view_" not in tip_block,
        "spaceTipShow must not read hidden host_view_ directly",
    )

    # SyncWinFlyoutTextureHost must dismiss stale popups BEFORE flipping
    # win_flyout_texture_active_ so the old host receives cleanup with its live origin.
    sync_start = SHELL_CC.index("void ZanShellView::SyncWinFlyoutTextureHost(")
    sync_end = SHELL_CC.index("void ZanShellView::SetToolbarHeightInset(", sync_start)
    sync_block = SHELL_CC[sync_start:sync_end]
    dismiss_idx = sync_block.find("overlay_->DismissPopup();")
    flip_idx = sync_block.find("win_flyout_texture_active_ = next_texture_active;")
    assert_true(
        "ShouldDismissPopupOnSurfaceChange(" in sync_block
        and 0 <= dismiss_idx < flip_idx,
        "SyncWinFlyoutTextureHost must call overlay_->DismissPopup() before flipping win_flyout_texture_active_",
    )

    # OnWinFlyoutTextureHalted must dismiss active popup BEFORE detaching the texture view.
    halt_start = SHELL_CC.index("void ZanShellView::OnWinFlyoutTextureHalted()")
    halt_end = SHELL_CC.index("void ZanShellView::OnWinFlyoutTextureFrameStateChanged()", halt_start)
    halt_block = SHELL_CC[halt_start:halt_end]
    halt_dismiss_idx = halt_block.find("overlay_->DismissPopup();")
    halt_detach_idx = halt_block.find("invar_texture_view_->Detach();")
    assert_true(
        0 <= halt_dismiss_idx < halt_detach_idx,
        "OnWinFlyoutTextureHalted must call overlay_->DismissPopup() before Detach()",
    )

    # Both texture-view SetBlurCallback sites must bind DismissSidebarInlinePopovers
    # (never DismissSidebarTransientPopovers, which kills newly opened popupV1).
    assert_true(
        SHELL_CC.count("&ZanShellView::DismissSidebarInlinePopovers") == 2,
        "Both invar_texture_view_->SetBlurCallback sites must bind DismissSidebarInlinePopovers",
    )
    assert_true(
        "SetBlurCallback(base::BindRepeating(\n            &ZanShellView::DismissSidebarTransientPopovers"
        not in SHELL_CC
        and "SetBlurCallback(base::BindRepeating(\n        &ZanShellView::DismissSidebarTransientPopovers"
        not in SHELL_CC,
        "invar_texture_view_->SetBlurCallback must never bind DismissSidebarTransientPopovers",
    )

    # Dead ZanShellView::ActiveSidebarHostView() must stay removed.
    assert_true(
        "ActiveSidebarHostView" not in SHELL_H and "ActiveSidebarHostView" not in SHELL_CC,
        "Dead ZanShellView::ActiveSidebarHostView() must be removed",
    )

    # OnMousePressed must record pointer_focus_.Begin(HasFocus()) before RequestFocus().
    press_start = TEX_CC.index("bool ZanInvarTextureViewWin::OnMousePressed(")
    press_end = TEX_CC.index("bool ZanInvarTextureViewWin::OnMouseDragged(", press_start)
    press_block = TEX_CC[press_start:press_end]
    begin_idx = press_block.find("pointer_focus_.Begin(HasFocus());")
    focus_idx = press_block.find("RequestFocus();")
    assert_true(
        0 <= begin_idx < focus_idx,
        "ZanInvarTextureViewWin::OnMousePressed must call pointer_focus_.Begin(HasFocus()) before RequestFocus()",
    )


def build_cpp() -> str:
    start = SIDEBAR_CC.index("views::View* ZanInvarSidebar::ActiveSidebarHostView()")
    end = SIDEBAR_CC.index("void ZanInvarSidebar::StopOmniboxSession()", start)
    extracted = SIDEBAR_CC[start:end]

    addr_start = SIDEBAR_CC.index('  if (method == "setAddressAnchor") {')
    addr_end = SIDEBAR_CC.index('  if (method == "setFrameColor") {', addr_start)
    set_address_anchor_block = SIDEBAR_CC[addr_start:addr_end]

    return f"""
{stubs.STD_INCLUDES}
#define BUILDFLAG(x) (x)
#define IS_WIN 1
#define IS_MAC 0

#include "chrome/browser/ui/zan/zan_address_anchor_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"

namespace {{
{stubs.checker("WIN_TEXTURE_POPUP_HOST_CPP_FAIL")}}}  // namespace

namespace gfx {{
struct Point {{
  int x_ = 0;
  int y_ = 0;
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  bool operator==(const Point&) const = default;
}};
struct Rect {{
  int x_ = 0;
  int y_ = 0;
  int w_ = 0;
  int h_ = 0;
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  Point origin() const {{ return {{x_, y_}}; }}
  bool IsEmpty() const {{ return w_ <= 0 || h_ <= 0; }}
  void Offset(int dx, int dy) {{ x_ += dx; y_ += dy; }}
  bool operator==(const Rect&) const = default;
}};
}}  // namespace gfx

namespace base {{
template <typename T>
class raw_ptr {{
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {{}}
  T* get() const {{ return ptr_; }}
  T* operator->() const {{ return ptr_; }}
  operator T*() const {{ return ptr_; }}
  explicit operator bool() const {{ return ptr_ != nullptr; }}
 private:
  T* ptr_ = nullptr;
}};

struct Value {{
  bool bool_val = false;
  explicit Value(bool b) : bool_val(b) {{}}
}};

struct DictValue {{
  std::map<std::string, std::string> strings;
  std::map<std::string, bool> bools;
  std::map<std::string, int> ints;
  std::map<std::string, double> doubles;
  std::map<std::string, DictValue> dicts;
  void Set(std::string k, std::string v) {{ strings[std::move(k)] = std::move(v); }}
  void Set(std::string k, bool v) {{ bools[std::move(k)] = v; }}
  void Set(std::string k, int v) {{ ints[std::move(k)] = v; }}
  void Set(std::string k, double v) {{ doubles[std::move(k)] = v; }}
  void Set(std::string k, DictValue v) {{ dicts[std::move(k)] = std::move(v); }}
  const std::string* FindString(const std::string& k) const {{
    auto it = strings.find(k);
    return it == strings.end() ? nullptr : &it->second;
  }}
  const DictValue* FindDict(const std::string& k) const {{
    auto it = dicts.find(k);
    return it == dicts.end() ? nullptr : &it->second;
  }}
  std::optional<bool> FindBool(const std::string& k) const {{
    auto it = bools.find(k);
    return it == bools.end() ? std::nullopt : std::optional<bool>(it->second);
  }}
  std::optional<double> FindDouble(const std::string& k) const {{
    auto it = doubles.find(k);
    return it == doubles.end() ? std::nullopt : std::optional<double>(it->second);
  }}
}};

static DictValue g_last_written_json;
std::optional<std::string> WriteJson(const DictValue& d) {{
  g_last_written_json = d;
  return std::string("{{\\"ok\\":true}}");
}}
}}  // namespace base

namespace display {{
struct Display {{
  gfx::Rect work_area_rect;
  gfx::Rect work_area() const {{ return work_area_rect; }}
}};
struct Screen {{
  static inline Screen* instance = nullptr;
  gfx::Rect work_area_rect{{0, 0, 1920, 1040}};
  static Screen* Get() {{ return instance; }}
  Display GetDisplayNearestWindow(void*) const {{ return {{work_area_rect}}; }}
}};
}}  // namespace display

namespace views {{
struct Widget {{
  bool can_focus = true;
  gfx::Rect client_bounds{{100, 50, 1400, 900}};
  Widget* GetTopLevelWidget() {{ return this; }}
  void* GetNativeWindow() {{ return this; }}
  gfx::Rect GetClientAreaBoundsInScreen() const {{ return client_bounds; }}
}};
struct View {{
  Widget* widget = nullptr;
  bool drawn = false;
  gfx::Rect screen_bounds{{0, 0, 0, 0}};
  Widget* GetWidget() const {{ return widget; }}
  bool IsDrawn() const {{ return drawn; }}
  gfx::Rect GetBoundsInScreen() const {{ return screen_bounds; }}
  int width() const {{ return screen_bounds.width(); }}
  int height() const {{ return screen_bounds.height(); }}
}};
struct NativeViewHost : View {{}};
}}  // namespace views

namespace zan {{

struct WebContents {{
  int focus_calls = 0;
  void Focus() {{ ++focus_calls; }}
}};

struct TabStripModel {{
  WebContents* active_wc = nullptr;
  WebContents* GetActiveWebContents() {{ return active_wc; }}
}};

struct Browser {{
  TabStripModel model;
  TabStripModel* GetTabStripModel() {{ return &model; }}
}};

struct ZanWindowGroup {{
  views::Widget* active_member = nullptr;
  views::Widget* GetActiveMemberWidget() {{ return active_member; }}
}};

struct ZanWindowGroupManager {{
  static inline ZanWindowGroupManager* instance = nullptr;
  ZanWindowGroup* group = nullptr;
  static ZanWindowGroupManager* GetInstance() {{ return instance; }}
  ZanWindowGroup* GetGroupForHost(void*) {{ return group; }}
}};

struct ZanInvarTextureViewWin : views::View {{
  int32_t sid = 42;
  uint64_t epoch = 1;
  bool focused = false;
  int request_focus_calls = 0;
  int finish_pointer_calls = 0;
  PopupPointerFocus<bool> pointer_focus;

  int32_t surface_id() const {{ return sid; }}
  uint64_t surface_epoch() const {{ return epoch; }}
  bool is_attached() const {{ return sid > 0; }}
  bool HasFocus() const {{ return focused; }}
  void RequestFocus() {{
    ++request_focus_calls;
    focused = true;
  }}
  bool PointerStartedInSidebar(bool keyboard) {{
    return pointer_focus.Open(keyboard || HasFocus(), keyboard);
  }}
  void NotePopupPointerRequest() {{ pointer_focus.Request(); }}
  void FinishPopupPointer() {{
    ++finish_pointer_calls;
    pointer_focus.open.reset();
  }}
}};

struct OverlayStub {{
  uint64_t rev = 1;
  uint64_t root_revision() const {{ return rev; }}
}};

struct ZanShellView {{
  bool using_texture = true;
  ZanInvarTextureViewWin* texture_view = nullptr;
  views::Widget* widget = nullptr;
  OverlayStub overlay_stub;
  int texture_snapshot_pushes = 0;
  int texture_transient_pushes = 0;
  std::string last_texture_snapshot;
  std::string last_texture_transient;

  bool IsUsingTextureHost() const {{ return using_texture; }}
  ZanInvarTextureViewWin* texture_host_view() const {{ return texture_view; }}
  PopupSurface FlyoutTextureSurface() const {{
    if (using_texture && texture_view && texture_view->is_attached()) {{
      return {{texture_view->surface_id(), texture_view->surface_epoch()}};
    }}
    return {{}};
  }}
  OverlayStub* overlay() {{ return &overlay_stub; }}
  views::Widget* GetWidget() const {{ return widget; }}
  void OnSidebarSnapshotEncoded(const std::string& json) {{
    ++texture_snapshot_pushes;
    last_texture_snapshot = json;
  }}
  void OnSidebarTransientSnapshotEncoded(const std::string& json) {{
    ++texture_transient_pushes;
    last_texture_transient = json;
  }}
}};

static int g_legacy_focus_calls = 0;
static int g_remote_temp_ime_focus_calls = 0;
static int32_t g_last_remote_temp_ime_sid = 0;
static int g_legacy_finish_pointer_calls = 0;
static int g_legacy_snapshot_pushes = 0;
static bool g_legacy_has_focus = false;
static int g_legacy_native_token = 1;
static int g_remote_native_token = 2;
static void* g_active_native_view = &g_legacy_native_token;

bool IsWinRemoteNativeHandle(const void* native) {{
  return native == &g_remote_native_token;
}}
int32_t WinRemoteSurfaceIdFromHandle(const void* native) {{
  return native == &g_remote_native_token ? 7 : 0;
}}
void FocusWinRemoteSurfaceForTemporaryIme(int32_t sid) {{
  ++g_remote_temp_ime_focus_calls;
  g_last_remote_temp_ime_sid = sid;
  g_legacy_has_focus = true;
}}

bool CanFocusPopupWindowPlatform(views::Widget* w) {{
  return w && w->can_focus;
}}
void FocusInvarNativeViewPlatform(views::NativeViewHost*, void*) {{
  ++g_legacy_focus_calls;
  g_legacy_has_focus = true;
}}
bool InvarNativeViewHasFocusPlatform(void* native) {{
  return native != nullptr && g_legacy_has_focus;
}}
bool PointerStartedInSidebarPlatform(void* native, bool keyboard) {{
  return keyboard || (native != nullptr && g_legacy_has_focus);
}}
bool FinishPopupPointerPlatform(void*, bool) {{
  ++g_legacy_finish_pointer_calls;
  return true;
}}

struct ZanInvarLoader {{
  bool loaded = true;
  bool is_loaded() const {{ return loaded; }}
  auto native_view() const {{
    return [](int32_t) -> void* {{ return g_active_native_view; }};
  }}
  auto push_snapshot() const {{
    return [](int32_t, const char*, uint32_t) {{ ++g_legacy_snapshot_pushes; }};
  }}
}};

struct WeakFactory {{
  bool alive = true;
  bool GetWeakPtr() const {{ return alive; }}
}};

class ZanInvarSidebar {{
 public:
  std::string window_id_ = "win-1";
  std::string profile_id_ = "Profile 1";
  uint64_t profile_revision_ = 1;
  int32_t surface_id_ = 7;
  uint64_t surface_instance_ = 1;
  bool attached_to_host_view_ = true;
  bool legacy_snapshot_dirty_ = false;
  base::raw_ptr<views::NativeViewHost> host_view_ = nullptr;
  base::raw_ptr<ZanShellView> shell_view_ = nullptr;
  Browser* browser_ = nullptr;
  ZanInvarLoader loader_;
  zan::SnapshotCounters snapshot_counters_;
  WeakFactory weak_factory_;
  zan::AddressAnchorRect address_anchor_{{12, 16, 220, 32}};
  int reply_count = 0;
  bool last_reply_ok = false;
  int last_reply_surface = -1;

  void Reply(int32_t sid, uint64_t, bool ok, base::Value) {{
    ++reply_count;
    last_reply_surface = sid;
    last_reply_ok = ok;
  }}

  void DispatchSetAddressAnchor(int32_t reply_surface_id,
                                uint64_t req_id,
                                const base::DictValue& params) {{
    const std::string method = "setAddressAnchor";
    {set_address_anchor_block}
  }}

  ZanInvarLoader* SurfaceLoader() const {{
    return const_cast<ZanInvarLoader*>(&loader_);
  }}
  std::string GetActiveProfileId() const {{ return profile_id_; }}
  Browser* GetActiveBrowser() const {{ return browser_; }}
  base::DictValue BuildSnapshot() const {{ return {{}}; }}

  views::View* ActiveSidebarHostView() const;
  PopupSurface LegacyPopupSurface() const {{
    return {{surface_id_, surface_instance_}};
  }}
  PopupSurface ActivePopupSurface() const;
  ZanInvarTextureViewWin* ActiveTextureHostView(bool require_drawn = true) const;
  gfx::Rect PopupWorkArea() const;
  gfx::Rect PopupScreenWorkArea() const;
  gfx::Point SidebarOriginInScreen() const;
  std::optional<AddressAnchorRect> AddressAnchorInOverlay() const;
  std::optional<AddressAnchorRect> SidebarAnchorInOverlay() const;
  PopupOrigin CurrentPopupOrigin() const;
  void* NativePopupOpenerView(bool require_drawn = true) const;
  bool PointerStartedInSidebar(bool keyboard) const;
  void FinishPopupPointer(const PopupOrigin& origin, bool restore_previous);
  void PreparePopupEscapeFocus(const PopupOrigin& origin);
  void PopupClosed(const PopupOrigin& origin,
                   uint64_t revision,
                   base::DictValue event,
                   PopupFocusReturn focus);
}};

{extracted}

}}  // namespace zan

#define CHECK(cond) Check((cond), #cond)
int main() {{
  display::Screen screen;
  display::Screen::instance = &screen;

  views::Widget browser_widget;
  browser_widget.client_bounds = {{100, 50, 1400, 900}};

  // Hidden legacy host_view_ (SetVisible(false) in SyncWinFlyoutTextureHost).
  views::NativeViewHost legacy_host;
  legacy_host.widget = &browser_widget;
  legacy_host.drawn = false;
  legacy_host.screen_bounds = {{0, 0, 0, 0}};

  // Active drawn Windows texture view.
  zan::ZanInvarTextureViewWin tex_view;
  tex_view.widget = &browser_widget;
  tex_view.drawn = true;
  tex_view.screen_bounds = {{108, 58, 260, 884}};
  tex_view.sid = 42;
  tex_view.epoch = 3;

  zan::ZanShellView shell;
  shell.using_texture = true;
  shell.texture_view = &tex_view;
  shell.widget = &browser_widget;

  zan::WebContents page;
  zan::Browser browser;
  browser.model.active_wc = &page;

  zan::ZanInvarSidebar sb;
  sb.host_view_ = &legacy_host;
  sb.shell_view_ = &shell;
  sb.browser_ = &browser;

  // 1. Active texture host routing & geometry (legacy host_view_ is hidden).
  CHECK(sb.ActiveSidebarHostView() == &tex_view);
  const zan::PopupOrigin tex_origin = sb.CurrentPopupOrigin();
  CHECK(tex_origin.surface == (zan::PopupSurface{{42, 3}}));
  CHECK(tex_origin.surface != (zan::PopupSurface{{7, 1}}));

  CHECK(sb.SidebarOriginInScreen() == (gfx::Point{{108, 58}}));
  CHECK(sb.PopupWorkArea() == (gfx::Rect{{-8, -8, 1400, 900}}));
  CHECK(sb.PopupScreenWorkArea() == (gfx::Rect{{-108, -58, 1920, 1040}}));

  auto addr_anchor = sb.AddressAnchorInOverlay();
  CHECK(addr_anchor.has_value());
  CHECK(addr_anchor->x == 20 && addr_anchor->y == 24);
  auto sidebar_anchor = sb.SidebarAnchorInOverlay();
  CHECK(sidebar_anchor.has_value());
  CHECK(sidebar_anchor->x == 8 && sidebar_anchor->y == 8 &&
        sidebar_anchor->w == 260 && sidebar_anchor->h == 884);

  // 2. PointerStartedInSidebar on texture view:
  //    Right-click while web page had focus (HasFocus() == false) -> kPrevious.
  tex_view.focused = false;
  tex_view.pointer_focus.Begin(tex_view.HasFocus());
  tex_view.RequestFocus();
  tex_view.NotePopupPointerRequest();
  CHECK(!sb.PointerStartedInSidebar(/*keyboard=*/false));
  sb.FinishPopupPointer(tex_origin, /*restore_previous=*/true);
  CHECK(tex_view.finish_pointer_calls == 1);
  CHECK(zan::g_legacy_finish_pointer_calls == 0);

  //    Click while texture view already had focus -> kSidebar.
  tex_view.focused = true;
  tex_view.pointer_focus.Begin(tex_view.HasFocus());
  tex_view.NotePopupPointerRequest();
  CHECK(sb.PointerStartedInSidebar(/*keyboard=*/false));
  CHECK(sb.PointerStartedInSidebar(/*keyboard=*/true));

  // 3. Escape focus restoration uses invar_texture_view_->RequestFocus(),
  //    never touches legacy host_view_, and delivers popupClosed to texture host.
  tex_view.focused = false;
  const int before_req_focus = tex_view.request_focus_calls;
  sb.PreparePopupEscapeFocus(tex_origin);
  CHECK(tex_view.request_focus_calls == before_req_focus + 1);
  CHECK(zan::g_legacy_focus_calls == 0);

  tex_view.focused = false;
  base::DictValue ev_escape;
  ev_escape.Set("reason", std::string("escape"));
  sb.PopupClosed(tex_origin, /*revision=*/1, std::move(ev_escape),
                 zan::PopupFocusReturn::kSidebar);
  CHECK(tex_view.request_focus_calls == before_req_focus + 2);
  CHECK(zan::g_legacy_focus_calls == 0);
  CHECK(shell.texture_snapshot_pushes == 0);
  CHECK(shell.texture_transient_pushes == 1);
  CHECK(zan::g_legacy_snapshot_pushes == 0);
  CHECK(sb.legacy_snapshot_dirty_);
  const auto* closed_escape = base::g_last_written_json.FindDict("popupClosed");
  CHECK(closed_escape != nullptr);
  CHECK(closed_escape->FindBool("restoreFocus").value_or(false) == true);

  // 4. Outside / action close (kNone): no RequestFocus, restoreFocus == false,
  //    receipt still delivered via transient channel to texture host.
  const int before_none_focus = tex_view.request_focus_calls;
  base::DictValue ev_outside;
  ev_outside.Set("reason", std::string("outside"));
  sb.PopupClosed(tex_origin, /*revision=*/1, std::move(ev_outside),
                 zan::PopupFocusReturn::kNone);
  CHECK(tex_view.request_focus_calls == before_none_focus);
  CHECK(shell.texture_snapshot_pushes == 0);
  CHECK(shell.texture_transient_pushes == 2);
  const auto* closed_outside = base::g_last_written_json.FindDict("popupClosed");
  CHECK(closed_outside != nullptr);
  CHECK(closed_outside->FindBool("restoreFocus").value_or(true) == false);

  // 5. kPrevious close: restores web page focus, does not focus texture view.
  const int before_prev_focus = tex_view.request_focus_calls;
  base::DictValue ev_prev;
  ev_prev.Set("reason", std::string("escape"));
  sb.PopupClosed(tex_origin, /*revision=*/1, std::move(ev_prev),
                 zan::PopupFocusReturn::kPrevious);
  CHECK(page.focus_calls == 1);
  CHECK(tex_view.request_focus_calls == before_prev_focus);
  CHECK(shell.texture_snapshot_pushes == 0);
  CHECK(shell.texture_transient_pushes == 3);

  // 5b. setAddressAnchor accepts active texture slot (42) and rejects legacy slot (7).
  base::DictValue legacy_anchor_params;
  legacy_anchor_params.Set("x", 99.0);
  legacy_anchor_params.Set("y", 88.0);
  legacy_anchor_params.Set("w", 100.0);
  legacy_anchor_params.Set("h", 20.0);
  sb.DispatchSetAddressAnchor(/*reply_surface_id=*/7, /*req_id=*/1, legacy_anchor_params);
  CHECK(!sb.last_reply_ok);
  CHECK(sb.address_anchor_.x == 12 && sb.address_anchor_.y == 16);

  base::DictValue tex_anchor_params;
  tex_anchor_params.Set("x", 24.0);
  tex_anchor_params.Set("y", 30.0);
  tex_anchor_params.Set("w", 210.0);
  tex_anchor_params.Set("h", 34.0);
  sb.DispatchSetAddressAnchor(/*reply_surface_id=*/42, /*req_id=*/2, tex_anchor_params);
  CHECK(sb.last_reply_ok);
  auto updated_addr = sb.AddressAnchorInOverlay();
  CHECK(updated_addr.has_value());
  CHECK(updated_addr->x == 32 && updated_addr->y == 38 &&
        updated_addr->w == 210 && updated_addr->h == 34);

  // 6. Texture epoch bump invalidates old origin (no cross-talk).
  tex_view.epoch = 4;
  CHECK(sb.CurrentPopupOrigin() != tex_origin);
  const int before_stale_focus = tex_view.request_focus_calls;
  sb.PreparePopupEscapeFocus(tex_origin);
  base::DictValue ev_stale;
  ev_stale.Set("reason", std::string("escape"));
  sb.PopupClosed(tex_origin, /*revision=*/1, std::move(ev_stale),
                 zan::PopupFocusReturn::kSidebar);
  CHECK(tex_view.request_focus_calls == before_stale_focus);
  CHECK(shell.texture_transient_pushes == 3);

  // 7. Fallback to legacy host: old texture origin rejected, legacy host works.
  shell.using_texture = false;
  tex_view.drawn = false;
  legacy_host.drawn = true;
  legacy_host.screen_bounds = {{100, 50, 240, 900}};
  CHECK(sb.ActiveSidebarHostView() == &legacy_host);
  const zan::PopupOrigin legacy_origin = sb.CurrentPopupOrigin();
  CHECK(legacy_origin.surface == (zan::PopupSurface{{7, 1}}));
  CHECK(legacy_origin != tex_origin);
  CHECK(sb.SidebarOriginInScreen() == (gfx::Point{{100, 50}}));

  // setAddressAnchor now accepts legacy slot (7) and rejects texture slot (42).
  sb.DispatchSetAddressAnchor(/*reply_surface_id=*/42, /*req_id=*/3, tex_anchor_params);
  CHECK(!sb.last_reply_ok);
  sb.DispatchSetAddressAnchor(/*reply_surface_id=*/7, /*req_id=*/4, legacy_anchor_params);
  CHECK(sb.last_reply_ok);
  CHECK(sb.address_anchor_.x == 99 && sb.address_anchor_.y == 88);

  base::DictValue ev_legacy;
  ev_legacy.Set("reason", std::string("escape"));
  sb.PopupClosed(legacy_origin, /*revision=*/1, std::move(ev_legacy),
                 zan::PopupFocusReturn::kSidebar);
  CHECK(zan::g_legacy_focus_calls == 1);
  CHECK(zan::g_legacy_snapshot_pushes == 1);
  CHECK(shell.texture_transient_pushes == 3);

  // 8. Remote handle PopupClosed: reason="action" (e.g. context menu -> Rename)
  //    routes through FocusWinRemoteSurfaceForTemporaryIme so finishing rename
  //    returns focus to the page, while reason="escape" uses normal sidebar focus.
  zan::g_active_native_view = &zan::g_remote_native_token;
  base::DictValue ev_remote_action;
  ev_remote_action.Set("reason", std::string("action"));
  sb.PopupClosed(legacy_origin, /*revision=*/1, std::move(ev_remote_action),
                 zan::PopupFocusReturn::kSidebar);
  CHECK(zan::g_remote_temp_ime_focus_calls == 1);
  CHECK(zan::g_last_remote_temp_ime_sid == 7);
  CHECK(zan::g_legacy_focus_calls == 1);

  base::DictValue ev_remote_escape;
  ev_remote_escape.Set("reason", std::string("escape"));
  sb.PopupClosed(legacy_origin, /*revision=*/1, std::move(ev_remote_escape),
                 zan::PopupFocusReturn::kSidebar);
  CHECK(zan::g_remote_temp_ime_focus_calls == 1);
  CHECK(zan::g_legacy_focus_calls == 2);
  return 0;
}}
"""


def build_shell_and_texture_r2_cpp() -> str:
    inline_start = SHELL_CC.index("void ZanShellView::DismissSidebarInlinePopovers()")
    inline_end = SHELL_CC.index("void ZanShellView::DismissSidebarTransientPopoversInternal(", inline_start)
    inline_method = SHELL_CC[inline_start:inline_end]

    halt_start = SHELL_CC.index("void ZanShellView::OnWinFlyoutTextureHalted()")
    halt_end = SHELL_CC.index("void ZanShellView::OnWinFlyoutTextureFrameStateChanged()", halt_start)
    halt_method = SHELL_CC[halt_start:halt_end]

    sync_start = SHELL_CC.index("void ZanShellView::SyncWinFlyoutTextureHost(")
    sync_end = SHELL_CC.index("\n#endif\n\nvoid ZanShellView::SetToolbarHeightInset(", sync_start)
    sync_method = SHELL_CC[sync_start:sync_end]

    push_start = TEX_CC.index("void ZanInvarTextureViewWin::PushSnapshot(")
    push_end = TEX_CC.index("void ZanInvarTextureViewWin::SetInsets(", push_start)
    push_methods = TEX_CC[push_start:push_end]

    detach_only_start = TEX_CC.index("void ZanInvarTextureViewWin::DetachInvarSurfaceOnly()")
    detach_only_end = TEX_CC.index("void ZanInvarTextureViewWin::Detach()", detach_only_start)
    detach_only_method = TEX_CC[detach_only_start:detach_only_end]

    vis_start = TEX_CC.index("void ZanInvarTextureViewWin::VisibilityChanged(")
    vis_end = TEX_CC.index("void ZanInvarTextureViewWin::RemovedFromWidget()", vis_start)
    vis_method = TEX_CC[vis_start:vis_end]

    return f"""
{stubs.STD_INCLUDES}
#define BUILDFLAG(x) (x)
#define IS_WIN 1
#define IS_MAC 0

#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"

namespace {{
{stubs.checker("WIN_TEXTURE_R2_CPP_FAIL")}}}  // namespace

namespace gfx {{
struct Rect {{
  int w = 260, h = 884;
  bool IsEmpty() const {{ return w <= 0 || h <= 0; }}
}};
struct RoundedCornersF {{
  float tl, tr, br, bl;
  RoundedCornersF(float a, float b, float c, float d) : tl(a), tr(b), br(c), bl(d) {{}}
}};
}}  // namespace gfx

namespace base {{
template <typename T>
struct WeakPtr {{
  T* ptr = nullptr;
  explicit operator bool() const {{ return ptr != nullptr; }}
}};
template <typename T>
struct WeakPtrFactory {{
  T* ptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {{}}
  WeakPtr<T> GetWeakPtr() {{ return {{ptr}}; }}
}};
}}  // namespace base

namespace views {{
struct View {{
  bool visible_ = true;
  bool drawn_ = true;
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  bool IsDrawn() const {{ return drawn_; }}
  void SetBoundsRect(const gfx::Rect&) {{}}
}};
}}  // namespace views

namespace zan {{

static bool IsWinTextureEmbedEnabled() {{ return true; }}

struct ShadowFrameView {{
  void SetShadowCornerRadii(const gfx::RoundedCornersF&) {{}}
}};

static std::vector<std::string> g_pushed_snapshots;
static int g_set_visible_calls = 0;
static int g_detach_calls = 0;
static int g_vsync_kicks = 0;

struct ZanWinVsyncPump {{
  static ZanWinVsyncPump* Get() {{
    static ZanWinVsyncPump p;
    return &p;
  }}
  void Kick(uint64_t) {{ ++g_vsync_kicks; }}
}};

struct ZanInvarLoader {{
  using PushSnapshotFn = void (*)(int32_t, const char*, uint32_t);
  using SetVisibleFn = void (*)(int32_t, int32_t);
  using DetachFn = void (*)(int32_t);
  static void PushSnapshotImpl(int32_t, const char* data, uint32_t len) {{
    g_pushed_snapshots.emplace_back(data, len);
  }}
  static void SetVisibleImpl(int32_t, int32_t) {{ ++g_set_visible_calls; }}
  static void DetachImpl(int32_t) {{ ++g_detach_calls; }}
  static ZanInvarLoader* Get() {{
    static ZanInvarLoader l;
    return &l;
  }}
  static ZanInvarLoader* ForSidebar() {{ return Get(); }}
  static ZanInvarLoader* RemoteIfLoaded() {{ return nullptr; }}
  bool is_loaded() const {{ return true; }}
  bool HasTextureTextInputSupport() const {{ return true; }}
  PushSnapshotFn push_snapshot() const {{ return &PushSnapshotImpl; }}
  SetVisibleFn set_texture_visible() const {{ return &SetVisibleImpl; }}
  DetachFn detach() const {{ return &DetachImpl; }}
}};

class ZanInvarTextureViewWin : public views::View {{
 public:
  int32_t surface_id_ = 42;
  uint64_t surface_epoch_ = 3;
  bool has_frame_ = true;
  bool recovering_ = false;
  std::string last_snapshot_;
  std::string pending_transient_snapshot_;
  TextureVisibilityGate visibility_gate_;
  TextureRecoveryState recovery_;
  TexturePixelSize last_backing_px_{{0, 0}};
  double last_backing_scale_ = 0.0;
  base::WeakPtrFactory<ZanInvarTextureViewWin> weak_factory_{{this}};

  int32_t surface_id() const {{ return surface_id_; }}
  uint64_t surface_epoch() const {{ return surface_epoch_; }}
  bool is_attached() const {{ return surface_id_ > 0; }}
  bool has_committed_frame() const {{ return has_frame_; }}
  bool is_recovering() const {{ return recovering_; }}
  bool AttachIfSupported() {{ surface_id_ = 42; return true; }}
  void SetCornerRadii(int, int) {{}}
  void Detach() {{ surface_id_ = 0; ++surface_epoch_; }}

  void EndInput() {{}}
  void SyncEventProcessingEnabled() {{}}
  void CancelPointerCaptureAndLeave() {{}}
  void StopFirstFrameTimer() {{}}
  void ClearLayerTexture() {{}}
  void NotifyFrameStateChanged() {{}}
  void SyncTextureSize() {{}}
  void StartFirstFrameTimerIfNeeded() {{}}

  void PushSnapshot(const std::string& payload);
  void PushTransientSnapshot(const std::string& payload);
  void DetachInvarSurfaceOnly();
  void VisibilityChanged(views::View* starting_from, bool visible);
}};

{push_methods}
{detach_only_method}
{vis_method}

struct SidebarStub {{
  int inline_dismiss_calls = 0;
  int host_bounds_calls = 0;
  PopupSurface legacy_surface{{7, 1}};
  std::function<PopupSurface()> active_surface_fn;
  void DismissTransientPopovers() {{ ++inline_dismiss_calls; }}
  void OnHostBoundsChanged() {{ ++host_bounds_calls; }}
  PopupSurface LegacyPopupSurface() const {{ return legacy_surface; }}
  PopupOrigin CurrentPopupOrigin() const {{
    return {{"win-1", "Profile 1", active_surface_fn(), 1}};
  }}
}};

struct OverlayStub {{
  int dismiss_popup_calls = 0;
  int deactivate_calls = 0;
  std::function<void()> on_dismiss;
  void DismissPopup() {{
    ++dismiss_popup_calls;
    if (on_dismiss) on_dismiss();
  }}
  void OnBrowserWindowDeactivated() {{ ++deactivate_calls; }}
}};

class ZanShellView {{
 public:
  bool win_flyout_texture_active_ = false;
  bool win_flyout_texture_fallback_ = false;
  bool flyout_layout_active_ = false;
  bool docking_flyout_active_ = false;
  bool empty_ntp_legacy_ = false;
  int flyout_top_corner_radius_dip_ = 0;
  int flyout_bottom_corner_radius_dip_ = 0;
  ZanInvarTextureViewWin* invar_texture_view_ = nullptr;
  views::View* invar_host_ = nullptr;
  SidebarStub* invar_sidebar_ = nullptr;
  OverlayStub* overlay_ = nullptr;
  int dummy_widget_ = 1;
  base::WeakPtrFactory<ZanShellView> weak_factory_{{this}};

  void* GetWidget() {{ return &dummy_widget_; }}
  gfx::Rect GetContentsBounds() const {{ return {{260, 884}}; }}
  bool IsEmptyNtpShowingLegacyHwnd() const {{ return empty_ntp_legacy_; }}
  bool IsUsingTextureHost() const {{ return win_flyout_texture_active_; }}

  void DismissSidebarInlinePopovers();
  void OnWinFlyoutTextureHalted();
  void SyncWinFlyoutTextureHost(ShadowFrameView* shadow = nullptr);
}};

{inline_method}
{halt_method}
{sync_method}

}}  // namespace zan

#define CHECK(cond) Check((cond), #cond)
int main() {{
  // 1. P0-1: DismissSidebarInlinePopovers (texture view OnBlur callback) ONLY
  //    dismisses sidebar inline popovers; it NEVER dismisses active overlay popupV1
  //    or calls OnBrowserWindowDeactivated().
  zan::SidebarStub sb;
  zan::OverlayStub ov;
  zan::ZanInvarTextureViewWin tex;
  views::View legacy_host;
  zan::ZanShellView shell;
  shell.invar_sidebar_ = &sb;
  shell.overlay_ = &ov;
  shell.invar_texture_view_ = &tex;
  shell.invar_host_ = &legacy_host;
  sb.active_surface_fn = [&]() -> zan::PopupSurface {{
    if (shell.win_flyout_texture_active_ && tex.is_attached()) {{
      return {{tex.surface_id(), tex.surface_epoch()}};
    }}
    return sb.legacy_surface;
  }};

  shell.DismissSidebarInlinePopovers();
  CHECK(sb.inline_dismiss_calls == 1);
  CHECK(ov.dismiss_popup_calls == 0);
  CHECK(ov.deactivate_calls == 0);

  // 2. P2-2: SyncWinFlyoutTextureHost dismisses active popup BEFORE flipping
  //    win_flyout_texture_active_ (both legacy->texture and texture->legacy).
  shell.win_flyout_texture_active_ = false;
  tex.surface_id_ = 42;
  tex.has_frame_ = true;
  tex.SetVisible(false);
  legacy_host.SetVisible(true);
  bool saw_active_during_dismiss = true;
  ov.on_dismiss = [&]() {{ saw_active_during_dismiss = shell.win_flyout_texture_active_; }};
  shell.SyncWinFlyoutTextureHost();
  CHECK(ov.dismiss_popup_calls == 1);
  CHECK(!saw_active_during_dismiss);
  CHECK(shell.win_flyout_texture_active_);

  // Texture -> legacy transition (empty NTP shows legacy HWND):
  shell.empty_ntp_legacy_ = true;
  saw_active_during_dismiss = false;
  ov.on_dismiss = [&]() {{ saw_active_during_dismiss = shell.win_flyout_texture_active_; }};
  shell.SyncWinFlyoutTextureHost();
  CHECK(ov.dismiss_popup_calls == 2);
  CHECK(saw_active_during_dismiss);
  CHECK(!shell.win_flyout_texture_active_);

  // 3. P2-2: OnWinFlyoutTextureHalted dismisses active popup BEFORE Detach()
  //    and BEFORE win_flyout_texture_active_ flips to false.
  shell.empty_ntp_legacy_ = false;
  shell.win_flyout_texture_fallback_ = false;
  shell.win_flyout_texture_active_ = true;
  tex.surface_id_ = 42;
  tex.has_frame_ = true;
  bool attached_during_halt_dismiss = false;
  bool active_during_halt_dismiss = false;
  ov.on_dismiss = [&]() {{
    attached_during_halt_dismiss = tex.is_attached();
    active_during_halt_dismiss = shell.win_flyout_texture_active_;
  }};
  shell.OnWinFlyoutTextureHalted();
  CHECK(ov.dismiss_popup_calls == 3);
  CHECK(attached_during_halt_dismiss);
  CHECK(active_during_halt_dismiss);
  CHECK(!tex.is_attached());
  CHECK(!shell.win_flyout_texture_active_);

  // 4. P2-1: PushTransientSnapshot never overwrites last_snapshot_ and queues
  //    delivery while hidden until VisibilityChanged(..., true).
  zan::g_pushed_snapshots.clear();
  tex.surface_id_ = 42;
  tex.drawn_ = true;
  tex.visibility_gate_.effective_visible = true;
  tex.PushSnapshot("{{\\"state\\":\\"base-1\\"}}");
  CHECK(tex.last_snapshot_ == "{{\\"state\\":\\"base-1\\"}}");
  CHECK(zan::g_pushed_snapshots.size() == 1);

  tex.PushTransientSnapshot("{{\\"popupClosed\\":{{\\"id\\":\\"m1\\"}}}}");
  CHECK(tex.last_snapshot_ == "{{\\"state\\":\\"base-1\\"}}");
  CHECK(tex.pending_transient_snapshot_.empty());
  CHECK(zan::g_pushed_snapshots.size() == 2);
  CHECK(zan::g_pushed_snapshots.back() == "{{\\"popupClosed\\":{{\\"id\\":\\"m1\\"}}}}");

  // While hidden: transient receipt is queued without overwriting last_snapshot_.
  tex.drawn_ = false;
  tex.VisibilityChanged(&tex, false);
  zan::g_pushed_snapshots.clear();
  tex.PushTransientSnapshot("{{\\"popupClosed\\":{{\\"id\\":\\"m2\\"}}}}");
  CHECK(zan::g_pushed_snapshots.empty());
  CHECK(tex.last_snapshot_ == "{{\\"state\\":\\"base-1\\"}}");
  CHECK(tex.pending_transient_snapshot_ == "{{\\"popupClosed\\":{{\\"id\\":\\"m2\\"}}}}");

  // A regular snapshot while hidden updates last_snapshot_ without losing transient.
  tex.PushSnapshot("{{\\"state\\":\\"base-2\\"}}");
  CHECK(zan::g_pushed_snapshots.empty());
  CHECK(tex.last_snapshot_ == "{{\\"state\\":\\"base-2\\"}}");
  CHECK(tex.pending_transient_snapshot_ == "{{\\"popupClosed\\":{{\\"id\\":\\"m2\\"}}}}");

  // Becoming visible flushes pending transient first, then clean base-2 snapshot.
  tex.drawn_ = true;
  tex.VisibilityChanged(&tex, true);
  CHECK(tex.pending_transient_snapshot_.empty());
  CHECK(tex.last_snapshot_ == "{{\\"state\\":\\"base-2\\"}}");
  CHECK(zan::g_pushed_snapshots.size() == 2);
  CHECK(zan::g_pushed_snapshots[0] == "{{\\"popupClosed\\":{{\\"id\\":\\"m2\\"}}}}");
  CHECK(zan::g_pushed_snapshots[1] == "{{\\"state\\":\\"base-2\\"}}");

  // DetachInvarSurfaceOnly clears any stale pending transient snapshot.
  tex.drawn_ = false;
  tex.VisibilityChanged(&tex, false);
  tex.PushTransientSnapshot("{{\\"popupClosed\\":{{\\"id\\":\\"m3\\"}}}}");
  CHECK(!tex.pending_transient_snapshot_.empty());
  tex.DetachInvarSurfaceOnly();
  CHECK(tex.pending_transient_snapshot_.empty());
  return 0;
}}
"""


def main() -> None:
    check_static_wiring()
    compile_and_run(build_cpp(), "win_texture_popup_host_test")
    compile_and_run(build_shell_and_texture_r2_cpp(), "win_texture_popup_r2_test")
    print("win_texture_popup_host_test: OK")


if __name__ == "__main__":
    main()
