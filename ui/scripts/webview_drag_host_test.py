#!/usr/bin/env python3
"""Host wiring & native MultiContentsView drop-target tests for Zen-parity WebView Split Drag.

Verifies:
  1. Static invariants: ZanDragOverlayWidget is completely deleted with zero
     remaining references across zan/* and entry.pion; 0004-sidebar-and-frame.patch
     wires MultiContentsView::drop_target_view_ with Zen-parity styling (0 text,
     0 icon, 150ms ease-out, kZanInsetCornerRadius, 2px Space-accent border);
     ZanInvarSidebar advertises webviewSplitDragV1 and drives
     UpdateMultiContentsDropTarget asynchronously via PostTask.
  2. Compiles and runs the REAL extracted PostSplitDropTargetUpdate,
     ApplyPostedSplitDropTargetUpdate, CancelActiveTabDrag,
     HandleOverlayInvokeJson, and HandleTabDragUpdate from zan_invar_sidebar.cc
     under -Wall -Wextra -Werror -Wunsafe-buffer-usage (and ASan/UBSan).
Evidence tier: Mock host (production sidebar methods + patch source checks; no Chromium).
"""

from __future__ import annotations

import sys

from cpp_host_harness import REPO_ROOT, ZAN_DIR, compile_and_run, extract_braced

BUILD_GN = (ZAN_DIR / "BUILD.gn").read_text(encoding="utf-8")
SIDEBAR_H = (ZAN_DIR / "zan_invar_sidebar.h").read_text(encoding="utf-8")
SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SHELL_VIEW_H = (ZAN_DIR / "zan_shell_view.h").read_text(encoding="utf-8")
SHELL_VIEW_CC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
OVERLAY_CC = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")
MENU_CC = (ZAN_DIR / "zan_context_menu_widget.cc").read_text(encoding="utf-8")
TOAST_CC = (ZAN_DIR / "zan_toast_widget.cc").read_text(encoding="utf-8")
PEEK_RAIL_CC = (ZAN_DIR / "zan_peek_rail_widget.cc").read_text(encoding="utf-8")
HOOKS_H = (ZAN_DIR / "zan_hooks.h").read_text(encoding="utf-8")
HOOKS_CC = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
PATCH_0004 = (REPO_ROOT / "engine/patches/0004-sidebar-and-frame.patch").read_text(encoding="utf-8")
MANIFEST_JSON = (REPO_ROOT / "engine/patches/manifest.json").read_text(encoding="utf-8")
ENTRY_PION = (REPO_ROOT / "ui/packages/zan_shell/src/entry.pion").read_text(encoding="utf-8")


def assert_true(cond: bool, msg: str) -> None:
    if not cond:
        raise AssertionError(f"WEBVIEW_DRAG_HOST_FAIL: {msg}")


