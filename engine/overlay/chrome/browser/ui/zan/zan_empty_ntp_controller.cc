#include "chrome/browser/ui/zan/zan_empty_ntp_controller.h"

#include <utility>

#include "base/json/json_writer.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"
#if BUILDFLAG(IS_WIN)
#include "base/functional/bind.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif

namespace zan {

ZanEmptyNtpController::ZanEmptyNtpController(NtpInvoke on_invoke,
                                             IsFullscreenGetter is_fullscreen,
                                             MountChanged mount_changed)
    : on_invoke_(std::move(on_invoke)),
      is_fullscreen_(std::move(is_fullscreen)),
      mount_changed_(std::move(mount_changed)) {}

ZanEmptyNtpController::~ZanEmptyNtpController() {
  mount_changed_.Reset();
  UnbindHost(/*host_is_deleting=*/false);
}

void ZanEmptyNtpController::BindMultiContentsView(
    views::View* multi_contents_view) {
  if (multi_contents_view == multi_contents_view_) {
    SyncMount();
    return;
  }
  if (!UnbindHost(/*host_is_deleting=*/false)) {
    return;
  }
  multi_contents_view_ = multi_contents_view;
  if (!multi_contents_view_) {
    return;
  }
  views::View* raw_host =
      multi_contents_view_->GetViewByID(kZanEmptyNtpHostViewId);
  host_ = views::AsViewClass<views::NativeViewHost>(raw_host);
  if (host_) {
    host_observation_.Observe(host_);
    SyncMount();
  }
}

void ZanEmptyNtpController::Reset() {
  UnbindHost(/*host_is_deleting=*/false);
}

bool ZanEmptyNtpController::IsShowing() const {
  return host_ && host_->GetVisible() && OwnsView();
}

bool ZanEmptyNtpController::FocusFromShortcut() {
  if (!IsShowing()) {
    return false;
  }
  ++focus_seq_;
  auto mount = weak_factory_.GetWeakPtr();
  PushCachedSnapshotLocked(/*force_push=*/true);
  if (mount) {
    FocusInvarNativeViewPlatform(host_.get(),
                                 reinterpret_cast<void*>(native_view_));
  }
  return true;
}

void ZanEmptyNtpController::PushSnapshot(const base::DictValue& base_snapshot) {
  if (!OwnsView()) {
    return;
  }
  cached_snapshot_ = base_snapshot.Clone();
  PushCachedSnapshotLocked(/*force_push=*/false);
}

void ZanEmptyNtpController::OnViewBoundsChanged(views::View* observed_view) {
  if (observed_view == host_.get()) {
    SyncBounds();
  }
}

void ZanEmptyNtpController::OnViewVisibilityChanged(
    views::View* observed_view,
    views::View* /*starting_view*/,
    bool /*visible*/) {
  if (observed_view == host_.get()) {
    SyncMount();
  }
}

void ZanEmptyNtpController::OnViewAddedToWidget(views::View* observed_view) {
  if (observed_view == host_.get()) {
    SyncMount();
  }
}

void ZanEmptyNtpController::OnViewRemovedFromWidget(
    views::View* observed_view) {
  if (observed_view == host_.get()) {
    Unmount();
  }
}

void ZanEmptyNtpController::OnViewIsDeleting(views::View* observed_view) {
  if (observed_view == host_.get()) {
    UnbindHost(/*host_is_deleting=*/true);
  }
}

bool ZanEmptyNtpController::UnbindHost(bool host_is_deleting) {
  if (!Unmount(host_is_deleting)) {
    return false;
  }
  host_observation_.Reset();
  host_ = nullptr;
  multi_contents_view_ = nullptr;
  return true;
}

#if BUILDFLAG(IS_WIN)
void ZanEmptyNtpController::ObserveTopbar() {
  auto* view = BrowserView::GetBrowserViewForNativeWindow(
      host_->GetWidget()->GetNativeWindow());
  if (view && view->browser()) {
    const uint64_t token = RegisterCompactTopbarObserver(
        view->browser(), &topbar_bottom_,
        base::BindRepeating(
            [](base::WeakPtr<ZanEmptyNtpController> self, int bottom) {
              if (self) {
                self->topbar_bottom_ = bottom;
                self->SyncBounds();
              }
            },
            weak_factory_.GetWeakPtr()));
    topbar_observation_ = base::ScopedClosureRunner(
        base::BindOnce(&UnregisterCompactTopbarObserver, token));
  }
}
#endif

void ZanEmptyNtpController::SyncMount() {
  if (!host_ || !host_->GetVisible() || !host_->GetWidget()) {
    Unmount();
    return;
  }
  if (OwnsView()) {
    SyncBounds();
    return;
  }
  if (!Unmount()) {
    return;
  }
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (!IsInvarUiEnabled() || !loader->EnsureLoaded() || !loader->is_loaded() ||
      !loader->HasCapability(ZAN_INVAR_CAP_EMPTY_NTP)) {
    return;
  }
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable),
      0u,
      &ZanEmptyNtpController::OnInvokeThunk,
      /*set_drag_rects=*/nullptr,
      /*on_unhandled_key=*/nullptr,
  };
  constexpr char kKind[] = "ntp";
  const int32_t sid = loader->attach()(
      kKind, static_cast<uint32_t>(sizeof(kKind) - 1), /*clear_bg=*/0,
      &kVtable, this);
  void* nv = sid > 0 ? loader->native_view()(sid) : nullptr;
  if (!nv || !AttachInvarNativeViewPlatform(host_.get(), nv,
                                            /*forward_browser_shortcuts=*/true)) {
    if (sid > 0) {
      loader->detach()(sid);
    }
    return;
  }
  surface_id_ = sid;
  native_view_ = reinterpret_cast<uintptr_t>(nv);
  last_pushed_.clear();
  if (multi_contents_view_) {
    SetEmptyNtpMountedForView(multi_contents_view_, true);
  }
