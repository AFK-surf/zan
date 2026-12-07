#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_TAG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_TAG_H_

#include <string>

#include "base/memory/raw_ptr.h"
#include "content/public/browser/web_contents_user_data.h"

class BrowserWindowInterface;

namespace tabs {
class VerticalTabStripStateController;
}

namespace zan {

class ZanOverlayWidget;
class ZanPeekWidget;
class ZanShellView;

// Which host-owned Zan surface a tagged WebContents renders.
enum class ZanShellSurface {
  // The sidebar WebView embedded in the vertical tab strip region.
  kSidebar,
  // The window-level floating Cmd+K WebView (`?surface=overlay`).
  kOverlay,
};

// Marks a WebContents as host-owned shell UI so normal browser tabs cannot
// bind privileged window-control handlers even if they navigate to the same URL.
//
// `overlay` / `peek` point at the window-scoped native surfaces owned by the
// sidebar `ZanShellView`. They are cleared by `ClearNativeSurfaces()` before
// the owner destroys them, and every tagged WebContents is owned (directly or
// through those surfaces) by that same `ZanShellView`, so the pointers never
// outlive their targets.
class ZanShellWebContentsTag
    : public content::WebContentsUserData<ZanShellWebContentsTag> {
 public:
  ~ZanShellWebContentsTag() override;

  BrowserWindowInterface* browser() const { return browser_; }
  tabs::VerticalTabStripStateController* state_controller() const {
    return state_controller_;
  }
  ZanShellSurface surface() const { return surface_; }
  // Host-authoritative, per-browser-window ID shared by the sidebar and the
  // overlay surface of the same window (see ZanShellView::window_id()).
  const std::string& window_id() const { return window_id_; }
  ZanOverlayWidget* overlay() const { return overlay_; }
  ZanPeekWidget* peek() const { return peek_; }
  ZanShellView* shell_view() const { return shell_view_; }
  void ClearNativeSurfaces();

  void SetCaptionInsets(int top, int leading);
  int top_caption_inset() const { return top_caption_inset_; }
  int leading_caption_inset() const { return leading_caption_inset_; }

 private:
  friend class content::WebContentsUserData<ZanShellWebContentsTag>;

  ZanShellWebContentsTag(
      content::WebContents* contents,
      BrowserWindowInterface* browser,
      tabs::VerticalTabStripStateController* state_controller,
      ZanShellSurface surface = ZanShellSurface::kSidebar,
      ZanOverlayWidget* overlay = nullptr,
      ZanPeekWidget* peek = nullptr,
      std::string window_id = std::string(),
      ZanShellView* shell_view = nullptr);

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  ZanShellSurface surface_;
  std::string window_id_;
  raw_ptr<ZanOverlayWidget> overlay_;
  raw_ptr<ZanPeekWidget> peek_;
  raw_ptr<ZanShellView> shell_view_;
  int top_caption_inset_ = 0;
  int leading_caption_inset_ = 0;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_TAG_H_