def check_static_invariants() -> None:
    # 1. ZanDragOverlayWidget must be completely removed.
    assert_true(
        not (ZAN_DIR / "zan_drag_overlay_widget.h").exists()
        and not (ZAN_DIR / "zan_drag_overlay_widget.cc").exists(),
        "zan_drag_overlay_widget.{h,cc} must be deleted",
    )
    assert_true('"zan_webview_drag_policy.h"' in BUILD_GN, "BUILD.gn missing zan_webview_drag_policy.h")
    for fname, src in (
        ("BUILD.gn", BUILD_GN),
        ("zan_invar_sidebar.h", SIDEBAR_H),
        ("zan_invar_sidebar.cc", SIDEBAR_CC),
        ("zan_shell_view.h", SHELL_VIEW_H),
        ("zan_shell_view.cc", SHELL_VIEW_CC),
        ("zan_overlay_widget.cc", OVERLAY_CC),
        ("zan_context_menu_widget.cc", MENU_CC),
        ("zan_toast_widget.cc", TOAST_CC),
        ("zan_peek_rail_widget.cc", PEEK_RAIL_CC),
        ("entry.pion", ENTRY_PION),
    ):
        assert_true(
            "ZanDragOverlayWidget" not in src and "drag_overlay" not in src,
            f"{fname} still contains obsolete ZanDragOverlayWidget / drag_overlay reference",
        )

    # 2. Native MultiContentsView::drop_target_view_ patch & Zen styling invariants.
    for tok in (
        "chrome/browser/ui/views/frame/multi_contents_drop_target_view.cc",
        "chrome/browser/ui/views/frame/multi_contents_drop_target_view.h",
    ):
        assert_true(tok in MANIFEST_JSON, f"manifest.json missing {tok}")
        assert_true(tok in PATCH_0004, f"0004-sidebar-and-frame.patch missing {tok}")

    for tok in (
        "kZanAnimationDurationMs = 150",
        "gfx::Tween::Type::FAST_OUT_SLOW_IN",
        "icon_view_->SetVisible(false);",
        "label_->SetVisible(false);",
        "zan::ComputeSplitDropTargetColors(",
        "zan::kZanInsetCornerRadius",
        "views::CreateRoundedRectBackground(",
        "views::CreateRoundedRectBorder(",
        "SetZanFrameColor(",
        "last_zan_frame_color_",
        "zan_style_applied_",
        "SetInteriorMargin(zan::IsShellEnabled() ? gfx::Insets()",
        "drop_target_bounds.Inset(gfx::Insets::TLBR(zan_top_inset, pad, pad, 0));",
        "drop_target_bounds.Inset(gfx::Insets::TLBR(zan_top_inset, 0, pad, pad));",
        "!drop_target_view_->GetVisible()",
        "zan::RegisterSplitDropTargetHandler(",
        "zan::UnregisterSplitDropTargetHandler(",
        "self->drop_target_view_->Hide(/*suppress_animation=*/true);",
        "self->drop_target_view_->Show(",
        "self->drop_target_view_->Hide(suppress_animation)",
        "MultiContentsDropTargetView::DropSide::START",
        "MultiContentsDropTargetView::DropSide::END",
    ):
        assert_true(tok in PATCH_0004, f"0004-sidebar-and-frame.patch missing {tok!r}")

    # P1-3: Never globally bypass MultiContentsView::IsDragAndDropEnabled().
    assert_true(
        "bool MultiContentsView::IsDragAndDropEnabled()" not in PATCH_0004,
        "0004 must not modify MultiContentsView::IsDragAndDropEnabled()",
    )
    # P3-1: Show() must not call animation_.Reset(0) on side switch.
    assert_true(
        "+    if (side_.has_value() && *side_ != side)" not in PATCH_0004,
        "MultiContentsDropTargetView::Show must not reset animation_ directly",
    )
    # P1-2: ShowProfile path must cancel active drag BEFORE group->ShowProfile.
    show_prof_idx = SIDEBAR_CC.find("group->ShowProfile(loaded, url)")
    assert_true(show_prof_idx > 0, "ShowProfile(loaded, url) not found")
    pre_show_prof = SIDEBAR_CC[max(0, show_prof_idx - 300):show_prof_idx]
    assert_true(
        "self->CancelActiveTabDrag(/*immediate=*/true);" in pre_show_prof,
        "ShowProfile path must call CancelActiveTabDrag(/*immediate=*/true) BEFORE group->ShowProfile",
    )

    for tok in (
        "enum class SplitDropTargetSide",
        "RegisterSplitDropTargetHandler(",
        "UnregisterSplitDropTargetHandler(",
        "UpdateMultiContentsDropTarget(",
    ):
        assert_true(tok in HOOKS_H, f"zan_hooks.h missing {tok!r}")
        if not tok.startswith("enum "):
            assert_true(tok in HOOKS_CC, f"zan_hooks.cc missing {tok!r}")

    # 3. Host advertises webviewSplitDragV1.
    assert_true(
        'caps.Set("webviewSplitDragV1", true);' in SIDEBAR_CC,
        "ZanInvarSidebar must advertise webviewSplitDragV1",
    )

    assert_true('caps.Set("tabTearOffV2", true);' in SIDEBAR_CC, "missing tabTearOffV2")

    # 4. HandleTabDragUpdate must be async-only (PostTask) and never accept screenX/screenY.
    handle_drag_body = extract_braced(SIDEBAR_CC, "void ZanInvarSidebar::HandleTabDragUpdate(")
    assert_true(
        "screenX" not in handle_drag_body and "screenY" not in handle_drag_body,
        "HandleTabDragUpdate must not accept screenX/screenY overrides",
    )
    assert_true(
        "UpdateMultiContentsDropTarget(" not in handle_drag_body,
        "HandleTabDragUpdate must never call UpdateMultiContentsDropTarget synchronously inside Invar invoke stack",
    )
    assert_true(
        "PostSplitDropTargetUpdate(" in handle_drag_body,
        "HandleTabDragUpdate must post native drop target updates asynchronously",
    )
    assert_true(
        "SequencedTaskRunner::GetCurrentDefault()->PostTask(" in SIDEBAR_CC,
        "PostSplitDropTargetUpdate must use SequencedTaskRunner::PostTask",
    )

    # 5. Lifecycle cleanup & surface isolation.
    assert_true(
        "invar_sidebar_->CancelActiveTabDrag(/*immediate=*/true);" in SHELL_VIEW_CC,
        "ZanShellView::VisibilityChanged(!is_visible) must cancel active drag",
    )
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
            "void ZanInvarSidebar::PostSplitDropTargetUpdate(",
            "void ZanInvarSidebar::ApplyPostedSplitDropTargetUpdate(",
            "void ZanInvarSidebar::CancelActiveTabDrag(",
            "void ZanInvarSidebar::HandleOverlayInvokeJson(",
            "void ZanInvarSidebar::HandleTabDragUpdate(",
            "DragThumbnail EncodeDragThumbnail(",
            "bool ZanInvarSidebar::IsCurrentDragSource(",
            "void ZanInvarSidebar::CaptureDragThumbnail(",
            "void ZanInvarSidebar::OnDragThumbnailEncoded(",
            "void ZanInvarSidebar::CollectOtherWindowsForDrag(",
            "void ZanInvarSidebar::PostDragCard(",
            "void ZanInvarSidebar::ApplyPostedDragCard(",
        )
    )
    is_host_dark = extract_braced(SIDEBAR_CC, "bool IsHostDark(")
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
#include <set>
#include <span>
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
  T* get() const {{ return ptr; }}
  T* operator->() const {{ return ptr; }}
}};
template <typename T>
struct WeakPtrFactory {{
  T* ptr = nullptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {{}}
  WeakPtr<T> GetWeakPtr() {{ return {{ptr}}; }}
}};

