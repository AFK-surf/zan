#include "chrome/browser/ui/zan/zan_shell_tag.h"

#include <utility>

namespace zan {

WEB_CONTENTS_USER_DATA_KEY_IMPL(ZanShellWebContentsTag);

ZanShellWebContentsTag::ZanShellWebContentsTag(
    content::WebContents* contents,
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller,
    ZanShellSurface surface,
    ZanOverlayWidget* overlay,
    ZanPeekWidget* peek,
    std::string window_id,
    ZanShellView* shell_view)
    : content::WebContentsUserData<ZanShellWebContentsTag>(*contents),
      browser_(browser),
      state_controller_(state_controller),
      surface_(surface),
      window_id_(std::move(window_id)),
      overlay_(overlay),
      peek_(peek),
      shell_view_(shell_view) {}

ZanShellWebContentsTag::~ZanShellWebContentsTag() = default;

void ZanShellWebContentsTag::ClearNativeSurfaces() {
  overlay_ = nullptr;
  peek_ = nullptr;
  shell_view_ = nullptr;
}

void ZanShellWebContentsTag::SetCaptionInsets(int top, int leading) {
  top_caption_inset_ = top;
  leading_caption_inset_ = leading;
}

}  // namespace zan
