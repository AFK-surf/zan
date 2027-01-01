#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UI_LANGUAGE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UI_LANGUAGE_POLICY_H_

#include <optional>
#include <string_view>

namespace zan {

// Pure C++20 policy for Zan's persisted UI language preference
// (`zan.ui_language` in Chromium Local State, shared across all profiles,
// windows, incognito windows, and independent remote GPU prompt surfaces).
// Zero Chromium header dependencies so it compiles cleanly offline with strict
// warnings and sanitizers.

inline constexpr char kUiLanguagePref[] = "zan.ui_language";

inline constexpr std::string_view kUiLanguageAuto = "auto";
inline constexpr std::string_view kUiLanguageEn = "en";
inline constexpr std::string_view kUiLanguageZhHans = "zh-Hans";

namespace ui_language_detail {

constexpr char AsciiLower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

constexpr bool AsciiEqualsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
  }
  return true;
}

constexpr std::string_view TrimAsciiWhitespace(std::string_view s) {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' ||
          s.front() == '\n')) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' ||
          s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

}  // namespace ui_language_detail

// Normalizes stored or external UI language tags to one of the three canonical
// wire values ("auto", "en", "zh-Hans"). Unknown or malformed values always
// fall back to "auto".
constexpr std::string_view NormalizeUiLanguage(std::string_view raw) {
  const std::string_view trimmed = ui_language_detail::TrimAsciiWhitespace(raw);
  if (ui_language_detail::AsciiEqualsIgnoreCase(trimmed, "en")) {
    return kUiLanguageEn;
  }
  if (ui_language_detail::AsciiEqualsIgnoreCase(trimmed, "zh-Hans") ||
      ui_language_detail::AsciiEqualsIgnoreCase(trimmed, "zh_Hans") ||
      ui_language_detail::AsciiEqualsIgnoreCase(trimmed, "zh") ||
      ui_language_detail::AsciiEqualsIgnoreCase(trimmed, "zh-CN") ||
      ui_language_detail::AsciiEqualsIgnoreCase(trimmed, "zh_CN")) {
    return kUiLanguageZhHans;
  }
  return kUiLanguageAuto;
}

// Strict validator for the `setUiLanguage` RPC: only canonical values are
// accepted.
constexpr bool ShouldAcceptSetUiLanguage(std::string_view raw) {
  return raw == kUiLanguageAuto || raw == kUiLanguageEn ||
         raw == kUiLanguageZhHans;
}

// Pure read resolution: falls back to "auto" when Local State or the pref is
// unavailable, otherwise normalizes the stored string.
constexpr std::string_view ResolveUiLanguageRead(bool pref_available,
                                                 std::string_view stored) {
  return pref_available ? NormalizeUiLanguage(stored) : kUiLanguageAuto;
}

// Pure write resolution: returns the canonical value to persist only when Local
// State has the pref registered and the requested value is strictly canonical.
constexpr std::optional<std::string_view> ResolveUiLanguageWrite(
    bool pref_available,
    std::string_view requested) {
  if (!pref_available || !ShouldAcceptSetUiLanguage(requested)) {
    return std::nullopt;
  }
  return requested;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_UI_LANGUAGE_POLICY_H_