template <typename Fn, typename... Args>
auto BindOnce(Fn fn, Args... args) {{
  return std::bind_front(fn, std::move(args)...);
}}
template <typename Fn, typename T, typename... Args>
  requires std::is_member_function_pointer_v<Fn>
auto BindOnce(Fn fn, WeakPtr<T> self, Args... args) {{
  return std::bind_front(fn, self.get(), std::move(args)...);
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
using TimeDelta = int;
inline TimeDelta Milliseconds(int ms) {{ return ms; }}
inline void Base64EncodeAppend(std::span<const uint8_t> bytes, std::string* out) {{
  out->append((bytes.size() + 2) / 3 * 4, 'A');
}}
template <class F> auto BindPostTaskToCurrentDefault(F callback) {{
  return [callback](const auto& result) {{
    SequencedTaskRunner::GetCurrentDefault()->PostTask(0, [=] {{ callback(result); }});
  }};
}}
enum class TaskPriority {{ USER_VISIBLE }};
enum class TaskShutdownBehavior {{ CONTINUE_ON_SHUTDOWN }};
struct TaskTraits {{ TaskPriority priority; TaskShutdownBehavior shutdown; }};
struct ThreadPool {{
  static inline std::function<void()> pending;
  template <class F, class R>
  static bool PostTaskAndReplyWithResult(int, const TaskTraits& traits,
                                         F task, R reply) {{
    Check(traits.priority == TaskPriority::USER_VISIBLE &&
              traits.shutdown == TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN,
          "thumbnail encoding does not hold up shutdown");
    pending = [=] {{ reply(task()); }};
    return true;
  }}
}};
}}  // namespace base

struct SkBitmap {{
  int w = 420, h = 280;
  bool immutable = false;
  void setImmutable() {{ immutable = true; }}
  int width() const {{ return w; }}
  int height() const {{ return h; }}
  bool drawsNothing() const {{ return w <= 0 || h <= 0; }}
}};

namespace gfx {{
struct Size {{ int w, h; }};
struct JPEGCodec {{
  static inline size_t bytes = 6;
  static std::optional<std::vector<uint8_t>> Encode(const SkBitmap& bitmap, int) {{
    Check(bitmap.immutable, "only immutable pixels reach the encoder");
    if (!bytes) return std::nullopt;
    return std::vector<uint8_t>(bytes);
  }}
}};
#if TEST_MAC
struct NativeWindow {{
  void* window = nullptr;
  explicit operator bool() const {{ return window; }}
  bool operator<(NativeWindow rhs) const {{ return std::less<void*>{{}}(window, rhs.window); }}
  bool operator==(const NativeWindow& rhs) const = default;
}};
#else
using NativeWindow = void*;
#endif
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
  gfx::NativeWindow top{{}};
  gfx::NativeWindow popup{{}};
  gfx::NativeWindow GetLocalProcessWindowAtPoint(
      const gfx::Point&, const std::set<gfx::NativeWindow>& ignore) {{
    return popup && !ignore.contains(popup) ? popup : top;
  }}
  gfx::Point GetCursorScreenPoint() const {{ return cursor; }}
  static Screen* Get() {{
    static Screen s;
    return &s;
  }}
}};
}}  // namespace display

namespace ui {{
enum ColorId {{ kColorDialogBackground }};
struct BaseWindow {{
  gfx::Rect bounds{{1400, 50, 800, 600}};
  gfx::Rect GetBounds() const {{ return bounds; }}
}};
struct ColorProvider {{
  SkColor bg = 0xFF1E1E24u;
  SkColor GetColor(ColorId) const {{ return bg; }}
}};
}}  // namespace ui

namespace views {{
struct Widget {{
  gfx::Rect client_bounds{{100, 50, 1200, 800}};
  Widget* GetTopLevelWidget() {{ return this; }}
  bool IsClosed() const {{ return false; }}
  bool IsVisible() const {{ return true; }}
  bool IsMinimized() const {{ return false; }}
  gfx::Rect GetClientAreaBoundsInScreen() const {{ return client_bounds; }}
}};
struct View {{
  gfx::Rect bounds;
  Widget* widget = nullptr;
  gfx::Rect GetBoundsInScreen() const {{ return bounds; }}
  bool IsDrawn() const {{ return true; }}
  Widget* GetWidget() {{ return widget; }}
}};
}}  // namespace views

struct GURL {{
  std::string s;
  const std::string& spec() const {{ return s; }}
}};

