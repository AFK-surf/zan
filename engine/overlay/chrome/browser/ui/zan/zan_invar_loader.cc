#include "chrome/browser/ui/zan/zan_invar_loader.h"

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "components/crash/core/app/crashpad.h"
#include "base/logging.h"
#include "base/strings/string_util.h"
#include <algorithm>
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_switches.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"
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

ZanInvarLoader::ZanInvarLoader() = default;
ZanInvarLoader::~ZanInvarLoader() = default;

// static
ZanInvarLoader* ZanInvarLoader::Get() {
  static base::NoDestructor<ZanInvarLoader> instance;
  return instance.get();
}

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
