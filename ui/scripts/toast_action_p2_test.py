#!/usr/bin/env python3
"""Offline C++20 regression suite for PR #361 R2 P2 fixes:
  1. Win32 zero-SetFocus pointer relay via `zan_invar_inject_pointer`
     (`zan_invar_loader.cc` unconditional symbol resolution + child HWND stays
     `WS_EX_TRANSPARENT | WS_EX_NOACTIVATE` & disabled + `ToastPointerRelayHost`
     forwards enter/move/exit/left-press/drag/release/capture-lost with 0 focus).
  2. Generation guard & double-click guard in `ZanToastWidget::HandleInvokeJson`
     (double-click posts 1 task; queued click never dismisses a newer action,
     plain, or re-entrant `Show(...)` toast).
  3. Space/Profile switch action-toast dismissal + `ActivateTabById` cross-Space
     visibility sync (`active_space_id_`, `SaveWindowSpace`, `PushSnapshot`).
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice as take
from chromium_test_stubs import STD_INCLUDES

TOAST_CC = (ZAN_DIR / "zan_toast_widget.cc").read_text(encoding="utf-8")
REMOTE_WIN_H = (ZAN_DIR / "zan_remote_gpu_win.h").read_text(encoding="utf-8")
LOADER_CC = (ZAN_DIR / "zan_invar_loader.cc").read_text(encoding="utf-8")
SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")


def verify_source_invariants() -> None:
    # P2 #1: zan_invar_inject_pointer must be resolved BEFORE `if (IsInvarUiEnabled())`.
    idx_inject = LOADER_CC.index('"zan_invar_inject_pointer"')
    idx_tex_if = LOADER_CC.index("if (IsInvarUiEnabled()) {", LOADER_CC.index("zan_invar_put_site_icon"))
    assert idx_inject < idx_tex_if, "zan_invar_inject_pointer must be resolved unconditionally outside IsInvarUiEnabled()"

    # Windows remote handle guard header must be included in zan_toast_widget.cc.
    assert '#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"' in TOAST_CC

    # P2 #3: OnActiveProfileChanged, showProfileInWindow Space switch, and deleteSpace all call DismissActionToast().
    assert SIDEBAR_CC.count("DismissActionToast()") >= 3, "expected >= 3 DismissActionToast() call sites in zan_invar_sidebar.cc"


REMOTE_WIN_HELPERS = take(
    REMOTE_WIN_H,
    "inline constexpr uintptr_t kWinRemoteHandleMask",
    "\nvoid PrepareRemoteLayer(",
)


RELAY_CLASS = take(
    TOAST_CC,
    "class ZanToastWidget::ToastPointerRelayHost : public views::NativeViewHost {",
    "#endif\n\nZanToastWidget::ZanToastWidget()",
)
VTABLE_FN = take(
    TOAST_CC,
    "const ZanInvarHostVtable& GetToastInvarVtable(",
    "\n}  // namespace",
)
DETACH = take(TOAST_CC, "void ZanToastWidget::DetachInvarSurface()", "// static")
SHOW_BLOCK = take(
    TOAST_CC,
    "// static\nvoid ZanToastWidget::OnInvokeJsonThunk(",
    "void ZanToastWidget::PushToastSnapshot(",
)
DISMISS_BLOCK = take(
    TOAST_CC,
    "void ZanToastWidget::Dismiss() {",
    "void ZanToastWidget::OnWidgetBoundsChanged(",
)
ACTIVATE_FN = take(
    SIDEBAR_CC,
    "void ZanInvarSidebar::ActivateTabById(",
    "bool ZanInvarSidebar::HandleUnhandledKey(",
)
FIND_TAB_FN = take(
    SIDEBAR_CC,
    "std::optional<int> ZanInvarSidebar::FindTabIndexById(",
    "void ZanInvarSidebar::DetachSurface(",
)


def make_harness(mac: bool) -> str:
    return f"""
{STD_INCLUDES}#include <deque>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"

#define FROM_HERE 0
#define BUILDFLAG(x) x
#define IS_WIN {int(not mac)}
#define IS_MAC {int(mac)}

