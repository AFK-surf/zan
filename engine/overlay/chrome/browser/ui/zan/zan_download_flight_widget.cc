#include "chrome/browser/ui/zan/zan_download_flight_widget.h"

#include <optional>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/task/sequenced_task_runner.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/events/event.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#elif BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif

namespace zan {

namespace {

constexpr char kKind[] = "download_flight";

ZanInvarLoader* FlightLoader() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface(kKind);
#else
  return ZanInvarLoader::Get();
#endif
}

// The docked tile's popup content. The surface over it lets the pointer
// through on both platforms, so the press and the hover are Views' own.
class DockHost : public views::NativeViewHost {
 public:
  explicit DockHost(base::WeakPtr<ZanDownloadFlightWidget> owner)
      : owner_(std::move(owner)) {}
  DockHost(const DockHost&) = delete;
  DockHost& operator=(const DockHost&) = delete;
  ~DockHost() override = default;

  ui::Cursor GetCursor(const ui::MouseEvent& event) override {
    return ui::Cursor(OnTile(event) ? ui::mojom::CursorType::kHand
                                    : ui::mojom::CursorType::kPointer);
  }
  void OnMouseEntered(const ui::MouseEvent& event) override {
    OnMouseMoved(event);
  }
  void OnMouseMoved(const ui::MouseEvent& event) override {
    if (owner_) owner_->OnDockHover(OnTile(event));
  }
  void OnMouseExited(const ui::MouseEvent& /*event*/) override {
    if (owner_) owner_->OnDockHover(false);
  }
  bool OnMousePressed(const ui::MouseEvent& event) override {
    return event.IsOnlyLeftMouseButton() && OnTile(event);
  }
  void OnMouseReleased(const ui::MouseEvent& event) override {
    if (OnTile(event)) owner_->OnDockClick();
  }

 private:
  // The room around the tile, for its shadow and the window's edge, is no button.
  bool OnTile(const ui::MouseEvent& event) const {
    return owner_ && owner_->IsOnDockTile(event.location());
  }

  base::WeakPtr<ZanDownloadFlightWidget> owner_;
};

}  // namespace

// static
bool ZanDownloadFlightWidget::IsAvailable() {
  if (!IsDownloadFlightEnabled()) return false;
  auto* loader = FlightLoader();
  return loader->EnsureLoaded() && loader->attach_ex() &&
         loader->HasCapability(ZAN_INVAR_CAP_DOWNLOAD_FLIGHT) &&
         loader->HasCapability(ZAN_INVAR_CAP_DOWNLOAD_HOLD);
}

ZanDownloadFlightWidget::ZanDownloadFlightWidget(
    views::Widget* parent,
    base::RepeatingClosure on_click)
    : parent_(parent), on_click_(std::move(on_click)) {
  if (parent_) parent_->AddObserver(this);
}

ZanDownloadFlightWidget::~ZanDownloadFlightWidget() {
  if (parent_) parent_->RemoveObserver(this);
  End();
}

bool ZanDownloadFlightWidget::Attach(const gfx::Rect& bounds) {
  if (!parent_ || parent_->IsClosed() || !IsAvailable()) return false;
  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_POPUP);
  params.parent = parent_->GetNativeView();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kNo;
  params.accept_events = !on_click_.is_null();
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  params.bounds = bounds;
  params.name = "ZanDownloadFlightWidget";
#if BUILDFLAG(IS_WIN)
  params.dont_show_in_taskbar = true;
