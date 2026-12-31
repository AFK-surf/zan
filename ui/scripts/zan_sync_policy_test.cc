// Offline pure C++20 unit test for Zan optional Google Drive sync policy
// (PDR-012): default-off prefs, URL/context/extension privacy gates, scope CSV,
// secret-key guard, zan-version.json OAuth parsing, status.json parsing,
// inbox.json multi-platform other_devices parsing, and helper path/timeout
// resolution.

#include <cstdint>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "chrome/browser/ui/zan/zan_sync_policy.h"
#include "chrome/browser/ui/zan/zan_sync_process_io.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "ZAN_SYNC_POLICY_FAIL: " << what << "\n";
    std::exit(1);
  }
}

void TestDefaultPrefsAndScopes() {
  const zan::SyncPrefs defaults;
  Check(!defaults.feature_enabled, "sync feature flag is off by default");
  Check(!defaults.enabled, "sync is off by default");
  Check(!defaults.tabs && !defaults.history && !defaults.spaces &&
            !defaults.bookmarks && !defaults.extensions,
        "all category toggles default to false");
  Check(defaults.profile_id.empty(), "default profile_id is empty");
  Check(zan::ComputeEnabledScopesCsv(defaults).empty(),
        "default scopes CSV is empty");

  zan::SyncPrefs all;
  all.enabled = true;
  all.tabs = true;
  all.history = true;
  all.spaces = true;
  all.bookmarks = true;
  all.extensions = true;
  Check(zan::ComputeEnabledScopesCsv(all) ==
            "tabs,history,spaces,bookmarks,extensions",
        "all scopes CSV preserves canonical order");

  zan::SyncPrefs subset;
  subset.enabled = true;
  subset.spaces = true;
  subset.extensions = true;
  Check(zan::ComputeEnabledScopesCsv(subset) == "spaces,extensions",
        "subset scopes CSV joins only enabled categories");
}

void TestPrivacyGates() {
  // URL allowlist: only http:// and https:// with a non-empty host.
  Check(zan::ShouldSyncUrl("https://example.com/path?q=1#frag"),
        "https URL is syncable");
  Check(zan::ShouldSyncUrl("http://localhost:8080/app"),
        "http URL is syncable");
  Check(zan::ShouldSyncUrl("HTTPS://ZAN.BZ/"),
        "uppercase HTTPS scheme is syncable");

  for (const char* blocked : {
           "",
           "http://",
           "https://",
           "https:///no-host",
           "https://?query-only",
           "chrome://settings",
           "chrome-extension://abcdefghijklmnopabcdefghijklmnop/popup.html",
           "file:///Users/alice/secret.txt",
           "javascript:alert(1)",
           "data:text/html,<h1>hi</h1>",
           "devtools://devtools/bundled/inspector.html",
           "about:blank",
           "blob:https://example.com/1234",
           "https://example.com/has space",
           "https://example.com/has\nnewline",
           "https://user:pass@host/",
           "https://:443/",
           "https://@/",
       }) {
    Check(!zan::ShouldSyncUrl(blocked), "disallowed URL is blocked");
  }

  // Browser context gate: regular profile only; never OTR, guest, or system.
  Check(zan::ShouldSyncBrowserContext(false, false, false),
        "regular browser context is syncable");
  Check(!zan::ShouldSyncBrowserContext(true, false, false),
        "off-the-record context is never synced");
  Check(!zan::ShouldSyncBrowserContext(false, true, false),
        "guest context is never synced");
  Check(!zan::ShouldSyncBrowserContext(false, false, true),
        "system context is never synced");
  Check(!zan::ShouldSyncBrowserContext(true, true, true),
        "combined special context is never synced");

  // Extension gate: reject empty, component extensions, and illegal characters.
  Check(zan::IsExtensionSyncable("cjpalhdlnbpafiamejdnhcphjbkeiagm", false),
        "normal extension ID is syncable");
  Check(zan::IsExtensionSyncable("ext_1-alpha", false),
        "alphanumeric/dash/underscore ID is syncable");
  Check(!zan::IsExtensionSyncable("", false), "empty extension ID is rejected");
  Check(!zan::IsExtensionSyncable("cjpalhdlnbpafiamejdnhcphjbkeiagm", true),
        "component extension is rejected");
  for (const char* bad_id : {
           "../escape",
           "ext/slash",
           "ext\\backslash",
           "ext space",
           "ext:colon",
           "ext\nnewline",
           "ext\"quote",
       }) {
    Check(!zan::IsExtensionSyncable(bad_id, false),
          "illegal extension ID characters are rejected");
  }
}

void TestSecretFieldGuard() {
  Check(!zan::HasSecretFieldNames("{}"), "empty JSON has no secret keys");
  Check(!zan::HasSecretFieldNames(
            R"({"state":"synced","message":"Synced","tabs":[{"title":"access_token in value"}]})"),
        "secret word inside string value is not a secret key");
  Check(zan::HasSecretFieldNames(R"({"access_token":"abc"})"),
        "top-level access_token key is detected");
  Check(zan::HasSecretFieldNames(R"({"REFRESH_TOKEN":"xyz"})"),
        "uppercase REFRESH_TOKEN key is detected");
  Check(zan::HasSecretFieldNames(
            R"({"nested":{"items":[{"Client_Secret":"s"}]}})"),
        "nested client_secret key inside array/object is detected");
  Check(zan::HasSecretFieldNames(R"({"meta":{"id_token":"jwt"}})"),
        "nested id_token key is detected");
  Check(zan::HasSecretFieldNames(R"({"headers":{"Authorization":"Bearer x"}})"),
        "case-insensitive authorization key is detected");
  Check(zan::HasSecretFieldNames(R"({"acc\u0065ss_token":"escaped"})"),
        "unicode-escaped access_token key is detected");

  // Fail-closed: >64-deep nesting (including hidden access_token) and
  // malformed JSON / trailing garbage must be rejected.
  std::string deep_secret;
  for (int i = 0; i < 65; ++i) deep_secret.append(R"({"a":)");
  deep_secret.append(R"({"access_token":"hidden"})");
  for (int i = 0; i < 65; ++i) deep_secret.push_back('}');
  Check(zan::HasSecretFieldNames(deep_secret),
        "65-level nested JSON with secret fails closed");
  Check(!zan::IsSafeSyncJsonPayload(deep_secret),
        "65-level nested JSON is rejected by IsSafeSyncJsonPayload");
  Check(zan::HasSecretFieldNames("{broken"),
        "malformed JSON fails closed in HasSecretFieldNames");
  Check(!zan::IsSafeSyncJsonPayload("{broken"),
        "malformed JSON is rejected by IsSafeSyncJsonPayload");
  Check(!zan::IsSafeSyncJsonPayload(R"({"ok":true} trailing)"),
        "trailing tokens fail closed in IsSafeSyncJsonPayload");
  Check(zan::IsSafeSyncJsonPayload(R"({"tabs":[],"spaces":{}})"),
        "valid JSON without secret keys passes IsSafeSyncJsonPayload");
}

void TestProfileIdValidationAndPaths() {
  Check(zan::ValidateSyncProfileId("") == "default",
        "empty profile_id normalizes to default");
  Check(zan::ValidateSyncProfileId("default") == "default",
        "default profile_id accepted");
  Check(zan::ValidateSyncProfileId("profile_1-work.2") == "profile_1-work.2",
        "lowercase alphanumeric/dot/underscore/dash profile_id accepted");
  const std::string max64(64, 'a');
  Check(zan::ValidateSyncProfileId(max64) == max64,
        "64-char profile_id accepted");
  const std::string too_long65(65, 'a');
  Check(zan::ValidateSyncProfileId(too_long65).empty(),
        "65-char profile_id rejected");
  for (const char* bad : {".", "..", ".hidden", "trail.", "a..b", "Profile_1",
                          "UPPER", "con", "prn", "aux", "nul", "nul.json",
                          "com1", "com9.txt", "lpt1", "lpt9", "a/b", "a\\b",
                          "has space", "../escape", "prof:1", "prof\n1"}) {
    Check(zan::ValidateSyncProfileId(bad).empty(),
          "invalid profile_id rejected");
  }

  Check(zan::ResolveProfileSyncDirPath("/tmp/UserData", "") ==
            "/tmp/UserData/sync/profiles/default",
        "POSIX default profile sync dir");
  Check(zan::ResolveProfileSyncDirPath("/tmp/UserData/", "profile_1") ==
            "/tmp/UserData/sync/profiles/profile_1",
        "POSIX named profile sync dir");
  Check(zan::ResolveProfileSyncDirPath(R"(C:\Users\lin\Zan)", "work") ==
            R"(C:\Users\lin\Zan\sync\profiles\work)",
        "Windows named profile sync dir");
  Check(zan::ResolveProfileSyncDirPath("/tmp/UserData", "../escape").empty(),
        "invalid profile_id fails closed in ResolveProfileSyncDirPath");
  Check(zan::ResolveProfileSyncDirPath("", "default").empty(),
        "empty user_data_dir fails closed in ResolveProfileSyncDirPath");

  // MapProfileDirToSyncSlug: Chromium profile dir names -> valid slugs.
  Check(zan::MapProfileDirToSyncSlug("Default") == "default",
        "Default maps to default");
  Check(zan::MapProfileDirToSyncSlug("Profile 1") == "profile-1",
        "Profile 1 maps to profile-1");
  Check(zan::MapProfileDirToSyncSlug("Profile 12") == "profile-12",
        "Profile 12 maps to profile-12");
  Check(zan::MapProfileDirToSyncSlug("work_2.0") == "work_2.0",
        "already valid slug preserved");
  const std::string sym_a = zan::MapProfileDirToSyncSlug("Profile@1");
  const std::string sym_b = zan::MapProfileDirToSyncSlug("Profile#1");
  Check(!sym_a.empty() && !sym_b.empty() && sym_a != sym_b,
        "distinct special-char profile dirs do not collide");
  Check(zan::ValidateSyncProfileId(sym_a) == sym_a &&
            zan::ValidateSyncProfileId(sym_b) == sym_b,
        "lossy mapped slugs pass ValidateSyncProfileId");
  const std::string reserved_slug = zan::MapProfileDirToSyncSlug("CON");
  Check(!reserved_slug.empty() &&
            zan::ValidateSyncProfileId(reserved_slug) == reserved_slug,
        "Windows reserved profile dir is safely prefixed with hash");
  const std::string long_a = std::string(70, 'A') + "1";
  const std::string long_b = std::string(70, 'A') + "2";
  const std::string map_a = zan::MapProfileDirToSyncSlug(long_a);
  const std::string map_b = zan::MapProfileDirToSyncSlug(long_b);
  Check(!map_a.empty() && map_a.size() <= 64 && map_a != map_b &&
            zan::ValidateSyncProfileId(map_a) == map_a,
        "overlong profile dirs truncate <=64 with deterministic hash");
  for (const char* bad : {"", ".", "..", ".hidden", "trail.", "a..b", "a/b",
                          "a\\b", "../escape", "bad\nline", "bad\tname"}) {
    Check(zan::MapProfileDirToSyncSlug(bad).empty(),
          "empty/traversal/control dir names rejected by MapProfileDirToSyncSlug");
  }

  // ValidateExpectedSyncEmail & ShouldShowRecoveryBanner.
  Check(zan::ValidateExpectedSyncEmail("lin@example.com") == "lin@example.com",
        "valid expected email accepted");
  Check(zan::ValidateExpectedSyncEmail("  Lin@Example.COM ") == "Lin@Example.COM",
        "trimmed expected email accepted");
  Check(zan::SyncEmailsEqualIgnoreCase("Lin@Example.COM", "lin@example.com"),
        "email comparison is ASCII case-insensitive");
  for (const char* bad_email : {"", "   ", "no-at", "@domain.com", "user@",
                                "a@b@c.com", "a b@example.com", "a\n@b.com"}) {
    Check(zan::ValidateExpectedSyncEmail(bad_email).empty(),
          "invalid expected email rejected");
  }
  const std::string overlong_email = std::string(310, 'a') + "@example.com";
  Check(zan::ValidateExpectedSyncEmail(overlong_email).empty(),
        "expected email >320 bytes rejected");
  std::string bad_utf8_email = "lin";
  bad_utf8_email.push_back(static_cast<char>(0xFF));
  bad_utf8_email.append("@example.com");
  Check(zan::ValidateExpectedSyncEmail(bad_utf8_email).empty(),
        "non-UTF-8 expected email rejected");
  Check(!zan::ShouldShowRecoveryBanner(true, "synced", 0),
        "synced with 0 failures hides banner");
  Check(!zan::ShouldShowRecoveryBanner(true, "error", 1),
        "1st transient failure stays silent (no banner)");
  Check(zan::ShouldShowRecoveryBanner(true, "error", 2),
        "2nd consecutive failure shows recovery banner when feature enabled");
  Check(zan::ShouldShowRecoveryBanner(true, "paused_reauth", 0),
        "paused_reauth immediately shows recovery banner when feature enabled");
  Check(!zan::ShouldShowRecoveryBanner(false, "error", 5),
        "feature_enabled=false suppresses consecutive failure banner");
  Check(!zan::ShouldShowRecoveryBanner(false, "paused_reauth", 0),
        "feature_enabled=false suppresses paused_reauth banner");
}