static int g_widget_creations = 0;
static long g_hwnd_exstyle = 0;
#if IS_WIN
struct HWND__;
using HWND = void*;
using LONG_PTR = long;
constexpr long WS_EX_TRANSPARENT = 0x20;
constexpr long WS_EX_NOACTIVATE = 0x08000000L;
constexpr int GWL_EXSTYLE = -20;
constexpr int FALSE = 0;

static int g_hwnd_enabled = 1;
static int g_set_focus_calls = 0;
static int g_is_window_calls = 0;
static int g_get_window_long_calls = 0;
static int g_set_window_long_calls = 0;
static int g_enable_window_calls = 0;
static bool g_win_remote_handle = false;
static bool IsWindow(HWND h) {{
  ++g_is_window_calls;
  return h != nullptr;
}}
static LONG_PTR GetWindowLongPtrW(HWND, int) {{
  ++g_get_window_long_calls;
  return g_hwnd_exstyle;
}}
static void SetWindowLongPtrW(HWND, int, LONG_PTR s) {{
  ++g_set_window_long_calls;
  g_hwnd_exstyle = s;
}}
static void EnableWindow(HWND, int e) {{
  ++g_enable_window_calls;
  g_hwnd_enabled = e;
}}

namespace zan {{
{REMOTE_WIN_HELPERS}
}}  // namespace zan

#endif
struct InjectedEvent {{
  int32_t sid;
  int32_t kind;
  double x;
  double y;
  int32_t button;
}};
static std::vector<InjectedEvent> g_injected;

static void FakeInjectPointer(int32_t sid, int32_t kind, double x, double y, int32_t button) {{
  g_injected.push_back({{sid, kind, x, y, button}});
}}

template <typename T>
using raw_ptr = T*;

namespace ui {{
struct MouseEvent {{
  double px = 0.0;
  double py = 0.0;
  bool left_only = true;
  double x() const {{ return px; }}
  double y() const {{ return py; }}
  bool IsOnlyLeftMouseButton() const {{ return left_only; }}
}};
}}  // namespace ui

namespace gfx {{
struct Rect {{
  int width() const {{ return 800; }}
  int height() const {{ return 600; }}
}};
}}  // namespace gfx

namespace views {{
struct View {{
  enum class FocusBehavior {{ NEVER, ALWAYS }};
  FocusBehavior focus_behavior = FocusBehavior::ALWAYS;
  void SetFocusBehavior(FocusBehavior fb) {{ focus_behavior = fb; }}
}};
struct NativeViewHost : public View {{
  virtual ~NativeViewHost() = default;
  virtual void OnMouseEntered(const ui::MouseEvent&) {{}}
  virtual void OnMouseMoved(const ui::MouseEvent&) {{}}
  virtual void OnMouseExited(const ui::MouseEvent&) {{}}
  virtual bool OnMousePressed(const ui::MouseEvent&) {{ return false; }}
  virtual bool OnMouseDragged(const ui::MouseEvent&) {{ return false; }}
  virtual void OnMouseReleased(const ui::MouseEvent&) {{}}
  virtual void OnMouseCaptureLost() {{}}
}};
struct Widget {{
  struct InitParams {{
    enum Ownership {{ CLIENT_OWNS_WIDGET, TYPE_POPUP }};
    InitParams(Ownership, Ownership) {{}}
    enum class WindowOpacity {{ kTranslucent }};
    enum class Activatable {{ kNo }};
    enum class ShadowType {{ kNone }};
    void* parent = nullptr;
    WindowOpacity opacity = WindowOpacity::kTranslucent;
    Activatable activatable = Activatable::kNo;
    bool accept_events = false;
    bool dont_show_in_taskbar = false;
    ShadowType shadow_type = ShadowType::kNone;
    std::string name;
  }};
  bool events = false;
  bool closed = false;
  int id = 0;
  std::unique_ptr<NativeViewHost> host;
  void AddObserver(void*) {{}}
  void RemoveObserver(void*) {{}}
  void* GetNativeView() {{ return this; }}
  bool IsClosed() const {{ return closed; }}
  gfx::Rect GetClientAreaBoundsInScreen() const {{ return {{}}; }}
  void CloseNow() {{ closed = true; }}
  void ShowInactive() {{}}
  void LayoutRootViewIfNecessary() {{}}
  void Init(InitParams p) {{
    assert(p.activatable == InitParams::Activatable::kNo);
    events = p.accept_events;
    id = ++g_widget_creations;
  }}
  NativeViewHost* SetContentsView(std::unique_ptr<NativeViewHost> h) {{
    host = std::move(h);
    return host.get();
  }}
}};
}}  // namespace views

