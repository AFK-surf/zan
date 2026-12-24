#!/usr/bin/env python3
"""Offline C++20 (ASan+UBSan, -Wunsafe-buffer-usage) regression test for
Windows Invar background prewarm wiring and deferred first-window lifecycle.

Verifies:
  1. 0001-startup-and-crash.patch invokes zan::MaybeStartWinInvarPrewarm()
     inside PostEarlyInitialization() (after AcquireProcessSingleton) and
     zan::ShutdownWinInvarPrewarm() inside ProcessExiting() before ExitProcess.
  2. zan_invar_loader.cc calls zan::ShouldStartWinInvarPrewarm() as the single
     source of truth and filters --pack-extension / --silent-launch /
     --no-startup-window.
  3. zan_shell_view.cc applies persisted initial window preferences before the
     first layout when deferring sidebar init.
  4. Extracts verbatim HeartbeatWindow::Observe, ZanShellView::AddedToWidget,
     ZanShellView::AttachSidebarToWidget, and CompleteDeferredInvarInit and
     exercises sync, deferred, early-close, multi-window, and early-shortcut
     flush paths to prove HeartbeatWindow::Observe is registered in all live
     windows without double-init.
"""

import os
import tempfile
from pathlib import Path

from cpp_host_harness import REPO_ROOT as ROOT, ZAN_DIR, compile_and_run, extract_slice, run_capture

PATCH_0001 = (ROOT / "engine/patches/0001-startup-and-crash.patch").read_text(
    encoding="utf-8"
)
LOADER_CC = (ZAN_DIR / "zan_invar_loader.cc").read_text(encoding="utf-8")
HEARTBEAT_CC = (ZAN_DIR / "zan_heartbeat.cc").read_text(encoding="utf-8")
SHELL_VIEW_CC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")


def check_patch_and_loader_wiring() -> None:
    post_early = extract_slice(
        PATCH_0001,
        "ChromeMainDelegate::PostEarlyInitialization(",
        "ChromeMainDelegate::BasicStartupComplete()",
    )
    assert "+  zan::MaybeStartWinInvarPrewarm();" in post_early
    assert "base::win::AllowDarkModeForApp(true);" in post_early
    assert post_early.index("base::win::AllowDarkModeForApp(true);") < post_early.index(
        "+  zan::MaybeStartWinInvarPrewarm();"
    )

    exiting = extract_slice(
        PATCH_0001,
        "ChromeMainDelegate::ProcessExiting(",
        "diff --git a/chrome/browser/prefs/BUILD.gn",
    )
    assert "+    zan::ShutdownWinInvarPrewarm();" in exiting
    assert exiting.index("+    zan::ShutdownWinInvarPrewarm();") < exiting.index(
        "browser_shutdown::OnShutdownStarting("
    )

    basic = extract_slice(
        PATCH_0001,
        "ChromeMainDelegate::BasicStartupComplete()",
        "ChromeMainDelegate::ProcessExiting(",
    )
    assert "MaybeStartWinInvarPrewarm" not in basic
    assert "CreateNonJoinable" not in basic

    assert "ShouldStartWinInvarPrewarm(flags)" in LOADER_CC
    for sw in ('"pack-extension"', '"silent-launch"', '"no-startup-window"'):
        assert sw in LOADER_CC, f"missing switch filter {sw} in zan_invar_loader.cc"
    assert "CreateThread(" not in LOADER_CC, "must use base::PlatformThread::Create, not ::CreateThread"
    assert "base::PlatformThread::Create(" in LOADER_CC
    assert "base::PlatformThread::Join(" in LOADER_CC

    start_fn = extract_slice(
        LOADER_CC,
        "void ZanInvarLoader::StartWinPrewarmIfEligible() {",
        "void ZanInvarLoader::RunWinPrewarmWorker(",
    )
    assert "GetInvarLibraryPath()" in start_fn, "lib_path must be resolved on main thread"

    worker_fn = extract_slice(
        LOADER_CC,
        "void ZanInvarLoader::RunWinPrewarmWorker(",
        "void ZanInvarLoader::ShutdownWinPrewarm()",
    )
    assert "GetInvarLibraryPath(" not in worker_fn, "worker must not read CommandLine via GetInvarLibraryPath()"
    assert "CommandLine" not in worker_fn, "worker must not touch global CommandLine"

    ctor = extract_slice(
        SHELL_VIEW_CC,
        "ZanShellView::ZanShellView(",
        "void ZanShellView::InitInvarSidebar()",
    )
    assert "ZanInvarSidebar::ApplyInitialWindowPreferences(browser_);" in ctor