void TestOAuthConfigParsing() {
  {
    const zan::SyncOAuthConfig cfg = zan::ParseSyncOAuthConfigFromVersionJson(
        R"({"version":"0.6.2","googleOAuthClientId":"123.apps.googleusercontent.com","googleOAuthClientSecret":"GOCSPX-test-only"})");
    Check(cfg.IsConfigured(), "both OAuth fields present -> configured");
    Check(cfg.client_id == "123.apps.googleusercontent.com",
          "client_id parsed");
    Check(cfg.client_secret == "GOCSPX-test-only", "client_secret parsed");
  }
  {
    const zan::SyncOAuthConfig cfg = zan::ParseSyncOAuthConfigFromVersionJson(
        R"({"version":"0.6.2","googleOAuthClientId":"123.apps.googleusercontent.com"})");
    Check(!cfg.IsConfigured(), "missing client_secret -> not configured");
  }
  {
    const zan::SyncOAuthConfig cfg = zan::ParseSyncOAuthConfigFromVersionJson(
        R"({"version":"0.6.2","googleOAuthClientId":"  ","googleOAuthClientSecret":"sec"})");
    Check(!cfg.IsConfigured(), "blank client_id -> not configured");
  }
  {
    const zan::SyncOAuthConfig cfg =
        zan::ParseSyncOAuthConfigFromVersionJson("not json");
    Check(!cfg.IsConfigured(), "invalid JSON -> not configured");
  }
  {
    const std::string with_bom =
        "\xEF\xBB\xBF"
        R"({"googleOAuthClientId":"bom-id","googleOAuthClientSecret":"bom-sec"})";
    const zan::SyncOAuthConfig cfg =
        zan::ParseSyncOAuthConfigFromVersionJson(with_bom);
    Check(cfg.IsConfigured() && cfg.client_id == "bom-id" &&
              cfg.client_secret == "bom-sec",
          "UTF-8 BOM in zan-version.json is stripped cleanly");
  }
}

void TestStatusJsonParsing() {
  // Missing/empty status file -> signed_out with plain-language message.
  {
    const zan::SyncStatusInfo st =
        zan::ParseSyncStatusJson("", /*oauth_configured=*/false, false);
    Check(!st.configured && !st.enabled, "flags propagated when empty");
    Check(st.state == "signed_out", "empty status defaults to signed_out");
    Check(!st.message.empty(), "empty status has plain message");
  }

  // All 5 valid states.
  for (const char* valid_state :
       {"signed_out", "syncing", "synced", "paused_reauth", "error"}) {
    const std::string json =
        std::string(R"({"state":")") + valid_state +
        R"(","message":"Plain status","account_email":"lin@example.com","last_sync_ms":1735000000000,"next_retry_ms":1735000060000,"device_id":"dev-mac-1","pending_changes":true,"synced_scopes":["tabs","spaces"]})";
    const zan::SyncStatusInfo st =
        zan::ParseSyncStatusJson(json, /*oauth_configured=*/true, true);
    Check(st.configured && st.enabled, "configured & enabled preserved");
    Check(st.state == valid_state, "valid state preserved");
    Check(st.message == "Plain status", "message preserved");
    Check(st.account_email == "lin@example.com", "account_email preserved");
    Check(st.last_sync_ms == 1735000000000LL, "last_sync_ms preserved");
    Check(st.next_retry_ms == 1735000060000LL, "next_retry_ms preserved");
    Check(st.device_id == "dev-mac-1", "device_id preserved");
    Check(st.pending_changes, "pending_changes preserved");
    Check(st.synced_scopes.size() == 2 && st.synced_scopes[0] == "tabs" &&
              st.synced_scopes[1] == "spaces",
          "synced_scopes preserved");
  }

  // Unknown state collapses to error with plain-English message (no jargon).
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"weird_internal_state","message":"ETag mismatch"})", true,
        true);
    Check(st.state == "error", "unknown state falls back to error");
    Check(!st.message.empty() && st.message.find("ETag") == std::string::npos &&
              st.message.find("weird_internal_state") == std::string::npos,
          "unknown state replaces message with plain English");
  }

  // Status JSON containing secret field names is rejected for safety.
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"synced","account_email":"lin@example.com","access_token":"leaked"})",
        true, true);
    Check(st.state == "error", "secret key in status.json forces error");
    Check(st.account_email.empty(), "rejected status clears account_email");
    Check(st.message.find("token") == std::string::npos &&
              st.message.find("secret") == std::string::npos,
          "rejected status message avoids technical jargon");
  }

  // Malformed JSON -> error.
  {
    const zan::SyncStatusInfo st =
        zan::ParseSyncStatusJson("{broken", true, true);
    Check(st.state == "error", "malformed status.json returns error");
  }

  // Scientific/decimal timestamp does not fail the entire document (ParseInt64
  // restores pos_ so SkipValue skips `1.5e3` cleanly).
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"synced","last_sync_ms":1.5e3,"message":"Synced ok","device_id":"dev-1"})",
        true, true);
    Check(st.state == "synced" && st.message == "Synced ok" &&
              st.device_id == "dev-1" && st.last_sync_ms == 0,
          "float/scientific timestamp skipped cleanly without failing parse");
  }

  // consecutive_failures parsed when valid, clamped/defaulted to 0 when missing/negative/mistyped.
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"error","consecutive_failures":3,"message":"Try again"})",
        true, true);
    Check(st.consecutive_failures == 3, "consecutive_failures=3 parsed");
  }
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"error","consecutive_failures":-5})", true, true);
    Check(st.consecutive_failures == 0, "negative consecutive_failures clamped to 0");
  }
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"error","consecutive_failures":"bad"})", true, true);
    Check(st.consecutive_failures == 0, "mistyped consecutive_failures defaults to 0");
  }

  // last_error_offline: missing defaults to false, bool parsed, explicit
  // null or wrong type strictly rejected (fail-closed).
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"error","message":"Network down"})", true, true);
    Check(st.state == "error" && !st.last_error_offline,
          "missing last_error_offline defaults to false");
  }
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"error","last_error_offline":true,"message":"Offline"})",
        true, true);
    Check(st.state == "error" && st.last_error_offline &&
              st.message == "Offline",
          "last_error_offline=true parsed");
  }
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"error","last_error_offline":false,"message":"Server 500"})",
        true, true);
    Check(st.state == "error" && !st.last_error_offline &&
              st.message == "Server 500",
          "last_error_offline=false parsed");
  }
  for (const char* bad_json : {
           R"({"state":"error","last_error_offline":null,"message":"x"})",
           R"({"state":"error","last_error_offline":"true","message":"x"})",
           R"({"state":"error","last_error_offline":1,"message":"x"})",
           R"({"state":"error","last_error_offline":[],"message":"x"})",
           R"({"state":"error","last_error_offline":{},"message":"x"})",
       }) {
    const zan::SyncStatusInfo st =
        zan::ParseSyncStatusJson(bad_json, true, true);
    Check(st.state == "error" && !st.last_error_offline &&
              st.message ==
                  "Sync status could not be read — will try again later.",
          "mistyped or null last_error_offline strictly rejected");
  }

  // Lone high and lone low UTF-16 surrogates are replaced with U+FFFD.
  {
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(
        R"({"state":"synced","message":"hi \uD800 mid \uDC00 end"})", true,
        true);
    const std::string expected = "hi \xEF\xBF\xBD mid \xEF\xBF\xBD end";
    Check(st.state == "synced" && st.message == expected,
          "lone high and low surrogates replaced with U+FFFD");
  }
}

void TestInboxOtherDevicesParsing() {
  const std::string inbox_json = R"JSON({
    "updated_at_ms": 1735000123000,
    "synced_scopes": ["tabs", "history", "spaces", "bookmarks", "extensions"],
    "other_devices": [
      {
        "device_id": "dev-mac",
        "device_name": "MacBook Pro",
        "platform": "macos",
        "updated_at_ms": 1735000100000,
        "tabs": [
          {
            "title": "Zan",
            "url": "https://zan.bz/",
            "space_id": "sp-work",
            "favicon_url": "https://zan.bz/favicon.ico",
            "updated_at_ms": 1735000099000,
            "pinned": true,
            "last_active_ms": 1735000098000
          },
          {
            "title": "Blocked internal",
            "url": "chrome://settings",
            "updated_at_ms": 1735000097000
          },
          {
            "title": "Bad favicon sanitized",
            "url": "http://example.org/docs",
            "favicon_url": "javascript:alert(1)",
            "updated_at_ms": 1735000096000
          }
        ]
      },
      {
        "device_id": "dev-win",
        "device_name": "Desktop PC",
        "platform": "windows",
        "updated_at_ms": 1735000080000,
        "tabs": []
      },
      {
        "device_id": "dev-ios",
        "device_name": "iPhone",
        "platform": "ios",
        "updated_at_ms": 1735000070000,
        "tabs": [{"title": "Mobile", "url": "https://m.example.com", "updated_at_ms": 10}]
      },
      {
        "device_id": "dev-android",
        "device_name": "Pixel",
        "platform": "android",
        "updated_at_ms": 1735000060000,
        "tabs": []
      },
      {
        "device_id": "dev-future",
        "device_name": "Vision",
        "platform": "visionos",
        "updated_at_ms": 1735000050000,
        "tabs": [{"title": "Future", "url": "https://future.example.com", "updated_at_ms": 20}]
      }
    ]
  })JSON";

  const zan::SyncInboxInfo inbox =
      zan::ParseOtherDevicesFromInboxJson(inbox_json);
  Check(inbox.updated_at_ms == 1735000123000LL, "inbox updated_at_ms parsed");
  Check(inbox.synced_scopes.size() == 5 &&
            inbox.synced_scopes[0] == "tabs" &&
            inbox.synced_scopes[4] == "extensions",
        "inbox synced_scopes parsed");
  Check(inbox.other_devices.size() == 5,
        "all 4 known platforms + unknown platform preserved");

  const zan::OtherDeviceInfo& mac = inbox.other_devices[0];
  Check(mac.device_id == "dev-mac" && mac.device_name == "MacBook Pro" &&
            mac.platform == "macos" && mac.updated_at_ms == 1735000100000LL,
        "macos device metadata parsed");
  Check(mac.tabs.size() == 2, "illegal chrome:// tab filtered out");
  Check(mac.tabs[0].title == "Zan" && mac.tabs[0].url == "https://zan.bz/" &&
            mac.tabs[0].space_id == "sp-work" &&
            mac.tabs[0].favicon_url == "https://zan.bz/favicon.ico" &&
            mac.tabs[0].updated_at_ms == 1735000099000LL &&
            mac.tabs[0].pinned &&
            mac.tabs[0].last_active_ms == 1735000098000LL,
        "tab record fields parsed completely");
  Check(mac.tabs[1].url == "http://example.org/docs" &&
            mac.tabs[1].favicon_url.empty(),
        "javascript: favicon_url stripped while keeping valid http tab");

  Check(inbox.other_devices[1].platform == "windows", "windows preserved");
  Check(inbox.other_devices[2].platform == "ios", "ios preserved");
  Check(inbox.other_devices[3].platform == "android", "android preserved");
  Check(inbox.other_devices[4].platform == "visionos",
        "unknown platform preserved verbatim");

  // Inbox containing secret keys is rejected.
  const zan::SyncInboxInfo rejected = zan::ParseOtherDevicesFromInboxJson(
      R"({"other_devices":[{"device_id":"d","refresh_token":"bad","tabs":[]}]})");
  Check(rejected.other_devices.empty() && rejected.synced_scopes.empty(),
        "inbox with secret keys is rejected");

  // Tab with invalid UTF-8 bytes in url is dropped (never produces empty url).
  std::string bad_utf8_inbox =
      R"({"other_devices":[{"device_id":"d","device_name":"D","platform":"macos","updated_at_ms":1,"tabs":[{"title":"Bad","url":"https://example.com/)";
  bad_utf8_inbox.push_back(static_cast<char>(0xFF));
  bad_utf8_inbox.append(
      R"(","updated_at_ms":1},{"title":"Good","url":"https://ok.example.com/","updated_at_ms":2}]}]})");
  const zan::SyncInboxInfo utf8_inbox =
      zan::ParseOtherDevicesFromInboxJson(bad_utf8_inbox);
  Check(utf8_inbox.other_devices.size() == 1 &&
            utf8_inbox.other_devices[0].tabs.size() == 1 &&
            utf8_inbox.other_devices[0].tabs[0].url == "https://ok.example.com/",
        "tab with invalid UTF-8 URL is dropped while valid tab is kept");

  // SSOT inbox.json size cap (16 MiB) and exact production length guards
  // shared across zan_sync_bridge.cc and zan_sync_data.cc.
  constexpr int64_t kOld4MiB = 4LL * 1024LL * 1024LL;
  constexpr int64_t kCap16MiB = 16LL * 1024LL * 1024LL;
  Check(zan::kMaxSyncInboxJsonBytes == static_cast<size_t>(kCap16MiB),
        "kMaxSyncInboxJsonBytes is 16 MiB");
  Check(!zan::IsValidSyncInboxByteLength(-1),
        "IsValidSyncInboxByteLength rejects -1");
  Check(zan::IsValidSyncInboxByteLength(0),
        "IsValidSyncInboxByteLength accepts 0");
  Check(zan::IsValidSyncInboxByteLength(kOld4MiB),
        "IsValidSyncInboxByteLength accepts 4 MiB");
  Check(zan::IsValidSyncInboxByteLength(kOld4MiB + 1),
        "IsValidSyncInboxByteLength accepts 4 MiB + 1 B");
  Check(zan::IsValidSyncInboxByteLength(kCap16MiB - 1),
        "IsValidSyncInboxByteLength accepts 16 MiB - 1 B");
  Check(zan::IsValidSyncInboxByteLength(kCap16MiB),
        "IsValidSyncInboxByteLength accepts 16 MiB");
  Check(!zan::IsValidSyncInboxByteLength(kCap16MiB + 1),
        "IsValidSyncInboxByteLength rejects 16 MiB + 1 B");

  Check(!zan::IsValidStrictSyncInboxByteLength(-1),
        "IsValidStrictSyncInboxByteLength rejects -1");
  Check(!zan::IsValidStrictSyncInboxByteLength(0),
        "IsValidStrictSyncInboxByteLength rejects 0");
  Check(zan::IsValidStrictSyncInboxByteLength(kOld4MiB),
        "IsValidStrictSyncInboxByteLength accepts 4 MiB");
  Check(zan::IsValidStrictSyncInboxByteLength(kOld4MiB + 1),
        "IsValidStrictSyncInboxByteLength accepts 4 MiB + 1 B");
  Check(zan::IsValidStrictSyncInboxByteLength(kCap16MiB - 1),
        "IsValidStrictSyncInboxByteLength accepts 16 MiB - 1 B");
  Check(zan::IsValidStrictSyncInboxByteLength(kCap16MiB),
        "IsValidStrictSyncInboxByteLength accepts 16 MiB");
  Check(!zan::IsValidStrictSyncInboxByteLength(kCap16MiB + 1),
        "IsValidStrictSyncInboxByteLength rejects 16 MiB + 1 B");

  auto make_exact_size_inbox = [](size_t exact_bytes) -> std::string {
    const std::string prefix =
        R"({"updated_at_ms":1735000999000,"synced_scopes":["tabs","history","spaces"],"history_visits":[)";
    const std::string suffix =
        R"(],"other_devices":[{"device_id":"dev-large","device_name":"Large","platform":"macos","updated_at_ms":1,"tabs":[{"title":"TailTab","url":"https://zan.bz/large","updated_at_ms":1}]}]})";
    std::string out;
    out.reserve(exact_bytes);
    out.append(prefix);
    const size_t pad_len = exact_bytes - prefix.size() - suffix.size();
    out.append(pad_len, ' ');
    out.append(suffix);
    return out;
  };

  // Exact 4 MiB + 1 B fixture parses trailing other_devices cleanly.
  {
    const std::string over_4mib =
        make_exact_size_inbox(static_cast<size_t>(kOld4MiB) + 1u);
    Check(over_4mib.size() == static_cast<size_t>(kOld4MiB) + 1u,
          "4 MiB + 1 B inbox fixture has exact byte length");
    const zan::SyncInboxInfo parsed =
        zan::ParseBoundedOtherDevicesFromInboxJson(over_4mib);
    Check(parsed.updated_at_ms == 1735000999000LL &&
              parsed.other_devices.size() == 1 &&
              parsed.other_devices[0].device_id == "dev-large" &&
              parsed.other_devices[0].tabs.size() == 1 &&
              parsed.other_devices[0].tabs[0].url == "https://zan.bz/large",
          "ParseBoundedOtherDevicesFromInboxJson parses exact 4 MiB + 1 B inbox");
  }

  // Exact 16 MiB fixture parses trailing other_devices cleanly.
  {
    const std::string exact_16mib =
        make_exact_size_inbox(static_cast<size_t>(kCap16MiB));
    Check(exact_16mib.size() == static_cast<size_t>(kCap16MiB),
          "16 MiB inbox fixture has exact byte length");
    const zan::SyncInboxInfo parsed =
        zan::ParseBoundedOtherDevicesFromInboxJson(exact_16mib);
    Check(parsed.updated_at_ms == 1735000999000LL &&
              parsed.other_devices.size() == 1 &&
              parsed.other_devices[0].device_id == "dev-large" &&
              parsed.other_devices[0].tabs.size() == 1 &&
              parsed.other_devices[0].tabs[0].url == "https://zan.bz/large",
          "ParseBoundedOtherDevicesFromInboxJson parses exact 16 MiB inbox");
  }

  // Exact 16 MiB + 1 B fixture is rejected and returns empty SyncInboxInfo.
  {
    const std::string over_16mib =
        make_exact_size_inbox(static_cast<size_t>(kCap16MiB) + 1u);
    Check(over_16mib.size() == static_cast<size_t>(kCap16MiB) + 1u,
          "16 MiB + 1 B inbox fixture has exact byte length");
    const zan::SyncInboxInfo parsed =
        zan::ParseBoundedOtherDevicesFromInboxJson(over_16mib);
    Check(parsed.updated_at_ms == 0 && parsed.synced_scopes.empty() &&
              parsed.other_devices.empty(),
          "ParseBoundedOtherDevicesFromInboxJson rejects 16 MiB + 1 B inbox");
  }
}

