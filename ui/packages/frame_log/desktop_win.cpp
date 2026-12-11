#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include "desktop.hpp"
extern "C" void* mb_embed_view(int32_t sid);
extern "C" double zan_diag_display_hz(int sid) {
  if (!frame_log::slot(sid)) return 0;
  auto window = static_cast<HWND>(mb_embed_view(sid));
  if (!window) return 0;
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
  if (!monitor || !GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return 0;
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  return EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1
      ? mode.dmDisplayFrequency : 0;
}

namespace frame_log {
fs::path user_data_dir() {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  fs::path found;
  if (!argv) return found;
  for (int i = 1; i < argc; ++i) {
    std::wstring arg(argv[i]);
    if (arg == L"--") break;
    if (arg.compare(0, 16, L"--user-data-dir=") == 0) found = arg.substr(16);
  }
  LocalFree(argv);
  return found.is_absolute() ? found : fs::path();
}
std::string os_version() {
  using GetVersion = LONG (WINAPI*)(OSVERSIONINFOW*);
  auto get = reinterpret_cast<GetVersion>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
  OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  if (!get || get(&info) != 0) return "Windows";
  return "Windows " + std::to_string(info.dwMajorVersion) + "." + std::to_string(info.dwMinorVersion) +
         "." + std::to_string(info.dwBuildNumber);
}
fs::path choose_destination(int) {
  wchar_t name[32768] = L"Zan diagnostics.json";
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = GetActiveWindow();
  dialog.lpstrFile = name;
  dialog.nMaxFile = 32768;
  dialog.lpstrFilter = L"JSON files\0*.json\0\0";
  dialog.lpstrDefExt = L"json";
  dialog.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
  return GetSaveFileNameW(&dialog) ? fs::path(name) : fs::path();
}
bool save_atomically(const fs::path& path, const std::string& body) {
  wchar_t temp[MAX_PATH];
  if (!GetTempFileNameW(path.parent_path().c_str(), L"zan", 0, temp)) return false;
  HANDLE file = CreateFileW(temp, GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  DWORD wrote = 0;
  bool ok = file != INVALID_HANDLE_VALUE;
  if (ok) {
    ok = WriteFile(file, body.data(), static_cast<DWORD>(body.size()), &wrote, nullptr) && wrote == body.size();
    ok = CloseHandle(file) && ok;
  }
  if (ok) ok = MoveFileExW(temp, path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  if (!ok) DeleteFileW(temp);
  return ok;
}
}  // namespace frame_log
