#include "chrome/browser/ui/zan/zan_window_bridge.h"

#include <utility>
#include <string>

#include "base/functional/bind.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/certificate_viewer.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/picture_in_picture/auto_picture_in_picture_tab_helper.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/web_applications/web_app_command_scheduler.h"
#include "chrome/browser/web_applications/web_app_filter.h"
#include "chrome/browser/web_applications/web_app_provider.h"
#include "chrome/browser/web_applications/web_app_registrar.h"
#include "chrome/browser/web_applications/web_app_tab_helper.h"
#include "components/content_settings/browser/page_specific_content_settings.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_pattern.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/prefs/pref_service.h"
#include "components/security_state/core/security_state.h"
#include "components/web_modal/web_contents_modal_dialog_manager.h"
#include "components/web_modal/web_contents_modal_dialog_manager_delegate.h"
#include "components/webapps/browser/banners/app_banner_manager.h"
#include "components/webapps/browser/banners/installable_web_app_check_result.h"
#include "components/webapps/browser/installable/installable_metrics.h"
#include "components/webapps/browser/uninstall_result_code.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/ssl_status.h"
#include "content/public/browser/web_contents.h"
#include "net/cert/x509_certificate.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/non_client_view.h"
#include "url/gurl.h"
#include "url/origin.h"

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
    case SitePermissionKey::kAutoPictureInPicture:
      return ContentSettingsType::AUTO_PICTURE_IN_PICTURE;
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

// Chromium forbids SetDefaultContentSetting on an off-the-record map, so every
// default read/write below goes through a regular profile only.
HostContentSettingsMap* RegularProfileSettingsMap(Profile* profile) {
  if (!profile || !profile->IsRegularProfile()) {
    return nullptr;
  }
  return HostContentSettingsMapFactory::GetForProfile(profile);
}

// The page registered an auto-PiP handler, or is in (auto) PiP right now.
bool IsAutoPipInUse(content::WebContents* wc) {
  if (wc->HasPictureInPictureVideo() || wc->HasPictureInPictureDocument()) {
    return true;
  }
  auto* auto_pip = AutoPictureInPictureTabHelper::FromWebContents(wc);
  return auto_pip && (auto_pip->HasAutoPictureInPictureBeenRegistered() ||
                      auto_pip->IsInAutoPictureInPicture());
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
  bv->UpdateLoadingAnimations(bv->IsVisible() && !bv->IsMinimized());
  return true;
}

bool IsCurrentSiteDocument(content::WebContents* wc) {
  if (!wc || !wc->GetPrimaryMainFrame()) {
    return false;
  }
  const auto& committed = wc->GetLastCommittedURL();
  const auto& visible = wc->GetVisibleURL();
  auto& controller = wc->GetController();
  const auto& origin = wc->GetPrimaryMainFrame()->GetLastCommittedOrigin();
  return committed.is_valid() && committed.SchemeIsHTTPOrHTTPS() &&
         committed.has_host() && visible.SchemeIsHTTPOrHTTPS() &&
         controller.GetLastCommittedEntry() &&
         controller.GetVisibleEntry() == controller.GetLastCommittedEntry() &&
         origin == url::Origin::Create(committed) &&
         (visible == committed || origin == url::Origin::Create(visible));
}