namespace content {{
struct BitmapWithMetadata {{ SkBitmap bitmap; }};
using CopyFromSurfaceResult = std::optional<BitmapWithMetadata>;
struct RenderWidgetHostView {{
  bool available = true;
  bool IsSurfaceAvailableForCopy() {{ return available; }}
  int copies = 0;
  gfx::Rect bounds{{0, 0, 1920, 1080}};
  gfx::Rect GetViewBounds() {{ return bounds; }}
  std::function<void(const CopyFromSurfaceResult&)> copied;
  void CopyFromSurface(const gfx::Rect& rect, const gfx::Size& size,
                       base::TimeDelta timeout,
                       std::function<void(const CopyFromSurfaceResult&)> cb) {{
    Check(rect.IsEmpty() && size.w == 420 && size.h == 236 && timeout > 0,
          "one scaled full-surface copy with finite timeout");
    ++copies;
    copied = std::move(cb);
  }}
}};
struct WebContents {{
  bool IsBeingDestroyed() {{ return false; }}
  base::WeakPtr<WebContents> GetWeakPtr() {{ return {{this}}; }}
  RenderWidgetHostView* GetRenderWidgetHostView() {{ return view; }}
  int id = 0;
  std::string title;
  GURL url;
  bool placeholder = false;
  bool discarded = false;
  RenderWidgetHostView* view = nullptr;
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
  void ActivateTabAt(int i) {{ active = i; }}
  content::WebContents* GetWebContentsAt(int i) const {{ return tabs[static_cast<size_t>(i)]; }}
  content::WebContents* GetActiveWebContents() const {{
    return (active >= 0 && active < count()) ? tabs[static_cast<size_t>(active)] : nullptr;
  }}
}};

struct Profile {{
  bool otr = false;
  bool IsOffTheRecord() const {{ return otr; }}
}};
struct BrowserWindowInterface {{
  enum Type {{ TYPE_NORMAL, TYPE_DEVTOOLS }};
  Type type = TYPE_NORMAL;
  bool member = false;
  Type GetType() const {{ return type; }}
  Profile* profile = nullptr;
  TabStripModel* model = nullptr;
  ui::BaseWindow window;
  Profile* GetProfile() {{ return profile; }}
  ui::BaseWindow* GetWindow() {{ return &window; }}
  TabStripModel* GetTabStripModel() {{ return model; }}
}};
struct GlobalBrowserCollection {{
  BrowserWindowInterface* target = nullptr;
  static GlobalBrowserCollection* GetInstance() {{
    static GlobalBrowserCollection collection;
    return &collection;
  }}
  BrowserWindowInterface* FindBrowserWithWindow(gfx::NativeWindow w) {{
    return w == gfx::NativeWindow(target) ? target : nullptr;
  }}
}};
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

enum class SplitDropTargetSide {{
  kLeft,
  kRight,
  kCenter,
}};

// The drag card popup as the sidebar drives it: what it was last shown, and
// whether it was ended since.
inline bool IsTabDiscarded(content::WebContents* wc) {{ return wc->discarded; }}
inline bool IsMemberBrowser(BrowserWindowInterface* b) {{ return b->member; }}
inline bool IsBrowserClosing(BrowserWindowInterface*) {{ return false; }}
struct ZanDragCardWidget {{
  gfx::NativeWindow GetNativeWindow() const {{ return display::Screen::Get()->popup; }}
  static inline DragThumbnail last_thumbnail;
  static inline bool available = true;
  static inline int shows = 0;
  static inline int ends = 0;
  static inline gfx::Point last_cursor;
  static inline base::DictValue last_card;
  static bool IsAvailable() {{ return available; }}
  explicit ZanDragCardWidget(views::Widget*) {{}}
  bool Show(const gfx::Point& cursor, base::DictValue card, const DragThumbnail& thumbnail) {{
    last_thumbnail = thumbnail;
    ++shows;
    last_cursor = cursor;
    last_card = std::move(card);
    return true;
  }}
  void End() {{ ++ends; }}
}};

struct DropTargetCall {{
  const BrowserWindowInterface* browser = nullptr;
  std::optional<SplitDropTargetSide> side;
  bool suppress_animation = false;
}};

std::vector<DropTargetCall> g_drop_target_calls;

inline void UpdateMultiContentsDropTarget(
    const BrowserWindowInterface* browser,
    std::optional<SplitDropTargetSide> side,
    bool suppress_animation = false) {{
  g_drop_target_calls.push_back({{browser, side, suppress_animation}});
}}

namespace {{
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
{is_host_dark}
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
    base::WeakPtr<content::WebContents> source;
    std::optional<gfx::Point> cursor;
    base::DictValue card;
    DragThumbnail thumbnail;
    const BrowserWindowInterface* drop_target_browser = nullptr;
  }};

  BrowserWindowInterface* browser_ = nullptr;
  BrowserWindowInterface* active_browser_override_ = nullptr;
  views::View* host_view_ = nullptr;
  ActiveWebViewDragState active_drag_state_;
  uint64_t split_drop_target_post_seq_ = 0;
  std::unique_ptr<ZanDragCardWidget> drag_card_;
  uint64_t drag_card_post_seq_ = 0;
  static inline ZanInvarSidebar* dest = nullptr;
  std::string window_id() const {{ return "w2"; }}
  static ZanInvarSidebar* FindSidebarForBrowser(BrowserWindowInterface*) {{ return dest; }}
  std::map<int, zan::SplitDragTabState> mock_split_states;

  int pair_calls = 0;
  std::string last_pair_side;
  int last_pair_src = -1;
  int last_pair_tgt = -1;
  bool drop_target_hidden_before_pair = false;
  int move_win_calls = 0;
  std::string last_move_win_id;
  int detach_calls = 0;
  int push_snapshot_calls = 0;
  bool last_reply_ok = false;
  base::Value last_reply_val;
  bool invoked_main = false;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{{this}};

