#include "chrome/browser/ui/zan/zan_mru_switcher.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "base/base64.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_tab_meta.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/sessions/content/session_tab_helper.h"
#include "components/tabs/public/tab_interface.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"

namespace zan {
namespace {

DragThumbnail EncodeMruThumbnail(const SkBitmap& bitmap) {
  const auto jpeg = gfx::JPEGCodec::Encode(bitmap, 75);
  if (!jpeg || !DragThumbnailFits(jpeg->size())) return {};
  std::string url(kDragThumbnailPrefix);
  base::Base64EncodeAppend(*jpeg, &url);
  return {std::move(url), bitmap.width(), bitmap.height()};
}

content::WebContents* FindWebContentsByTabId(TabStripModel* model, int tab_id) {
  if (!model || tab_id <= 0) return nullptr;
  for (int i = 0; i < model->count(); ++i) {
    content::WebContents* wc = model->GetWebContentsAt(i);
    if (wc && sessions::SessionTabHelper::IdForTab(wc).id() == tab_id) return wc;
  }
  return nullptr;
}

}  // namespace

ZanMruSwitcher::ZanMruSwitcher(ZanShellView* shell_view, BrowserWindowInterface* browser,
                               ZanOverlayWidget* overlay)
    : shell_view_(shell_view), browser_(browser), overlay_(overlay) {
  if (auto* mgr = ZanWindowGroupManager::GetInstance())
    profile_changed_sub_ = mgr->RegisterActiveProfileChangedCallback(
        base::BindRepeating(&ZanMruSwitcher::OnActiveProfileChanged, weak_factory_.GetWeakPtr()));
}
ZanMruSwitcher::~ZanMruSwitcher() {
  reveal_timer_.Stop();
  monitor_.reset();
  active_tab_will_deactivate_sub_ = {};
  if (observed_model_) { observed_model_->RemoveObserver(this); observed_model_ = nullptr; }
  widget_observations_.RemoveAllObservations();
}
void ZanMruSwitcher::SetInvarSidebar(ZanInvarSidebar* sidebar) {
  if (!sidebar) Cancel();
  sidebar_ = sidebar;
  RebindTabStripObserver();
}
void ZanMruSwitcher::BindActiveTabWillDeactivate() {
  active_tab_will_deactivate_sub_ = {};
  if (!observed_model_) return;
  if (tabs::TabInterface* active = observed_model_->GetActiveTab()) {
    active_tab_will_deactivate_sub_ = active->RegisterWillDeactivate(
        base::BindRepeating(&ZanMruSwitcher::OnActiveTabWillDeactivate, weak_factory_.GetWeakPtr()));
  }
}
void ZanMruSwitcher::OnActiveTabWillDeactivate(tabs::TabInterface* tab) {
  if (tab && tab->GetContents()) CaptureTabThumbnail(tab->GetContents(), /*refresh_hud=*/false);
}
void ZanMruSwitcher::RebindTabStripObserver() {
  BrowserWindowInterface* active = sidebar_ ? sidebar_->GetActiveBrowser() : nullptr;
  TabStripModel* next = active ? active->GetTabStripModel() : nullptr;
  if (observed_model_ == next) return;
  active_tab_will_deactivate_sub_ = {};
  if (observed_model_) observed_model_->RemoveObserver(this);
  observed_model_ = next;
  if (observed_model_) {
    observed_model_->AddObserver(this);
    if (content::WebContents* wc = observed_model_->GetActiveWebContents(); wc && !IsEmptyPlaceholderTab(wc))
      history_.RecordActivated(sessions::SessionTabHelper::IdForTab(wc).id());
    BindActiveTabWillDeactivate();
  }
}
void ZanMruSwitcher::ObserveWidget(views::Widget* widget) {
  if (widget && !widget_observations_.IsObservingSource(widget)) widget_observations_.AddObservation(widget);
}
std::vector<views::Widget*> ZanMruSwitcher::CollectSessionWidgets() const {
  std::vector<views::Widget*> widgets;
  auto push = [&](views::Widget* w) {
    if (w && std::find(widgets.begin(), widgets.end(), w) == widgets.end()) widgets.push_back(w);
  };
  if (shell_view_ && shell_view_->GetWidget()) push(shell_view_->GetWidget()->GetTopLevelWidget());
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_))
      if (views::Widget* mw = group->GetActiveMemberWidget()) push(mw->GetTopLevelWidget());
  }
  if (overlay_) push(overlay_->widget());
  return widgets;
}
void ZanMruSwitcher::OnActiveProfileChanged(BrowserWindowInterface* host, Profile*) {
  if (host != browser_) return;
  Cancel();
  RebindTabStripObserver();
}
int64_t ZanMruSwitcher::NowMs() const { return (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds(); }

std::vector<int> ZanMruSwitcher::QueryVisibleMruIds() const {
  if (!sidebar_) return {};
  BrowserWindowInterface* active = sidebar_->GetActiveBrowser();
  if (!active || active->GetType() != BrowserWindowInterface::TYPE_NORMAL) return {};
  TabStripModel* model = active->GetTabStripModel();
  if (!model || model->count() == 0) return {};
  std::string active_space_id;
  std::vector<std::string> space_storage;
  std::vector<SpaceTabEntry> entries;
  sidebar_->CollectSpaceTabEntriesForMru(model, &active_space_id, &space_storage, &entries);
  content::WebContents* active_wc = model->GetActiveWebContents();
  const int active_tid = (active_wc && !IsEmptyPlaceholderTab(active_wc))
                             ? sessions::SessionTabHelper::IdForTab(active_wc).id() : -1;
  return history_.QueryVisible(entries, active_space_id, active_tid, kMruSwitcherMaxItems);
}

bool ZanMruSwitcher::HandleShortcut(bool forward) {
  if (!IsShellEnabled() || !browser_ || !sidebar_ || !overlay_) return false;
  RebindTabStripObserver();
  BrowserWindowInterface* active = sidebar_->GetActiveBrowser();
  if (!active || active->GetType() != BrowserWindowInterface::TYPE_NORMAL) return false;
  const MruStepDirection dir = forward ? MruStepDirection::kForward : MruStepDirection::kBackward;
  if (!session_.is_active()) {
  const std::vector<int> mru_ids = QueryVisibleMruIds();
  if (mru_ids.size() < 2) return true;
  if (TabStripModel* model = active->GetTabStripModel()) {
    if (content::WebContents* wc = model->GetActiveWebContents()) {
      if (!thumbnail_cache_.Peek(sessions::SessionTabHelper::IdForTab(wc).id(), wc->GetVisibleURL().spec()))
        CaptureTabThumbnail(wc, /*refresh_hud=*/true);
    }
  }
  const MruSessionAction step_action = session_.OnStep(dir, mru_ids, NowMs());
  ApplyAction(IsMruModifierCurrentlyDownPlatform() ? step_action : session_.OnModifierReleased());
  return true;
  }
  ApplyAction(session_.OnStep(dir, {}, NowMs()));
  return true;
}

bool ZanMruSwitcher::HandleInvokeCommit(int tab_id) { return session_.is_active() && ApplyAction(session_.OnCommitTabId(tab_id)); }
bool ZanMruSwitcher::HandleInvokeSelect(int index) { if (!session_.is_active()) return false; ApplyAction(session_.OnSelectIndex(index)); return true; }
bool ZanMruSwitcher::HandleInvokeCancel() { if (!session_.is_active()) return false; Cancel(/*hide_overlay=*/true); return true; }
void ZanMruSwitcher::OnOverlayDismissed() { if (!suppressing_overlay_dismiss_) Cancel(/*hide_overlay=*/false); }
void ZanMruSwitcher::OnPreemptedByOverlay() { Cancel(/*hide_overlay=*/false); }
void ZanMruSwitcher::Cancel(bool hide_overlay) {
  if (!session_.is_active()) return;
  MruSessionAction act = session_.OnCancel();
  if (!hide_overlay) act.hide_hud = false;
  ApplyAction(act);
}
void ZanMruSwitcher::InvalidateTabCapture(int tab_id) { if (tab_id > 0) { in_flight_gen_.erase(tab_id); thumbnail_cache_.InvalidateTab(tab_id); } }

void ZanMruSwitcher::OnTabStripModelChanged(TabStripModel*, const TabStripModelChange& change,
                                            const TabStripSelectionChange& selection) {
  if (change.type() == TabStripModelChange::kReplaced) {
    const auto* r = change.GetReplace();
    if (r->old_contents && r->new_contents) {
      const int old_id = sessions::SessionTabHelper::IdForTab(r->old_contents).id();
      const int new_id = sessions::SessionTabHelper::IdForTab(r->new_contents).id();
      in_flight_gen_.erase(old_id); last_tab_url_.erase(old_id);
      in_flight_gen_.erase(new_id);
      history_.OnTabReplaced(old_id, new_id);
      thumbnail_cache_.OnTabReplaced(old_id, new_id);
    }
  }
  if (selection.active_tab_changed()) {
    if (selection.new_contents && !IsEmptyPlaceholderTab(selection.new_contents))
      history_.RecordActivated(sessions::SessionTabHelper::IdForTab(selection.new_contents).id());
    BindActiveTabWillDeactivate();
  }
  if (change.type() == TabStripModelChange::kRemoved) {
    for (const auto& removed : change.GetRemove()->contents) {
      if (!removed.contents) continue;
      const int tid = sessions::SessionTabHelper::IdForTab(removed.contents).id();
      history_.OnTabRemoved(tid);
      InvalidateTabCapture(tid);
      last_tab_url_.erase(tid);
    }
  }
  if (session_.is_active()) ApplyAction(session_.OnTabsChanged(QueryVisibleMruIds()));
}

void ZanMruSwitcher::OnTabChangedAt(tabs::TabInterface* tab, TabChangeType) {
  if (!tab || !tab->GetContents()) return;
  const int tid = sessions::SessionTabHelper::IdForTab(tab->GetContents()).id();
  const std::string url = tab->GetContents()->GetVisibleURL().spec();
  auto it = last_tab_url_.find(tid);
  if (it == last_tab_url_.end() || it->second != url) {
    last_tab_url_[tid] = url;
    in_flight_gen_.erase(tid);
    thumbnail_cache_.InvalidateIfUrlChanged(tid, url);
  }
}

void ZanMruSwitcher::OnTabStripModelDestroyed(TabStripModel* model) {
  active_tab_will_deactivate_sub_ = {};
  if (observed_model_ == model) { observed_model_->RemoveObserver(this); observed_model_ = nullptr; }
  Cancel();
}
void ZanMruSwitcher::OnWidgetVisibilityChanged(views::Widget* widget, bool visible) {
  if (!visible && overlay_ && widget == overlay_->widget()) OnOverlayDismissed();
}
void ZanMruSwitcher::OnWidgetActivationChanged(views::Widget*, bool active) {
  if (active || !session_.is_active()) return;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanMruSwitcher::VerifyWindowStillActiveAfterDeactivate,
                                weak_factory_.GetWeakPtr()));
}
void ZanMruSwitcher::OnWidgetDestroying(views::Widget* widget) {
  if (widget && widget_observations_.IsObservingSource(widget)) widget_observations_.RemoveObservation(widget);
  Cancel();
}
void ZanMruSwitcher::VerifyWindowStillActiveAfterDeactivate() {
  if (session_.is_active() && !IsWindowOrOverlayActive()) Cancel();
}

