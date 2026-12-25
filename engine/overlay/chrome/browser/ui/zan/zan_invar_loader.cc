#include "chrome/browser/ui/zan/zan_invar_loader.h"

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "components/crash/core/app/crashpad.h"
#include "base/logging.h"
#include "base/strings/string_util.h"
#include <algorithm>
#include <utility>
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_switches.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/threading/platform_thread.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"
#include "chrome/browser/ui/zan/zan_win_prewarm_policy.h"
#include "content/public/browser/gpu_data_manager.h"
#include "gpu/config/gpu_info.h"
#elif !BUILDFLAG(IS_MAC)
#include <dlfcn.h>
#endif

namespace zan {

#if !BUILDFLAG(IS_MAC)
namespace {

template <typename Fn>
bool ResolveOptionalSymbol(void* lib, const char* name, Fn* out) {
#if BUILDFLAG(IS_WIN)
  void* sym =
      reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name));
#else
  void* sym = dlsym(lib, name);
#endif
  if (!sym) {
    *out = nullptr;
    return false;
  }
  *out = reinterpret_cast<Fn>(sym);
  return true;
}

template <typename Fn>
bool ResolveSymbol(void* lib, const char* name, Fn* out) {
  if (!ResolveOptionalSymbol(lib, name, out)) {
    LOG(ERROR) << "[zan-invar] missing required symbol: " << name;
    return false;
  }
  return true;
}

}  // namespace
#endif

#if BUILDFLAG(IS_WIN)
class ZanInvarLoader::WinPrewarmThreadDelegate final
    : public base::PlatformThread::Delegate {
 public:
  WinPrewarmThreadDelegate(ZanInvarLoader* loader, base::FilePath lib_path)
      : loader_(loader), lib_path_(std::move(lib_path)) {}
  ~WinPrewarmThreadDelegate() override = default;

  void ThreadMain() override { loader_->RunWinPrewarmWorker(lib_path_); }

 private:
  RAW_PTR_EXCLUSION ZanInvarLoader* loader_;
  base::FilePath lib_path_;
};
#endif

ZanInvarLoader::ZanInvarLoader() = default;
ZanInvarLoader::~ZanInvarLoader() = default;

// static
ZanInvarLoader* ZanInvarLoader::Get() {
  static base::NoDestructor<ZanInvarLoader> instance;
  return instance.get();
}

#if BUILDFLAG(IS_WIN)
bool IsWinGpuCompositingDisabled() {
  if (content::GpuDataManager::Initialized()) {
    auto* gpu = content::GpuDataManager::GetInstance();
    return !gpu || gpu->IsGpuCompositingDisabled();
  }
  // Prewarm runs in ChromeMainDelegate::PostEarlyInitialization() before
  // GpuDataManagerImpl::GetInstance() is initialized; mirror the early
  // switch gate in GpuDataManagerImplPrivate's constructor.
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && (cmd->HasSwitch("disable-gpu") ||
                 cmd->HasSwitch("disable-gpu-compositing"));
}

void MaybeStartWinInvarPrewarm() {
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
}

void ShutdownWinInvarPrewarm() {
  ZanInvarLoader::Get()->ShutdownWinPrewarm();
}

