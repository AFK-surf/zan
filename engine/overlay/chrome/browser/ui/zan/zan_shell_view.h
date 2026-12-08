#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/process/kill.h"
#include "content/public/browser/keyboard_event_processing_result.h"
#include "third_party/blink/public/mojom/page/draggable_region.mojom-forward.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/controls/webview/webview.h"

class BrowserWindowInterface;

namespace gfx {
class Point;
}

namespace input {
struct NativeWebKeyboardEvent;
}

namespace tabs {
class VerticalTabStripStateController;
}

namespace views {
class NativeViewHost;
class ResizeAreaDelegate;
}

namespace zan {

class ZanInvarSidebar;
class ZanOverlayWidget;
class ZanPeekWidget;

// Sidebar WebView. Also owns the window-scoped native surfaces (floating
// Cmd+K overlay and Peek) so their lifetime is bounded by this browser
// window's vertical tab strip region.
class ZanShellView : public views::WebView {
  METADATA_HEADER(ZanShellView, views::WebView)

 public:
  ZanShellView(BrowserWindowInterface* browser,
               tabs::VerticalTabStripStateController* state_controller,
               views::ResizeAreaDelegate* resize_delegate = nullptr);
  ZanShellView(const ZanShellView&) = delete;
  ZanShellView& operator=(const ZanShellView&) = delete;
  ~ZanShellView() override;

  // Stable, process-unique ID of this browser window's shell ("zan-win-N"),
  // returned by connect() as `windowId` and stamped on overlay requests as
  // `targetWindowId` so overlay commands route to exactly this window.
  const std::string& window_id() const { return window_id_; }

  // Public entry for host-side triggers outside the sidebar page (e.g. the
  // base engine's page-focus Cmd+K / Cmd+L / Cmd+T accelerators): opens this
  // window's floating Cmd+K overlay. `intent`: "command" | "navigate" |
  // "newTab"; `scope`: "all" | "tabs". Returns false if it cannot be shown.
  bool ShowCommandOverlay(const std::string& intent,
                          const std::string& scope,
                          const std::string& initial_query = std::string());
  void NotifyOverlaySnapshotUpdated();

  void SetToolbarHeightInset(int toolbar_height);
  void SetCaptionWidthInset(int caption_width);
  bool ResizeSidebarToWidth(int width);
  int reserved_top_caption_height() const {
    return leading_caption_inset_ > 0 ? top_caption_inset_ : 0;
  }

  // Returns true if `point_in_shell_view` (in this view's DIP coordinates)
  // falls inside an `app-region: drag` region reported by the sidebar surface.
  bool IsPointInDraggableRegion(const gfx::Point& point_in_shell_view) const;
  void SetDraggableRegion(SkRegion region);

  // views::View:
  void Layout(PassKey) override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void OnThemeChanged() override;

  // content::WebContentsDelegate:
  void DraggableRegionsChanged(
      const std::vector<blink::mojom::DraggableRegionPtr>& regions,
      content::WebContents* contents) override;
  content::KeyboardEventProcessingResult PreHandleKeyboardEvent(
      content::WebContents* source,
      const input::NativeWebKeyboardEvent& event) override;

 protected:
  // content::WebContentsObserver:
  void PrimaryPageChanged(content::Page& page) override;
  void RenderFrameDeleted(content::RenderFrameHost* render_frame_host) override;
  void PrimaryMainFrameRenderProcessGone(
      base::TerminationStatus status) override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;

 private:
  void SyncInsetsToTag();
  bool HandleBrowserShortcut(const std::string& action);

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  raw_ptr<views::ResizeAreaDelegate> resize_delegate_ = nullptr;
  int top_caption_inset_ = 0;
  int leading_caption_inset_ = 0;
  const std::string window_id_;
  uint64_t shortcut_token_ = 0;
  SkRegion draggable_region_;

  // `overlay_` holds a raw pointer to `peek_`, so it is declared (and thus
  // destroyed) after it. `invar_sidebar_` borrows `invar_host_` (a child View),
  // so it is torn down before `~View()` deletes children.
  std::unique_ptr<ZanPeekWidget> peek_;
  std::unique_ptr<ZanOverlayWidget> overlay_;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  std::unique_ptr<ZanInvarSidebar> invar_sidebar_;
  bool needs_fallback_toolbar_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
