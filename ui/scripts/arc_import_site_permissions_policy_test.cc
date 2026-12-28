// Offline tests of Chromium-family site permissions import policy:
// - 11 whitelisted content setting types (notifications, geolocation, media_stream_camera,
//   media_stream_mic, popups, sound, clipboard, automatic_downloads, javascript, images, cookies)
// - Concrete http/https origin pattern parsing & normalization (default ports, IPv6, wildcards,
//   extensions, non-* secondary patterns, paths/queries rejected)
// - Secure-origin-only enforcement (https + loopback localhost/127.0.0.1/[::1] vs insecure http)
// - Explicit Allow(1)/Block(2) only; Ask(3)/Default(0)/SessionOnly(4), expired, one-time/session
//   models, RWS grants skipped and counted; deduplication by latest last_modified; entry cap
// - Real Google Chrome 159.0.8154.108 Preferences fixture generated on a clean temp profile via
//   chrome://settings/content for loopback origins (http://127.0.0.1:45123 & http://localhost:45124),
//   cleanly exited and trimmed to profile.content_settings.exceptions (pure standard C++20).
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_site_permissions_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

using namespace zan::arc;

namespace {

std::string FixturePath(std::string_view rel) {
  std::string base(__FILE__);
  const size_t slash = base.find_last_of("/\\");
  const std::string dir = slash == std::string::npos ? "" : base.substr(0, slash + 1);
  return dir + "fixtures/" + std::string(rel);
}

// Minimal pure C++20 JSON parser producing zan::arc::Json (for parsing real Chrome Preferences fixtures offline).
class JsonParser {
 public:
  explicit JsonParser(std::string_view s) : s_(s) {}

  std::optional<Json> Parse() {
    SkipWs();
    auto v = ParseValue(0);
    SkipWs();
    if (!v || pos_ != s_.size()) return std::nullopt;
    return v;
  }

 private:
  void SkipWs() {
    while (pos_ < s_.size() &&
           (s_.at(pos_) == ' ' || s_.at(pos_) == '\t' || s_.at(pos_) == '\n' || s_.at(pos_) == '\r')) {
      ++pos_;
    }
  }

  std::optional<std::string> ParseString() {
    if (pos_ >= s_.size() || s_.at(pos_) != '"') return std::nullopt;
    ++pos_;
    std::string out;
    while (pos_ < s_.size()) {
      char c = s_.at(pos_++);
      if (c == '"') return out;
      if (c == '\\') {
        if (pos_ >= s_.size()) return std::nullopt;
        char e = s_.at(pos_++);
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          default: return std::nullopt;
        }
      } else {
        out.push_back(c);
      }
    }
    return std::nullopt;
  }

  std::optional<Json> ParseValue(int depth) {
    if (depth > 64) return std::nullopt;
    SkipWs();
    if (pos_ >= s_.size()) return std::nullopt;
    char c = s_.at(pos_);
    if (c == '"') {
      auto str = ParseString();
      if (!str) return std::nullopt;
      Json j;
      j.type = Json::Type::kString;
      j.string = std::move(*str);
      return j;
    }
    if (c == '{') {
      ++pos_;
      Json j;
      j.type = Json::Type::kDict;
      SkipWs();
      if (pos_ < s_.size() && s_.at(pos_) == '}') {
        ++pos_;
        return j;
      }
      while (true) {
        SkipWs();
        auto k = ParseString();
        if (!k) return std::nullopt;
        SkipWs();
        if (pos_ >= s_.size() || s_.at(pos_) != ':') return std::nullopt;
        ++pos_;
        auto v = ParseValue(depth + 1);
        if (!v) return std::nullopt;
        j.keys.push_back(std::move(*k));
        j.items.push_back(std::move(*v));
        SkipWs();
        if (pos_ < s_.size() && s_.at(pos_) == ',') {
          ++pos_;
          continue;
        }
        if (pos_ < s_.size() && s_.at(pos_) == '}') {
          ++pos_;
          return j;
        }
        return std::nullopt;
      }
    }
    if (c == '[') {
      ++pos_;
      Json j;
      j.type = Json::Type::kList;
      SkipWs();
      if (pos_ < s_.size() && s_.at(pos_) == ']') {
        ++pos_;
        return j;
      }
      while (true) {
        auto v = ParseValue(depth + 1);
        if (!v) return std::nullopt;
        j.items.push_back(std::move(*v));
        SkipWs();
        if (pos_ < s_.size() && s_.at(pos_) == ',') {
          ++pos_;
          continue;
        }
        if (pos_ < s_.size() && s_.at(pos_) == ']') {
          ++pos_;
          return j;
        }
        return std::nullopt;
      }
    }
    if (s_.substr(pos_).starts_with("true")) {
      pos_ += 4;
      Json j;
      j.type = Json::Type::kBool;
      j.boolean = true;
      return j;
    }
    if (s_.substr(pos_).starts_with("false")) {
      pos_ += 5;
      Json j;
      j.type = Json::Type::kBool;
      j.boolean = false;
      return j;
    }
    if (s_.substr(pos_).starts_with("null")) {
      pos_ += 4;
      return Json{};
    }
    size_t start = pos_;
    if (c == '-') ++pos_;
    while (pos_ < s_.size() &&
           ((s_.at(pos_) >= '0' && s_.at(pos_) <= '9') || s_.at(pos_) == '.' || s_.at(pos_) == 'e' ||
            s_.at(pos_) == 'E' || s_.at(pos_) == '+' || s_.at(pos_) == '-')) {
      ++pos_;
    }
    if (pos_ == start) return std::nullopt;
    const std::string num_str(s_.substr(start, pos_ - start));
    size_t consumed = 0;
    const double val = std::stod(num_str, &consumed);
    if (consumed != num_str.size()) return std::nullopt;
    Json j;
    j.type = Json::Type::kNumber;
    j.number = val;
    return j;
  }

