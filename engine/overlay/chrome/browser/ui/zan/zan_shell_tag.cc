#include "chrome/browser/ui/zan/zan_shell_tag.h"

namespace zan {

WEB_CONTENTS_USER_DATA_KEY_IMPL(ZanShellWebContentsTag);

ZanShellWebContentsTag::ZanShellWebContentsTag(
    content::WebContents* contents,
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller)
    : content::WebContentsUserData<ZanShellWebContentsTag>(*contents),
      browser_(browser),
      state_controller_(state_controller) {}

ZanShellWebContentsTag::~ZanShellWebContentsTag() = default;

void ZanShellWebContentsTag::SetCaptionInsets(int top, int leading) {
  top_caption_inset_ = top;
  leading_caption_inset_ = leading;
}

}  // namespace zan
