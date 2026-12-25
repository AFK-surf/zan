#include "chrome/browser/ui/zan/zan_window_backdrop.h"

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/feature_list.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/win/registry.h"
#include "base/win/windows_version.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_win_occlusion_policy.h"
#include "content/public/browser/gpu_data_manager.h"
// Private to //ui/aura/BUILD.gn but AURA_EXPORT'd; matches browser_view.cc.
#include "ui/aura/native_window_occlusion_tracker_win.h"  // nogncheck
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/base/ui_base_features.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {
namespace {

constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaSystemBackdropType = 38;
constexpr DWORD kDwmsbtNone = 1, kDwmsbtMainWindow = 2, kDwmsbtTransientWindow = 3;

struct BackdropEntryWin {
  raw_ptr<views::Widget> widget = nullptr;
  HWND hwnd = nullptr;
  raw_ptr<ui::Compositor> compositor = nullptr;
  base::RepeatingClosure update_dwm_frame;
  bool is_fullscreen = false;
  bool translucent = false;
  std::optional<bool> forced_dark;
};
using CallbackEntry = std::pair<uint64_t, base::RepeatingClosure>;

auto& BackdropMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, BackdropEntryWin>> m;
  return *m;
}
auto& CallbackMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, std::vector<CallbackEntry>>> m;
  return *m;
}
uint64_t g_next_backdrop_token = 1;

bool ShouldReduceTransparencyWin() {
  base::win::RegKey key(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        KEY_READ);
  DWORD value = 1;
  return key.Valid() && key.ReadValueDW(L"EnableTransparency", &value) == ERROR_SUCCESS && value == 0;
}

bool IsSoftwareRendererWin(ui::Compositor* compositor) {
  if (const auto* cmd = base::CommandLine::ForCurrentProcess()) {
    if (cmd->HasSwitch("disable-gpu") || cmd->HasSwitch(kDisableZanBackdropSwitch)) return true;
    const std::string angle = cmd->GetSwitchValueASCII("use-angle");
    if (angle == "d3d11-warp" || angle == "swiftshader" || angle == "swiftshader-webgl") return true;
  }
  auto* gpu = content::GpuDataManager::GetInstance();
  return !compositor || (gpu && !gpu->HardwareAccelerationEnabled());
}

void ApplyImmersiveDarkMode(HWND hwnd, std::optional<bool> forced_dark) {
  if (!hwnd || !forced_dark.has_value()) return;
  const BOOL dark = *forced_dark ? TRUE : FALSE;
  DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
}

void NotifyBackdropChanged(const BrowserWindowInterface* browser) {
  auto it = CallbackMap().find(browser);
  if (it == CallbackMap().end()) return;
  auto callbacks = it->second;
  for (const auto& entry : callbacks) { if (entry.second) entry.second.Run(); }
}

void SyncEntryWin(const BrowserWindowInterface* browser, BackdropEntryWin& entry) {
  const Profile* profile = browser ? browser->GetProfile() : nullptr;
  bool want = ResolveWindowBackdropTranslucent({
      .shell_enabled = IsShellEnabled(),
      .is_normal = browser && browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL,
      .is_fullscreen = entry.is_fullscreen,
      .is_off_the_record = !profile || profile->IsOffTheRecord() || profile->IsGuestSession(),
      .is_member = IsMemberBrowser(browser),
      .os_supported = base::win::GetVersion() >= base::win::Version::WIN11_22H2,
      .reduce_transparency = ShouldReduceTransparencyWin(),
      .software_renderer = IsSoftwareRendererWin(entry.compositor),
  });
  HWND hwnd = entry.hwnd;
  if (want && hwnd) {
    DWORD type = kDwmsbtTransientWindow;
    HRESULT hr = DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &type, sizeof(type));
    if (FAILED(hr)) {
      type = kDwmsbtMainWindow;
      hr = DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &type, sizeof(type));
    }
    if (FAILED(hr)) want = false;
    else ApplyImmersiveDarkMode(hwnd, entry.forced_dark);
  }
  const bool changed = (want != entry.translucent);
  entry.translucent = want;
  if (!want && hwnd) {
    DWORD none = kDwmsbtNone;
    DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &none, sizeof(none));
  }
  if (entry.widget) entry.widget->FrameTypeChanged();
  else if (entry.update_dwm_frame) entry.update_dwm_frame.Run();
  if (changed) {
    if (entry.widget && entry.widget->GetRootView()) entry.widget->GetRootView()->SchedulePaint();
    NotifyFrameThemeChangedForBrowser(browser);
    NotifyBackdropChanged(browser);
  }
}

}  // namespace

void DetachStandaloneWindowBackdropWin(HWND hwnd) {
  const DWORD none = kDwmsbtNone;
  DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &none, sizeof(none));
}

