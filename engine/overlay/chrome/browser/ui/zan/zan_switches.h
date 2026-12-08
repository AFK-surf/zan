#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_

#include "base/files/file_path.h"

namespace zan {

inline constexpr char kZanShellDirSwitch[] = "zan-shell-dir";
inline constexpr char kDisableZanShellSwitch[] = "disable-zan-shell";
inline constexpr char kZanHideToolbarSwitch[] = "zan-hide-toolbar";
inline constexpr char kZanShowToolbarSwitch[] = "zan-show-toolbar";
inline constexpr char kZanInvarUiSwitch[] = "zan-invar-ui";
inline constexpr char kZanInvarLibSwitch[] = "zan-invar-lib";
inline constexpr char kZanShellHost[] = "zan-shell.top-chrome";
inline constexpr char kZanShellUrl[] = "chrome://zan-shell.top-chrome/";
inline constexpr int kZanShellViewId = 0x5A414E01;
inline constexpr int kZanHostProtocolVersion = 1;
inline constexpr int kZanCompactTopbarHeight = 32;

extern const char kZanDefaultNativeGpuMarker[];

bool IsShellEnabled();
bool IsInvarUiEnabled();
bool IsTopToolbarHiddenByDefault();
base::FilePath GetShellDir();
base::FilePath GetInvarLibraryPath();

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SWITCHES_H_