void TestHelperPathsAndTimeouts() {
  Check(zan::ResolveSyncBinaryPath("/Applications/Zan.app/Contents/MacOS",
                                   /*is_macos=*/true) ==
            "/Applications/Zan.app/Contents/MacOS/zan-sync",
        "macOS zan-sync binary path");
  Check(zan::ResolveSyncVersionFilePath("/Applications/Zan.app/Contents/MacOS",
                                        /*is_macos=*/true) ==
            "/Applications/Zan.app/Contents/Resources/zan-version.json",
        "macOS zan-version.json path");
  Check(zan::ResolveSyncBinaryPath(R"(C:\Program Files\Zan\Application)",
                                   /*is_macos=*/false) ==
            R"(C:\Program Files\Zan\Application\zan-sync.exe)",
        "Windows zan-sync.exe binary path");
  Check(zan::ResolveSyncVersionFilePath(R"(C:\Program Files\Zan\Application)",
                                        /*is_macos=*/false) ==
            R"(C:\Program Files\Zan\Application\zan-version.json)",
        "Windows zan-version.json path");

  Check(zan::TimeoutSecondsForSyncCommand("login") == 180,
        "login timeout is 180s");
  Check(zan::TimeoutSecondsForSyncCommand("sync") == 120,
        "sync timeout is 120s");
  Check(zan::TimeoutSecondsForSyncCommand("logout") == 30,
        "logout timeout is 30s");
  Check(zan::TimeoutSecondsForSyncCommand("delete-remote") == 30,
        "delete-remote timeout is 30s");
  Check(zan::TimeoutSecondsForSyncCommand("status") == 30,
        "status timeout is 30s");
  Check(zan::IsAllowedSyncSubcommand("login") &&
            zan::IsAllowedSyncSubcommand("sync") &&
            zan::IsAllowedSyncSubcommand("logout") &&
            zan::IsAllowedSyncSubcommand("delete-remote") &&
            zan::IsAllowedSyncSubcommand("status"),
        "known subcommands allowed");
  Check(!zan::IsAllowedSyncSubcommand("--evil") &&
            !zan::IsAllowedSyncSubcommand(""),
        "unknown subcommands rejected");
  Check(zan::ShouldSkipSyncCommand("sync", ""),
        "sync with empty scopes is skipped");
  Check(zan::ShouldSkipSyncCommand("sync", "   "),
        "sync with whitespace-only scopes is skipped");
  Check(!zan::ShouldSkipSyncCommand("sync", "tabs"),
        "sync with active scope is not skipped");
  Check(!zan::ShouldSkipSyncCommand("login", "") &&
            !zan::ShouldSkipSyncCommand("status", "") &&
            !zan::ShouldSkipSyncCommand("logout", ""),
        "non-sync subcommands are not skipped on empty scopes");
}

void TestHex8Boundaries() {
  Check(zan::sync_policy_detail::Hex8(0u) == "00000000",
        "Hex8(0) formats 8 leading zeros");
  Check(zan::sync_policy_detail::Hex8(0xFFFFFFFFu) == "ffffffff",
        "Hex8(UINT32_MAX) formats all f nibbles");
  Check(zan::sync_policy_detail::Hex8(0x01234567u) == "01234567",
        "Hex8 formats low hex digits in order");
  Check(zan::sync_policy_detail::Hex8(0x89ABCDEFu) == "89abcdef",
        "Hex8 formats high lowercase hex digits in order");
}

void TestOAuthLaunchUrlAndExtractLine() {
  // ExtractAuthUrlLine positive & negative cases
  auto ex1 = zan::ExtractAuthUrlLine(
      "AUTH_URL=https://accounts.google.com/o/oauth2/v2/auth?a=1");
  Check(ex1.has_value() &&
            *ex1 == "https://accounts.google.com/o/oauth2/v2/auth?a=1",
        "ExtractAuthUrlLine parses plain line");
  auto ex2 = zan::ExtractAuthUrlLine(
      "AUTH_URL=https://accounts.google.com/o/oauth2/v2/auth?s=1\r\n");
  Check(ex2.has_value() &&
            *ex2 == "https://accounts.google.com/o/oauth2/v2/auth?s=1",
        "ExtractAuthUrlLine strips CRLF");
  Check(!zan::ExtractAuthUrlLine("AUTH_URL=").has_value(),
        "ExtractAuthUrlLine rejects empty URL");
  Check(!zan::ExtractAuthUrlLine("OTHER=https://accounts.google.com/x")
             .has_value(),
        "ExtractAuthUrlLine rejects wrong prefix");
  std::string huge =
      "AUTH_URL=https://accounts.google.com/" +
      std::string(zan::kMaxAuthUrlLineBytes + 16, 'a');
  Check(!zan::ExtractAuthUrlLine(huge).has_value(),
        "ExtractAuthUrlLine rejects oversized line");

  // ValidateOAuthLaunchUrl production mode
  Check(zan::ValidateOAuthLaunchUrl(
            "https://accounts.google.com/o/oauth2/v2/auth?client_id=abc&state=1"),
        "prod Google OAuth URL allowed");
  const char* kBadProd[] = {
      "",
      "https://accounts.google.com/",
      "http://accounts.google.com/o/oauth2/v2/auth",
      "https://accounts.google.com:8443/o/oauth2/v2/auth",
      "https://user@accounts.google.com/o/oauth2/v2/auth",
      "https://accounts.google.com.evil.com/o/oauth2/v2/auth",
      "https://accounts.google.com/o/oauth2/v2/auth#frag",
      "https://accounts.google.com/o/oauth2/v2/auth\\x",
      "https://accounts.google.com/o/oauth2/v2/auth?a=1 b",
      "https://accounts.google.com/o/oauth2/v2/auth\r\n",
      "http://127.0.0.1:8080/oauth2/auth",
  };
  for (const char* bad : kBadProd) {
    Check(!zan::ValidateOAuthLaunchUrl(bad),
          (std::string("prod must reject: ") + bad).c_str());
  }

  // 1. Official build must always fail-closed on loopback OAuth URLs.
  const std::string official_resolved = zan::ResolveLoopbackBaseUrlForBuild(
      "http://127.0.0.1:18443", /*is_official_build=*/true,
      /*is_isolated_user_data_dir=*/true);
  Check(official_resolved.empty(),
        "official build resolves loopback base to empty");
  Check(!zan::ValidateOAuthLaunchUrl("http://127.0.0.1:18443/oauth/auth",
                                     official_resolved),
        "official build rejects loopback OAuth URL");
  Check(zan::ValidateOAuthLaunchUrl(
            "https://accounts.google.com/o/oauth2/v2/auth", official_resolved),
        "official build still allows Google OAuth URL");

  // 2. Dev build with non-isolated user-data-dir must always fail-closed.
  const std::string non_isolated_resolved = zan::ResolveLoopbackBaseUrlForBuild(
      "http://127.0.0.1:18443", /*is_official_build=*/false,
      /*is_isolated_user_data_dir=*/false);
  Check(non_isolated_resolved.empty(),
        "non-isolated dev build resolves loopback base to empty");
  Check(!zan::ValidateOAuthLaunchUrl("http://127.0.0.1:18443/oauth/auth",
                                     non_isolated_resolved),
        "non-isolated dev build rejects loopback OAuth URL");

  // 3. Dev build with isolated user-data-dir allows exact loopback origin + path.
  const std::string dev_resolved = zan::ResolveLoopbackBaseUrlForBuild(
      "http://127.0.0.1:18443", /*is_official_build=*/false,
      /*is_isolated_user_data_dir=*/true);
  Check(dev_resolved == "http://127.0.0.1:18443",
        "isolated dev build resolves loopback base");
  Check(zan::ValidateOAuthLaunchUrl(
            "http://127.0.0.1:18443/oauth/authorize?state=1", dev_resolved),
        "isolated dev build allows exact loopback OAuth URL");
  Check(zan::ValidateOAuthLaunchUrl(
            "http://127.0.0.1:18443/oauth/authorize?state=1",
            "http://127.0.0.1:18443/"),
        "trailing slash on allowed_loopback_base normalizes and allows exact match");
  Check(zan::ValidateOAuthLaunchUrl(
            "http://[::1]:18443/oauth/authorize?state=1",
            "http://[::1]:18443/"),
        "IPv6 loopback origin normalizes and allows exact match");
  Check(zan::ValidateOAuthLaunchUrl(
            "https://accounts.google.com/o/oauth2/v2/auth?state=1",
            dev_resolved),
        "isolated dev build still allows Google OAuth URL");

  // 4. Origin confusion, boundary, control-char, and hostile base attacks all rejected.
  const char* kBadLoopback[] = {
      "http://127.0.0.1:18444/oauth",
      "http://127.0.0.1:18443.evil.com/oauth",
      "http://127.0.0.1:18443@evil.com/oauth",
      "http://127.0.0.1:18443/",
      "http://127.0.0.1:18443",
      "http://127.0.0.1:18443?x=1",
      "https://127.0.0.1:18443/oauth",
      "http://127.0.0.1:18443/oauth#frag",
      "http://127.0.0.1:18443/oauth\\x",
      "http://127.0.0.1:18443/oauth?a=1 b",
      "http://127.0.0.1:18443/oauth\r\n",
      "http://127.0.0.1:18443/oauth\x01",
      "http://127.0.0.1:18443/oauth\x7f",
  };
  for (const char* bad : kBadLoopback) {
    Check(!zan::ValidateOAuthLaunchUrl(bad, dev_resolved),
          (std::string("loopback must reject: ") + bad).c_str());
  }
  const std::string overlong_loopback =
      "http://127.0.0.1:18443/oauth?pad=" +
      std::string(zan::kMaxAuthUrlLineBytes, 'a');
  Check(!zan::ValidateOAuthLaunchUrl(overlong_loopback, dev_resolved),
        "oversized loopback OAuth URL rejected");
  Check(!zan::ValidateOAuthLaunchUrl("https://evil.com/oauth",
                                     "https://evil.com"),
        "defense-in-depth rejects non-loopback allowed_loopback_base");
  Check(!zan::ValidateOAuthLaunchUrl("http://localhost:18443/oauth",
                                     "http://localhost:18443"),
        "defense-in-depth rejects non-numeric hostname base");
}

