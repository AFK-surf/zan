#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_

#include <string>

#include "base/files/file_path.h"

namespace zan {

inline constexpr char kDisableZanShellSwitch[] = "disable-zan-shell";
inline constexpr char kZanHideToolbarSwitch[] = "zan-hide-toolbar";
inline constexpr char kZanShowToolbarSwitch[] = "zan-show-toolbar";
inline constexpr char kZanInvarUiSwitch[] = "zan-invar-ui";
inline constexpr char kZanInvarLibSwitch[] = "zan-invar-lib";
inline constexpr char kZanWinTextureEmbedSwitch[] = "zan-win-texture-embed";
inline constexpr char kZanWinTextureProbeSwitch[] = "zan-win-texture-probe";
// Historical WebUI origin retained solely for one-time migration of v0.3.3
// `zan.shell.v1` localStorage data into `ZanSharedStore`.
inline constexpr char kZanShellUrl[] = "chrome://zan-shell.top-chrome/";
inline constexpr int kZanShellViewId = 0x5A414E01;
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
