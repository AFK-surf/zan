#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_WIDGET_H_

#include <cstdint>
#include <memory>
#include <string>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_peek_rail_lease.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/widget/widget_observer.h"

namespace views {
class NativeViewHost;
class Widget;
}  // namespace views

namespace zan {

class ZanInvarLoader;

// Peek's header as drawn by Pion + Invar (`kind = "peek_rail"`): a
// click-through, non-activating popup over the Peek widget that only shows
// them. Each attach holds the surface on a lease (PeekRailLease), its token
// handed to the library as the surface's host context, so that every write is
// the lease's and Invar's "gone" ends it. Its first frame is known by Invar's
// receipt of a frame presented, asked once its layout is pushed: only then
// may the buttons beneath turn transparent.
class ZanPeekRailWidget : public views::WidgetObserver {
 public:
  // Whether the loaded shell library draws "peek_rail" surfaces and tells
  // their frames presented.
  static bool IsAvailable();

  // `lost` runs, posted (never in the call that found it), once the surface
  // stops being the rail's while it is shown: the library closed it or its
  // popup went. `drawn` requests a sync after presentation and when a
  // remote frame is withdrawn for replay (always on a posted task).
  ZanPeekRailWidget(views::Widget* parent,
                    base::OnceClosure lost,
                    base::RepeatingClosure drawn);
  ZanPeekRailWidget(const ZanPeekRailWidget&) = delete;
  ZanPeekRailWidget& operator=(const ZanPeekRailWidget&) = delete;
  ~ZanPeekRailWidget() override;

  // Attaches the surface on a new lease; false when it cannot (no library,
  // no token left, no surface, not mounted): the buttons stay stock.
  bool Attach();
  // Whether the surface is still the rail's and mounted where it put it.
  bool drawing() const;
  bool remote() const;
  bool remote_presented() const;
  // Restores a hidden popup without activation, even at unchanged bounds.
  void SetBoundsInScreen(const gfx::Rect& bounds);
  void SetOpacity(float opacity);
  // Hides the popup immediately (on Windows, SetOpacity only fades Aura's
  // layer, leaving the native child HWND visible until teardown).
  void Hide();
  // `state` is the `peekRail` object of the surface's wire JSON (the lease is
  // added here); `shown`: it lays out a button (a frame of it is worth a
  // receipt).
  void Push(base::DictValue state, bool shown);
  // Ends the lease now (Peek hiding). The popup goes with the rail.
  void EndLease();

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;

 private:
  static void OnInvoke(void* host_ctx,
                       uint64_t req_id,
                       const char* method,
                       uint32_t method_len,
                       const char* params_json,
                       uint32_t params_len);
  static void OnPresented(int32_t surface_id, uint64_t ticket);
  void CheckPresented(uint64_t ticket);
  void Cancel();
  void PostLost();
  void RunLost();
  // The view the loader names for the surface's id now.
  void* ViewOfId() const;
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
#endif

  raw_ptr<views::Widget> parent_;
  base::OnceClosure lost_;
  base::RepeatingClosure drawn_;
  bool watching_ = false;
  bool observing_parent_ = false;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::NativeViewHost> host_ = nullptr;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  int32_t surface_id_ = -1;
  PeekRailLease lease_;
  std::string last_payload_;
  base::WeakPtrFactory<ZanPeekRailWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_WIDGET_H_