  std::string_view s_;
  size_t pos_ = 0;
};

Json MustParseJson(std::string_view text) {
  auto parsed = JsonParser(text).Parse();
  assert(parsed.has_value());
  return std::move(*parsed);
}

void TestConcreteOriginPatterns() {
  std::string origin;
  bool secure = false;

  assert(ParseConcreteOriginPattern("https://example.com:443,*", origin, secure));
  assert(origin == "https://example.com" && secure);

  assert(ParseConcreteOriginPattern("HTTPS://Sub.Example.COM:8443,*", origin, secure));
  assert(origin == "https://sub.example.com:8443" && secure);

  assert(ParseConcreteOriginPattern("http://example.com:80,*", origin, secure));
  assert(origin == "http://example.com" && !secure);

  assert(ParseConcreteOriginPattern("http://127.0.0.1:45123,*", origin, secure));
  assert(origin == "http://127.0.0.1:45123" && secure);

  assert(ParseConcreteOriginPattern("http://localhost:3000,*", origin, secure));
  assert(origin == "http://localhost:3000" && secure);

  assert(ParseConcreteOriginPattern("http://app.localhost:8080,*", origin, secure));
  assert(origin == "http://app.localhost:8080" && secure);

  assert(ParseConcreteOriginPattern("http://[::1]:8080,*", origin, secure));
  assert(origin == "http://[::1]:8080" && secure);

  assert(ParseConcreteOriginPattern("https://[2001:DB8::1]:443,*", origin, secure));
  assert(origin == "https://[2001:db8::1]" && secure);

  assert(ParseConcreteOriginPattern("https://example.com/,*", origin, secure));
  assert(origin == "https://example.com" && secure);

  // Reject wildcards, domain wildcards, extensions, internal schemes, non-* secondary, paths, malformed ports.
  for (std::string_view bad : {
           "*,*",
           "[*.]example.com,*",
           "https://[*.]example.com:443,*",
           "https://*.example.com,*",
           "https://example.com,https://other.com",
           "https://example.com,* ,*",
           "chrome-extension://abcdefghijklmnopabcdefghijklmnop,*",
           "chrome://settings,*",
           "file:///tmp/a.html,*",
           "devtools://devtools,*",
           "https://example.com/subpath,*",
           "https://example.com?q=1,*",
           "https://example.com#hash,*",
           "https://user@example.com,*",
           "https://example.com:0,*",
           "https://example.com:080,*",
           "https://example.com:99999,*",
           "https://,*",
           "no_comma",
           "",
       }) {
    assert(!ParseConcreteOriginPattern(bad, origin, secure));
  }
}