namespace base {{
namespace i18n {{
inline bool IsRTL() {{ return false; }}
}}  // namespace i18n
struct OnceClosure {{
  std::function<void()> fn;
  OnceClosure() = default;
  OnceClosure(std::function<void()> f) : fn(std::move(f)) {{}}
  OnceClosure(OnceClosure&& other) noexcept : fn(std::exchange(other.fn, {{}})) {{}}
  OnceClosure& operator=(OnceClosure&& other) noexcept {{
    if (this != &other) fn = std::exchange(other.fn, {{}});
    return *this;
  }}
  void Reset() {{ fn = {{}}; }}
  explicit operator bool() const {{ return bool(fn); }}
  void Run() {{
    auto f = std::exchange(fn, {{}});
    if (f) f();
  }}
}};
template <class T>
struct WeakPtr {{
  T* p = nullptr;
  std::weak_ptr<int> live;
  explicit operator bool() const {{ return p && !live.expired(); }}
  T* operator->() const {{ return p; }}
  T* get() const {{ return p; }}
}};
template <class T>
struct WeakPtrFactory {{
  T* p;
  std::shared_ptr<int> live = std::make_shared<int>(1);
  WeakPtr<T> GetWeakPtr() {{ return {{p, live}}; }}
}};
template <class T>
T* Unretained(T* p) {{ return p; }}
template <class F, class T>
OnceClosure BindOnce(F f, T* p) {{
  return {{[f, p]() {{ (p->*f)(); }}}};
}}
struct CallbackListSubscription {{}};
template <class F, class... A>
OnceClosure BindRepeating(F, A...) {{ return {{}}; }}
template <class F, class T>
OnceClosure BindOnce(F f, WeakPtr<T> p, uint64_t g, OnceClosure c) {{
  auto sp = std::make_shared<OnceClosure>(std::move(c));
  return {{[f, p, g, sp]() mutable {{ f(p, g, std::move(*sp)); }}}};
}}
int Milliseconds(int ms) {{ return ms; }}
struct SequencedTaskRunner {{
  std::deque<OnceClosure> q;
  static SequencedTaskRunner* GetCurrentDefault() {{
    static SequencedTaskRunner r;
    return &r;
  }}
  void PostTask(int, OnceClosure f) {{ q.push_back(std::move(f)); }}
  void DeleteSoon(int, std::unique_ptr<views::Widget>) {{}}
  void Drain() {{
    while (!q.empty()) {{
      auto c = std::move(q.front());
      q.pop_front();
      c.Run();
    }}
  }}
}};
}}  // namespace base

struct OneShotTimer {{
  int ms = 0;
  base::OnceClosure callback;
  void Stop() {{ ms = 0; callback.Reset(); }}
  void Start(int, int n, base::OnceClosure f) {{ ms = n; callback = std::move(f); }}
  void Fire() {{ std::move(callback).Run(); }}
}};

