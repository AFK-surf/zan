#include "chrome/browser/ui/zan/zan_window_bridge.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_window.h"
#include "chrome/browser/themes/theme_service.h"
#include "chrome/browser/themes/theme_service_factory.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface_iterator.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/page_info/page_info_bubble_specification.h"
#include "chrome/browser/ui/views/page_info/page_info_bubble_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/ssl_status.h"
#include "content/public/browser/web_contents.h"
#include "net/cert/cert_status_flags.h"
#include "net/cert/x509_certificate.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/base_window.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/bubble/bubble_dialog_delegate_view.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace zan {

namespace {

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
  if (!browser) {
    return false;
  }
  SetTopToolbarHiddenForBrowser(browser, !visible);
  if (ui::BaseWindow* win = browser->GetWindow()) {
    if (views::Widget* widget =
            views::Widget::GetWidgetForNativeWindow(win->GetNativeWindow())) {
      if (views::View* root = widget->GetRootView()) {
        root->InvalidateLayout();
        widget->LayoutRootViewIfNecessary();
      }
    }
  }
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
  const GURL url = wc->GetLastCommittedURL();
  out.Set("url", url.spec());
  out.Set("host", std::string(url.host()));
  out.Set("scheme", std::string(url.scheme()));

  bool secure = false;
  std::string level = "none";
  std::string subject;
  std::string issuer;
  double expiry_ms = 0;

  if (url.SchemeIs("chrome") || url.SchemeIs("chrome-extension")) {
    secure = true;
    level = "internal";
  } else if (content::NavigationEntry* entry =
                 wc->GetController().GetVisibleEntry()) {
    const content::SSLStatus& ssl = entry->GetSSL();
    if (url.SchemeIsCryptographic() && ssl.certificate) {
      subject = ssl.certificate->subject().GetDisplayName();
      issuer = ssl.certificate->issuer().GetDisplayName();
      expiry_ms =
          ssl.certificate->valid_expiry().InMillisecondsFSinceUnixEpoch();
      if (net::IsCertStatusError(ssl.cert_status)) {
        secure = false;
        level = "dangerous";
      } else if (ssl.content_status &
                 content::SSLStatus::RAN_INSECURE_CONTENT) {
        secure = false;
        level = "warning";
      } else {
        secure = true;
        level = "secure";
      }
    } else if (url.SchemeIs("http")) {
      secure = false;
      level = "warning";
    }
  }

  out.Set("secure", secure);
  out.Set("securityLevel", level);
  if (!subject.empty()) {
    out.Set("certSubject", subject);
  }
  if (!issuer.empty()) {
    out.Set("certIssuer", issuer);
  }
  if (expiry_ms > 0) {
    out.Set("validExpiryMs", expiry_ms);
  }
  return out;
}

bool OpenPageInfo(BrowserWindowInterface* browser, content::WebContents* wc) {
  if (!browser || !wc || !browser->GetWindow()) {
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

bool OpenLittleArc(Profile* profile, const std::string& raw_url) {
  if (!profile) {
    return false;
  }
  BrowserWindowCreateParams params =
      BrowserWindowCreateParams::CreateForAppPopup(
          "zan-little-arc", /*trusted_source=*/false,
          gfx::Rect(0, 0, 920, 680), profile, /*user_gesture=*/true);
  BrowserWindowInterface* popup = CreateBrowserWindow(std::move(params));
  if (!popup) {
    return false;
  }
  chrome::AddTabAt(popup, ResolveUrlOrDefault(raw_url), -1, true);
  if (popup->GetWindow()) {
    popup->GetWindow()->Show();
  }
  return true;
}

bool PromoteWindowToMain(BrowserWindowInterface* browser) {
  if (!browser || !browser->GetTabStripModel() || !browser->GetProfile()) {
    return false;
  }
  TabStripModel* src_model = browser->GetTabStripModel();
  const int active_idx = src_model->active_index();
  if (active_idx < 0 || active_idx >= src_model->count()) {
    return false;
  }

  BrowserWindowInterface* target = nullptr;
  for (BrowserWindowInterface* candidate : GetAllBrowserWindowInterfaces()) {
    if (candidate && candidate != browser &&
        candidate->GetProfile() == browser->GetProfile() &&
        candidate->GetType() == BrowserWindowInterface::TYPE_NORMAL) {
      target = candidate;
      break;
    }
  }
  if (!target) {
    BrowserWindowCreateParams params(browser->GetProfile(),
                                     /*from_user_gesture=*/true);
    target = CreateBrowserWindow(std::move(params));
  }
  if (!target || !target->GetTabStripModel()) {
    return false;
  }

  std::unique_ptr<content::WebContents> moved =
      src_model->DetachWebContentsAtForInsertion(active_idx);
  if (!moved) {
    return false;
  }
  target->GetTabStripModel()->InsertWebContentsAt(
      target->GetTabStripModel()->count(), std::move(moved),
      AddTabTypes::ADD_ACTIVE);
  if (target->GetWindow()) {
    target->GetWindow()->Show();
    target->GetWindow()->Activate();
  }
  if (src_model->empty() && browser->GetWindow()) {
    browser->GetWindow()->Close();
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
  for (BrowserWindowInterface* bwi : GetAllBrowserWindowInterfaces()) {
    if (!bwi) {
      continue;
    }
    base::DictValue item;
    item.Set("id", base::NumberToString(bwi->GetSessionID().id()));
    item.Set("type", WindowTypeToString(bwi->GetType()));
    item.Set("current", bwi == current);
    item.Set("focused", bwi->GetWindow() ? bwi->GetWindow()->IsActive() : false);
    int tab_count = 0;
    std::string active_title;
    if (TabStripModel* model = bwi->GetTabStripModel()) {
      tab_count = model->count();
      if (content::WebContents* wc = model->GetActiveWebContents()) {
        active_title = base::UTF16ToUTF8(wc->GetTitle());
      }
    }
    item.Set("tabCount", tab_count);
    item.Set("activeTabTitle", active_title);
    if (bwi->GetProfile()) {
      item.Set("profileId",
               bwi->GetProfile()->GetPath().BaseName().AsUTF8Unsafe());
    }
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
        base::NumberToString(candidate->GetSessionID().id()) ==
            target_window_id) {
      target = candidate;
      break;
    }
  }
  if (!target || !target->GetTabStripModel() ||
      target->GetProfile() != source->GetProfile()) {
    return false;
  }

  std::unique_ptr<content::WebContents> moved =
      src_model->DetachWebContentsAtForInsertion(src_index);
  if (!moved) {
    return false;
  }
  target->GetTabStripModel()->InsertWebContentsAt(
      target->GetTabStripModel()->count(), std::move(moved),
      AddTabTypes::ADD_ACTIVE);
  if (target->GetWindow()) {
    target->GetWindow()->Show();
    target->GetWindow()->Activate();
  }
  return true;
}

}  // namespace zan
