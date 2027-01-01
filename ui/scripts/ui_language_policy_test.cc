// Pure C++20 offline unit tests for `zan_ui_language_policy.h`.
// Compile with clang++ -std=c++20 -Wall -Wextra -Werror -Wunsafe-buffer-usage
// or g++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined.

#include "chrome/browser/ui/zan/zan_ui_language_policy.h"

#include <cstdlib>
#include <iostream>
#include <optional>
#include <string_view>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
  if (!cond) {
    std::cerr << "FAIL ui_language_policy_test.cc:" << line << ": " << expr
              << '\n';
    ++g_failures;
  }
}

#define EXPECT(expr) Expect((expr), #expr, __LINE__)

void TestNormalizeUiLanguage() {
  // Canonical values
  EXPECT(zan::NormalizeUiLanguage("auto") == "auto");
  EXPECT(zan::NormalizeUiLanguage("en") == "en");
  EXPECT(zan::NormalizeUiLanguage("zh-Hans") == "zh-Hans");

  // Case-insensitive & whitespace-trimmed variants
  EXPECT(zan::NormalizeUiLanguage("AUTO") == "auto");
  EXPECT(zan::NormalizeUiLanguage("  En \t\n") == "en");
  EXPECT(zan::NormalizeUiLanguage("EN") == "en");
  EXPECT(zan::NormalizeUiLanguage("zh") == "zh-Hans");
  EXPECT(zan::NormalizeUiLanguage("ZH") == "zh-Hans");
  EXPECT(zan::NormalizeUiLanguage("zh_CN") == "zh-Hans");
  EXPECT(zan::NormalizeUiLanguage("zh-CN") == "zh-Hans");
  EXPECT(zan::NormalizeUiLanguage("zh-cn") == "zh-Hans");
  EXPECT(zan::NormalizeUiLanguage("zh_cn") == "zh-Hans");
  EXPECT(zan::NormalizeUiLanguage("ZH-HANS") == "zh-Hans");
  EXPECT(zan::NormalizeUiLanguage("  zh_Hans ") == "zh-Hans");

  // Invalid / unknown / empty values fall back to "auto"
  EXPECT(zan::NormalizeUiLanguage("") == "auto");
  EXPECT(zan::NormalizeUiLanguage("   ") == "auto");
  EXPECT(zan::NormalizeUiLanguage("en-US") == "auto");
  EXPECT(zan::NormalizeUiLanguage("fr") == "auto");
  EXPECT(zan::NormalizeUiLanguage("ja") == "auto");
  EXPECT(zan::NormalizeUiLanguage("zh-Hant") == "auto");
  EXPECT(zan::NormalizeUiLanguage("zh-Hans-CN") == "auto");
  EXPECT(zan::NormalizeUiLanguage("auto;rm -rf") == "auto");
}

void TestShouldAcceptSetUiLanguage() {
  EXPECT(zan::ShouldAcceptSetUiLanguage("auto"));
  EXPECT(zan::ShouldAcceptSetUiLanguage("en"));
  EXPECT(zan::ShouldAcceptSetUiLanguage("zh-Hans"));

  // Strict RPC contract: variants/case/whitespace/unknowns are rejected
  EXPECT(!zan::ShouldAcceptSetUiLanguage(""));
  EXPECT(!zan::ShouldAcceptSetUiLanguage("Auto"));
  EXPECT(!zan::ShouldAcceptSetUiLanguage("EN"));
  EXPECT(!zan::ShouldAcceptSetUiLanguage("zh"));
  EXPECT(!zan::ShouldAcceptSetUiLanguage("zh-CN"));
  EXPECT(!zan::ShouldAcceptSetUiLanguage("zh_CN"));
  EXPECT(!zan::ShouldAcceptSetUiLanguage("zh-hans"));
  EXPECT(!zan::ShouldAcceptSetUiLanguage(" en "));
  EXPECT(!zan::ShouldAcceptSetUiLanguage("fr"));
}

void TestResolveUiLanguageReadWrite() {
  // Unavailable Local State / unregistered pref degrades safely to "auto".
  EXPECT(zan::ResolveUiLanguageRead(/*pref_available=*/false, "en") == "auto");
  EXPECT(zan::ResolveUiLanguageRead(/*pref_available=*/false, "zh-Hans") ==
         "auto");
  EXPECT(zan::ResolveUiLanguageWrite(/*pref_available=*/false, "en") ==
         std::nullopt);
  EXPECT(zan::ResolveUiLanguageWrite(/*pref_available=*/false, "zh-Hans") ==
         std::nullopt);

  // Available pref normalizes legacy/dirty stored values on read.
  EXPECT(zan::ResolveUiLanguageRead(/*pref_available=*/true, "zh_CN") ==
         "zh-Hans");
  EXPECT(zan::ResolveUiLanguageRead(/*pref_available=*/true, "corrupted") ==
         "auto");
  EXPECT(zan::ResolveUiLanguageRead(/*pref_available=*/true, "en") == "en");

  // Available pref strictly validates writes.
  EXPECT(zan::ResolveUiLanguageWrite(/*pref_available=*/true, "zh-CN") ==
         std::nullopt);
  EXPECT(zan::ResolveUiLanguageWrite(/*pref_available=*/true, "fr") ==
         std::nullopt);
  EXPECT(zan::ResolveUiLanguageWrite(/*pref_available=*/true, "zh-Hans") ==
         std::optional<std::string_view>("zh-Hans"));
  EXPECT(zan::ResolveUiLanguageWrite(/*pref_available=*/true, "en") ==
         std::optional<std::string_view>("en"));
  EXPECT(zan::ResolveUiLanguageWrite(/*pref_available=*/true, "auto") ==
         std::optional<std::string_view>("auto"));
}

}  // namespace

int main() {
  TestNormalizeUiLanguage();
  TestShouldAcceptSetUiLanguage();
  TestResolveUiLanguageReadWrite();
  if (g_failures != 0) {
    std::cerr << g_failures << " failure(s) in ui_language_policy_test\n";
    return EXIT_FAILURE;
  }
  std::cout << "ui_language_policy_test: ALL PASS\n";
  return EXIT_SUCCESS;
}