static bool IsInvarUiEnabled() {{ return true; }}
static int g_layers = 0, g_flags = 0;
static int g_attempts = 0, g_reclaims = 0;
static bool g_full = false, g_hidden = false;
struct ZanInvarLoader {{
  static ZanInvarLoader* RemoteIfLoaded() {{
#if IS_MAC
    static ZanInvarLoader remote;
    return &remote;
#else
    if (g_win_remote_handle) {{
      static ZanInvarLoader remote;
      return &remote;
    }}
    return nullptr;
#endif
  }}
  static ZanInvarLoader* ForSurface(std::string_view name) {{
    assert(name == "toast");
#if IS_MAC
    return RemoteIfLoaded();
#else
    return g_win_remote_handle ? RemoteIfLoaded() : Get();
#endif
  }}
  auto attach_ex() const {{
    return [](const char*, uint32_t, int32_t, int flags, const ZanInvarHostVtable*, void*) {{
      ++g_attempts;
      g_flags = flags;
      return g_full ? -1 : 7;
    }};
  }}
  auto detach() const {{ return [](int32_t id) {{ assert(id == 7 && !g_layers); }}; }}
  static ZanInvarLoader* Get() {{
    static ZanInvarLoader l;
    return &l;
  }}
  bool is_loaded() const {{ return true; }}
  bool EnsureLoaded() {{ return true; }}
  auto attach() const {{ return [](const char*, uint32_t, int32_t, const ZanInvarHostVtable*, void*) -> int32_t {{ return 7; }}; }}
  auto native_view() const {{
    return [](int32_t sid) -> void* {{
#if IS_WIN
      if (g_win_remote_handle) {{
        return zan::MakeWinRemoteNativeHandle(sid);
      }}
#else
      (void)sid;
#endif
      return &g_hwnd_exstyle;
    }};
  }}
  zan_invar_inject_pointer_fn inject_pointer() const {{ return &FakeInjectPointer; }}
}};
struct ZanOverlayWidget {{
  static bool ReclaimOneHiddenOverlay() {{ return false; }}
  static bool ReclaimHiddenFor(ZanInvarLoader* loader) {{
    assert(loader == ZanInvarLoader::RemoteIfLoaded());
    ++g_reclaims;
    if (!g_hidden) return false;
    g_full = g_hidden = false;
    return true;
  }}
}};
#if IS_MAC
static void SyncRemoteLayer(ZanInvarLoader* owner, int id, views::NativeViewHost* host, int) {{
  assert(owner == ZanInvarLoader::RemoteIfLoaded() && id == 7);
  g_layers = host ? 1 : 0;
}}
#else
static void SyncRemoteLayer(ZanInvarLoader* owner, int id, views::NativeViewHost* host, int) {{
  if (g_win_remote_handle) {{
    assert(owner == ZanInvarLoader::RemoteIfLoaded() && id == 7);
    g_layers = host ? 1 : 0;
  }}
}}
#endif
static void DetachInvarNativeViewPlatform(void*, void*) {{}}
static bool AttachInvarNativeViewPlatform(void*, void*, bool, uint64_t) {{ return true; }}
static void SyncInvarNativeViewBoundsPlatform(void*, void*) {{}}
[[maybe_unused]] static base::CallbackListSubscription RegisterWinRemoteFallbackCallback(base::OnceClosure) {{ return {{}}; }}

namespace zan {{

{VTABLE_FN}

class ZanToastWidget {{
 public:
  views::Widget* anchor_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  views::NativeViewHost* invar_host_ = nullptr;
  ZanInvarLoader* owner_ = nullptr;
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
  bool widget_accept_events_ = false;
  std::string message_;
  std::optional<uint32_t> space_frame_argb_;
  int top_inset_dip_ = 0;
  int last_pad_dip_ = -1;
  std::string action_kind_;
  std::optional<int> action_tab_id_;
  base::OnceClosure on_action_;
  bool notice_ = false;
  uint64_t show_generation_ = 0;
  bool align_left_ = false;
  OneShotTimer dismiss_timer_;
  base::CallbackListSubscription remote_fallback_sub_;
  base::WeakPtrFactory<ZanToastWidget> weak_factory_{{this}};
  void OnWinRemoteFallback();

  void RegisterActiveToast() {{}}
  void UnregisterActiveToast() {{}}
  void DetachInvarSurface();
  bool Reposition() {{ return true; }}
  bool Show(views::Widget* anchor_widget,
            const std::string& message,
            std::optional<uint32_t> space_frame_argb,
            int top_inset_dip = 0,
            std::string action_kind = std::string(),
            std::optional<int> action_tab_id = std::nullopt,
            base::OnceClosure on_action = base::OnceClosure(),
            bool notice = false,
            std::optional<bool> align_left = std::nullopt);
  void Dismiss();
  void DismissActionToast();
  void DismissIfActionTab(int tab_id);
  void DismissIfActionTabRemoved(int tab_id);
  void DismissDrmRetryIfTabNotIn(const std::vector<int>& visible_tab_ids);
  void OnWidgetDestroying(views::Widget* widget);
  void Click() {{ OnInvokeJsonThunk(this, 1, "toastAction", 11, "{{}}", 2); }}
  ~ZanToastWidget() {{ Dismiss(); }}

