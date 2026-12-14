#include "chrome/browser/ui/zan/zan_drag_overlay_widget.h"

#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#endif

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_context_menu_widget.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"
#if BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/view.h"

namespace zan {

namespace {

constexpr base::TimeDelta kDragOverlayReclaimDelay = base::Seconds(30);
constexpr size_t kMaxWarmHiddenDragOverlays = 2;

std::vector<ZanDragOverlayWidget*>& HiddenDragOverlays() {
  static base::NoDestructor<std::vector<ZanDragOverlayWidget*>> hidden;
  return *hidden;
}

const ZanInvarHostVtable& GetDragOverlayInvarVtable() {
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable), 0u, nullptr, nullptr, nullptr};
  return kVtable;
}

}  // namespace

ZanDragOverlayWidget::ZanDragOverlayWidget() = default;
ZanDragOverlayWidget::~ZanDragOverlayWidget() { DestroyWidget(); }

void ZanDragOverlayWidget::SetOnExternalHideCallback(base::RepeatingClosure cb) {
  on_external_hide_ = std::move(cb);
}

void ZanDragOverlayWidget::NotifyExternalHide() {
  if (on_external_hide_) on_external_hide_.Run();
}

void ZanDragOverlayWidget::RegisterHidden() {
  UnregisterHidden();
  auto& hidden = HiddenDragOverlays();
  hidden.push_back(this);
  while (hidden.size() > kMaxWarmHiddenDragOverlays) {
    ZanDragOverlayWidget* oldest = hidden.front();
    hidden.erase(hidden.begin());
    if (oldest && oldest != this && !oldest->IsShowing() &&
        oldest->invar_surface_id_ > 0) {
      oldest->DestroyWidget();
    }
  }
}

void ZanDragOverlayWidget::UnregisterHidden() {
  auto& hidden = HiddenDragOverlays();
  hidden.erase(std::remove(hidden.begin(), hidden.end(), this), hidden.end());
}

// static
bool ZanDragOverlayWidget::ReclaimOneHidden() {
  auto& hidden = HiddenDragOverlays();
  while (!hidden.empty()) {
    ZanDragOverlayWidget* victim = hidden.front();
    hidden.erase(hidden.begin());
    if (victim && !victim->IsShowing() && victim->invar_surface_id_ > 0) {
      victim->DestroyWidget();
      return true;
    }
  }
  return false;
}

bool ZanDragOverlayWidget::IsShowing() const {
  return widget_ && widget_->IsVisible();
}

bool ZanDragOverlayWidget::EnsureWidget(views::Widget* browser_widget) {
  if (!browser_widget || browser_widget->IsClosed()) return false;
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!IsInvarUiEnabled() || !loader->EnsureLoaded() || !loader->is_loaded()) {
    return false;
  }
  const gfx::Rect initial_bounds = browser_widget->GetClientAreaBoundsInScreen();
  if (initial_bounds.IsEmpty()) return false;

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_POPUP);
  params.name = "ZanDragOverlayWidget";
  params.parent = browser_widget->GetNativeView();
  params.context = browser_widget->GetNativeWindow();
  params.bounds = initial_bounds;
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kNo;
  params.accept_events = false;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
#if BUILDFLAG(IS_WIN)
  params.dont_show_in_taskbar = true;
