#include <cassert>
#include <iostream>
#include <string>

#include "chrome/browser/ui/zan/zan_site_controls_policy.h"

namespace {

using zan::CanTriggerSitePwaAction;
using zan::ComputeNextPermissionSetting;
using zan::IsSiteControlsOriginAllowed;
using zan::IsSupportedPermissionKey;
using zan::kAllSitePermissionKeys;
using zan::ParsePermissionSetting;
using zan::ParseSitePermissionKey;
using zan::ParseSitePwaAction;
using zan::ShouldExposeSitePermissionEntry;
using zan::SitePermissionEntry;
using zan::SitePermissionKey;
using zan::SitePermissionKeyToString;
using zan::SitePermissionSetting;
using zan::SitePermissionSettingToString;
using zan::SitePwaAction;
using zan::SitePwaState;
using zan::SitePwaStateToString;

void TestPermissionKeys() {
  assert(kAllSitePermissionKeys.size() == 6);
  assert(IsSupportedPermissionKey("camera"));
  assert(IsSupportedPermissionKey("microphone"));
  assert(IsSupportedPermissionKey("geolocation"));
  assert(IsSupportedPermissionKey("notifications"));
  assert(IsSupportedPermissionKey("clipboard"));
  assert(IsSupportedPermissionKey("auto_pip"));
  assert(ParseSitePermissionKey("auto_pip") ==
         SitePermissionKey::kAutoPictureInPicture);
  assert(SitePermissionKeyToString(SitePermissionKey::kAutoPictureInPicture) ==
         "auto_pip");
  assert(!IsSupportedPermissionKey("auto-pip"));
  assert(!IsSupportedPermissionKey("pip"));

  assert(!IsSupportedPermissionKey(""));
  assert(!IsSupportedPermissionKey("Camera"));
  assert(!IsSupportedPermissionKey("cookies"));
  assert(!IsSupportedPermissionKey("javascript"));
  assert(!IsSupportedPermissionKey("camera "));

  for (const SitePermissionKey key : kAllSitePermissionKeys) {
    const std::string_view name = SitePermissionKeyToString(key);
    assert(!name.empty());
    const auto parsed = ParseSitePermissionKey(name);
    assert(parsed.has_value() && *parsed == key);
  }
}

void TestPermissionSettingsAndTransitions() {
  assert(ParsePermissionSetting("allow") == SitePermissionSetting::kAllow);
  assert(ParsePermissionSetting("block") == SitePermissionSetting::kBlock);
  assert(ParsePermissionSetting("ask") == SitePermissionSetting::kAsk);
  assert(ParsePermissionSetting("default") == SitePermissionSetting::kAsk);
  assert(!ParsePermissionSetting("").has_value());
  assert(!ParsePermissionSetting("ALLOW").has_value());
  assert(!ParsePermissionSetting("deny").has_value());

  assert(SitePermissionSettingToString(SitePermissionSetting::kAllow) == "allow");
  assert(SitePermissionSettingToString(SitePermissionSetting::kBlock) == "block");
  assert(SitePermissionSettingToString(SitePermissionSetting::kAsk) == "ask");

  assert(ComputeNextPermissionSetting(SitePermissionSetting::kAllow) ==
         SitePermissionSetting::kBlock);
  assert(ComputeNextPermissionSetting(SitePermissionSetting::kBlock) ==
         SitePermissionSetting::kAllow);
  assert(ComputeNextPermissionSetting(SitePermissionSetting::kAsk) ==
         SitePermissionSetting::kAllow);
  assert(ComputeNextPermissionSetting(SitePermissionSetting::kAllow, true) ==
         SitePermissionSetting::kAsk);
  assert(ComputeNextPermissionSetting(SitePermissionSetting::kBlock, true) ==
         SitePermissionSetting::kAsk);
  assert(ComputeNextPermissionSetting(SitePermissionSetting::kAsk, true) ==
         SitePermissionSetting::kAsk);
}

void TestAutoPipDefault() {
  using zan::AutoPipDefaultSettingForToggle;
  using zan::IsAutoPipDefaultEnabled;
  using zan::ShouldApplyAutoPipDefaultAllow;
  static_assert(std::string_view(zan::kAutoPipDefaultAppliedPref) ==
                "zan.auto_pip_default_applied");

  // First run of a regular profile still on Chromium's Ask: migrate to Allow.
  assert(ShouldApplyAutoPipDefaultAllow(true, false,
                                        SitePermissionSetting::kAsk));
  // A default the user already chose is never overwritten.
  assert(!ShouldApplyAutoPipDefaultAllow(true, false,
                                         SitePermissionSetting::kBlock));
  assert(!ShouldApplyAutoPipDefaultAllow(true, false,
                                         SitePermissionSetting::kAllow));
  // Once applied, a later Ask (e.g. reset) is never rewritten.
  assert(!ShouldApplyAutoPipDefaultAllow(true, true,
                                         SitePermissionSetting::kAsk));
  // Incognito / guest / system profiles are never migrated.
  assert(!ShouldApplyAutoPipDefaultAllow(false, false,
                                         SitePermissionSetting::kAsk));

  assert(IsAutoPipDefaultEnabled(true, SitePermissionSetting::kAllow));
  assert(!IsAutoPipDefaultEnabled(true, SitePermissionSetting::kAsk));
  assert(!IsAutoPipDefaultEnabled(true, SitePermissionSetting::kBlock));
  assert(!IsAutoPipDefaultEnabled(false, SitePermissionSetting::kAllow));

  assert(AutoPipDefaultSettingForToggle(true) == SitePermissionSetting::kAllow);
  assert(AutoPipDefaultSettingForToggle(false) == SitePermissionSetting::kBlock);
}

void TestPermissionExposureFilter() {
  SitePermissionEntry hidden{SitePermissionKey::kCamera,
                             SitePermissionSetting::kAsk,
                             /*in_use=*/false,
                             /*is_non_default=*/false};
  assert(!ShouldExposeSitePermissionEntry(hidden));

  SitePermissionEntry in_use_only{SitePermissionKey::kMicrophone,
                                  SitePermissionSetting::kAsk,
                                  /*in_use=*/true,
                                  /*is_non_default=*/false};
  assert(ShouldExposeSitePermissionEntry(in_use_only));

  SitePermissionEntry non_default{SitePermissionKey::kNotifications,
                                  SitePermissionSetting::kBlock,
                                  /*in_use=*/false,
                                  /*is_non_default=*/true};
  assert(ShouldExposeSitePermissionEntry(non_default));
}

void TestPwaStatesAndActions() {
  assert(SitePwaStateToString(SitePwaState::kNone) == "none");
  assert(SitePwaStateToString(SitePwaState::kInstallable) == "installable");
  assert(SitePwaStateToString(SitePwaState::kInstalled) == "installed");

  assert(ParseSitePwaAction("install") == SitePwaAction::kInstall);
  assert(ParseSitePwaAction("open") == SitePwaAction::kOpen);
  assert(!ParseSitePwaAction("").has_value());
  assert(ParseSitePwaAction("uninstall") == SitePwaAction::kUninstall);
  assert(!ParseSitePwaAction("UNINSTALL"));
  assert(!ParseSitePwaAction("remove"));
  for (auto state : {SitePwaState::kNone, SitePwaState::kInstallable,
                     SitePwaState::kInstalled}) {
    assert(!CanTriggerSitePwaAction(state, SitePwaAction::kUninstall));
    assert(CanTriggerSitePwaAction(state, SitePwaAction::kUninstall, true) ==
           (state == SitePwaState::kInstalled));
  }

  assert(CanTriggerSitePwaAction(SitePwaState::kInstallable,
                                 SitePwaAction::kInstall));
  assert(!CanTriggerSitePwaAction(SitePwaState::kInstallable,
                                  SitePwaAction::kOpen));
  assert(CanTriggerSitePwaAction(SitePwaState::kInstalled,
                                 SitePwaAction::kOpen));
  assert(!CanTriggerSitePwaAction(SitePwaState::kInstalled,
                                  SitePwaAction::kInstall));
  assert(!CanTriggerSitePwaAction(SitePwaState::kNone,
                                  SitePwaAction::kInstall));
  assert(!CanTriggerSitePwaAction(SitePwaState::kNone,
                                  SitePwaAction::kOpen));
}

void TestSiteSecurity() {
  using zan::DescribeSiteSecurity;
  const auto secure =
      DescribeSiteSecurity("https", "secure", false, true, u"  Issuer\r\nCA  ",
                           u"\u202eExample\u2066 Site ", 100, 200, 150);
  assert(secure.state == "secure" && secure.has_certificate && !secure.mixed);
  assert(secure.issuer == u"Issuer CA" && secure.subject == u"Example Site");
  assert(secure.valid_from_ms == 100 && secure.valid_to_ms == 200);
  const auto internal = DescribeSiteSecurity("chrome", "secure", true, true,
                                             u"leak", u"leak", 100, 200, 150);
  assert(internal.state == "internal" && !internal.has_certificate);
  assert(internal.issuer.empty() && internal.subject.empty() &&
         !internal.mixed);
  assert(internal.valid_from_ms == 0 && internal.valid_to_ms == 0);
  const auto plain = DescribeSiteSecurity("http", "none", false, false, u"leak",
                                          u"leak", 100, 200, 150);
  assert(plain.state == "insecure" && !plain.has_certificate &&
         plain.issuer.empty());
  const auto tls = [](double now, bool mixed,
                      std::string_view level = "secure") {
    return DescribeSiteSecurity("https", level, mixed, true, u"", u"", 100, 200,
                                now);
  };
  assert(
      DescribeSiteSecurity("https", "secure", false, true, u"", u"", 0, 0, 150)
          .state == "secure");
  assert(DescribeSiteSecurity("https", "secure", false, true, u"", u"", -1, -1,
                              150)
             .state == "secure");
  assert(tls(99, false).state == "warning");
  assert(tls(100, false).state == "secure");
  assert(tls(200, false).state == "secure");
  assert(tls(201, false).summary == "Certificate expired");
  assert(tls(150, true).mixed && tls(150, true).state == "warning");
  assert(tls(150, false, "dangerous").state == "warning");
  assert(tls(150, false, "warning").state == "warning");
  assert(zan::SiteCertificateName(std::u16string(300, u'x')).size() == 128);
  assert(zan::SiteCertificateName(std::u16string(127, u'x') + u"🌐").size() ==
         127);
  assert(zan::SiteCertificateName(std::u16string(126, u'x') + u"🌐").size() ==
         128);
  assert(zan::SiteCertificateName(std::u16string{0xd800, u'x', 0xdc00}) ==
         u"x");
}

void TestClearIsolation() {
  using zan::MatchesSiteDataOrigin;
  constexpr auto target = "https://a.example.test:8443";
  assert(MatchesSiteDataOrigin(target, target));
  for (auto other :
       {"", "https://a.example.test", "https://example.test:8443",
        "http://a.example.test:8443", "https://b.example.test:8443",
        "https://a.example.test:8443/other", "https://a.example.test:8444"}) {
    assert(!MatchesSiteDataOrigin(target, other));
  }
  for (auto invalid : {"", "about:blank", "chrome://settings", "file:///tmp",
                       "https://", "https://:443", "https://user@/"}) {
    assert(!MatchesSiteDataOrigin(invalid, invalid));
  }
  using zan::MatchesSiteCookie;
  constexpr auto host = "a.example.test";
  assert(MatchesSiteCookie(host, host, true));
  assert(MatchesSiteCookie(host, ".a.example.test", true));
  assert(MatchesSiteCookie(host, ".example.test", true));
  assert(!MatchesSiteCookie(host, "example.test", true));
  assert(!MatchesSiteCookie(host, ".b.example.test", true));
  assert(!MatchesSiteCookie(host, "b.example.test", true));
  assert(!MatchesSiteCookie(host, ".ample.test", true));
  assert(!MatchesSiteCookie(host, ".example.test", false));
  assert(!MatchesSiteCookie(host, host, false));
  assert(!MatchesSiteCookie(host, "", true));
  assert(!MatchesSiteCookie("", ".", true));
}

void TestOriginValidation() {
  assert(IsSiteControlsOriginAllowed("https://example.com/"));
  assert(IsSiteControlsOriginAllowed("http://localhost:8080/app"));
  assert(IsSiteControlsOriginAllowed("HTTPS://Example.Test:8443/path?x=1#h"));
  assert(IsSiteControlsOriginAllowed("https://user@example.com/"));
  assert(IsSiteControlsOriginAllowed("http://[::1]:3000/"));
  assert(IsSiteControlsOriginAllowed("  https://trimmed.example/  "));

  assert(!IsSiteControlsOriginAllowed(""));
  assert(!IsSiteControlsOriginAllowed("about:blank"));
  assert(!IsSiteControlsOriginAllowed("chrome://settings/"));
  assert(!IsSiteControlsOriginAllowed("chrome-extension://abcdef/popup.html"));
  assert(!IsSiteControlsOriginAllowed("zan://welcome/"));
  assert(!IsSiteControlsOriginAllowed("file:///tmp/index.html"));
  assert(!IsSiteControlsOriginAllowed("data:text/html,hi"));
  assert(!IsSiteControlsOriginAllowed("javascript:alert(1)"));
  assert(!IsSiteControlsOriginAllowed("https://"));
  assert(!IsSiteControlsOriginAllowed("https:///path"));
  assert(!IsSiteControlsOriginAllowed("https://:8443/"));
  assert(!IsSiteControlsOriginAllowed("https://user@/"));
  assert(!IsSiteControlsOriginAllowed("http://[]/"));
  assert(!IsSiteControlsOriginAllowed("https://bad host.example/"));

  const std::string oversized = "https://example.com/" + std::string(5000, 'a');
  assert(!IsSiteControlsOriginAllowed(oversized));
}

}  // namespace

int main() {
  TestPermissionKeys();
  TestPermissionSettingsAndTransitions();
  TestAutoPipDefault();
  TestPermissionExposureFilter();
  TestPwaStatesAndActions();
  TestOriginValidation();
  TestSiteSecurity();
  TestClearIsolation();
  std::cout << "SITE_CONTROLS_POLICY_TEST_OK\n";
  return 0;
}
