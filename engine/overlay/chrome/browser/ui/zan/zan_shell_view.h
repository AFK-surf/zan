#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/controls/webview/webview.h"

class BrowserWindowInterface;

namespace tabs {
class VerticalTabStripStateController;
}

namespace zan {

class ZanOverlayWidget;
class ZanPeekWidget;

// Sidebar WebView. Also owns the window-scoped native surfaces (floating
// Cmd+K overlay and Peek) so their lifetime is bounded by this browser
// window's vertical tab strip region.
class ZanShellView : public views::WebView {
  METADATA_HEADER(ZanShellView, views::WebView)

 public:
  ZanShellView(BrowserWindowInterface* browser,
               tabs::VerticalTabStripStateController* state_controller);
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

  void SetToolbarHeightInset(int toolbar_height);
  void SetCaptionWidthInset(int caption_width);
  int reserved_top_caption_height() const {
    return leading_caption_inset_ > 0 ? top_caption_inset_ : 0;
  }

 private:
  void SyncInsetsToTag();

  raw_ptr<BrowserWindowInterface> browser_;
  int top_caption_inset_ = 0;
  int leading_caption_inset_ = 0;
  const std::string window_id_;

  // `overlay_` holds a raw pointer to `peek_`, so it is declared (and thus
  // destroyed) after it.
  std::unique_ptr<ZanPeekWidget> peek_;
  std::unique_ptr<ZanOverlayWidget> overlay_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
