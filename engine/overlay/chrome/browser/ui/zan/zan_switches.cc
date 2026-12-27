#include "chrome/browser/ui/zan/zan_switches.h"

#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/debug/alias.h"
#include "base/path_service.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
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
  static constexpr char kWinRemoteOnly[] = "ZAN_WIN_REMOTE_ONLY_V1";
  base::debug::Alias(kWinRemoteDefault);
  base::debug::Alias(kWinRemoteOnly);
#endif
  return IsShellEnabled();
}

bool IsTopToolbarHiddenByDefault() {
  return IsShellEnabled();
}

bool IsRailInPlaceHostEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return IsRailInPlaceLeftHostEnabled(
      IsInvarUiEnabled(), cmd->HasSwitch(kDisableZanRailInPlaceSwitch));
}

bool IsRailInPlaceDevEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return IsRailInPlaceRightHostEnabled(
      IsInvarUiEnabled(), cmd->HasSwitch(kZanRailInPlaceDevSwitch),
      cmd->HasSwitch(kDisableZanRailInPlaceSwitch));
}

#if !BUILDFLAG(IS_MAC) && !BUILDFLAG(IS_WIN)
base::FilePath GetInvarLibraryPath() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  if (cmd->HasSwitch(kZanInvarLibSwitch)) {
    return cmd->GetSwitchValuePath(kZanInvarLibSwitch);
  }

  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
  return exe_dir.AppendASCII("libzan_invar_shell.so");
}
#endif

#if BUILDFLAG(IS_WIN)
bool HasExplicitRemoteLibSwitch() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && cmd->HasSwitch(kZanRemoteLibSwitch);
}

WinRemoteEnvConfig BuildWinRemoteEnvConfig(const base::FilePath& remote_dll,
                                           const base::FilePath& gpu_dll,
                                           bool gpu_compositing_available) {
  WinRemoteEnvConfig env;
  env.shell_enabled = IsShellEnabled();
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
