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
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#endif

namespace zan {

ZanEmptyNtpController::ZanEmptyNtpController(NtpInvoke on_invoke,
                                             IsFullscreenGetter is_fullscreen,
                                             RequestSnapshot request_snapshot)
    : on_invoke_(std::move(on_invoke)),
      is_fullscreen_(std::move(is_fullscreen)),
      request_snapshot_(std::move(request_snapshot)) {}

ZanEmptyNtpController::~ZanEmptyNtpController() {
  UnbindHost(/*host_is_deleting=*/false);
}

void ZanEmptyNtpController::BindMultiContentsView(
    views::View* multi_contents_view) {
  if (multi_contents_view == multi_contents_view_) {
    SyncMount();
    return;
  }
  UnbindHost(/*host_is_deleting=*/false);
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
  cached_snapshot_.reset();
}

bool ZanEmptyNtpController::IsShowing() const {
  return host_ && host_->GetVisible() && OwnsView();
}

bool ZanEmptyNtpController::FocusFromShortcut() {
  if (!IsShowing()) {
    return false;
  }
  ++focus_seq_;
  PushCachedSnapshotLocked(/*force_push=*/true);
  FocusInvarNativeViewPlatform(host_.get(),
                               reinterpret_cast<void*>(native_view_));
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

void ZanEmptyNtpController::UnbindHost(bool host_is_deleting) {
  Unmount(host_is_deleting);
  host_observation_.Reset();
  host_ = nullptr;
  multi_contents_view_ = nullptr;
}

void ZanEmptyNtpController::SyncMount() {
  if (!host_ || !host_->GetVisible() || !host_->GetWidget()) {
    Unmount();
    return;
  }
  if (OwnsView()) {
    SyncBounds();
    return;
  }
  Unmount();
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
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this),
                                          host_->GetWidget());
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
#endif
  SyncBounds();
  if (request_snapshot_) {
    request_snapshot_.Run();
  } else {
    PushCachedSnapshotLocked(/*force_push=*/true);
  }
  if (host_->GetWidget() && host_->GetWidget()->IsActive()) {
    FocusInvarNativeViewPlatform(host_.get(), nv);
  }
}

void ZanEmptyNtpController::Unmount(bool host_is_deleting) {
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
  SyncInvarNativeViewBoundsPlatform(host_.get(),
                                    reinterpret_cast<void*>(native_view_),
                                    radius, radius, radius > 0);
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
  last_pushed_ = *encoded;
  ZanInvarLoader::Get()->push_snapshot()(
      surface_id_, last_pushed_.data(),
      static_cast<uint32_t>(last_pushed_.size()));
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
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