base::DictValue ZanMruSwitcher::BuildPayloadDict() const {
  base::DictValue payload;
  payload.Set("selectedIndex", session_.selected_index());
  base::ListValue items;
  BrowserWindowInterface* active = sidebar_ ? sidebar_->GetActiveBrowser() : nullptr;
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  for (int tab_id : session_.items()) {
    content::WebContents* wc = FindWebContentsByTabId(model, tab_id);
    if (!wc) continue;
    const std::string url = wc->GetVisibleURL().spec();
    const MruThumbnailEntry* entry = (!IsTabDiscarded(wc) && ShouldCaptureMruThumbnailUrl(url))
                                         ? thumbnail_cache_.Get(tab_id, url) : nullptr;
    base::DictValue item;
    item.Set("tabId", tab_id);
    item.Set("title", base::UTF16ToUTF8(wc->GetTitle()));
    item.Set("url", url);
    item.Set("faviconKey", NormalizeFaviconHostKey(url));
    item.Set("thumbnailDataUrl", entry ? entry->data_url : std::string());
    item.Set("thumbnailWidth", entry ? entry->width : 0);
    item.Set("thumbnailHeight", entry ? entry->height : 0);
    items.Append(std::move(item));
  }
  payload.Set("items", std::move(items));
  return payload;
}

