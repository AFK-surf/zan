#include "chrome/browser/ui/zan/zan_switches.h"

#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/debug/alias.h"
#include "base/path_service.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_WIN)
#include "base/files/file_util.h"
#endif

namespace zan {

// Exported binary capability marker verified by release packagers and E2E
// drivers so Stage 3C+ native GPU bundles refuse to package onto pre-3C or
// plain upstream Chromium binaries. External linkage + base::debug::Alias
// ensures the marker survives -O2/-Os, ThinLTO, -Wl,-dead_strip, and /OPT:REF.
const char kZanDefaultNativeGpuMarker[] = "ZAN_DEFAULT_NATIVE_GPU_V1";

bool IsShellEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return !cmd->HasSwitch(kDisableZanShellSwitch);
}

bool IsInvarUiEnabled() {
  base::debug::Alias(kZanDefaultNativeGpuMarker);
#if BUILDFLAG(IS_MAC)
  static constexpr char kRemoteHost[] = "ZAN_MAC_REMOTE_ONLY_V1";
  base::debug::Alias(kRemoteHost);
#elif BUILDFLAG(IS_WIN)
  static constexpr char kWinRemoteDefault[] = "ZAN_WIN_REMOTE_DEFAULT_V1";
  base::debug::Alias(kWinRemoteDefault);
#endif
  return IsShellEnabled();
}

bool IsTopToolbarHiddenByDefault() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return IsShellEnabled() && !cmd->HasSwitch(kZanShowToolbarSwitch);
}

bool IsWinTextureEmbedEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
#if BUILDFLAG(IS_WIN)
  return IsInvarUiEnabled() && !cmd->HasSwitch(kDisableZanWinTextureEmbedSwitch);
#else
  return IsInvarUiEnabled() && cmd->HasSwitch(kZanWinTextureEmbedSwitch);
#endif
}

bool IsWinRemoteGpuExplicitlyEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return IsInvarUiEnabled() && cmd->HasSwitch(kZanWinRemoteGpuSwitch) &&
         !cmd->HasSwitch(kDisableZanWinRemoteGpuSwitch);
}

bool IsWinRemoteGpuExplicitlyDisabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd->HasSwitch(kDisableZanWinRemoteGpuSwitch);
}

bool IsWinTextureProbeEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return IsWinTextureEmbedEnabled() &&
         cmd->HasSwitch(kZanWinTextureProbeSwitch);
}

bool IsDownloadFlightEnabled() {
#if BUILDFLAG(IS_WIN)  // (Chromium's bubble stays until a release tried this)
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  if (!cmd->HasSwitch(kZanWinDownloadFlightSwitch)) return false;
#endif
  return IsInvarUiEnabled();
}

std::string GetWinTextureProbeMode() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  std::string mode = cmd->GetSwitchValueASCII(kZanWinTextureProbeSwitch);
  return mode.empty() ? "cycle" : mode;
}

#if !BUILDFLAG(IS_MAC)
base::FilePath GetInvarLibraryPath() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  if (cmd->HasSwitch(kZanInvarLibSwitch)) {
    return cmd->GetSwitchValuePath(kZanInvarLibSwitch);
  }

  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
#if BUILDFLAG(IS_WIN)
  return exe_dir.AppendASCII("zan_invar_shell.dll");
#else
  return exe_dir.AppendASCII("libzan_invar_shell.so");
#endif
}
#endif

#if BUILDFLAG(IS_WIN)
bool HasExplicitInvarLibSwitch() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && cmd->HasSwitch(kZanInvarLibSwitch);
}

bool HasExplicitRemoteLibSwitch() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && cmd->HasSwitch(kZanRemoteLibSwitch);
}

bool IsWinGpuDisabledBySwitch() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && (cmd->HasSwitch("disable-gpu") ||
                 cmd->HasSwitch("disable-gpu-compositing"));
}

WinRemoteEnvConfig BuildWinRemoteEnvConfig(const base::FilePath& remote_dll,
                                           const base::FilePath& gpu_dll,
                                           bool gpu_compositing_available) {
  WinRemoteEnvConfig env;
  env.shell_enabled = IsShellEnabled();
  env.explicit_enable = IsWinRemoteGpuExplicitlyEnabled();
  env.explicit_disable = IsWinRemoteGpuExplicitlyDisabled();
  env.default_enabled = true;
  env.local_lib_override = HasExplicitInvarLibSwitch() &&
                           !env.explicit_enable &&
                           !HasExplicitRemoteLibSwitch();
  env.gpu_disabled_by_switch = IsWinGpuDisabledBySwitch();
  env.gpu_compositing_available = gpu_compositing_available;
  env.dlls_available = !remote_dll.empty() && !gpu_dll.empty() &&
                       base::PathExists(remote_dll) &&
                       base::PathExists(gpu_dll);
  return env;
}

base::FilePath GetRemoteLibraryPath() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  if (cmd && cmd->HasSwitch(kZanRemoteLibSwitch)) {
    return cmd->GetSwitchValuePath(kZanRemoteLibSwitch);
  }
  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
  return exe_dir.AppendASCII("zan_remote.dll");
}

base::FilePath GetGpuReplayLibraryPath() {
  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
  return exe_dir.AppendASCII("zan_invar_gpu.dll");
}
#endif

}  // namespace zan
