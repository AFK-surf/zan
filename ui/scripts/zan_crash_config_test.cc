#include "chrome/browser/ui/zan/zan_crash_config.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>

namespace {

void TestJsonParsing() {
  // Full release metadata with nested engineBuild containing colliding keys.
  const std::string json = R"({
    "version": "0.5.13",
    "engineVersion": "0.5.13-r1",
    "hostSource": "r2",
    "platform": "darwin-arm64",
    "engineBuild": {
      "version": "9.9.9-nested",
      "engineVersion": "nested-engine",
      "crashUploadUrl": "https://evil.example/api/9/minidump/",
      "crashEnvironment": "nested-env",
      "arr": [1, true, false, null, {"version": "deep"}]
    },
    "crashUploadUrl": "https://sentry.example.com/api/42/minidump/?sentry_key=abc\u0026v=1",
    "crashEnvironment": "release"
  })";
  const zan::CrashVersionMeta meta = zan::ParseZanVersionJson(json);
  assert(meta.version == "0.5.13");
  assert(meta.engine_version == "0.5.13-r1");
  assert(meta.crash_upload_url ==
         "https://sentry.example.com/api/42/minidump/?sentry_key=abc&v=1");
  assert(meta.crash_environment == "release");

  // Escaped quotes, slashes, and backslashes.
  const std::string escaped =
      "{\"version\":\"0.5.13-beta\\\"1\\\\a\\/b\",\"crashEnvironment\":\"staging\"}";
  const zan::CrashVersionMeta esc_meta = zan::ParseZanVersionJson(escaped);
  assert(esc_meta.version == "0.5.13-beta\"1\\a/b");
  assert(esc_meta.crash_environment == "staging");
  assert(esc_meta.crash_upload_url.empty());

  // Local/dev metadata without crash fields.
  const zan::CrashVersionMeta dev_meta =
      zan::ParseZanVersionJson(R"({"version":"0.5.13","engineBuild":null})");
  assert(dev_meta.version == "0.5.13");
  assert(dev_meta.crash_upload_url.empty());
  assert(dev_meta.crash_environment.empty());

  // Malformed JSON returns empty struct without crashing.
  const zan::CrashVersionMeta bad_meta =
      zan::ParseZanVersionJson("{\"version\": \"1.0\", broken");
  assert(bad_meta.version.empty());
  assert(bad_meta.crash_upload_url.empty());

  // Trailing non-whitespace garbage after root object is rejected.
  const zan::CrashVersionMeta trailing_meta =
      zan::ParseZanVersionJson("{\"version\":\"1.0\"} trailing");
  assert(trailing_meta.version.empty());

  // Leading-zero numbers in JSON are rejected per RFC 8259.
  const zan::CrashVersionMeta lz_meta =
      zan::ParseZanVersionJson("{\"version\":\"1.0\",\"bad\":01}");
  assert(lz_meta.version.empty());
  const zan::CrashVersionMeta neg_lz_meta =
      zan::ParseZanVersionJson("{\"version\":\"1.0\",\"bad\":-01}");
  assert(neg_lz_meta.version.empty());
  // Valid zero and decimal numbers remain accepted.
  const zan::CrashVersionMeta zero_meta =
      zan::ParseZanVersionJson("{\"version\":\"1.0\",\"z\":0,\"d\":-0.5}");
  assert(zero_meta.version == "1.0");
}

void TestBundlePathResolution() {
  // macOS main process
  assert(zan::ResolveMacVersionJsonPathFromExe(
             "/Applications/Zan.app/Contents/MacOS/Chromium") ==
         "/Applications/Zan.app/Contents/Resources/zan-version.json");
  // macOS Helper process nested inside Frameworks
  assert(zan::ResolveMacVersionJsonPathFromExe(
             "/Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/"
             "Versions/159.0.8154.113/Helpers/Chromium Helper.app/Contents/MacOS/Chromium Helper") ==
         "/Applications/Zan.app/Contents/Resources/zan-version.json");
  // Non-bundle binary
  assert(zan::ResolveMacVersionJsonPathFromExe("/usr/local/bin/chromium").empty());

  // Windows app directory
  assert(zan::ResolveWinVersionJsonPathFromExeUtf8(
             "C:\\Program Files\\Zan\\app-0.5.13\\zan.exe") ==
         "C:\\Program Files\\Zan\\app-0.5.13\\zan-version.json");
  assert(zan::ResolveWinVersionJsonPathFromExeUtf8("").empty());
}