void TestBoundedPipeAndProcessCleanup() {
  Check(zan::kSyncTerminateCleanupMs > 0 && zan::kSyncTerminateCleanupMs <= 5000,
        "cleanup budget is strictly bounded");
  Check(zan::kSyncPipePollSliceMs > 0 && zan::kSyncPipePollSliceMs <= 100,
        "pipe poll slice is short");
#if !defined(_WIN32)
  using Clock = std::chrono::steady_clock;
  auto drain_production = [](int fd, std::atomic<bool>& stop_flag,
                             Clock::time_point deadline) -> std::string {
    std::string out;
    uint8_t buf[128];
    while (true) {
      const size_t n = zan::ReadPipeChunkBoundedPosix(
          fd, buf, sizeof(buf), stop_flag, deadline);
      if (n == 0) break;
      out.append(reinterpret_cast<const char*>(buf), n);
    }
    return out;
  };

  // Case 1: write end stays open indefinitely; production
  // ReadPipeChunkBoundedPosix drains buffered bytes and exits promptly when
  // stop_flag is set (no detach, no hang).
  {
    int fds[2] = {-1, -1};
    Check(::pipe(fds) == 0, "case1 pipe");
    const int fl = ::fcntl(fds[0], F_GETFL, 0);
    Check(fl >= 0 && ::fcntl(fds[0], F_SETFL, fl | O_NONBLOCK) == 0,
          "case1 nonblock");
    std::atomic<bool> stop{false};
    const auto t0 = Clock::now();
    std::string captured;
    std::thread reader([&]() {
      captured = drain_production(fds[0], stop, t0 + std::chrono::seconds(5));
    });
    const char* msg =
        "AUTH_URL=https://accounts.google.com/o/oauth2/v2/auth?s=1\n";
    Check(::write(fds[1], msg, std::char_traits<char>::length(msg)) > 0,
          "case1 write");
    stop.store(true, std::memory_order_release);
    reader.join();
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0)
            .count();
    Check(elapsed_ms < 1000,
          "case1 production reader joined promptly while write end remained open");
    auto url = zan::ExtractAuthUrlLine(captured);
    Check(url.has_value() && zan::ValidateOAuthLaunchUrl(*url),
          "case1 drained buffered AUTH_URL even when stop_flag set immediately");
    ::close(fds[0]);
    ::close(fds[1]);
  }

  // Case 2: real child ignoring SIGTERM while holding an OS flock + open
  // stdout, coordinated via readiness pipe (zero fixed sleep); production
  // TerminateProcessBoundedPosix escalates SIGTERM -> SIGKILL, reaps child,
  // and another caller immediately acquires the flock.
  {
    char tmpl[] = "/tmp/zan-sync-proc-test-XXXXXX";
    char* tmpdir = ::mkdtemp(tmpl);
    Check(tmpdir != nullptr, "case2 mkdtemp");
    const std::string lock_path = std::string(tmpdir) + "/helper.lock";
    int ready_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    Check(::pipe(ready_pipe) == 0 && ::pipe(out_pipe) == 0, "case2 pipes");
    const int fl = ::fcntl(out_pipe[0], F_GETFL, 0);
    Check(fl >= 0 && ::fcntl(out_pipe[0], F_SETFL, fl | O_NONBLOCK) == 0,
          "case2 nonblock");

    const pid_t pid = ::fork();
    Check(pid >= 0, "case2 fork");
    if (pid == 0) {
      ::alarm(10);
      ::close(ready_pipe[0]);
      ::close(out_pipe[0]);
      ::signal(SIGTERM, SIG_IGN);
      int lfd = ::open(lock_path.c_str(), O_CREAT | O_RDWR, 0600);
      if (lfd < 0 || ::flock(lfd, LOCK_EX) != 0) ::_exit(2);
      const char ok = 'R';
      if (::write(ready_pipe[1], &ok, 1) != 1) ::_exit(2);
      ::close(ready_pipe[1]);
      for (;;) ::pause();
      ::_exit(0);
    }
    ::close(ready_pipe[1]);
    ::close(out_pipe[1]);

    char ready_byte = 0;
    Check(::read(ready_pipe[0], &ready_byte, 1) == 1 && ready_byte == 'R',
          "case2 child signaled readiness after acquiring flock");
    ::close(ready_pipe[0]);

    int probe_fd = ::open(lock_path.c_str(), O_RDWR);
    Check(probe_fd >= 0, "case2 open lock");
    Check(::flock(probe_fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK,
          "case2 child holds real flock before terminate");

    std::atomic<bool> stop{false};
    const auto t0 = Clock::now();
    std::thread reader([&]() {
      (void)drain_production(out_pipe[0], stop, t0 + std::chrono::seconds(5));
    });

    int exit_code = 0;
    stop.store(true, std::memory_order_release);
    const bool terminated = zan::TerminateProcessBoundedPosix(
        pid, Clock::now() + std::chrono::milliseconds(zan::kSyncTerminateCleanupMs),
        &exit_code);
    reader.join();
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0)
            .count();
    Check(terminated, "case2 production TerminateProcessBoundedPosix confirmed exit");
    Check(exit_code == 128 + SIGKILL,
          "case2 child terminated via SIGKILL escalation");
    Check(elapsed_ms < zan::kSyncTerminateCleanupMs,
          "case2 cleanup finished within 2s deadline");
    Check(::kill(pid, 0) != 0 && errno == ESRCH,
          "case2 child fully exited and reaped");
    Check(::flock(probe_fd, LOCK_EX | LOCK_NB) == 0,
          "case2 flock immediately acquirable after SIGKILL cleanup");
    ::flock(probe_fd, LOCK_UN);
    ::close(probe_fd);
    ::close(out_pipe[0]);
    ::unlink(lock_path.c_str());
    ::rmdir(tmpdir);
  }

  // Case 3: normal exit immediately drains buffered AUTH_URL tail bytes and
  // releases lock for back-to-back restart even if a stray handle holds the
  // write end open.
  {
    std::mutex lock;
    int fds[2] = {-1, -1};
    Check(::pipe(fds) == 0, "case3 pipe");
    const int fl = ::fcntl(fds[0], F_GETFL, 0);
    Check(fl >= 0 && ::fcntl(fds[0], F_SETFL, fl | O_NONBLOCK) == 0,
          "case3 nonblock");
    const auto t0 = Clock::now();
    {
      std::lock_guard<std::mutex> g(lock);
      const char* line =
          "AUTH_URL=https://accounts.google.com/o/oauth2/v2/auth?x=1\n";
      Check(::write(fds[1], line, std::char_traits<char>::length(line)) > 0,
            "case3 write");
      std::atomic<bool> stop{true};
      std::string captured;
      std::thread reader([&]() {
        captured = drain_production(fds[0], stop, t0 + std::chrono::seconds(5));
      });
      reader.join();
      auto url = zan::ExtractAuthUrlLine(captured);
      Check(url.has_value() && zan::ValidateOAuthLaunchUrl(*url),
            "case3 drained buffered tail AUTH_URL on stop without waiting for EOF");
    }
    Check(lock.try_lock(),
          "case3 lock immediately acquirable right after normal exit");
    lock.unlock();
    ::close(fds[0]);
    ::close(fds[1]);
  }

  // Case 4 (P1 regression): stop=true with expired deadline and continuous
  // pipe writer returns 0 immediately (0 bytes); unexpired deadline with
  // continuous writer caps drain at <= kMaxStopDrainBytes.
  {
    int fds[2] = {-1, -1};
    Check(::pipe(fds) == 0, "case4 pipe");
    const int fl_r = ::fcntl(fds[0], F_GETFL, 0);
    const int fl_w = ::fcntl(fds[1], F_GETFL, 0);
    Check(fl_r >= 0 && ::fcntl(fds[0], F_SETFL, fl_r | O_NONBLOCK) == 0,
          "case4 nonblock read");
    Check(fl_w >= 0 && ::fcntl(fds[1], F_SETFL, fl_w | O_NONBLOCK) == 0,
          "case4 nonblock write");
    std::string fill(256, 'A');
    Check(::write(fds[1], fill.data(), fill.size()) > 0, "case4 prefill");

    std::atomic<bool> stop{true};
    uint8_t buf[256];
    const auto expired = Clock::now() - std::chrono::milliseconds(1);
    const size_t got_expired = zan::ReadPipeChunkBoundedPosix(
        fds[0], buf, sizeof(buf), stop, expired);
    Check(got_expired == 0,
          "case4 expired deadline returns 0 immediately even with stop=true and ready data");

    size_t drained = 0;
    size_t remaining = zan::kMaxStopDrainBytes;
    const auto unexpired = Clock::now() + std::chrono::seconds(2);
    while (remaining > 0) {
      (void)::write(fds[1], fill.data(), fill.size());
      const size_t cap = sizeof(buf) < remaining ? sizeof(buf) : remaining;
      const size_t n = zan::ReadPipeChunkBoundedPosix(
          fds[0], buf, cap, stop, unexpired);
      if (n == 0) break;
      drained += n;
      remaining = n >= remaining ? 0 : (remaining - n);
    }
    Check(drained <= zan::kMaxStopDrainBytes && drained > 0,
          "case4 stop drain strictly bounded by kMaxStopDrainBytes");
    ::close(fds[0]);
    ::close(fds[1]);
  }
#endif
}

void TestProjectSyncStatusView() {
  zan::SyncStatusInfo st;
  st.configured = false;
  st.state = "error";
  st.message = "Temporary error";
  st.consecutive_failures = 3;
  st.last_error_offline = true;
  zan::SyncPrefs eff;
  eff.feature_enabled = false;
  eff.enabled = false;

  // !featureEnabled still exposes real build OAuth configured=true
  auto v_disabled = zan::ProjectSyncStatusView(
      st, eff, /*feature_active=*/false, /*in_flight=*/false,
      /*active_op_is_logout=*/false, /*offline=*/false,
      /*oauth_configured=*/true);
  Check(v_disabled.configured,
        "!featureEnabled reports real oauth_configured=true");
  Check(v_disabled.consecutive_failures == 3,
        "online view preserves consecutive_failures");
  Check(v_disabled.last_error_offline,
        "last_error_offline preserved in status view");

  // Offline hides consecutive_failures while keeping last_error_offline
  eff.feature_enabled = true;
  eff.enabled = true;
  auto v_offline = zan::ProjectSyncStatusView(
      st, eff, /*feature_active=*/true, /*in_flight=*/false,
      /*active_op_is_logout=*/false, /*offline=*/true,
      /*oauth_configured=*/true);
  Check(v_offline.consecutive_failures == 0,
        "offline StatusToDict suppresses consecutive_failures");
  Check(v_offline.last_error_offline,
        "offline StatusToDict preserves last_error_offline");

  // In-flight shows syncing
  auto v_inflight = zan::ProjectSyncStatusView(
      st, eff, /*feature_active=*/true, /*in_flight=*/true,
      /*active_op_is_logout=*/false, /*offline=*/false,
      /*oauth_configured=*/true);
  Check(v_inflight.state == "syncing" && v_inflight.message == "Syncing...",
        "in-flight status view shows syncing");
}

void TestSyncRpcAndFailureStatusPolicies() {
  // ResolveSyncRpcSubcommand
  Check(zan::ResolveSyncRpcSubcommand("syncSignIn") == "login",
        "syncSignIn -> login");
  Check(zan::ResolveSyncRpcSubcommand("syncNow") == "sync",
        "syncNow -> sync");
  Check(zan::ResolveSyncRpcSubcommand("syncDisconnect") == "logout",
        "syncDisconnect -> logout");
  Check(zan::ResolveSyncRpcSubcommand("syncDeleteCloudData") == "delete-remote",
        "syncDeleteCloudData -> delete-remote");
  Check(zan::ResolveSyncRpcSubcommand("syncCancelSignIn") == "cancel-login",
        "syncCancelSignIn -> cancel-login");
  Check(!zan::ResolveSyncRpcSubcommand("unknownMethod").has_value(),
        "unknown RPC method returns nullopt");

  // ResolvePostLoginFailureStatus preserves paused_reauth & identity
  zan::SyncStatusInfo prev;
  prev.state = "paused_reauth";
  prev.message = "Session expired.";
  prev.account_email = "lin@example.com";
  prev.device_id = "dev-1";
  for (const char* next_state : {"error", "signed_out", "paused_reauth"}) {
    zan::SyncStatusInfo nxt;
    nxt.state = next_state;
    if (std::string_view(next_state) == "error") nxt.message.clear();
    auto resolved = zan::ResolvePostLoginFailureStatus(prev, nxt);
    Check(resolved.state == "paused_reauth",
          "reauth failure preserves paused_reauth");
    Check(resolved.message == "Session expired.",
          "reauth failure backfills message");
    Check(resolved.account_email == "lin@example.com" &&
              resolved.device_id == "dev-1",
          "reauth failure backfills account_email and device_id");
  }
  zan::SyncStatusInfo prev_so;
  prev_so.state = "signed_out";
  zan::SyncStatusInfo nxt_err;
  nxt_err.state = "error";
  nxt_err.message = "Timed out";
  auto non_reauth = zan::ResolvePostLoginFailureStatus(prev_so, nxt_err);
  Check(non_reauth.state == "error" && non_reauth.message == "Timed out",
        "non-paused_reauth login error stays error");

  // NormalizeNonZeroExitStatus: only sync preserves signed_out; empty or
  // default "Sync is off" copy is replaced with error copy on non-sync error.
  zan::SyncStatusInfo so;
  so.state = "signed_out";
  so.message = "Sync is off";
  Check(zan::NormalizeNonZeroExitStatus("sync", so).state == "signed_out",
        "sync non-zero exit preserves signed_out");
  for (const char* sub : {"logout", "delete-remote", "login"}) {
    auto res = zan::NormalizeNonZeroExitStatus(sub, so);
    Check(res.state == "error" &&
              res.message == "Sync could not finish — will try again later.",
          "non-sync non-zero exit converts signed_out and replaces Sync is off");
  }
  zan::SyncStatusInfo reauth;
  reauth.state = "paused_reauth";
  Check(zan::NormalizeNonZeroExitStatus("logout", reauth).state ==
            "paused_reauth",
        "non-zero exit preserves paused_reauth");
}