 private:
  // Real `private:` access control verified by clang++ -std=c++20 -Wall -Werror:
  // `ZanToastWidget::ToastPointerRelayHost` is a nested class (not an anonymous-
  // namespace class) so it compiles against private `AcceptsPointerRelay()` and
  // `RelayPointerToInvar(...)` without any test-only `public:` relaxation.
  class ToastPointerRelayHost;
  static void OnInvokeJsonThunk(void*, uint64_t, const char*, uint32_t, const char*, uint32_t);
  void HandleInvokeJson(const std::string& method);
  bool AcceptsPointerRelay() const {{ return widget_accept_events_ && invar_surface_id_ > 0; }}
  void RelayPointerToInvar(int32_t kind, double x, double y, int32_t button);
}};

{RELAY_CLASS}

{DETACH}
{SHOW_BLOCK}

{DISMISS_BLOCK}

// Minimal harness for real ZanInvarSidebar::ActivateTabById + FindTabIndexById.
namespace content {{
struct WebContents {{
  int id = 0;
  bool placeholder = false;
}};
}}  // namespace content

static bool IsEmptyPlaceholderTab(content::WebContents* wc) {{
  return !wc || wc->placeholder;
}}

namespace sessions {{
struct SessionTabHelper {{
  int tid = 0;
  int id() const {{ return tid; }}
  static SessionTabHelper IdForTab(content::WebContents* wc) {{ return {{wc ? wc->id : 0}}; }}
}};
}}  // namespace sessions

struct TabStripModel {{
  std::vector<content::WebContents> tabs = {{{{1, false}}, {{42, false}}, {{99, true}}}};
  int active = 0;
  int activations = 0;
  int count() const {{ return static_cast<int>(tabs.size()); }}
  content::WebContents* GetWebContentsAt(int i) {{ return &tabs[static_cast<size_t>(i)]; }}
  void ActivateTabAt(int i) {{ active = i; ++activations; }}
}};

struct BrowserWindowInterface {{
  TabStripModel model;
  TabStripModel* GetTabStripModel() {{ return &model; }}
}};

static std::string g_saved_window_space;
static void SaveWindowSpace(BrowserWindowInterface*, const std::string& space_id) {{
  g_saved_window_space = space_id;
}}

class ZanInvarSidebar {{
 public:
  struct TabPlacement {{
    std::string space_id;
    std::string folder_id;
  }};
  BrowserWindowInterface browser;
  std::string active_space_id_ = "home";
  std::map<std::string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  int push_snapshots = 0;
  BrowserWindowInterface* GetActiveBrowser() {{ return &browser; }}
  std::string GetActiveProfileId() const {{ return "p1"; }}
  void PushSnapshot() {{ ++push_snapshots; }}
  std::optional<int> FindTabIndexById(TabStripModel* model, int tab_id) const;
  void ActivateTabById(int tab_id);
}};

{ACTIVATE_FN}
{FIND_TAB_FN}

}}  // namespace zan