void TestUrlPriorityAndAnnotations() {
  assert(zan::ResolveCrashUploadUrl(
             "http://127.0.0.1:12345/api/1/minidump/?sentry_key=test",
             "https://sentry.example.com/api/42/minidump/?sentry_key=prod") ==
         "http://127.0.0.1:12345/api/1/minidump/?sentry_key=test");
  assert(zan::ResolveCrashUploadUrl(
             "   ",
             "https://sentry.example.com/api/42/minidump/?sentry_key=prod") ==
         "https://sentry.example.com/api/42/minidump/?sentry_key=prod");
  assert(zan::ResolveCrashUploadUrl("", "").empty());

  zan::CrashVersionMeta release_meta;
  release_meta.version = "0.5.13";
  release_meta.engine_version = "0.5.13-r1";
  release_meta.crash_environment = "release";
  const auto rel_ann =
      zan::BuildExtraCrashAnnotations(release_meta, "159.0.8154.113");
  assert(rel_ann.at("sentry[release]") == "zan@0.5.13");
  assert(rel_ann.at("sentry[environment]") == "release");
  assert(rel_ann.at("sentry[tags][chromium]") == "159.0.8154.113");
  assert(rel_ann.at("sentry[tags][engine_version]") == "0.5.13-r1");

  zan::CrashVersionMeta empty_meta;
  const auto dev_ann =
      zan::BuildExtraCrashAnnotations(empty_meta, "159.0.8154.113");
  assert(dev_ann.at("sentry[release]") == "zan@dev-159.0.8154.113");
  assert(dev_ann.at("sentry[environment]") == "dev");
  assert(dev_ann.at("sentry[tags][chromium]") == "159.0.8154.113");
  assert(dev_ann.find("sentry[tags][engine_version]") == dev_ann.end());
}

void TestCiAndTestImmunity() {
  // ZAN_DISABLE_CRASH_UPLOAD: "1" / "true" disables; "0" / "" does not.
  assert(zan::IsCrashUploadDisabled("1", "", false));
  assert(zan::IsCrashUploadDisabled("true", "", false));
  assert(!zan::IsCrashUploadDisabled("0", "", false));
  assert(!zan::IsCrashUploadDisabled("", "", false));
  assert(!zan::IsCrashUploadDisabled("   ", "0", false));

  // CHROME_HEADLESS: "1" disables; "0" / "" does not.
  assert(zan::IsCrashUploadDisabled("", "1", false));
  assert(!zan::IsCrashUploadDisabled("", "0", false));

  // --disable-crash-reporter & --headless switch parsing (case-insensitive)
  assert(zan::IsDisableCrashReporterArg("--disable-crash-reporter"));
  assert(zan::IsDisableCrashReporterArg("--DISABLE-CRASH-REPORTER"));
  assert(zan::IsDisableCrashReporterArg("--disable-crash-reporter=1"));
  assert(zan::IsDisableCrashReporterArg("--disable-crash-reporter=true"));
  assert(zan::IsDisableCrashReporterArg("--disable-crash-reporter=TRUE"));
  assert(!zan::IsDisableCrashReporterArg("--disable-crash-reporter=0"));
  assert(!zan::IsDisableCrashReporterArg("--disable-crash-reporter=false"));
  assert(!zan::IsDisableCrashReporterArg("--disable-crash-reporter-extra"));

  assert(zan::IsHeadlessArg("--headless"));
  assert(zan::IsHeadlessArg("--HEADLESS=new"));
  assert(zan::IsHeadlessArg("--headless=old"));
  assert(zan::IsHeadlessArg("--headless=0"));
  assert(zan::IsHeadlessArg("--headless=false"));
  assert(zan::IsHeadlessArg("-headless"));
  assert(zan::IsHeadlessArg("-HEADLESS=0"));
  assert(!zan::IsHeadlessArg("headless"));
  assert(!zan::IsHeadlessArg("--headless-extra"));

  assert(zan::CommandLineHasDisableCrashReporter(
      "\"C:\\Program Files\\Zan\\zan.exe\" --disable-crash-reporter"));
  assert(zan::CommandLineHasDisableCrashReporter(
      "zan.exe --foo=bar --DISABLE-CRASH-REPORTER=true"));
  assert(zan::CommandLineHasDisableCrashReporter(
      "zan.exe --headless=new --foo=bar"));
  assert(zan::CommandLineHasDisableCrashReporter(
      "zan.exe --headless=0 --foo=bar"));
  assert(zan::CommandLineHasDisableCrashReporter(
      "zan.exe -headless --foo=bar"));
  assert(!zan::CommandLineHasDisableCrashReporter(
      "zan.exe --disable-crash-reporter=0 --foo=bar"));
  assert(zan::IsCrashUploadDisabled("", "", true));
}

