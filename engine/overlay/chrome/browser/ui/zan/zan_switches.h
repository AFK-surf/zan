#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_

#include <string>

#include "base/files/file_path.h"
#include "build/build_config.h"

namespace zan {

inline constexpr char kDisableZanShellSwitch[] = "disable-zan-shell";
inline constexpr char kZanShowToolbarSwitch[] = "zan-show-toolbar";
#if !BUILDFLAG(IS_MAC)
inline constexpr char kZanInvarLibSwitch[] = "zan-invar-lib";
#endif
inline constexpr char kZanWinTextureEmbedSwitch[] = "zan-win-texture-embed";
inline constexpr char kDisableZanWinTextureEmbedSwitch[] =
    "disable-zan-win-texture-embed";
inline constexpr char kZanWinTextureProbeSwitch[] = "zan-win-texture-probe";
inline constexpr char kDisableZanBackdropSwitch[] = "disable-zan-backdrop";
inline constexpr int kZanShellViewId = 0x5A414E01;
inline constexpr int kZanEmptyNtpHostViewId = 0x5A414E07;
inline constexpr int kZanCompactTopbarHeight = 32;

extern const char kZanDefaultNativeGpuMarker[];

bool IsShellEnabled();
bool IsInvarUiEnabled();
bool IsTopToolbarHiddenByDefault();
bool IsWinTextureEmbedEnabled();
bool IsWinTextureProbeEnabled();
std::string GetWinTextureProbeMode();
#if !BUILDFLAG(IS_MAC)
base::FilePath GetInvarLibraryPath();
#endif

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