void TestRealChrome159Fixture() {
  std::ifstream in(FixturePath("chrome_site_permissions_test/Preferences"), std::ios::binary);
  assert(in.is_open());
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const Json root = MustParseJson(text);

  SitePermissionsTally tally;
  const int64_t now_us = 13'500'000'000'000'000LL;
  const std::vector<SitePermissionEntry> entries = ParseSitePermissions(root, now_us, tally);

  // Real Chrome 159 fixture holds 6 entries: notifications(Allow), geolocation(Block),
  // media_stream_camera(Allow -> skipped by Block-only policy), popups(Allow), sound(Block), cookies(Block).
  assert(entries.size() == 5);
  assert(tally.skipped_sensitive_allow == 1);
  assert(tally.Skipped() == 1);
  assert(entries[0].type == SitePermissionType::kNotifications && entries[0].origin == "http://127.0.0.1:45123" &&
         entries[0].decision == SitePermissionDecision::kAllow);
  assert(entries[1].type == SitePermissionType::kGeolocation && entries[1].origin == "http://127.0.0.1:45123" &&
         entries[1].decision == SitePermissionDecision::kBlock);
  assert(entries[2].type == SitePermissionType::kPopups && entries[2].origin == "http://127.0.0.1:45123" &&
         entries[2].decision == SitePermissionDecision::kAllow);
  assert(entries[3].type == SitePermissionType::kSound && entries[3].origin == "http://127.0.0.1:45123" &&
         entries[3].decision == SitePermissionDecision::kBlock);
  assert(entries[4].type == SitePermissionType::kCookies && entries[4].origin == "http://localhost:45124" &&
         entries[4].decision == SitePermissionDecision::kBlock);
}

void TestFilteringCountingDedupAndCap() {
  const int64_t now_us = 13'450'000'000'000'000LL;
  const std::string json_text = R"({
    "profile": {
      "content_settings": {
        "exceptions": {
          "notifications": {
            "https://allow.example:443,*": {"last_modified": "13440000000000001", "setting": 1, "expiration": "0"},
            "https://allow.example,*": {"last_modified": "13440000000000099", "setting": 2},
            "https://ask.example:443,*": {"setting": 3},
            "https://onetime.example:443,*": {"setting": 1, "model": 3},
            "https://session.example:443,*": {"setting": 1, "model": 1},
            "https://rws.example:443,*": {"setting": 1, "decided_by_related_website_sets": true},
            "https://expired.example:443,*": {"setting": 1, "expiration": "13440000000000000"},
            "https://future.example:443,*": {"setting": 1, "expiration": "13500000000000000"},
            "https://badexp.example:443,*": {"setting": 1, "expiration": "not_a_number"},
            "http://insecure.example,*": {"setting": 1},
            "[*.]wild.example,*": {"setting": 2},
            "chrome-extension://abcdefghijklmnopabcdefghijklmnop,*": {"setting": 1}
          },
          "cookies": {
            "http://plain.example:80,*": {"setting": 2},
            "https://sessonly.example:443,*": {"setting": 4},
            "https://a.example,https://b.example": {"setting": 1}
          },
          "geolocation": {
            "https://maps-allow.example:443,*": {"setting": 1},
            "https://maps-block.example:443,*": {"setting": 2}
          },
          "media_stream_camera": {
            "https://cam-allow.example:443,*": {"setting": 1},
            "https://cam-block.example:443,*": {"setting": 2}
          },
          "media_stream_mic": {
            "https://meet-allow.example:443,*": {"setting": 1},
            "https://meet-block.example:443,*": {"setting": 2}
          },
          "clipboard": {
            "https://docs-allow.example:443,*": {"setting": 1},
            "https://docs-block.example:443,*": {"setting": 2}
          },
          "automatic_downloads": {
            "https://dl.example:443,*": {"setting": 2}
          },
          "javascript": {
            "http://legacy.example,*": {"setting": 2}
          },
          "images": {
            "http://img.example,*": {"setting": 2}
          },
          "usb_guard": {
            "https://hw.example:443,*": {"setting": 2}
          },
          "site_engagement": {
            "https://eng.example:443,*": {"setting": {"rawScore": 10}}
          }
        }
      }
    }
  })";
  const Json root = MustParseJson(json_text);
  SitePermissionsTally tally;
  const auto entries = ParseSitePermissions(root, now_us, tally);

  // Expected kept:
  // notifications: allow.example (deduped -> Block from newer last_modified), future.example (Allow)
  // geolocation: maps-block.example (Block; maps-allow skipped)
  // media_stream_camera: cam-block.example (Block; cam-allow skipped)
  // media_stream_mic: meet-block.example (Block; meet-allow skipped)
  // clipboard: docs-block.example (Block; docs-allow skipped)
  // automatic_downloads: dl.example (Block)
  // javascript: legacy.example (Block)
  // images: img.example (Block)
  // cookies: plain.example (Block)
  // Ignored non-whitelisted: usb_guard, site_engagement
  assert(entries.size() == 10);
  assert(entries[0].type == SitePermissionType::kNotifications && entries[0].origin == "https://allow.example" &&
         entries[0].decision == SitePermissionDecision::kBlock);
  assert(entries[1].type == SitePermissionType::kNotifications && entries[1].origin == "https://future.example" &&
         entries[1].decision == SitePermissionDecision::kAllow);
  assert(entries[2].type == SitePermissionType::kGeolocation && entries[2].origin == "https://maps-block.example" &&
         entries[2].decision == SitePermissionDecision::kBlock);
  assert(entries[3].type == SitePermissionType::kMediaStreamCamera && entries[3].origin == "https://cam-block.example" &&
         entries[3].decision == SitePermissionDecision::kBlock);
  assert(entries[4].type == SitePermissionType::kMediaStreamMic && entries[4].origin == "https://meet-block.example" &&
         entries[4].decision == SitePermissionDecision::kBlock);
  assert(entries[5].type == SitePermissionType::kClipboard && entries[5].origin == "https://docs-block.example" &&
         entries[5].decision == SitePermissionDecision::kBlock);

  assert(tally.skipped_setting == 2);          // ask.example (3), sessonly.example (4)
  assert(tally.skipped_ephemeral == 3);        // onetime (model 3), session (model 1), rws (true)
  assert(tally.skipped_expired == 2);          // expired.example, badexp.example
  assert(tally.skipped_insecure == 1);         // http://insecure.example on notifications
  assert(tally.skipped_pattern == 3);          // [*.]wild.example, chrome-extension, a.example,b.example
  assert(tally.skipped_sensitive_allow == 4);  // geolocation, camera, mic, clipboard Allow
  assert(tally.skipped_limit == 0);

  // Cap test.
  SitePermissionsTally cap_tally;
  const auto capped = ParseSitePermissions(root, now_us, cap_tally, /*max_entries=*/3);
  assert(capped.size() == 3);
  assert(cap_tally.skipped_limit == 7);
}

