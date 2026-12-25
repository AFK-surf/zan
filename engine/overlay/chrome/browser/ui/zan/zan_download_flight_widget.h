#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_FLIGHT_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_FLIGHT_WIDGET_H_

#include <cstdint>
#include <memory>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_download_flight_policy.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/widget/widget_observer.h"

namespace views {
class NativeViewHost;
class Widget;
}  // namespace views

namespace zan {

class ZanInvarLoader;

// The badge a started download throws from its click into the sidebar's
// Library button (`kind = "download_flight"`, drawn and moved by Pion + Invar):
// a click-through, non-activating popup over the path's box alone. Popup and
// surface live for one flight and hold nothing between two. Given `on_click` it
// is instead the button that badge lands in while the sidebar is away: the same
// surface, drawn as a tile, its popup taking the pointer and never the focus.
class ZanDownloadFlightWidget : public views::WidgetObserver {
 public:
  // Whether the loaded shell library draws "download_flight" surfaces, and
  // settles a held download where the badge lands.
  static bool IsAvailable();

  explicit ZanDownloadFlightWidget(views::Widget* parent,
                                   base::RepeatingClosure on_click = {});
  ZanDownloadFlightWidget(const ZanDownloadFlightWidget&) = delete;
  ZanDownloadFlightWidget& operator=(const ZanDownloadFlightWidget&) = delete;
  ~ZanDownloadFlightWidget() override;

  views::Widget* parent() const { return parent_; }

  // Flies one badge along `plan` in the 0xRRGGBBAA colors. A start while one is
  // still in the air shares it. False when nothing can be drawn.
  bool Fly(const DownloadFlightPlan& plan, uint32_t fill, uint32_t ink);
  // Slides the tile out in the popup at `bounds` (screen DIP); one already out
  // stays that much longer.
  bool Dock(const gfx::Rect& bounds, bool at_right, uint32_t fill, uint32_t ink);
  bool IsOnDockTile(const gfx::Point& point) const;
  void OnDockHover(bool inside);
  void OnDockClick();
  void End();

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;

 private:
  struct DockLook {
    bool out = false;
    bool hover = false;
    bool at_right = false;
    uint32_t fill = 0;
    uint32_t ink = 0;
  };

  bool Attach(const gfx::Rect& bounds);
  void Present();
  void DetachSurface();
  void Push(const char* key, base::DictValue value);
  void PushDock();
  void RetractDock();
  void After(int64_t ms, void (ZanDownloadFlightWidget::*then)());
  void RunClick();
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
#endif

  raw_ptr<views::Widget> parent_;
  base::RepeatingClosure on_click_;
  DockLook dock_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::NativeViewHost> host_ = nullptr;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  int32_t surface_id_ = -1;
  uintptr_t view_ = 0;
  base::TimeTicks started_;
  base::OneShotTimer end_timer_;
  base::WeakPtrFactory<ZanDownloadFlightWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_FLIGHT_WIDGET_H_
