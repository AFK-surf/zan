#include "chrome/browser/ui/zan/zan_toast_widget.h"

#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#endif

#include <algorithm>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/i18n/rtl.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/events/event.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#elif BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif

namespace zan {

namespace {

std::vector<ZanToastWidget*>& ActiveToasts() {
  static base::NoDestructor<std::vector<ZanToastWidget*>> active;
  return *active;
}

const ZanInvarHostVtable& GetToastInvarVtable(
    decltype(ZanInvarHostVtable::invoke_json) invoke_fn) {
  static ZanInvarHostVtable vtable = {
      sizeof(ZanInvarHostVtable),
      0u,
      /*invoke_json=*/nullptr,
      /*set_drag_rects=*/nullptr,
      /*on_unhandled_key=*/nullptr,
  };
  vtable.invoke_json = invoke_fn;
  return vtable;
}

}  // namespace

#if BUILDFLAG(IS_WIN)
// Thin NativeViewHost subclass that forwards Views mouse events into Invar via
// `zan_invar_inject_pointer` while keeping the child HWND click-through
// (`WS_EX_TRANSPARENT | WS_EX_NOACTIVATE` + disabled) so Win32 `WM_LBUTTONDOWN`
// never hits Invar's `SetFocus(h)` and never steals browser keyboard focus.
class ZanToastWidget::ToastPointerRelayHost : public views::NativeViewHost {
 public:
  explicit ToastPointerRelayHost(base::WeakPtr<ZanToastWidget> owner)
      : owner_(std::move(owner)) {
    SetFocusBehavior(views::View::FocusBehavior::NEVER);
  }
  ToastPointerRelayHost(const ToastPointerRelayHost&) = delete;
  ToastPointerRelayHost& operator=(const ToastPointerRelayHost&) = delete;
  ~ToastPointerRelayHost() override = default;

  void OnMouseEntered(const ui::MouseEvent& event) override {
    if (owner_ && owner_->AcceptsPointerRelay()) {
      owner_->RelayPointerToInvar(/*kind=*/1, event.x(), event.y(),
                                  /*button=*/0);
    }
  }
  void OnMouseMoved(const ui::MouseEvent& event) override {
    if (owner_ && owner_->AcceptsPointerRelay()) {
      owner_->RelayPointerToInvar(/*kind=*/1, event.x(), event.y(),
                                  /*button=*/0);
    }
  }
  void OnMouseExited(const ui::MouseEvent& /*event*/) override {
    if (owner_ && owner_->AcceptsPointerRelay()) {
      owner_->RelayPointerToInvar(/*kind=*/7, -1.0, -1.0, /*button=*/0);
    }
  }
  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (!owner_ || !owner_->AcceptsPointerRelay() ||
        !event.IsOnlyLeftMouseButton()) {
      return false;
    }
    owner_->RelayPointerToInvar(/*kind=*/0, event.x(), event.y(), /*button=*/0);
    return true;
  }
  bool OnMouseDragged(const ui::MouseEvent& event) override {
    if (!owner_ || !owner_->AcceptsPointerRelay()) {
      return false;
    }
    owner_->RelayPointerToInvar(/*kind=*/1, event.x(), event.y(), /*button=*/0);
    return true;
  }
  void OnMouseReleased(const ui::MouseEvent& event) override {
    if (owner_ && owner_->AcceptsPointerRelay()) {
      owner_->RelayPointerToInvar(/*kind=*/2, event.x(), event.y(),
                                  /*button=*/0);
    }
  }
  void OnMouseCaptureLost() override {
    if (owner_ && owner_->AcceptsPointerRelay()) {
      owner_->RelayPointerToInvar(/*kind=*/3, -1.0, -1.0, /*button=*/0);
    }
  }

 private:
  base::WeakPtr<ZanToastWidget> owner_;
};
#endif

ZanToastWidget::ZanToastWidget() = default;

ZanToastWidget::~ZanToastWidget() {
  Dismiss();
}

void ZanToastWidget::RegisterActiveToast() {
  // Only legacy callers reclaim from this list, in their own slot pool.
  if (owner_ != ZanInvarLoader::Get()) {
    return;
  }
  auto& active = ActiveToasts();
  if (std::find(active.begin(), active.end(), this) == active.end()) {
    active.push_back(this);
  }
}

void ZanToastWidget::UnregisterActiveToast() {
  auto& active = ActiveToasts();
  active.erase(std::remove(active.begin(), active.end(), this), active.end());
}

// static
bool ZanToastWidget::ReclaimOneToast() {
  auto& active = ActiveToasts();
  while (!active.empty()) {
    ZanToastWidget* victim = active.front();
    active.erase(active.begin());
    if (victim && victim->invar_surface_id_ > 0) {
      victim->Dismiss();
      return true;
    }
  }
  return false;
}

