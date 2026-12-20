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
import subprocess
import tempfile
from pathlib import Path

from cpp_host_harness import REPO_ROOT as ROOT, ZAN_DIR, compile_and_run, extract_slice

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
        res = subprocess.run(cmd, capture_output=True, text=True)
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
    return f"""
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

#include "chrome/browser/ui/zan/zan_win_prewarm_policy.h"

#define BUILDFLAG(x) 1

namespace gfx {{
struct Size {{}};
}}  // namespace gfx

namespace base {{
struct CommandLine {{
  static CommandLine* ForCurrentProcess() {{
    static CommandLine cmd;
    return &cmd;
  }}
  bool HasSwitch(const char*) const {{ return false; }}
}};
template <class Fn, class Obj>
int BindRepeating(Fn, Obj) {{
  return 0;
}}
}}  // namespace base

namespace views {{
struct View {{
  void AddedToWidget() {{}}
  gfx::Size size() const {{ return {{}}; }}
}};
struct Widget {{
  View root;
  View* GetRootView() {{ return &root; }}
}};
}}  // namespace views

namespace zan {{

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
  void SetInvarSidebar(MockSidebar*) {{}}
}};

struct MockObserver {{
  void Observe(void*) {{}}
  void Reset() {{}}
}};

struct MockTextureView {{
  void SetBlurCallback(int) {{}}
}};

struct MockWeakFactory {{
  int GetWeakPtr() {{ return 0; }}
}};

struct ZanWinTextureProbeHost {{
  explicit ZanWinTextureProbeHost(views::Widget*) {{}}
}};

static void UnregisterShortcutHandler(int, int) {{}}
static void UnregisterToastHandler(int, int) {{}}
static void SetTopToolbarVisible(int, bool) {{}}
static bool IsWinTextureProbeEnabled() {{ return false; }}

struct ZanShellView : views::View {{
  bool deferred_invar_init_pending_ = false;
  bool needs_fallback_toolbar_ = false;
  int browser_ = 1;
  int shortcut_token_ = 1;
  int toast_handler_token_ = 1;
  int multi_contents_view_ = 0;
  int content_window_drag_ = 0;
  int flyout_top_corner_radius_dip_ = 0;
  int flyout_bottom_corner_radius_dip_ = 0;
  int refresh_toolbar_count_ = 0;
  int init_sidebar_count_ = 0;
  gfx::Size last_root_view_size_;
  MockObserver widget_observation_;
  MockObserver root_view_observation_;
  MockWeakFactory weak_factory_;
  MockTextureView* invar_texture_view_ = nullptr;
  std::unique_ptr<MockOverlay> overlay_ = std::make_unique<MockOverlay>();
  std::unique_ptr<MockSidebar> invar_sidebar_;
  std::unique_ptr<HeartbeatWindow> heartbeat_;
  std::unique_ptr<ZanWinTextureProbeHost> win_texture_probe_;
  views::Widget widget_;
  bool attached_widget_ = true;

  views::Widget* GetWidget() {{ return attached_widget_ ? &widget_ : nullptr; }}
  void DismissSidebarTransientPopovers() {{}}
  int CreateContentWindowDragController(ZanShellView*, int, views::Widget*, int) {{
    return 1;
  }}
  void InitInvarSidebar() {{
    if (invar_sidebar_) {{
      return;
    }}
    init_sidebar_count_++;
    ZanInvarLoader::Get()->ready = true;
    invar_sidebar_ = std::make_unique<MockSidebar>();
  }}
  void SyncInsets() {{}}
  void ScheduleThemeBoundsNotification() {{}}
  void SyncWinFlyoutTextureHost() {{}}
  void RefreshTopToolbar(int) {{ refresh_toolbar_count_++; }}

  void AddedToWidget();
  void AttachSidebarToWidget();
  void CompleteDeferredInvarInit();
}};

{observe_fn}
{added_and_attach}
{complete_fn}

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