int main() {{
  using namespace zan;
  auto& q = *base::SequencedTaskRunner::GetCurrentDefault();
  views::Widget anchor;

#if IS_MAC
  {{
    ZanToastWidget t;
    g_full = true;
    assert(!t.Show(&anchor, "No slot", std::nullopt));
    assert(g_attempts == 1 && g_reclaims == 1 && !g_layers && !t.owner_ && !t.widget_);
    g_hidden = true;
    assert(t.Show(&anchor, "Saved", std::nullopt));
    assert(g_attempts == 3 && g_reclaims == 2 && !g_hidden);
    assert(g_layers == 1 && g_flags == (ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH));
    assert(!t.widget_->events && t.dismiss_timer_.ms == 2000);
    t.dismiss_timer_.Fire();
    assert(!t.widget_ && !g_layers && !t.owner_);
    assert(t.Show(&anchor, "Switch", std::nullopt, 0, "switch_tab", 42, {{[]() {{}}}}));
    assert(t.widget_->events && g_flags == ZAN_INVAR_EMBED_NON_ACTIVATING);
    assert(g_layers == 1 && t.dismiss_timer_.ms == 3000);
    t.dismiss_timer_.Fire();
    assert(!t.widget_ && !g_layers && !t.owner_);
  }}
#else
  // --- P2 #1: Win32 zero-SetFocus pointer relay ---
  {{
    ZanToastWidget t;
    g_win_remote_handle = false;
    g_hwnd_exstyle = 0;
    g_hwnd_enabled = 1;
    g_is_window_calls = 0;
    g_get_window_long_calls = 0;
    g_set_window_long_calls = 0;
    g_enable_window_calls = 0;
    g_injected.clear();
    t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[]() {{}}}});
    assert(t.widget_->events);
    assert(g_is_window_calls == 1);
    assert(g_get_window_long_calls == 1);
    assert(g_set_window_long_calls == 1);
    assert(g_enable_window_calls == 1);
    assert((g_hwnd_exstyle & WS_EX_TRANSPARENT) != 0);
    assert((g_hwnd_exstyle & WS_EX_NOACTIVATE) != 0);
    assert(g_hwnd_enabled == FALSE);
    assert(t.invar_host_->focus_behavior == views::View::FocusBehavior::NEVER);

    // Right click ignored; left hover/press/drag/release/exit/capture-lost relayed with 0 SetFocus.
    assert(!t.invar_host_->OnMousePressed({{264.0, 42.0, false}}));
    assert(g_injected.empty());
    t.invar_host_->OnMouseEntered({{264.0, 42.0, true}});
    t.invar_host_->OnMouseMoved({{265.0, 42.0, true}});
    assert(t.invar_host_->OnMousePressed({{264.0, 42.0, true}}));
    assert(t.invar_host_->OnMouseDragged({{10.0, 10.0, true}}));
    t.invar_host_->OnMouseReleased({{10.0, 10.0, true}});
    t.invar_host_->OnMouseCaptureLost();
    t.invar_host_->OnMouseExited({{-1.0, -1.0, true}});
    assert(g_set_focus_calls == 0);
    assert(g_injected.size() == 7);
    assert(g_injected[0].kind == 1 && g_injected[2].kind == 0 && g_injected[3].kind == 1);
    assert(g_injected[4].kind == 2 && g_injected[5].kind == 3 && g_injected[6].kind == 7);

    // Plain toast relays zero pointer events and keeps child click-through/disabled.
    g_injected.clear();
    t.Show(&anchor, "Copied current URL!", std::nullopt, 0);
    assert(!t.widget_->events);
    assert(g_is_window_calls == 2);
    assert(g_set_window_long_calls == 2);
    assert(g_enable_window_calls == 2);
    assert((g_hwnd_exstyle & WS_EX_TRANSPARENT) != 0);
    assert(g_hwnd_enabled == FALSE);
    assert(!t.invar_host_->OnMousePressed({{264.0, 42.0, true}}));
    t.invar_host_->OnMouseMoved({{264.0, 42.0, true}});
    assert(g_injected.empty());

    // Async teardown safety: destroying ZanToastWidget while ToastPointerRelayHost
    // outlives it (e.g. deferred Widget DeleteSoon) safely no-ops via WeakPtr.
    std::unique_ptr<views::NativeViewHost> surviving_host;
    {{
      ZanToastWidget doomed;
      doomed.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[]() {{}}}});
      surviving_host = std::move(doomed.widget_->host);
    }}
    g_injected.clear();
    assert(!surviving_host->OnMousePressed({{264.0, 42.0, true}}));
    surviving_host->OnMouseMoved({{264.0, 42.0, true}});
    surviving_host->OnMouseReleased({{264.0, 42.0, true}});
    surviving_host->OnMouseCaptureLost();
    assert(g_injected.empty());
  }}

  // --- Windows remote 'ZANR' handle must NEVER invoke Win32 HWND APIs ---
  {{
    assert(IsWinRemoteNativeHandle(MakeWinRemoteNativeHandle(7)));
    assert(!IsWinRemoteNativeHandle(&g_hwnd_exstyle));
    ZanToastWidget t;
    g_win_remote_handle = true;
    g_layers = 0;
    g_hwnd_exstyle = 0;
    g_hwnd_enabled = 1;
    g_is_window_calls = 0;
    g_get_window_long_calls = 0;
    g_set_window_long_calls = 0;
    g_enable_window_calls = 0;

    assert(t.Show(&anchor, "Copied current URL!", std::nullopt, 0));
    assert(t.widget_ && !t.widget_->events && t.invar_attached_ && g_layers == 1);
    assert(g_is_window_calls == 0);
    assert(g_get_window_long_calls == 0);
    assert(g_set_window_long_calls == 0);
    assert(g_enable_window_calls == 0);
    assert(g_hwnd_exstyle == 0 && g_hwnd_enabled == 1);

    assert(t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[]() {{}}}}));
    assert(t.widget_ && t.widget_->events && t.invar_attached_ && g_layers == 1);
    assert(g_is_window_calls == 0);
    assert(g_get_window_long_calls == 0);
    assert(g_set_window_long_calls == 0);
    assert(g_enable_window_calls == 0);
    assert(g_hwnd_exstyle == 0 && g_hwnd_enabled == 1);

    t.Dismiss();
    assert(!t.widget_ && g_layers == 0);
    assert(g_is_window_calls == 0);
    assert(g_get_window_long_calls == 0);
    assert(g_set_window_long_calls == 0);
    assert(g_enable_window_calls == 0);
    g_win_remote_handle = false;
  }}