void ZanInvarLoader::StartWinPrewarmIfEligible() {
  const base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
  if (!cmd) {
    return;
  }
  const WinPrewarmLaunchFlags flags{
      .is_browser = !cmd->HasSwitch("type"),
      .disable_zan_shell = cmd->HasSwitch("disable-zan-shell"),
      .headless = cmd->HasSwitch("headless"),
      .uninstall = cmd->HasSwitch("uninstall"),
      .version = cmd->HasSwitch("version"),
      .dump_dom = cmd->HasSwitch("dump-dom"),
      .screenshot = cmd->HasSwitch("screenshot"),
      .print_to_pdf = cmd->HasSwitch("print-to-pdf"),
      .diagnostics = cmd->HasSwitch("diagnostics"),
      .pack_extension = cmd->HasSwitch("pack-extension"),
      .silent_launch = cmd->HasSwitch("silent-launch"),
      .no_startup_window = cmd->HasSwitch("no-startup-window"),
  };
  if (!ShouldStartWinInvarPrewarm(flags)) {
    return;
  }
  const base::FilePath remote_dll = GetRemoteLibraryPath();
  const base::FilePath gpu_dll = GetGpuReplayLibraryPath();
  const WinRemoteEnvConfig remote_env =
      BuildWinRemoteEnvConfig(remote_dll, gpu_dll,
                              !IsWinGpuCompositingDisabled());
  // Resolve the DLL path on the main thread before spawning the worker so the
  // worker never reads CommandLine::switches_ concurrently with Chromium's
  // CreateFeatureList() mutations. When Windows remote GPU is eligible, prewarm
  // `zan_remote.dll` instead of legacy `zan_invar_shell.dll`.
  const base::FilePath lib_path = ShouldSkipLegacyWinPrewarm(remote_env)
                                      ? remote_dll
                                      : GetInvarLibraryPath();
  if (lib_path.empty()) {
    return;
  }
  base::AutoLock lock(prewarm_lock_);
  if (prewarm_started_.load(std::memory_order_relaxed) ||
      prewarm_cancel_requested_) {
    return;
  }
  HANDLE done_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!done_event) {
    return;
  }
  prewarm_done_event_ = static_cast<void*>(done_event);
  prewarm_started_.store(true, std::memory_order_release);
  auto delegate = std::make_unique<WinPrewarmThreadDelegate>(this, lib_path);
  base::PlatformThreadHandle handle;
  if (!base::PlatformThread::Create(0, delegate.get(), &handle)) {
    prewarm_finished_.store(true, std::memory_order_release);
    ::SetEvent(done_event);
    return;
  }
  prewarm_thread_handle_ = handle;
  prewarm_thread_delegate_ = std::move(delegate);
}

void ZanInvarLoader::RunWinPrewarmWorker(const base::FilePath& lib_path) {
  base::PlatformThread::SetName("ZanInvarPrewarm");
  auto finish = [this]() {
    prewarm_finished_.store(true, std::memory_order_release);
    HANDLE done_event = nullptr;
    {
      base::AutoLock lock(prewarm_lock_);
      done_event = static_cast<HANDLE>(prewarm_done_event_);
    }
    if (done_event) {
      ::SetEvent(done_event);
    }
  };
  bool early_cancelled = false;
  {
    base::AutoLock lock(prewarm_lock_);
    early_cancelled = prewarm_cancel_requested_;
  }
  if (early_cancelled) {
    finish();
    return;
  }
  // Intentionally keep the module loaded for process lifetime, matching
  // EnsureLoaded() so no DLL unload races can occur before ExitProcess.
  HMODULE mod = ::LoadLibraryW(lib_path.value().c_str());
  if (!mod) {
    finish();
    return;
  }
  zan_invar_warm_embed_sync_fn warm_sync_fn = nullptr;
  zan_invar_warm_embed_status_fn warm_status_fn = nullptr;
  zan_invar_warm_embed_discard_fn warm_discard_fn = nullptr;
  ResolveOptionalSymbol(static_cast<void*>(mod), "zan_invar_warm_embed_sync",
                        &warm_sync_fn);
  ResolveOptionalSymbol(static_cast<void*>(mod), "zan_invar_warm_embed_status",
                        &warm_status_fn);
  ResolveOptionalSymbol(static_cast<void*>(mod), "zan_invar_warm_embed_discard",
                        &warm_discard_fn);
  bool cancelled = false;
  {
    base::AutoLock lock(prewarm_lock_);
    prewarm_module_ = static_cast<void*>(mod);
    prewarm_status_fn_ = warm_status_fn;
    prewarm_discard_fn_ = warm_discard_fn;
    cancelled = prewarm_cancel_requested_;
  }
  if (!cancelled && warm_sync_fn) {
    warm_sync_fn();
  }
  finish();
}