def check_loader_header_and_delegate_syntax() -> None:
    """Compile real zan_invar_loader.h + verbatim WinPrewarmThreadDelegate under
    clang++ -std=c++20 -fsyntax-only to catch private-member access or missing
    header bugs before Windows Chromium compilation."""
    delegate_cls = extract_slice(
        LOADER_CC,
        "class ZanInvarLoader::WinPrewarmThreadDelegate final\n",
        "#endif\n\nZanInvarLoader::ZanInvarLoader()",
    )
    shutdown_fn = extract_slice(
        LOADER_CC,
        "void ZanInvarLoader::ShutdownWinPrewarm() {\n",
        "bool ZanInvarLoader::ShouldDeferStartupInit()",
    )
    with tempfile.TemporaryDirectory(prefix="zan-loader-syntax-") as tmp:
        td = Path(tmp)
        stub_headers = {
            "build/build_config.h": (
                "#define BUILDFLAG_INTERNAL_IS_WIN() (1)\n"
                "#define BUILDFLAG_INTERNAL_IS_MAC() (0)\n"
                "#define BUILDFLAG(x) BUILDFLAG_INTERNAL_##x()\n"
            ),
            "base/functional/callback.h": (
                "namespace base {\n"
                "struct OnceClosure { explicit operator bool() const { return false; } };\n"
                "struct RepeatingClosure { explicit operator bool() const { return false; } void Reset() {} void Run() const {} };\n"
                "}  // namespace base\n"
            ),
            "base/memory/raw_ptr_exclusion.h": "#define RAW_PTR_EXCLUSION\n",
            "base/no_destructor.h": "namespace base { template <class T> class NoDestructor {}; }\n",
            "base/synchronization/lock.h": (
                "namespace base {\n"
                "class Lock {};\n"
                "class AutoLock { public: explicit AutoLock(Lock&) {} };\n"
                "}  // namespace base\n"
            ),
            "base/files/file_path.h": (
                "#include <string>\n"
                "namespace base {\n"
                "class FilePath {\n"
                " public:\n"
                "  bool empty() const { return v_.empty(); }\n"
                "  const std::wstring& value() const { return v_; }\n"
                " private:\n"
                "  std::wstring v_;\n"
                "};\n"
                "}  // namespace base\n"
            ),
            "base/threading/platform_thread.h": (
                "#include <cstddef>\n"
                "#include <string>\n"
                "namespace base {\n"
                "class PlatformThreadHandle {\n"
                " public:\n"
                "  constexpr PlatformThreadHandle() = default;\n"
                "  bool is_null() const { return h_ == 0; }\n"
                " private:\n"
                "  int h_ = 0;\n"
                "};\n"
                "class PlatformThread {\n"
                " public:\n"
                "  class Delegate {\n"
                "   public:\n"
                "    virtual void ThreadMain() = 0;\n"
                "   protected:\n"
                "    virtual ~Delegate() = default;\n"
                "  };\n"
                "  static bool Create(size_t, Delegate*, PlatformThreadHandle*) { return true; }\n"
                "  static void Join(PlatformThreadHandle) {}\n"
                "  static void SetName(const std::string&) {}\n"
                "};\n"
                "}  // namespace base\n"
            ),
        }
        for rel, content in stub_headers.items():
            p = td / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")

        probe_cc = td / "loader_delegate_probe.cc"
        probe_cc.write_text(
            '#include <utility>\n'
            '#include "chrome/browser/ui/zan/zan_invar_loader.h"\n'
            "namespace zan {\n"
            f"{delegate_cls}\n"
            "ZanInvarLoader::ZanInvarLoader() = default;\n"
            "ZanInvarLoader::~ZanInvarLoader() = default;\n"
            "void ZanInvarLoader::RunWinPrewarmWorker(const base::FilePath&) {}\n"
            f"{shutdown_fn}\n"
            "}  // namespace zan\n",
            encoding="utf-8",
        )
        cxx = os.environ.get("CXX", "clang++")
        cmd = [
            cxx,
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsyntax-only",
            f"-I{td}",
            f"-I{ROOT / 'engine' / 'overlay'}",
            str(probe_cc),
        ]
        res = run_capture(cmd, merge_stderr=False, prefix="zan_prewarm_syntax_")
        assert res.returncode == 0, (
            f"loader syntax check failed:\n{res.stdout}\n{res.stderr}"
        )


