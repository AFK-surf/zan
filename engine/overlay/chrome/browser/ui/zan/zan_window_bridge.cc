#include "chrome/browser/ui/zan/zan_window_bridge.h"

#include <memory>
#include <string>

#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "components/security_state/core/security_state.h"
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

}  // namespace zan
