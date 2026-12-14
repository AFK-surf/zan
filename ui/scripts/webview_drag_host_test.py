#!/usr/bin/env python3
"""Host wiring & passive drag-overlay invariant tests for WebView Split Drag PR-1.

Verifies:
  1. Static non-activating, click-through, PostTask async, symmetric reclaim,
     warm-cap, StackAtTop, no-ReclaimOneToast, no-screenX/Y, and entry.pion
     safe-placeholder invariants across zan_drag_overlay_widget.{h,cc},
     zan_invar_sidebar.{h,cc}, zan_shell_view.{h,cc}, zan_overlay_widget.cc,
     zan_context_menu_widget.cc, zan_toast_widget.cc, zan_peek_rail_widget.cc,
     entry.pion, and BUILD.gn.
  2. Compiles and runs the REAL extracted HandleTabDragUpdate, PostTask helpers,
     CancelActiveTabDrag, OnDragOverlayExternalHide, SetDragOverlay, and
     HandleOverlayInvokeJson from zan_invar_sidebar.cc under -Wall -Wextra
     -Werror -Wunsafe-buffer-usage (and ASan/UBSan on macOS/Linux).
Evidence tier: Mock host (production sidebar methods; no Chromium).
"""

from __future__ import annotations

import re
import sys

from cpp_host_harness import REPO_ROOT, ZAN_DIR, compile_and_run, extract_braced

BUILD_GN = (ZAN_DIR / "BUILD.gn").read_text(encoding="utf-8")
DRAG_OVERLAY_H = (ZAN_DIR / "zan_drag_overlay_widget.h").read_text(encoding="utf-8")
DRAG_OVERLAY_CC = (ZAN_DIR / "zan_drag_overlay_widget.cc").read_text(encoding="utf-8")
SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SHELL_VIEW_H = (ZAN_DIR / "zan_shell_view.h").read_text(encoding="utf-8")
SHELL_VIEW_CC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
OVERLAY_CC = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")
MENU_CC = (ZAN_DIR / "zan_context_menu_widget.cc").read_text(encoding="utf-8")
TOAST_CC = (ZAN_DIR / "zan_toast_widget.cc").read_text(encoding="utf-8")
PEEK_RAIL_CC = (ZAN_DIR / "zan_peek_rail_widget.cc").read_text(encoding="utf-8")
ENTRY_PION = (REPO_ROOT / "ui/packages/zan_shell/src/entry.pion").read_text(encoding="utf-8")


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(f"WEBVIEW_DRAG_HOST_FAIL: {msg}")


