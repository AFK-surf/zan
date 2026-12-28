#include "chrome/browser/ui/zan/zan_custom_shortcuts.h"

#include <set>
#include <utility>

#include "base/no_destructor.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/app/chrome_command_ids.h"
#include "components/prefs/pref_service.h"

namespace zan {

namespace {

constexpr bool kIsMacPlatform =
#if BUILDFLAG(IS_MAC)
    true;
#else
    false;
#endif

std::vector<CustomShortcutOverride>& ActiveOverrides() {
  static base::NoDestructor<std::vector<CustomShortcutOverride>> overrides;
  return *overrides;
}

std::set<uintptr_t>& RecordingOwners() {
  static base::NoDestructor<std::set<uintptr_t>> owners;
  return *owners;
}

struct RepeatingClosureInvoker {
  base::RepeatingClosure cb;
  explicit operator bool() const { return static_cast<bool>(cb); }
  void operator()() const { cb.Run(); }
};

CustomShortcutsObserverTable<RepeatingClosureInvoker>& ChangedCallbacks() {
  static base::NoDestructor<
      CustomShortcutsObserverTable<RepeatingClosureInvoker>>
      callbacks;
  return *callbacks;
}

void NotifyChangedCallbacks() {
  ChangedCallbacks().Notify();
}

}  // namespace

int CustomShortcutCommandToIdc(CustomShortcutCommand cmd) {
  switch (cmd) {
    case CustomShortcutCommand::kFocusAddressBar: return IDC_FOCUS_LOCATION;
    case CustomShortcutCommand::kNewTab: return IDC_NEW_TAB;
    case CustomShortcutCommand::kCloseTab: return IDC_CLOSE_TAB;
    case CustomShortcutCommand::kReopenClosedTab: return IDC_RESTORE_TAB;
    case CustomShortcutCommand::kReload: return IDC_RELOAD;
    case CustomShortcutCommand::kBack: return IDC_BACK;
    case CustomShortcutCommand::kForward: return IDC_FORWARD;
    case CustomShortcutCommand::kSearchTabs: return IDC_TAB_SEARCH;
    case CustomShortcutCommand::kToggleSidebar: return IDC_TOGGLE_VERTICAL_TABS;
    case CustomShortcutCommand::kSavePage: return IDC_SAVE_PAGE;
    case CustomShortcutCommand::kFindInPage: return IDC_FIND;
    case CustomShortcutCommand::kSettings: return IDC_OPTIONS;
    case CustomShortcutCommand::kDevTools: return IDC_DEV_TOOLS_TOGGLE;
    case CustomShortcutCommand::kCount: return 0;
  }
  return 0;
}

std::optional<CustomShortcutCommand> IdcToCustomShortcutCommand(int command_id) {
  switch (command_id) {
    case IDC_FOCUS_LOCATION: return CustomShortcutCommand::kFocusAddressBar;
    case IDC_NEW_TAB: return CustomShortcutCommand::kNewTab;
    case IDC_CLOSE_TAB: return CustomShortcutCommand::kCloseTab;
    case IDC_RESTORE_TAB: return CustomShortcutCommand::kReopenClosedTab;
    case IDC_RELOAD: return CustomShortcutCommand::kReload;
    case IDC_BACK: return CustomShortcutCommand::kBack;
    case IDC_FORWARD: return CustomShortcutCommand::kForward;
    case IDC_TAB_SEARCH: return CustomShortcutCommand::kSearchTabs;
    case IDC_TOGGLE_VERTICAL_TABS: return CustomShortcutCommand::kToggleSidebar;
    case IDC_SAVE_PAGE: return CustomShortcutCommand::kSavePage;
    case IDC_FIND: return CustomShortcutCommand::kFindInPage;
    case IDC_OPTIONS: return CustomShortcutCommand::kSettings;
    case IDC_DEV_TOOLS_TOGGLE: return CustomShortcutCommand::kDevTools;
    default: return std::nullopt;
  }
}

void SyncCustomShortcutsFromPrefs(const PrefService* local_state) {
  std::vector<std::pair<std::string, std::string>> raw_entries;
  if (local_state && local_state->FindPreference(kCustomShortcutsPref)) {
    const base::DictValue& dict = local_state->GetDict(kCustomShortcutsPref);
    for (const auto [key, value] : dict) {
      if (value.is_string()) {
        raw_entries.emplace_back(key, value.GetString());
      }
    }
  }
  std::vector<CustomShortcutOverride> sanitized =
      SanitizeCustomShortcuts(raw_entries, kIsMacPlatform);
  if (ActiveOverrides() == sanitized) {
    return;
  }
  ActiveOverrides() = std::move(sanitized);
  NotifyChangedCallbacks();
}

std::vector<CustomShortcutOverride> GetActiveCustomShortcutOverrides() {
  return ActiveOverrides();
}

void SetActiveCustomShortcutOverrides(
    std::vector<CustomShortcutOverride> overrides) {
  if (ActiveOverrides() == overrides) {
    return;
  }
  ActiveOverrides() = std::move(overrides);
  NotifyChangedCallbacks();
}

std::vector<CustomAcceleratorBinding> GetActiveCustomAcceleratorBindings() {
  std::vector<CustomAcceleratorBinding> out;
  for (const auto& b :
       GetCustomBindingsToRegister(ActiveOverrides(), kIsMacPlatform)) {
    const int idc = CustomShortcutCommandToIdc(b.command);
    if (b.vkey != 0 && idc != 0) {
      out.push_back(CustomAcceleratorBinding{b.vkey, b.mods, idc});
    }
  }
  return out;
}

std::vector<CustomAcceleratorBinding> GetDisplacedDefaultAcceleratorBindings() {
  std::vector<CustomAcceleratorBinding> out;
  for (const auto& b :
       GetDisplacedDefaultBindings(ActiveOverrides(), kIsMacPlatform)) {
    const int idc = CustomShortcutCommandToIdc(b.command);
    if (b.vkey != 0 && idc != 0) {
      out.push_back(CustomAcceleratorBinding{b.vkey, b.mods, idc});
    }
  }
  return out;
}

ResolvedCustomShortcutCommand ResolveCustomShortcutKeyEvent(int vkey,
                                                            bool shift,
                                                            bool ctrl,
                                                            bool alt,
                                                            bool cmd) {
  const CustomShortcutResolution res = ResolveCustomShortcut(
      ActiveOverrides(), kIsMacPlatform, vkey, shift, ctrl, alt, cmd);
  if (res.kind == CustomShortcutResolutionKind::kNotOverridden) {
    return {};
  }
  return ResolvedCustomShortcutCommand{
      res.kind, CustomShortcutCommandToIdc(res.command),
      res.suppress_auto_repeat};
}

bool IsCustomShortcutDisplacedCommand(int command_id) {
  const auto cmd = IdcToCustomShortcutCommand(command_id);
  return cmd.has_value() && HasCustomOverrideForCommand(ActiveOverrides(), *cmd);
}

CustomShortcutChord GetEffectiveActiveShortcutChord(CustomShortcutCommand cmd) {
  return GetEffectiveShortcutChord(ActiveOverrides(), cmd, kIsMacPlatform);
}

void SetShortcutRecordingActive(uintptr_t owner_token, bool active) {
  if (owner_token == 0) {
    return;
  }
  if (active) {
    RecordingOwners().insert(owner_token);
  } else {
    RecordingOwners().erase(owner_token);
  }
}

bool IsShortcutRecordingActive() {
  return !RecordingOwners().empty();
}

uint64_t RegisterCustomShortcutsChangedCallback(base::RepeatingClosure cb) {
  return ChangedCallbacks().Register(RepeatingClosureInvoker{std::move(cb)});
}

void UnregisterCustomShortcutsChangedCallback(uint64_t token) {
  ChangedCallbacks().Unregister(token);
}

CustomShortcutsSubscription SubscribeCustomShortcutsChanged(
    base::RepeatingClosure cb) {
  return CustomShortcutsSubscription(
      RegisterCustomShortcutsChangedCallback(std::move(cb)));
}

}  // namespace zan
