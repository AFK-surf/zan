#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_JUMPLIST_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_JUMPLIST_POLICY_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_win_identity_policy.h"

namespace zan {

inline constexpr char kZanNewTabSwitch[] = "zan-new-tab";
inline constexpr char kZanWinNewWindowSwitch[] = "new-window";
inline constexpr char kZanWinIncognitoSwitch[] = "incognito";

// Verified against chrome_exe.rc / chrome_icon_resources_win.h (!GOOGLE_CHROME).
inline constexpr int kZanWinStandaloneIconIndex = 0;
inline constexpr int kZanWinChromiumAppIconIndex = 0;
inline constexpr int kZanWinChromiumIncognitoIconIndex = 2;
inline constexpr int kZanWinChromiumIsolatedIconIndex = 5;

enum class WinJumpListIncognitoPolicy { kEnabled, kDisabled, kForced };
enum class WinJumpListIncognitoKind { kNone, kStandard, kEnterprise };
enum class WinJumpListTaskKind {
  kNewTab, kNewWindow, kNewIncognitoWindow, kNewIsolatedWindow,
};
enum class WinNewTabLaunchAction { kReuseExistingWindow, kNormalStartup };
enum class WinJumpListOwnerMode { kUnset, kRegular, kClearedByNonRegular };
enum class WinJumpListNewTabStep { kAbort, kDispatchedToShell, kFallbackAddTab };

struct WinJumpListTaskIcon { std::wstring path; int index = 0; };
struct WinJumpListTaskSpec {
  WinJumpListTaskKind kind = WinJumpListTaskKind::kNewTab;
  std::string cli_switch;
  WinJumpListTaskIcon icon;
};
struct WinJumpListOwnerState {
  uint64_t generation = 0;
  WinJumpListOwnerMode mode = WinJumpListOwnerMode::kUnset;
  std::wstring active_profile_path;
  uintptr_t active_host_token = 0;
};
struct WinJumpListOwnerTransition {
  uint64_t generation = 0;
  bool changed = false;
  bool should_refresh_new_owner = false;
  bool should_clear_shared_jumplist = false;
};

namespace internal {
constexpr wchar_t AsciiLowerWide(wchar_t ch) {
  return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch - L'A' + L'a') : ch;
}
constexpr char AsciiLowerNarrow(char ch) {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}
inline bool AsciiEqualsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (AsciiLowerNarrow(a[i]) != AsciiLowerNarrow(b[i])) return false;
  }
  return true;
}
inline bool WinPathEqualsIgnoreCase(std::wstring_view a, std::wstring_view b) {
  a = TrimTrailingWinSeps(a);
  b = TrimTrailingWinSeps(b);
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const wchar_t ca = IsWinPathSep(a[i]) ? L'\\' : AsciiLowerWide(a[i]);
    const wchar_t cb = IsWinPathSep(b[i]) ? L'\\' : AsciiLowerWide(b[i]);
    if (ca != cb) return false;
  }
  return true;
}
}  // namespace internal

inline std::wstring ResolveWinJumpListAppId(std::wstring_view base_app_id) {
  return base_app_id.empty() ? std::wstring(kZanWinAppUserModelId)
                             : std::wstring(base_app_id);
}

// Production ZanLauncher passes `--user-data-dir="%LOCALAPPDATA%\Zan\User Data"`.
inline std::wstring ResolveZanDefaultUserDataDir(std::wstring_view local_app_data) {
  local_app_data = internal::TrimTrailingWinSeps(local_app_data);
  return local_app_data.empty() ? std::wstring()
                                : std::wstring(local_app_data) + L"\\Zan\\User Data";
}

inline bool IsSharedJumpListAllowedForUserDataDir(
    bool has_explicit_user_data_dir_switch,
    std::wstring_view active_user_data_dir,
    std::wstring_view zan_default_user_data_dir) {
  if (!has_explicit_user_data_dir_switch) return true;
  if (active_user_data_dir.empty() || zan_default_user_data_dir.empty()) return false;
  return internal::WinPathEqualsIgnoreCase(active_user_data_dir,
                                           zan_default_user_data_dir);
}