def check_static_invariants() -> None:
    for name in (
        '"zan_drag_overlay_widget.cc"',
        '"zan_drag_overlay_widget.h"',
        '"zan_webview_drag_policy.h"',
    ):
        assert_true(name in BUILD_GN, f"BUILD.gn missing {name}")

    # Passive, click-through, non-activating, StackAtTop, warm-cap, no-toast-reclaim.
    for tok in (
        "views::Widget::InitParams::TYPE_POPUP",
        "views::Widget::InitParams::WindowOpacity::kTranslucent",
        "views::Widget::InitParams::Activatable::kNo",
        "params.accept_events = false;",
        "views::Widget::InitParams::ShadowType::kNone",
        "params.dont_show_in_taskbar = true;",
        "WS_EX_TRANSPARENT | WS_EX_NOACTIVATE",
        "::EnableWindow(child, FALSE);",
        'constexpr char kKind[] = "drag_overlay";',
        'root.Set("dragOverlayOnly", true);',
        "widget_->ShowInactive();",
        "widget_->StackAtTop();",
        "kMaxWarmHiddenDragOverlays = 2",
        "attach_failed_seq_",
        "ZanWinVsyncPump::Get()->RegisterSurface(",
        "ZanWinVsyncPump::Get()->UnregisterSurface(",
        "ZanWinVsyncPump::Get()->Kick(",
        "ZanContextMenuWidget::ReclaimOneWarmMenu()",
        "ZanOverlayWidget::ReclaimOneHiddenOverlay()",
        "ReclaimOneHidden()",
        "loader->clear_visual()",
        "DeleteSoon(",
    ):
        assert_true(tok in DRAG_OVERLAY_CC, f"zan_drag_overlay_widget.cc missing {tok!r}")

    assert_true(
        "ReclaimOneToast" not in DRAG_OVERLAY_CC,
        "ZanDragOverlayWidget must NEVER reclaim active toasts",
    )
    assert_true(
        re.search(r"\bActivate\s*\(", DRAG_OVERLAY_CC) is None
        and re.search(r"\bActivate\s*\(", DRAG_OVERLAY_H) is None,
        "ZanDragOverlayWidget must NEVER call Activate()",
    )

    # Symmetric ReclaimOneHidden() across all 5 surface-attaching widgets.
    for fname, src in (
        ("zan_invar_sidebar.cc", SIDEBAR_CC),
        ("zan_overlay_widget.cc", OVERLAY_CC),
        ("zan_context_menu_widget.cc", MENU_CC),
        ("zan_toast_widget.cc", TOAST_CC),
        ("zan_peek_rail_widget.cc", PEEK_RAIL_CC),
    ):
        assert_true(
            "ZanDragOverlayWidget::ReclaimOneHidden()" in src,
            f"{fname} missing symmetric ZanDragOverlayWidget::ReclaimOneHidden()",
        )

    # PR-2 advertises webviewSplitDragV1 now that entry.pion builds the drag_overlay Pion UI.
    assert_true(
        'caps.Set("webviewSplitDragV1", true)' in SIDEBAR_CC,
        "the host must advertise webviewSplitDragV1 once the drag_overlay Pion UI lands",
    )
    assert_true(
        'if kind == "drag_overlay"' in ENTRY_PION and "build_drag_overlay(root, drag_sig)" in ENTRY_PION,
        "entry.pion must build the drag_overlay surface",
    )
    # A hide from outside (the browser window deactivated or hidden) never runs inside a possible invoke stack.
    for fn_sig in (
        "void ZanDragOverlayWidget::OnWidgetVisibilityChanged(",
        "void ZanDragOverlayWidget::OnWidgetActivationChanged(",
    ):
        body = extract_braced(DRAG_OVERLAY_CC, fn_sig)
        assert_true(
            "PostExternalHide();" in body and "HideImmediately();" not in body
            and "NotifyExternalHide();" not in body,
            f"{fn_sig} must hide through PostExternalHide (async), never synchronously",
        )
    apply_hide = extract_braced(DRAG_OVERLAY_CC, "void ZanDragOverlayWidget::ApplyExternalHide(")
    assert_true(
        "gen != external_hide_gen_" in apply_hide and "IsActive()" in apply_hide,
        "ApplyExternalHide must skip a stale generation and a browser window visible and active again",
    )
    update_body = extract_braced(DRAG_OVERLAY_CC, "bool ZanDragOverlayWidget::Update(")
    assert_true("++external_hide_gen_;" in update_body, "Update must bump external_hide_gen_")
    assert_true(
        "#if BUILDFLAG(IS_WIN)" in update_body and "#else" in update_body
        and "base::WeakPtr<ZanDragOverlayWidget> weak = weak_factory_.GetWeakPtr();" in update_body,
        "Update must split the show order by platform under a weak pointer",
    )
    win_path = update_body[update_body.index("#if BUILDFLAG(IS_WIN)"):update_body.index("#else")]
    mac_path = update_body[update_body.index("#else"):update_body.index("#endif")]
    assert_true(
        win_path.index("widget_->ShowInactive();") < win_path.index("SyncBounds();")
        < win_path.index("PresentNow(/*no_dwm_flush=*/true);")
        and win_path.index("widget_->ShowInactive();") < win_path.index("if (!weak || !widget_) return false;"),
        "Windows: ShowInactive, weak check, SyncBounds (child HWND drawn and sized), then PresentNow without DwmFlush",
    )
    assert_true(
        mac_path.index("PresentNow();") < mac_path.index("if (!weak || !widget_) return false;")
        < mac_path.index("widget_->ShowInactive();"),
        "macOS: PresentNow, weak check, then ShowInactive",
    )
    assert_true(mac_path.count("if (!weak || !widget_) return false;") == 2
                and win_path.count("if (!weak || !widget_) return false;") == 2,
                "every call that may destroy the widget is followed by a weak check")
    present_body_ex = extract_braced(DRAG_OVERLAY_CC, "void ZanDragOverlayWidget::PresentNow(")
    assert_true("present_now_ex()" in present_body_ex and "ZAN_INVAR_PRESENT_NO_DWM_FLUSH" in present_body_ex,
                "PresentNow uses present_now_ex without DwmFlush when asked")
    hide_body = extract_braced(DRAG_OVERLAY_CC, "void ZanDragOverlayWidget::HideImmediately(")
    assert_true(
        hide_body.index("PushResetPayload();") < hide_body.index("widget_->Hide();"),
        "HideImmediately must push the reset payload before hiding",
    )
    reset_body = extract_braced(DRAG_OVERLAY_CC, "void ZanDragOverlayWidget::PushResetPayload(")
    assert_true('"reset"' in reset_body and '"immediate", true' in reset_body, "reset payload is immediate")
    present_body = extract_braced(DRAG_OVERLAY_CC, "void ZanDragOverlayWidget::PresentNow(")
    assert_true("in_present_now_" in present_body and "GetWeakPtr()" in present_body,
                "PresentNow must guard re-entry through a weak pointer")
    assert_true(
        "PresentNow(" not in hide_body and "PresentNow(" not in extract_braced(
            DRAG_OVERLAY_CC, "void ZanDragOverlayWidget::FinishAndHide("),
        "PresentNow only runs from Update (a posted task), never a hide that may sit in an invoke stack",
    )
    post_hide = extract_braced(DRAG_OVERLAY_CC, "void ZanDragOverlayWidget::PostExternalHide(")
    assert_true(
        "SequencedTaskRunner::GetCurrentDefault()->PostTask(" in post_hide and "GetWeakPtr()" in post_hide,
        "PostExternalHide must PostTask through a weak pointer",
    )

    # HandleTabDragUpdate must be async-only (PostTask) and never accept screenX/screenY.
    handle_drag_body = extract_braced(SIDEBAR_CC, "void ZanInvarSidebar::HandleTabDragUpdate(")
    assert_true(
        "screenX" not in handle_drag_body and "screenY" not in handle_drag_body,
        "HandleTabDragUpdate must not accept screenX/screenY overrides",
    )
    assert_true(
        "drag_overlay_->Update(" not in handle_drag_body
        and "drag_overlay_->FinishAndHide(" not in handle_drag_body
        and "drag_overlay_->HideImmediately(" not in handle_drag_body,
        "HandleTabDragUpdate must never call drag_overlay_ synchronously inside Invar invoke stack",
    )
    assert_true(
        "PostDragOverlayUpdate(" in handle_drag_body
        and "PostDragOverlayFinishAndHide(" in handle_drag_body,
        "HandleTabDragUpdate must post drag_overlay_ updates asynchronously",
    )
    assert_true(
        "SequencedTaskRunner::GetCurrentDefault()->PostTask(" in SIDEBAR_CC,
        "PostDragOverlay* must use SequencedTaskRunner::PostTask",
    )

    # ZanShellView & ZanInvarSidebar lifecycle wiring.
    assert_true("std::unique_ptr<ZanDragOverlayWidget> drag_overlay_;" in SHELL_VIEW_H,
                "ZanShellView must own drag_overlay_")
    assert_true("drag_overlay_ = std::make_unique<ZanDragOverlayWidget>();" in SHELL_VIEW_CC,
                "ZanShellView must construct drag_overlay_")
    assert_true("invar_sidebar_->SetDragOverlay(drag_overlay_.get());" in SHELL_VIEW_CC,
                "ZanShellView must inject drag_overlay_ into invar_sidebar_")
    assert_true("invar_sidebar_->SetDragOverlay(nullptr);" in SHELL_VIEW_CC,
                "ZanShellView destructor must detach drag_overlay_")
    assert_true("drag_overlay_->HideImmediately();" in SHELL_VIEW_CC,
                "ZanShellView::RemovedFromWidget must hide drag_overlay_")
    assert_true("invar_sidebar_->CancelActiveTabDrag(/*immediate=*/true);" in SHELL_VIEW_CC,
                "ZanShellView::VisibilityChanged(!is_visible) must cancel active drag")

    overlay_invoke = extract_braced(SIDEBAR_CC, "void ZanInvarSidebar::HandleOverlayInvokeJson(")
    assert_true(
        'if (method == "tabDragUpdate")' in overlay_invoke
        and '"unsupported_surface"' in overlay_invoke,
        "HandleOverlayInvokeJson must reject tabDragUpdate",
    )
    for fn_sig in (
        "ZanInvarSidebar::~ZanInvarSidebar()",
        "void ZanInvarSidebar::OnRemovedFromWidget()",
        "void ZanInvarSidebar::OnActiveProfileChanged(",
    ):
        body = extract_braced(SIDEBAR_CC, fn_sig)
        assert_true(
            "CancelActiveTabDrag(/*immediate=*/true);" in body,
            f"{fn_sig} must call CancelActiveTabDrag(/*immediate=*/true)",
        )


