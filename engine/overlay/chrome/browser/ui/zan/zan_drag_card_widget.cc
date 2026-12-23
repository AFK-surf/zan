#include "chrome/browser/ui/zan/zan_drag_card_widget.h"

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#elif BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif
#if BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif

namespace zan {

namespace {

constexpr char kKind[] = "drag_card";
// The largest card (upright height, sideways width) with shell_ui's
// DRAG_CARD_ROOM round it for its shadow.
constexpr int kCardRoom = 18;
constexpr int kPopupW = static_cast<int>(kDragCardLandscapeW) + 2 * kCardRoom;
constexpr int kPopupH = static_cast<int>(kDragCardPortraitH) + 2 * kCardRoom;

ZanInvarLoader* CardLoader() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface(kKind);
#else
  return ZanInvarLoader::Get();
#endif
}

}  // namespace

// static
bool ZanDragCardWidget::IsAvailable() {
  if (!IsInvarUiEnabled()) {
    return false;
  }
  auto* loader = CardLoader();
  if (!loader->EnsureLoaded() || !loader->attach_ex()) {
    return false;
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (loader == ZanInvarLoader::RemoteIfLoaded()) {
    return true;
  }
#endif
  return loader->HasCapability(ZAN_INVAR_CAP_DRAG_CARD);
}

ZanDragCardWidget::ZanDragCardWidget(views::Widget* parent) : parent_(parent) {
  if (parent_) {
    parent_->AddObserver(this);
  }
}

ZanDragCardWidget::~ZanDragCardWidget() {
  if (parent_) {
    parent_->RemoveObserver(this);
  }
  End();
  if (widget_) {
    widget_->RemoveObserver(this);
    if (!widget_->IsClosed()) {
      widget_->CloseNow();
    }
    widget_.reset();
  }
}

void* ZanDragCardWidget::ViewOfId() const {
  return surface_id_ > 0 && owner_ && owner_->is_loaded()
             ? owner_->native_view()(surface_id_)
             : nullptr;
}

bool ZanDragCardWidget::Owns() const {
  void* nv = ViewOfId();
  return nv && reinterpret_cast<uintptr_t>(nv) == view_ &&
         PeekRailViewMountedPlatform(host_, nv);
}

bool ZanDragCardWidget::Attach() {
  if (!parent_ || parent_->IsClosed() || !IsAvailable()) {
    return false;
  }
  if (widget_ && (widget_->IsClosed() || !host_)) {
    widget_->RemoveObserver(this);
    widget_.reset();  // its native window went: a new popup
  }
  if (!widget_) {
    widget_ = std::make_unique<views::Widget>();
    views::Widget::InitParams params(
        views::Widget::InitParams::CLIENT_OWNS_WIDGET,
        views::Widget::InitParams::TYPE_POPUP);
    params.parent = parent_->GetNativeView();
    params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
    params.activatable = views::Widget::InitParams::Activatable::kNo;
    params.accept_events = false;
    params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
    params.bounds = gfx::Rect(0, 0, kPopupW, kPopupH);
    params.name = "ZanDragCardWidget";
#if BUILDFLAG(IS_WIN)
    params.dont_show_in_taskbar = true;
#endif
    widget_->Init(std::move(params));
    widget_->SetVisibilityChangedAnimationsEnabled(false);
    widget_->AddObserver(this);
    host_ = widget_->SetContentsView(std::make_unique<views::NativeViewHost>());
  }
  static const ZanInvarHostVtable vtable = {sizeof(ZanInvarHostVtable), 0u,
                                            nullptr, nullptr, nullptr};
  owner_ = CardLoader();
  surface_id_ = owner_->attach_ex()(
      kKind, static_cast<uint32_t>(sizeof(kKind) - 1), /*clear_bg=*/1,
      ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH,
      &vtable, /*host_ctx=*/nullptr);
  void* nv = ViewOfId();
  if (!nv || !MountPeekRailViewPlatform(host_, nv)) {
    if (surface_id_ > 0) {
      owner_->detach()(surface_id_);
    }
    owner_ = nullptr;
    surface_id_ = -1;
    return false;
  }
  view_ = reinterpret_cast<uintptr_t>(nv);
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this),
                                          widget_.get());
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
        base::BindRepeating(&ZanDragCardWidget::OnWinRemoteFallback,
                            weak_factory_.GetWeakPtr()));
  }
#endif
  return true;
}

gfx::NativeWindow ZanDragCardWidget::GetNativeWindow() const {
  return widget_ && !widget_->IsClosed() && widget_->IsVisible()
             ? widget_->GetNativeWindow()
             : gfx::NativeWindow();
}

bool ZanDragCardWidget::Prewarm() {
  if (surface_id_ > 0) {
    return Owns() || Attach();
  }
  return Attach();
}

bool ZanDragCardWidget::IsPresented() const {
  if (!widget_ || widget_->IsClosed() || !widget_->IsVisible() ||
      surface_id_ <= 0 || !owner_) {
    return false;
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    return presented_ ||
           (watching_ && RemoteLayerPresented(owner_, surface_id_));
  }
#endif
  return presented_;
}

void ZanDragCardWidget::OnRemotePresented() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (owner_ && owner_ == ZanInvarLoader::RemoteIfLoaded() &&
      surface_id_ > 0 && RemoteLayerPresented(owner_, surface_id_)) {
    presented_ = true;
  }
