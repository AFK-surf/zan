#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_

#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/controls/webview/webview.h"

class BrowserWindowInterface;

namespace tabs {
class VerticalTabStripStateController;
}

namespace zan {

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
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