void TestValidateLoopbackEndpointUrl() {
  // Positive boundary cases
  Check(zan::ValidateLoopbackEndpointUrl("http://127.0.0.1:1"),
        "ipv4 min port 1 allowed");
  Check(zan::ValidateLoopbackEndpointUrl("http://127.0.0.1:65535"),
        "ipv4 max port 65535 allowed");
  Check(zan::ValidateLoopbackEndpointUrl("http://127.0.0.1:8080/drive/v3"),
        "ipv4 with path allowed");
  Check(zan::ValidateLoopbackEndpointUrl("http://[::1]:1"),
        "ipv6 min port 1 allowed");
  Check(zan::ValidateLoopbackEndpointUrl("http://[::1]:65535/oauth2/token"),
        "ipv6 max port 65535 with path allowed");
  Check(zan::NormalizeLoopbackBaseUrl("http://127.0.0.1:8080///") ==
            "http://127.0.0.1:8080",
        "NormalizeLoopbackBaseUrl strips trailing slashes");
  Check(zan::NormalizeLoopbackBaseUrl("http://localhost:8080").empty(),
        "NormalizeLoopbackBaseUrl rejects localhost");
  // Identity-based loopback dir isolation matrix
  Check(!zan::IsIsolatedLoopbackDirIdentity(false, true, false, false, true, false),
        "missing switch dir rejected");
  Check(!zan::IsIsolatedLoopbackDirIdentity(true, false, false, false, true, false),
        "missing effective dir rejected");
  Check(!zan::IsIsolatedLoopbackDirIdentity(true, true, false, false, true, false),
        "switch != effective identity rejected");
  Check(!zan::IsIsolatedLoopbackDirIdentity(true, true, true, true, false, true),
        "effective == default identity rejected");
  Check(!zan::IsIsolatedLoopbackDirIdentity(true, true, true, false, false, false),
        "default kError fails closed");
  Check(zan::IsIsolatedLoopbackDirIdentity(true, true, true, false, true, false),
        "default kNotFound with matching switch/effective accepted");
  Check(zan::IsIsolatedLoopbackDirIdentity(true, true, true, true, false, false),
        "distinct default kFound with matching switch/effective accepted");
#if !defined(_WIN32)
  {
    char tmpl[] = "/tmp/zan-lb-id-test-XXXXXX";
    char* root = ::mkdtemp(tmpl);
    Check(root != nullptr, "mkdtemp for identity test");
    const std::string iso = std::string(root) + "/iso";
    const std::string def = std::string(root) + "/def";
    const std::string sym = std::string(root) + "/iso-link";
    const std::string dotdot = std::string(root) + "/def/../iso";
    Check(::mkdir(iso.c_str(), 0700) == 0 && ::mkdir(def.c_str(), 0700) == 0,
          "mkdir iso and def");
    Check(::symlink(iso.c_str(), sym.c_str()) == 0, "symlink iso-link");
    struct stat st_iso {}, st_def {}, st_sym {}, st_dot {};
    Check(::stat(iso.c_str(), &st_iso) == 0 && ::stat(def.c_str(), &st_def) == 0 &&
              ::stat(sym.c_str(), &st_sym) == 0 && ::stat(dotdot.c_str(), &st_dot) == 0,
          "stat all paths");
    const bool sym_same = st_sym.st_dev == st_iso.st_dev && st_sym.st_ino == st_iso.st_ino;
    const bool dot_same = st_dot.st_dev == st_iso.st_dev && st_dot.st_ino == st_iso.st_ino;
    const bool def_same = st_def.st_dev == st_iso.st_dev && st_def.st_ino == st_iso.st_ino;
    Check(zan::IsIsolatedLoopbackDirIdentity(true, true, sym_same, true, false, def_same),
          "symlink to isolated dir matches effective identity");
    Check(zan::IsIsolatedLoopbackDirIdentity(true, true, dot_same, true, false, def_same),
          "dotdot path to isolated dir matches effective identity");
    Check(!zan::IsIsolatedLoopbackDirIdentity(true, true, sym_same, true, false, true),
          "symlink aliasing default dir rejected");
    ::unlink(sym.c_str());
    ::rmdir(iso.c_str());
    ::rmdir(def.c_str());
    ::rmdir(root);
  }
#endif
  Check(zan::ResolveLoopbackBaseUrlForBuild("http://127.0.0.1:8080",
                                            /*is_official_build=*/true,
                                            /*is_isolated_user_data_dir=*/true)
            .empty(),
        "official build rejects loopback override switch");
  Check(zan::ResolveLoopbackBaseUrlForBuild(
            "http://127.0.0.1:8080",
            /*is_official_build=*/false,
            /*is_isolated_user_data_dir=*/false)
            .empty(),
        "non-isolated user-data-dir rejects loopback override switch");
  Check(zan::ResolveLoopbackBaseUrlForBuild(
            "http://127.0.0.1:8080/",
            /*is_official_build=*/false,
            /*is_isolated_user_data_dir=*/true) == "http://127.0.0.1:8080",
        "non-official build with isolated user-data-dir accepts loopback");

  // Adversarial negative cases
  const char* kBad[] = {
      "",
      "http://localhost:8080",
      "http://localhost:8080/drive/v3",
      "http://0.0.0.0:8080",
      "http://127.0.0.2:8080",
      "http://[::ffff:127.0.0.1]:8080",
      "http://[::2]:8080",
      "http://127.0.0.1.evil.com:8080",
      "http://127.0.0.1@evil.com:8080",
      "http://user:pass@127.0.0.1:8080",
      "http://[::1].evil.com:8080",
      "http://127.0.0.1.:8080",
      "https://127.0.0.1:8080",
      "https://[::1]:8080",
      "HTTP://127.0.0.1:8080",
      "http://127.0.0.1",
      "http://127.0.0.1:",
      "http://127.0.0.1:0",
      "http://127.0.0.1:08080",
      "http://127.0.0.1:65536",
      "http://127.0.0.1:999999",
      "http://127.0.0.1:abc",
      "http://127.0.0.1:8080?x=1",
      "http://127.0.0.1:8080#frag",
      "http://127.0.0.1:8080/a b",
      "http://127.0.0.1:8080/a\r\nb",
      "http://127.0.0.1:8080/a\\b",
      "http://[::1]:0",
      "http://[::1]:65536",
  };
  for (const char* bad : kBad) {
    Check(!zan::ValidateLoopbackEndpointUrl(bad),
          (std::string("must reject loopback url: ") + bad).c_str());
  }
}