#endif
  widget_->Init(std::move(params));
  widget_->SetVisibilityChangedAnimationsEnabled(false);

  auto host = std::make_unique<views::NativeViewHost>();
  host->SetFocusBehavior(views::View::FocusBehavior::NEVER);
  host->SetCanProcessEventsWithinSubtree(false);
  invar_host_ = widget_->SetContentsView(std::move(host));

  constexpr char kKind[] = "drag_overlay";
  auto attach = [&] {
    return loader->attach()(kKind, static_cast<uint32_t>(sizeof(kKind) - 1),
                            /*clear_bg=*/1, &GetDragOverlayInvarVtable(), this);
  };
  invar_surface_id_ = attach();
  while (invar_surface_id_ <= 0 &&
         (ZanContextMenuWidget::ReclaimOneWarmMenu() ||
          ZanOverlayWidget::ReclaimOneHiddenOverlay() || ReclaimOneHidden())) {
    invar_surface_id_ = attach();
  }
  void* nv = (invar_surface_id_ > 0) ? loader->native_view()(invar_surface_id_) : nullptr;
  if (!nv || !AttachInvarNativeViewPlatform(
                 invar_host_, nv, /*forward_browser_shortcuts=*/false,
                 reinterpret_cast<uint64_t>(this))) {
    DestroyWidget();
    return false;
  }
  invar_attached_ = true;

#if BUILDFLAG(IS_WIN)
  HWND child = static_cast<HWND>(nv);
  if (child && ::IsWindow(child)) {
    const LONG_PTR ex = ::GetWindowLongPtrW(child, GWL_EXSTYLE);
    ::SetWindowLongPtrW(child, GWL_EXSTYLE, ex | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
    ::EnableWindow(child, FALSE);
  }
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this), widget_.get());
#endif

  browser_widget_ = browser_widget;
  widget_observations_.AddObservation(widget_.get());
  widget_observations_.AddObservation(browser_widget_);
  return true;
}

void ZanDragOverlayWidget::DetachInvarSurface() {
  UnregisterHidden();
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (invar_attached_ && invar_host_) {
    void* nv = (invar_surface_id_ > 0 && loader->is_loaded())
                   ? loader->native_view()(invar_surface_id_)
                   : nullptr;
    DetachInvarNativeViewPlatform(invar_host_, nv);
    invar_attached_ = false;
  }
  if (invar_surface_id_ > 0) {
    if (loader->is_loaded()) loader->detach()(invar_surface_id_);
    invar_surface_id_ = -1;
  }
  last_pushed_json_.clear();
}

void ZanDragOverlayWidget::DestroyWidget() {
  hide_timer_.Stop();
  reclaim_timer_.Stop();
  attach_failed_seq_ = 0;
  widget_observations_.RemoveAllObservations();
  browser_widget_ = nullptr;
  DetachInvarSurface();
  invar_host_ = nullptr;
  if (widget_) {
    if (!widget_->IsClosed()) widget_->CloseNow();
    widget_.reset();
  }
}

bool ZanDragOverlayWidget::SyncBounds() {
  if (!browser_widget_ || !widget_ || !invar_host_) return false;
  const gfx::Rect bounds = browser_widget_->GetClientAreaBoundsInScreen();
  if (bounds.IsEmpty()) return false;
  if (widget_->GetWindowBoundsInScreen() != bounds) widget_->SetBounds(bounds);
  widget_->LayoutRootViewIfNecessary();
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (invar_attached_ && invar_surface_id_ > 0 && loader->is_loaded()) {
    if (void* nv = loader->native_view()(invar_surface_id_))
      SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
  }
  return true;
}

void ZanDragOverlayWidget::PushDragPayload(base::DictValue drag_payload) {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (invar_surface_id_ <= 0 || !loader->is_loaded()) return;
  base::DictValue root;
  root.Set("dragOverlayOnly", true);
  root.Set("drag", std::move(drag_payload));
  std::optional<std::string> encoded = base::WriteJson(root);
  if (!encoded || *encoded == last_pushed_json_) return;
  last_pushed_json_ = *encoded;
  loader->push_snapshot()(invar_surface_id_, last_pushed_json_.data(),
                          static_cast<uint32_t>(last_pushed_json_.size()));
}

