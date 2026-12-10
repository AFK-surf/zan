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
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

std::vector<ZanToastWidget*>& ActiveToasts() {
  static base::NoDestructor<std::vector<ZanToastWidget*>> active;
  return *active;
}

const ZanInvarHostVtable& GetToastInvarVtable() {
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable),
      0u,
      /*invoke_json=*/nullptr,
      /*set_drag_rects=*/nullptr,
      /*on_unhandled_key=*/nullptr,
  };
  return kVtable;
}

}  // namespace

ZanToastWidget::ZanToastWidget() = default;

ZanToastWidget::~ZanToastWidget() {
  Dismiss();
}

void ZanToastWidget::RegisterActiveToast() {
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
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (invar_attached_ && invar_host_) {
    void* nv = (invar_surface_id_ > 0 && loader->is_loaded())
                   ? loader->native_view()(invar_surface_id_)
                   : nullptr;
    DetachInvarNativeViewPlatform(invar_host_, nv);
    invar_attached_ = false;
  }
  if (invar_surface_id_ > 0) {
    if (loader->is_loaded()) {
      loader->detach()(invar_surface_id_);
    }
    invar_surface_id_ = -1;
  }
}

void ZanToastWidget::Show(views::Widget* anchor_widget,
                          const std::string& message,
                          std::optional<uint32_t> space_frame_argb,
                          int top_inset_dip) {
  if (!anchor_widget || anchor_widget->IsClosed() || message.empty()) {
    return;
  }
  const gfx::Rect initial_anchor = anchor_widget->GetClientAreaBoundsInScreen();
  if (initial_anchor.width() <= 0 || initial_anchor.height() <= 0) {
    Dismiss();
    return;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!IsInvarUiEnabled() || !loader->EnsureLoaded() || !loader->is_loaded()) {
    return;
  }
  if (anchor_widget_ != anchor_widget) {
    Dismiss();
    anchor_widget_ = anchor_widget;
    anchor_widget_->AddObserver(this);
  }
  message_ = message;
  space_frame_argb_ = space_frame_argb;
  top_inset_dip_ = std::max(0, top_inset_dip);
  last_pad_dip_ = -1;

  if (!widget_) {
    widget_ = std::make_unique<views::Widget>();
    views::Widget::InitParams params(
        views::Widget::InitParams::CLIENT_OWNS_WIDGET,
        views::Widget::InitParams::TYPE_POPUP);
    params.parent = anchor_widget_->GetNativeView();
    params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
    params.activatable = views::Widget::InitParams::Activatable::kNo;
    params.accept_events = false;
#if BUILDFLAG(IS_WIN)
    params.dont_show_in_taskbar = true;
#endif
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
    params.name = "ZanToastWidget";
    widget_->Init(std::move(params));
    widget_->AddObserver(this);
    invar_host_ =
        widget_->SetContentsView(std::make_unique<views::NativeViewHost>());
  }

  if (invar_surface_id_ <= 0) {
    constexpr char kKind[] = "toast";
    invar_surface_id_ = loader->attach()(
        kKind, static_cast<uint32_t>(sizeof(kKind) - 1), /*clear_bg=*/1,
        &GetToastInvarVtable(), this);
    while (invar_surface_id_ <= 0 &&
           ZanOverlayWidget::ReclaimOneHiddenOverlay()) {
      invar_surface_id_ = loader->attach()(
          kKind, static_cast<uint32_t>(sizeof(kKind) - 1), /*clear_bg=*/1,
          &GetToastInvarVtable(), this);
    }
    if (invar_surface_id_ <= 0) {
      Dismiss();
      return;
    }
    RegisterActiveToast();
  }
  if (!invar_attached_ && invar_host_) {
    void* nv = loader->native_view()(invar_surface_id_);
    if (!nv ||
        !AttachInvarNativeViewPlatform(invar_host_, nv,
                                       /*forward_browser_shortcuts=*/false,
                                       /*vsync_surface_key=*/0)) {
      Dismiss();
      return;
    }
    invar_attached_ = true;
#if BUILDFLAG(IS_WIN)
    HWND child = static_cast<HWND>(nv);
    if (child && ::IsWindow(child)) {
      const LONG_PTR ex = ::GetWindowLongPtrW(child, GWL_EXSTYLE);
      ::SetWindowLongPtrW(child, GWL_EXSTYLE,
                          ex | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
      ::EnableWindow(child, FALSE);
    }
#endif
  }

  if (!Reposition()) {
    Dismiss();
    return;
  }
  widget_->ShowInactive();
  if (invar_attached_ && invar_host_ && invar_surface_id_ > 0 &&
      loader->is_loaded()) {
    void* nv = loader->native_view()(invar_surface_id_);
    if (nv) {
      SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
    }
  }

  dismiss_timer_.Start(FROM_HERE, base::Milliseconds(kZanToastDurationMs),
                       base::BindOnce(&ZanToastWidget::Dismiss,
                                      base::Unretained(this)));
}

void ZanToastWidget::PushToastSnapshot(int pad_dip) {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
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
  dismiss_timer_.Stop();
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

void ZanToastWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == anchor_widget_) {
    Dismiss();
    return;
  }
  if (widget == widget_.get()) {
    // Never synchronously CloseNow()/reset() widget_ while inside its own
    // HandleWidgetDestroying() observer notification stack (matches
    // ZanOverlayWidget::OnWidgetDestroying).
    dismiss_timer_.Stop();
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
      EstimateToastPillWidthDip(message_), top_inset_dip_,
      base::i18n::IsRTL());
  if (b.widget_w <= 0 || b.widget_h <= 0) {
    return false;
  }
  widget_->SetBounds(gfx::Rect(b.widget_x, b.widget_y, b.widget_w, b.widget_h));
  if (b.pill_x != last_pad_dip_) {
    last_pad_dip_ = b.pill_x;
    PushToastSnapshot(b.pill_x);
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (invar_attached_ && invar_surface_id_ > 0 && loader->is_loaded()) {
    void* nv = loader->native_view()(invar_surface_id_);
    if (nv) {
      SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
    }
  }
  return true;
}

}  // namespace zan