bool ZanMruSwitcher::CommitTabIfValid(int tab_id) {
  if (tab_id <= 0 || !sidebar_) return false;
  const std::vector<int> live = QueryVisibleMruIds();
  if (std::find(live.begin(), live.end(), tab_id) == live.end()) return false;
  history_.RecordActivated(tab_id);
  sidebar_->ActivateTabById(tab_id);
  return true;
}

bool ZanMruSwitcher::ApplyAction(const MruSessionAction& action) {
  auto weak = weak_factory_.GetWeakPtr();
  if (action.stop_reveal_timer) reveal_timer_.Stop();
  if (action.remove_monitor) { monitor_.reset(); widget_observations_.RemoveAllObservations(); }
  if (action.hide_hud && overlay_) {
    const bool prev = suppressing_overlay_dismiss_;
    suppressing_overlay_dismiss_ = true;
    overlay_->HideHostIntent("mruSwitcher");
    if (!weak) return false;
    suppressing_overlay_dismiss_ = prev;
  }
  if (action.install_monitor) InstallMonitor();
  if (action.start_reveal_timer) {
    reveal_timer_.Start(FROM_HERE, base::Milliseconds(session_.reveal_delay_ms()),
                        base::BindOnce(&ZanMruSwitcher::OnRevealTimerFired, weak_factory_.GetWeakPtr()));
  }
  if (action.show_or_update_hud && overlay_) {
    const bool prev = suppressing_overlay_dismiss_;
    suppressing_overlay_dismiss_ = true;
    const bool shown = overlay_->ShowMruSwitcher(BuildPayloadDict());
    if (!weak) return false;
    suppressing_overlay_dismiss_ = prev;
    if (!shown) { Cancel(); return false; }
    ObserveWidget(overlay_->widget());
    if (monitor_) monitor_->AttachOverlayWidget(overlay_->widget());
  }
  return action.commit_tab_id > 0 && CommitTabIfValid(action.commit_tab_id);
}