void ZanDragOverlayWidget::KickVsyncPump() {
#if BUILDFLAG(IS_WIN)
  if (widget_ && widget_->IsVisible()) {
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
#endif
}

bool ZanDragOverlayWidget::Update(views::Widget* browser_widget,
                                  base::DictValue drag_payload,
                                  uint64_t drag_seq) {
  if (drag_seq != 0 && attach_failed_seq_ == drag_seq) return false;
  if (!browser_widget || browser_widget->IsClosed() || !browser_widget->IsVisible()) {
    HideImmediately();
    return false;
  }
  hide_timer_.Stop();
  reclaim_timer_.Stop();
  UnregisterHidden();
  if (browser_widget_ && browser_widget_ != browser_widget) DestroyWidget();
  if (!widget_ && !EnsureWidget(browser_widget)) {
    if (drag_seq != 0) attach_failed_seq_ = drag_seq;
    return false;
  }
  attach_failed_seq_ = 0;
  if (!SyncBounds()) {
    HideImmediately();
    return false;
  }
  PushDragPayload(std::move(drag_payload));
  if (!widget_->IsVisible()) {
    widget_->ShowInactive();
    widget_->StackAtTop();
    SyncBounds();
  }
  KickVsyncPump();
  return true;
}

void ZanDragOverlayWidget::FinishAndHide(base::DictValue inactive_payload) {
  reclaim_timer_.Stop();
  if (!widget_ || !widget_->IsVisible()) {
    hide_timer_.Stop();
    return;
  }
  PushDragPayload(std::move(inactive_payload));
  KickVsyncPump();
  hide_timer_.Start(FROM_HERE, base::Milliseconds(kDragOverlayHideDelayMs),
                    base::BindOnce(&ZanDragOverlayWidget::HideImmediately,
                                   weak_factory_.GetWeakPtr()));
}

void ZanDragOverlayWidget::HideImmediately() {
  hide_timer_.Stop();
  attach_failed_seq_ = 0;
  const bool was_visible = widget_ && widget_->IsVisible();
  if (!was_visible) {
    if (invar_surface_id_ <= 0 || reclaim_timer_.IsRunning()) return;
  } else {
    widget_->Hide();
#if BUILDFLAG(IS_WIN)
    ZanInvarLoader* loader = ZanInvarLoader::Get();
    if (invar_surface_id_ > 0 && loader->is_loaded() && loader->clear_visual()) {
      loader->clear_visual()(invar_surface_id_);
    }
#endif
  }
  last_pushed_json_.clear();
  if (invar_surface_id_ > 0) {
    RegisterHidden();
    reclaim_timer_.Start(FROM_HERE, kDragOverlayReclaimDelay,
                         base::BindOnce(&ZanDragOverlayWidget::ReleaseHiddenSurface,
                                        weak_factory_.GetWeakPtr()));
  }
}

void ZanDragOverlayWidget::ReleaseHiddenSurface() {
  UnregisterHidden();
  if (!IsShowing() && invar_surface_id_ > 0) DestroyWidget();
}

void ZanDragOverlayWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == browser_widget_) {
    DestroyWidget();
    NotifyExternalHide();
    return;
  }
  if (widget == widget_.get()) {
    hide_timer_.Stop();
    reclaim_timer_.Stop();
    attach_failed_seq_ = 0;
    widget_observations_.RemoveAllObservations();
    browser_widget_ = nullptr;
    DetachInvarSurface();
    invar_host_ = nullptr;
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

void ZanDragOverlayWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                                 const gfx::Rect& /*new_bounds*/) {
  if (widget == browser_widget_ && widget_ && widget_->IsVisible() && !SyncBounds()) {
    HideImmediately();
  }
}

void ZanDragOverlayWidget::OnWidgetVisibilityChanged(views::Widget* widget,
                                                     bool visible) {
  if (widget == browser_widget_ && !visible) {
    HideImmediately();
    NotifyExternalHide();
  }
}

void ZanDragOverlayWidget::OnWidgetActivationChanged(views::Widget* widget,
                                                     bool active) {
  if (widget == browser_widget_ && !active) {
    HideImmediately();
    NotifyExternalHide();
  }
}

}  // namespace zan
