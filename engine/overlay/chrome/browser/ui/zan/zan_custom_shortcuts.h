#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CUSTOM_SHORTCUTS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CUSTOM_SHORTCUTS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "chrome/browser/ui/zan/zan_custom_shortcuts_policy.h"

class PrefService;

namespace zan {

struct ResolvedCustomShortcutCommand {
  CustomShortcutResolutionKind kind =
      CustomShortcutResolutionKind::kNotOverridden;
  int command_id = 0;
  bool suppress_auto_repeat = false;
};

struct CustomAcceleratorBinding {
  int vkey = 0;
  unsigned mods = 0;
  int command_id = 0;
};

// Maps between Zan's pure CustomShortcutCommand enum and Chromium IDC_* IDs.
int CustomShortcutCommandToIdc(CustomShortcutCommand cmd);
std::optional<CustomShortcutCommand> IdcToCustomShortcutCommand(int command_id);

// Synchronizes the process-wide cached overrides from Local State PrefService
// (fail-open to defaults when `local_state` is null or corrupt) and notifies
// registered runtime observers (BrowserView FocusManagers, macOS main menu).
void SyncCustomShortcutsFromPrefs(const PrefService* local_state);

// Returns the currently active sanitized overrides (sorted by command order).
std::vector<CustomShortcutOverride> GetActiveCustomShortcutOverrides();

// Replaces active overrides directly (also used after mutating Local State)
// and notifies all registered runtime observers.
void SetActiveCustomShortcutOverrides(
    std::vector<CustomShortcutOverride> overrides);

// Returns all active non-empty custom bindings for FocusManager registration.
std::vector<CustomAcceleratorBinding> GetActiveCustomAcceleratorBindings();

// Returns all platform-default bindings currently displaced by custom overrides
// (remapped or cleared) so FocusManager/accelerator_table_ can unregister them.
std::vector<CustomAcceleratorBinding> GetDisplacedDefaultAcceleratorBindings();

// Resolves a pressed key event against active custom shortcut overrides.
ResolvedCustomShortcutCommand ResolveCustomShortcutKeyEvent(int vkey,
                                                            bool shift,
                                                            bool ctrl,
                                                            bool alt,
                                                            bool cmd);

// True if `command_id` is one of the customizable commands AND currently has
// an active custom override (remapped or cleared), meaning its stock default
// binding should be suppressed.
bool IsCustomShortcutDisplacedCommand(int command_id);

// Returns the effective chord (custom override or platform default) for `cmd`.
CustomShortcutChord GetEffectiveActiveShortcutChord(CustomShortcutCommand cmd);

// Recording-mode suppression: while any Settings shortcut recorder is waiting
// for keys, browser shortcut interceptors stand down. Tracked by opaque owner
// token (e.g. sidebar/overlay address) so closing/hiding always cleans up.
void SetShortcutRecordingActive(uintptr_t owner_token, bool active);
bool IsShortcutRecordingActive();

// Registers a callback invoked whenever active custom shortcuts change (live
// reload without browser restart). Prefer SubscribeCustomShortcutsChanged() so
// destruction deterministically unregisters the observer.
uint64_t RegisterCustomShortcutsChangedCallback(base::RepeatingClosure cb);
void UnregisterCustomShortcutsChangedCallback(uint64_t token);

using CustomShortcutsSubscription =
    ScopedShortcutToken<&UnregisterCustomShortcutsChangedCallback>;
CustomShortcutsSubscription SubscribeCustomShortcutsChanged(
    base::RepeatingClosure cb);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CUSTOM_SHORTCUTS_H_