void ZanToastWidget::DetachInvarSurface() {
  UnregisterActiveToast();
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
#endif
  ZanInvarLoader* loader = owner_;
  if (invar_attached_ && invar_host_) {
    void* nv = (invar_surface_id_ > 0 && loader->is_loaded())
                   ? loader->native_view()(invar_surface_id_)
                   : nullptr;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    if (nv) {
      SyncRemoteLayer(loader, invar_surface_id_, nullptr, 0);
    }
#endif
    DetachInvarNativeViewPlatform(invar_host_, nv);
    invar_attached_ = false;
  }
  if (invar_surface_id_ > 0) {
    if (loader->is_loaded()) {
      loader->detach()(invar_surface_id_);
    }
    invar_surface_id_ = -1;
  }
  owner_ = nullptr;
}

// static
void ZanToastWidget::OnInvokeJsonThunk(void* host_ctx,
                                       uint64_t /*req_id*/,
                                       const char* method,
                                       uint32_t method_len,
                                       const char* /*params_json*/,
                                       uint32_t /*params_len*/) {
  if (!host_ctx || !method || method_len == 0) {
    return;
  }
  auto* self = static_cast<ZanToastWidget*>(host_ctx);
  self->HandleInvokeJson(std::string(method, method_len));
}

void ZanToastWidget::HandleInvokeJson(const std::string& method) {
  if (method != "toastAction" || !on_action_) {
    return;
  }
  dismiss_timer_.Stop();
  action_kind_.clear();
  action_tab_id_.reset();
  const uint64_t expected_gen = show_generation_;
  base::OnceClosure cb = std::move(on_action_);
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<ZanToastWidget> self, uint64_t gen,
             base::OnceClosure action) {
            if (action) {
              std::move(action).Run();
            }
            if (self && self->show_generation_ == gen) {
              self->Dismiss();
            }
          },
          weak_factory_.GetWeakPtr(), expected_gen, std::move(cb)));
}

void ZanToastWidget::RelayPointerToInvar(int32_t kind,
                                         double x,
                                         double y,
                                         int32_t button) {
  ZanInvarLoader* loader = owner_;
  if (invar_surface_id_ <= 0 || !loader->is_loaded() ||
      !loader->inject_pointer()) {
    return;
  }
  loader->inject_pointer()(invar_surface_id_, kind, x, y, button);
}

bool ZanToastWidget::Show(views::Widget* anchor_widget,
                          const std::string& message,
                          std::optional<uint32_t> space_frame_argb,
                          int top_inset_dip,
                          std::string action_kind,
                          std::optional<int> action_tab_id,
                          base::OnceClosure on_action,
                          bool notice,
                          std::optional<bool> align_left) {
  if (!anchor_widget || anchor_widget->IsClosed() || message.empty()) {
    return false;
  }
  align_left_ = align_left.value_or(base::i18n::IsRTL());
  const gfx::Rect initial_anchor = anchor_widget->GetClientAreaBoundsInScreen();
  if (initial_anchor.width() <= 0 || initial_anchor.height() <= 0) {
    Dismiss();
    return false;
  }
  if (!IsInvarUiEnabled()) {
    return false;
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  auto* loader = ZanInvarLoader::ForSurface("toast");
#else
  auto* loader = ZanInvarLoader::Get();
#endif
  if (!loader->EnsureLoaded() || !loader->is_loaded()) {
    return false;
  }
  const bool want_accept_events = !action_kind.empty();
  if (anchor_widget_ != anchor_widget ||
      (widget_ && widget_accept_events_ != want_accept_events)) {
    Dismiss();
  }
  if (anchor_widget_ != anchor_widget) {
    anchor_widget_ = anchor_widget;
    anchor_widget_->AddObserver(this);
  }
  message_ = message;
  space_frame_argb_ = space_frame_argb;
  top_inset_dip_ = std::max(0, top_inset_dip);
  notice_ = notice;
  action_kind_ = std::move(action_kind);
  action_tab_id_ = action_kind_.empty() ? std::nullopt : action_tab_id;
  on_action_ = action_kind_.empty() ? base::OnceClosure() : std::move(on_action);
  ++show_generation_;
  last_pad_dip_ = -1;

  if (!widget_) {
    widget_ = std::make_unique<views::Widget>();
    views::Widget::InitParams params(
        views::Widget::InitParams::CLIENT_OWNS_WIDGET,
        views::Widget::InitParams::TYPE_POPUP);
    params.parent = anchor_widget_->GetNativeView();
    params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
    params.activatable = views::Widget::InitParams::Activatable::kNo;
    params.accept_events = want_accept_events;
#if BUILDFLAG(IS_WIN)
    params.dont_show_in_taskbar = true;
#endif
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
    params.name = "ZanToastWidget";
    widget_->Init(std::move(params));
    widget_->AddObserver(this);
    widget_accept_events_ = want_accept_events;
#if BUILDFLAG(IS_WIN)
    invar_host_ = widget_->SetContentsView(
        std::make_unique<ToastPointerRelayHost>(weak_factory_.GetWeakPtr()));
#else
    invar_host_ =
        widget_->SetContentsView(std::make_unique<views::NativeViewHost>());
#endif
  }

  if (invar_surface_id_ > 0 && owner_ != loader) {
    DetachInvarSurface();
  }
  if (invar_surface_id_ <= 0) {
    owner_ = loader;
    constexpr char kKind[] = "toast";
    const auto& vtable = GetToastInvarVtable(&ZanToastWidget::OnInvokeJsonThunk);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    if (loader == ZanInvarLoader::RemoteIfLoaded()) {
      const int flags = ZAN_INVAR_EMBED_NON_ACTIVATING |
                        (want_accept_events ? 0 : ZAN_INVAR_EMBED_CLICK_THROUGH);
      do {
        invar_surface_id_ = loader->attach_ex()(
            kKind, sizeof(kKind) - 1, /*clear_bg=*/1, flags, &vtable, this);
      } while (invar_surface_id_ <= 0 &&
               ZanOverlayWidget::ReclaimHiddenFor(loader));
    } else
#endif
    {
      do {
        invar_surface_id_ = loader->attach()(
            kKind, sizeof(kKind) - 1, /*clear_bg=*/1, &vtable, this);
      } while (invar_surface_id_ <= 0 &&
               ZanOverlayWidget::ReclaimOneHiddenOverlay());
    }
    if (invar_surface_id_ <= 0) {
      Dismiss();
      return false;
    }
    RegisterActiveToast();
#if BUILDFLAG(IS_WIN)
    if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&ZanToastWidget::OnWinRemoteFallback,
                              weak_factory_.GetWeakPtr()));
    }
