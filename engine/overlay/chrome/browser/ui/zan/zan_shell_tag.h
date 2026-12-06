#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_TAG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_TAG_H_

#include "base/memory/raw_ptr.h"
#include "content/public/browser/web_contents_user_data.h"

class Browser;

namespace tabs {
class VerticalTabStripStateController;
}

namespace zan {

// Marks a WebContents as host-owned sidebar UI so normal browser tabs cannot
// bind privileged window-control handlers even if they navigate to the same URL.
class ZanShellWebContentsTag
    : public content::WebContentsUserData<ZanShellWebContentsTag> {
 public:
  ~ZanShellWebContentsTag() override;

  Browser* browser() const { return browser_; }
  tabs::VerticalTabStripStateController* state_controller() const {
    return state_controller_;
  }

  void SetCaptionInsets(int top, int leading);
  int top_caption_inset() const { return top_caption_inset_; }
  int leading_caption_inset() const { return leading_caption_inset_; }

 private:
  friend class content::WebContentsUserData<ZanShellWebContentsTag>;

  ZanShellWebContentsTag(
      content::WebContents* contents,
      Browser* browser,
      tabs::VerticalTabStripStateController* state_controller);

  raw_ptr<Browser> browser_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  int top_caption_inset_ = 0;
  int leading_caption_inset_ = 0;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_TAG_H_