void ZanInvarLoader::ShutdownWinPrewarm() {
  base::PlatformThreadHandle thread_handle;
  std::unique_ptr<WinPrewarmThreadDelegate> delegate;
  zan_invar_warm_embed_discard_fn discard_fn = nullptr;
  {
    base::AutoLock lock(prewarm_lock_);
    prewarm_cancel_requested_ = true;
    discard_fn = prewarm_discard_fn_;
    thread_handle = prewarm_thread_handle_;
    prewarm_thread_handle_ = base::PlatformThreadHandle();
    delegate = std::move(prewarm_thread_delegate_);
  }
  if (discard_fn) {
    discard_fn();
  }
  if (!thread_handle.is_null()) {
    base::PlatformThread::Join(thread_handle);
  }
  delegate.reset();
  zan_invar_warm_embed_discard_fn late_discard_fn = nullptr;
  {
    base::AutoLock lock(prewarm_lock_);
    if (!discard_fn) {
      late_discard_fn = prewarm_discard_fn_;
    }
  }
  if (late_discard_fn) {
    late_discard_fn();
  }
}

bool ZanInvarLoader::ShouldDeferStartupInit() const {
  // Coordinates deferred initial sidebar creation with the loader-owned
  // background prewarm. Direct EnsureLoaded() callers (e.g. restored split
  // headers) synchronize safely inside mb_render_init() when needed.
  const bool in_flight = prewarm_started_.load(std::memory_order_acquire) &&
                         !prewarm_finished_.load(std::memory_order_acquire);
  if (loaded_ || attempted_ || !in_flight) {
    return false;
  }
  zan_invar_warm_embed_status_fn status_fn = nullptr;
  {
    base::AutoLock lock(prewarm_lock_);
    status_fn = prewarm_status_fn_;
  }
  const int32_t status = status_fn ? status_fn() : kWinWarmStatusIdle;
  return DecideWinDeferredSidebarInit(
             loaded_ || attempted_, in_flight, status_fn != nullptr, status) ==
         WinDeferredInitDecision::kDeferUntilPrewarmReady;
}

void ZanInvarLoader::WaitForPrewarmThenRun(base::OnceClosure callback) {
  prewarm_callbacks_.push_back(std::move(callback));
  if (prewarm_wait_posted_) {
    return;
  }
  prewarm_wait_posted_ = true;
  HANDLE done_event = nullptr;
  if (!prewarm_finished_.load(std::memory_order_acquire)) {
    base::AutoLock lock(prewarm_lock_);
    done_event = static_cast<HANDLE>(prewarm_done_event_);
  }
  if (!done_event) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanInvarLoader::OnPrewarmWaitComplete,
                                  base::Unretained(this)));
    return;
  }
  base::ThreadPool::PostTaskAndReply(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
      base::BindOnce(
          [](uintptr_t raw_event) {
            ::WaitForSingleObject(reinterpret_cast<HANDLE>(raw_event),
                                  INFINITE);
          },
          reinterpret_cast<uintptr_t>(done_event)),
      base::BindOnce(&ZanInvarLoader::OnPrewarmWaitComplete,
                     base::Unretained(this)));
}

void ZanInvarLoader::OnPrewarmWaitComplete() {
  prewarm_wait_posted_ = false;
  std::vector<base::OnceClosure> callbacks;
  callbacks.swap(prewarm_callbacks_);
  for (auto& cb : callbacks) {
    if (cb) {
      std::move(cb).Run();
    }
  }
}
#endif

