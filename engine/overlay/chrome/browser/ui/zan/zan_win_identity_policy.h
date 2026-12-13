#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_IDENTITY_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_IDENTITY_POLICY_H_

#include <string>
#include <string_view>

namespace zan {

inline constexpr wchar_t kZanWinAppUserModelId[] = L"AFKSurf.Zan";
inline constexpr wchar_t kZanWinPinnedName[] = L"Zan";
inline constexpr wchar_t kZanWinLauncherFileName[] = L"ZanLauncher.exe";
inline constexpr wchar_t kZanWinIconFileName[] = L"zan.ico";

// Mirrors BrowserWindowInterface::Type for pure offline taskbar identity
// policy decisions without pulling Chromium headers into standalone tests.
enum class WinBrowserWindowKind {
  kNormal,
  kPopup,
  kApp,
  kAppPopup,
  kDevTools,
  kFloating,
  kOther,
};

// Only normal and popup browser windows share Zan's unified taskbar AppID and
// ZanLauncher.exe relaunch details. Installed PWAs (kApp / kAppPopup),
// DevTools, and floating app windows keep their own independent taskbar icon
// and AppUserModelID.
constexpr bool ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind kind) {
  return kind == WinBrowserWindowKind::kNormal ||
         kind == WinBrowserWindowKind::kPopup;
}

struct WinLauncherPaths {
  std::wstring install_dir;
  std::wstring launcher_exe;
  std::wstring icon_ico;
};

struct WinRelaunchDetails {
  std::wstring command_line;
  std::wstring icon_path;
  std::wstring pinned_name;
};

namespace internal {

constexpr bool IsWinPathSep(wchar_t ch) {
  return ch == L'\\' || ch == L'/';
}

inline std::wstring_view TrimTrailingWinSeps(std::wstring_view path) {
  while (!path.empty() && IsWinPathSep(path.back())) {
    path.remove_suffix(1);
  }
  return path;
}

inline std::wstring_view WinDirName(std::wstring_view path) {
  path = TrimTrailingWinSeps(path);
  if (path.empty()) {
    return {};
  }
  size_t pos = path.size();
  while (pos > 0 && !IsWinPathSep(path[pos - 1])) {
    --pos;
  }
  if (pos == 0) {
    return {};
  }
  return TrimTrailingWinSeps(path.substr(0, pos));
}

// Rejects bare UNC server prefixes like `\\server` (which have no share name).
inline bool IsIncompleteUncPrefix(std::wstring_view dir) {
  if (dir.size() < 2 || !IsWinPathSep(dir[0]) || !IsWinPathSep(dir[1])) {
    return false;
  }
  std::wstring_view rest = dir.substr(2);
  while (!rest.empty() && IsWinPathSep(rest.front())) {
    rest.remove_prefix(1);
  }
  for (wchar_t ch : rest) {
    if (IsWinPathSep(ch)) {
      return false;
    }
  }
  return true;
}

}  // namespace internal

// Resolves Zan's install directory (`exe_path.DirName().DirName()`) and
// candidate launcher/icon paths from the running browser executable path
// (e.g. `C:\Program Files\Zan\Application\chrome.exe` or legacy
// `...\Zan\app-0.1.0\chrome.exe`). Returns empty fields when `exe_path` does
// not have a valid grandparent directory.
inline WinLauncherPaths ResolveWinLauncherPaths(std::wstring_view exe_path) {
  const std::wstring_view exe_dir = internal::WinDirName(exe_path);
  const std::wstring_view install_dir = internal::WinDirName(exe_dir);
  if (install_dir.empty() || internal::IsIncompleteUncPrefix(install_dir)) {
    return {};
  }
  WinLauncherPaths out;
  out.install_dir = std::wstring(install_dir);
  out.launcher_exe = out.install_dir + L"\\" + kZanWinLauncherFileName;
  out.icon_ico = out.install_dir + L"\\" + kZanWinIconFileName;
  return out;
}

// Quotes `launcher_exe` for PKEY_AppUserModel_RelaunchCommand.
inline std::wstring FormatWinRelaunchCommand(std::wstring_view launcher_exe) {
  if (launcher_exe.empty()) {
    return {};
  }
  std::wstring cmd;
  cmd.reserve(launcher_exe.size() + 2);
  cmd.push_back(L'"');
  cmd.append(launcher_exe);
  cmd.push_back(L'"');
  return cmd;
}

// Computes Windows taskbar relaunch properties for a Zan browser window given
// the probed existence of `<install_dir>\ZanLauncher.exe` and
// `<install_dir>\zan.ico`. Returns empty fields when no launcher is present so
// the caller can fall back to Chromium's default profile shortcut behavior.
inline WinRelaunchDetails ResolveWinRelaunchDetails(std::wstring_view exe_path,
                                                    bool launcher_exists,
                                                    bool icon_exists) {
  if (!launcher_exists) {
    return {};
  }
  const WinLauncherPaths paths = ResolveWinLauncherPaths(exe_path);
  if (paths.launcher_exe.empty()) {
    return {};
  }
  WinRelaunchDetails out;
  out.command_line = FormatWinRelaunchCommand(paths.launcher_exe);
  out.icon_path = icon_exists ? paths.icon_ico : std::wstring(exe_path);
  out.pinned_name = kZanWinPinnedName;
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_IDENTITY_POLICY_H_