void TestSelectionAndSummaries() {
  const auto sel_default = Select([](const char*) -> std::optional<bool> { return std::nullopt; });
  assert(!sel_default.site_permissions);

  const auto sel_on = Select([](const char* k) -> std::optional<bool> {
    if (std::string_view(k) == "sitePermissions") return true;
    return std::nullopt;
  });
  assert(sel_on.site_permissions);

  const auto chrome_sel = FilterSelectionForSource(*FindSource("chrome"), sel_on);
  assert(chrome_sel.site_permissions);
  const auto arc_sel = FilterSelectionForSource(*FindSource("arc"), sel_on);
  assert(arc_sel.site_permissions);
  const auto ff_sel = FilterSelectionForSource(*FindSource("firefox"), sel_on);
  assert(!ff_sel.site_permissions);

  assert(SummarizeSitePermissionsScan(6, SitePermissionsStatus::kOk).count == 6);
  assert(SummarizeSitePermissionsScan(6, SitePermissionsStatus::kOk).error.empty());
  assert(SummarizeSitePermissionsScan(0, SitePermissionsStatus::kMissing).error.empty());
  assert(SummarizeSitePermissionsScan(0, SitePermissionsStatus::kPermissionDenied).error ==
         "site_permissions_permission_denied");
  assert(SummarizeSitePermissionsScan(0, SitePermissionsStatus::kReadFailed).error ==
         "site_permissions_read_failed");

  assert(SummarizeSitePermissions(SitePermissionsStatus::kOk, {}).status == "done");
  assert(SummarizeSitePermissions(SitePermissionsStatus::kMissing, {}).status == "done");
  assert(SummarizeSitePermissions(SitePermissionsStatus::kPermissionDenied, {}).error ==
         "site_permissions_permission_denied");
  assert(SummarizeSitePermissions(SitePermissionsStatus::kReadFailed, {}).error == "site_permissions_read_failed");
  assert(SummarizeSitePermissions(SitePermissionsStatus::kUnavailable, {}).error == "site_permissions_unavailable");
}

}  // namespace

int main() {
  TestConcreteOriginPatterns();
  TestRealChrome159Fixture();
  TestFilteringCountingDedupAndCap();
  TestSelectionAndSummaries();
  std::cout << "arc_import_site_permissions_policy_test: PASS\n";
  return 0;
}
