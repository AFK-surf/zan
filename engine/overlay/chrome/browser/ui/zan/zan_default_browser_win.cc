#include "chrome/browser/ui/zan/zan_default_browser_platform.h"

#include <windows.h>

#include <objbase.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/lazy_thread_pool_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/single_thread_task_runner_thread_mode.h"
#include "base/task/task_traits.h"
#include "base/win/default_apps_util.h"
#include "base/win/registry.h"
#include "base/win/scoped_co_mem.h"
#include "base/win/scoped_com_initializer.h"
#include "base/win/windows_version.h"

namespace zan {
namespace {

base::LazyThreadPoolCOMSTATaskRunner g_win_default_browser_runner =
    LAZY_COM_STA_TASK_RUNNER_INITIALIZER(
        base::TaskTraits(base::MayBlock(),
                         base::TaskPriority::USER_VISIBLE,
                         base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN),
        base::SingleThreadTaskRunnerThreadMode::SHARED);

struct WinZanRegistration {
  WinDefaultBrowserRegistration scope =
      WinDefaultBrowserRegistration::kUnregistered;
  std::wstring http_prog_id;
  std::wstring https_prog_id;
};

bool ReadZanRegistrationInHive(HKEY hive,
                               std::wstring* http_prog_id_out,
                               std::wstring* https_prog_id_out) {
  base::win::RegKey reg_apps(hive, L"Software\\RegisteredApplications",
                             KEY_QUERY_VALUE);
  std::wstring caps_path;
  if (!reg_apps.Valid() ||
      reg_apps.ReadValue(kZanWinRegisteredAppName, &caps_path) !=
          ERROR_SUCCESS ||
      caps_path.empty()) {
    return false;
  }
  const std::wstring assoc_path = caps_path + L"\\URLAssociations";
  base::win::RegKey assoc_key(hive, assoc_path.c_str(), KEY_QUERY_VALUE);
  std::wstring http_prog;
  std::wstring https_prog;
  if (!assoc_key.Valid() ||
      assoc_key.ReadValue(L"http", &http_prog) != ERROR_SUCCESS ||
      assoc_key.ReadValue(L"https", &https_prog) != ERROR_SUCCESS ||
      !IsValidZanWinUrlAssociations(http_prog, https_prog)) {
    return false;
  }
  *http_prog_id_out = std::move(http_prog);
  *https_prog_id_out = std::move(https_prog);
  return true;
}

WinZanRegistration ReadWinZanRegistration() {
  std::wstring hkcu_http;
  std::wstring hkcu_https;
  std::wstring hklm_http;
  std::wstring hklm_https;
  const bool has_hkcu =
      ReadZanRegistrationInHive(HKEY_CURRENT_USER, &hkcu_http, &hkcu_https);
  const bool has_hklm =
      ReadZanRegistrationInHive(HKEY_LOCAL_MACHINE, &hklm_http, &hklm_https);
  WinZanRegistration reg;
  reg.scope = ResolveWinDefaultBrowserRegistration(has_hkcu, has_hklm);
  if (reg.scope == WinDefaultBrowserRegistration::kPerUser) {
    reg.http_prog_id = std::move(hkcu_http);
    reg.https_prog_id = std::move(hkcu_https);
  } else if (reg.scope == WinDefaultBrowserRegistration::kPerMachine) {
    reg.http_prog_id = std::move(hklm_http);
    reg.https_prog_id = std::move(hklm_https);
  }
  return reg;
}

DefaultBrowserProbeResult SetDefaultBrowserBlockingWin() {
  const DefaultBrowserProbeResult before = ProbeDefaultBrowserBlocking();
  if (before == DefaultBrowserProbeResult::kIsDefault) {
    return before;
  }
  // Open Windows Default Apps for Zan's installer-registered identity without
  // invoking Chromium's ShellUtil::RegisterChromeBrowser (which would register
  // ChromiumHTM pointing at a versioned chrome.exe instead of ZanLauncher.exe)
  // or OpenSystemSettingsHelper's process-wide singleton.
  const WinZanRegistration reg = ReadWinZanRegistration();
  bool launched = false;
  if (reg.scope != WinDefaultBrowserRegistration::kUnregistered &&
      base::win::GetVersion() >= base::win::Version::WIN11) {
    launched = base::win::LaunchSettingsDefaultApps(
        kZanWinRegisteredAppName,
        reg.scope == WinDefaultBrowserRegistration::kPerUser);
  }
  if (!launched) {
    launched = base::win::LaunchDefaultAppsSettingsModernDialog(L"http");
  }
  if (!launched) {
    return DefaultBrowserProbeResult::kUnknown;
  }
  return ProbeDefaultBrowserBlocking();
}

}  // namespace

DefaultBrowserProbeResult ProbeDefaultBrowserBlocking() {
  // Declare `com_init` before `registration` so the COM interface releases
  // before `CoUninitialize()` runs if fallback initialization was needed.
  std::optional<base::win::ScopedCOMInitializer> com_init;
  Microsoft::WRL::ComPtr<IApplicationAssociationRegistration> registration;
  HRESULT hr = ::SHCreateAssociationRegistration(IID_PPV_ARGS(&registration));
  if (hr == CO_E_NOTINITIALIZED) {
    com_init.emplace();
    if (com_init->Succeeded()) {
      hr = ::SHCreateAssociationRegistration(IID_PPV_ARGS(&registration));
    }
  }
  if (FAILED(hr) || !registration) {
    return DefaultBrowserProbeResult::kUnknown;
  }

  base::win::ScopedCoMem<wchar_t> http_app;
  base::win::ScopedCoMem<wchar_t> https_app;
  const HRESULT hr_http = registration->QueryCurrentDefault(
      L"http", AT_URLPROTOCOL, AL_EFFECTIVE, &http_app);
  const HRESULT hr_https = registration->QueryCurrentDefault(
      L"https", AT_URLPROTOCOL, AL_EFFECTIVE, &https_app);
  const bool http_ok = SUCCEEDED(hr_http) && http_app.get() != nullptr;
  const bool https_ok = SUCCEEDED(hr_https) && https_app.get() != nullptr;
  const WinZanRegistration reg = ReadWinZanRegistration();
  return ClassifyWinDefaultBrowserProgIds({
      .com_ready = true,
      .http_ok = http_ok,
      .http_prog_id = http_ok ? std::wstring_view(http_app.get())
                              : std::wstring_view(),
      .https_ok = https_ok,
      .https_prog_id = https_ok ? std::wstring_view(https_app.get())
                                : std::wstring_view(),
      .expected_http_prog_id = reg.http_prog_id,
      .expected_https_prog_id = reg.https_prog_id,
  });
}

bool StartDefaultBrowserCheck(
    base::OnceCallback<void(DefaultBrowserProbeResult)> callback) {
  return g_win_default_browser_runner.Get()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&ProbeDefaultBrowserBlocking),
      std::move(callback));
}

bool StartDefaultBrowserSet(
    base::OnceCallback<void(DefaultBrowserProbeResult)> callback) {
  return g_win_default_browser_runner.Get()->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&SetDefaultBrowserBlockingWin),
      std::move(callback));
}

}  // namespace zan