#endif
}

bool ZanDragCardWidget::Show(const gfx::Point& cursor,
                             const base::DictValue& card,
                             const DragThumbnail& thumbnail) {
  if (surface_id_ <= 0 && !Attach()) {
    return false;
  }
  const DragCardRowGeometry row_geom{
      card.FindDouble("rowW").value_or(0.0),
      card.FindDouble("rowH").value_or(0.0),
      card.FindDouble("grabX").value_or(0.0),
      card.FindDouble("grabY").value_or(0.0),
  };
  const DragCardPopupBounds planned = PlanDragCardPopupBounds(
      {static_cast<double>(cursor.x()), static_cast<double>(cursor.y())},
      row_geom, kCardRoom);
  const gfx::Rect bounds(planned.x, planned.y, planned.w, planned.h);
  bool placed = false;
  if (widget_->GetWindowBoundsInScreen() != bounds) {
    widget_->SetBounds(bounds);
    placed = true;
  }
  // Shown before the first push (as Peek's rail): a hidden popup may never
  // present a frame.
  const bool first_show = !widget_->IsVisible();
  if (first_show) {
    watching_ = false;
    presented_ = false;
    widget_->ShowInactive();
    placed = true;
  }
  if (!Owns()) {
    End();  // Invar closed it, or gave the id to another
    return false;
  }
  if (placed) {
    // Only once the popup is drawn: on Windows a host not drawn hides Invar's
    // child window (and a move to another display rescales it).
    SyncInvarNativeViewBoundsPlatform(host_, ViewOfId());
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    // The card-sized layer follows the popup. Moving it does not rebind
    // the texture. A display change wakes the host via the native view.
    if (first_show && owner_ == ZanInvarLoader::RemoteIfLoaded()) {
      widget_->LayoutRootViewIfNecessary();
      SyncRemoteLayer(owner_, surface_id_, host_, 0);
    }
#endif
#if BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
  }
  // Pointer motion alone must not reserialize a 64 KiB data URL.
  const bool card_changed =
      !(last_card_ && *last_card_ == card && last_thumbnail_ == thumbnail);
  if (card_changed) {
    base::DictValue snapshot = card.Clone();
    snapshot.Set("thumbnailDataUrl", thumbnail.data_url);
    snapshot.Set("thumbnailWidth", thumbnail.data_url.empty() ? 0 : thumbnail.width);
    snapshot.Set("thumbnailHeight", thumbnail.data_url.empty() ? 0 : thumbnail.height);
    base::DictValue root;
    root.Set("dragCardOnly", true);
    root.Set("dragCard", std::move(snapshot));
    if (std::optional<std::string> payload = base::WriteJson(root)) {
      last_card_ = card.Clone();
      last_thumbnail_ = thumbnail;
      owner_->push_snapshot()(
          surface_id_, payload->data(), static_cast<uint32_t>(payload->size()));
#if BUILDFLAG(IS_WIN)
      ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
    }
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    if (!watching_) {
      WatchRemotePresentation(
          owner_, surface_id_,
          base::BindRepeating(&ZanDragCardWidget::OnRemotePresented,
                              weak_factory_.GetWeakPtr()));
      watching_ = true;
    }
    if (!presented_ && RemoteLayerPresented(owner_, surface_id_)) {
      presented_ = true;
    }
  } else
#endif
  {
    if (!presented_ && owner_->present_now()) {
      presented_ = owner_->present_now()(surface_id_) != 0;
    }
  }
  return true;
}

void ZanDragCardWidget::End(bool popup_going) {
  watching_ = false;
  presented_ = false;
  if (!popup_going && widget_ && !widget_->IsClosed() && widget_->IsVisible()) {
    widget_->Hide();
  }
  if (surface_id_ > 0) {
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
    ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
    void* nv = ViewOfId();
    bool owns = Owns();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    // The popup can lose its native parent before its destruction callback
    // or during a Windows remote-to-local fallback trip.
    if (owner_ && owner_ != ZanInvarLoader::Get()) {
      owns = nv && reinterpret_cast<uintptr_t>(nv) == view_;
    }
#endif
    if (owns) {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
      SyncRemoteLayer(owner_, surface_id_, nullptr, 0);
#endif
      UnmountPeekRailViewPlatform(host_, nv);
      owner_->detach()(surface_id_);
    } else {
      UnmountPeekRailViewPlatform(host_, nullptr);  // only ours let go of
    }
  }
  owner_ = nullptr;
  surface_id_ = -1;
  view_ = 0;
  last_card_.reset();
  last_thumbnail_ = {};
}

#if BUILDFLAG(IS_WIN)
void ZanDragCardWidget::OnWinRemoteFallback() {
  remote_fallback_sub_ = {};
  if (surface_id_ > 0 && owner_ && owner_ != ZanInvarLoader::Get()) {
    End();
  }
}
#endif

void ZanDragCardWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == parent_) {
    End();
    parent_->RemoveObserver(this);
    parent_ = nullptr;
    return;
  }
  if (widget == widget_.get()) {
    widget->RemoveObserver(this);
    End(/*popup_going=*/true);  // never Hide() a widget being destroyed
    host_ = nullptr;
  }
}

}  // namespace zan
