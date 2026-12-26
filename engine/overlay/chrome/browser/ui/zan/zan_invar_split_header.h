#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SPLIT_HEADER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SPLIT_HEADER_H_

#include "chrome/browser/ui/zan/zan_pane_drag_policy.h"
#include "base/memory/weak_ptr.h"

class BrowserWindowInterface;
namespace content { class WebContents; }
namespace gfx { class RoundedCornersF; }
namespace views { class View; }

namespace zan {
class ZanInvarSidebar;

void InstallSplitHeader(views::View* container, BrowserWindowInterface* browser);
bool UpdateSplitHeaderState(views::View* container, content::WebContents* wc,
                            bool is_in_split, bool is_active);
int SplitHeaderHeight(const views::View* container);
views::View* SplitHeaderView(const views::View* container);
void SetSplitHeaderRoundedCorners(views::View* container, const gfx::RoundedCornersF& top_radii);
float SplitHeaderCornerRadiusDip(const views::View* container);
void UpdateSplitHeadersForBrowser(BrowserWindowInterface* browser,
                                  base::WeakPtr<ZanInvarSidebar> sidebar,
                                  bool dark_mode, bool is_private);
// The sidebar's answer to a pane carried over it.
void AnswerPaneDrag(BrowserWindowInterface* browser, pane_drag::Answer answer);
}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SPLIT_HEADER_H_