inline bool ShouldProfileUpdateSharedJumpList(
    std::wstring_view profile_path, std::wstring_view last_used_profile_path,
    bool has_profile_manager, bool is_regular_profile) {
  if (!has_profile_manager || !is_regular_profile || profile_path.empty() ||
      last_used_profile_path.empty()) {
    return false;
  }
  return internal::WinPathEqualsIgnoreCase(profile_path, last_used_profile_path);
}

inline WinJumpListOwnerTransition AdvanceWinJumpListOwner(
    WinJumpListOwnerState& state, uintptr_t host_token, bool is_host_activation,
    std::wstring_view new_profile_path, bool has_profile_manager,
    bool is_regular_profile) {
  WinJumpListOwnerTransition out{state.generation, false, false, false};
  if (!is_host_activation) {
    if (host_token == 0 || state.active_host_token == 0 ||
        state.active_host_token != host_token) {
      return out;
    }
  } else {
    state.active_host_token = host_token;
  }
  if (!has_profile_manager || !is_regular_profile || new_profile_path.empty()) {
    if (state.mode != WinJumpListOwnerMode::kClearedByNonRegular ||
        state.generation == 0) {
      ++state.generation;
      state.mode = WinJumpListOwnerMode::kClearedByNonRegular;
      state.active_profile_path.clear();
      return {state.generation, true, false, true};
    }
    return out;
  }
  if (state.mode == WinJumpListOwnerMode::kRegular &&
      internal::WinPathEqualsIgnoreCase(state.active_profile_path, new_profile_path)) {
    return out;
  }
  ++state.generation;
  state.mode = WinJumpListOwnerMode::kRegular;
  state.active_profile_path = std::wstring(new_profile_path);
  return {state.generation, true, true, false};
}

inline uint64_t TryClaimSharedJumpListUpdate(
    WinJumpListOwnerState& state, std::wstring_view profile_path,
    std::wstring_view last_used_profile_path, bool has_profile_manager,
    bool is_regular_profile) {
  if (!has_profile_manager || !is_regular_profile || profile_path.empty() ||
      state.mode == WinJumpListOwnerMode::kClearedByNonRegular) {
    return 0;
  }
  if (state.mode == WinJumpListOwnerMode::kRegular) {
    return internal::WinPathEqualsIgnoreCase(profile_path, state.active_profile_path)
               ? state.generation : 0;
  }
  if (!ShouldProfileUpdateSharedJumpList(profile_path, last_used_profile_path,
                                         has_profile_manager, is_regular_profile)) {
    return 0;
  }
  ++state.generation;
  state.mode = WinJumpListOwnerMode::kRegular;
  state.active_profile_path = std::wstring(profile_path);
  return state.generation;
}

constexpr bool CanCommitSharedJumpListGeneration(uint64_t task_generation,
                                                 uint64_t current_generation) {
  return task_generation != 0 && task_generation == current_generation;
}

inline bool ShouldRunDeferredJumpListRefresh(
    uint64_t pending_generation, uint64_t current_generation,
    const WinJumpListOwnerState& state, std::wstring_view profile_path) {
  return CanCommitSharedJumpListGeneration(pending_generation, current_generation) &&
         state.mode == WinJumpListOwnerMode::kRegular && !profile_path.empty() &&
         internal::WinPathEqualsIgnoreCase(state.active_profile_path, profile_path);
}

// When true, ProcessNotifications must bypass ordinary early-returns (skip and
// first-tab-close SyncWithHistory return) so a post-clear rebuild finishes.
constexpr bool ShouldContinueForcedJumpListRebuild(uint64_t active_refresh_gen,
                                                   uint64_t current_generation) {
  return CanCommitSharedJumpListGeneration(active_refresh_gen, current_generation);
}

inline std::wstring ResolveWinJumpListExecutablePath(std::wstring_view exe_path,
                                                     bool launcher_exists) {
  if (launcher_exists) {
    const WinLauncherPaths paths = ResolveWinLauncherPaths(exe_path);
    if (!paths.launcher_exe.empty()) return paths.launcher_exe;
  }
  return std::wstring(exe_path);
}

