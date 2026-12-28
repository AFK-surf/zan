#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MRU_SWITCHER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MRU_SWITCHER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/zan/zan_mru_switcher_policy.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;
class Profile;
class TabStripModel;
namespace content { class WebContents; }
namespace tabs { class TabInterface; }

namespace zan {

class ZanInvarSidebar;
class ZanOverlayWidget;
class ZanShellView;

struct MruSwitcherMonitorCallbacks {
  base::RepeatingCallback<void(MruStepDirection)> on_step;
  base::RepeatingClosure on_modifier_released;
  base::RepeatingClosure on_cancel;
};

class ZanMruSwitcherPlatformMonitor {
 public:
  virtual ~ZanMruSwitcherPlatformMonitor() = default;
  virtual void AttachOverlayWidget(views::Widget* overlay_widget) = 0;
};

std::unique_ptr<ZanMruSwitcherPlatformMonitor> CreateMruSwitcherPlatformMonitor(
    const std::vector<views::Widget*>& session_widgets,
    MruSwitcherMonitorCallbacks callbacks);
bool IsMruModifierCurrentlyDownPlatform();

class ZanMruSwitcher : public TabStripModelObserver,
                       public views::WidgetObserver {
 public:
  ZanMruSwitcher(ZanShellView* shell_view, BrowserWindowInterface* browser,
                 ZanOverlayWidget* overlay);
  ZanMruSwitcher(const ZanMruSwitcher&) = delete;
  ZanMruSwitcher& operator=(const ZanMruSwitcher&) = delete;
  ~ZanMruSwitcher() override;

  void SetInvarSidebar(ZanInvarSidebar* sidebar);
  bool HandleShortcut(bool forward);
  bool HandleInvokeCommit(int tab_id);
  bool HandleInvokeSelect(int index);
  bool HandleInvokeCancel();
  void OnOverlayDismissed();
  void OnPreemptedByOverlay();
  void Cancel(bool hide_overlay = true);
  void OnTabStripModelChanged(TabStripModel* model, const TabStripModelChange& change,
                              const TabStripSelectionChange& selection) override;
  void OnTabChangedAt(tabs::TabInterface* tab, TabChangeType change_type) override;
  void OnTabStripModelDestroyed(TabStripModel* model) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetDestroying(views::Widget* widget) override;

 private:
  int64_t NowMs() const;
  void RebindTabStripObserver();
  void BindActiveTabWillDeactivate();
  void OnActiveTabWillDeactivate(tabs::TabInterface* tab);
  void ObserveWidget(views::Widget* widget);
  std::vector<views::Widget*> CollectSessionWidgets() const;
  void OnActiveProfileChanged(BrowserWindowInterface* host, Profile* profile);
  std::vector<int> QueryVisibleMruIds() const;
  base::DictValue BuildPayloadDict() const;
  bool CommitTabIfValid(int tab_id);
  bool ApplyAction(const MruSessionAction& action);
  void OnRevealTimerFired();
  void OnMonitorStep(MruStepDirection direction);
  void OnMonitorModifierReleased();
  void VerifyWindowStillActiveAfterDeactivate();
  void InvalidateTabCapture(int tab_id);
  bool IsCaptureTargetValid(int tab_id, const std::string& expected_url,
                            base::WeakPtr<content::WebContents> weak_wc) const;
  void CaptureTabThumbnail(content::WebContents* contents, bool refresh_hud);
  void OnThumbnailEncoded(int tab_id, std::string url, base::WeakPtr<content::WebContents> weak_wc,
                          uint64_t gen, bool refresh_hud, DragThumbnail thumb);
  void InstallMonitor();
  bool IsWindowOrOverlayActive() const;

  raw_ptr<ZanShellView> shell_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<ZanOverlayWidget> overlay_;
  raw_ptr<ZanInvarSidebar> sidebar_ = nullptr;
  raw_ptr<TabStripModel> observed_model_ = nullptr;
  MruTabHistory history_;
  MruSwitcherSession session_;
  mutable MruThumbnailCache thumbnail_cache_;
  uint64_t next_capture_gen_ = 0;
  std::unordered_map<int, uint64_t> in_flight_gen_;
  std::unordered_map<int, std::string> last_tab_url_;
  base::CallbackListSubscription active_tab_will_deactivate_sub_, profile_changed_sub_;
  base::OneShotTimer reveal_timer_;
  std::unique_ptr<ZanMruSwitcherPlatformMonitor> monitor_;
  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver> widget_observations_{this};
  bool suppressing_overlay_dismiss_ = false;
  base::WeakPtrFactory<ZanMruSwitcher> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MRU_SWITCHER_H_
