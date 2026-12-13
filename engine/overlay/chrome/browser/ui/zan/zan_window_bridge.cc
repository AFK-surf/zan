#include "chrome/browser/ui/zan/zan_window_bridge.h"

#include <memory>
#include <string>

#include "base/strings/utf_string_conversions.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/web_applications/web_app_provider.h"
#include "chrome/browser/web_applications/web_app_registrar.h"
#include "chrome/browser/web_applications/web_app_tab_helper.h"
#include "components/content_settings/browser/page_specific_content_settings.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_pattern.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/security_state/core/security_state.h"
#include "components/webapps/browser/banners/app_banner_manager.h"
#include "components/webapps/browser/banners/installable_web_app_check_result.h"
#include "content/public/browser/web_contents.h"
#include "net/cert/x509_certificate.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/non_client_view.h"
#include "url/gurl.h"

namespace zan {

namespace {

const char* SecurityLevelToString(security_state::SecurityLevel level) {
  switch (level) {
    case security_state::SECURE:
      return "secure";
    case security_state::WARNING:
      return "warning";
    case security_state::DANGEROUS:
      return "dangerous";
    case security_state::NONE:
    case security_state::SECURITY_LEVEL_COUNT:
      return "none";
  }
  return "none";
}

ContentSettingsType ToContentSettingsType(SitePermissionKey key) {
  switch (key) {
    case SitePermissionKey::kCamera:
      return ContentSettingsType::MEDIASTREAM_CAMERA;
    case SitePermissionKey::kMicrophone:
      return ContentSettingsType::MEDIASTREAM_MIC;
    case SitePermissionKey::kGeolocation:
      return ContentSettingsType::GEOLOCATION;
    case SitePermissionKey::kNotifications:
      return ContentSettingsType::NOTIFICATIONS;
    case SitePermissionKey::kClipboard:
      return ContentSettingsType::CLIPBOARD_READ_WRITE;
  }
  return ContentSettingsType::DEFAULT;
}

SitePermissionSetting FromContentSetting(ContentSetting setting) {
  switch (setting) {
    case CONTENT_SETTING_ALLOW:
      return SitePermissionSetting::kAllow;
    case CONTENT_SETTING_BLOCK:
      return SitePermissionSetting::kBlock;
    default:
      return SitePermissionSetting::kAsk;
  }
}

ContentSetting ToContentSetting(SitePermissionSetting setting) {
  switch (setting) {
    case SitePermissionSetting::kAllow:
      return CONTENT_SETTING_ALLOW;
    case SitePermissionSetting::kBlock:
      return CONTENT_SETTING_BLOCK;
    case SitePermissionSetting::kAsk:
      return CONTENT_SETTING_DEFAULT;
  }
  return CONTENT_SETTING_DEFAULT;
}

GURL EffectiveSiteControlsUrl(content::WebContents* wc) {
  if (!wc) {
    return GURL();
  }
  const GURL& committed = wc->GetLastCommittedURL();
  if (committed.is_valid() && !committed.is_empty()) {
    return committed;
  }
  return wc->GetVisibleURL();
}

}  // namespace

bool SetTopToolbarVisible(BrowserWindowInterface* browser, bool visible) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return false;
  }
  BrowserView* bv = BrowserView::GetBrowserViewForBrowser(browser);
  if (!bv || !bv->GetWidget()) {
    return false;
  }
  SetTopToolbarHiddenForBrowser(browser, !visible);
  if (ToolbarView* toolbar = bv->toolbar()) {
    toolbar->InvalidateLayout();
  }
  bv->InvalidateLayout();
  if (views::NonClientView* ncv = bv->GetWidget()->non_client_view()) {
    ncv->InvalidateLayout();
  }
  bv->GetWidget()->LayoutRootViewIfNecessary();
  return true;
}

base::DictValue GetSiteSecurityInfo(content::WebContents* wc) {
  base::DictValue out;
  if (!wc) {
    return out;
  }
  std::unique_ptr<security_state::VisibleSecurityState> state =
      chrome_security_state::GetVisibleSecurityState(wc);
  if (!state) {
    return out;
  }
  const GURL& url = state->url;
  out.Set("url", url.spec());
  out.Set("host", std::string(url.host()));
  out.Set("scheme", std::string(url.scheme()));

  if (url.SchemeIs("chrome") || url.SchemeIs("chrome-extension")) {
    out.Set("secure", true);
    out.Set("securityLevel", "internal");
    return out;
  }

  const security_state::SecurityLevel level =
      security_state::GetSecurityLevel(*state);
  out.Set("secure", level == security_state::SECURE);
  out.Set("securityLevel", SecurityLevelToString(level));

  if (state->certificate) {
    std::string subject = state->certificate->subject().GetDisplayName();
    std::string issuer = state->certificate->issuer().GetDisplayName();
    double expiry_ms =
        state->certificate->valid_expiry().InMillisecondsFSinceUnixEpoch();
    if (!subject.empty()) {
      out.Set("certSubject", subject);
    }
    if (!issuer.empty()) {
      out.Set("certIssuer", issuer);
    }
    if (expiry_ms > 0) {
      out.Set("validExpiryMs", expiry_ms);
    }
  }
  return out;
}

