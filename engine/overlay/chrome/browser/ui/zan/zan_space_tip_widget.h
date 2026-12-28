#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TIP_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TIP_WIDGET_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_space_tip_policy.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/widget/widget_observer.h"

namespace views {
class NativeViewHost;
class Widget;
}  // namespace views

namespace zan {

class ZanInvarLoader;

// Lightweight, lazy-created, non-activating, click-through floating popup
// window for the Space switcher tooltip (`kind = "space_tip"`). Hosting the
// tooltip in its own translucent `TYPE_POPUP` lets macOS (`NSGlassEffectView`)
// and Windows 11 (`HostBackdropBrush` Acrylic) blur both the sidebar rows and
// OS vibrancy behind the capsule via `set_window_backdrop_rect`, while staying
// hidden and parked (zero GPU/compositor cost) whenever no Space icon is
// hovered.
class ZanSpaceTipWidget : public views::WidgetObserver {
 public:
  // Whether the loaded shell library draws `kind = "space_tip"` surfaces.
  static bool IsAvailable();

  // Reclaims the oldest hidden Space tooltip surface when a primary surface
  // hits Invar's 32-surface cap.
  static bool ReclaimOneHidden();

  ZanSpaceTipWidget();
  ZanSpaceTipWidget(const ZanSpaceTipWidget&) = delete;
  ZanSpaceTipWidget& operator=(const ZanSpaceTipWidget&) = delete;
  ~ZanSpaceTipWidget() override;

  bool Show(views::Widget* anchor_widget,
            const gfx::Rect& anchor_screen,
            const gfx::Rect& work_area_screen,
            const std::string& name,
            const std::string& profile,
            const std::vector<std::string>& caps,
            bool dark,
            int max_card_w,
            bool prefer_top,
            const std::string& tip_key);

  void Hide();
  void Destroy();

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;

 private:
  void RegisterInstance();
  void UnregisterInstance();
  void DetachInvarSurface();
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
#endif
  bool PushSnapshotJson(const std::string& json);

  raw_ptr<views::Widget> anchor_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
  bool visible_ = false;
  gfx::Rect last_bounds_;
  std::string last_snapshot_json_;
  base::WeakPtrFactory<ZanSpaceTipWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TIP_WIDGET_H_
