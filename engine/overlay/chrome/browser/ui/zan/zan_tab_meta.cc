#include "chrome/browser/ui/zan/zan_tab_meta.h"

#include <algorithm>
#include <string>

#include "base/strings/escape.h"
#include "chrome/browser/resource_coordinator/lifecycle_unit_state.mojom.h"
#include "chrome/browser/resource_coordinator/tab_lifecycle_unit_external.h"
#include "chrome/browser/ui/browser_commands.h"
#include "components/blocked_content/popup_blocker_tab_helper.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "url/gurl.h"

namespace zan {

void PopulateTabMeta(content::WebContents* wc, base::DictValue& entry) {
  if (!wc) {
    return;
  }
  auto& nav = wc->GetController();
  entry.Set("canGoBack", nav.CanGoBack());
  entry.Set("canGoForward", nav.CanGoForward());
  entry.Set("audible", wc->IsCurrentlyAudible());
  entry.Set("muted", wc->IsAudioMuted());
  entry.Set("inPip", wc->HasPictureInPictureVideo() ||
                         wc->HasPictureInPictureDocument());

  const GURL& url = wc->GetLastCommittedURL();
  if (url.is_valid() && (url.SchemeIsHTTPOrHTTPS())) {
    entry.Set("favIconUrl",
              "chrome://favicon2/?size=32&scaleFactor=2x&allowGoogleServerFallback=0&pageUrl=" +
                  base::EscapeQueryParamValue(url.spec(), /*use_plus=*/false));
  }

  int zoom_percent = 100;
  if (auto* zoom_ctrl = zoom::ZoomController::FromWebContents(wc)) {
    zoom_percent = zoom_ctrl->GetZoomPercent();
  }
  entry.Set("zoomPercent", zoom_percent);

  bool discarded = false;
  if (auto* lifecycle =
          resource_coordinator::TabLifecycleUnitExternal::FromWebContents(wc)) {
    discarded = lifecycle->GetTabState() ==
                ::mojom::LifecycleUnitState::DISCARDED;
  }
  entry.Set("discarded", discarded);

  int blocked_popups = 0;
  if (auto* popup_helper =
          blocked_content::PopupBlockerTabHelper::FromWebContents(wc)) {
    blocked_popups = static_cast<int>(popup_helper->GetBlockedPopupsCount());
  }
  entry.Set("blockedPopupCount", blocked_popups);
}

bool SetTabMuted(content::WebContents* wc, bool muted) {
  if (!wc) {
    return false;
  }
  wc->SetAudioMuted(muted);
  return true;
}

bool SetTabZoom(content::WebContents* wc, int percent) {
  if (!wc) {
    return false;
  }
  auto* zoom_ctrl = zoom::ZoomController::FromWebContents(wc);
  if (!zoom_ctrl) {
    return false;
  }
  if (percent <= 0 || percent == 100) {
    return zoom_ctrl->SetZoomLevel(0.0);
  }
  const double factor = std::clamp(percent, 25, 500) / 100.0;
  return zoom_ctrl->SetZoomLevel(blink::ZoomFactorToZoomLevel(factor));
}

bool DuplicateTabAtIndex(BrowserWindowInterface* browser, int index) {
  if (!browser || index < 0 || !chrome::CanDuplicateTabAt(browser, index)) {
    return false;
  }
  return chrome::DuplicateTabAt(browser, index) != nullptr;
}

bool DiscardTabContents(content::WebContents* wc) {
  if (!wc) {
    return false;
  }
  auto* lifecycle =
      resource_coordinator::TabLifecycleUnitExternal::FromWebContents(wc);
  if (!lifecycle) {
    return false;
  }
  return lifecycle->DiscardTab(::mojom::LifecycleUnitDiscardReason::EXTERNAL);
}

}  // namespace zan