base::ListValue GetSitePermissions(content::WebContents* wc) {
  base::ListValue out;
  const GURL url = EffectiveSiteControlsUrl(wc);
  if (!url.is_valid() || !IsSiteControlsOriginAllowed(url.spec())) {
    return out;
  }
  Profile* profile = Profile::FromBrowserContext(wc->GetBrowserContext());
  HostContentSettingsMap* map =
      profile ? HostContentSettingsMapFactory::GetForProfile(profile) : nullptr;
  if (!map) {
    return out;
  }
  content_settings::PageSpecificContentSettings* pscs =
      wc->GetPrimaryMainFrame()
          ? content_settings::PageSpecificContentSettings::GetForFrame(
                wc->GetPrimaryMainFrame())
          : nullptr;
  for (const SitePermissionKey key : kAllSitePermissionKeys) {
    const ContentSettingsType type = ToContentSettingsType(key);
    content_settings::SettingInfo info;
    const ContentSetting raw = map->GetContentSetting(url, url, type, &info);
    const bool is_non_default =
        info.primary_pattern != ContentSettingsPattern::Wildcard() ||
        info.secondary_pattern != ContentSettingsPattern::Wildcard();
    const bool in_use =
        pscs && (pscs->IsContentAllowed(type) || pscs->IsContentBlocked(type));
    const SitePermissionEntry entry{
        key, FromContentSetting(raw), in_use, is_non_default};
    if (!ShouldExposeSitePermissionEntry(entry)) {
      continue;
    }
    base::DictValue item;
    item.Set("key", std::string(SitePermissionKeyToString(entry.key)));
    item.Set("state", std::string(SitePermissionSettingToString(entry.state)));
    item.Set("inUse", entry.in_use);
    out.Append(std::move(item));
  }
  return out;
}

SitePwaInfo GetSitePwaState(content::WebContents* wc) {
  SitePwaInfo info;
  const GURL url = EffectiveSiteControlsUrl(wc);
  if (!url.is_valid() || !IsSiteControlsOriginAllowed(url.spec())) {
    return info;
  }
  if (web_app::WebAppTabHelper* tab_helper =
          web_app::WebAppTabHelper::FromWebContents(wc)) {
    if (tab_helper->is_in_app_window()) {
      return info;
    }
    if (const std::optional<webapps::AppId>& app_id = tab_helper->app_id();
        app_id.has_value()) {
      info.state = SitePwaState::kInstalled;
      Profile* profile = Profile::FromBrowserContext(wc->GetBrowserContext());
      if (web_app::WebAppProvider* provider =
              profile ? web_app::WebAppProvider::GetForWebApps(profile)
                      : nullptr) {
        info.name = provider->registrar_unsafe().GetAppShortName(*app_id);
      }
      return info;
    }
  }
  if (webapps::AppBannerManager* banner =
          webapps::AppBannerManager::FromWebContents(wc)) {
    const webapps::InstallableWebAppCheckResult result =
        banner->GetInstallableWebAppCheckResult();
    if (result == webapps::InstallableWebAppCheckResult::kYes_Promotable ||
        result == webapps::InstallableWebAppCheckResult::kYes_ByUserRequest) {
      info.state = SitePwaState::kInstallable;
      info.name = base::UTF16ToUTF8(
          webapps::AppBannerManager::GetInstallableWebAppName(wc));
    } else if (result ==
               webapps::InstallableWebAppCheckResult::kNo_AlreadyInstalled) {
      info.state = SitePwaState::kInstalled;
      info.name = base::UTF16ToUTF8(
          webapps::AppBannerManager::GetInstallableWebAppName(wc));
    }
  }
  return info;
}

bool SetSitePermission(content::WebContents* wc,
                       SitePermissionKey key,
                       SitePermissionSetting setting) {
  if (!wc) {
    return false;
  }
  const GURL& url = wc->GetLastCommittedURL();
  if (!url.is_valid() || url.is_empty() ||
      !IsSiteControlsOriginAllowed(url.spec())) {
    return false;
  }
  Profile* profile = Profile::FromBrowserContext(wc->GetBrowserContext());
  HostContentSettingsMap* map =
      profile ? HostContentSettingsMapFactory::GetForProfile(profile) : nullptr;
  if (!map) {
    return false;
  }
  const ContentSettingsType type = ToContentSettingsType(key);
  map->SetContentSettingDefaultScope(url, url, type, ToContentSetting(setting));
  return true;
}

bool TriggerPwaAction(BrowserWindowInterface* browser, SitePwaAction action) {
  if (!browser) {
    return false;
  }
  const int cmd_id = (action == SitePwaAction::kInstall)
                         ? IDC_INSTALL_PWA
                         : IDC_OPEN_IN_PWA_WINDOW;
  if (!chrome::IsCommandEnabled(browser, cmd_id)) {
    return false;
  }
  return chrome::ExecuteCommand(browser, cmd_id);
}

}  // namespace zan