void TestOptOutSentinel() {
  const auto temp_dir =
      std::filesystem::temp_directory_path() / "zan_crash_config_test_sentinel";
  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
  std::filesystem::create_directories(temp_dir, ec);
  const std::string dir_str = temp_dir.string();

  assert(!zan::HasCrashOptOutSentinel(dir_str));
  assert(zan::SyncCrashOptOutSentinel(dir_str, false));
  assert(zan::HasCrashOptOutSentinel(dir_str));
  // Idempotent disable
  assert(zan::SyncCrashOptOutSentinel(dir_str, false));
  assert(zan::HasCrashOptOutSentinel(dir_str));
  // Re-enable removes sentinel
  assert(zan::SyncCrashOptOutSentinel(dir_str, true));
  assert(!zan::HasCrashOptOutSentinel(dir_str));
  // Idempotent enable when already absent
  assert(zan::SyncCrashOptOutSentinel(dir_str, true));
  assert(!zan::HasCrashOptOutSentinel(dir_str));

  std::filesystem::remove_all(temp_dir, ec);
}

void TestPiiFiltering() {
  // Positional args (URLs, file paths, empty)
  assert(zan::IsPositionalCrashArg("https://secret.example.com/tok=123"));
  assert(zan::IsPositionalCrashArg("/Users/alice/Documents/secret.pdf"));
  assert(zan::IsPositionalCrashArg("C:\\Users\\alice\\secret.pdf"));
  assert(zan::IsPositionalCrashArg(""));
  assert(!zan::IsPositionalCrashArg("--enable-features=Foo"));

  // Sensitive switches (with or without leading "--")
  for (const char* key : {
           "user-data-dir",
           "--user-data-dir",
           "profile-directory",
           "disk-cache-dir",
           "app",
           "proxy-server",
           "proxy-pac-url",
           "load-extension",
           "log-file",
           "breakpad-dump-location",
           "crash-dumps-dir",
       }) {
    assert(zan::IsSensitiveCrashSwitch(key, "anything"));
    assert(zan::IsSensitiveCrashSwitch(key, ""));
  }

  // Sensitive values regardless of switch key (case-insensitive paths, drives, UNC, mailto)
  assert(zan::IsSensitiveCrashSwitch("custom-flag", "https://secret.example.com/tok=123"));
  assert(zan::IsSensitiveCrashSwitch("custom-flag", "http://127.0.0.1:8080/a"));
  assert(zan::IsSensitiveCrashSwitch("custom-flag", "/Users/alice/profile"));
  assert(zan::IsSensitiveCrashSwitch("custom-flag", "/users/alice/profile"));
  assert(zan::IsSensitiveCrashSwitch("custom-flag", "/home/bob/data"));
  assert(zan::IsSensitiveCrashSwitch("custom-flag", "C:\\Users\\carol\\AppData"));
  assert(zan::IsSensitiveCrashSwitch("opt", "c:\\users\\sample\\file"));
  assert(zan::IsSensitiveCrashSwitch("opt", "D:\\Work\\project\\doc.txt"));
  assert(zan::IsSensitiveCrashSwitch("opt", "d:/work/doc.txt"));
  assert(zan::IsSensitiveCrashSwitch("opt", "\\\\fileserver\\share\\secret"));
  assert(zan::IsSensitiveCrashSwitch("opt", "MAILTO:user@example.com"));

  // Non-sensitive flags stay allowed
  assert(!zan::IsSensitiveCrashSwitch("enable-features", "OverlayScrollbar"));
  assert(!zan::IsSensitiveCrashFlag("--enable-features=OverlayScrollbar"));
  assert(!zan::IsSensitiveCrashFlag("--no-first-run"));
  assert(!zan::IsSensitiveCrashFlag("--zan-no-onboarding"));

  // Full flag wrapper
  assert(zan::IsSensitiveCrashFlag("https://secret.example.com/tok=123"));
  assert(zan::IsSensitiveCrashFlag("--user-data-dir=/tmp/u"));
  assert(zan::IsSensitiveCrashFlag("--custom=https://secret.example.com/a"));
  assert(zan::IsSensitiveCrashFlag("--opt=c:\\users\\sample\\file"));

  // Feature parameter stripping keeps feature names + trial/group only.
  assert(zan::StripFeatureParams("") == "");
  assert(zan::StripFeatureParams("FeatA,FeatB") == "FeatA,FeatB");
  assert(zan::StripFeatureParams(
             "ZanTestFeat:secret_url/https%3A%2F%2Fsecret.example.com,PlainFeat") ==
         "ZanTestFeat,PlainFeat");
  assert(zan::StripFeatureParams(
             "FeatA<Trial1.Group1:k1/v1/k2/v2,FeatB:p/q") ==
         "FeatA<Trial1.Group1,FeatB");
}

}  // namespace

int main() {
  TestJsonParsing();
  TestBundlePathResolution();
  TestUrlPriorityAndAnnotations();
  TestCiAndTestImmunity();
  TestOptOutSentinel();
  TestPiiFiltering();
  std::puts("zan_crash_config_test: PASS");
  return 0;
}
