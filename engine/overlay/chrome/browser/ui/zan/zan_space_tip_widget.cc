#include "chrome/browser/ui/zan/zan_space_tip_widget.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#elif BUILDFLAG(IS_WIN)
#include <windows.h>

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {

constexpr char kSpaceTipKind[] = "space_tip";

std::vector<ZanSpaceTipWidget*>& ActiveSpaceTips() {
  static base::NoDestructor<std::vector<ZanSpaceTipWidget*>> list;
  return *list;
}

void OnSpaceTipInvokeNoop(void*, uint64_t, const char*, uint32_t, const char*,
                          uint32_t) {}

const ZanInvarHostVtable& GetSpaceTipVtable() {
  static const ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable),
      0u,
      &OnSpaceTipInvokeNoop,
      /*set_drag_rects=*/nullptr,
      /*on_unhandled_key=*/nullptr,
  };
  return kVtable;
}

ZanInvarLoader* LoaderForSpaceTip() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface(kSpaceTipKind);
#else
  return ZanInvarLoader::Get();
#endif
}

}  // namespace

// static
bool ZanSpaceTipWidget::IsAvailable() {
  if (!IsInvarUiEnabled()) {
    return false;
  }
  auto* loader = LoaderForSpaceTip();
  if (!loader || !loader->EnsureLoaded() || !loader->is_loaded()) {
    return false;
  }
  return ShouldUseSpaceTipPopup(/*shell_enabled=*/true, loader->capabilities(),
                                ZAN_INVAR_CAP_SPACE_TIP);
}

// static
bool ZanSpaceTipWidget::ReclaimOneHidden() {
  auto& list = ActiveSpaceTips();
  for (ZanSpaceTipWidget* tip : list) {
    if (tip && !tip->visible_ && tip->invar_surface_id_ > 0) {
      tip->Destroy();
      return true;
    }
  }
  return false;
}

ZanSpaceTipWidget::ZanSpaceTipWidget() = default;

ZanSpaceTipWidget::~ZanSpaceTipWidget() {
  Destroy();
}

void ZanSpaceTipWidget::RegisterInstance() {
  auto& list = ActiveSpaceTips();
  if (std::find(list.begin(), list.end(), this) == list.end()) {
    list.push_back(this);
  }
}

void ZanSpaceTipWidget::UnregisterInstance() {
  auto& list = ActiveSpaceTips();
  list.erase(std::remove(list.begin(), list.end(), this), list.end());
}

void ZanSpaceTipWidget::DetachInvarSurface() {
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
#endif
  ZanInvarLoader* loader = owner_;
  if (invar_attached_ && invar_host_) {
    void* nv = (invar_surface_id_ > 0 && loader && loader->is_loaded())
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
    if (loader && loader->is_loaded()) {
      loader->detach()(invar_surface_id_);
    }
    invar_surface_id_ = -1;
  }
  owner_ = nullptr;
  last_snapshot_json_.clear();
}

bool ZanSpaceTipWidget::PushSnapshotJson(const std::string& json) {
  if (invar_surface_id_ <= 0 || !owner_ || !owner_->is_loaded()) {
    return false;
  }
  if (json == last_snapshot_json_) {
    return true;
  }
  last_snapshot_json_ = json;
  owner_->push_snapshot()(invar_surface_id_, json.data(),
                          static_cast<uint32_t>(json.size()));
  return true;
}