#endif
  }
  if (!invar_attached_ && invar_host_) {
    void* nv = loader->native_view()(invar_surface_id_);
    if (!nv ||
        !AttachInvarNativeViewPlatform(invar_host_, nv,
                                       /*forward_browser_shortcuts=*/false,
                                       /*vsync_surface_key=*/0)) {
      Dismiss();
      return false;
    }
    invar_attached_ = true;
#if BUILDFLAG(IS_WIN)
    const auto handle = WinNativeSurfaceHandle::FromRaw(nv);
    if (HWND child = handle.local_hwnd(); child && ::IsWindow(child)) {
      const LONG_PTR ex = ::GetWindowLongPtrW(child, GWL_EXSTYLE);
      ::SetWindowLongPtrW(child, GWL_EXSTYLE,
                          ex | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
      ::EnableWindow(child, FALSE);
    }
#endif
  }

  if (!Reposition()) {
    Dismiss();
    return false;
  }
  widget_->ShowInactive();
  if (invar_attached_ && invar_host_ && invar_surface_id_ > 0 && owner_ &&
      owner_->is_loaded()) {
    void* nv = owner_->native_view()(invar_surface_id_);
    if (nv) {
      SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
      if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
        widget_->LayoutRootViewIfNecessary();
        SyncRemoteLayer(owner_, invar_surface_id_, invar_host_, 0);
      }
#endif
    }
  }

  dismiss_timer_.Start(
      FROM_HERE,
      base::Milliseconds(ToastDurationMsForAction(action_kind_)),
      base::BindOnce(&ZanToastWidget::Dismiss, base::Unretained(this)));
  return true;
}

#if BUILDFLAG(IS_WIN)
void ZanToastWidget::OnWinRemoteFallback() {
  remote_fallback_sub_ = {};
  if (invar_surface_id_ > 0 && owner_ && owner_ != ZanInvarLoader::Get()) {
    Dismiss();
  }
}
#endif

void ZanToastWidget::PushToastSnapshot(int pad_dip) {
  ZanInvarLoader* loader = owner_;
  if (invar_surface_id_ <= 0 || !loader->is_loaded()) {
    return;
  }
  const ToastColors colors = ComputeToastColors(space_frame_argb_);
  base::DictValue toast;
  toast.Set("message", message_);
  toast.Set("fill", static_cast<double>(ArgbToRgba(colors.fill_argb)));
  toast.Set("ink", static_cast<double>(ArgbToRgba(colors.ink_argb)));
  toast.Set("badge", static_cast<double>(ArgbToRgba(colors.badge_fill_argb)));
  toast.Set("border", static_cast<double>(ArgbToRgba(colors.border_argb)));
  toast.Set("rtl", base::i18n::IsRTL());
  toast.Set("pad", pad_dip);
  if (notice_) toast.Set("notice", true);
  if (!action_kind_.empty()) {
    toast.Set("actionKind", action_kind_);
    if (action_tab_id_.has_value()) {
      toast.Set("actionTabId", *action_tab_id_);
    }
  }
  if (anchor_widget_) {
    if (const ui::ColorProvider* cp = anchor_widget_->GetColorProvider()) {
      toast.Set("darkMode",
                IsDarkDialogBackgroundArgb(
                    cp->GetColor(ui::kColorDialogBackground)));
    }
  }

  base::DictValue root;
  root.Set("toastOnly", true);
  root.Set("toast", std::move(toast));

  std::optional<std::string> encoded = base::WriteJson(root);
  if (!encoded) {
    return;
  }
  loader->push_snapshot()(invar_surface_id_, encoded->data(),
                          static_cast<uint32_t>(encoded->size()));
}