def build_cpp_source() -> str:
    observe_fn = extract_slice(
        HEARTBEAT_CC,
        "std::unique_ptr<HeartbeatWindow> HeartbeatWindow::Observe(\n",
        "HeartbeatWindow::HeartbeatWindow(",
    )
    added_and_attach = extract_slice(
        SHELL_VIEW_CC,
        "void ZanShellView::AddedToWidget() {\n",
        "void ZanShellView::RemovedFromWidget()",
    )
    complete_fn = extract_slice(
        SHELL_VIEW_CC,
        "void ZanShellView::CompleteDeferredInvarInit() {\n",
        "#endif\n\nZanShellView::~ZanShellView()",
    )
    platform_onboarding_helper = extract_slice(
        SHELL_VIEW_CC,
        "#if BUILDFLAG(IS_WIN)\n// Fail-open bound on pre-hiding",
        "}  // namespace\n",
    )
    welcome_and_activate = extract_slice(
        SHELL_VIEW_CC,
        "views::Widget* ZanShellView::PreWelcomeTargetWidget() {\n",
        "void ZanShellView::ResetSidebarObservation()",
    )
    removed_from_widget = extract_slice(
        SHELL_VIEW_CC,
        "void ZanShellView::RemovedFromWidget() {\n",
        "#if BUILDFLAG(IS_MAC)\n  // Restoring a live titlebar",
    )
    assert "ClearPreWelcomeUnseen();" in removed_from_widget, (
        "ZanShellView::RemovedFromWidget() must call ClearPreWelcomeUnseen()"
    )
    return f"""
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_onboarding_policy.h"
#include "chrome/browser/ui/zan/zan_win_prewarm_policy.h"

#define BUILDFLAG_INTERNAL_IS_WIN() (1)
#define BUILDFLAG_INTERNAL_IS_MAC() (0)
#define BUILDFLAG_INTERNAL_IS_ANDROID() (0)
#define BUILDFLAG_INTERNAL_IS_CHROMEOS() (0)
#define BUILDFLAG(x) BUILDFLAG_INTERNAL_##x()
#define FROM_HERE 0

namespace switches {{
inline constexpr char kNoFirstRun[] = "no-first-run";
inline constexpr char kForceFirstRun[] = "force-first-run";
}}  // namespace switches

namespace gfx {{
struct Size {{}};
}}  // namespace gfx

struct PrefService {{
  bool has_onboarding_pref = true;
  bool onboarding_seen = false;
  int set_seen_calls = 0;
  bool FindPreference(const char* name) const {{
    return has_onboarding_pref && std::string(name) == zan::kOnboardingSeenPref;
  }}
  bool GetBoolean(const char*) const {{ return onboarding_seen; }}
  void SetBoolean(const char*, bool v) {{
    onboarding_seen = v;
    ++set_seen_calls;
  }}
}};

struct BrowserProcess {{
  PrefService prefs;
  PrefService* local_state() {{ return &prefs; }}
}};
static BrowserProcess* g_browser_process = nullptr;

namespace base {{
struct CommandLine {{
  bool no_first_run = false;
  bool no_onboarding = false;
  bool force_first_run = false;
  bool win_onboarding = false;
  static CommandLine* ForCurrentProcess() {{
    static CommandLine cmd;
    return &cmd;
  }}
  bool HasSwitch(const char* sw) const {{
    if (std::string(sw) == switches::kNoFirstRun) return no_first_run;
    if (std::string(sw) == zan::kNoOnboardingSwitch) return no_onboarding;
    if (std::string(sw) == switches::kForceFirstRun) return force_first_run;
    if (std::string(sw) == zan::kWinOnboardingSwitch) return win_onboarding;
    return false;
  }}
}};
template <class Fn, class Obj>
int BindRepeating(Fn, Obj) {{
  return 0;
}}
template <class Fn, class Obj, class Arg>
std::function<void()> BindOnce(Fn fn, Obj obj, Arg arg) {{
  return [fn, obj, arg]() {{
    if (obj) (obj->*fn)(arg);
  }};
}}
struct TimeDelta {{
  int seconds = 0;
}};
inline constexpr TimeDelta Seconds(int s) {{ return TimeDelta{{s}}; }}

class OneShotTimer {{
 public:
  int start_calls = 0;
  int stop_calls = 0;
  template <class T>
  void Start(int, TimeDelta, T* obj, void (T::*fn)()) {{
    ++start_calls;
    running_ = true;
    cb_ = [obj, fn]() {{ (obj->*fn)(); }};
  }}
  void Stop() {{
    ++stop_calls;
    running_ = false;
    cb_ = nullptr;
  }}
  bool IsRunning() const {{ return running_; }}
  void FireNow() {{
    if (!running_) return;
    auto fn = std::move(cb_);
    running_ = false;
    cb_ = nullptr;
    if (fn) fn();
  }}
 private:
  bool running_ = false;
  std::function<void()> cb_;
}};

struct SequencedTaskRunner {{
  std::vector<std::function<void()>> queue;
  static SequencedTaskRunner* GetCurrentDefault() {{
    static SequencedTaskRunner runner;
    return &runner;
  }}
  void PostTask(int, std::function<void()> cb) {{ queue.push_back(std::move(cb)); }}
  void RunAll() {{
    auto tasks = std::move(queue);
    queue.clear();
    for (auto& task : tasks) task();
  }}
}};
}}  // namespace base

namespace views {{
struct View {{
  void AddedToWidget() {{}}
  gfx::Size size() const {{ return {{}}; }}
}};
struct Widget {{
  View root;
  bool fullscreen = false;
  bool visible = false;
  Widget* top_level = nullptr;
  View* GetRootView() {{ return &root; }}
  bool IsFullscreen() const {{ return fullscreen; }}
  bool IsVisible() const {{ return visible; }}
  Widget* GetTopLevelWidget() {{ return top_level ? top_level : this; }}
}};
}}  // namespace views

namespace zan {{

static bool g_browser_unseen = false;
static int g_unseen_true_calls = 0;
static int g_unseen_false_calls = 0;
static views::Widget* g_last_unseen_true_widget = nullptr;
static views::Widget* g_last_unseen_false_widget = nullptr;
static void SetWindowUnseenPlatform(views::Widget* w, bool unseen) {{
  g_browser_unseen = unseen;
  if (unseen) {{
    ++g_unseen_true_calls;
    g_last_unseen_true_widget = w;
  }} else {{
    ++g_unseen_false_calls;
    g_last_unseen_false_widget = w;
  }}
}}

struct ZanInvarLoader {{
  bool ready = false;
  bool heartbeat() const {{ return ready; }}
  bool child_event() const {{ return ready; }}
  static ZanInvarLoader* Get() {{
    static ZanInvarLoader loader;
    return &loader;
  }}
}};

struct HeartbeatWindow {{
  static std::unique_ptr<HeartbeatWindow> Observe(views::Widget* widget);
  explicit HeartbeatWindow(views::Widget*) {{}}
}};

struct MockSidebar {{
  int attached_count = 0;
  int corner_sync_count = 0;
  int bounds_sync_count = 0;
  bool OnAddedToWidget() {{
    attached_count++;
    return true;
  }}
  void SetFlyoutCornerRadii(int, int) {{ corner_sync_count++; }}
  void OnHostBoundsChanged() {{ bounds_sync_count++; }}
}};

struct MockOverlay {{
  MockSidebar* sidebar = nullptr;
  views::Widget* browser_widget = nullptr;
  bool show_welcome_result = true;
  bool showing = false;
  bool staged = false;
  int show_welcome_calls = 0;
  void SetInvarSidebar(MockSidebar* s) {{ sidebar = s; }}
  bool IsShowing() const {{ return showing; }}
  bool IsStaged() const {{ return staged; }}
  bool ShowWelcome() {{
    ++show_welcome_calls;
    if (!sidebar) return false;
    if (!show_welcome_result) {{
      staged = false;
      return false;
    }}
    showing = true;
    // Mirror ZanOverlayWidget::ShowWelcome(): fullscreen browser does not stage.
    staged = !(browser_widget && browser_widget->IsFullscreen());
    return true;
  }}
}};

struct MockProfile {{
  bool otr = false;
  bool IsOffTheRecord() const {{ return otr; }}
}};

struct MockBrowser {{
  MockProfile profile;
  MockProfile* GetProfile() {{ return &profile; }}
}};

struct MockContentWindowDrag {{
  void ResetDragState() {{}}
}};

struct MockObserver {{
  void Observe(void*) {{}}
  void Reset() {{}}
}};

struct MockTextureView {{
  void SetBlurCallback(int) {{}}
}};

struct ZanShellView;
struct MockWeakFactory {{
  ZanShellView* owner = nullptr;
  ZanShellView* GetWeakPtr() {{ return owner; }}
}};

struct ZanWinTextureProbeHost {{
  explicit ZanWinTextureProbeHost(views::Widget*) {{}}
}};

static void UnregisterShortcutHandler(MockBrowser*, int) {{}}
static void UnregisterToastHandler(MockBrowser*, int) {{}}
static void SetTopToolbarVisible(MockBrowser*, bool) {{}}
static bool IsWinTextureProbeEnabled() {{ return false; }}

struct ZanShellView : views::View {{
  bool deferred_invar_init_pending_ = false;
  bool pending_auto_welcome_ = false;
  bool welcome_considered_ = false;
  bool pre_welcome_unseen_ = false;
  base::OneShotTimer pre_welcome_unseen_timer_;
  inline static bool auto_welcome_shown_ = false;
  bool needs_fallback_toolbar_ = false;
  MockBrowser browser_obj_;
  MockBrowser* browser_ = &browser_obj_;
  int shortcut_token_ = 1;
  int toast_handler_token_ = 1;
  int multi_contents_view_ = 0;
  std::unique_ptr<MockContentWindowDrag> content_window_drag_;
  int flyout_top_corner_radius_dip_ = 0;
  int flyout_bottom_corner_radius_dip_ = 0;
  int refresh_toolbar_count_ = 0;
  int init_sidebar_count_ = 0;
  gfx::Size last_root_view_size_;
  MockObserver widget_observation_;
  MockObserver root_view_observation_;
  MockWeakFactory weak_factory_{{this}};
  MockTextureView* invar_texture_view_ = nullptr;
  std::unique_ptr<MockOverlay> overlay_ = std::make_unique<MockOverlay>();
  struct MruSwitcherStub {{ void SetInvarSidebar(MockSidebar*) {{}} }} *mru_switcher_ = nullptr;
  std::unique_ptr<MockSidebar> invar_sidebar_;
  std::unique_ptr<HeartbeatWindow> heartbeat_;
  std::unique_ptr<ZanWinTextureProbeHost> win_texture_probe_;
  views::Widget widget_;
  bool attached_widget_ = true;

  views::Widget* GetWidget() {{ return attached_widget_ ? &widget_ : nullptr; }}
  void DismissSidebarInlinePopovers() {{}}
  void DismissSidebarTransientPopovers() {{}}
  void DismissSidebarTransientPopoversInternal(bool) {{}}
  std::unique_ptr<MockContentWindowDrag> CreateContentWindowDragController(
      ZanShellView*, MockBrowser*, views::Widget*, int) {{
    return std::make_unique<MockContentWindowDrag>();
  }}
  void InitInvarSidebar() {{
    if (invar_sidebar_) {{
      return;
    }}
    init_sidebar_count_++;
    ZanInvarLoader::Get()->ready = true;
    invar_sidebar_ = std::make_unique<MockSidebar>();
    if (overlay_) {{
      overlay_->SetInvarSidebar(invar_sidebar_.get());
    }}
  }}
  void SyncInsets() {{}}
  void ScheduleThemeBoundsNotification() {{}}
  void SyncWinFlyoutTextureHost() {{}}
  void RefreshTopToolbar(MockBrowser*) {{ refresh_toolbar_count_++; }}

  views::Widget* PreWelcomeTargetWidget();
  void AddedToWidget();
  void AttachSidebarToWidget();
  void CompleteDeferredInvarInit();
  bool ShouldAutoShowOnboardingNow() const;
  void ClearPreWelcomeUnseen();
  void ShowWelcome(bool mark_seen = false);
  void OnWidgetActivationChanged(views::Widget* widget, bool active);
}};

{platform_onboarding_helper}
{observe_fn}
{added_and_attach}
{complete_fn}
{welcome_and_activate}

}}  // namespace zan

int main() {{
  using namespace zan;

  // 1. Sync first window (prewarm already ready -> InitInvarSidebar before AddedToWidget).
  {{
    ZanInvarLoader::Get()->ready = false;
    ZanShellView v;
    v.deferred_invar_init_pending_ =
        DecideWinDeferredSidebarInit(false, true, true, kWinWarmStatusReady) ==
        WinDeferredInitDecision::kDeferUntilPrewarmReady;
    assert(!v.deferred_invar_init_pending_);
    v.InitInvarSidebar();
    v.AddedToWidget();
    assert(v.invar_sidebar_ != nullptr);
    assert(v.invar_sidebar_->attached_count == 1);
    assert(v.heartbeat_ != nullptr);
  }}

  // 2. Deferred first window (LoadLibraryW or Running -> AddedToWidget before prewarm finishes).
  for (bool has_status : {{false, true}}) {{
    ZanInvarLoader::Get()->ready = false;
    ZanShellView v;
    v.deferred_invar_init_pending_ =
        DecideWinDeferredSidebarInit(false, true, has_status, kWinWarmStatusRunning) ==
        WinDeferredInitDecision::kDeferUntilPrewarmReady;
    assert(v.deferred_invar_init_pending_);
    v.AddedToWidget();
    assert(v.invar_sidebar_ == nullptr);
    assert(v.heartbeat_ == nullptr);
    v.CompleteDeferredInvarInit();
    assert(v.invar_sidebar_ != nullptr);
    assert(v.invar_sidebar_->attached_count == 1);
    assert(v.heartbeat_ != nullptr);
    assert(v.refresh_toolbar_count_ == 1);
  }}

  // 3. Deferred first window closed/detached before prewarm callback fires.
  {{
    ZanInvarLoader::Get()->ready = false;
    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.AddedToWidget();
    v.attached_widget_ = false;
    v.CompleteDeferredInvarInit();
    assert(v.invar_sidebar_ != nullptr);
    assert(v.invar_sidebar_->attached_count == 0);
    assert(v.heartbeat_ == nullptr);
  }}

  // 4. Multi-window deferred startup: both windows attach and observe heartbeat.
  {{
    ZanInvarLoader::Get()->ready = false;
    ZanShellView v1;
    ZanShellView v2;
    v1.deferred_invar_init_pending_ = true;
    v2.deferred_invar_init_pending_ = true;
    v1.AddedToWidget();
    v2.AddedToWidget();
    assert(v1.heartbeat_ == nullptr && v2.heartbeat_ == nullptr);
    v1.CompleteDeferredInvarInit();
    v2.CompleteDeferredInvarInit();
    assert(v1.invar_sidebar_ != nullptr && v1.invar_sidebar_->attached_count == 1);
    assert(v2.invar_sidebar_ != nullptr && v2.invar_sidebar_->attached_count == 1);
    assert(v1.heartbeat_ != nullptr && v2.heartbeat_ != nullptr);
  }}

  // 5. Early shortcut/overlay flush before prewarm callback fires, then late callback no-ops.
  {{
    ZanInvarLoader::Get()->ready = false;
    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.AddedToWidget();
    v.CompleteDeferredInvarInit();  // Early shortcut flush
    v.CompleteDeferredInvarInit();  // Late prewarm completion callback
    assert(v.init_sidebar_count_ == 1);
    assert(v.invar_sidebar_->attached_count == 1);
    assert(v.heartbeat_ != nullptr);
    assert(v.refresh_toolbar_count_ == 1);
  }}

  // 6. Windows deferred prewarm + official launcher `--no-first-run` with
  //    `--zan-win-onboarding` (without `--zan-no-onboarding`): activation
  //    before CompleteDeferredInvarInit() must NOT prematurely lock
  //    auto_welcome_shown_; CompleteDeferredInvarInit() posts ShowWelcome
  //    asynchronously (never synchronously) once overlay_ + invar_sidebar_ are
  //    ready, then pops welcome and writes seen pref.
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::CommandLine::ForCurrentProcess()->no_first_run = true;
    base::CommandLine::ForCurrentProcess()->no_onboarding = false;
    base::CommandLine::ForCurrentProcess()->force_first_run = false;
    base::CommandLine::ForCurrentProcess()->win_onboarding = true;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    ZanInvarLoader::Get()->ready = false;

    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.AddedToWidget();
    v.OnWidgetActivationChanged(&v.widget_, /*active=*/true);
    assert(v.pending_auto_welcome_);
    assert(!ZanShellView::auto_welcome_shown_);
    assert(!bp.prefs.onboarding_seen);
    assert(v.overlay_->show_welcome_calls == 0);

    v.CompleteDeferredInvarInit();
    assert(!v.pending_auto_welcome_);
    // Must be posted asynchronously so synchronous callers cannot hit UAF.
    assert(v.overlay_->show_welcome_calls == 0);
    assert(base::SequencedTaskRunner::GetCurrentDefault()->queue.size() == 1);
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(v.overlay_->show_welcome_calls == 1);
    assert(ZanShellView::auto_welcome_shown_);
    assert(bp.prefs.onboarding_seen);
    assert(bp.prefs.set_seen_calls == 1);
    g_browser_process = nullptr;
  }}

  // 7. If overlay_->ShowWelcome() returns false, auto_welcome_shown_ and
  //    onboarding_seen remain false (not prematurely locked).
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    ZanInvarLoader::Get()->ready = false;

    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.overlay_->show_welcome_result = false;
    v.AddedToWidget();
    v.OnWidgetActivationChanged(&v.widget_, /*active=*/true);
    v.CompleteDeferredInvarInit();
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(v.overlay_->show_welcome_calls == 1);
    assert(!ZanShellView::auto_welcome_shown_);
    assert(!bp.prefs.onboarding_seen);
    g_browser_process = nullptr;
  }}

  // 8. OTR, --zan-no-onboarding, and already-seen skip deferred auto-welcome
  //    without locking auto_welcome_shown_ or writing onboarding_seen.
  for (int mode = 0; mode < 3; ++mode) {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    base::CommandLine::ForCurrentProcess()->no_first_run = true;
    base::CommandLine::ForCurrentProcess()->no_onboarding = (mode == 1);
    base::CommandLine::ForCurrentProcess()->force_first_run = false;
    bp.prefs.onboarding_seen = (mode == 2);

    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.browser_obj_.profile.otr = (mode == 0);
    v.AddedToWidget();
    v.OnWidgetActivationChanged(&v.widget_, /*active=*/true);
    assert(!v.pending_auto_welcome_);
    v.CompleteDeferredInvarInit();
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(v.overlay_->show_welcome_calls == 0);
    assert(!ZanShellView::auto_welcome_shown_);
    if (mode != 2) {{
      assert(!bp.prefs.onboarding_seen);
    }}
    base::CommandLine::ForCurrentProcess()->no_first_run = false;
    base::CommandLine::ForCurrentProcess()->no_onboarding = false;
    g_browser_process = nullptr;
  }}

  // 9. Deferred window closed before CompleteDeferredInvarInit() does not show
  //    welcome or lock auto_welcome_shown_.
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.AddedToWidget();
    v.OnWidgetActivationChanged(&v.widget_, /*active=*/true);
    assert(v.pending_auto_welcome_);
    v.attached_widget_ = false;
    v.CompleteDeferredInvarInit();
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(!v.pending_auto_welcome_);
    assert(v.overlay_->show_welcome_calls == 0);
    assert(!ZanShellView::auto_welcome_shown_);
    assert(!bp.prefs.onboarding_seen);
    g_browser_process = nullptr;
  }}

  // 10. Command/shortcut forcing CompleteDeferredInvarInit() early and opening
  //     another overlay before the posted ShowWelcome runs: posted auto-welcome
  //     yields instead of clobbering the active overlay or locking seen.
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.AddedToWidget();
    v.OnWidgetActivationChanged(&v.widget_, /*active=*/true);
    v.CompleteDeferredInvarInit();
    assert(v.overlay_->show_welcome_calls == 0);
    // Caller synchronously opens e.g. Cmd+L / Settings overlay right after:
    v.overlay_->showing = true;
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(v.overlay_->show_welcome_calls == 0);
    assert(!ZanShellView::auto_welcome_shown_);
    assert(!bp.prefs.onboarding_seen);
    g_browser_process = nullptr;
  }}

  // 11. Two windows activate sequentially: first window's ShowWelcome fails
  //     without locking auto_welcome_shown_; second window succeeds and writes
  //     onboarding_seen.
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;

    ZanShellView w1;
    w1.InitInvarSidebar();
    w1.AddedToWidget();
    w1.overlay_->show_welcome_result = false;
    w1.OnWidgetActivationChanged(&w1.widget_, /*active=*/true);
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(w1.overlay_->show_welcome_calls == 1);
    assert(!ZanShellView::auto_welcome_shown_);
    assert(!bp.prefs.onboarding_seen);

    ZanShellView w2;
    w2.InitInvarSidebar();
    w2.AddedToWidget();
    w2.OnWidgetActivationChanged(&w2.widget_, /*active=*/true);
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(w2.overlay_->show_welcome_calls == 1);
    assert(ZanShellView::auto_welcome_shown_);
    assert(bp.prefs.onboarding_seen);
    assert(bp.prefs.set_seen_calls == 1);
    g_browser_process = nullptr;
  }}

  // 12. Windows without `--zan-win-onboarding`: enabled by default; browser is
  //     pre-hidden on AddedToWidget() before initial show, hands off unseen
  //     ownership on ShowWelcome() success, and restores visibility if
  //     ShowWelcome() fails or if `--zan-no-onboarding` is set.
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::CommandLine::ForCurrentProcess()->no_first_run = true;
    base::CommandLine::ForCurrentProcess()->no_onboarding = false;
    base::CommandLine::ForCurrentProcess()->force_first_run = false;
    base::CommandLine::ForCurrentProcess()->win_onboarding = false;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    ZanInvarLoader::Get()->ready = false;
    g_browser_unseen = false;
    g_unseen_true_calls = 0;
    g_unseen_false_calls = 0;

    ZanShellView v;
    v.deferred_invar_init_pending_ = true;
    v.AddedToWidget();
    // Browser window must be hidden before its initial show.
    assert(v.pre_welcome_unseen_);
    assert(g_browser_unseen);
    assert(g_unseen_true_calls == 1);
    v.OnWidgetActivationChanged(&v.widget_, /*active=*/true);
    assert(v.pending_auto_welcome_);
    v.CompleteDeferredInvarInit();
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(v.overlay_->show_welcome_calls == 1);
    assert(!v.pre_welcome_unseen_);
    assert(ZanShellView::auto_welcome_shown_);
    assert(bp.prefs.onboarding_seen);
    assert(g_unseen_false_calls == 0);  // owned by ZanOverlayWidget::EndStage()

    // Failure to open ShowWelcome restores browser visibility immediately.
    ZanShellView::auto_welcome_shown_ = false;
    bp.prefs.onboarding_seen = false;
    g_browser_unseen = false;
    g_unseen_true_calls = 0;
    g_unseen_false_calls = 0;
    ZanShellView v_fail;
    v_fail.deferred_invar_init_pending_ = true;
    v_fail.overlay_->show_welcome_result = false;
    v_fail.AddedToWidget();
    assert(v_fail.pre_welcome_unseen_ && g_browser_unseen);
    v_fail.OnWidgetActivationChanged(&v_fail.widget_, /*active=*/true);
    v_fail.CompleteDeferredInvarInit();
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(!v_fail.pre_welcome_unseen_);
    assert(!g_browser_unseen);
    assert(g_unseen_false_calls == 1);

    // Explicit `--zan-no-onboarding` skips pre-hide and welcome.
    base::CommandLine::ForCurrentProcess()->no_onboarding = true;
    g_browser_unseen = false;
    g_unseen_true_calls = 0;
    ZanShellView v_sup;
    v_sup.deferred_invar_init_pending_ = true;
    v_sup.AddedToWidget();
    assert(!v_sup.pre_welcome_unseen_ && !g_browser_unseen && !v_sup.pre_welcome_unseen_timer_.IsRunning());
    v_sup.OnWidgetActivationChanged(&v_sup.widget_, /*active=*/true);
    assert(!v_sup.pending_auto_welcome_);
    base::CommandLine::ForCurrentProcess()->no_onboarding = false;
    base::CommandLine::ForCurrentProcess()->no_first_run = false;
    g_browser_process = nullptr;
  }}

  // 13. P1-1: Fullscreen entered between AddedToWidget() and ShowWelcome()
  //     (e.g. --start-fullscreen / --kiosk): overlay_->ShowWelcome() returns
  //     true without staging (IsStaged() == false), so browser visibility MUST
  //     be restored immediately instead of waiting for a non-existent EndStage().
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::CommandLine::ForCurrentProcess()->no_onboarding = false;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    g_browser_unseen = false;
    g_unseen_true_calls = 0;
    g_unseen_false_calls = 0;

    ZanShellView v;
    v.overlay_->browser_widget = &v.widget_;
    v.deferred_invar_init_pending_ = true;
    v.AddedToWidget();
    assert(v.pre_welcome_unseen_ && g_browser_unseen && v.pre_welcome_unseen_timer_.IsRunning());
    v.widget_.fullscreen = true;  // enters fullscreen after initial Show()
    v.OnWidgetActivationChanged(&v.widget_, /*active=*/true);
    v.CompleteDeferredInvarInit();
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(v.overlay_->show_welcome_calls == 1);
    assert(!v.overlay_->IsStaged());
    assert(!v.pre_welcome_unseen_);
    assert(!v.pre_welcome_unseen_timer_.IsRunning());
    assert(!g_browser_unseen);
    assert(g_unseen_false_calls == 1);
    assert(ZanShellView::auto_welcome_shown_ && bp.prefs.onboarding_seen);
    g_browser_process = nullptr;
  }}

  // 14. P1-2: Fail-open OneShotTimer watchdog restores visibility if activation
  //     never arrives (background/minimized/secondary window) or prewarm stalls;
  //     normal staged hand-off stops the watchdog.
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;
    g_browser_unseen = false;
    g_unseen_true_calls = 0;
    g_unseen_false_calls = 0;

    // 14a: Missed activation -> watchdog restores visibility.
    ZanShellView v_bg;
    v_bg.deferred_invar_init_pending_ = true;
    v_bg.AddedToWidget();
    assert(v_bg.pre_welcome_unseen_ && g_browser_unseen && v_bg.pre_welcome_unseen_timer_.IsRunning());
    v_bg.pre_welcome_unseen_timer_.FireNow();
    assert(!v_bg.pre_welcome_unseen_ && !g_browser_unseen && g_unseen_false_calls == 1);

    // 14b: Normal staged hand-off stops the watchdog timer.
    g_browser_unseen = false;
    g_unseen_false_calls = 0;
    ZanShellView v_ok;
    v_ok.overlay_->browser_widget = &v_ok.widget_;
    v_ok.deferred_invar_init_pending_ = true;
    v_ok.AddedToWidget();
    assert(v_ok.pre_welcome_unseen_timer_.IsRunning());
    v_ok.OnWidgetActivationChanged(&v_ok.widget_, /*active=*/true);
    v_ok.CompleteDeferredInvarInit();
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    assert(v_ok.overlay_->IsStaged());
    assert(!v_ok.pre_welcome_unseen_);
    assert(!v_ok.pre_welcome_unseen_timer_.IsRunning());
    assert(g_unseen_false_calls == 0);
    g_browser_process = nullptr;
  }}

  // 15. P2-1/P2-2/P2-3: Pin every pre-hide guard, GetTopLevelWidget() target
  //     parity, and every ClearPreWelcomeUnseen() failure/early-exit site.
  {{
    BrowserProcess bp;
    g_browser_process = &bp;
    base::SequencedTaskRunner::GetCurrentDefault()->queue.clear();
    ZanShellView::auto_welcome_shown_ = false;

    // 15a: Target widget parity uses GetTopLevelWidget() on both hide & restore.
    views::Widget top_w;
    g_last_unseen_true_widget = nullptr;
    g_last_unseen_false_widget = nullptr;
    ZanShellView v_top;
    v_top.widget_.top_level = &top_w;
    v_top.AddedToWidget();
    assert(v_top.pre_welcome_unseen_ && g_last_unseen_true_widget == &top_w);
    v_top.ClearPreWelcomeUnseen();
    assert(!v_top.pre_welcome_unseen_ && g_last_unseen_false_widget == &top_w);

    // 15b: AddedToWidget() skips pre-hide when already visible, fullscreen, or welcome_considered_.
    for (int guard = 0; guard < 3; ++guard) {{
      g_browser_unseen = false;
      ZanShellView vg;
      if (guard == 0) vg.widget_.visible = true;
      if (guard == 1) vg.widget_.fullscreen = true;
      if (guard == 2) vg.welcome_considered_ = true;
      vg.AddedToWidget();
      assert(!vg.pre_welcome_unseen_ && !g_browser_unseen && !vg.pre_welcome_unseen_timer_.IsRunning());
    }}

    // 15c: CompleteDeferredInvarInit() restores when overlay_ is null, and clears+stops timer when detached.
    {{
      g_browser_unseen = false;
      g_unseen_false_calls = 0;
      ZanShellView v_no_ov;
      v_no_ov.deferred_invar_init_pending_ = true;
      v_no_ov.AddedToWidget();
      v_no_ov.OnWidgetActivationChanged(&v_no_ov.widget_, /*active=*/true);
      v_no_ov.overlay_.reset();
      v_no_ov.CompleteDeferredInvarInit();
      assert(!v_no_ov.pre_welcome_unseen_ && !g_browser_unseen && g_unseen_false_calls == 1);
      assert(!v_no_ov.pre_welcome_unseen_timer_.IsRunning());
    }}
    {{
      ZanShellView v_det;
      v_det.deferred_invar_init_pending_ = true;
      v_det.AddedToWidget();
      v_det.attached_widget_ = false;
      v_det.CompleteDeferredInvarInit();
      assert(!v_det.pre_welcome_unseen_ && !v_det.pre_welcome_unseen_timer_.IsRunning());
    }}

    // 15d: ShowWelcome() restores on null overlay_ / OTR / already-showing overlay.
    for (int mode = 0; mode < 3; ++mode) {{
      g_browser_unseen = false;
      g_unseen_false_calls = 0;
      ZanShellView vs;
      vs.AddedToWidget();
      assert(vs.pre_welcome_unseen_ && g_browser_unseen);
      if (mode == 0) vs.overlay_.reset();
      if (mode == 1) vs.browser_obj_.profile.otr = true;
      if (mode == 2) vs.overlay_->showing = true;
      vs.ShowWelcome(/*mark_seen=*/true);
      assert(!vs.pre_welcome_unseen_ && !g_browser_unseen && g_unseen_false_calls == 1);
      assert(!vs.pre_welcome_unseen_timer_.IsRunning());
    }}

    // 15e: OnWidgetActivationChanged() restores when !overlay_ (sync path)
    //      and when ShouldAutoShowOnboardingNow() turns false (e.g. window 2
    //      activates after window 1 already showed onboarding).
    {{
      g_browser_unseen = false;
      g_unseen_false_calls = 0;
      ZanShellView v_no_ov;
      v_no_ov.AddedToWidget();
      assert(v_no_ov.pre_welcome_unseen_ && g_browser_unseen);
      v_no_ov.overlay_.reset();
      v_no_ov.OnWidgetActivationChanged(&v_no_ov.widget_, /*active=*/true);
      assert(!v_no_ov.pre_welcome_unseen_ && !g_browser_unseen && g_unseen_false_calls == 1);
    }}
    {{
      g_browser_unseen = false;
      g_unseen_false_calls = 0;
      ZanShellView v_w2;
      v_w2.InitInvarSidebar();
      v_w2.AddedToWidget();
      assert(v_w2.pre_welcome_unseen_ && g_browser_unseen);
      ZanShellView::auto_welcome_shown_ = true;  // window 1 already showed welcome
      v_w2.OnWidgetActivationChanged(&v_w2.widget_, /*active=*/true);
      assert(!v_w2.pre_welcome_unseen_ && !g_browser_unseen && g_unseen_false_calls == 1);
      ZanShellView::auto_welcome_shown_ = false;
    }}

    g_browser_process = nullptr;
  }}

  std::cout << "WIN_PREWARM_WIRING_TEST_OK\\n";
  return 0;
}}
"""


def main() -> None:
    check_patch_and_loader_wiring()
    check_loader_header_and_delegate_syntax()
    compile_and_run(
        build_cpp_source(),
        "win_prewarm_wiring_test",
        prefix="zan-win-prewarm-wiring-",
        include_overlay=True,
        unsafe_buffer_usage=True,
    )


if __name__ == "__main__":
    main()
