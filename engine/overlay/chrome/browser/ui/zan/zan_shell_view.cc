#include "chrome/browser/ui/zan/zan_shell_view.h"

#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_shell_tag.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/views/controls/webview/web_contents_set_background_color.h"
#include "url/gurl.h"

namespace zan {

ZanShellView::ZanShellView(
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller)
    : views::WebView(browser->GetProfile()) {
  SetID(kZanShellViewId);
  SetBackground(nullptr);
  SetAcceleratorHandling(views::WebContentsAcceleratorHandling::kEnabled);

  peek_ = std::make_unique<ZanPeekWidget>(this, browser);
  overlay_ = std::make_unique<ZanOverlayWidget>(this, browser, state_controller,
                                                peek_.get());

  content::WebContents* wc = GetWebContents(GURL(kZanShellUrl));
  if (wc) {
    ZanShellWebContentsTag::CreateForWebContents(
        wc, browser, state_controller, ZanShellSurface::kSidebar,
        overlay_.get(), peek_.get());
    views::WebContentsSetBackgroundColor::CreateForWebContentsWithColor(
        wc, SK_ColorTRANSPARENT);
    LoadInitialURL(GURL(kZanShellUrl));
  }
}

ZanShellView::~ZanShellView() {
  // The sidebar WebContents (and its tag) is destroyed by views::WebView after
  // this body; drop its pointers to the surfaces destroyed first.
  if (content::WebContents* wc = web_contents()) {
    if (auto* tag = ZanShellWebContentsTag::FromWebContents(wc)) {
      tag->ClearNativeSurfaces();
    }
  }
  overlay_.reset();
  peek_.reset();
}

void ZanShellView::SetToolbarHeightInset(int toolbar_height) {
  top_caption_inset_ = toolbar_height;
  SyncInsetsToTag();
}

void ZanShellView::SetCaptionWidthInset(int caption_width) {
  leading_caption_inset_ = caption_width;
  SyncInsetsToTag();
}

void ZanShellView::SyncInsetsToTag() {
  if (content::WebContents* wc = web_contents()) {
    if (auto* tag = ZanShellWebContentsTag::FromWebContents(wc)) {
      tag->SetCaptionInsets(top_caption_inset_, leading_caption_inset_);
    }
  }
}

BEGIN_METADATA(ZanShellView)
END_METADATA

}  // namespace zan
