#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRAG_CARD_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRAG_CARD_WIDGET_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget_observer.h"

namespace views {
class NativeViewHost;
class Widget;
}  // namespace views

namespace zan {

class ZanInvarLoader;

// The card a sidebar tab becomes once it is dragged out over the page (Arc,
// `kind = "drag_card"`, drawn by Pion + Invar): a card-sized click-through,
// non-activating popup that follows the pointer, inside the window and out
// past it. Its surface is held for one drag only: attached on the drag's
// first move out of the sidebar, detached (its id back to Invar) as the drag
// ends. Every write checks the id still names the view it mounted.
class ZanDragCardWidget : public views::WidgetObserver {
 public:
  // Whether the loaded shell library draws "drag_card" surfaces (an older one
  // would build its sidebar for the unknown kind): if not, no card.
  static bool IsAvailable();

  explicit ZanDragCardWidget(views::Widget* parent);
  ZanDragCardWidget(const ZanDragCardWidget&) = delete;
  ZanDragCardWidget& operator=(const ZanDragCardWidget&) = delete;
  ~ZanDragCardWidget() override;

  // Pre-creates the popup widget and attaches the "drag_card" surface while
  // keeping the popup hidden so the first handover out of the sidebar has zero
  // attach latency.
  bool Prewarm();

  // Shows `card` (the `dragCard` object of the surface's wire JSON) centred on
  // `cursor` (screen DIP), attaching the surface first if it has none. False
  // when it cannot (no library, no id left, not mounted): no card is drawn.
  bool Show(const gfx::Point& cursor,
            const base::DictValue& card,
            const DragThumbnail& thumbnail = {});
  // True only once the popup is visible and the drag_card surface has actually
  // presented a frame (used by the sidebar ghost handover to avoid blank frames).
  bool IsPresented() const;
  // Exclude the card itself from native window hit testing.
  gfx::NativeWindow GetNativeWindow() const;
  // The drag is over: the popup hides (unless it is itself going) and the
  // surface is detached.
  void End(bool popup_going = false);

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;

 private:
  bool Attach();
  void* ViewOfId() const;
  bool Owns() const;
  void OnRemotePresented();
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
#endif

  raw_ptr<views::Widget> parent_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  raw_ptr<views::NativeViewHost> host_ = nullptr;
  int32_t surface_id_ = -1;
  uintptr_t view_ = 0;
  bool watching_ = false;
  bool presented_ = false;
  std::optional<base::DictValue> last_card_;
  DragThumbnail last_thumbnail_;
  base::WeakPtrFactory<ZanDragCardWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRAG_CARD_WIDGET_H_