void ZanMruSwitcher::OnRevealTimerFired() {
  if (!session_.is_active()) return;
  if (!IsWindowOrOverlayActive()) { Cancel(); return; }
  ApplyAction(IsMruModifierCurrentlyDownPlatform() ? session_.OnRevealTimer(NowMs()) : session_.OnModifierReleased());
}
void ZanMruSwitcher::OnMonitorStep(MruStepDirection direction) {
  if (session_.is_active()) ApplyAction(session_.OnStep(direction, {}, NowMs()));
}
void ZanMruSwitcher::OnMonitorModifierReleased() {
  if (!session_.is_active()) return;
  if (!IsWindowOrOverlayActive()) { Cancel(); return; }
  ApplyAction(session_.OnModifierReleased());
}
bool ZanMruSwitcher::IsCaptureTargetValid(int tab_id, const std::string& expected_url,
                                          base::WeakPtr<content::WebContents> weak_wc) const {
  if (!weak_wc || weak_wc->IsBeingDestroyed()) return false;
  BrowserWindowInterface* active = sidebar_ ? sidebar_->GetActiveBrowser() : nullptr;
  TabStripModel* model = active ? active->GetTabStripModel() : nullptr;
  return FindWebContentsByTabId(model, tab_id) == weak_wc.get() && weak_wc->GetVisibleURL().spec() == expected_url;
}
void ZanMruSwitcher::CaptureTabThumbnail(content::WebContents* contents, bool refresh_hud) {
  if (!contents || contents->IsBeingDestroyed() || IsEmptyPlaceholderTab(contents) || IsTabDiscarded(contents)) return;
  const int tab_id = sessions::SessionTabHelper::IdForTab(contents).id();
  const std::string url = contents->GetVisibleURL().spec();
  if (tab_id <= 0 || !ShouldCaptureMruThumbnailUrl(url) || in_flight_gen_.count(tab_id)) return;
  auto* view = contents->GetRenderWidgetHostView();
  if (!view || !view->IsSurfaceAvailableForCopy()) return;
  const uint64_t gen = ++next_capture_gen_;
  in_flight_gen_[tab_id] = gen;
  last_tab_url_[tab_id] = url;
  const gfx::Rect bounds = view->GetViewBounds();
  const MruThumbnailPlan plan = PlanMruThumbnailCrop(bounds.width(), bounds.height());
  const gfx::Rect src = (plan.crop_w > 0 && plan.crop_h > 0) ? gfx::Rect(plan.crop_x, plan.crop_y, plan.crop_w, plan.crop_h) : gfx::Rect();
  auto copied = base::BindOnce(
      [](base::WeakPtr<ZanMruSwitcher> self, int tid, std::string u,
         base::WeakPtr<content::WebContents> wc, uint64_t g, bool refresh,
         const content::CopyFromSurfaceResult& result) {
        if (!self) return;
        auto it = self->in_flight_gen_.find(tid);
        if (it == self->in_flight_gen_.end() || it->second != g) return;
        if (!self->IsCaptureTargetValid(tid, u, wc) || !result.has_value() ||
            result->bitmap.drawsNothing() || !ValidDragThumbnailSize(result->bitmap.width(), result->bitmap.height())) {
          self->in_flight_gen_.erase(it);
          return;
        }
        SkBitmap copy = result->bitmap;
        copy.setImmutable();
        base::ThreadPool::PostTaskAndReplyWithResult(
            FROM_HERE, {base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
            base::BindOnce(&EncodeMruThumbnail, std::move(copy)),
            base::BindOnce(&ZanMruSwitcher::OnThumbnailEncoded, self, tid, std::move(u), wc, g, refresh));
      },
      weak_factory_.GetWeakPtr(), tab_id, url, contents->GetWeakPtr(), gen, refresh_hud);
  view->CopyFromSurface(src, gfx::Size(plan.out_w, plan.out_h), base::Milliseconds(500),
                        base::BindPostTaskToCurrentDefault(std::move(copied)));
}
void ZanMruSwitcher::OnThumbnailEncoded(int tab_id, std::string url, base::WeakPtr<content::WebContents> weak_wc,
                                        uint64_t gen, bool refresh_hud, DragThumbnail thumb) {
  auto it = in_flight_gen_.find(tab_id);
  if (it == in_flight_gen_.end() || it->second != gen) return;
  in_flight_gen_.erase(it);
  if (thumb.data_url.empty() || !IsCaptureTargetValid(tab_id, url, weak_wc)) return;
  thumbnail_cache_.Put(tab_id, std::move(url), std::move(thumb.data_url), thumb.width, thumb.height);
  if (refresh_hud && session_.is_visible() && overlay_) {
    const auto& items = session_.items();
    if (std::find(items.begin(), items.end(), tab_id) != items.end()) {
      auto weak = weak_factory_.GetWeakPtr();
      const bool prev = suppressing_overlay_dismiss_;
      suppressing_overlay_dismiss_ = true;
      overlay_->ShowMruSwitcher(BuildPayloadDict());
      if (!weak) return;
      suppressing_overlay_dismiss_ = prev;
    }
  }
}
void ZanMruSwitcher::InstallMonitor() {
  if (monitor_) return;
  const std::vector<views::Widget*> widgets = CollectSessionWidgets();
  for (views::Widget* w : widgets) ObserveWidget(w);
  MruSwitcherMonitorCallbacks cb{
      .on_step = base::BindRepeating(&ZanMruSwitcher::OnMonitorStep, weak_factory_.GetWeakPtr()),
      .on_modifier_released = base::BindRepeating(&ZanMruSwitcher::OnMonitorModifierReleased, weak_factory_.GetWeakPtr()),
      .on_cancel = base::BindRepeating(&ZanMruSwitcher::Cancel, weak_factory_.GetWeakPtr(), true),
  };
  monitor_ = CreateMruSwitcherPlatformMonitor(widgets, std::move(cb));
}
bool ZanMruSwitcher::IsWindowOrOverlayActive() const {
  for (views::Widget* w : CollectSessionWidgets()) { if (w && w->IsActive()) return true; }
  return false;
}

}  // namespace zan
