#include "chrome/browser/ui/zan/zan_peek_rail_widget.h"

#include <optional>
#include <string_view>
#include <utility>

#include "base/containers/flat_map.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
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

constexpr char kKind[] = "peek_rail";

ZanInvarLoader* RailLoader() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface("peek_rail");
#else
  return ZanInvarLoader::Get();
#endif
}

bool IsRemoteRail(ZanInvarLoader* loader) {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return loader == ZanInvarLoader::RemoteIfLoaded();
#else
  return false;
#endif
}

PeekRailTokens& Tokens() {
  static PeekRailTokens tokens;
  return tokens;
}

template <typename K>
using Rails = base::flat_map<K, base::WeakPtr<ZanPeekRailWidget>>;

// The live leases by token: what the library's tells are checked against.
Rails<int32_t>& Leases() {
  static base::NoDestructor<Rails<int32_t>> leases;
  return *leases;
}

// The receipts asked and not told yet, by ticket.
Rails<uint64_t>& Receipts() {
  static base::NoDestructor<Rails<uint64_t>> receipts;
  return *receipts;
}

std::optional<int> LeaseOf(std::string_view params) {
  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(params, base::JSON_PARSE_RFC);
  return dict ? dict->FindInt("lease") : std::nullopt;
}

}  // namespace

// static
bool ZanPeekRailWidget::IsAvailable() {
  if (!IsInvarUiEnabled())
    return false;
  ZanInvarLoader* loader = RailLoader();
  return loader->EnsureLoaded() && loader->is_loaded() &&
         loader->HasCapability(ZAN_INVAR_CAP_PEEK_RAIL) &&
         (IsRemoteRail(loader) ||
          (loader->HasCapability(ZAN_INVAR_CAP_PEEK_ARC_RAIL) &&
           loader->HasPresentedReceipts())) &&
         loader->attach_ex() != nullptr;
}

ZanPeekRailWidget::ZanPeekRailWidget(views::Widget* parent,
                                     base::OnceClosure lost,
                                     base::RepeatingClosure drawn)
    : parent_(parent), lost_(std::move(lost)), drawn_(std::move(drawn)) {}

ZanPeekRailWidget::~ZanPeekRailWidget() {
  if (parent_ && observing_parent_) {
    parent_->RemoveObserver(this);
  }
  EndLease();
  if (widget_) {
    widget_->RemoveObserver(this);
    if (!widget_->IsClosed()) {
      widget_->CloseNow();
    }
    widget_.reset();
  }
}

bool ZanPeekRailWidget::Attach() {
  if (lease_.live()) {
    return true;
  }
  if (!parent_ || !IsAvailable()) {
    return false;
  }
  const int32_t token = Tokens().Next();
  if (token <= 0) {
    return false;  // none left in this process: stock buttons
  }
  if (!observing_parent_) {
    parent_->AddObserver(this);
    observing_parent_ = true;
  }
  ZanInvarLoader* loader = RailLoader();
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
    params.name = "ZanPeekRailWidget";
#if BUILDFLAG(IS_WIN)
    params.dont_show_in_taskbar = true;
#endif
    widget_->Init(std::move(params));
    widget_->SetVisibilityChangedAnimationsEnabled(false);
    widget_->AddObserver(this);
    host_ = widget_->SetContentsView(std::make_unique<views::NativeViewHost>());
  }
  static const ZanInvarHostVtable vtable = {
      sizeof(ZanInvarHostVtable), 0u, &ZanPeekRailWidget::OnInvoke,
      /*set_drag_rects=*/nullptr, /*on_unhandled_key=*/nullptr};
  // The token, not an address: the library hands it back on every tell.
  void* const host_ctx = reinterpret_cast<void*>(static_cast<uintptr_t>(token));
  const uint32_t kind_len = static_cast<uint32_t>(sizeof(kKind) - 1);
  const int32_t embed_flags =
      ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH;
  surface_id_ = loader->attach_ex()(kKind, kind_len, /*clear_bg=*/1,
                                    embed_flags, &vtable, host_ctx);
  while (surface_id_ <= 0 && ZanOverlayWidget::ReclaimHiddenFor(loader)) {
    surface_id_ = loader->attach_ex()(kKind, kind_len, /*clear_bg=*/1,
                                      embed_flags, &vtable, host_ctx);
  }
  owner_ = loader;
  void* nv = ViewOfId();
  if (!nv || !MountPeekRailViewPlatform(host_, nv)) {
    // Never mounted: the id is still this attach's, detached as its own.
    if (surface_id_ > 0) {
      loader->detach()(surface_id_);
    }
    surface_id_ = -1;
    owner_ = nullptr;
    return false;
  }
  lease_.Begin(token, reinterpret_cast<uintptr_t>(nv));
  Leases()[token] = weak_factory_.GetWeakPtr();
  if (!IsRemoteRail(loader))
    loader->set_presented_callback()(&ZanPeekRailWidget::OnPresented);
  // Shown at once (nothing drawn in it yet): a hidden popup may never present
  // a frame, and so never tell one.
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this),
                                          widget_.get());
  if (IsRemoteRail(owner_)) {
    remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
        base::BindRepeating(&ZanPeekRailWidget::OnWinRemoteFallback,
                            weak_factory_.GetWeakPtr()));
  }