#endif
  widget_->Init(std::move(params));
  widget_->SetVisibilityChangedAnimationsEnabled(false);
  widget_->AddObserver(this);
  std::unique_ptr<views::NativeViewHost> host;
  if (on_click_.is_null()) {
    host = std::make_unique<views::NativeViewHost>();
  } else {
    host = std::make_unique<DockHost>(weak_factory_.GetWeakPtr());
  }
  host_ = widget_->SetContentsView(std::move(host));

  static const ZanInvarHostVtable vtable = {sizeof(ZanInvarHostVtable), 0u,
                                            nullptr, nullptr, nullptr};
  owner_ = FlightLoader();
  surface_id_ = owner_->attach_ex()(
      kKind, static_cast<uint32_t>(sizeof(kKind) - 1), /*clear_bg=*/1,
      ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH, &vtable,
      /*host_ctx=*/nullptr);
  void* nv = surface_id_ > 0 ? owner_->native_view()(surface_id_) : nullptr;
  // (the rail's mount lets a click through the popup itself, on Windows)
  if (!nv || !(on_click_.is_null()
                   ? MountPeekRailViewPlatform(host_, nv)
                   : AttachInvarNativeViewPlatform(
                         host_, nv, /*forward_browser_shortcuts=*/false,
                         /*vsync_surface_key=*/0))) {
    if (surface_id_ > 0) owner_->detach()(surface_id_);
    owner_ = nullptr;
    surface_id_ = -1;
    End();
    return false;
  }
  view_ = reinterpret_cast<uintptr_t>(nv);
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this),
                                          widget_.get());
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
        base::BindRepeating(&ZanDownloadFlightWidget::OnWinRemoteFallback,
                            weak_factory_.GetWeakPtr()));
  }
#endif
  return true;
}

void ZanDownloadFlightWidget::Present() {
  // Shown before the push (as the drag card): a hidden popup may never present.
  widget_->ShowInactive();
  void* nv = owner_->native_view()(surface_id_);
  SyncInvarNativeViewBoundsPlatform(host_, nv);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    widget_->LayoutRootViewIfNecessary();
    SyncRemoteLayer(owner_, surface_id_, host_, 0);
  }
#endif
}

void ZanDownloadFlightWidget::Push(const char* key, base::DictValue value) {
  base::DictValue root;
  root.Set(key, std::move(value));
  if (std::optional<std::string> payload = base::WriteJson(root)) {
    owner_->push_snapshot()(surface_id_, payload->data(),
                            static_cast<uint32_t>(payload->size()));
  }
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
}

bool ZanDownloadFlightWidget::Fly(const DownloadFlightPlan& plan,
                                  uint32_t fill,
                                  uint32_t ink) {
  const base::TimeTicks now = base::TimeTicks::Now();
  if (surface_id_ > 0 &&
      now - started_ < base::Milliseconds(kDownloadFlightBusyMs)) {
    return true;
  }
  End();
  if (!Attach(gfx::Rect(plan.x, plan.y, plan.w, plan.h))) return false;
  Present();
  base::DictValue flight;
  flight.Set("fromX", plan.from.x);
  flight.Set("fromY", plan.from.y);
  flight.Set("viaX", plan.via.x);
  flight.Set("viaY", plan.via.y);
  flight.Set("toX", plan.to.x);
  flight.Set("toY", plan.to.y);
  flight.Set("ms", plan.ms);
  flight.Set("fill", static_cast<double>(fill));
  flight.Set("ink", static_cast<double>(ink));
  Push("downloadFlight", std::move(flight));
  started_ = now;
  After(kDownloadFlightLifeMs, &ZanDownloadFlightWidget::End);
  return true;
}

void ZanDownloadFlightWidget::After(int64_t ms,
                                    void (ZanDownloadFlightWidget::*then)()) {
  end_timer_.Start(FROM_HERE, base::Milliseconds(ms),
                   base::BindOnce(then, weak_factory_.GetWeakPtr()));
}

void ZanDownloadFlightWidget::DetachSurface() {
  if (surface_id_ > 0) {
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
    ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
    void* nv = owner_ && owner_->is_loaded()
                   ? owner_->native_view()(surface_id_)
                   : nullptr;
    // (the id may name another surface's view once Invar closed ours)
    if (nv && reinterpret_cast<uintptr_t>(nv) == view_) {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
      SyncRemoteLayer(owner_, surface_id_, nullptr, 0);
#endif
    } else {
      nv = nullptr;
    }
    if (on_click_.is_null()) {
      UnmountPeekRailViewPlatform(host_, nv);
    } else {
      DetachInvarNativeViewPlatform(host_, nv);
    }
    if (nv) owner_->detach()(surface_id_);
  }
  owner_ = nullptr;
  surface_id_ = -1;
  view_ = 0;
}