void TestScopeAdapterWiringPolicies() {
  // Default-off zero side-effects: all adapters stay off.
  zan::SyncPrefs off;
  Check(zan::ComputeDesiredSyncAdapters(false, false, off) ==
            zan::SyncAdapterDesiredSet{false, false, false},
        "default-off prefs desire zero adapters");

  // Feature disabled forces all adapters off even if enabled+scopes are true.
  zan::SyncPrefs feat_off;
  feat_off.feature_enabled = false;
  feat_off.enabled = true;
  feat_off.history = true;
  feat_off.bookmarks = true;
  feat_off.extensions = true;
  Check(zan::ComputeDesiredSyncAdapters(false, false, feat_off) ==
            zan::SyncAdapterDesiredSet{false, false, false},
        "feature_enabled=false desires zero adapters");

  // Sync enabled=false forces all adapters off.
  zan::SyncPrefs sync_off = feat_off;
  sync_off.feature_enabled = true;
  sync_off.enabled = false;
  Check(zan::ComputeDesiredSyncAdapters(false, false, sync_off) ==
            zan::SyncAdapterDesiredSet{false, false, false},
        "enabled=false desires zero adapters");

  // Active with default opt-in OFF extensions.
  zan::SyncPrefs active;
  active.feature_enabled = true;
  active.enabled = true;
  active.history = true;
  active.bookmarks = true;
  active.extensions = false;
  Check(zan::ComputeDesiredSyncAdapters(false, false, active) ==
            zan::SyncAdapterDesiredSet{true, true, false},
        "per-scope gating keeps extensions off when opt-in is false");

  // Shutdown or permanent profile deletion tears down all adapters.
  active.extensions = true;
  Check(zan::ComputeDesiredSyncAdapters(false, false, active) ==
            zan::SyncAdapterDesiredSet{true, true, true},
        "all 3 adapters active when enabled");
  Check(zan::ComputeDesiredSyncAdapters(true, false, active) ==
            zan::SyncAdapterDesiredSet{false, false, false},
        "shutting_down tears down all adapters");
  Check(zan::ComputeDesiredSyncAdapters(false, true, active) ==
            zan::SyncAdapterDesiredSet{false, false, false},
        "permanently_deleted tears down all adapters");

  // Bounded adapter warmup backoff: 1s -> 2s -> 4s -> stop.
  Check(zan::ComputeAdapterWarmupDelayMs(-1) == std::nullopt,
        "negative retry index stops warmup");
  Check(zan::ComputeAdapterWarmupDelayMs(0) == 1000, "warmup retry 0 is 1000ms");
  Check(zan::ComputeAdapterWarmupDelayMs(1) == 2000, "warmup retry 1 is 2000ms");
  Check(zan::ComputeAdapterWarmupDelayMs(2) == 4000, "warmup retry 2 is 4000ms");
  Check(zan::ComputeAdapterWarmupDelayMs(3) == std::nullopt,
        "warmup retry 3 terminates bounded loop");

  // Exact History ACK generation gate.
  Check(zan::ShouldAckHistoryExport(7, true, 3, 3, false, false),
        "valid sync success in matching session gen ACKs history");
  Check(!zan::ShouldAckHistoryExport(0, true, 3, 3, false, false),
        "seq=0 never ACKs");
  Check(!zan::ShouldAckHistoryExport(7, false, 3, 3, false, false),
        "failed sync never ACKs");
  Check(!zan::ShouldAckHistoryExport(7, true, 2, 3, false, false),
        "stale op_gen after logout/re-login never ACKs");
  Check(!zan::ShouldAckHistoryExport(7, true, 3, 3, true, false),
        "shutting_down never ACKs");
  Check(!zan::ShouldAckHistoryExport(7, true, 3, 3, false, true),
        "permanently_deleted never ACKs");

  // P0-1 & #1735: Persisted owner verification & two-level cleanup gating
  // (no any_state_file_exists skip; kFullWipe never downgrades to kTombstonesOnly).
  Check(zan::NormalizeSyncAccountEmail("  Lin@Example.COM ") ==
            "lin@example.com",
        "owner email normalized to trimmed lowercase");
  Check(zan::ComputeCleanupLevelForOwner(false, "", "kai@example.com") ==
            zan::SyncCleanupLevel::kFullWipe,
        "missing/invalid owner requires kFullWipe even with no adapter state files");
  Check(zan::ComputeCleanupLevelForOwner(true, "lin@example.com",
                                         "kai@example.com") ==
            zan::SyncCleanupLevel::kFullWipe,
        "account switch (A -> B) requires kFullWipe even with no adapter state files");
  Check(zan::ComputeCleanupLevelForOwner(true, "Lin@Example.com",
                                         "lin@example.com") ==
            zan::SyncCleanupLevel::kNone,
        "same account re-login with no pending preserves offline state");
  Check(zan::ComputeCleanupLevelForOwner(
            true, "lin@example.com", "lin@example.com",
            zan::SyncCleanupLevel::kTombstonesOnly) ==
            zan::SyncCleanupLevel::kTombstonesOnly,
        "same account re-login replays pending kTombstonesOnly without wiping offline history");
  Check(zan::ComputeCleanupLevelForOwner(
            true, "lin@example.com", "kai@example.com",
            zan::SyncCleanupLevel::kTombstonesOnly) ==
            zan::SyncCleanupLevel::kFullWipe,
        "account switch upgrades pending kTombstonesOnly to kFullWipe");
  Check(zan::MergeSyncCleanupLevel(zan::SyncCleanupLevel::kFullWipe,
                                   zan::SyncCleanupLevel::kTombstonesOnly) ==
            zan::SyncCleanupLevel::kFullWipe,
        "kFullWipe never downgrades to kTombstonesOnly");
  Check(zan::MergeSyncCleanupLevel(zan::SyncCleanupLevel::kTombstonesOnly,
                                   zan::SyncCleanupLevel::kFullWipe) ==
            zan::SyncCleanupLevel::kFullWipe,
        "kTombstonesOnly upgrades cleanly to kFullWipe");
  Check(zan::MergeSyncCleanupLevel(zan::SyncCleanupLevel::kNone,
                                   zan::SyncCleanupLevel::kTombstonesOnly) ==
            zan::SyncCleanupLevel::kTombstonesOnly,
        "normal sign-out sets kTombstonesOnly from kNone");
  Check(zan::ParseLocalCleanupPendingMarker(
            zan::SyncFileProbeStatus::kExists, true,
            zan::SerializeLocalCleanupPendingMarker(
                zan::SyncCleanupLevel::kTombstonesOnly),
            zan::SyncFileProbeStatus::kNotFound) ==
            zan::SyncCleanupLevel::kTombstonesOnly,
        "serialized kTombstonesOnly marker round-trips");
  Check(zan::ParseLocalCleanupPendingMarker(
            zan::SyncFileProbeStatus::kExists, true, "1",
            zan::SyncFileProbeStatus::kNotFound) ==
            zan::SyncCleanupLevel::kFullWipe,
        "legacy local pending marker fails closed to kFullWipe");
  Check(zan::ParseLocalCleanupPendingMarker(
            zan::SyncFileProbeStatus::kExists, false, "",
            zan::SyncFileProbeStatus::kNotFound) ==
            zan::SyncCleanupLevel::kFullWipe,
        "unreadable local pending marker fails closed to kFullWipe");
  Check(zan::ParseLocalCleanupPendingMarker(
            zan::SyncFileProbeStatus::kExists, true, "tombstones",
            zan::SyncFileProbeStatus::kExists) ==
            zan::SyncCleanupLevel::kFullWipe,
        "helper pending marker overrides local kTombstonesOnly to kFullWipe");
  Check(zan::ParseLocalCleanupPendingMarker(
            zan::SyncFileProbeStatus::kNotFound, false, "",
            zan::SyncFileProbeStatus::kNotFound) ==
            zan::SyncCleanupLevel::kNone,
        "absent markers parse as kNone");
  Check(!zan::ParseLocalCleanupPendingMarker(
             zan::SyncFileProbeStatus::kError, false, "",
             zan::SyncFileProbeStatus::kNotFound)
             .has_value() &&
            !zan::ParseLocalCleanupPendingMarker(
                 zan::SyncFileProbeStatus::kNotFound, false, "",
                 zan::SyncFileProbeStatus::kError)
                 .has_value(),
        "stat/probe I/O errors fail closed without downgrading or skipping cleanup");
  Check(zan::ShouldDeleteHelperCleanupMarker(
            zan::SyncFileProbeStatus::kExists,
            zan::SyncCleanupLevel::kFullWipe) &&
            !zan::ShouldDeleteHelperCleanupMarker(
                zan::SyncFileProbeStatus::kNotFound,
                zan::SyncCleanupLevel::kFullWipe) &&
            !zan::ShouldDeleteHelperCleanupMarker(
                zan::SyncFileProbeStatus::kNotFound,
                zan::SyncCleanupLevel::kTombstonesOnly) &&
            !zan::ShouldDeleteHelperCleanupMarker(
                zan::SyncFileProbeStatus::kError,
                zan::SyncCleanupLevel::kFullWipe) &&
            !zan::ShouldDeleteHelperCleanupMarker(
                zan::SyncFileProbeStatus::kExists,
                zan::SyncCleanupLevel::kTombstonesOnly),
        "helper cleanup marker deleted only when observed kExists and consumed by kFullWipe");
  Check(zan::ResolveDeleteRemoteOutcome(zan::SyncFileProbeStatus::kExists,
                                        "error") ==
            zan::DeleteRemoteOutcome::kCommittedFullWipe &&
            zan::ResolveDeleteRemoteOutcome(zan::SyncFileProbeStatus::kNotFound,
                                            "signed_out") ==
                zan::DeleteRemoteOutcome::kSignedOutTombstonesOnly &&
            zan::ResolveDeleteRemoteOutcome(zan::SyncFileProbeStatus::kNotFound,
                                            "error") ==
                zan::DeleteRemoteOutcome::kNotCommitted &&
            zan::ResolveDeleteRemoteOutcome(zan::SyncFileProbeStatus::kError,
                                            "error") ==
                zan::DeleteRemoteOutcome::kProbeErrorFailClosed &&
            zan::ResolveDeleteRemoteOutcome(zan::SyncFileProbeStatus::kError,
                                            "signed_out") ==
                zan::DeleteRemoteOutcome::kProbeErrorFailClosed,
        "delete-remote three-state probe: only kExists wipes; kError fails closed without destructive wipe");
  // LoginSession state-machine invariants: A -> B -> A stale verify / sync
  // replies cannot unlock, ACK, or finish newer ops; LoginCommitting is
  // non-cancellable; kCleanupFailed blocks adapters/export/shutdown-flush until
  // a retry transitions to kReady.
  {
    zan::LoginSession s;
    Check(!s.can_construct_adapters() && !s.can_show_devices() &&
              !s.can_export() && !s.can_flush_on_shutdown(),
          "kSignedOut blocks adapters, devices, export, and shutdown flush");
    Check(!s.StartOp(zan::LoginSessionOpKind::kSync).has_value(),
          "kSignedOut cannot start sync op");

    // A -> B -> A verification race: stale A1 and B2 replies cannot unlock A3.
    const uint64_t g_a1 = s.BeginVerifyOwner("Lin@Example.COM");
    Check(s.phase == zan::LoginSessionPhase::kVerifyingOwner &&
              !s.can_construct_adapters() && !s.can_export() &&
              !s.StartOp(zan::LoginSessionOpKind::kLogin).has_value() &&
              !s.StartOp(zan::LoginSessionOpKind::kLogout).has_value() &&
              !s.StartOp(zan::LoginSessionOpKind::kSync).has_value() &&
              !s.StartOp(zan::LoginSessionOpKind::kDeleteRemote).has_value(),
          "kVerifyingOwner blocks adapters, export, and overlapping account/sync ops");
    const uint64_t g_b2 = s.BeginVerifyOwner("kai@example.com");
    const uint64_t g_a3 = s.BeginVerifyOwner("lin@example.com");
    Check(!s.CompleteVerifyOwner(g_a1, "lin@example.com", true) &&
              s.phase == zan::LoginSessionPhase::kVerifyingOwner,
          "stale A1 verify reply cannot unlock A3");
    Check(!s.CompleteVerifyOwner(g_b2, "kai@example.com", false) &&
              s.phase == zan::LoginSessionPhase::kVerifyingOwner,
          "stale B2 failure cannot poison A3 into kCleanupFailed");
    Check(!s.CompleteVerifyOwner(g_a3, "kai@example.com", true) &&
              s.phase == zan::LoginSessionPhase::kVerifyingOwner,
          "email mismatch on current generation cannot unlock");
    Check(s.CompleteVerifyOwner(g_a3, "Lin@Example.com", true) && s.is_ready() &&
              s.can_construct_adapters() && s.can_show_devices() &&
              s.can_export() && s.can_flush_on_shutdown(),
          "matching A3 verify reply transitions to kReady");

    // Sync token & A -> B -> A stale sync reply cannot ACK or finish new op.
    const auto sync_a = s.StartOp(zan::LoginSessionOpKind::kSync);
    Check(sync_a.has_value() && s.is_busy() && s.is_sync_op() &&
              !s.can_flush_on_shutdown() &&
              s.MatchesOpForPostSync(*sync_a, "Lin@Example.com") &&
              !s.MatchesOpForPostSync(*sync_a, "kai@example.com"),
          "active sync op matches only its own account and blocks shutdown flush");
    const uint64_t g_b4 = s.BeginVerifyOwner("kai@example.com");
    Check(!s.MatchesOpForPostSync(*sync_a, "lin@example.com"),
          "account switch invalidates in-flight sync post-apply/ACK");
    Check(s.FinishOp(*sync_a) && !s.is_busy(),
          "in-flight sync settles its own token cleanly");
    Check(s.CompleteVerifyOwner(g_b4, "kai@example.com", true),
          "B4 verify succeeds");
    const auto sync_b = s.StartOp(zan::LoginSessionOpKind::kSync);
    Check(sync_b.has_value() && !s.FinishOp(*sync_a) && s.is_busy(),
          "stale sync_a token cannot finish newer sync_b");
    Check(s.FinishOp(*sync_b) && !s.is_busy(), "sync_b finishes itself");

    // Same-account consecutive syncs get distinct op_id tokens: old op1 cannot
    // match or finish newer op2.
    const auto sync_b2 = s.StartOp(zan::LoginSessionOpKind::kSync);
    Check(sync_b2.has_value() && *sync_b2 != *sync_b &&
              !s.MatchesOp(*sync_b) &&
              !s.MatchesOpForPostSync(*sync_b, "kai@example.com") &&
              !s.FinishOp(*sync_b) && s.is_busy() && s.FinishOp(*sync_b2),
          "consecutive same-account sync gets distinct op_id; old op1 cannot match/finish op2");

    // LoginCommitting is busy and non-cancellable; kLogin is cancellable.
    const auto login_op = s.StartOp(zan::LoginSessionOpKind::kLogin);
    Check(login_op.has_value() && s.is_login_cancellable(),
          "kLogin is cancellable before commit");
    const auto committing = s.CommitLogin(*login_op);
    Check(committing.has_value() && s.is_busy() && !s.is_login_cancellable() &&
              !s.CancelLogin(),
          "kLoginCommitting is busy and cannot be cancelled");
    Check(!s.FinishOp(*login_op) && s.FinishOp(*committing) && !s.is_busy(),
          "only committing token finishes committed login");
    const auto login2 = s.StartOp(zan::LoginSessionOpKind::kLogin);
    Check(login2.has_value() && s.CancelLogin() &&
              s.phase == zan::LoginSessionPhase::kSignedOut && s.is_busy() &&
              s.FinishOp(*login2),
          "CancelLogin bumps gen and signs out while waiting for helper exit");

    // kCleanupFailed blocks adapters/devices/export/shutdown-flush until retry succeeds.
    const uint64_t g_fail = s.BeginVerifyOwner("lin@example.com");
    Check(s.CompleteVerifyOwner(g_fail, "lin@example.com", false) &&
              s.is_cleanup_failed() && !s.can_construct_adapters() &&
              !s.can_show_devices() && !s.can_export() &&
              !s.can_flush_on_shutdown(),
          "kCleanupFailed blocks adapters, devices, export, and shutdown flush");
    const uint64_t g_retry = s.BeginVerifyOwner("lin@example.com");
    Check(s.CompleteVerifyOwner(g_retry, "lin@example.com", true) &&
              s.can_construct_adapters() && s.can_flush_on_shutdown(),
          "retry verify success transitions kCleanupFailed -> kReady");
  }

  // P1-4: Strict scope intersection + adapter instance generation gate.
  Check(zan::ShouldApplySyncedScope(true, true, true, false, 2, 2),
        "matching requested, inbox, enabled, non-cancelled, same gen applies");
  Check(!zan::ShouldApplySyncedScope(false, true, true, false, 2, 2),
        "scope toggled ON mid-sync (not requested) waits for next sync");
  Check(!zan::ShouldApplySyncedScope(true, false, true, false, 2, 2),
        "scope absent from inbox synced_scopes is not applied/ACKed");
  Check(!zan::ShouldApplySyncedScope(true, true, false, false, 2, 2),
        "scope toggled OFF mid-sync is not applied/ACKed");
  Check(!zan::ShouldApplySyncedScope(true, true, true, true, 2, 2),
        "cancelled sync never applies/ACKs");
  Check(!zan::ShouldApplySyncedScope(true, true, true, false, 2, 3),
        "recreated adapter instance gen mismatch blocks stale apply/ACK");

  // P2-8: Persistent adapter state load error surfaces as error status.
  zan::SyncStatusInfo synced_view;
  synced_view.state = "synced";
  synced_view.message = "Synced";
  zan::SyncStatusInfo err_view =
      zan::ApplyAdapterErrorToStatusView(synced_view, true, true);
  Check(err_view.state == "error" && !err_view.message.empty(),
        "adapter state load error surfaces explicit error status");
  Check(zan::ApplyAdapterErrorToStatusView(synced_view, false, true).state ==
            "synced",
        "disabled sync does not override status view");
  zan::SyncStatusInfo syncing_view;
  syncing_view.state = "syncing";
  Check(zan::ApplyAdapterErrorToStatusView(syncing_view, true, true).state ==
            "syncing",
        "syncing status preserved while op in flight");

  // Shutdown stale-outbox guard across all 5 scopes + history pending queue.
  zan::SyncPrefs p_hist;
  p_hist.history = true;
  Check(zan::ShouldSkipShutdownFlushForStaleOutbox(1, 2, p_hist, false),
        "stale dirty_seq with history enabled skips shutdown flush");
  Check(zan::ShouldSkipShutdownFlushForStaleOutbox(2, 2, p_hist, true),
        "history pending changes skips shutdown flush even when dirty_seq matches");
  Check(!zan::ShouldSkipShutdownFlushForStaleOutbox(2, 2, p_hist, false),
        "clean dirty_seq and no history pending allows shutdown flush");
  zan::SyncPrefs p_bm;
  p_bm.bookmarks = true;
  Check(zan::ShouldSkipShutdownFlushForStaleOutbox(1, 2, p_bm, false),
        "stale dirty_seq with bookmarks enabled skips shutdown flush");
  zan::SyncPrefs p_ext;
  p_ext.extensions = true;
  Check(zan::ShouldSkipShutdownFlushForStaleOutbox(1, 2, p_ext, false),
        "stale dirty_seq with extensions enabled skips shutdown flush");
  Check(!zan::ShouldSkipShutdownFlushForStaleOutbox(1, 2, off, true),
        "all scopes off does not trigger stale-outbox skip");

  // R3 P0-1: Astra parked-outbox guard & authoritative state.json conflict check.
  Check(!zan::ShouldApplyPostSyncForAccount("", "lin@example.com"),
        "empty in-flight account refuses ACK/replay");
  Check(!zan::ShouldApplyPostSyncForAccount("lin@example.com", ""),
        "empty result account refuses ACK/replay");
  Check(!zan::ShouldApplyPostSyncForAccount("lin@example.com",
                                            "kai@example.com"),
        "account switch mid-sync (A outbox parked, B result) refuses ACK/replay");
  Check(zan::ShouldApplyPostSyncForAccount("Lin@Example.com",
                                           "lin@example.com"),
        "matching account allows post-sync ACK/replay");
  Check(!zan::IsStateAccountConflicting("lin@example.com", ""),
        "absent state.json email is not a conflict");
  Check(!zan::IsStateAccountConflicting("lin@example.com", "Lin@Example.COM"),
        "matching state.json email is not a conflict");
  Check(zan::IsStateAccountConflicting("lin@example.com", "kai@example.com"),
        "conflicting state.json email fails closed");
  Check(zan::IsStateAccountConflicting("", "kai@example.com"),
        "empty expected email with state.json owner fails closed");

  // R3 P1-3: delete-remote cleanup pending marker & visible error in signed_out.
  Check(zan::ComputeCleanupLevelForOwner(
            true, "lin@example.com", "lin@example.com",
            zan::SyncCleanupLevel::kFullWipe) ==
            zan::SyncCleanupLevel::kFullWipe,
        "full-wipe pending marker forces cleanup retry on next startup");
  zan::SyncStatusInfo signed_out_view;
  signed_out_view.state = "signed_out";
  signed_out_view.message = "Sync is off";
  zan::SyncStatusInfo cleanup_err = zan::ApplyAdapterErrorToStatusView(
      signed_out_view, /*sync_enabled=*/false, /*has_adapter_error=*/true,
      /*cleanup_failed=*/true);
  Check(cleanup_err.state == "error" && !cleanup_err.message.empty(),
        "delete-remote cleanup failure remains visible even in signed_out/disabled");

  // R3 P2-8: SyncedScopesFromMask derives all 5 scopes cleanly.
  const auto all_scopes = zan::SyncedScopesFromMask({true, true, true, true, true});
  Check(all_scopes.size() == 5 && all_scopes[0] == "tabs" &&
            all_scopes[1] == "history" && all_scopes[2] == "spaces" &&
            all_scopes[3] == "bookmarks" && all_scopes[4] == "extensions",
        "SyncedScopesFromMask maps all 5 scopes in canonical order");

  // R3+ P1-2: >64 KiB (90 KiB) valid state.json parses cleanly; corrupt/oversized -> kError.
  std::string large_state = "{\"device_id\":\"dev-1\",\"account_email\":\"Lin@Example.COM\",\"history_cursors\":{";
  for (int i = 0; i < 1900; ++i) {
    if (i > 0) large_state += ",";
    large_state += "\"v1/devices/dev-1/history/2026-12-29T" +
                   std::to_string(i) + ".jsonl\":12345";
  }
  large_state += "}}";
  Check(large_state.size() > 65536 && large_state.size() < zan::kMaxSyncStateJsonBytes,
        "90 KiB+ state.json exceeds legacy 64 KiB cap");
  const auto ok_large = zan::ParseStateAccountEmailJson(large_state);
  Check(ok_large.status == zan::SyncStateEmailReadStatus::kOk &&
            ok_large.account_email == "lin@example.com",
        "90 KiB+ valid state.json parses authoritative account_email");
  const auto bad_json = zan::ParseStateAccountEmailJson("{corrupt");
  Check(bad_json.status == zan::SyncStateEmailReadStatus::kError,
        "corrupt state.json fails closed with kError");
  const auto bad_type = zan::ParseStateAccountEmailJson("{\"account_email\":123}");
  Check(bad_type.status == zan::SyncStateEmailReadStatus::kError,
        "non-string account_email in state.json fails closed with kError");
  const auto empty_state = zan::ParseStateAccountEmailJson("");
  Check(empty_state.status == zan::SyncStateEmailReadStatus::kError,
        "empty state.json fails closed with kError");

  // R5 P1-2: Strict RFC 3629 UTF-8 validation in ParseStateAccountEmailJson.
  const std::string invalid_ff("{\"account_email\":\"b@exam\xffple.org\"}");
  Check(zan::ParseStateAccountEmailJson(invalid_ff).status ==
            zan::SyncStateEmailReadStatus::kError,
        "0xFF byte in state.json fails closed with kError");
  const std::string overlong("{\"account_email\":\"b@\xc0\xaf.org\"}");
  Check(zan::ParseStateAccountEmailJson(overlong).status ==
            zan::SyncStateEmailReadStatus::kError,
        "overlong UTF-8 in state.json fails closed with kError");
  const std::string surrogate("{\"account_email\":\"b@\xed\xa0\x80.org\"}");
  Check(zan::ParseStateAccountEmailJson(surrogate).status ==
            zan::SyncStateEmailReadStatus::kError,
        "UTF-16 surrogate in state.json fails closed with kError");
  const std::string truncated("{\"account_email\":\"b@\xe2\x82.org\"}");
  Check(zan::ParseStateAccountEmailJson(truncated).status ==
            zan::SyncStateEmailReadStatus::kError,
        "truncated multibyte UTF-8 in state.json fails closed with kError");

  // R5 P0 & P1-1: Account mismatch non-synced projection & delete-remote committed error.
  zan::SyncStatusInfo switched;
  switched.state = "idle";
  switched.account_email = "kai@example.com";
  switched.last_sync_ms = 0;
  switched.message = "Sync account changed — refreshing.";
  zan::SyncPrefs active_prefs;
  active_prefs.feature_enabled = true;
  active_prefs.enabled = true;
  const zan::SyncStatusInfo switched_view = zan::ProjectSyncStatusView(
      switched, active_prefs, /*feature_active=*/true, /*in_flight=*/false,
      /*active_op_is_logout=*/false, /*offline=*/false, std::nullopt);
  Check(switched_view.state == "idle" && switched_view.last_sync_ms == 0 &&
            switched_view.synced_scopes.empty(),
        "account-mismatch settled view is idle (never synced)");

  zan::SyncStatusInfo del_err;
  del_err.state = "error";
  del_err.message = "inbox.json could not be removed";
  zan::SyncPrefs disabled_prefs;
  disabled_prefs.feature_enabled = true;
  disabled_prefs.enabled = false;
  const zan::SyncStatusInfo del_err_view = zan::ProjectSyncStatusView(
      del_err, disabled_prefs, /*feature_active=*/true, /*in_flight=*/false,
      /*active_op_is_logout=*/false, /*offline=*/false, std::nullopt);
  Check(del_err_view.state == "error" && !del_err_view.enabled &&
            del_err_view.message == "inbox.json could not be removed",
        "delete-remote committed helper error remains visible after disabling sync");

  // R5 P1: Account switch with transient failure (e.g. HTTP 429) invalidates A,
  // then re-verifies B's owner so backoff retry is not stuck on unverified owner.
  Check(!zan::ShouldApplyPostSyncForAccount("lin@example.com",
                                            "kai@example.com"),
        "transient 429 returning B during A sync detects account switch");
  {
    zan::LoginSession s;
    const uint64_t g_b = s.BeginVerifyOwner("kai@example.com");
    Check(!s.can_construct_adapters() && !s.can_export(),
          "re-verifying B blocks sync until owner verification completes");
    Check(s.CompleteVerifyOwner(g_b, "kai@example.com", true) &&
              s.can_construct_adapters() && s.can_export(),
          "verified B owner unblocks backoff retry after transient 429");
  }
}