void ZanToastWidget::Dismiss() {
  ++show_generation_;
  dismiss_timer_.Stop();
  action_kind_.clear();
  action_tab_id_.reset();
  on_action_.Reset();
  widget_accept_events_ = false;
  if (anchor_widget_) {
    anchor_widget_->RemoveObserver(this);
    anchor_widget_ = nullptr;
  }
  DetachInvarSurface();
  invar_host_ = nullptr;
  last_pad_dip_ = -1;
  if (widget_) {
    widget_->RemoveObserver(this);
    if (!widget_->IsClosed()) {
      widget_->CloseNow();
    }
    widget_.reset();
  }
}

void ZanToastWidget::DismissActionToast() {
  if (!action_kind_.empty()) {
    Dismiss();
  }
}

void ZanToastWidget::DismissIfActionTab(int tab_id) {
  if (action_kind_ == kZanToastDrmRetryAction) {
    return;
  }
  if (ShouldDismissBackgroundTabToastOnActivate(action_tab_id_, tab_id)) {
    Dismiss();
  }
}

void ZanToastWidget::DismissIfActionTabRemoved(int tab_id) {
  if (ShouldDismissBackgroundTabToastOnRemove(action_tab_id_, tab_id)) {
    Dismiss();
  }
}

void ZanToastWidget::DismissDrmRetryIfTabNotIn(
    const std::vector<int>& visible_tab_ids) {
  const bool still_visible =
      action_tab_id_.has_value() &&
      std::find(visible_tab_ids.begin(), visible_tab_ids.end(),
                *action_tab_id_) != visible_tab_ids.end();
  if (ShouldDismissDrmRetryToastWhenNotVisible(action_kind_, action_tab_id_,
                                               still_visible)) {
    Dismiss();
  }
}

void ZanToastWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == anchor_widget_) {
    Dismiss();
    return;
  }
  if (widget == widget_.get()) {
    // Never synchronously CloseNow()/reset() widget_ while inside its own
    // HandleWidgetDestroying() observer notification stack (matches
    // ZanOverlayWidget::OnWidgetDestroying).
    ++show_generation_;
    dismiss_timer_.Stop();
    action_kind_.clear();
    action_tab_id_.reset();
    on_action_.Reset();
    widget_accept_events_ = false;
    if (anchor_widget_) {
      anchor_widget_->RemoveObserver(this);
      anchor_widget_ = nullptr;
    }
    widget->RemoveObserver(this);
    DetachInvarSurface();
    invar_host_ = nullptr;
    last_pad_dip_ = -1;
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

void ZanToastWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                           const gfx::Rect& /*new_bounds*/) {
  if (widget == anchor_widget_ && widget_ && widget_->IsVisible()) {
    if (!Reposition()) {
      Dismiss();
    }
  }
}

bool ZanToastWidget::Reposition() {
  if (!anchor_widget_ || !widget_ || !invar_host_) {
    return false;
  }
  const gfx::Rect anchor = anchor_widget_->GetClientAreaBoundsInScreen();
  const ToastBounds b = ComputeToastBoundsInScreen(
      anchor.x(), anchor.y(), anchor.width(), anchor.height(),
      EstimateToastPillWidthDip(message_, action_kind_), top_inset_dip_,
      align_left_);
  if (b.widget_w <= 0 || b.widget_h <= 0) {
    return false;
  }
  widget_->SetBounds(gfx::Rect(b.widget_x, b.widget_y, b.widget_w, b.widget_h));
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (widget_->IsVisible() && owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    widget_->LayoutRootViewIfNecessary();
    SyncRemoteLayer(owner_, invar_surface_id_, invar_host_, 0);
  }
#endif
  if (b.pill_x != last_pad_dip_) {
    last_pad_dip_ = b.pill_x;
    PushToastSnapshot(b.pill_x);
  }
  ZanInvarLoader* loader = owner_;
  if (invar_attached_ && invar_surface_id_ > 0 && loader->is_loaded()) {
    void* nv = loader->native_view()(invar_surface_id_);
    if (nv) {
      SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
    }
  }
  return true;
}

}  // namespace zan