  BrowserWindowInterface* GetActiveBrowser() const {{
    return active_browser_override_ ? active_browser_override_ : browser_;
  }}
  void PostSplitDropTargetUpdate(std::optional<zan::SplitDropTargetSide> side,
                                 bool suppress_animation);
  void ApplyPostedSplitDropTargetUpdate(uint64_t post_seq,
                                        std::optional<zan::SplitDropTargetSide> side,
                                        bool suppress_animation);
  void CancelActiveTabDrag(bool immediate, bool async_hide = false);
  void PostDragCard(std::optional<gfx::Point> cursor, base::DictValue card);
  void ApplyPostedDragCard(uint64_t post_seq);
  bool IsCurrentDragSource(uint64_t, int) const;
  void CaptureDragThumbnail(content::WebContents*);
  void OnDragThumbnailEncoded(uint64_t, int, DragThumbnail);
  std::optional<int> FindTabIndexById(TabStripModel* m, int id) const {{
    for (int i = 0; m && i < m->count(); ++i) {{
      if (m->GetWebContentsAt(i)->id == id) return i;
    }}
    return std::nullopt;
  }}
  void HandleOverlayInvokeJson(uint64_t req_id, int32_t reply_surface_id,
                               const std::string& method, const std::string& params_json);
  void HandleInvokeJson(uint64_t, int32_t, const std::string&, const std::string&) {{ invoked_main = true; }}
  void HandleTabDragUpdate(TabStripModel* model, const base::DictValue& params,
                           int32_t reply_surface_id, uint64_t req_id);
  std::string GetActiveProfileId() const {{ return "Default"; }}
  std::string GetFaviconScopeKey() const {{ return "Default"; }}
  void CollectOtherWindowsForDrag(const gfx::Point&, WebViewDragZoneInput&) const;
  zan::SplitDragTabState ReadSplitDragTabState(TabStripModel*, const std::string&, int id) const {{
    auto it = mock_split_states.find(id);
    return it == mock_split_states.end() ? zan::SplitDragTabState{{}} : it->second;
  }}
  void HandlePairSplitTabs(TabStripModel*, const base::DictValue& params, int32_t s, uint64_t r) {{
    ++pair_calls;
    drop_target_hidden_before_pair =
        !g_drop_target_calls.empty() &&
        !g_drop_target_calls.back().side.has_value() &&
        g_drop_target_calls.back().suppress_animation;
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
  int last_detach_drop_x = -1;
  void HandleDetachTabToNewWindow(TabStripModel*, const base::DictValue& params, int32_t s, uint64_t r) {{
    ++detach_calls;
    last_detach_drop_x = params.FindInt("dropX").value_or(-1);
    Reply(s, r, true, base::Value(true));
  }}
  void Reply(int32_t, uint64_t, bool ok, const base::Value& value) {{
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

  zan::ZanInvarSidebar sb;
  sb.browser_ = &browser;
  Profile profile;
  browser.profile = &profile;
  browser.model = &model;
  sb.host_view_ = &sidebar_view;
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
  sb.HandleOverlayInvokeJson(1, 9, "tabDragUpdate", "{{}}");
  Check(!sb.last_reply_ok && !sb.invoked_main &&
            sb.last_reply_val.GetIfString() &&
            *sb.last_reply_val.GetIfString() == "unsupported_surface",
        "overlay surface rejects tabDragUpdate");

  // 2. High-frequency move events are async PostTask & coalesced to latest seq only.
  // WebView is [340..1300) -> left 25% < 580, right 25% > 1060, center [580..1060].
  display::Screen::Get()->cursor = {{420, 300}};  // webview_left (outer 25%)
  base::DictValue move_p;
  move_p.Set("phase", "move");
  move_p.Set("tabId", 2);
  sb.HandleTabDragUpdate(&model, move_p, 1, 10);
  display::Screen::Get()->cursor = {{1200, 300}};  // webview_right (outer 25%)
  sb.HandleTabDragUpdate(&model, move_p, 1, 11);
  Check(zan::g_drop_target_calls.empty() && sb.push_snapshot_calls == 0,
        "HandleTabDragUpdate never calls UpdateMultiContentsDropTarget synchronously");
  runner->RunAll();
  Check(zan::g_drop_target_calls.size() == 1 &&
            zan::g_drop_target_calls.back().browser == &browser &&
            zan::g_drop_target_calls.back().side == zan::SplitDropTargetSide::kRight &&
            !zan::g_drop_target_calls.back().suppress_animation,
        "coalesced PostTask delivers only latest outer-25% right side");

  Check(zan::ZanDragCardWidget::shows == 1 &&
            zan::ZanDragCardWidget::last_cursor.x() == 1200 &&
            zan::ZanDragCardWidget::last_cursor.y() == 300 &&
            *zan::ZanDragCardWidget::last_card.FindString("title") == "Tab Two" &&
            zan::ZanDragCardWidget::last_card.FindBool("sideways") == false &&
            zan::ZanDragCardWidget::last_card.FindBool("dark") == true,
        "coalesced card shown once, upright, centred on the latest pointer, dark");

  // 3. Moving into center 50% (another tab than the active one): the split
  //    preview gives way to the center accent frame, smoothly.
  display::Screen::Get()->cursor = {{820, 300}};
  sb.HandleTabDragUpdate(&model, move_p, 1, 12);
  runner->RunAll();
  Check(zan::g_drop_target_calls.size() == 2 &&
            zan::g_drop_target_calls.back().side == zan::SplitDropTargetSide::kCenter &&
            !zan::g_drop_target_calls.back().suppress_animation,
        "center 50% shows the center frame smoothly");
  Check(sb.last_reply_val.GetIfDict() &&
            *sb.last_reply_val.GetIfDict()->FindString("zone") == "webview_center",
        "center 50% replies webview_center (no fly-back)");

  // 3b. Let go in the middle: the dragged tab becomes the page.
  base::DictValue drop_center;
  drop_center.Set("phase", "drop");
  drop_center.Set("tabId", 2);
  sb.HandleTabDragUpdate(&model, drop_center, 1, 120);
  Check(model.active == 1 && sb.pair_calls == 0 && sb.last_reply_val.GetIfDict() &&
            *sb.last_reply_val.GetIfDict()->FindString("action") == "activate",
        "drop webview_center activates the dragged tab");
  runner->RunAll();
  Check(zan::ZanDragCardWidget::ends >= 1, "drop ends the card");
  // The active tab itself over the middle: neutral, no frame, no jump.
  base::DictValue move_active;
  move_active.Set("phase", "move");
  move_active.Set("tabId", 2);
  sb.HandleTabDragUpdate(&model, move_active, 1, 121);
  runner->RunAll();
  Check(!zan::g_drop_target_calls.back().side.has_value() &&
            *sb.last_reply_val.GetIfDict()->FindString("zone") == "cancel",
        "active tab over the middle shows nothing");
  sb.HandleTabDragUpdate(&model, drop_center, 1, 122);
  Check(model.active == 1 && *sb.last_reply_val.GetIfDict()->FindString("action") == "none",
        "active tab let go in the middle does nothing");
  runner->RunAll();
  model.active = 0;

  // 4. Drop without explicit tabId is rejected even if a drag was active.
  display::Screen::Get()->cursor = {{420, 300}};
  sb.HandleTabDragUpdate(&model, move_p, 1, 13);
  base::DictValue drop_no_id;
  drop_no_id.Set("phase", "drop");
  sb.HandleTabDragUpdate(&model, drop_no_id, 1, 14);
  Check(!sb.last_reply_ok && sb.last_reply_val.GetIfString() &&
            *sb.last_reply_val.GetIfString() == "invalid_tab_id",
        "drop without explicit tabId rejected");

  // 5. Drop on webview_left -> synchronous immediate hide BEFORE HandlePairSplitTabs(left) (P3-4).
  base::DictValue drop_p;
  drop_p.Set("phase", "drop");
  drop_p.Set("tabId", 2);
  sb.HandleTabDragUpdate(&model, drop_p, 1, 15);
  Check(sb.pair_calls == 1 && sb.last_pair_src == 2 && sb.last_pair_tgt == 1 &&
            sb.last_pair_side == "left",
        "drop webview_left delegates to HandlePairSplitTabs");
  Check(sb.drop_target_hidden_before_pair,
        "drop hides drop_target_view_ synchronously BEFORE HandlePairSplitTabs opens split");
  runner->RunAll();

  // Cross the page without changing its active tab. Re-evaluate the
  // release point even when the last preview was the center frame.
  for (int x : {{420, 1200, 820}}) {{
    display::Screen::Get()->cursor = {{x, 300}};
    sb.HandleTabDragUpdate(&model, move_p, 1, 150);
    runner->RunAll();
    const auto expected = x == 420 ? zan::SplitDropTargetSide::kLeft
                          : x == 1200 ? zan::SplitDropTargetSide::kRight
                                      : zan::SplitDropTargetSide::kCenter;
    Check(model.active == 0 && zan::g_drop_target_calls.back().side == expected,
          "dragging tab 2 preserves tab 1 through left, right and center previews");
  }}
  display::Screen::Get()->cursor = {{1200, 300}};
  sb.HandleTabDragUpdate(&model, drop_p, 1, 150);
  Check(sb.pair_calls == 2 && sb.last_pair_src == 2 && sb.last_pair_tgt == 1 &&
            sb.last_pair_side == "right" && sb.drop_target_hidden_before_pair,
        "release at the right edge pairs with the original page");
  runner->RunAll();

  // 5b. P1-2: Switching active Profile/Browser mid-drag hides the OLD browser's drop_target_view_.
  BrowserWindowInterface member_browser;
  sb.active_browser_override_ = &browser;
  display::Screen::Get()->cursor = {{420, 300}};
  sb.HandleTabDragUpdate(&model, move_p, 1, 151);
  runner->RunAll();
  Check(sb.active_drag_state_.drop_target_browser == &browser,
        "drop_target_browser records browser that showed drop target");
  // Simulate Profile switch changing GetActiveBrowser() to member_browser before CancelActiveTabDrag.
  sb.active_browser_override_ = &member_browser;
  const size_t before_prof_cancel = zan::g_drop_target_calls.size();
  sb.CancelActiveTabDrag(/*immediate=*/true);
  Check(zan::g_drop_target_calls.size() == before_prof_cancel + 1 &&
            zan::g_drop_target_calls.back().browser == &browser &&
            !zan::g_drop_target_calls.back().side.has_value() &&
            zan::g_drop_target_calls.back().suppress_animation &&
            sb.active_drag_state_.drop_target_browser == nullptr,
        "CancelActiveTabDrag hides OLD browser's drop_target_view_ even after active browser switched");
  sb.active_browser_override_ = nullptr;

  // 6. Drop on another window -> HandleMoveTabToWindow.
  BrowserWindowInterface other;
  other.profile = &profile;
  other.model = &model;
  zan::ZanInvarSidebar dest;
  dest.browser_ = &other;
  sb.dest = &dest;
  GlobalBrowserCollection::GetInstance()->target = &other;
  auto* screen = display::Screen::Get();
  screen->cursor = {{1500, 200}};
  screen->top = gfx::NativeWindow(&other);
  screen->popup = gfx::NativeWindow(&sb);
  sb.HandleTabDragUpdate(&model, move_p, 1, 160);
  runner->RunAll();
  auto& card = zan::ZanDragCardWidget::last_card;
  Check(*card.FindString("zone") == "other_window" &&
            *card.FindString("targetWindowId") == "w2" &&
            *card.FindString("targetWindowTitle") == model.GetActiveWebContents()->GetTitle(),
        "native hit ignores popup and exposes target on card");
  auto expect_blocked = [&](const char* why) {{
    for (int x : {{420, 820, 1500}}) {{
      screen->cursor = {{x, 200}};
      sb.HandleTabDragUpdate(&model, move_p, 1, 162);
      runner->RunAll();
      Check(*card.FindString("zone") == "cancel" &&
                card.FindString("targetWindowId")->empty() &&
                card.FindString("targetWindowTitle")->empty(), why);
      const int pairs = sb.pair_calls;
      sb.HandleTabDragUpdate(&model, drop_p, 1, 163);
      runner->RunAll();
      Check(sb.pair_calls == pairs && !sb.move_win_calls && !sb.detach_calls &&
                *sb.last_reply_val.GetIfDict()->FindString("action") == "none",
            "occluded release never acts on an underlying page or desktop");
    }}
  }};
  Profile different;
  other.profile = &different;
  expect_blocked("different active profile blocks drop");
  other.profile = &profile;
  profile.otr = true;
  expect_blocked("same OTR profile cannot expose private window title");
  profile.otr = false;
  other.type = BrowserWindowInterface::TYPE_DEVTOOLS;
  expect_blocked("DevTools blocks drop");
  other.type = BrowserWindowInterface::TYPE_NORMAL;
  screen->top = gfx::NativeWindow(&profile);
  expect_blocked("unknown local popup blocks drop");

  // The source's visible Route D member still belongs to the source.
  auto hit = [&](BrowserWindowInterface* b) {{
    GlobalBrowserCollection::GetInstance()->target = b;
    screen->top = gfx::NativeWindow(b);
  }};
  member_browser.member = true;
  member_browser.profile = &profile;
  member_browser.model = &model;
  sb.active_browser_override_ = &member_browser;
  hit(&member_browser);
  screen->cursor = {{420, 200}};
  sb.HandleTabDragUpdate(&model, move_p, 1, 164);
  runner->RunAll();
  Check(*card.FindString("zone") == "webview_left", "own active member is not an occluder");
  sb.active_browser_override_ = nullptr;
  hit(&browser);
  sb.HandleTabDragUpdate(&model, move_p, 1, 165);
  runner->RunAll();
  Check(*card.FindString("zone") == "webview_left", "own host is not an occluder");

  // macOS Route D may hit the child NSWindow. Only the visible member
  // resolves to its sidebar host, whose bounds contain the drop.
  hit(&member_browser);
  expect_blocked("inactive destination member cannot receive a tab");
  dest.active_browser_override_ = &member_browser;
  other.profile = &different;
  member_browser.window.bounds = {{}};
  screen->cursor = {{1500, 200}};
  sb.HandleTabDragUpdate(&model, move_p, 1, 166);
  runner->RunAll();
  Check(*card.FindString("zone") == "other_window" &&
            *card.FindString("targetWindowId") == "w2",
        "Route D active member uses host bounds and active member profile");
  sb.HandleTabDragUpdate(&model, drop_p, 1, 16);
  Check(sb.move_win_calls == 1 && sb.last_move_win_id == "w2",
        "drop other_window delegates to HandleMoveTabToWindow");
  runner->RunAll();

  // 7. Drop outside by >= 28 DIP -> HandleDetachTabToNewWindow.
  sb.HandleTabDragUpdate(&model, move_p, 1, 161);
  runner->RunAll();
  screen->top = {{}};
  screen->popup = {{}};
  sb.HandleTabDragUpdate(&model, drop_p, 1, 17);
  Check(sb.move_win_calls == 1 && sb.detach_calls == 1 && sb.last_detach_drop_x == 1500,
        "drop detach_new_window delegates to HandleDetachTabToNewWindow at the drop point");
  runner->RunAll();
  // Out past the window the card turns on its side.
  sb.HandleTabDragUpdate(&model, move_p, 1, 171);
  runner->RunAll();
  Check(zan::ZanDragCardWidget::last_card.FindBool("sideways") == true,
        "card sideways out past the window");

  // 8. Cancel phase -> async smooth hide + action == cancel.
  display::Screen::Get()->cursor = {{420, 300}};
  sb.HandleTabDragUpdate(&model, move_p, 1, 18);
  runner->RunAll();
  const size_t before_cancel = zan::g_drop_target_calls.size();
  base::DictValue cancel_p;
  cancel_p.Set("phase", "cancel");
  sb.HandleTabDragUpdate(&model, cancel_p, 1, 19);
  Check(zan::g_drop_target_calls.size() == before_cancel && sb.last_reply_ok &&
            sb.last_reply_val.GetIfDict() &&
            *sb.last_reply_val.GetIfDict()->FindString("action") == "cancel",
        "cancel replies synchronously and posts smooth hide");
  runner->RunAll();
  Check(zan::g_drop_target_calls.size() == before_cancel + 1 &&
            !zan::g_drop_target_calls.back().side.has_value() &&
            !zan::g_drop_target_calls.back().suppress_animation,
        "posted smooth hide ran on task runner");
  // Back into the sidebar: the card goes (the sidebar's own copy takes over).
  const int ends_before = zan::ZanDragCardWidget::ends;
  display::Screen::Get()->cursor = {{200, 300}};
  sb.HandleTabDragUpdate(&model, move_p, 1, 20);
  runner->RunAll();
  Check(zan::ZanDragCardWidget::ends == ends_before + 1, "card ends over the sidebar");

  // Surface callback and encoding may finish in either drag generation.
  auto start = [&] {{
    sb.CancelActiveTabDrag(true);
    screen->cursor = {{1500, 200}};
    sb.HandleTabDragUpdate(&model, move_p, 1, 21);
    runner->RunAll();
  }};
  content::RenderWidgetHostView view;
  wc2.view = &view;
  wc2.discarded = true;
  start();
  wc2.discarded = false;
  wc2.placeholder = true;
  start();
  wc2.placeholder = false;
  view.available = false;
  start();
  Check(!view.copies && zan::ZanDragCardWidget::last_thumbnail.data_url.empty(),
        "discarded, placeholder, missing surface fall back to title");
  view.available = true;
  start();
  sb.HandleTabDragUpdate(&model, move_p, 1, 22);
  runner->RunAll();
  Check(view.copies == 1 && *card.FindString("zone") == "detach_new_window" &&
            card.FindString("targetWindowId")->empty(), "once per drag, target cleared");
  view.copied(std::nullopt);
  runner->RunAll();
  Check(!base::ThreadPool::pending, "surface error falls back to title");
  start();
  view.copied(content::BitmapWithMetadata{{{{421, 280}}}});
  runner->RunAll();
  Check(!base::ThreadPool::pending, "oversize surface rejected before encode");
  start();
  auto copied = view.copied;
  start();
  copied(content::BitmapWithMetadata{{}});
  runner->RunAll();
  Check(!base::ThreadPool::pending, "stale copy never encoded");
  view.copied(content::BitmapWithMetadata{{}});
  runner->RunAll();
  auto stale = std::exchange(base::ThreadPool::pending, {{}});
  start();
  stale();
  Check(zan::ZanDragCardWidget::last_thumbnail.data_url.empty(), "old encode lost race to same tab");
  view.copied(content::BitmapWithMetadata{{{{397, 219}}}});
  runner->RunAll();
  const int old_shows = zan::ZanDragCardWidget::shows;
  base::ThreadPool::pending();
  Check(zan::ZanDragCardWidget::shows == old_shows + 1 &&
            zan::ZanDragCardWidget::last_thumbnail.data_url == "data:image/jpeg;base64,AAAAAAAA" &&
            zan::ZanDragCardWidget::last_thumbnail.width == 397 &&
            zan::ZanDragCardWidget::last_thumbnail.height == 219,
        "encode refreshes stationary card");
  content::WebContents replacement{{2, "Replacement", {{"https://new.example"}}, false}};
  model.tabs[1] = &replacement;
  sb.HandleTabDragUpdate(&model, move_p, 1, 23);
  runner->RunAll();
  Check(zan::ZanDragCardWidget::last_thumbnail.data_url.empty(),
        "replaced contents with same tab id clear previous image");
  model.tabs[1] = &wc2;
  start();
  Check(zan::ZanDragCardWidget::last_thumbnail.data_url.empty(), "new drag clears previous image");
  view.copied(content::BitmapWithMetadata{{}});
  runner->RunAll();
  sb.CancelActiveTabDrag(true);
  base::ThreadPool::pending();
  Check(sb.active_drag_state_.thumbnail.data_url.empty(), "cancel rejects pending encode");
  gfx::JPEGCodec::bytes = 0;
  Check(zan::EncodeDragThumbnail({{420, 236, true}}).data_url.empty(), "JPEG failure");
  gfx::JPEGCodec::bytes = 50000;
  Check(zan::EncodeDragThumbnail({{420, 236, true}}).data_url.empty(), "oversize JPEG");
  std::cout << "WEBVIEW_DRAG_HOST_CPP_OK: " << g_checks << " checks passed\\n";
  return 0;
}}
"""


def main() -> int:
    check_static_invariants()
    for mac in (True, False):
        out = compile_and_run(
            build_host_cpp(),
            "webview_drag_host_test",
            defines=[f"TEST_MAC={int(mac)}"],
            extra_flags=["-Wmissing-designated-field-initializers"],
            unsafe_buffer_usage=True,
            capture_output=True,
        )
        sys.stdout.write(("macOS" if mac else "Windows") + " M160 mock " + out)
    print("WEBVIEW_DRAG_HOST_TESTS_OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