void TestImplicitDefaultSpacePinnedTabCodec() {
  // Implicit Default space (`""`) encodes to canonical non-empty wire sentinel
  // and decodes reversibly back to `""`.
  const auto enc_default = zan::EncodeSyncPinnedTabSpaceId("");
  Check(enc_default.has_value() &&
            *enc_default == zan::kSyncImplicitDefaultSpaceId &&
            !enc_default->empty(),
        "empty local spaceId encodes to non-empty implicit Default sentinel");
  const auto dec_default = zan::DecodeSyncPinnedTabSpaceId(*enc_default);
  Check(dec_default.has_value() && dec_default->empty(),
        "implicit Default wire sentinel decodes back to empty local spaceId");

  // Named spaces pass through unchanged in both directions.
  const auto enc_named = zan::EncodeSyncPinnedTabSpaceId("sp-work-123");
  Check(enc_named.has_value() && *enc_named == "sp-work-123",
        "named spaceId encodes unchanged");
  const auto dec_named = zan::DecodeSyncPinnedTabSpaceId("sp-work-123");
  Check(dec_named.has_value() && *dec_named == "sp-work-123",
        "named wire space_id decodes unchanged");

  // Collision-free bijection: real Space IDs matching or prefixed by the
  // sentinel escape cleanly and never collide with `""` or each other.
  const std::string sentinel(zan::kSyncImplicitDefaultSpaceId);
  const std::string sentinel_colon_x = sentinel + ":x";
  const std::string sentinel_colon_only = sentinel + ":";
  const std::string sentinel_no_colon = sentinel + "foo";
  const auto enc_lit = zan::EncodeSyncPinnedTabSpaceId(sentinel);
  const auto enc_col_x = zan::EncodeSyncPinnedTabSpaceId(sentinel_colon_x);
  const auto enc_col_only = zan::EncodeSyncPinnedTabSpaceId(sentinel_colon_only);
  const auto enc_no_colon = zan::EncodeSyncPinnedTabSpaceId(sentinel_no_colon);
  Check(enc_lit.has_value() && *enc_lit != *enc_default &&
            zan::DecodeSyncPinnedTabSpaceId(*enc_lit) == sentinel,
        "literal sentinel spaceId escapes and round-trips without colliding with empty");
  Check(enc_col_x.has_value() && *enc_col_x != *enc_lit &&
            *enc_col_x != *enc_default &&
            zan::DecodeSyncPinnedTabSpaceId(*enc_col_x) == sentinel_colon_x,
        "sentinel-prefixed spaceId escapes and round-trips distinctly");
  Check(enc_col_only.has_value() && *enc_col_only != *enc_lit &&
            zan::DecodeSyncPinnedTabSpaceId(*enc_col_only) == sentinel_colon_only,
        "sentinel+colon spaceId escapes and round-trips distinctly");
  Check(enc_no_colon.has_value() && *enc_no_colon != *enc_lit &&
            *enc_no_colon != *enc_default &&
            zan::DecodeSyncPinnedTabSpaceId(*enc_no_colon) == sentinel_no_colon,
        "sentinel+suffix without colon escapes and round-trips distinctly");
  Check(!zan::DecodeSyncPinnedTabSpaceId(sentinel_colon_only).has_value(),
        "bare escaped prefix with empty payload is rejected");
  Check(!zan::DecodeSyncPinnedTabSpaceId(sentinel_colon_x).has_value(),
        "non-canonical escaped prefix without sentinel payload is rejected");

  // Strict validation rejects empty, ASCII whitespace (incl. \v/\f), and bad UTF-8.
  Check(!zan::DecodeSyncPinnedTabSpaceId("").has_value(),
        "raw empty wire space_id is rejected");
  Check(!zan::DecodeSyncPinnedTabSpaceId("   \t\n").has_value(),
        "whitespace-only wire space_id is rejected");
  Check(!zan::DecodeSyncPinnedTabSpaceId("\v\f").has_value(),
        "vertical-tab/form-feed wire space_id is rejected");
  Check(!zan::DecodeSyncPinnedTabSpaceId("bad\xffutf8").has_value(),
        "invalid UTF-8 wire space_id is rejected");
  Check(!zan::EncodeSyncPinnedTabSpaceId("   ").has_value(),
        "whitespace-only local spaceId is rejected");
  Check(!zan::EncodeSyncPinnedTabSpaceId("\v\f").has_value(),
        "vertical-tab/form-feed local spaceId is rejected");
  Check(!zan::EncodeSyncPinnedTabSpaceId("bad\xffutf8").has_value(),
        "invalid UTF-8 local spaceId is rejected");
}

void TestSyncTimeoutPersistenceAndLogFormatting() {
  // Merging timeout into an existing syncing status.json preserves non-secret
  // fields (account_email, device_id, last_sync_ms, synced_scopes, etc.) and
  // transitions state to "error" with explicit non-PII timeout message.
  const std::string existing_syncing =
      R"({"state":"syncing","message":"Syncing...","last_sync_ms":1700000123456,"next_retry_ms":0,"device_id":"dev-host-1","pending_changes":true,"consecutive_failures":1,"last_error_offline":true,"account_email":"lin@example.com","synced_scopes":["tabs","history"]})";
  const std::string merged = zan::MergeTimeoutIntoStatusJson(
      existing_syncing, "sync", 120, /*oauth_configured=*/true,
      /*enabled=*/true);
  Check(zan::IsSafeSyncJsonPayload(merged),
        "timeout status.json is valid safe JSON with no secret keys");
  const zan::SyncStatusInfo parsed =
      zan::ParseSyncStatusJson(merged, /*oauth_configured=*/true,
                               /*enabled=*/true);
  Check(parsed.state == "error", "timeout status.json transitions state to error");
  Check(parsed.message == "Sync timed out after 120s",
        "timeout status.json records explicit non-PII timeout message");
  Check(parsed.account_email == "lin@example.com" &&
            parsed.device_id == "dev-host-1" &&
            parsed.last_sync_ms == 1700000123456LL &&
            parsed.pending_changes && parsed.consecutive_failures == 1 &&
            !parsed.last_error_offline,
        "timeout status.json preserves account/device/timestamps/flags and clears offline");
  Check(parsed.synced_scopes.size() == 2 && parsed.synced_scopes[0] == "tabs" &&
            parsed.synced_scopes[1] == "history",
        "timeout status.json preserves synced_scopes");

  // Re-auth login timeout preserves paused_reauth state and account identity.
  const std::string existing_reauth =
      R"({"state":"paused_reauth","message":"Sign in again","account_email":"lin@example.com","device_id":"dev-reauth","last_sync_ms":1700000000000})";
  const std::string merged_reauth = zan::MergeTimeoutIntoStatusJson(
      existing_reauth, "login", 180, /*oauth_configured=*/true,
      /*enabled=*/true);
  const zan::SyncStatusInfo parsed_reauth =
      zan::ParseSyncStatusJson(merged_reauth, true, true);
  Check(parsed_reauth.state == "paused_reauth" &&
            parsed_reauth.account_email == "lin@example.com" &&
            parsed_reauth.device_id == "dev-reauth",
        "login timeout preserves paused_reauth and account identity");

  // Empty or secret-bearing input status.json produces clean non-secret JSON.
  const std::string merged_empty =
      zan::MergeTimeoutIntoStatusJson("", "sync", 120, true, true);
  const zan::SyncStatusInfo parsed_empty =
      zan::ParseSyncStatusJson(merged_empty, true, true);
  Check(zan::IsSafeSyncJsonPayload(merged_empty) &&
            parsed_empty.state == "error" &&
            parsed_empty.message == "Sync timed out after 120s" &&
            parsed_empty.account_email.empty(),
        "empty existing status.json produces clean error JSON");

  const std::string secret_input =
      R"({"state":"syncing","access_token":"ya29.secret","account_email":"lin@example.com"})";
  const std::string merged_secret =
      zan::MergeTimeoutIntoStatusJson(secret_input, "sync", 120, true, true);
  Check(zan::IsSafeSyncJsonPayload(merged_secret) &&
            merged_secret.find("access_token") == std::string::npos &&
            merged_secret.find("ya29.secret") == std::string::npos,
        "secret-bearing existing status.json is never copied into output");

  // Special characters in device_id escape cleanly and round-trip.
  zan::SyncStatusInfo esc_info;
  esc_info.state = "error";
  esc_info.message = zan::FormatSyncTimeoutMessage(0);
  esc_info.device_id = "dev\"a\\b\nc";
  const std::string esc_json = zan::SerializeSyncStatusJson(esc_info);
  const zan::SyncStatusInfo esc_parsed =
      zan::ParseSyncStatusJson(esc_json, true, true);
  Check(zan::IsSafeSyncJsonPayload(esc_json) &&
            esc_parsed.device_id == "dev\"a\\b\nc" &&
            esc_parsed.message == "Sync timed out — will try again later.",
        "JSON string escaping round-trips quotes, backslashes, and newlines");

  // Structured non-PII timeout log line matches diag_log.pion format.
  const std::string log_line =
      zan::FormatSyncTimeoutLogLine(1700000123456LL, "sync", 120000LL, 2);
  Check(log_line ==
            "1700000123456 cmd=sync stage=timeout outcome=error http=0 count=0 "
            "dur_ms=120000 failures=2\n",
        "timeout sync.log line matches exact structured diag format");
  const std::string clamped_log =
      zan::FormatSyncTimeoutLogLine(-5LL, "SYNC https://x", -10LL, -3);
  Check(clamped_log ==
            "0 cmd=_____https___x stage=timeout outcome=error http=0 count=0 "
            "dur_ms=0 failures=0\n" &&
            clamped_log.find("https://") == std::string::npos,
        "timeout sync.log sanitizes cmd token and clamps negative metrics");
}