#if BUILDFLAG(IS_WIN)
  ObserveTopbar();
  // Either the snapshot or the first non-empty layout can arrive last.
  pending_initial_focus_ = host_->GetWidget()->IsActive();
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this),
                                          host_->GetWidget());
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#else
  SyncBounds();
  auto mount = weak_factory_.GetWeakPtr();
#endif
  if (mount_changed_) {
    mount_changed_.Run(/*mounted=*/true);
  } else {
    PushCachedSnapshotLocked(/*force_push=*/true);
  }
#if !BUILDFLAG(IS_WIN)
  if (mount && host_->GetWidget() && host_->GetWidget()->IsActive()) {
    FocusInvarNativeViewPlatform(host_.get(), nv);
  }
#endif
}

bool ZanEmptyNtpController::Unmount(bool host_is_deleting) {
  weak_factory_.InvalidateWeakPtrs();
#if BUILDFLAG(IS_WIN)
  topbar_observation_.RunAndReset();
  topbar_bottom_ = 0;
  pending_initial_focus_ = false;
  preparing_reveal_ = false;
  const bool notify_shell = surface_id_ > 0 && !host_is_deleting;
#endif
  const bool owns = OwnsView();
  if (multi_contents_view_) {
    SetEmptyNtpMountedForView(multi_contents_view_, false);
  }
#if BUILDFLAG(IS_WIN)
  if (surface_id_ > 0) {
    ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
  }
#endif
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  // No clear_visual here: the surface is detached and destroyed right below
  // (not warm-parked), and clear_visual's synchronous CA flush re-enters
  // AppKit on a half-destroyed widget during OnViewIsDeleting.
  if (host_ && !host_is_deleting) {
    DetachInvarNativeViewPlatform(
        host_.get(), owns ? reinterpret_cast<void*>(native_view_) : nullptr);
  } else if (owns) {
    DetachInvarNativeViewPlatform(nullptr,
                                  reinterpret_cast<void*>(native_view_));
  }
  if (owns) {
    loader->detach()(surface_id_);
  }
  surface_id_ = -1;
  native_view_ = 0;
  cached_snapshot_.reset();
  last_pushed_.clear();
#if BUILDFLAG(IS_WIN)
  if (notify_shell && mount_changed_) {
    auto alive = weak_factory_.GetWeakPtr();
    mount_changed_.Run(/*mounted=*/false);
    return !!alive;
  }
#endif
  return true;
}

