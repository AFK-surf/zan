#include "chrome/browser/ui/zan/zan_empty_ntp_controller.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>
#include <utility>

#include "base/json/json_writer.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_frame_spacing.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/compositor/layer.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#include "chrome/browser/ui/zan/zan_window_corner_radius.h"
#endif
#if BUILDFLAG(IS_WIN)
#include "base/functional/bind.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#endif

namespace zan {

// The empty page card's corner radius (DIP), the web card's: on macOS
// concentric with the window frame, elsewhere the fixed inset radius. Square
// in fullscreen, where the page has no frame round it.
int EmptyPageCardRadiusDip(const views::NativeViewHost* host) {
  const views::Widget* widget = host ? host->GetWidget() : nullptr;
  if (!widget || widget->IsFullscreen()) {
    return 0;
  }
#if BUILDFLAG(IS_MAC)
  if (const std::optional<double> window_radius =
          SystemWindowCornerRadius(widget->GetNativeWindow())) {
    return static_cast<int>(std::lround(
        ConcentricInsetCornerRadius(*window_radius, kPageFrameInsetDip)));
  }
#endif
  return static_cast<int>(kZanInsetCornerRadius);
}

ZanEmptyNtpController::ZanEmptyNtpController(NtpInvoke on_invoke,
                                             MountChanged mount_changed)
    : on_invoke_(std::move(on_invoke)),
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
  if (!CanPushSnapshot()) {
    return;
  }
  cached_snapshot_ = base_snapshot.Clone();
#if BUILDFLAG(IS_WIN)
  cached_snapshot_->Set("windowTranslucent", false);
#endif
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

#if BUILDFLAG(IS_MAC)
void ZanEmptyNtpController::Reply(int32_t target,
                                  uint64_t request,
                                  bool ok,
                                  const std::string& payload) {
  if (target == reply_id_ && OwnsView()) {
    owner_->invoke_reply()(surface_id_, request, ok ? 1 : 0, payload.data(),
                           static_cast<uint32_t>(payload.size()));
  }
}
#endif

void ZanEmptyNtpController::SyncMount() {
  if (!host_ || !host_->GetVisible() || !host_->GetWidget()) {
    Unmount();
    return;
  }
#if BUILDFLAG(IS_MAC)
  if (!host_->IsDrawn()) {
    Unmount();
    return;
  }
#endif
  if (OwnsView()) {
    SyncBounds();
    return;
  }
  if (!Unmount()) {
    return;
  }
  if (!IsInvarUiEnabled()) {
    return;
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  auto* loader = ZanInvarLoader::ForSurface("ntp");
  const bool can_mount =
      loader->EnsureLoaded() && loader == ZanInvarLoader::RemoteIfLoaded();
#else
  auto* loader = ZanInvarLoader::Get();
  const bool can_mount = loader->EnsureLoaded() && loader->is_loaded() &&
                         loader->HasCapability(ZAN_INVAR_CAP_EMPTY_NTP);
#endif
  if (!can_mount) {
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
#if BUILDFLAG(IS_MAC)
  constexpr int kNtpClearBg = 1;
#else
  constexpr int kNtpClearBg = 0;
#endif
  const int32_t sid = loader->attach()(
      kKind, static_cast<uint32_t>(sizeof(kKind) - 1), kNtpClearBg,
      &kVtable, this);
  void* nv = sid > 0 ? loader->native_view()(sid) : nullptr;
  if (!nv || !AttachInvarNativeViewPlatform(host_.get(), nv,
                                            /*forward_browser_shortcuts=*/true)) {
    if (sid > 0) {
      loader->detach()(sid);
    }
    return;
  }
#if BUILDFLAG(IS_MAC)
  if (!host_->layer()) {
    host_->SetPaintToLayer();
  }
  host_->layer()->SetFillsBoundsOpaquely(false);
#endif
  owner_ = loader;
#if BUILDFLAG(IS_MAC)
  // Async replies outlive a mount. Both libraries recycle the same ABI ids.
  static int32_t next_reply_id = kFirstReplyId;
  reply_id_ = next_reply_id++;
  if (next_reply_id == kReplyLimit) {
    next_reply_id = kFirstReplyId;
  }
#endif
  surface_id_ = sid;
  native_view_ = reinterpret_cast<uintptr_t>(nv);
  last_pushed_.clear();
  if (multi_contents_view_) {
    SetEmptyNtpMountedForView(multi_contents_view_, true);
  }
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
      base::BindRepeating(&ZanEmptyNtpController::OnWinRemoteFallback,
                          alive_weak_.GetWeakPtr()));
  // Either the snapshot or the first non-empty layout can arrive last.
  pending_initial_focus_ = host_->GetWidget()->IsActive();
#else
  auto mount = weak_factory_.GetWeakPtr();
  SyncBounds();
  if (!mount) {
    return;
  }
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
#if BUILDFLAG(IS_MAC)
  reply_id_ = -1;
#endif
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
  pending_initial_focus_ = false;
  const bool notify_shell = surface_id_ > 0 && !host_is_deleting;
#endif
  const bool owns = OwnsView();
  if (multi_contents_view_) {
    SetEmptyNtpMountedForView(multi_contents_view_, false);
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (owns) {
    SyncRemoteLayer(owner_, surface_id_, nullptr, 0);
  }
#endif
  // No clear_visual here: the surface is detached and destroyed right below
  // (not warm-parked), and clear_visual's synchronous CA flush re-enters
  // AppKit on a half-destroyed widget during OnViewIsDeleting.
  if (surface_id_ > 0 && host_ && !host_is_deleting) {
    DetachInvarNativeViewPlatform(
        host_.get(), owns ? reinterpret_cast<void*>(native_view_) : nullptr);
  } else if (owns) {
    DetachInvarNativeViewPlatform(nullptr,
                                  reinterpret_cast<void*>(native_view_));
  }
  if (owns) {
    owner_->detach()(surface_id_);
  }
  owner_ = nullptr;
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

#if BUILDFLAG(IS_WIN)
void ZanEmptyNtpController::OnWinRemoteFallback() {
  remote_fallback_sub_ = {};
  if (surface_id_ <= 0 || !owner_) {
    return;
  }
  Unmount();
}
#endif

bool ZanEmptyNtpController::OwnsView() const {
  return surface_id_ > 0 && owner_ && owner_->is_loaded() &&
         reinterpret_cast<uintptr_t>(owner_->native_view()(surface_id_)) ==
             native_view_;
}

bool ZanEmptyNtpController::CanPushSnapshot() const {
  return OwnsView();
}

void ZanEmptyNtpController::SyncBounds() {
  if (!host_ || !OwnsView()) {
    return;
  }
  void* native = reinterpret_cast<void*>(native_view_);
#if BUILDFLAG(IS_WIN)
  if (last_pushed_.empty()) {
    return;
  }
  auto mount = weak_factory_.GetWeakPtr();
  SyncEmptyNtpBoundsPlatform(host_.get(), native);
  if (mount && OwnsView() && owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    views::Widget* widget = host_ ? host_->GetWidget() : nullptr;
    const int radius = (widget && widget->IsFullscreen())
                           ? 0
                           : static_cast<int>(kZanInsetCornerRadius);
    SyncRemoteLayer(owner_, surface_id_, host_.get(), radius);
  }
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
  auto mount = weak_factory_.GetWeakPtr();
  // The empty page is a card as a web page is, with the same corners.
  const int radius = EmptyPageCardRadiusDip(host_.get());
  SyncInvarNativeViewBoundsPlatform(host_.get(), native, radius, radius,
                                    radius > 0);
#if BUILDFLAG(IS_MAC)
  if (mount && OwnsView()) {
    SyncRemoteLayer(owner_, surface_id_, host_.get(), radius);
  }
#endif
#endif
}

void ZanEmptyNtpController::PushCachedSnapshotLocked(bool force_push) {
  if (!CanPushSnapshot() || !cached_snapshot_) {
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
  owner_->push_snapshot()(
      surface_id_, last_pushed_.data(),
      static_cast<uint32_t>(last_pushed_.size()));
#if BUILDFLAG(IS_WIN)
  if (mount && first_snapshot) {
    SyncBounds();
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
#if BUILDFLAG(IS_MAC)
  if (self->reply_id_ < kFirstReplyId) {
    return;
  }
  self->on_invoke_.Run(req_id, self->reply_id_, method_str, params_str);
#else
  self->on_invoke_.Run(req_id, self->surface_id_, method_str, params_str);
#endif
}

}  // namespace zan
