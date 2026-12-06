#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_

#include <memory>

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

  void SetToolbarHeightInset(int toolbar_height);
  void SetCaptionWidthInset(int caption_width);
  int reserved_top_caption_height() const {
    return leading_caption_inset_ > 0 ? top_caption_inset_ : 0;
  }

 private:
  void SyncInsetsToTag();

  int top_caption_inset_ = 0;
  int leading_caption_inset_ = 0;

  // `overlay_` holds a raw pointer to `peek_`, so it is declared (and thus
  // destroyed) after it.
  std::unique_ptr<ZanPeekWidget> peek_;
  std::unique_ptr<ZanOverlayWidget> overlay_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
