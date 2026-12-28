#include <cassert>
#include <iostream>
#include <string>

#include "chrome/browser/ui/zan/zan_win_identity_policy.h"

namespace {

using zan::FormatWinRelaunchCommand;
using zan::ResolveWinLauncherPaths;
using zan::ResolveWinRelaunchDetails;
using zan::ShouldApplyZanTaskbarIdentity;
using zan::WinBrowserWindowKind;

void TestWindowKindFilter() {
  assert(ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind::kNormal));
  assert(ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind::kPopup));

  // PWAs, DevTools, and floating app windows must keep independent taskbar IDs.
  assert(!ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind::kApp));
  assert(!ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind::kAppPopup));
  assert(!ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind::kDevTools));
  assert(!ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind::kFloating));
  assert(!ShouldApplyZanTaskbarIdentity(WinBrowserWindowKind::kOther));
}

void TestResolveLauncherPathsStandardAndLegacy() {
  // Machine-level standard layout: C:\Program Files\Zan\Application\chrome.exe
  const auto standard =
      ResolveWinLauncherPaths(LR"(C:\Program Files\Zan\Application\chrome.exe)");
  assert(standard.install_dir == LR"(C:\Program Files\Zan)");
  assert(standard.launcher_exe == LR"(C:\Program Files\Zan\ZanLauncher.exe)");
  assert(standard.icon_ico == LR"(C:\Program Files\Zan\zan.ico)");

  // Legacy per-user versioned layout: ...\Programs\Zan\app-0.2.3\chrome.exe
  const auto legacy = ResolveWinLauncherPaths(
      LR"(C:\Users\lin\AppData\Local\Programs\Zan\app-0.2.3\chrome.exe)");
  assert(legacy.install_dir == LR"(C:\Users\lin\AppData\Local\Programs\Zan)");
  assert(legacy.launcher_exe ==
         LR"(C:\Users\lin\AppData\Local\Programs\Zan\ZanLauncher.exe)");
  assert(legacy.icon_ico ==
         LR"(C:\Users\lin\AppData\Local\Programs\Zan\zan.ico)");

  // Forward slashes and UNC share paths.
  const auto fwd = ResolveWinLauncherPaths(L"D:/Zan/Application/chrome.exe");
  assert(fwd.install_dir == L"D:/Zan");
  assert(fwd.launcher_exe == LR"(D:/Zan\ZanLauncher.exe)");

  const auto unc =
      ResolveWinLauncherPaths(LR"(\\fileserver\apps\Zan\Application\chrome.exe)");
  assert(unc.install_dir == LR"(\\fileserver\apps\Zan)");
  assert(unc.launcher_exe == LR"(\\fileserver\apps\Zan\ZanLauncher.exe)");
}

void TestResolveLauncherPathsEdgeCases() {
  assert(ResolveWinLauncherPaths(L"").launcher_exe.empty());
  assert(ResolveWinLauncherPaths(L"chrome.exe").launcher_exe.empty());
  assert(ResolveWinLauncherPaths(LR"(Application\chrome.exe)").launcher_exe.empty());
  assert(ResolveWinLauncherPaths(LR"(C:\chrome.exe)").launcher_exe.empty());
  assert(ResolveWinLauncherPaths(LR"(\\server\share\chrome.exe)").launcher_exe.empty());
}

void TestFormatRelaunchCommand() {
  assert(FormatWinRelaunchCommand(L"").empty());
  assert(FormatWinRelaunchCommand(LR"(C:\Program Files\Zan\ZanLauncher.exe)") ==
         LR"("C:\Program Files\Zan\ZanLauncher.exe")");
}

void TestResolveRelaunchDetails() {
  const std::wstring exe = LR"(C:\Program Files\Zan\Application\chrome.exe)";

  // Launcher + icon both present.
  const auto full = ResolveWinRelaunchDetails(exe, /*launcher_exists=*/true,
                                              /*icon_exists=*/true);
  assert(full.command_line == LR"("C:\Program Files\Zan\ZanLauncher.exe")");
  assert(full.icon_path == LR"(C:\Program Files\Zan\zan.ico)");
  assert(full.pinned_name == L"Zan");

  // Launcher present, zan.ico missing -> fall back to exe_path for icon.
  const auto no_ico = ResolveWinRelaunchDetails(exe, /*launcher_exists=*/true,
                                                /*icon_exists=*/false);
  assert(no_ico.command_line == LR"("C:\Program Files\Zan\ZanLauncher.exe")");
  assert(no_ico.icon_path == exe);
  assert(no_ico.pinned_name == L"Zan");

  // Launcher missing (e.g. dev build in out/Default/chrome.exe) -> empty.
  const auto no_launcher = ResolveWinRelaunchDetails(
      exe, /*launcher_exists=*/false, /*icon_exists=*/true);
  assert(no_launcher.command_line.empty());
  assert(no_launcher.icon_path.empty());
  assert(no_launcher.pinned_name.empty());

  // Invalid exe_path even if launcher_exists is true -> empty.
  const auto bad_path = ResolveWinRelaunchDetails(
      LR"(C:\chrome.exe)", /*launcher_exists=*/true, /*icon_exists=*/true);
  assert(bad_path.command_line.empty());
}

}  // namespace

int main() {
  TestWindowKindFilter();
  TestResolveLauncherPathsStandardAndLegacy();
  TestResolveLauncherPathsEdgeCases();
  TestFormatRelaunchCommand();
  TestResolveRelaunchDetails();
  std::cout << "win_identity_policy_test: OK\n";
  return 0;
}
