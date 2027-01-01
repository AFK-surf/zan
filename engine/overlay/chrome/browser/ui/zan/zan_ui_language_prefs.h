#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UI_LANGUAGE_PREFS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UI_LANGUAGE_PREFS_H_

#include <string>
#include <string_view>

#include "chrome/browser/ui/zan/zan_ui_language_policy.h"
#include "components/prefs/pref_service.h"

namespace zan {

inline std::string_view ReadUiLanguageFromLocalState(
    const PrefService* local_state) {
  const bool available =
      local_state && local_state->FindPreference(kUiLanguagePref);
  return ResolveUiLanguageRead(
      available, available ? local_state->GetString(kUiLanguagePref)
                           : std::string_view{});
}

inline bool WriteUiLanguageToLocalState(PrefService* local_state,
                                        std::string_view value) {
  const bool available =
      local_state && local_state->FindPreference(kUiLanguagePref);
  const auto resolved = ResolveUiLanguageWrite(available, value);
  if (!resolved) {
    return false;
  }
  local_state->SetString(kUiLanguagePref, std::string(*resolved));
  return true;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_UI_LANGUAGE_PREFS_H_