bool SyncStandaloneWindowBackdropWin(views::Widget* widget,
                                     const Profile* profile,
                                     bool dark) {
  HWND hwnd = views::HWNDForWidget(widget);
  if (!hwnd) {
    return false;
  }
  // Redirected windows would need full glass extension, exposing DWM's
  // caption buttons underneath the bar. Keep the 1 px frame instead.
  const bool no_redirection =
      (::GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0;
  const bool want = ResolveWindowBackdropTranslucent({
      .shell_enabled = IsShellEnabled(),
      .is_normal = true,
      .is_fullscreen = widget->IsFullscreen(),
      .is_off_the_record =
          !profile || profile->IsOffTheRecord() || profile->IsGuestSession(),
      .os_supported = no_redirection &&
                      base::win::GetVersion() >= base::win::Version::WIN11_22H2,
      .reduce_transparency = ShouldReduceTransparencyWin(),
      .software_renderer = IsSoftwareRendererWin(widget->GetCompositor()),
  });
  const DWORD type = kDwmsbtTransientWindow;
  if (want && SUCCEEDED(DwmSetWindowAttribute(
                  hwnd, kDwmwaSystemBackdropType, &type, sizeof(type)))) {
    ApplyImmersiveDarkMode(hwnd, dark);
    return true;
  }
  DetachStandaloneWindowBackdropWin(hwnd);
  return false;
}

void AttachWindowBackdropWin(const BrowserWindowInterface* browser, views::Widget* widget,
                             HWND hwnd, ui::Compositor* compositor,
                             base::RepeatingClosure update_dwm_frame) {
  if (!browser || !widget) return;
  auto& entry = BackdropMap()[browser];
  entry.widget = widget;
  entry.hwnd = hwnd;
  entry.compositor = compositor;
  entry.update_dwm_frame = std::move(update_dwm_frame);
  entry.is_fullscreen = widget->IsFullscreen();
  SyncEntryWin(browser, entry);
}

void SyncWindowBackdropWin(const BrowserWindowInterface* browser, bool is_fullscreen) {
  if (!browser) return;
  auto it = BackdropMap().find(browser);
  if (it == BackdropMap().end()) return;
  it->second.is_fullscreen = is_fullscreen;
  SyncEntryWin(browser, it->second);
}

void DetachWindowBackdropWin(const BrowserWindowInterface* browser) {
  if (!browser) return;
  if (auto it = BackdropMap().find(browser); it != BackdropMap().end()) {
    if (it->second.translucent && it->second.hwnd) {
      DWORD none = kDwmsbtNone;
      DwmSetWindowAttribute(it->second.hwnd, kDwmwaSystemBackdropType, &none, sizeof(none));
    }
    BackdropMap().erase(it);
  }
  CallbackMap().erase(browser);
}

void WakeNativeWindowOcclusionWin(HWND hwnd) {
  if (!hwnd || !::IsWindow(hwnd)) {
    return;
  }
  const bool window_visible = ::IsWindowVisible(hwnd) != FALSE;
  const bool window_iconic = ::IsIconic(hwnd) != FALSE;
  BOOL dwm_cloaked = FALSE;
  const bool window_cloaked =
      SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &dwm_cloaked,
                                        sizeof(dwm_cloaked))) &&
      dwm_cloaked != FALSE;
  const bool feature_enabled =
      base::FeatureList::IsEnabled(features::kCalculateNativeWinOcclusion);
  if (!ShouldWakeWinOcclusionTracker(
          /*has_hwnd=*/true, /*is_window=*/true, window_visible, window_iconic,
          window_cloaked, feature_enabled, /*host_occlusion_enabled=*/true,
          /*root_is_root=*/true, /*root_visible=*/true,
          /*tracker_observing_root=*/true)) {
    return;
  }
  aura::WindowTreeHost* host =
      aura::WindowTreeHost::GetForAcceleratedWidget(hwnd);
  aura::Window* root = host ? host->window() : nullptr;
  if (!host || !root ||
      !ShouldWakeWinOcclusionTracker(
          /*has_hwnd=*/true, /*is_window=*/true, window_visible, window_iconic,
          window_cloaked, feature_enabled,
          host->IsNativeWindowOcclusionEnabled(), root->IsRootWindow(),
          root->IsVisible(), /*tracker_observing_root=*/true)) {
    return;
  }
  aura::NativeWindowOcclusionTrackerWin* tracker =
      aura::NativeWindowOcclusionTrackerWin::GetOrCreateInstance();
  if (!ShouldWakeWinOcclusionTracker(
          /*has_hwnd=*/true, /*is_window=*/true, window_visible, window_iconic,
          window_cloaked, feature_enabled,
          host->IsNativeWindowOcclusionEnabled(), root->IsRootWindow(),
          root->IsVisible(), tracker && root->HasObserver(tracker))) {
    return;
  }
  tracker->OnWindowVisibilityChanged(root, true);
}

bool IsWindowBackdropTranslucent(const BrowserWindowInterface* browser) {
  if (!browser) return false;
  auto it = BackdropMap().find(browser);
  return it != BackdropMap().end() && it->second.translucent;
}

void SyncWindowBackdropAppearance(const BrowserWindowInterface* browser,
                                  std::optional<bool> forced_dark) {
  if (!browser) return;
  auto it = BackdropMap().find(browser);
  if (it == BackdropMap().end()) return;
  it->second.forced_dark = forced_dark;
  if (it->second.translucent && it->second.hwnd) ApplyImmersiveDarkMode(it->second.hwnd, forced_dark);
}

uint64_t RegisterWindowBackdropChangedCallback(const BrowserWindowInterface* browser,
                                               base::RepeatingClosure callback) {
  if (!browser || !callback) return 0;
  const uint64_t token = g_next_backdrop_token++;
  CallbackMap()[browser].emplace_back(token, std::move(callback));
  return token;
}

void UnregisterWindowBackdropChangedCallback(const BrowserWindowInterface* browser, uint64_t token) {
  if (!browser || token == 0) return;
  auto it = CallbackMap().find(browser);
  if (it == CallbackMap().end()) return;
  auto& list = it->second;
  list.erase(std::remove_if(list.begin(), list.end(),
                            [token](const CallbackEntry& e) { return e.first == token; }),
             list.end());
  if (list.empty()) CallbackMap().erase(it);
}

}  // namespace zan