bool ZanSpaceTipWidget::Show(views::Widget* anchor_widget,
                             const gfx::Rect& anchor_screen,
                             const gfx::Rect& work_area_screen,
                             const std::string& name,
                             const std::string& profile,
                             const std::vector<std::string>& caps,
                             bool dark,
                             int max_card_w,
                             bool prefer_top,
                             const std::string& tip_key) {
  if (!anchor_widget || anchor_widget->IsClosed() || name.empty() ||
      !IsAvailable()) {
    Hide();
    return false;
  }

  const SpaceTipPlacement place = ComputeSpaceTipPlacement(
      SpaceTipRect{anchor_screen.x(), anchor_screen.y(), anchor_screen.width(),
                   anchor_screen.height()},
      SpaceTipRect{work_area_screen.x(), work_area_screen.y(),
                   work_area_screen.width(), work_area_screen.height()},
      max_card_w, prefer_top);
  if (!place.valid()) {
    Hide();
    return false;
  }

  auto* loader = LoaderForSpaceTip();
  if (!loader || !loader->EnsureLoaded() || !loader->is_loaded()) {
    Hide();
    return false;
  }

  if (anchor_widget_ != anchor_widget) {
    Destroy();
    anchor_widget_ = anchor_widget;
    anchor_widget_->AddObserver(this);
  }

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
    params.name = "ZanSpaceTipWidget";
    widget_->Init(std::move(params));
    widget_->AddObserver(this);
    invar_host_ =
        widget_->SetContentsView(std::make_unique<views::NativeViewHost>());
  }

  if (invar_surface_id_ > 0 && owner_ != loader) {
    DetachInvarSurface();
  }
  if (invar_surface_id_ <= 0) {
    owner_ = loader;
    const auto& vtable = GetSpaceTipVtable();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    if (loader == ZanInvarLoader::RemoteIfLoaded() && loader->attach_ex()) {
      constexpr int kFlags =
          ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH;
      do {
        invar_surface_id_ = loader->attach_ex()(
            kSpaceTipKind, sizeof(kSpaceTipKind) - 1, /*clear_bg=*/1, kFlags,
            &vtable, this);
      } while (invar_surface_id_ <= 0 &&
               (ZanOverlayWidget::ReclaimHiddenFor(loader) ||
                ReclaimOneHidden()));
    } else
#endif
    {
      do {
        invar_surface_id_ = loader->attach()(
            kSpaceTipKind, sizeof(kSpaceTipKind) - 1, /*clear_bg=*/1, &vtable,
            this);
      } while (invar_surface_id_ <= 0 &&
               (ZanOverlayWidget::ReclaimOneHiddenOverlay() ||
                ReclaimOneHidden()));
    }
    if (invar_surface_id_ <= 0) {
      Destroy();
      return false;
    }
    RegisterInstance();
#if BUILDFLAG(IS_WIN)
    if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
      remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
          base::BindRepeating(&ZanSpaceTipWidget::OnWinRemoteFallback,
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
      Destroy();
      return false;
    }
    invar_attached_ = true;
#if BUILDFLAG(IS_WIN)
    if (!IsWinRemoteNativeHandle(nv)) {
      HWND child = static_cast<HWND>(nv);
      if (child && ::IsWindow(child)) {
        const LONG_PTR ex = ::GetWindowLongPtrW(child, GWL_EXSTYLE);
        ::SetWindowLongPtrW(child, GWL_EXSTYLE,
                            ex | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
        ::EnableWindow(child, FALSE);
      }
    }
#endif
  }

  const gfx::Rect bounds(place.popup_screen.x, place.popup_screen.y,
                         place.popup_screen.w, place.popup_screen.h);
  if (bounds != last_bounds_) {
    last_bounds_ = bounds;
    widget_->SetBounds(bounds);
  }

  base::ListValue caps_list;
  for (const auto& c : caps) {
    caps_list.Append(c);
  }
  base::DictValue tip;
  tip.Set("visible", true);
  tip.Set("name", name);
  tip.Set("profile", profile);
  tip.Set("caps", std::move(caps_list));
  tip.Set("dark", dark);
  tip.Set("pad", place.pad);
  tip.Set("maxCardW", place.max_card_w);
  tip.Set("anchorX", place.anchor_in_popup_x);
  tip.Set("anchorW", place.anchor_in_popup_w);
  tip.Set("placeAbove", place.place_above);
  tip.Set("key", tip_key);

  base::DictValue root;
  root.Set("spaceTip", std::move(tip));
  if (auto encoded = base::WriteJson(root)) {
    PushSnapshotJson(*encoded);
  }

  visible_ = true;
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
  return true;
}

#if BUILDFLAG(IS_WIN)
void ZanSpaceTipWidget::OnWinRemoteFallback() {
  remote_fallback_sub_ = {};
  if (invar_surface_id_ > 0 && owner_ && owner_ != ZanInvarLoader::Get()) {
    Destroy();
  }
}
#endif

void ZanSpaceTipWidget::Hide() {
  if (!visible_) {
    return;
  }
  visible_ = false;
  PushSnapshotJson("{\"spaceTip\":{\"visible\":false}}");
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (invar_surface_id_ > 0 && owner_) {
    ParkRemoteLayer(owner_, invar_surface_id_);
  }
#endif
  if (widget_ && !widget_->IsClosed()) {
    widget_->Hide();
  }
}

void ZanSpaceTipWidget::Destroy() {
  visible_ = false;
  UnregisterInstance();
  DetachInvarSurface();
  invar_host_ = nullptr;
  last_bounds_ = gfx::Rect();
  if (widget_) {
    widget_->RemoveObserver(this);
    if (!widget_->IsClosed()) {
      widget_->CloseNow();
    }
    widget_.reset();
  }
  if (anchor_widget_) {
    anchor_widget_->RemoveObserver(this);
    anchor_widget_ = nullptr;
  }
}

void ZanSpaceTipWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == anchor_widget_) {
    Destroy();
    return;
  }
  if (widget == widget_.get()) {
    // Never synchronously CloseNow()/reset() widget_ while inside its own
    // HandleWidgetDestroying() observer notification stack (matches
    // ZanToastWidget::OnWidgetDestroying).
    visible_ = false;
    UnregisterInstance();
    if (anchor_widget_) {
      anchor_widget_->RemoveObserver(this);
      anchor_widget_ = nullptr;
    }
    widget->RemoveObserver(this);
    DetachInvarSurface();
    invar_host_ = nullptr;
    last_bounds_ = gfx::Rect();
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

void ZanSpaceTipWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                              const gfx::Rect& /*new_bounds*/) {
  if (widget == anchor_widget_) {
    Hide();
  }
}

void ZanSpaceTipWidget::OnWidgetVisibilityChanged(views::Widget* widget,
                                                  bool visible) {
  if (widget == anchor_widget_ && !visible) {
    Hide();
  }
}

}  // namespace zan
