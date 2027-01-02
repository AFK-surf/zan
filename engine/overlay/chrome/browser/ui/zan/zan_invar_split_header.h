#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SPLIT_HEADER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SPLIT_HEADER_H_

#include "chrome/browser/ui/zan/zan_pane_drag_policy.h"
#include "base/functional/callback_forward.h"
#include "base/memory/weak_ptr.h"
#include "third_party/skia/include/core/SkColor.h"

#include <memory>
#include <string>

class BrowserWindowInterface;
namespace content { class WebContents; }
namespace gfx { class Rect; class RoundedCornersF; }
namespace views { class View; }

namespace zan {
class ZanInvarSidebar;
enum class SplitHeaderIntent;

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

// Whether CreatePeekHeader's can be drawn: a page would have no buttons in Peek
// without it (no GPU host for the UI, say).
bool CanDrawPeekHeader();
// The same header on top of the Peek card (and, while a page goes between Peek
// and Split View, on the pictures of both panes). `takes` sees every button
// first: true and nothing more is done, else the header does it to its page.
std::unique_ptr<views::View> CreatePeekHeader(
    BrowserWindowInterface* browser,
    base::RepeatingCallback<bool(SplitHeaderIntent)> takes);
struct PeekHeaderLook {
  bool peek = true;  // else drawn just as the page's pane has it
  bool active = true;
  bool can_split = true;
};
// `header` made by CreatePeekHeader. Its height: 0 where it cannot be drawn.
int UpdatePeekHeader(views::View* header, content::WebContents* wc,
                     const PeekHeaderLook& look);
void SetPeekHeaderCorners(views::View* header, float radius);
// While its card changes width: the one it will have as what is drawn now shows
// (0: its own). What is on screen till then is cut to the card.
void SetPeekHeaderDrawnWidth(views::View* header, int width);
int PeekHeaderWidthOnScreen(const views::View* header);
// Not at rest its card is moving, by a transform or a layer's opacity.
void SetPeekHeaderAtRest(views::View* header, bool at_rest);
// Aside a view lies in its place: one drawn above every view stays out of it.
void SetPeekHeaderAside(views::View* header, bool aside);
// Whether it is drawn in the views' own layers, so a view may lie over it.
bool PeekHeaderTakesViews(const views::View* header);
bool PeekHeaderPresented(const views::View* header);
// Its page's color is not known yet, and may be in a moment.
bool PeekHeaderAwaitsColor(const views::View* header);
// Runs `settled` once it is, or was waited for long enough.
void OnPeekHeaderColorSettled(views::View* header, base::OnceClosure settled);
// Not presented, but its page's color is known: worth waiting for.
bool PeekHeaderPresentsSoon(const views::View* header);
SkColor PeekHeaderGround(const views::View* header);

struct LivePageHeaderLook {
  std::string title;
  bool dark = false;
  bool rail_on_right = true;
  bool can_split = true;
  std::string pin_disabled_reason;
  bool can_reload = true;
  bool can_open_as_tab = true;
  bool can_close = true;
  float corner_radius = 12.0f;
};
std::unique_ptr<views::View> CreateLivePageHeader(
    BrowserWindowInterface* browser,
    base::RepeatingCallback<bool(SplitHeaderIntent)> takes);
int UpdateLivePageHeader(views::View* header, const LivePageHeaderLook& look);
void ReleaseLivePageHeader(views::View* header);

// Where `wc`'s pane of the Split View is, header included; empty when none.
gfx::Rect SplitPaneBoundsInScreen(BrowserWindowInterface* browser,
                                  const content::WebContents* wc);
bool SplitPaneHeaderPresented(BrowserWindowInterface* browser,
                              const content::WebContents* wc);
}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SPLIT_HEADER_H_
