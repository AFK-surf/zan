#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_WIDGET_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_WIN)
#include "base/callback_list.h"
#endif
#include "content/public/browser/web_contents_observer.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

namespace ui {
class MenuModel;
class SimpleMenuModel;
}  // namespace ui

namespace views {
class NativeViewHost;
}  // namespace views

namespace zan {

class ZanInvarLoader;
enum class PageMenuKey;

// The web page's context menu drawn by Pion + Invar (`kind = "context_menu"`;
// page_menu.pion holds the host contract): one translucent TYPE_MENU window per
// open level, in screen coordinates within the work area, each with an Invar
// surface; the chosen item runs through `MenuModel::ActivatedAt`. Its windows
// never take activation (thread hooks give it keys, eat outside presses).
// Owned by the toolkit delegate, so it never outlives the model.
class ZanContextMenuWidget : public views::WidgetObserver,
                             public content::WebContentsObserver {
 public:
  explicit ZanContextMenuWidget(ui::SimpleMenuModel* model);
  ZanContextMenuWidget(const ZanContextMenuWidget&) = delete;
  ZanContextMenuWidget& operator=(const ZanContextMenuWidget&) = delete;
  ~ZanContextMenuWidget() override;

  // Opens the first level at `screen_point` over `parent` (the browser window,
  // or Peek for a page inside Peek). False when no Invar surface could be
  // attached; the model is untouched then and the native menu can run.
  bool Show(views::Widget* parent,
            const gfx::Point& screen_point,
            content::WebContents* source);
  bool IsOpen() const;
  void Cancel();
  // The model changed (RebuildMenu / UpdateMenuItem): push the rows again.
  void Rebuild();
  gfx::Rect GetRootBoundsInScreen() const;
  // Input the hooks route here (Windows).
  bool PointerOutside() const;
  void HandleKey(PageMenuKey key, int event_flags);

  // Immediately destroys the single warm-hidden Level 0 menu slot if present,
  // freeing its Invar surface under surface-pool pressure.
  static bool ReclaimOneWarmMenu();

  // views::WidgetObserver:
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnWidgetDestroying(views::Widget* widget) override;

  // content::WebContentsObserver:
  void DidStartNavigation(content::NavigationHandle* handle) override;
  void OnVisibilityChanged(content::Visibility visibility) override;
  void WebContentsDestroyed() override;

 private:
  struct Node;
  struct Level;
  class WarmMenuPool;
  struct Target {  // The item a close runs, and the event flags.
    base::WeakPtr<ui::MenuModel> model;
    size_t index = 0;
    int command_id = 0;
    int event_flags = 0;
  };

  static void OnInvokeThunk(void* host_ctx,
                            uint64_t req_id,
                            const char* method,
                            uint32_t method_len,
                            const char* params_json,
                            uint32_t params_len);
  static void DestroyLevel(std::unique_ptr<Level> level,
                           views::WidgetObserver* observer = nullptr);
  static void HideLevelForRetire(Level& level);
  static void PushEmptySnapshot(ZanInvarLoader* loader, int32_t surface_id);

  void HandleInvoke(const std::string& method, const std::string& params_json);
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
#endif
  std::unique_ptr<Node> BuildNode(ui::MenuModel* model,
                                  base::ListValue* out,
                                  size_t depth);
  void BuildSnapshotItems();
  const Node* NodeAtLevel(size_t level) const;
  gfx::Rect EstimateInitialRootBounds() const;
  gfx::Rect EstimateLevelBounds(size_t level,
                                double* width_out,
                                double* height_out) const;
  std::unique_ptr<Level> CreateLevel(size_t level,
                                     const gfx::Rect& initial_bounds);
  void SyncOpenLevels();
  void RetireLevelsFrom(size_t level);
  void CloseModelsFrom(size_t level);
  bool PlaceLevel(size_t level);
  bool PlaceFrom(size_t level);  // Places levels from `level`, pushes all.
  bool TryPresentNow(size_t level, bool no_dwm_flush = false);
  void PushAll();
  void Push(size_t level);
  void KickAll();
  void StartWatchingInput();
  void StopWatchingInput();
  bool AnyLevelActive() const;
  void CheckActivation();
  void Close(std::optional<std::vector<int>> activate_path,
             int event_flags,
             bool teardown_now);
  void FinishClose(std::vector<base::WeakPtr<ui::MenuModel>> open_models,
                   Target target);
  void DestroyRetiredLevels();

  const raw_ptr<ui::SimpleMenuModel> model_;
  raw_ptr<views::Widget> parent_ = nullptr;
  gfx::Point anchor_;
  std::unique_ptr<Node> root_;
  base::ListValue items_;
  std::vector<int> path_;
  int epoch_ = 0;
  bool shown_ = false;
  bool open_ = false;
  bool in_present_now_ = false;
  bool needs_present_after_measure_ = false;
  std::optional<size_t> pending_place_level_;
  // Models MenuWillShow() ran on, root first, until their MenuWillClose().
  std::vector<base::WeakPtr<ui::MenuModel>> shown_models_;
  std::optional<bool> dark_mode_;
  std::vector<std::unique_ptr<Level>> levels_;
  std::vector<std::unique_ptr<Level>> retired_;
  std::unique_ptr<views::Widget::PaintAsActiveLock> paint_as_active_lock_;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  base::WeakPtrFactory<ZanContextMenuWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_WIDGET_H_