#endif
  widget_->SetOpacity(0);
  widget_->ShowInactive();
  return true;
}

void* ZanPeekRailWidget::ViewOfId() const {
  return surface_id_ > 0 && owner_ && owner_->is_loaded()
             ? owner_->native_view()(surface_id_)
             : nullptr;
}

bool ZanPeekRailWidget::drawing() const {
  void* nv = ViewOfId();
  return lease_.Owns(reinterpret_cast<uintptr_t>(nv)) &&
         PeekRailViewMountedPlatform(host_, nv);
}

bool ZanPeekRailWidget::remote() const {
  ZanInvarLoader* loader = owner_;
  return IsRemoteRail(loader ? loader : RailLoader());
}

bool ZanPeekRailWidget::remote_presented() const {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return watching_ && drawing() &&
         RemoteLayerPresented(owner_, surface_id_);
#else
  return false;
#endif
}

void ZanPeekRailWidget::SetBoundsInScreen(const gfx::Rect& bounds) {
  if (!widget_ || widget_->IsClosed() || !drawing()) {
    return;
  }
  if (widget_->GetWindowBoundsInScreen() != bounds) {
    widget_->SetBounds(bounds);
  } else if (widget_->IsVisible()) {
    return;
  }
  if (!widget_->IsVisible()) {
    widget_->ShowInactive();
  }
  // A hidden host leaves the native child hidden, even at the same bounds.
  if (!drawing()) {
    return;
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (remote()) {
    widget_->LayoutRootViewIfNecessary();
    SyncRemoteLayer(owner_, surface_id_, host_, 0);
  }
#endif
  SyncInvarNativeViewBoundsPlatform(host_, ViewOfId());
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
}

void ZanPeekRailWidget::SetOpacity(float opacity) {
  if (widget_) {
    // An alpha-zero NSWindow can be occluded before the compositor submits.
    // The remote popup is transparent until its texture arrives. The stock
    // buttons underneath keep painting until Viz confirms that exact frame.
    widget_->SetOpacity(watching_ ? 1.0f : opacity);
  }
}

void ZanPeekRailWidget::Hide() {
  if (watching_)
    Cancel();
  if (widget_ && !widget_->IsClosed() && widget_->IsVisible()) {
    widget_->SetOpacity(0);
    widget_->Hide();
  }
}

void ZanPeekRailWidget::Push(base::DictValue state, bool shown) {
  if (!drawing()) {
    return;
  }
  state.Set("lease", lease_.token());
  base::DictValue root;
  root.Set("peekRailOnly", true);
  root.Set("peekRail", std::move(state));
  std::optional<std::string> payload = base::WriteJson(root);
  ZanInvarLoader* loader = owner_;
  if (!loader || !loader->is_loaded()) {
    return;
  }
  const bool changed = payload && *payload != last_payload_;
  if (changed) {
    last_payload_ = *payload;
    loader->push_snapshot()(surface_id_, payload->data(),
                            static_cast<uint32_t>(payload->size()));
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (IsRemoteRail(loader)) {
    if (!shown || !payload) {
      Cancel();
    } else if (!watching_ || (changed && !remote_presented())) {
      SyncRemoteLayer(loader, surface_id_, host_, 0);
      WatchRemotePresentation(loader, surface_id_, drawn_);
      watching_ = true;
    }
    return;
  }
#endif
  if (!shown) {
    Cancel();  // a frame of no button is no first frame
  } else if (!lease_.drawn() && !lease_.ticket()) {
    const uint64_t ticket = loader->request_presented()(surface_id_);
    lease_.Asked(ticket);
    if (lease_.ticket()) {
      Receipts()[ticket] = weak_factory_.GetWeakPtr();
    }
  }
#if BUILDFLAG(IS_WIN)
  if (changed) {
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
#endif
}

void ZanPeekRailWidget::Cancel() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (watching_) {
    watching_ = false;
    if (lease_.Owns(reinterpret_cast<uintptr_t>(ViewOfId())))
      SyncRemoteLayer(owner_, surface_id_, nullptr, 0);
  }
#endif
  if (const uint64_t ticket = lease_.ticket()) {
    Receipts().erase(ticket);
    lease_.Asked(0);
    if (surface_id_ > 0 && owner_ && owner_->cancel_presented()) {
      owner_->cancel_presented()(surface_id_, ticket);
    }
  }
}

void ZanPeekRailWidget::EndLease() {
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
  if (surface_id_ > 0) {
    ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
  }
#endif
  Cancel();
  if (const int32_t token = lease_.token()) {
    Leases().erase(token);  // first: nothing the detach sets off reaches it
  }
  void* nv = ViewOfId();
  const bool mounted = PeekRailViewMountedPlatform(host_, nv);
  switch (lease_.EndLease(reinterpret_cast<uintptr_t>(nv), mounted)) {
    case PeekRailLease::End::kDetach:
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
      SyncRemoteLayer(owner_, surface_id_, nullptr, 0);
#endif
      UnmountPeekRailViewPlatform(host_, nv);
      if (owner_ && owner_->is_loaded()) {
        owner_->detach()(surface_id_);
      }
      break;
    case PeekRailLease::End::kHostOnly:
      UnmountPeekRailViewPlatform(host_, nullptr);
      break;
    case PeekRailLease::End::kNone:
      break;
  }
  owner_ = nullptr;
  surface_id_ = -1;
  last_payload_.clear();
}

#if BUILDFLAG(IS_WIN)
void ZanPeekRailWidget::OnWinRemoteFallback() {
  remote_fallback_sub_ = {};
  if (surface_id_ <= 0 || !owner_ || owner_ == ZanInvarLoader::Get()) {
    return;
  }
  Hide();
  EndLease();
  PostLost();
}
#endif

void ZanPeekRailWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == parent_) {
    // Peek's own widget going (not a loss): the lease ends now, while its
    // view is still mounted, before the popup goes with the widget.
    lost_.Reset();
    drawn_.Reset();
    EndLease();
    parent_->RemoveObserver(this);
    observing_parent_ = false;
    parent_ = nullptr;
    return;
  }
  if (widget == widget_.get()) {
    widget->RemoveObserver(this);
    EndLease();
    host_ = nullptr;
    PostLost();
  }
}

