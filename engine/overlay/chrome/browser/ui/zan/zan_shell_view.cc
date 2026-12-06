#include "chrome/browser/ui/zan/zan_shell_view.h"

#include <cstdint>

#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"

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

namespace {

std::string NextWindowId() {
  // UI-thread only (views are created on the UI thread).
  static uint64_t next_id = 0;
  return base::StrCat({"zan-win-", base::NumberToString(++next_id)});
}

}  // namespace

ZanShellView::ZanShellView(
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller)
    : views::WebView(browser->GetProfile()), window_id_(NextWindowId()) {
  SetID(kZanShellViewId);
  SetBackground(nullptr);
  SetAcceleratorHandling(views::WebContentsAcceleratorHandling::kEnabled);

  peek_ = std::make_unique<ZanPeekWidget>(this, browser);
  overlay_ = std::make_unique<ZanOverlayWidget>(this, browser, state_controller,
                                                peek_.get(), window_id_);

  content::WebContents* wc = GetWebContents(GURL(kZanShellUrl));
  if (wc) {
    ZanShellWebContentsTag::CreateForWebContents(
        wc, browser, state_controller, ZanShellSurface::kSidebar,
        overlay_.get(), peek_.get(), window_id_);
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

bool ZanShellView::ShowCommandOverlay(const std::string& intent,
                                      const std::string& scope,
                                      const std::string& initial_query) {
  return overlay_ && overlay_->ShowFromHost(intent, scope, initial_query);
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