base::DictValue GetSiteSecurityInfo(content::WebContents* wc,
                                    std::string& legacy_level) {
  SiteSecurity info;
  if (IsCurrentSiteDocument(wc)) {
    legacy_level = SecurityLevelToString(
        chrome_security_state::GetCommittedSecurityLevel(wc));
    const auto& ssl = wc->GetController().GetLastCommittedEntry()->GetSSL();
    const auto& cert = ssl.certificate;
    const bool mixed =
        ssl.content_status & (content::SSLStatus::DISPLAYED_INSECURE_CONTENT |
                              content::SSLStatus::RAN_INSECURE_CONTENT);
    const auto certificate_ms = [](base::Time time) {
      return time.is_null() ? 0.0
                            : time.InMillisecondsFSinceUnixEpochIgnoringNull();
    };
    info = DescribeSiteSecurity(
        wc->GetLastCommittedURL().scheme(), legacy_level, mixed, !!cert,
        cert ? base::UTF8ToUTF16(cert->issuer().GetDisplayName()) : u"",
        cert ? base::UTF8ToUTF16(cert->subject().GetDisplayName()) : u"",
        cert ? certificate_ms(cert->valid_start()) : 0.0,
        cert ? certificate_ms(cert->valid_expiry()) : 0.0,
        base::Time::Now().InMillisecondsFSinceUnixEpochIgnoringNull());
  } else if (wc && wc->GetVisibleURL().SchemeIsHTTPOrHTTPS()) {
    legacy_level =
        SecurityLevelToString(chrome_security_state::GetSecurityLevel(wc));
    info.state = "warning";
    info.summary = "Connection not verified";
  } else if (wc) {
    legacy_level = wc->GetVisibleURL().SchemeIs("chrome") ||
                           wc->GetVisibleURL().SchemeIs("chrome-extension")
                       ? "internal"
                       : "none";
  }
  base::DictValue out;
  out.Set("state", info.state);
  out.Set("summary", info.summary);
  out.Set("issuer", std::u16string_view(info.issuer));
  out.Set("subject", std::u16string_view(info.subject));
  out.Set("validFromMs", info.valid_from_ms);
  out.Set("validToMs", info.valid_to_ms);
  out.Set("hasCertificate", info.has_certificate);
  out.Set("isMixedContent", info.mixed);
  return out;
}

bool OpenCertificateViewer(content::WebContents* wc) {
  if (!IsCurrentSiteDocument(wc)) {
    return false;
  }
  auto cert = wc->GetController().GetLastCommittedEntry()->GetSSL().certificate;
  auto parent = wc->GetTopLevelNativeWindow();
  auto* manager = web_modal::WebContentsModalDialogManager::FromWebContents(wc);
  auto* delegate = manager ? manager->delegate() : nullptr;
  if (!cert || !parent || !delegate ||
      !delegate->GetWebContentsModalDialogHost(wc)) {
    return false;
  }
  ShowCertificateViewer(wc, parent, cert.get(),
                        CertificateViewerEntrypoint::kPageInfo);
  return true;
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
        key == SitePermissionKey::kAutoPictureInPicture
            ? IsAutoPipInUse(wc)
            : pscs &&
                  (pscs->IsContentAllowed(type) || pscs->IsContentBlocked(type));
    const SitePermissionEntry entry{
        key, FromContentSetting(raw), in_use, is_non_default};
    if (!ShouldExposeSitePermissionEntry(entry)) {
      continue;
    }
    base::DictValue item;
    item.Set("key", std::string(SitePermissionKeyToString(entry.key)));
    item.Set("state", std::string(SitePermissionSettingToString(entry.state)));
    item.Set("inUse", entry.in_use);
    item.Set("isNonDefault", entry.is_non_default);
    out.Append(std::move(item));
  }
  return out;
}

SitePwaInfo GetSitePwaState(content::WebContents* wc) {
  SitePwaInfo info;
  if (!IsCurrentSiteDocument(wc) || wc->GetBrowserContext()->IsOffTheRecord()) {
    return info;
  }
  auto* helper = web_app::WebAppTabHelper::FromWebContents(wc);
  if (helper && helper->is_in_app_window()) {
    return info;
  }
  auto* provider = web_app::WebAppProvider::GetForWebContents(wc);
  if (!provider || !provider->is_registry_ready()) {
    return info;
  }
  auto& registrar = provider->registrar_unsafe();
  std::optional<webapps::AppId> id = helper ? helper->app_id() : std::nullopt;
  if (!id) {
    auto* banner = webapps::AppBannerManager::FromWebContents(wc);
    if (!banner) {
      return info;
    }
    using Result = webapps::InstallableWebAppCheckResult;
    const auto result = banner->GetInstallableWebAppCheckResult();
    if (result == Result::kYes_Promotable ||
        result == Result::kYes_ByUserRequest) {
      info.state = SitePwaState::kInstallable;
      info.name = base::UTF16ToUTF8(
          webapps::AppBannerManager::GetInstallableWebAppName(wc));
      return info;
    }
    if (result == Result::kNo_AlreadyInstalled) {
      id = web_app::WebAppTabHelper::FindAppIdForUrl(registrar,
                                                     wc->GetLastCommittedURL());
    }
  }
  if (id &&
      registrar.AppMatches(*id, web_app::WebAppFilter::InstalledInChrome())) {
    info.state = SitePwaState::kInstalled;
    info.app_id = *id;
    info.name = registrar.GetAppShortName(*id);
    info.can_uninstall = registrar.CanUserUninstallWebApp(*id) &&
                         !registrar.IsInstalledByPolicy(*id);
  }
  return info;
}