void TestAvatarStatusMetadataAndByteValidation() {
  const std::string valid_sha(64, 'a');
  const std::string valid_sha_mixed =
      "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

  // Valid avatar metadata parses cleanly when signed in with account_email.
  const std::string status_with_avatar =
      R"({"state":"synced","message":"Synced","account_email":"lin@example.com","device_id":"dev-1","avatar_file":"avatar.img","avatar_sha256":")" +
      valid_sha_mixed + R"(","avatar_data_base64":"SHOULD_BE_IGNORED"})";
  const zan::SyncStatusInfo parsed =
      zan::ParseSyncStatusJson(status_with_avatar, true, true);
  Check(parsed.avatar_file == "avatar.img" &&
            parsed.avatar_sha256 == valid_sha_mixed &&
            parsed.avatar_data_base64.empty(),
        "ParseSyncStatusJson keeps valid avatar_file/avatar_sha256 and never loads avatar_data_base64");

  // Reject path traversal, subdirectories, wrong filename, uppercase/short/non-hex sha256.
  const char* bad_files[] = {"../avatar.img", "sub/avatar.img",
                             "sub\\avatar.img", "other.png", ""};
  for (const char* bf : bad_files) {
    const std::string j =
        std::string(R"({"state":"synced","account_email":"lin@example.com","avatar_file":")") +
        bf + R"(","avatar_sha256":")" + valid_sha + R"("})";
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(j, true, true);
    Check(st.avatar_file.empty() && st.avatar_sha256.empty(),
          "invalid avatar_file clears both avatar_file and avatar_sha256");
  }
  const std::string upper_sha(64, 'A');
  const std::string short_sha(63, 'a');
  const std::string long_sha(65, 'a');
  const std::string nonhex_sha = std::string(63, 'a') + "g";
  for (const std::string& bs : {upper_sha, short_sha, long_sha, nonhex_sha, std::string()}) {
    const std::string j =
        R"({"state":"synced","account_email":"lin@example.com","avatar_file":"avatar.img","avatar_sha256":")" +
        bs + R"("})";
    const zan::SyncStatusInfo st = zan::ParseSyncStatusJson(j, true, true);
    Check(st.avatar_file.empty() && st.avatar_sha256.empty(),
          "invalid avatar_sha256 clears both avatar_file and avatar_sha256");
  }

  // Empty account_email or signed_out state clears avatar metadata.
  const std::string no_email =
      R"({"state":"synced","avatar_file":"avatar.img","avatar_sha256":")" +
      valid_sha + R"("})";
  const zan::SyncStatusInfo st_no_email = zan::ParseSyncStatusJson(no_email, true, true);
  Check(st_no_email.avatar_file.empty() && st_no_email.avatar_sha256.empty(),
        "missing account_email clears avatar metadata");

  const std::string signed_out =
      R"({"state":"signed_out","account_email":"lin@example.com","avatar_file":"avatar.img","avatar_sha256":")" +
      valid_sha + R"("})";
  const zan::SyncStatusInfo st_signed_out = zan::ParseSyncStatusJson(signed_out, true, false);
  Check(st_signed_out.avatar_file.empty() && st_signed_out.avatar_sha256.empty(),
        "signed_out state clears avatar metadata");

  // SerializeSyncStatusJson & BuildSyncTimeoutStatus preserve avatar_file/avatar_sha256
  // and never persist avatar_data_base64 to status.json.
  zan::SyncStatusInfo with_b64 = parsed;
  with_b64.avatar_data_base64 = "iVBORw0KGgo=";
  const std::string serialized = zan::SerializeSyncStatusJson(with_b64);
  Check(zan::IsSafeSyncJsonPayload(serialized),
        "serialized status with avatar is valid safe JSON");
  Check(serialized.find("avatar_data_base64") == std::string::npos &&
            serialized.find("iVBORw0KGgo=") == std::string::npos,
        "SerializeSyncStatusJson never writes avatar_data_base64 to status.json");
  const zan::SyncStatusInfo roundtrip =
      zan::ParseSyncStatusJson(serialized, true, true);
  Check(roundtrip.avatar_file == "avatar.img" &&
            roundtrip.avatar_sha256 == valid_sha_mixed,
        "SerializeSyncStatusJson round-trips avatar_file and avatar_sha256");

  const zan::SyncStatusInfo timeout_st =
      zan::BuildSyncTimeoutStatus(with_b64, "sync", 120);
  Check(timeout_st.state == "error" &&
            timeout_st.avatar_file == "avatar.img" &&
            timeout_st.avatar_sha256 == valid_sha_mixed &&
            timeout_st.avatar_data_base64 == "iVBORw0KGgo=",
        "BuildSyncTimeoutStatus preserves avatar metadata and in-memory base64");

  const std::string merged_timeout = zan::MergeTimeoutIntoStatusJson(
      status_with_avatar, "sync", 120, true, true);
  const zan::SyncStatusInfo parsed_timeout =
      zan::ParseSyncStatusJson(merged_timeout, true, true);
  Check(zan::IsSafeSyncJsonPayload(merged_timeout) &&
            parsed_timeout.state == "error" &&
            parsed_timeout.avatar_file == "avatar.img" &&
            parsed_timeout.avatar_sha256 == valid_sha_mixed,
        "MergeTimeoutIntoStatusJson preserves avatar_file and avatar_sha256 across timeout");

  // ProjectSyncStatusView clears avatar fields when feature is off.
  zan::SyncPrefs prefs;
  prefs.feature_enabled = false;
  prefs.enabled = false;
  const zan::SyncStatusInfo hidden = zan::ProjectSyncStatusView(
      with_b64, prefs, /*feature_active=*/false, /*in_flight=*/false,
      /*active_op_is_logout=*/false, /*offline=*/false, true);
  Check(hidden.avatar_file.empty() && hidden.avatar_sha256.empty() &&
            hidden.avatar_data_base64.empty(),
        "ProjectSyncStatusView clears avatar fields when feature is inactive");

  // ShouldReadSyncAvatar and ShouldExposeSyncAvatar policy gates.
  Check(zan::ShouldReadSyncAvatar(with_b64, /*allow_avatar_read=*/true),
        "ShouldReadSyncAvatar allows valid signed-in metadata when permitted");
  Check(!zan::ShouldReadSyncAvatar(with_b64, /*allow_avatar_read=*/false),
        "ShouldReadSyncAvatar blocks read when feature off / logout / cancelled");
  zan::SyncStatusInfo signed_out_st = with_b64;
  signed_out_st.state = "signed_out";
  Check(!zan::ShouldReadSyncAvatar(signed_out_st, true),
        "ShouldReadSyncAvatar blocks signed_out state");
  zan::SyncStatusInfo empty_email_st = with_b64;
  empty_email_st.account_email.clear();
  Check(!zan::ShouldReadSyncAvatar(empty_email_st, true),
        "ShouldReadSyncAvatar blocks empty account_email");

  zan::SyncPrefs active_prefs;
  active_prefs.feature_enabled = true;
  active_prefs.enabled = true;
  Check(zan::ShouldExposeSyncAvatar(with_b64, active_prefs),
        "ShouldExposeSyncAvatar exposes valid signed-in avatar when feature enabled");
  Check(!zan::ShouldExposeSyncAvatar(with_b64, prefs),
        "ShouldExposeSyncAvatar blocks exposure when feature_enabled is false");
  Check(!zan::ShouldExposeSyncAvatar(signed_out_st, active_prefs),
        "ShouldExposeSyncAvatar blocks exposure when signed_out");
  Check(!zan::ShouldExposeSyncAvatar(empty_email_st, active_prefs),
        "ShouldExposeSyncAvatar blocks exposure when account_email is empty");
  zan::SyncStatusInfo no_b64_st = with_b64;
  no_b64_st.avatar_data_base64.clear();
  Check(!zan::ShouldExposeSyncAvatar(no_b64_st, active_prefs),
        "ShouldExposeSyncAvatar blocks exposure when base64 payload is empty");

  // ResolvePostLoginFailureStatus: same email preserves old avatar; different
  // email clears old avatar to prevent cross-account leakage.
  zan::SyncStatusInfo prev_reauth = with_b64;
  prev_reauth.state = "paused_reauth";
  zan::SyncStatusInfo next_same;
  next_same.state = "error";
  next_same.account_email = "LIN@EXAMPLE.COM";
  const zan::SyncStatusInfo resolved_same =
      zan::ResolvePostLoginFailureStatus(prev_reauth, next_same);
  Check(resolved_same.state == "paused_reauth" &&
            resolved_same.avatar_file == "avatar.img" &&
            resolved_same.avatar_sha256 == valid_sha_mixed &&
            resolved_same.avatar_data_base64 == "iVBORw0KGgo=",
        "ResolvePostLoginFailureStatus preserves avatar for same account email");

  zan::SyncStatusInfo next_other = with_b64;
  next_other.state = "error";
  next_other.account_email = "other@example.com";
  const zan::SyncStatusInfo resolved_other =
      zan::ResolvePostLoginFailureStatus(prev_reauth, next_other);
  Check(resolved_other.state == "paused_reauth" &&
            resolved_other.account_email == "other@example.com" &&
            resolved_other.avatar_file.empty() &&
            resolved_other.avatar_sha256.empty() &&
            resolved_other.avatar_data_base64.empty(),
        "ResolvePostLoginFailureStatus clears old avatar when email differs");

  const std::string other_sha(64, 'b');
  zan::SyncStatusInfo next_switched_own = with_b64;
  next_switched_own.state = "error";
  next_switched_own.account_email = "other@example.com";
  next_switched_own.avatar_sha256 = other_sha;
  next_switched_own.avatar_data_base64 = "QkJCQg==";
  const zan::SyncStatusInfo resolved_switched_own =
      zan::ResolvePostLoginFailureStatus(prev_reauth, next_switched_own);
  Check(resolved_switched_own.state == "paused_reauth" &&
            resolved_switched_own.account_email == "other@example.com" &&
            resolved_switched_own.avatar_file == "avatar.img" &&
            resolved_switched_own.avatar_sha256 == other_sha &&
            resolved_switched_own.avatar_data_base64 == "QkJCQg==",
        "ResolvePostLoginFailureStatus preserves distinct valid avatar of newly switched account");

  // Avatar byte magic + 64 KiB inline size limit validation.
  const std::string png_bytes("\x89PNG\r\n\x1a\n\x00\x01", 10);
  const std::string jpg_bytes("\xFF\xD8\xFF\xE0\x00\x10", 6);
  const std::string webp_bytes("RIFF\x10\x00\x00\x00WEBPVP8 ", 16);
  Check(zan::IsValidSyncAvatarBytes(png_bytes), "valid PNG magic accepted");
  Check(zan::IsValidSyncAvatarBytes(jpg_bytes), "valid JPEG magic accepted");
  Check(zan::IsValidSyncAvatarBytes(webp_bytes), "valid WebP magic accepted");
  Check(!zan::IsValidSyncAvatarBytes(""), "empty avatar bytes rejected");
  Check(!zan::IsValidSyncAvatarBytes("<html>not an image</html>"),
        "HTML payload rejected");
  Check(!zan::IsValidSyncAvatarBytes("\x89PNG\r\n"), "truncated PNG header rejected");
  Check(!zan::IsValidSyncAvatarBytes(
            std::string_view("RIFF\x10\x00\x00\x00WAVE", 12)),
        "non-WEBP RIFF rejected");
  std::string exact_inline = png_bytes;
  exact_inline.resize(zan::kMaxSyncAvatarInlineBytes, '\0');
  Check(zan::IsValidSyncAvatarBytes(exact_inline),
        "avatar at exact 64 KiB inline limit accepted");
  std::string over_inline = png_bytes;
  over_inline.resize(zan::kMaxSyncAvatarInlineBytes + 1, '\0');
  Check(!zan::IsValidSyncAvatarBytes(over_inline),
        "avatar exceeding 64 KiB inline limit rejected");
}

void TestStagedSwitchSubcommands() {
  for (const char* sub : {"probe-account", "cancel-account-switch",
                          "confirm-account-switch", "probe-profile",
                          "confirm-profile-combine", "reconcile"}) {
    Check(zan::IsAllowedSyncSubcommand(sub),
          "staged switch / profile combine / reconcile subcommand allowed");
  }
  for (const char* rpc : {"syncCancelAccountSwitch", "syncConfirmAccountSwitch",
                          "syncRetryAccountProbe", "syncProbeProfileCombine",
                          "syncCancelProfileCombine", "syncConfirmProfileCombine"}) {
    Check(!zan::ResolveSyncRpcSubcommand(rpc).has_value(),
          "staged switch UI RPC is not mapped to direct subcommand");
    Check(zan::IsStagedSwitchSyncRpcMethod(rpc),
          "staged switch UI RPC recognized by IsStagedSwitchSyncRpcMethod");
  }
  Check(!zan::IsStagedSwitchSyncRpcMethod("syncSignIn"),
        "non-staged RPC not matched");
}

}  // namespace

int main() {
  TestDefaultPrefsAndScopes();
  TestPrivacyGates();
  TestSecretFieldGuard();
  TestProfileIdValidationAndPaths();
  TestOAuthConfigParsing();
  TestStatusJsonParsing();
  TestInboxOtherDevicesParsing();
  TestHelperPathsAndTimeouts();
  TestHex8Boundaries();
  TestOAuthLaunchUrlAndExtractLine();
  TestBoundedPipeAndProcessCleanup();
  TestProjectSyncStatusView();
  TestSyncRpcAndFailureStatusPolicies();
  TestValidateLoopbackEndpointUrl();
  TestScopeAdapterWiringPolicies();
  TestImplicitDefaultSpacePinnedTabCodec();
  TestSyncTimeoutPersistenceAndLogFormatting();
  TestAvatarStatusMetadataAndByteValidation();
  TestStagedSwitchSubcommands();
  std::cout << "ZAN_SYNC_POLICY_PASS checks=" << g_checks << "\n";
  return 0;
}
