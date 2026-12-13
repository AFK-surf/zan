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
  assert(kAllSitePermissionKeys.size() == 5);
  assert(IsSupportedPermissionKey("camera"));
  assert(IsSupportedPermissionKey("microphone"));
  assert(IsSupportedPermissionKey("geolocation"));
  assert(IsSupportedPermissionKey("notifications"));
  assert(IsSupportedPermissionKey("clipboard"));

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
  assert(!ParseSitePwaAction("uninstall").has_value());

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
  TestPermissionExposureFilter();
  TestPwaStatesAndActions();
  TestOriginValidation();
  std::cout << "SITE_CONTROLS_POLICY_TEST_OK\n";
  return 0;
}