bool ZanInvarLoader::EnsureLoaded() {
#if BUILDFLAG(IS_MAC)
  // ForSurface initializes the remote API. Get() only owns diagnostics and
  // must never attempt a local attachment, including for native page menus.
  return loaded_;
#else
  if (attempted_) {
    return loaded_;
  }
  attempted_ = true;

  const base::FilePath lib_path = GetInvarLibraryPath();
  if (lib_path.empty()) {
    LOG(ERROR) << "[zan-invar] empty library path";
    return false;
  }

#if BUILDFLAG(IS_WIN)
  HMODULE mod = LoadLibraryW(lib_path.value().c_str());
  if (!mod) {
    LOG(ERROR) << "[zan-invar] LoadLibraryW failed for " << lib_path.AsUTF8Unsafe()
               << " (err=" << GetLastError() << ")";
    return false;
  }
  lib_handle_ = static_cast<void*>(mod);
#else
  void* handle = dlopen(lib_path.value().c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!handle) {
    const char* err = dlerror();
    LOG(ERROR) << "[zan-invar] dlopen failed for " << lib_path.value() << ": "
               << (err ? err : "unknown error");
    return false;
  }
  lib_handle_ = handle;
#endif

  const bool symbols_ok =
      ResolveSymbol(lib_handle_, "zan_invar_init", &init_) &&
      ResolveSymbol(lib_handle_, "zan_invar_attach", &attach_) &&
      ResolveSymbol(lib_handle_, "zan_invar_native_view", &native_view_) &&
      ResolveSymbol(lib_handle_, "zan_invar_push_snapshot", &push_snapshot_) &&
      ResolveSymbol(lib_handle_, "zan_invar_invoke_reply", &invoke_reply_) &&
      ResolveSymbol(lib_handle_, "zan_invar_set_insets", &set_insets_) &&
      ResolveSymbol(lib_handle_, "zan_invar_detach", &detach_) &&
      ResolveSymbol(lib_handle_, "zan_invar_tick", &tick_);
  if (!symbols_ok) {
    // Intentionally never dlclose/FreeLibrary.
    return false;
  }

#if BUILDFLAG(IS_WIN)
  if (IsWinTextureEmbedEnabled()) {
    ResolveOptionalSymbol(lib_handle_, "zan_invar_set_preferred_adapter_luid",
                          &set_preferred_adapter_luid_);
    if (set_preferred_adapter_luid_) {
      LuidSnapshot snap;
      if (auto* gpu = content::GpuDataManager::GetInstance();
          gpu && gpu->HardwareAccelerationEnabled()) {
        const gpu::GPUInfo info = gpu->GetGPUInfo();
        snap.hardware_enabled = true;
        snap.uses_swiftshader = info.UsesSwiftShader();
        snap.low = static_cast<uint32_t>(info.active_gpu().luid.LowPart);
        snap.high = static_cast<int32_t>(info.active_gpu().luid.HighPart);
      }
      uint32_t pref_low = 0u;
      int32_t pref_high = 0;
      if (preferred_luid_gate_.ShouldApply(snap, &pref_low, &pref_high)) {
        // Startup-only adapter selection: must run BEFORE `zan_invar_init`
        // (`mb_embed_start` / `mb_render_init`) so Invar creates its initial
        // D3D11 device on Chromium's active hardware adapter on hybrid-GPU
        // Windows systems. Runtime cross-adapter switches while Invar still
        // holds a live D3D11 device are rejected by `zan_invar_attach_texture`
        // and fall back safely to the legacy HWND.
        set_preferred_adapter_luid_(pref_low, pref_high);
      }
    }
  }
#endif

  const int32_t init_rc = init_(ZAN_INVAR_ABI_VERSION);
  if (init_rc <= 0) {
    LOG(ERROR) << "[zan-invar] zan_invar_init failed with rc=" << init_rc
               << " (expected ABI v" << ZAN_INVAR_ABI_VERSION << ")";
    return false;
  }

  ResolveOptionalSymbol(lib_handle_, "zan_invar_attach_ex", &attach_ex_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_attach_composited",
                        &attach_composited_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_set_sidebar_corners",
                        &set_sidebar_corners_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_set_host_pump",
                        &set_host_pump_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_needs_frame", &needs_frame_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_present_now",
                        &present_now_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_present_now_ex",
                        &present_now_ex_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_clear_visual",
                        &clear_visual_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_set_root_cloaked",
                        &set_root_cloaked_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_set_bounds", &set_bounds_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_set_presented_callback",
                        &set_presented_callback_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_request_presented",
                        &request_presented_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_cancel_presented",
                        &cancel_presented_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_set_prepared_callback",
                        &set_prepared_callback_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_prepare_show", &prepare_show_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_cancel_prepare",
                        &cancel_prepare_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_put_site_icon",
                        &put_site_icon_);
  ResolveOptionalSymbol(lib_handle_, "zan_invar_inject_pointer",
                        &inject_pointer_);
  if (IsWinTextureEmbedEnabled()) {
    ResolveOptionalSymbol(lib_handle_, "zan_invar_attach_texture",
                          &attach_texture_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_resize_texture",
                          &resize_texture_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_set_texture_visible",
                          &set_texture_visible_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_release_texture_slot",
                          &release_texture_slot_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_inject_wheel",
                          &inject_wheel_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_inject_key", &inject_key_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_inject_vk", &inject_vk_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_inject_text", &inject_text_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_inject_focus",
                          &inject_focus_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_get_ime_state",
                          &get_ime_state_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_get_ime_action",
                          &get_ime_action_);
    ResolveOptionalSymbol(lib_handle_, "zan_invar_get_cursor", &get_cursor_);
  }
  ResolveOptionalSymbol(lib_handle_, "zan_invar_capabilities",
                        &capabilities_fn_);
  capabilities_ = capabilities_fn_ ? capabilities_fn_() : 0u;

  ZanDiagApi api = {};
  if (ResolveOptionalSymbol(lib_handle_, "zan_diag_setup_v1", &api.setup) &&
      ResolveOptionalSymbol(lib_handle_, "zan_diag_event_v1", &api.event)) {
    ResolveOptionalSymbol(lib_handle_, "zan_diag_mark_v1", &api.mark);
    ResolveOptionalSymbol(lib_handle_, "zan_diag_action_v1", &api.action);
    ResolveOptionalSymbol(lib_handle_, "zan_diag_heartbeat_v2", &api.heartbeat);
    ResolveOptionalSymbol(lib_handle_, "zan_diag_child_v1", &api.child);
    BindDiagnostics(api);
  }
  loaded_ = true;
  LOG(INFO) << "[zan-invar] loaded native GPU shell from "
            << lib_path.AsUTF8Unsafe();
  return true;
#endif
}