bool ZanEmptyNtpController::OwnsView() const {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  return surface_id_ > 0 && loader->is_loaded() &&
         reinterpret_cast<uintptr_t>(loader->native_view()(surface_id_)) ==
             native_view_;
}

void ZanEmptyNtpController::SyncBounds() {
  if (!host_ || !OwnsView()) {
    return;
  }
  const bool fullscreen = is_fullscreen_ && is_fullscreen_.Run();
  const int radius =
      fullscreen ? 0 : static_cast<int>(kZanInsetCornerRadius);
  void* native = reinterpret_cast<void*>(native_view_);
#if BUILDFLAG(IS_WIN)
  // Keep the native edit/IME path. A new child is still hidden here, even
  // when its first non-empty layout arrives after the mount. Use Invar's
  // hidden-size and present APIs, then show it with its final clip and order.
  if (last_pushed_.empty() || preparing_reveal_) {
    return;
  }
  // Sizing and presenting can both deliver a nested layout. Only the outer
  // layout may reveal the child, using the latest bounds after presentation.
  preparing_reveal_ = true;
  auto* loader = ZanInvarLoader::Get();
  auto mount = weak_factory_.GetWeakPtr();
  if (loader->present_now_ex() && loader->set_bounds() &&
      PrepareHiddenFlyoutChildHwndPlatform(host_.get(), native, surface_id_,
                                           loader->set_bounds()) &&
      mount) {
    loader->present_now_ex()(surface_id_, ZAN_INVAR_PRESENT_NO_DWM_FLUSH);
  }
  if (!mount) {
    return;
  }
  preparing_reveal_ = false;
  SyncEmptyNtpBoundsPlatform(host_.get(), native, radius,
                             fullscreen ? 0 : topbar_bottom_);
  if (!mount || !pending_initial_focus_) {
    return;
  }
  const auto state = QueryWinFlyoutPresentStatePlatform(host_.get(), native);
  if (state.hwnd_sync_in_flight || !state.host_drawn_and_non_empty ||
      !state.child_currently_visible) {
    return;
  }
  pending_initial_focus_ = false;
  if (host_->GetWidget() && host_->GetWidget()->IsActive()) {
    FocusInvarNativeViewPlatform(host_.get(), native);
  }
#else
  SyncInvarNativeViewBoundsPlatform(host_.get(), native, radius, radius,
                                    radius > 0);
#endif
}

void ZanEmptyNtpController::PushCachedSnapshotLocked(bool force_push) {
  if (!OwnsView() || !cached_snapshot_) {
    return;
  }
  base::DictValue payload = cached_snapshot_->Clone();
  payload.Set("ntpFocusSeq", focus_seq_);
  std::optional<std::string> encoded = base::WriteJson(payload);
  if (!encoded) {
    return;
  }
  if (!force_push && *encoded == last_pushed_) {
    return;
  }
#if BUILDFLAG(IS_WIN)
  const bool first_snapshot = last_pushed_.empty();
  auto mount = weak_factory_.GetWeakPtr();
#endif
  last_pushed_ = *encoded;
  ZanInvarLoader::Get()->push_snapshot()(
      surface_id_, last_pushed_.data(),
      static_cast<uint32_t>(last_pushed_.size()));
#if BUILDFLAG(IS_WIN)
  if (mount) {
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
    if (first_snapshot) {
      SyncBounds();
    }
  }
#endif
}

// static
void ZanEmptyNtpController::OnInvokeThunk(void* host_ctx,
                                          uint64_t req_id,
                                          const char* method,
                                          uint32_t method_len,
                                          const char* params_json,
                                          uint32_t params_len) {
  auto* self = static_cast<ZanEmptyNtpController*>(host_ctx);
  if (!self || !self->on_invoke_ || self->surface_id_ <= 0) {
    return;
  }
  std::string method_str(method ? method : "", method_len);
  std::string params_str(params_json ? params_json : "", params_len);
  self->on_invoke_.Run(req_id, self->surface_id_, method_str, params_str);
}

}  // namespace zan
