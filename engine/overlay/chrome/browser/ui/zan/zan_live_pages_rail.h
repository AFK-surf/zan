#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_RAIL_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_RAIL_H_

#include <cstdint>
#include <optional>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "ui/gfx/geometry/rect.h"

class BrowserWindowInterface;
class TabStripModel;
namespace views {
class View;
}

namespace zan {

class ZanInvarSidebar;
class ZanOverlayWidget;

struct LivePagesRailLayoutResult {
  raw_ptr<views::View> view = nullptr;
  gfx::Rect bounds;
  bool visible = false;
  int reserve_left = 0;
  int reserve_right = 0;
};

// Installs the Live Pages rail view on regular non-member TYPE_NORMAL windows.
void InstallLivePagesRail(views::View* container,
                          BrowserWindowInterface* browser);

// Pure O(1) const query (no side-effects, no GetViewByID tree scan).
int LivePagesRailReservedWidth(const views::View* container,
                               bool vertical,
                               bool fullscreen);

// Computes rail bounds opposite `sidebar_on_right` and mounts/unmounts GPU.
LivePagesRailLayoutResult PrepareLivePagesRailLayout(
    views::View* container,
    bool vertical,
    bool fullscreen,
    const gfx::Rect& visual_area,
    bool sidebar_on_right);

// Right-edge inset in DIP for floating Boosts when the right rail is active.
int LivePagesRightRailInsetDip(const BrowserWindowInterface* browser);

// Called from ZanInvarSidebar when theme/snapshot changes.
void UpdateLivePagesRail(BrowserWindowInterface* host_browser,
                         base::WeakPtr<ZanInvarSidebar> sidebar,
                         ZanOverlayWidget* overlay_widget,
                         const base::DictValue& snapshot);

// Appends Live Pages host caps and state to the main sidebar snapshot.
void AppendLivePagesSidebarSnapshot(BrowserWindowInterface* host_browser,
                                    BrowserWindowInterface* active_browser,
                                    uint32_t ui_caps,
                                    base::DictValue& caps,
                                    base::DictValue& snap);

// Handles companion guards and Live Pages RPC commands from sidebar/overlay.
bool HandleLivePageSidebarInvoke(
    const std::string& method,
    base::DictValue* mutable_params,
    BrowserWindowInterface* active_browser,
    TabStripModel* model,
    uint32_t ui_caps,
    base::OnceCallback<void(bool, const base::Value&)> reply);

// Routes sidebar or rail-owned overlay popup RPCs to ZanOverlayWidget.
base::Value HandleSidebarOrLivePagesRailPopup(
    ZanOverlayWidget* overlay,
    const std::string& method,
    const base::DictValue& params,
    PopupCaller caller,
    const PopupOrigin& sidebar_origin,
    const gfx::Rect& sidebar_work_area,
    const gfx::Point& sidebar_origin_in_screen);

// Native popup pointer/focus/close callbacks for rail-owned popups.
bool IsLivePagesRailPopupOriginCurrent(const PopupOrigin& origin);
std::optional<bool> LivePagesRailPointerStarted(const PopupOrigin& origin,
                                                bool keyboard);
void FinishLivePagesRailPopupPointer(const PopupOrigin& origin,
                                     bool restore_previous);
void PrepareLivePagesRailPopupEscapeFocus(const PopupOrigin& origin);
void NotifyLivePagesRailPopupClosed(ZanOverlayWidget* overlay,
                                    const PopupOrigin& origin,
                                    uint64_t revision,
                                    base::DictValue& event,
                                    PopupFocusReturn focus);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_RAIL_H_