// static
void ZanPeekRailWidget::OnInvoke(void* host_ctx,
                                 uint64_t /*req_id*/,
                                 const char* method,
                                 uint32_t method_len,
                                 const char* params_json,
                                 uint32_t params_len) {
  const uintptr_t raw = reinterpret_cast<uintptr_t>(host_ctx);
  if (raw == 0 || raw > static_cast<uintptr_t>(INT32_MAX) || !method ||
      !params_json ||
      std::string_view(method, method_len) != "peekRailGone") {
    return;
  }
  const int32_t token = static_cast<int32_t>(raw);
  auto it = Leases().find(token);
  if (it == Leases().end() || !it->second ||
      LeaseOf(std::string_view(params_json, params_len)) != token) {
    return;  // a lease ended (late), a rail gone, or the tell not this lease's
  }
  // Nothing of the library called back from here: the lease ends, its owner
  // hears of it later.
  ZanPeekRailWidget* rail = it->second.get();
  Leases().erase(it);
  if (rail->lease_.OnGone(token)) {
    rail->watching_ = false;
    Receipts().erase(rail->lease_.ticket());
    rail->lease_.Asked(0);
    rail->PostLost();
  }
}

// static
void ZanPeekRailWidget::OnPresented(int32_t surface_id, uint64_t ticket) {
  auto it = Receipts().find(ticket);
  if (it == Receipts().end() || !it->second ||
      it->second->surface_id_ != surface_id || it->second->remote()) {
    return;  // withdrawn, or another host's
  }
  base::WeakPtr<ZanPeekRailWidget> rail = it->second;
  Receipts().erase(it);
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanPeekRailWidget::CheckPresented, rail, ticket));
}

void ZanPeekRailWidget::CheckPresented(uint64_t ticket) {
  void* nv = ViewOfId();
  if (lease_.OnPresented(ticket, reinterpret_cast<uintptr_t>(nv),
                         PeekRailViewMountedPlatform(host_, nv)) &&
      drawn_) {
    drawn_.Run();
  }
}

void ZanPeekRailWidget::PostLost() {
  if (lost_) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanPeekRailWidget::RunLost,
                                  weak_factory_.GetWeakPtr()));
  }
}

void ZanPeekRailWidget::RunLost() {
  if (lost_) {
    std::move(lost_).Run();
  }
}

}  // namespace zan
