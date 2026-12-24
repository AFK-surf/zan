#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_

#include <string>

#include "base/files/file_path.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"
#endif

namespace zan {

inline constexpr char kDisableZanShellSwitch[] = "disable-zan-shell";
inline constexpr char kZanShowToolbarSwitch[] = "zan-show-toolbar";
#if !BUILDFLAG(IS_MAC)
inline constexpr char kZanInvarLibSwitch[] = "zan-invar-lib";
#endif
inline constexpr char kZanWinTextureEmbedSwitch[] = "zan-win-texture-embed";
inline constexpr char kDisableZanWinTextureEmbedSwitch[] =
    "disable-zan-win-texture-embed";
inline constexpr char kZanWinRemoteGpuSwitch[] = "zan-win-remote-gpu";
inline constexpr char kDisableZanWinRemoteGpuSwitch[] =
    "disable-zan-win-remote-gpu";
#if BUILDFLAG(IS_WIN)
inline constexpr char kZanRemoteLibSwitch[] = "zan-remote-lib";
#endif
inline constexpr char kZanWinTextureProbeSwitch[] = "zan-win-texture-probe";
inline constexpr char kZanWinDownloadFlightSwitch[] = "zan-win-download-flight";
inline constexpr char kDisableZanBackdropSwitch[] = "disable-zan-backdrop";
inline constexpr int kZanShellViewId = 0x5A414E01;
inline constexpr int kZanEmptyNtpHostViewId = 0x5A414E07;
inline constexpr int kZanCompactTopbarHeight = 34;

extern const char kZanDefaultNativeGpuMarker[];

bool IsShellEnabled();
bool IsInvarUiEnabled();
bool IsTopToolbarHiddenByDefault();
bool IsWinTextureEmbedEnabled();
bool IsWinRemoteGpuExplicitlyEnabled();
bool IsWinRemoteGpuExplicitlyDisabled();
bool IsWinTextureProbeEnabled();
bool IsDownloadFlightEnabled();
std::string GetWinTextureProbeMode();
#if !BUILDFLAG(IS_MAC)
base::FilePath GetInvarLibraryPath();
#endif
#if BUILDFLAG(IS_WIN)
bool HasExplicitInvarLibSwitch();
bool HasExplicitRemoteLibSwitch();
bool IsWinGpuDisabledBySwitch();
WinRemoteEnvConfig BuildWinRemoteEnvConfig(const base::FilePath& remote_dll,
                                           const base::FilePath& gpu_dll,
                                           bool gpu_compositing_available);
base::FilePath GetRemoteLibraryPath();
base::FilePath GetGpuReplayLibraryPath();
#endif

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
