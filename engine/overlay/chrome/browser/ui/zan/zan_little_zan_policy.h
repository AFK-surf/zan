#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_

#include <string_view>
#include <utility>

namespace zan {

inline constexpr char kLittleZanExternalLinks[] =
    "zan.little_zan_external_links";
inline constexpr int kLittleZanBarHeight = 41;
inline constexpr int kLittleZanCommandId = 50114;

constexpr std::pair<int, int> LittleZanInsets(int width, bool right) {
  return {right ? 0 : width, right ? width : 0};
}

constexpr bool ValidLittleZanMenu(bool open, int height) {
  return open ? height > 0 && height <= 284 : height == 0;
}

// A user-selected menu action is independent of the external-link preference.
// Launchers must not turn a shortcut, search or custom protocol into a trusted
// HTTP navigation, even when Chromium resolves it to an HTTP URL.
enum class LittleZanSource { kMenu, kExternal, kIndirect };
constexpr bool AllowLittleZan(std::string_view scheme,
                              LittleZanSource source,
                              bool external_enabled) {
  return (scheme == "http" || scheme == "https") &&
         (source == LittleZanSource::kMenu ||
          (source == LittleZanSource::kExternal && external_enabled));
}

// Older Space records without an owner belong to the Default profile.
// A live WebContents cannot cross BrowserContexts.
constexpr bool LittleZanSpaceMatches(std::string_view profile,
                                     std::string_view owner,
                                     std::string_view id) {
  return !id.empty() && profile == (owner.empty() ? "Default" : owner);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_
