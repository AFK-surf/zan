#include "chrome/browser/ui/zan/zan_window_bridge.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/picture_in_picture/picture_in_picture_window_manager.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_window.h"
#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface_iterator.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/page_info/page_info_bubble_specification.h"
#include "chrome/browser/ui/views/page_info/page_info_bubble_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/security_state/core/security_state.h"
#include "components/tabs/public/tab_interface.h"
#include "components/webapps/browser/banners/app_banner_manager.h"
#include "components/webapps/browser/banners/installable_web_app_check_result.h"
#include "content/public/browser/media_session.h"
#include "content/public/browser/web_contents.h"
#include "net/cert/x509_certificate.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/base_window.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/window/non_client_view.h"
#include "url/gurl.h"

namespace zan {

namespace {

std::set<int>& LittleArcWindowIds() {
  static base::NoDestructor<std::set<int>> ids;
  return *ids;
}

void PruneClosedLittleArcWindows() {
  auto& ids = LittleArcWindowIds();
  if (ids.empty()) {
    return;
  }
  std::set<int> live;
  for (BrowserWindowInterface* bwi : GetAllBrowserWindowInterfaces()) {
    if (bwi) {
      live.insert(bwi->GetSessionID().id());
    }
  }
  std::erase_if(ids, [&live](int id) { return !live.contains(id); });
}

std::optional<SkColor> ParseHexColor(const std::string& raw) {
  std::string s = raw;
  if (!s.empty() && s.front() == '#') {
    s.erase(s.begin());
  }
  if (s.size() != 6) {
    return std::nullopt;
  }
  uint32_t rgb = 0;
  if (!base::HexStringToUInt(s, &rgb)) {
    return std::nullopt;
  }
  return SkColorSetRGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

const char* WindowTypeToString(BrowserWindowInterface::Type type) {
  switch (type) {
    case BrowserWindowInterface::TYPE_NORMAL:
      return "normal";
    case BrowserWindowInterface::TYPE_POPUP:
      return "popup";
    case BrowserWindowInterface::TYPE_APP:
      return "app";
    case BrowserWindowInterface::TYPE_APP_POPUP:
      return "app_popup";
    case BrowserWindowInterface::TYPE_DEVTOOLS:
      return "devtools";
    default:
      return "other";
  }
}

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

GURL ResolveUrlOrDefault(const std::string& raw) {
  if (raw.empty()) {
    return GURL("chrome://newtab/");
  }
  GURL parsed(raw);
  if (parsed.is_valid() && parsed.has_scheme()) {
    return parsed;
  }
  return GURL("https://" + raw);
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

bool SetWindowThemeColor(Profile* profile, const std::string& rgb_hex) {
  if (!profile) {
    return false;
  }
  ThemeService* theme = ThemeServiceFactory::GetForProfile(profile);
  if (!theme) {
    return false;
  }
  if (rgb_hex.empty() || base::EqualsCaseInsensitiveASCII(rgb_hex, "reset")) {
    theme->SetUserColor(std::nullopt);
    return true;
  }
  auto color = ParseHexColor(rgb_hex);
  if (!color) {
    return false;
  }
  theme->SetUserColor(*color);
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

bool OpenPageInfo(BrowserWindowInterface* browser, content::WebContents* wc) {
  if (!browser || !wc || !browser->GetWindow() ||
      !browser->GetTabStripModel()) {
    return false;
  }
  if (browser->GetTabStripModel()->GetActiveWebContents() != wc) {
    return false;
  }
  const GURL url = wc->GetLastCommittedURL();
  if (!url.is_valid()) {
    return false;
  }
  gfx::NativeWindow native_window = browser->GetWindow()->GetNativeWindow();
  views::Widget* widget =
      views::Widget::GetWidgetForNativeWindow(native_window);
  if (!widget || !widget->GetContentsView()) {
    return false;
  }

  std::unique_ptr<PageInfoBubbleSpecification> spec =
      PageInfoBubbleSpecification::Builder(
          views::BubbleAnchor(widget->GetContentsView()), native_window, wc,
          url)
          .Build();
  views::BubbleDialogDelegateView* bubble =
      PageInfoBubbleView::CreatePageInfoBubble(std::move(spec));
  if (!bubble || !bubble->GetWidget()) {
    return false;
  }
  bubble->GetWidget()->Show();
  return true;
}

std::string OpenLittleArc(Profile* profile, const std::string& raw_url) {
  if (!profile) {
    return std::string();
  }
  BrowserWindowCreateParams params =
      BrowserWindowCreateParams::CreateForAppPopup(
          "zan-little-arc", /*trusted_source=*/false,
          gfx::Rect(0, 0, 920, 680), profile, /*user_gesture=*/true);
  BrowserWindowInterface* popup = CreateBrowserWindow(std::move(params));
  if (!popup) {
    return std::string();
  }
  chrome::AddTabAt(popup, ResolveUrlOrDefault(raw_url), -1, true);
  if (popup->GetWindow()) {
    popup->GetWindow()->Show();
  }
  const int id = popup->GetSessionID().id();
  PruneClosedLittleArcWindows();
  LittleArcWindowIds().insert(id);
  return base::NumberToString(id);
}

bool PromoteWindowToMain(BrowserWindowInterface* current,
                         const std::string& source_window_id) {
  if (!current || !current->GetProfile()) {
    return false;
  }
  PruneClosedLittleArcWindows();
  Profile* profile = current->GetProfile();

  BrowserWindowInterface* source = current;
  if (!source_window_id.empty()) {
    source = nullptr;
    for (BrowserWindowInterface* candidate : GetAllBrowserWindowInterfaces()) {
      if (candidate && candidate->GetProfile() == profile &&
          base::NumberToString(candidate->GetSessionID().id()) ==
              source_window_id) {
        source = candidate;
        break;
      }
    }
  }
  if (!source || source->GetType() == BrowserWindowInterface::TYPE_NORMAL ||
      !LittleArcWindowIds().contains(source->GetSessionID().id()) ||
      !source->GetTabStripModel()) {
    return false;
  }
  TabStripModel* src_model = source->GetTabStripModel();
  const int active_idx = src_model->active_index();
  if (active_idx < 0 || active_idx >= src_model->count()) {
    return false;
  }

  BrowserWindowInterface* target = nullptr;
  for (BrowserWindowInterface* candidate : GetAllBrowserWindowInterfaces()) {
    if (candidate && candidate != source &&
        candidate->GetProfile() == profile &&
        candidate->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
        candidate->GetTabStripModel()) {
      target = candidate;
      break;
    }
  }
  if (!target) {
    BrowserWindowCreateParams params(profile, /*from_user_gesture=*/true);
    target = CreateBrowserWindow(std::move(params));
  }
  if (!target || !target->GetTabStripModel()) {
    return false;
  }

  const int source_id = source->GetSessionID().id();
  chrome::MoveTabsToExistingWindow(source, target, {active_idx});
  LittleArcWindowIds().erase(source_id);
  if (target->GetWindow()) {
    target->GetWindow()->Show();
    target->GetWindow()->Activate();
  }
  return true;
}

void OpenNewWindow(Profile* current_profile,
                   const std::string& profile_id,
                   base::OnceCallback<void(bool)> callback) {
  if (profile_id.empty()) {
    if (!current_profile) {
      std::move(callback).Run(false);
      return;
    }
    ScopedBypassShortcutIntercept bypass;
    chrome::NewEmptyWindow(current_profile);
    std::move(callback).Run(true);
    return;
  }

  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) {
    std::move(callback).Run(false);
    return;
  }
  base::FilePath target_path;
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
    if (entry && entry->GetPath().BaseName().AsUTF8Unsafe() == profile_id) {
      target_path = entry->GetPath();
      break;
    }
  }
  if (target_path.empty()) {
    std::move(callback).Run(false);
    return;
  }
  profiles::SwitchToProfile(
      target_path, /*always_create=*/true,
      base::BindOnce(
          [](base::OnceCallback<void(bool)> cb,
             BrowserWindowInterface* created) {
            std::move(cb).Run(created != nullptr);
          },
          std::move(callback)));
}

base::ListValue ListWindows(BrowserWindowInterface* current) {
  base::ListValue out;
  if (!current || !current->GetProfile()) {
    return out;
  }
  Profile* profile = current->GetProfile();
  for (BrowserWindowInterface* bwi : GetAllBrowserWindowInterfaces()) {
    if (!bwi || bwi->GetProfile() != profile || !bwi->GetWindow() ||
        !bwi->GetTabStripModel() || bwi->GetTabStripModel()->count() <= 0) {
      continue;
    }
    base::DictValue item;
    item.Set("id", base::NumberToString(bwi->GetSessionID().id()));
    item.Set("type", WindowTypeToString(bwi->GetType()));
    item.Set("current", bwi == current);
    item.Set("focused", bwi->GetWindow()->IsActive());
    TabStripModel* model = bwi->GetTabStripModel();
    item.Set("tabCount", model->count());
    std::string active_title;
    if (content::WebContents* wc = model->GetActiveWebContents()) {
      active_title = base::UTF16ToUTF8(wc->GetTitle());
    }
    item.Set("activeTabTitle", active_title);
    item.Set("profileId", profile->GetPath().BaseName().AsUTF8Unsafe());
    out.Append(std::move(item));
  }
  return out;
}

bool MoveTabToWindow(BrowserWindowInterface* source,
                     int tab_id,
                     const std::string& target_window_id) {
  if (!source || !source->GetTabStripModel() || target_window_id.empty()) {
    return false;
  }
  TabStripModel* src_model = source->GetTabStripModel();
  int src_index = -1;
  for (int i = 0; i < src_model->count(); ++i) {
    if (tabs::TabInterface* tab = src_model->GetTabAtIndex(i)) {
      if (static_cast<int>(tab->GetHandle().raw_value()) == tab_id) {
        src_index = i;
        break;
      }
    }
  }
  if (src_index < 0) {
    return false;
  }

  BrowserWindowInterface* target = nullptr;
  for (BrowserWindowInterface* candidate : GetAllBrowserWindowInterfaces()) {
    if (candidate && candidate != source &&
        candidate->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
        candidate->GetProfile() == source->GetProfile() &&
        base::NumberToString(candidate->GetSessionID().id()) ==
            target_window_id) {
      target = candidate;
      break;
    }
  }
  if (!target || !target->GetTabStripModel()) {
    return false;
  }

  chrome::MoveTabsToExistingWindow(source, target, {src_index});
  if (target->GetWindow()) {
    target->GetWindow()->Show();
    target->GetWindow()->Activate();
  }
  return true;
}

std::string DetachTabToNewWindow(BrowserWindowInterface* source, int tab_id) {
  if (!source || !source->GetProfile() || !source->GetTabStripModel()) {
    return std::string();
  }
  TabStripModel* src_model = source->GetTabStripModel();
  if (src_model->count() <= 1) {
    return std::string();
  }
  int src_index = -1;
  for (int i = 0; i < src_model->count(); ++i) {
    if (tabs::TabInterface* tab = src_model->GetTabAtIndex(i)) {
      if (static_cast<int>(tab->GetHandle().raw_value()) == tab_id) {
        src_index = i;
        break;
      }
    }
  }
  if (src_index < 0) {
    return std::string();
  }

  std::vector<int> indices_to_move;
  if (auto split = src_model->GetSplitForTab(src_index); split.has_value()) {
    for (int i = 0; i < src_model->count(); ++i) {
      if (src_model->GetSplitForTab(i) == split) {
        indices_to_move.push_back(i);
      }
    }
  } else {
    indices_to_move.push_back(src_index);
  }
  if (indices_to_move.empty() ||
      static_cast<int>(indices_to_move.size()) >= src_model->count() ||
      !chrome::CanMoveTabsToNewWindow(source, indices_to_move)) {
    return std::string();
  }

  BrowserWindowCreateParams params(source->GetProfile(),
                                   /*from_user_gesture=*/true);
  BrowserWindowInterface* target = CreateBrowserWindow(std::move(params));
  if (!target || !target->GetTabStripModel()) {
    return std::string();
  }
  chrome::MoveTabsToExistingWindow(source, target, indices_to_move);
  if (target->GetWindow()) {
    target->GetWindow()->Show();
    target->GetWindow()->Activate();
  }
  return base::NumberToString(target->GetSessionID().id());
}

bool CanInstallPwa(BrowserWindowInterface* browser) {
  if (!browser || !browser->GetTabStripModel() ||
      !chrome::IsCommandEnabled(browser, IDC_INSTALL_PWA)) {
    return false;
  }
  content::WebContents* wc =
      browser->GetTabStripModel()->GetActiveWebContents();
  if (!wc) {
    return false;
  }
  auto* manager = webapps::AppBannerManager::FromWebContents(wc);
  if (!manager) {
    return false;
  }
  return manager->GetInstallableWebAppCheckResult() ==
         webapps::InstallableWebAppCheckResult::kYes_Promotable;
}

bool InstallPwa(BrowserWindowInterface* browser) {
  if (!CanInstallPwa(browser)) {
    return false;
  }
  ScopedBypassShortcutIntercept bypass;
  chrome::ExecuteCommand(browser, IDC_INSTALL_PWA);
  return true;
}

bool ToggleTabPictureInPicture(content::WebContents* wc) {
  if (!wc) {
    return false;
  }
  if (wc->HasPictureInPictureVideo() || wc->HasPictureInPictureDocument()) {
    if (content::MediaSession* ms = content::MediaSession::GetIfExists(wc)) {
      ms->ExitPictureInPicture();
    } else if (auto* manager = PictureInPictureWindowManager::GetInstance()) {
      manager->ExitPictureInPictureSoon();
    }
    return true;
  }
  content::MediaSession* ms = content::MediaSession::Get(wc);
  if (!ms) {
    return false;
  }
  ms->EnterPictureInPicture();
  return true;
}

std::string GetAutoPipMode(Profile* profile) {
  if (!profile) {
    return "ask";
  }
  HostContentSettingsMap* map =
      HostContentSettingsMapFactory::GetForProfile(profile);
  if (!map) {
    return "ask";
  }
  switch (map->GetDefaultContentSetting(
      ContentSettingsType::AUTO_PICTURE_IN_PICTURE)) {
    case CONTENT_SETTING_ALLOW:
      return "allow";
    case CONTENT_SETTING_BLOCK:
      return "block";
    default:
      return "ask";
  }
}

bool SetAutoPipMode(Profile* profile, const std::string& mode) {
  if (!profile) {
    return false;
  }
  ContentSetting setting = CONTENT_SETTING_DEFAULT;
  if (mode == "allow") {
    setting = CONTENT_SETTING_ALLOW;
  } else if (mode == "block") {
    setting = CONTENT_SETTING_BLOCK;
  } else if (mode == "ask") {
    setting = CONTENT_SETTING_ASK;
  } else {
    return false;
  }
  HostContentSettingsMap* map =
      HostContentSettingsMapFactory::GetForProfile(profile);
  if (!map) {
    return false;
  }
  map->SetDefaultContentSetting(ContentSettingsType::AUTO_PICTURE_IN_PICTURE,
                                setting);
  return true;
}

}  // namespace zan