def build_host_cpp() -> str:
    extracted = "\n".join(
        extract_braced(SIDEBAR_CC, sig)
        for sig in (
            "void ZanInvarSidebar::SetDragOverlay(",
            "void ZanInvarSidebar::OnDragOverlayExternalHide(",
            "void ZanInvarSidebar::PostDragOverlayUpdate(",
            "void ZanInvarSidebar::PostDragOverlayFinishAndHide(",
            "void ZanInvarSidebar::PostDragOverlayHideImmediately(",
            "void ZanInvarSidebar::ApplyPostedDragOverlayUpdate(",
            "void ZanInvarSidebar::ApplyPostedDragOverlayFinish(",
            "void ZanInvarSidebar::ApplyPostedDragOverlayHide(",
            "void ZanInvarSidebar::CancelActiveTabDrag(",
            "void ZanInvarSidebar::HandleOverlayInvokeJson(",
            "void ZanInvarSidebar::HandleTabDragUpdate(",
        )
    )
    to_rect = extract_braced(SIDEBAR_CC, "zan::WebViewDragRect ToWebViewDragRect(")

    return f"""
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "chrome/browser/ui/zan/zan_split_drag_policy.h"
#include "chrome/browser/ui/zan/zan_tab_tearoff_policy.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"

#define FROM_HERE 0

namespace {{
int g_checks = 0;
void Check(bool ok, const char* msg) {{
  ++g_checks;
  if (!ok) {{
    std::cerr << "WEBVIEW_DRAG_HOST_CPP_FAIL: " << msg << "\\n";
    std::exit(1);
  }}
}}
}}  // namespace

using SkColor = uint32_t;
inline uint8_t SkColorGetR(SkColor c) {{ return static_cast<uint8_t>((c >> 16) & 0xFF); }}
inline uint8_t SkColorGetG(SkColor c) {{ return static_cast<uint8_t>((c >> 8) & 0xFF); }}
inline uint8_t SkColorGetB(SkColor c) {{ return static_cast<uint8_t>(c & 0xFF); }}

namespace base {{
struct Value;
struct DictValue {{
  std::map<std::string, std::shared_ptr<Value>> m;
  const std::string* FindString(const std::string& k) const;
  std::optional<int> FindInt(const std::string& k) const;
  std::optional<double> FindDouble(const std::string& k) const;
  std::optional<bool> FindBool(const std::string& k) const;
  void Set(const std::string& k, Value v);
}};
struct Value {{
  std::variant<std::monostate, int, double, bool, std::string, DictValue> v;
  Value() = default;
  Value(int i) : v(i) {{}}
  Value(double d) : v(d) {{}}
  Value(bool b) : v(b) {{}}
  Value(std::string s) : v(std::move(s)) {{}}
  Value(const char* s) : v(std::string(s)) {{}}
  Value(DictValue d) : v(std::move(d)) {{}}
  const std::string* GetIfString() const {{ return std::get_if<std::string>(&v); }}
  const DictValue* GetIfDict() const {{ return std::get_if<DictValue>(&v); }}
}};
const std::string* DictValue::FindString(const std::string& k) const {{
  auto it = m.find(k);
  return it == m.end() ? nullptr : std::get_if<std::string>(&it->second->v);
}}
std::optional<int> DictValue::FindInt(const std::string& k) const {{
  auto it = m.find(k);
  if (it == m.end()) return std::nullopt;
  if (auto* i = std::get_if<int>(&it->second->v)) return *i;
  return std::nullopt;
}}
std::optional<double> DictValue::FindDouble(const std::string& k) const {{
  auto it = m.find(k);
  if (it == m.end()) return std::nullopt;
  if (auto* d = std::get_if<double>(&it->second->v)) return *d;
  if (auto* i = std::get_if<int>(&it->second->v)) return static_cast<double>(*i);
  return std::nullopt;
}}
std::optional<bool> DictValue::FindBool(const std::string& k) const {{
  auto it = m.find(k);
  if (it == m.end()) return std::nullopt;
  if (auto* b = std::get_if<bool>(&it->second->v)) return *b;
  return std::nullopt;
}}
void DictValue::Set(const std::string& k, Value v) {{
  m[k] = std::make_shared<Value>(std::move(v));
}}
inline std::string UTF16ToUTF8(const std::string& s) {{ return s; }}

using RepeatingClosure = std::function<void()>;

template <typename T>
struct WeakPtr {{
  T* ptr = nullptr;
  explicit operator bool() const {{ return ptr != nullptr; }}
  T* operator->() const {{ return ptr; }}
}};
template <typename T>
struct WeakPtrFactory {{
  T* ptr = nullptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {{}}
  WeakPtr<T> GetWeakPtr() {{ return {{ptr}}; }}
}};

template <typename Fn, typename T, typename... Args>
std::function<void()> BindOnce(Fn fn, WeakPtr<T> self, Args&&... args) {{
  auto tup = std::make_shared<std::tuple<std::decay_t<Args>...>>(std::forward<Args>(args)...);
  return [fn, self, tup]() {{
    if (!self) return;
    std::apply([&](auto&&... a) {{ (self.ptr->*fn)(std::move(a)...); }}, *tup);
  }};
}}
template <typename Fn, typename T>
RepeatingClosure BindRepeating(Fn fn, WeakPtr<T> self) {{
  return [fn, self]() {{
    if (self) (self.ptr->*fn)();
  }};
}}

struct SequencedTaskRunner {{
  std::vector<std::function<void()>> queue;
  void PostTask(int, std::function<void()> cb) {{ queue.push_back(std::move(cb)); }}
  void RunAll() {{
    while (!queue.empty()) {{
      auto q = std::move(queue);
      queue.clear();
      for (auto& fn : q) fn();
    }}
  }}
  static SequencedTaskRunner* GetCurrentDefault() {{
    static SequencedTaskRunner r;
    return &r;
  }}
}};
}}  // namespace base

namespace gfx {{
struct Point {{
  int x_ = 0, y_ = 0;
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
}};
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  int right() const {{ return x_ + w_; }}
  bool IsEmpty() const {{ return w_ <= 0 || h_ <= 0; }}
}};
}}  // namespace gfx

namespace display {{
struct Screen {{
  gfx::Point cursor{{500, 300}};
  gfx::Point GetCursorScreenPoint() const {{ return cursor; }}
  static Screen* Get() {{
    static Screen s;
    return &s;
  }}
}};
}}  // namespace display

namespace ui {{
enum ColorId {{ kColorDialogBackground }};
struct ColorProvider {{
  SkColor bg = 0xFF1E1E24u;
  SkColor GetColor(ColorId) const {{ return bg; }}
}};
}}  // namespace ui

namespace views {{
struct Widget {{
  gfx::Rect client_bounds{{100, 50, 1200, 800}};
  Widget* GetTopLevelWidget() {{ return this; }}
  gfx::Rect GetClientAreaBoundsInScreen() const {{ return client_bounds; }}
}};
struct View {{
  gfx::Rect bounds;
  Widget* widget = nullptr;
  gfx::Rect GetBoundsInScreen() const {{ return bounds; }}
  Widget* GetWidget() {{ return widget; }}
}};
}}  // namespace views

struct GURL {{
  std::string s;
  const std::string& spec() const {{ return s; }}
}};

namespace content {{
struct WebContents {{
  int id = 0;
  std::string title;
  GURL url;
  bool placeholder = false;
  const std::string& GetTitle() const {{ return title; }}
  const GURL& GetVisibleURL() const {{ return url; }}
}};
}}  // namespace content

namespace sessions {{
struct TabId {{ int val; int id() const {{ return val; }} }};
struct SessionTabHelper {{
  static TabId IdForTab(content::WebContents* wc) {{ return {{wc ? wc->id : -1}}; }}
}};
}}  // namespace sessions

struct TabStripModel {{
  std::vector<content::WebContents*> tabs;
  int active = 0;
  int count() const {{ return static_cast<int>(tabs.size()); }}
  content::WebContents* GetWebContentsAt(int i) const {{ return tabs[static_cast<size_t>(i)]; }}
  content::WebContents* GetActiveWebContents() const {{
    return (active >= 0 && active < count()) ? tabs[static_cast<size_t>(active)] : nullptr;
  }}
}};

struct BrowserWindowInterface {{}};
struct BrowserView {{
  views::Widget* widget = nullptr;
  views::View contents_view;
  ui::ColorProvider cp;
  views::Widget* GetWidget() {{ return widget; }}
  views::View* contents_container() {{ return &contents_view; }}
  const ui::ColorProvider* GetColorProvider() const {{ return &cp; }}
  static BrowserView* g_instance;
  static BrowserView* GetBrowserViewForBrowser(BrowserWindowInterface*) {{ return g_instance; }}
}};
BrowserView* BrowserView::g_instance = nullptr;

namespace zan {{

inline bool IsEmptyPlaceholderTab(content::WebContents* wc) {{
  return !wc || wc->placeholder;
}}
inline std::optional<uint32_t> GetFrameColorForBrowser(BrowserWindowInterface*) {{
  return 0xFF336699u;
}}

class ZanDragOverlayWidget {{
 public:
  int update_calls = 0;
  int finish_calls = 0;
  int hide_immediate_calls = 0;
  uint64_t last_drag_seq = 0;
  base::DictValue last_payload;
  base::RepeatingClosure on_external_hide;

  void SetOnExternalHideCallback(base::RepeatingClosure cb) {{
    on_external_hide = std::move(cb);
  }}
  bool Update(views::Widget*, base::DictValue drag_payload, uint64_t drag_seq = 0) {{
    ++update_calls;
    last_drag_seq = drag_seq;
    last_payload = std::move(drag_payload);
    return true;
  }}
  void FinishAndHide(base::DictValue inactive_payload) {{
    ++finish_calls;
    last_payload = std::move(inactive_payload);
  }}
  void HideImmediately() {{ ++hide_immediate_calls; }}
  void SimulateExternalHide() {{
    HideImmediately();
    if (on_external_hide) on_external_hide();
  }}
}};

namespace {{
constexpr size_t kMaxDragOverlayUrlLen = 256;

std::vector<zan::TabTearOffStripTab> BuildStripTabsForTearOff(TabStripModel* model) {{
  std::vector<zan::TabTearOffStripTab> out;
  if (!model) return out;
  for (int i = 0; i < model->count(); ++i) {{
    content::WebContents* wc = model->GetWebContentsAt(i);
    zan::TabTearOffStripTab t;
    t.index = i;
    t.id = wc ? wc->id : -1;
    t.is_placeholder = IsEmptyPlaceholderTab(wc);
    out.push_back(std::move(t));
  }}
  return out;
}}

{to_rect}
}}  // namespace

class ZanInvarSidebar {{
 public:
  struct ActiveWebViewDragState {{
    bool active = false;
    int tab_id = -1;
    zan::WebViewDragZone last_zone = zan::WebViewDragZone::kSidebar;
    std::string target_window_id;
    std::string target_window_title;
    uint64_t seq = 0;
    uint64_t drag_session_seq = 0;
  }};

  BrowserWindowInterface* browser_ = nullptr;
  views::View* host_view_ = nullptr;
  ZanDragOverlayWidget* drag_overlay_ = nullptr;
  ActiveWebViewDragState active_drag_state_;
  uint64_t drag_overlay_post_seq_ = 0;
  std::vector<zan::WebViewDragOtherWindow> mock_other_windows;
  std::map<int, zan::SplitDragTabState> mock_split_states;

  int pair_calls = 0;
  std::string last_pair_side;
  int last_pair_src = -1;
  int last_pair_tgt = -1;
  int move_win_calls = 0;
  std::string last_move_win_id;
  int detach_calls = 0;
  int push_snapshot_calls = 0;
  bool last_reply_ok = false;
  base::Value last_reply_val;
  int reply_calls = 0;
  bool invoked_main = false;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{{this}};

  void SetDragOverlay(ZanDragOverlayWidget* drag_overlay);
  void OnDragOverlayExternalHide();
  void PostDragOverlayUpdate(base::DictValue payload, uint64_t drag_session_seq);
  void PostDragOverlayFinishAndHide(base::DictValue inactive_payload);
  void PostDragOverlayHideImmediately();
  void ApplyPostedDragOverlayUpdate(uint64_t post_seq, uint64_t drag_session_seq, base::DictValue payload);
  void ApplyPostedDragOverlayFinish(uint64_t post_seq, base::DictValue inactive_payload);
  void ApplyPostedDragOverlayHide(uint64_t post_seq);
  void CancelActiveTabDrag(bool immediate, bool async_hide = false);
  void HandleOverlayInvokeJson(uint64_t req_id, int32_t reply_surface_id,
                               const std::string& method, const std::string& params_json);
  void HandleInvokeJson(uint64_t, int32_t, const std::string&, const std::string&) {{ invoked_main = true; }}
  void HandleTabDragUpdate(TabStripModel* model, const base::DictValue& params,
                           int32_t reply_surface_id, uint64_t req_id);
  std::string GetActiveProfileId() const {{ return "Default"; }}
  std::string GetFaviconScopeKey() const {{ return "Default"; }}
  std::vector<zan::WebViewDragOtherWindow> CollectOtherWindowsForDrag() const {{ return mock_other_windows; }}
  zan::SplitDragTabState ReadSplitDragTabState(TabStripModel*, const std::string&, int id) const {{
    auto it = mock_split_states.find(id);
    return it == mock_split_states.end() ? zan::SplitDragTabState{{}} : it->second;
  }}
  void HandlePairSplitTabs(TabStripModel*, const base::DictValue& params, int32_t s, uint64_t r) {{
    ++pair_calls;
    last_pair_src = params.FindInt("sourceId").value_or(-1);
    last_pair_tgt = params.FindInt("targetId").value_or(-1);
    last_pair_side = params.FindString("side") ? *params.FindString("side") : "";
    Reply(s, r, true, base::Value(true));
  }}
  void HandleMoveTabToWindow(TabStripModel*, const base::DictValue& params, int32_t s, uint64_t r) {{
    ++move_win_calls;
    last_move_win_id = params.FindString("targetWindowId") ? *params.FindString("targetWindowId") : "";
    Reply(s, r, true, base::Value(true));
  }}
  void HandleDetachTabToNewWindow(TabStripModel*, const base::DictValue&, int32_t s, uint64_t r) {{
    ++detach_calls;
    Reply(s, r, true, base::Value(true));
  }}
  void Reply(int32_t, uint64_t, bool ok, const base::Value& value) {{
    ++reply_calls;
    last_reply_ok = ok;
    last_reply_val = value;
  }}
}};

{extracted}

}}  // namespace zan

int main() {{
  BrowserWindowInterface browser;
  views::Widget widget;
  widget.client_bounds = {{100, 50, 1200, 800}};
  views::View sidebar_view;
  sidebar_view.bounds = {{100, 50, 240, 800}};
  sidebar_view.widget = &widget;
  BrowserView bv;
  bv.widget = &widget;
  bv.contents_view.bounds = {{340, 50, 960, 800}};
  BrowserView::g_instance = &bv;

  content::WebContents wc1{{1, "Tab One", {{"https://one.example"}}, false}};
  content::WebContents wc2{{2, "Tab Two", {{"data:text/html," + std::string(400, 'a')}}, false}};
  TabStripModel model;
  model.tabs = {{&wc1, &wc2}};
  model.active = 0;

  zan::ZanDragOverlayWidget overlay;
  zan::ZanInvarSidebar sb;
  sb.browser_ = &browser;
  sb.host_view_ = &sidebar_view;
  sb.SetDragOverlay(&overlay);
  auto make_tab = [](int id, int index) {{
    zan::SplitDragTabState s;
    s.exists = true;
    s.id = id;
    s.index = index;
    return s;
  }};
  sb.mock_split_states[1] = make_tab(1, 0);
  sb.mock_split_states[2] = make_tab(2, 1);
  auto* runner = base::SequencedTaskRunner::GetCurrentDefault();

  // 1. HandleOverlayInvokeJson rejects tabDragUpdate.
  sb.reply_calls = 0;
  sb.HandleOverlayInvokeJson(1, 9, "tabDragUpdate", "{{}}");
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  Check(!sb.last_reply_ok && !sb.invoked_main &&
            sb.last_reply_val.GetIfString() &&
            *sb.last_reply_val.GetIfString() == "unsupported_surface",
        "overlay surface rejects tabDragUpdate");

  // 2. High-frequency move events are async PostTask & coalesced to latest seq only.
  display::Screen::Get()->cursor = {{500, 300}};  // webview_left
  base::DictValue move_p;
  move_p.Set("phase", "move");
  move_p.Set("tabId", 2);
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, move_p, 1, 10);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  display::Screen::Get()->cursor = {{1000, 300}};  // webview_right
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, move_p, 1, 11);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  Check(overlay.update_calls == 0 && sb.push_snapshot_calls == 0,
        "HandleTabDragUpdate never calls drag_overlay_->Update synchronously");
  runner->RunAll();
  Check(overlay.update_calls == 1 && overlay.last_drag_seq == 1,
        "coalesced PostTask delivers only latest move frame");
  Check(overlay.last_payload.FindString("zone") &&
            *overlay.last_payload.FindString("zone") == "webview_right",
        "latest coalesced zone is webview_right");
  Check(overlay.last_payload.FindString("url") &&
            overlay.last_payload.FindString("url")->size() == 256,
        "long data: URL truncated to 256 bytes");

  // 3. External hide (e.g. window deactivation) resets active_drag_state_ hysteresis.
  overlay.SimulateExternalHide();
  Check(!sb.active_drag_state_.active &&
            sb.active_drag_state_.last_zone == zan::WebViewDragZone::kSidebar,
        "external hide resets active_drag_state_");

  // 4. Drop without explicit tabId is rejected even if a drag was active.
  display::Screen::Get()->cursor = {{500, 300}};
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, move_p, 1, 12);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  base::DictValue drop_no_id;
  drop_no_id.Set("phase", "drop");
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, drop_no_id, 1, 13);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  Check(!sb.last_reply_ok && sb.last_reply_val.GetIfString() &&
            *sb.last_reply_val.GetIfString() == "invalid_tab_id",
        "drop without explicit tabId rejected");

  // 5. Drop on webview_left -> async HideImmediately + delegates to HandlePairSplitTabs(left).
  base::DictValue drop_p;
  drop_p.Set("phase", "drop");
  drop_p.Set("tabId", 2);
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, drop_p, 1, 14);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  Check(sb.pair_calls == 1 && sb.last_pair_src == 2 && sb.last_pair_tgt == 1 &&
            sb.last_pair_side == "left",
        "drop webview_left delegates to HandlePairSplitTabs");
  const int prev_hide = overlay.hide_immediate_calls;
  runner->RunAll();
  Check(overlay.hide_immediate_calls == prev_hide + 1,
        "drop posts HideImmediately asynchronously");

  // 6. Drop on another window -> HandleMoveTabToWindow.
  sb.mock_other_windows = {{{{.window_id = "w2", .title = "Second", .bounds_screen = {{1400, 50, 800, 600}}}}}};
  display::Screen::Get()->cursor = {{1500, 200}};
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, drop_p, 1, 15);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  Check(sb.move_win_calls == 1 && sb.last_move_win_id == "w2",
        "drop other_window delegates to HandleMoveTabToWindow");
  runner->RunAll();

  // 7. Drop outside by >= 28 DIP -> HandleDetachTabToNewWindow.
  sb.mock_other_windows.clear();
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, drop_p, 1, 16);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  Check(sb.detach_calls == 1, "drop detach_new_window delegates to HandleDetachTabToNewWindow");
  runner->RunAll();

  // 8. Cancel phase -> async FinishAndHide + action == cancel.
  display::Screen::Get()->cursor = {{500, 300}};
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, move_p, 1, 17);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  base::DictValue cancel_p;
  cancel_p.Set("phase", "cancel");
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, cancel_p, 1, 18);
  Check(sb.reply_calls == 1, "every tabDragUpdate path replies exactly once");
  Check(overlay.finish_calls == 0 && sb.last_reply_ok &&
            sb.last_reply_val.GetIfDict() &&
            *sb.last_reply_val.GetIfDict()->FindString("action") == "cancel",
        "cancel replies synchronously and posts FinishAndHide");
  runner->RunAll();
  Check(overlay.finish_calls == 1, "posted FinishAndHide ran on task runner");

  // 9. An unknown phase is refused, replied to once.
  base::DictValue bad_p;
  bad_p.Set("phase", "hover");
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, bad_p, 1, 19);
  Check(sb.reply_calls == 1 && !sb.last_reply_ok && sb.last_reply_val.GetIfString() &&
            *sb.last_reply_val.GetIfString() == "invalid_phase",
        "invalid_phase replied exactly once");

  // 10. A move back over the sidebar posts FinishAndHide, replied to once.
  display::Screen::Get()->cursor = {{500, 300}};
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, move_p, 1, 20);
  Check(sb.reply_calls == 1, "move into webview replied exactly once");
  runner->RunAll();
  const int finish_before = overlay.finish_calls;
  display::Screen::Get()->cursor = {{150, 300}};  // the sidebar
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, move_p, 1, 21);
  Check(sb.reply_calls == 1 && sb.last_reply_val.GetIfDict() &&
            *sb.last_reply_val.GetIfDict()->FindString("zone") == "sidebar",
        "move back to the sidebar replied exactly once with zone sidebar");
  runner->RunAll();
  Check(overlay.finish_calls == finish_before + 1, "move back to the sidebar posts FinishAndHide");

  // 11. A drop over the sidebar does nothing: action none, replied to once.
  const int pairs_before = sb.pair_calls;
  sb.reply_calls = 0;
  sb.HandleTabDragUpdate(&model, drop_p, 1, 22);
  Check(sb.reply_calls == 1 && sb.last_reply_ok && sb.last_reply_val.GetIfDict() &&
            *sb.last_reply_val.GetIfDict()->FindString("action") == "none" &&
            sb.pair_calls == pairs_before && sb.move_win_calls == 1 && sb.detach_calls == 1,
        "drop with action none replied exactly once, nothing done");
  runner->RunAll();

  std::cout << "WEBVIEW_DRAG_HOST_CPP_OK: " << g_checks << " checks passed\\n";
  return 0;
}}
"""


def main() -> int:
    check_static_invariants()
    out = compile_and_run(
        build_host_cpp(),
        "webview_drag_host_test",
        extra_flags=["-Wmissing-designated-field-initializers"],
        unsafe_buffer_usage=True,
        capture_output=True,
    )
    sys.stdout.write(out)
    print("WEBVIEW_DRAG_HOST_TESTS_OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
