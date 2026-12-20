#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_ENTRY_POINTS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_ENTRY_POINTS_H_

#include <optional>

#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"

class GURL;
struct NavigateParams;
class TabStripModel;

namespace content {
class NavigationThrottleRegistry;
struct Referrer;
class WebContents;
}  // namespace content

namespace gfx {
class Point;
}  // namespace gfx

namespace url {
class Origin;
}  // namespace url

namespace zan {

// Entry points that open a link in the window's `ZanPeekWidget`.
//
// The upstream callers (render_view_context_menu.cc, browser_navigator.cc, and
// chrome_content_browser_client_navigation_throttles.cc) declare
// these functions themselves instead of including this header, so their
// upstream BUILD.gn targets stay untouched. Keep both declarations in sync.

// Whether the link context menu of `source` offers "Open link in Peek" for
// `link_url`: the Zan shell is on, the URL is http(s), and `source` is either a
// tab of a window that owns a Peek or the page shown in a Peek.
bool ShouldOfferPeekForLink(content::WebContents* source, const GURL& link_url);

// Opens `url` in the Peek of `source`'s window, or re-navigates the Peek that
// shows `source`. `referrer` / `initiator_origin` describe the page the link
// came from; `anchor_in_source` is where the link was (the context menu's
// point, relative to `source`'s view), which Peek grows out of.
bool OpenLinkInPeek(content::WebContents* source,
                    const GURL& url,
                    const content::Referrer& referrer,
                    const std::optional<url::Origin>& initiator_origin,
                    const gfx::Point& anchor_in_source);

// Called by NavigateImpl before choosing a window (Shift+Click kNewWindow and
// Pinned/Favorite cross-site kNewForegroundTab). True consumes the link.
bool MaybeOpenLinkInPeek(const NavigateParams& params);

// Registers the primary main-frame NavigationThrottle that routes plain
// cross-site link clicks from active Pinned/Favorite tabs into Peek.
void MaybeAddPinnedAutoPeekNavigationThrottle(
    content::NavigationThrottleRegistry& registry);

void AttachPeekLinkArming(content::WebContents* contents);
void InvalidatePeekLinkArming(content::WebContents* contents);

// Keeps every tab of one window's tab strip armed for Shift+click.
// Owned by that window's `ZanPeekWidget`.
class ZanPeekTabArming : public TabStripModelObserver {
 public:
  explicit ZanPeekTabArming(TabStripModel* model);
  ZanPeekTabArming(const ZanPeekTabArming&) = delete;
  ZanPeekTabArming& operator=(const ZanPeekTabArming&) = delete;
  ~ZanPeekTabArming() override;

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_ENTRY_POINTS_H_