void UninstallSitePwa(content::WebContents* wc,
                      const std::string& app_id,
                      SiteReply reply) {
  const SitePwaInfo info = GetSitePwaState(wc);
  if (app_id.empty() || app_id != info.app_id ||
      !CanTriggerSitePwaAction(info.state, SitePwaAction::kUninstall,
                               info.can_uninstall)) {
    std::move(reply).Run(base::Value());
    return;
  }
  auto* provider = web_app::WebAppProvider::GetForWebContents(wc);
  if (!provider ||
      web_app::WebAppTabHelper::FindAppIdForUrl(
          provider->registrar_unsafe(), wc->GetLastCommittedURL()) != app_id) {
    std::move(reply).Run(base::Value());
    return;
  }
  provider->scheduler().RemoveUserUninstallableManagements(
      app_id, webapps::WebappUninstallSource::kAppMenu,
      base::BindOnce(
          [](SiteReply done, webapps::UninstallResultCode result) {
            std::move(done).Run(
                result == webapps::UninstallResultCode::kAppRemoved
                    ? base::Value(true)
                    : base::Value());
          },
          std::move(reply)));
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

void EnsureAutoPipDefaultApplied(Profile* profile) {
  HostContentSettingsMap* map = RegularProfileSettingsMap(profile);
  PrefService* prefs = map ? profile->GetPrefs() : nullptr;
  if (!prefs || !prefs->FindPreference(kAutoPipDefaultAppliedPref)) {
    return;
  }
  const bool already_applied = prefs->GetBoolean(kAutoPipDefaultAppliedPref);
  if (already_applied) {
    return;
  }
  const ContentSetting current = map->GetDefaultContentSetting(
      ContentSettingsType::AUTO_PICTURE_IN_PICTURE);
  if (ShouldApplyAutoPipDefaultAllow(/*is_regular_profile=*/true,
                                     already_applied,
                                     FromContentSetting(current))) {
    map->SetDefaultContentSetting(ContentSettingsType::AUTO_PICTURE_IN_PICTURE,
                                  CONTENT_SETTING_ALLOW);
  }
  prefs->SetBoolean(kAutoPipDefaultAppliedPref, true);
}

bool GetAutoPipDefaultEnabled(Profile* profile) {
  HostContentSettingsMap* map = RegularProfileSettingsMap(profile);
  if (!map) {
    return false;
  }
  return IsAutoPipDefaultEnabled(
      /*is_regular_profile=*/true,
      FromContentSetting(map->GetDefaultContentSetting(
          ContentSettingsType::AUTO_PICTURE_IN_PICTURE)));
}

bool SetAutoPipDefaultEnabled(Profile* profile, bool enabled) {
  HostContentSettingsMap* map = RegularProfileSettingsMap(profile);
  if (!map) {
    return false;
  }
  map->SetDefaultContentSetting(
      ContentSettingsType::AUTO_PICTURE_IN_PICTURE,
      ToContentSetting(AutoPipDefaultSettingForToggle(enabled)));
  PrefService* prefs = profile->GetPrefs();
  if (prefs && prefs->FindPreference(kAutoPipDefaultAppliedPref)) {
    prefs->SetBoolean(kAutoPipDefaultAppliedPref, true);
  }
  return true;
}

bool TriggerPwaAction(BrowserWindowInterface* browser, SitePwaAction action) {
  if (!browser || action == SitePwaAction::kUninstall) {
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