#endif
  // --- P2 #2: Generation guard + double-click guard ---
  {{
    // 2a. Double-click queues exactly 1 task.
    ZanToastWidget t;
    int runs = 0;
    t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[&]() {{ ++runs; }}}});
    t.Click();
    t.Click();
    assert(q.q.size() == 1);
    q.Drain();
    assert(runs == 1 && !t.widget_);

    // 2b. Click tab 42, then newer action toast 99 arrives before Drain -> 99 stays alive!
    runs = 0;
    t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[&]() {{ ++runs; }}}});
    t.Click();
    t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 99, {{[]() {{}}}});
    q.Drain();
    assert(runs == 1 && t.widget_ && t.action_tab_id_ == 99 && t.dismiss_timer_.ms == kZanToastActionDurationMs);

    // 2c. Click tab 42, then plain toast arrives before Drain -> plain toast stays alive!
    t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[]() {{}}}});
    t.Click();
    t.Show(&anchor, "Copied current URL!", std::nullopt, 0);
    q.Drain();
    assert(t.widget_ && t.message_ == "Copied current URL!" && t.dismiss_timer_.ms == kZanToastDurationMs);

    // 2d. Re-entrant Show() inside action callback is NOT dismissed by the draining click task!
    t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[&]() {{
      t.Show(&anchor, "Re-entrant notice", std::nullopt, 0);
    }}}});
    t.Click();
    q.Drain();
    assert(t.widget_ && t.message_ == "Re-entrant notice");
  }}

  // --- P2 #3: DismissActionToast + ActivateTabById Space visibility sync ---
  {{
    ZanToastWidget t;
    t.Show(&anchor, "Copied current URL!", std::nullopt, 0);
    assert(!t.align_left_);  // default follows IsRTL() (false in LTR)
    t.Show(&anchor, "Copied current URL!", std::nullopt, 0, "", std::nullopt, {{}}, false, true);
    assert(t.align_left_);   // explicit align_left overrides default (right-side sidebar)
    t.Show(&anchor, "Copied current URL!", std::nullopt, 0);
    assert(!t.align_left_);
    t.DismissActionToast();
    assert(t.widget_ && t.message_ == "Copied current URL!");

    t.Show(&anchor, "New background tab opened!", std::nullopt, 0, "switch_tab", 42, {{[]() {{}}}});
    t.DismissActionToast();
    assert(!t.widget_);

    ZanInvarSidebar sb;
    sb.tab_placements_by_profile_["p1"][42] = {{"work", ""}};
    sb.ActivateTabById(42);
    assert(sb.browser.model.active == 1 && sb.browser.model.activations == 1);
    assert(sb.active_space_id_ == "work" && g_saved_window_space == "work");
    assert(sb.push_snapshots == 1);
  }}

  std::cout << "TOAST_ACTION_P2_PASS\\n";
  return 0;
}}
"""


def main() -> int:
    verify_source_invariants()
    sanitize = "--no-sanitize" not in sys.argv[1:]
    for mac in (False, True):
        out = compile_and_run(
            make_harness(mac),
            "toast_action_p2",
            prefix="zan_toast_p2_",
            sanitize=sanitize,
            capture_output=True,
        )
        assert "TOAST_ACTION_P2_PASS" in out, out
        print(out.strip(), "mac" if mac else "win", "asan" if sanitize else "no-asan")
    return 0


if __name__ == "__main__":
    sys.exit(main())
