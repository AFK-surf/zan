#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_

#include <string>

#include "base/files/file_path.h"

namespace zan {

inline constexpr char kDisableZanShellSwitch[] = "disable-zan-shell";
inline constexpr char kZanShowToolbarSwitch[] = "zan-show-toolbar";
inline constexpr char kZanInvarLibSwitch[] = "zan-invar-lib";
inline constexpr char kZanWinTextureEmbedSwitch[] = "zan-win-texture-embed";
inline constexpr char kDisableZanWinTextureEmbedSwitch[] =
    "disable-zan-win-texture-embed";
inline constexpr char kZanWinTextureProbeSwitch[] = "zan-win-texture-probe";
inline constexpr int kZanShellViewId = 0x5A414E01;
inline constexpr int kZanEdgeSidebarPanelViewId = 0x5A414E05;
inline constexpr int kZanEdgeSidebarRailViewId = 0x5A414E06;
inline constexpr int kZanEmptyNtpHostViewId = 0x5A414E07;
inline constexpr int kZanEdgeSidebarRailWidthDip = 46;
inline constexpr int kZanCompactTopbarHeight = 32;

extern const char kZanDefaultNativeGpuMarker[];

bool IsShellEnabled();
bool IsInvarUiEnabled();
bool IsTopToolbarHiddenByDefault();
bool IsWinTextureEmbedEnabled();
bool IsWinTextureProbeEnabled();
std::string GetWinTextureProbeMode();
base::FilePath GetInvarLibraryPath();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