void ZanInvarLoader::BindDiagnostics(const ZanDiagApi& api) {
  if (!api.setup || !api.event)
    return;
  // Keep action marks and child events on the sink retained by the watchdog.
  const auto* command = base::CommandLine::ForCurrentProcess();
  const bool first = !diagnostic_event_;
  if (first) {
    diagnostic_event_ = api.event;
    mark_ = api.mark;
    diagnostic_action_ = api.action;
    heartbeat_ = api.heartbeat;
    if (!command->HasSwitch("zan-disable-process-probes"))
      child_event_ = api.child;
  }
  const uint32_t diagnostics =
      (heartbeat_ && !command->HasSwitch("zan-disable-ui-heartbeat") ? 1u : 0u) |
      (child_event_ ? 6u : 0u);
  const auto db = crash_reporter::GetCrashpadDatabasePath();
  api.setup(db ? db->AsUTF8Unsafe().c_str() : nullptr, diagnostics);
  if (!first)
    return;
  // Direct URL launches are observable here without persisting an argument.
  // Warm launches without an explicit source remain unknown.
  const bool external = std::ranges::any_of(command->GetArgs(), [](const auto& arg) {
    return base::StartsWith(arg, FILE_PATH_LITERAL("https://")) ||
           base::StartsWith(arg, FILE_PATH_LITERAL("http://"));
  });
  MarkAction(external ? 5 : 9);
}

}  // namespace zan