inline WinJumpListTaskIcon ResolveWinJumpListTaskIcon(
    WinJumpListTaskKind kind, std::wstring_view chrome_exe_path,
    bool zan_ico_exists, int app_icon_index = kZanWinChromiumAppIconIndex,
    int incognito_icon_index = kZanWinChromiumIncognitoIconIndex,
    int isolated_icon_index = kZanWinChromiumIsolatedIconIndex) {
  if (kind == WinJumpListTaskKind::kNewTab ||
      kind == WinJumpListTaskKind::kNewWindow) {
    if (zan_ico_exists) {
      const WinLauncherPaths paths = ResolveWinLauncherPaths(chrome_exe_path);
      if (!paths.icon_ico.empty()) return {paths.icon_ico, kZanWinStandaloneIconIndex};
    }
    return {std::wstring(chrome_exe_path), app_icon_index};
  }
  return {std::wstring(chrome_exe_path),
          kind == WinJumpListTaskKind::kNewIsolatedWindow ? isolated_icon_index
                                                          : incognito_icon_index};
}

inline std::vector<WinJumpListTaskSpec> BuildWinJumpListTasks(
    std::wstring_view chrome_exe_path, bool zan_ico_exists,
    WinJumpListIncognitoPolicy incognito_policy,
    WinJumpListIncognitoKind incognito_kind,
    int app_icon_index = kZanWinChromiumAppIconIndex,
    int incognito_icon_index = kZanWinChromiumIncognitoIconIndex,
    int isolated_icon_index = kZanWinChromiumIsolatedIconIndex) {
  std::vector<WinJumpListTaskSpec> tasks;
  if (chrome_exe_path.empty()) return tasks;
  auto add_task = [&](WinJumpListTaskKind kind, const char* sw) {
    tasks.push_back(WinJumpListTaskSpec{
        kind, sw,
        ResolveWinJumpListTaskIcon(kind, chrome_exe_path, zan_ico_exists,
                                   app_icon_index, incognito_icon_index,
                                   isolated_icon_index)});
  };
  if (incognito_policy != WinJumpListIncognitoPolicy::kForced) {
    add_task(WinJumpListTaskKind::kNewTab, kZanNewTabSwitch);
    add_task(WinJumpListTaskKind::kNewWindow, kZanWinNewWindowSwitch);
  }
  if (incognito_policy != WinJumpListIncognitoPolicy::kDisabled) {
    if (incognito_kind == WinJumpListIncognitoKind::kEnterprise) {
      add_task(WinJumpListTaskKind::kNewIsolatedWindow, kZanWinIncognitoSwitch);
    } else if (incognito_kind == WinJumpListIncognitoKind::kStandard) {
      add_task(WinJumpListTaskKind::kNewIncognitoWindow, kZanWinIncognitoSwitch);
    }
  }
  return tasks;
}

inline bool IsZanNewTabSwitchArg(std::string_view arg) {
  if (arg.size() >= 2 && arg[0] == '-' && arg[1] == '-') {
    return internal::AsciiEqualsIgnoreCase(arg.substr(2), kZanNewTabSwitch);
  }
  return !arg.empty() && arg[0] == '/' &&
         internal::AsciiEqualsIgnoreCase(arg.substr(1), kZanNewTabSwitch);
}

inline bool HasZanNewTabSwitchInArgs(const std::vector<std::string_view>& args) {
  for (std::string_view arg : args) {
    if (arg == "--" || internal::AsciiEqualsIgnoreCase(arg, "--single-argument")) {
      return false;
    }
    if (IsZanNewTabSwitchArg(arg)) return true;
  }
  return false;
}

constexpr WinNewTabLaunchAction PlanWinNewTabLaunch(
    bool has_zan_new_tab_switch, bool is_process_startup,
    bool is_incognito_or_guest, bool has_existing_normal_browser,
    bool has_command_line_urls) {
  return (has_zan_new_tab_switch && !is_process_startup &&
          !is_incognito_or_guest && has_existing_normal_browser &&
          !has_command_line_urls)
             ? WinNewTabLaunchAction::kReuseExistingWindow
             : WinNewTabLaunchAction::kNormalStartup;
}

constexpr WinJumpListNewTabStep ResolveWinJumpListNewTabDispatch(
    bool present_alive_after_show, bool target_alive_after_show,
    bool target_visible_and_aligned, bool shell_handler_accepted) {
  if (!present_alive_after_show || !target_alive_after_show ||
      !target_visible_and_aligned) {
    return WinJumpListNewTabStep::kAbort;
  }
  return shell_handler_accepted ? WinJumpListNewTabStep::kDispatchedToShell
                                : WinJumpListNewTabStep::kFallbackAddTab;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_JUMPLIST_POLICY_H_