void ZanDownloadFlightWidget::End() {
  end_timer_.Stop();
  dock_ = {};
  if (widget_) {
    widget_->RemoveObserver(this);
    if (!widget_->IsClosed() && widget_->IsVisible()) widget_->Hide();
  }
  DetachSurface();
  host_ = nullptr;
  if (widget_) {
    if (!widget_->IsClosed()) widget_->CloseNow();
    widget_.reset();
  }
}

bool ZanDownloadFlightWidget::Dock(const gfx::Rect& bounds,
                                   bool at_right,
                                   uint32_t fill,
                                   uint32_t ink) {
  if (surface_id_ <= 0) {
    End();
    if (!Attach(bounds)) return false;
    Present();
  }
  dock_ = {true, dock_.hover, at_right, fill, ink};
  PushDock();
  if (!dock_.hover) {
    After(kDownloadDockStayMs, &ZanDownloadFlightWidget::RetractDock);
  }
  return true;
}

void ZanDownloadFlightWidget::PushDock() {
  base::DictValue dock;
  dock.Set("out", dock_.out);
  dock.Set("hover", dock_.hover);
  dock.Set("atRight", dock_.at_right);
  dock.Set("fill", static_cast<double>(dock_.fill));
  dock.Set("ink", static_cast<double>(dock_.ink));
  Push("downloadDock", std::move(dock));
}

void ZanDownloadFlightWidget::RetractDock() {
  dock_.out = false;
  PushDock();
  After(kDownloadDockSlideMs, &ZanDownloadFlightWidget::End);
}

bool ZanDownloadFlightWidget::IsOnDockTile(const gfx::Point& point) const {
  const double side =
      kDownloadDockGapDip + kDownloadDockTileDip + kDownloadDockRoomDip;
  const FlightRect tile =
      DownloadDockTile({0.0, 0.0, side, side}, dock_.at_right);
  return point.x() >= tile.x && point.x() < tile.x + tile.w &&
         point.y() >= tile.y && point.y() < tile.y + tile.h;
}

void ZanDownloadFlightWidget::OnDockHover(bool inside) {
  if (surface_id_ <= 0 || dock_.hover == inside) return;
  dock_.hover = inside;
  // (reached while it slides back: out again)
  dock_.out = dock_.out || inside;
  PushDock();
  end_timer_.Stop();
  if (!inside) {
    After(kDownloadDockLeaveMs, &ZanDownloadFlightWidget::RetractDock);
  }
}

void ZanDownloadFlightWidget::OnDockClick() {
  // Posted: the popup goes, and never inside its own mouse event.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanDownloadFlightWidget::RunClick,
                                weak_factory_.GetWeakPtr()));
}

void ZanDownloadFlightWidget::RunClick() {
  if (surface_id_ <= 0) return;
  End();
  on_click_.Run();
}

void ZanDownloadFlightWidget::OnWidgetBoundsChanged(
    views::Widget* widget,
    const gfx::Rect& /*new_bounds*/) {
  // (placed for the window as it was)
  if (widget == parent_ && surface_id_ > 0) End();
}

#if BUILDFLAG(IS_WIN)
void ZanDownloadFlightWidget::OnWinRemoteFallback() {
  if (surface_id_ > 0 && owner_ && owner_ != ZanInvarLoader::Get()) End();
}
#endif

void ZanDownloadFlightWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == parent_) {
    End();
    parent_->RemoveObserver(this);
    parent_ = nullptr;
    return;
  }
  if (widget == widget_.get()) {
    // Never closed or deleted inside its own destruction notice.
    end_timer_.Stop();
    widget->RemoveObserver(this);
    DetachSurface();
    host_ = nullptr;
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

}  // namespace zan
