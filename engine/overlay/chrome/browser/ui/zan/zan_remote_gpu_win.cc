#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/debug/crash_logging.h"
#include "base/debug/dump_without_crashing.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/read_only_shared_memory_region.h"
#include "base/no_destructor.h"
#include "base/scoped_observation.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "cc/trees/zan_frame_observer.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_remote_ax_tree.h"
#include "chrome/browser/ui/zan/zan_remote_backdrop_policy.h"
#include "chrome/browser/ui/zan/zan_remote_backdrop_win.h"
#include "chrome/browser/ui/zan/zan_remote_input_view_win.h"
#include "chrome/browser/ui/zan/zan_remote_surface_win.h"
#include "chrome/browser/ui/zan/zan_remote_vsync_policy.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_span_policy.h"
#include "components/viz/common/gpu/context_lost_observer.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "components/viz/common/quads/compositor_frame.h"
#include "components/viz/common/resources/transferable_resource.h"
#include "components/viz/common/surfaces/local_surface_id.h"
#include "content/public/browser/gpu_data_manager.h"
#include "content/public/browser/gpu_data_manager_observer.h"
#include "content/public/browser/gpu_utils.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "gpu/command_buffer/client/shared_image_interface.h"
#include "gpu/command_buffer/common/mailbox.h"
#include "gpu/config/gpu_info.h"
#include "gpu/ipc/client/gpu_channel_host.h"
#include "gpu/ipc/common/gpu_channel.mojom.h"
#include "gpu/ipc/common/zan/zan_shared_image.h"
#include "mojo/public/cpp/bindings/receiver_set.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/compositor_animation_observer.h"
#include "ui/compositor/compositor_lock.h"
#include "ui/compositor/compositor_observer.h"
#include "ui/compositor/layer_solid_color.h"
#include "ui/compositor/layer_with_external_texture.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/presentation_feedback.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {
namespace {

// Keep inline mask in `ForSurface` (extracted standalone by
// `win_remote_host_test.py`) locked to `kWinRemoteUiCapabilitiesMask`.
static_assert(
    (ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL | ZAN_INVAR_CAP_FOLDER_DELETE_ASK |
     ZAN_INVAR_CAP_DOWNLOAD_FLIGHT | ZAN_INVAR_CAP_DOWNLOAD_HOLD |
     ZAN_INVAR_CAP_RAIL_IN_PLACE | ZAN_INVAR_CAP_PEEK_BAR |
     ZAN_INVAR_CAP_PERMISSION_PROMPT | ZAN_INVAR_CAP_LIVE_PAGES |
     ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN) == kWinRemoteUiCapabilitiesMask);

constexpr uint32_t kWinRemoteSurfaces =
    ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY | ZAN_REMOTE_LITTLE_ZAN |
    ZAN_REMOTE_NTP | ZAN_REMOTE_PEEK_RAIL | ZAN_REMOTE_TOAST |
    ZAN_REMOTE_DRAG_CARD | ZAN_REMOTE_TOP_TOOLBAR | ZAN_REMOTE_SPLIT_HEADER |
    ZAN_REMOTE_SPACE_TIP | ZAN_REMOTE_DOWNLOAD_FLIGHT |
    ZAN_REMOTE_CONTEXT_MENU | ZAN_REMOTE_PERMISSION_PROMPT |
    ZAN_REMOTE_LIVE_PAGES;

using Action = gpu::mojom::ZanFrameAction;
using Lease = ZanRemoteLease;
using Image = WinRemoteImage;
using Pool = WinRemotePool;

struct Reply {
  Lease key;
  Action action;
  uint64_t buffer_id;
  bool retire_on_release;
};

int64_t NowMsInt() {
  return (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds();
}

double NowMs() {
  return (base::TimeTicks::Now() - base::TimeTicks()).InMillisecondsF();
}

struct WinGpuState {
  bool compositing_available = false;
  WinAdapterLuid luid = {};
};

WinAdapterLuid QueryPrimaryDisplayAdapterLuid() {
  WinAdapterLuid out;
  UINT32 path_count = 0, mode_count = 0;
  if (::GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS ||
      !path_count)
    return out;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (::QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                           &mode_count, modes.data(), nullptr) != ERROR_SUCCESS)
    return out;
  for (UINT32 i = 0; i < path_count; ++i) {
    const LUID id = paths[i].sourceInfo.adapterId;
    if (id.LowPart != 0u || id.HighPart != 0)
      return {static_cast<uint32_t>(id.LowPart), static_cast<int32_t>(id.HighPart)};
  }
  return out;
}

WinGpuState QueryWinGpuState(gpu::GpuChannelHost* channel = nullptr) {
  WinGpuState out;
  if (IsWinGpuCompositingDisabled()) return out;
  auto* gpu = content::GpuDataManager::GetInstance();
  if (!gpu) return out;
  if (channel) {
    const gpu::GPUInfo& info = channel->gpu_info();
    if (info.UsesSwiftShader()) return out;
    out.compositing_available = true;
    out.luid.low = static_cast<uint32_t>(info.active_gpu().luid.LowPart);
    out.luid.high = static_cast<int32_t>(info.active_gpu().luid.HighPart);
    if (out.luid.IsValid()) return out;
  }
  const gpu::GPUInfo info = gpu->GetGPUInfo();
  if (info.UsesSwiftShader()) return out;
  out.compositing_available = true;
  out.luid.low = static_cast<uint32_t>(info.active_gpu().luid.LowPart);
  out.luid.high = static_cast<int32_t>(info.active_gpu().luid.HighPart);
  if (!out.luid.IsValid()) out.luid = QueryPrimaryDisplayAdapterLuid();
  return out;
}

void* MakeWinRemoteNativeHandleThunk(int32_t sid) {
  return MakeWinRemoteNativeHandle(sid);
}

void EmitWinRemoteFallbackCrashDump(WinRemoteFallbackReportSnapshot snapshot) {
  const std::string surface_count = std::to_string(snapshot.surface_count);
  const std::string consecutive_failures =
      std::to_string(snapshot.consecutive_failures);
  const std::string gpu_restarts = std::to_string(snapshot.gpu_restarts);

  static auto* const reason_key = base::debug::AllocateCrashKeyString(
      "zan_remote_fallback_reason", base::debug::CrashKeySize::Size64);
  static auto* const surface_count_key = base::debug::AllocateCrashKeyString(
      "zan_remote_surface_count", base::debug::CrashKeySize::Size32);
  static auto* const consecutive_failures_key =
      base::debug::AllocateCrashKeyString("zan_remote_consecutive_failures",
                                          base::debug::CrashKeySize::Size32);
  static auto* const gpu_restarts_key = base::debug::AllocateCrashKeyString(
      "zan_remote_gpu_restarts", base::debug::CrashKeySize::Size32);

  base::debug::ScopedCrashKeyString scoped_reason(
      reason_key, WinRemoteFallbackReasonName(snapshot.reason));
  base::debug::ScopedCrashKeyString scoped_surface_count(surface_count_key,
                                                         surface_count);
  base::debug::ScopedCrashKeyString scoped_consecutive_failures(
      consecutive_failures_key, consecutive_failures);
  base::debug::ScopedCrashKeyString scoped_gpu_restarts(gpu_restarts_key,
                                                        gpu_restarts);
  base::debug::DumpWithoutCrashing();
}

class RemoteHostWin final : public gpu::mojom::ZanFrameClient,
                            public gpu::GpuChannelLostObserver,
                            public viz::ContextLostObserver,
                            public ui::CompositorAnimationObserver,
                            public content::GpuDataManagerObserver {
 public:
  static RemoteHostWin& Get() {
    static base::NoDestructor<RemoteHostWin> instance;
    return *instance;
  }
  RemoteHostWin() { set_check_active_duration(false); }
  ~RemoteHostWin() override {
    backdrop_.Shutdown();
    gpu_data_observation_.Reset();
    DetachVsync(/*force=*/true);
  }

  const ZanRemoteWinApi* Start() {
    const base::FilePath remote_dll = GetRemoteLibraryPath();
    const base::FilePath gpu_dll = GetGpuReplayLibraryPath();
    const WinGpuState gpu_state = QueryWinGpuState();
    const WinRemoteEnvConfig env =
        BuildWinRemoteEnvConfig(remote_dll, gpu_dll,
                                gpu_state.compositing_available);
    const WinRemoteDecision decision = policy_.EvaluateStart(env, gpu_state.luid);
    if (decision.action != WinRemoteAction::kUseRemote) {
      if (ShouldLogWinRemoteStartupDisabled(env)) {
        LOG(WARNING) << "[zan-remote-win] disabled at startup: reason="
                     << WinRemoteFallbackReasonName(decision.reason);
      }
      return nullptr;
    }
    HMODULE mod = ::LoadLibraryW(remote_dll.value().c_str());
    if (!mod) {
      policy_.TripPermanentFailure(WinRemoteFallbackReason::kMissingDlls);
      return nullptr;
    }
    auto get = reinterpret_cast<zan_remote_win_v1_fn>(::GetProcAddress(mod, "zan_remote_v1"));
    const ZanRemoteWinApi* api = get ? get() : nullptr;
    const bool has_report_slot =
        api && api->struct_size >= offsetof(ZanRemoteWinApi, report) + sizeof(api->report) &&
        api->report != nullptr;
    const uint32_t start_kinds =
        kWinRemoteSurfaces | (has_report_slot ? ZAN_REMOTE_DEVICE_REPORTS : 0u);
    const int level =
        (api && api->struct_size >= offsetof(ZanRemoteWinApi, report) && api->start)
            ? api->start(this, Wake, Packet, policy_.epoch(), start_kinds)
            : 0;
    if (level <= 0) {
      policy_.TripPermanentFailure(WinRemoteFallbackReason::kPermanentHostFailure);
      return nullptr;
    }
    static const ZanRemoteWinInputCallbacks kInputCallbacks = {
        sizeof(ZanRemoteWinInputCallbacks), ZAN_REMOTE_WIN_INPUT_ABI_V1, this,
        &RemoteHostWin::OnSetCursor, &RemoteHostWin::OnSetIme,
        &RemoteHostWin::OnSetClipboard, nullptr, &RemoteHostWin::OnSetAxTree,
        &RemoteHostWin::OnRequestDrag, &RemoteHostWin::OnSetBackdropRect,
        &RemoteHostWin::OnSetBackdropOpacity};
    if (api->set_input_callbacks) api->set_input_callbacks(&kInputCallbacks);
    if (auto* gpu = content::GpuDataManager::GetInstance())
      gpu_data_observation_.Observe(gpu);
    ZanInvarLoader::Get()->BindDiagnostics(api->diagnostics);
    receipts_ = lazy_boost_css_ = omnibox_delta_ = split_header_ = true;
    reports_ = level >= ZAN_REMOTE_WITH_REPORTS && has_report_slot;
    const bool has_capabilities_slot =
        api &&
        api->struct_size >=
            offsetof(ZanRemoteWinApi, capabilities) + sizeof(api->capabilities) &&
        api->capabilities != nullptr;
    ui_capabilities_ = has_capabilities_slot ? api->capabilities() : 0u;
    const bool has_webview_slot =
        api &&
        api->struct_size >=
            offsetof(ZanRemoteWinApi, webview_api) + sizeof(api->webview_api) &&
        api->webview_api != nullptr;
    webview_api_getter_ = has_webview_slot ? api->webview_api : nullptr;
    cc::SetZanFrameObserver(&RemoteHostWin::Submitted);
    api_ = api;
    backdrop_fallback_sub_ = fallback_callbacks_.Add(base::BindRepeating(
        &RemoteHostWin::ReleaseAllBackdrops, base::Unretained(this)));
    replies_.set_disconnect_handler(base::BindRepeating(&RemoteHostWin::Lost, base::Unretained(this)));
    LOG(INFO) << "[zan-remote-win] started: epoch=" << policy_.epoch()
              << " reports=" << reports_
              << " luid=" << gpu_state.luid.high << ":" << gpu_state.luid.low;
    return api;
  }

  bool is_fallen_back() const { return policy_.is_fallen_back(); }
  base::CallbackListSubscription AddFallbackCallback(base::RepeatingClosure cb) {
    if (policy_.is_fallen_back() || !cb) return {};
    return fallback_callbacks_.Add(std::move(cb));
  }
  bool receipts() const { return receipts_; }
  bool lazy_boost_css() const { return lazy_boost_css_; }
  bool omnibox_delta() const { return omnibox_delta_; }
  bool split_header() const { return split_header_; }
  uint32_t ui_capabilities() const { return ui_capabilities_; }
  // UI-thread-only lazy accessor; latches first init failure for process
  // lifetime so unavailable runtimes fail open without retrying on every tab.
  const ZanWebViewApi* GetWebViewApi() {
    if (!webview_api_ && !webview_api_init_failed_ && webview_api_getter_) {
      webview_api_ = webview_api_getter_();
      if (!webview_api_) webview_api_init_failed_ = true;
    }
    return webview_api_;
  }

  bool AttachView(views::NativeViewHost* host, int32_t sid, bool forward_shortcuts) {
    if (!host || sid <= 0 || !api_ || policy_.is_fallen_back()) return false;
    if (!host->layer()) host->SetPaintToLayer();
    host->layer()->SetFillsBoundsOpaquely(false);
    const int passthrough_dip = [&]() {
      auto it = top_resize_passthrough_dip_.find(sid);
      return it != top_resize_passthrough_dip_.end() ? it->second : 0;
    }();
    DetachView(sid);
    if (passthrough_dip > 0) {
      top_resize_passthrough_dip_[sid] = passthrough_dip;
    }
    auto view = std::make_unique<ZanRemoteInputViewWin>(
        sid, api_.get(), forward_shortcuts,
        base::BindRepeating(&RemoteHostWin::Schedule, base::Unretained(this), 0));
    if (passthrough_dip > 0) {
      view->SetTopResizePassthroughDip(passthrough_dip);
    }
    view->SetBoundsRect(host->GetLocalBounds());
    input_views_[sid] = host->AddChildView(std::move(view));
    input_hosts_[sid] = host;
    if (auto it = ax_trees_.find(sid); it != ax_trees_.end() && !it->second.empty()) {
      if (CanSyncAxTreeForSurface(sid)) {
        ax_tree_pending_sync_.erase(sid);
        input_views_[sid]->SyncAxTree(it->second);
      } else {
        ax_tree_pending_sync_.insert(sid);
      }
    }
    if (auto it = ime_states_.find(sid); it != ime_states_.end()) {
      const auto& st = it->second;
      input_views_[sid]->SetImeState(st.active, st.x, st.y, st.w, st.h);
    }
    return true;
  }
  void SyncViewBounds(views::NativeViewHost* host, int32_t sid) {
    if (auto it = input_views_.find(sid); it != input_views_.end() && it->second && host) {
      it->second->SetBoundsRect(host->GetLocalBounds());
    }
    if (sid > 0 && host) {
      SyncBackdrop(sid, host);
    }
  }
  void SyncBackdrop(int32_t sid, views::NativeViewHost* host) {
    if (sid <= 0) return;
    if (!host || policy_.is_fallen_back()) {
      backdrop_hosts_.erase(sid);
      backdrop_.ReleaseSurface(sid);
      return;
    }
    backdrop_hosts_[sid] = host;
    if (!backdrop_.HasSurface(sid)) return;
    views::Widget* widget = host->GetWidget();
    HWND hwnd = widget ? views::HWNDForWidget(widget) : nullptr;
    const double scale = ResolveSurfaceScale(sid, host, hwnd);
    const bool software = backdrop_.HasActiveSides(sid) ? IsBackdropSoftwareRenderer() : false;
    backdrop_.SyncSurface(sid, hwnd, scale, software);
  }
  void ClearBackdrop(int32_t sid) {
    if (sid > 0) backdrop_.ClearSurface(sid);
  }
  void DetachView(int32_t sid) {
    backdrop_hosts_.erase(sid);
    backdrop_.ReleaseSurface(sid);
    if (auto it = input_views_.find(sid); it != input_views_.end()) {
      ZanRemoteInputViewWin* v = it->second;
      input_views_.erase(it);
      if (v && v->parent()) v->parent()->RemoveChildViewT(v);
    }
    input_hosts_.erase(sid);
    top_resize_passthrough_dip_.erase(sid);
  }
  void OnSurfaceDetached(int32_t sid) {
    DetachView(sid);
    ax_trees_.erase(sid);
    ax_tree_pending_sync_.erase(sid);
    ime_states_.erase(sid);
    if (api_ && api_->detach) api_->detach(sid);
  }
  void SetTopResizePassthroughDip(int32_t sid, int dip) {
    if (sid <= 0) return;
    const int clamped = dip > 0 ? dip : 0;
    if (clamped > 0)
      top_resize_passthrough_dip_[sid] = clamped;
    else
      top_resize_passthrough_dip_.erase(sid);
    if (auto* v = FindInputView(sid))
      v->SetTopResizePassthroughDip(clamped);
  }
  ZanRemoteInputViewWin* FindInputView(int32_t sid) const {
    auto it = input_views_.find(sid);
    return it != input_views_.end() ? it->second.get() : nullptr;
  }
  ZanRemoteInputViewWin* FindInputViewByPtr(const views::View* view) const {
    if (!view) return nullptr;
    for (const auto& [sid, v] : input_views_) {
      if (v.get() == view) return v.get();
    }
    return nullptr;
  }
  bool ViewMounted(views::NativeViewHost* host, int32_t sid) const {
    auto hit = input_hosts_.find(sid);
    auto vit = input_views_.find(sid);
    return host && hit != input_hosts_.end() && hit->second == host &&
           vit != input_views_.end() && vit->second && vit->second->parent() == host;
  }

  void Watch(int id, base::RepeatingClosure changed) {
    if (policy_.is_fallen_back() || !receipts_) return;
    auto it = surfaces_.find(id);
    if (it == surfaces_.end()) return;
    auto& s = it->second;
    if (s.watch) {
      const bool settled = !changed && !s.watch->ticket();
      s.watch.reset();
      if (settled) return;  // (what is on screen stays)
      s.dirty = true;
      s.Clear();
    }
    if (changed && s.layer.parent()) {
      s.watch = std::make_unique<RailPresentationWin>(
          api_.get(), id, std::move(changed),
          base::BindRepeating(&RemoteHostWin::Schedule, base::Unretained(this), 0));
    }
    Schedule(0);
  }
  bool Presented(int id) const {
    auto it = surfaces_.find(id);
    return it != surfaces_.end() && !it->second.NeedsBind() && it->second.watch &&
           it->second.watch->presented();
  }
  // The width of what is on the layer now.
  int Width(int id) const {
    auto it = surfaces_.find(id);
    return it == surfaces_.end() ? 0 : it->second.layer.bounds().width();
  }
  void Park(int id) {
    if (policy_.is_fallen_back() || !api_ || id <= 0) return;
    auto it = surfaces_.find(id);
    if (it == surfaces_.end()) return;
    auto& s = it->second;
    s.ReleaseShowLock();
    s.parked = true;
    s.parked_serial = s.binding.serial;
    s.visible = false;
    s.ResetWatch();
    s.Clear();
    if (s.flow.has_pending()) {
      s.flow.DiscardPending([this](Lease key) { api_->retire(key, 1); });
      s.dirty = true;
    }
    zan::SyncWinRemoteSurfacePause(api_, id, true);
  }
  void Prepare(int id, views::NativeViewHost* host, int radius) {
    if (policy_.is_fallen_back() || !api_ || id <= 0) return;
    auto& s = surfaces_[id];
    const bool warm_unpark = ConfigureSurface(s, host, radius);
    if (!host) {
      if (auto stale = std::exchange(s.parked_cancel, std::nullopt)) api_->retire(*stale, 0);
      if (s.NeedsBind() || s.visible != s.CanProduceFrame()) Schedule(0);
      return;
    }
    auto* compositor = s.layer.GetCompositor();
    if (ShouldHoldShowLockOnPrepare(s.Showing(), host != nullptr, s.layer.parent() != nullptr,
                                    s.layout.IsEmpty(), compositor != nullptr)) {
      if (!s.show_lock) s.show_lock = compositor->GetCompositorLock(nullptr, base::Milliseconds(16));
      s.preparing = true;
      if (views::Widget* widget = host->GetWidget()) {
        s.EngagePreShowCloak(views::HWNDForWidget(widget));
      }
    }
    if (warm_unpark || (s.binding.serial != 0 && !s.NeedsBind())) {
      if (auto canceled = std::exchange(s.parked_cancel, std::nullopt)) api_->retire(*canceled, 1);
      else api_->invalidate(id);
      FlushDeferredAxTree(id);
    } else if (auto stale = std::exchange(s.parked_cancel, std::nullopt)) {
      api_->retire(*stale, 0);
    }
    if (in_tick_ || retry_pending_) {
      s.ReleaseShowLock();
      Schedule(0);
      return;
    }
    Tick();
    if (auto it = surfaces_.find(id); it != surfaces_.end()) {
      auto& ps = it->second;
      if (ShouldReleaseShowLockAfterPrepareTick(ps.preparing, ps.flow.busy(),
                                                ps.unbinding, ps.NeedsBind())) {
        ps.ReleaseShowLock();
      } else if (ShouldReleasePreShowCloakAfterTick(ps.IsCloakedWaitingForFrame(),
                                                    ps.NeedsBind(), ps.flow.busy(),
                                                    ps.unbinding)) {
        ps.ReleasePreShowCloak();
      }
    }
  }
  void Sync(int id, views::NativeViewHost* host, int radius,
            bool align_right = false) {
    if (policy_.is_fallen_back() || !api_ || id <= 0) return;
    if (host) {
      const gfx::Rect target = host->GetLocalBounds();
      if (auto it = input_views_.find(id);
          it != input_views_.end() && it->second &&
          ShouldSyncWinRemoteInputViewBounds(it->second->bounds(), target)) {
        it->second->SetBoundsRect(target);
      }
    }
    auto& s = surfaces_[id];
    if (const auto fit = s.placement.Sync<gfx::Rect>(
            align_right, host ? host->size().width() : 0, s.layer)) {
      zan::ApplyRemoteFramePixelFit(s.layer, *fit);
    }
    if (ConfigureSurface(s, host, radius)) {
      if (auto canceled = std::exchange(s.parked_cancel, std::nullopt)) api_->retire(*canceled, 1);
      else api_->invalidate(id);
      FlushDeferredAxTree(id);
      Schedule(0);
    } else {
      if (auto stale = std::exchange(s.parked_cancel, std::nullopt)) api_->retire(*stale, 0);
      if (!s.NeedsBind() && !s.parked) FlushDeferredAxTree(id);
      if (s.NeedsBind() || s.visible != s.CanProduceFrame() ||
          (host && s.scale != s.layer.device_scale_factor())) {
        Schedule(0);
      }
    }
  }

 private:
  static constexpr int kVsyncFallbackMs = 16;
  static constexpr int kRetryBackoffMs = 200;

  static void OnSetCursor(void* ctx, int id, int cursor) {
    if (auto* v = static_cast<RemoteHostWin*>(ctx)->FindInputView(id)) v->SetCursorKind(cursor);
  }
  static void OnSetIme(void* ctx, int id, int active, double x, double y, double w, double h,
                       const char*, size_t, int, int) {
    if (id <= 0) return;
    auto* self = static_cast<RemoteHostWin*>(ctx);
    if (self->is_fallen_back()) return;
    self->ime_states_[id] = {active != 0, x, y, w, h};
    if (auto* v = self->FindInputView(id)) v->SetImeState(active != 0, x, y, w, h);
  }
  static int OnSetClipboard(void*, const char* utf8, size_t utf8_len) {
    if (utf8_len > 0 && !utf8) return 0;
    ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
    writer.WriteText(base::UTF8ToUTF16(std::string_view(utf8 ? utf8 : "", utf8_len)));
    return 1;
  }
  bool CanSyncAxTreeForSurface(int32_t id) const {
    auto it = surfaces_.find(id);
    const bool has_surface = it != surfaces_.end();
    return CanSyncRemoteAxTreeNow(has_surface,
                                  has_surface && it->second.NeedsBind(),
                                  has_surface && it->second.parked);
  }
  void FlushDeferredAxTree(int32_t id) {
    if (!ax_tree_pending_sync_.count(id) || !CanSyncAxTreeForSurface(id)) return;
    auto* v = FindInputView(id);
    if (!v) return;
    ax_tree_pending_sync_.erase(id);
    if (auto it = ax_trees_.find(id); it != ax_trees_.end() && !it->second.empty()) {
      v->SyncAxTree(it->second);
    }
  }
  static void OnSetAxTree(void* ctx, int id, const uint8_t* bytes, size_t len) {
    if (id <= 0 || (!bytes && len > 0)) return;
    auto* self = static_cast<RemoteHostWin*>(ctx);
    if (self->is_fallen_back()) return;
    auto& tree = self->ax_trees_[id];
    if (!tree.ApplyWireUpdate(std::string_view(
            reinterpret_cast<const char*>(bytes ? bytes : reinterpret_cast<const uint8_t*>("")),
            len))) {
      return;
    }
    if (!self->CanSyncAxTreeForSurface(id)) {
      self->ax_tree_pending_sync_.insert(id);
      return;
    }
    if (auto* v = self->FindInputView(id)) {
      self->ax_tree_pending_sync_.erase(id);
      v->SyncAxTree(tree);
    } else {
      self->ax_tree_pending_sync_.insert(id);
    }
  }
  views::NativeViewHost* FindBackdropHost(int32_t sid) const {
    if (auto it = input_hosts_.find(sid); it != input_hosts_.end() && it->second) {
      return it->second.get();
    }
    auto bit = backdrop_hosts_.find(sid);
    return bit != backdrop_hosts_.end() ? bit->second.get() : nullptr;
  }
  bool IsBackdropSoftwareRenderer() const {
    std::string angle;
    if (const auto* cmd = base::CommandLine::ForCurrentProcess()) {
      angle = cmd->GetSwitchValueASCII("use-angle");
    }
    auto* gpu = content::GpuDataManager::GetInstance();
    const bool hw_accel = gpu && gpu->HardwareAccelerationEnabled();
    const gpu::GPUInfo info =
        channel_ ? channel_->gpu_info()
                 : (gpu ? gpu->GetGPUInfo() : gpu::GPUInfo());
    return IsWinRemoteBackdropSoftwareAdapter(
        info.active_gpu().vendor_id, info.active_gpu().device_id,
        info.UsesSwiftShader(), hw_accel, IsWinGpuCompositingDisabled(), angle);
  }
  void ReleaseAllBackdrops() {
    backdrop_hosts_.clear();
    backdrop_.ReleaseAll();
  }
  void SyncAllBackdrops() {
    std::optional<bool> software;
    for (const auto& [sid, host] : backdrop_hosts_) {
      if (!backdrop_.HasSurface(sid)) continue;
      views::Widget* widget = host ? host->GetWidget() : nullptr;
      HWND hwnd = widget ? views::HWNDForWidget(widget) : nullptr;
      const bool sw = backdrop_.HasActiveSides(sid)
                          ? (software ? *software : *(software = IsBackdropSoftwareRenderer()))
                          : false;
      backdrop_.SyncSurface(sid, hwnd, ResolveSurfaceScale(sid, host.get(), hwnd), sw);
    }
  }
  double ResolveSurfaceScale(int32_t sid,
                             views::NativeViewHost* host,
                             HWND hwnd) const {
    if (auto it = surfaces_.find(sid);
        it != surfaces_.end() && it->second.layer.device_scale_factor() > 0.0f) {
      return it->second.layer.device_scale_factor();
    }
    if (host && host->GetWidget()) {
      if (auto* compositor = host->GetWidget()->GetCompositor();
          compositor && compositor->device_scale_factor() > 0.0f) {
        return compositor->device_scale_factor();
      }
    }
    if (hwnd && ::IsWindow(hwnd)) {
      if (const UINT dpi = ::GetDpiForWindow(hwnd); dpi > 0) {
        return static_cast<double>(dpi) / 96.0;
      }
    }
    return 1.0;
  }
  static int OnSetBackdropRect(void* ctx,
                               int id,
                               int side,
                               double x,
                               double y,
                               double w,
                               double h,
                               double radius) {
    auto* self = static_cast<RemoteHostWin*>(ctx);
    if (!self || self->is_fallen_back() || id <= 0) return 0;
    views::NativeViewHost* host = self->FindBackdropHost(id);
    views::Widget* widget = host ? host->GetWidget() : nullptr;
    HWND hwnd = widget ? views::HWNDForWidget(widget) : nullptr;
    if (w > 0.0 && h > 0.0 && host) {
      gfx::Point origin;
      views::View::ConvertPointToWidget(host, &origin);
      x += origin.x();
      y += origin.y();
    }
    const double scale = self->ResolveSurfaceScale(id, host, hwnd);
    const bool software =
        (w > 0.0 && h > 0.0) ? self->IsBackdropSoftwareRenderer() : false;
    return self->backdrop_.SetBackdropRect(
               id, hwnd, side, {x, y, w, h, radius}, scale, software)
               ? 1
               : 0;
  }
  static int OnSetBackdropOpacity(void* ctx, int id, double opacity) {
    auto* self = static_cast<RemoteHostWin*>(ctx);
    if (!self || self->is_fallen_back() || id <= 0) return 0;
    return self->backdrop_.SetBackdropOpacity(id, opacity) ? 1 : 0;
  }
  static void OnRequestDrag(void* ctx, int id) {
    if (auto* v = static_cast<RemoteHostWin*>(ctx)->FindInputView(id)) v->RequestNativeDrag();
  }
  static void Submitted(const viz::LocalSurfaceId& source, const viz::CompositorFrame& frame) {
    for (auto& [id, s] : Get().surfaces_)
      if (!s.NeedsBind() && s.watch) s.watch->Submitted(source, frame);
  }
  static void Wake(void* context) {
    auto* self = static_cast<RemoteHostWin*>(context);
    if (!self->ui_->BelongsToCurrentThread()) {
      self->ui_->PostTask(FROM_HERE, base::BindOnce(&RemoteHostWin::OnWakeOnUiThread, base::Unretained(self)));
      return;
    }
    self->OnWakeOnUiThread();
  }
  void OnWakeOnUiThread() {
    if (policy_.is_fallen_back()) return;
    wake_pending_ = true;
    if (in_tick_ || pacing_settling_) return;
    wake_immediate_ = true;
    Schedule(0);
  }
  bool ConfigureSurface(SurfaceWin& s,
                        views::NativeViewHost* host,
                        int radius) {
    if (!s.wake) s.wake = base::BindRepeating(&RemoteHostWin::Schedule, base::Unretained(this), 0);
    const bool unparking = host && s.parked;
    s.parked = false;
    if (!host) {
      s.ReleaseShowLock();
      s.watch.reset();
    }
    auto* parent = host ? host->layer() : nullptr;
    if (parent != s.layer.parent()) {
      if (auto* old = s.layer.parent()) {
        s.dirty = true;
        old->Remove(&s.layer);
        s.Clear();
      }
      if (parent) {
        parent->Add(&s.layer);
        s.layer.SetFillsBoundsOpaquely(false);
      }
      s.dirty = true;
    }
    gfx::Size size = host ? host->size() : gfx::Size();
    s.ObserveVisibility();
    s.Resize(size);
    if (s.NeedsBind()) s.ResetWatch();
    s.layer.SetRoundedCornerRadius(gfx::RoundedCornersF((std::max)(0, radius)));
    return unparking && s.layer.parent() == parent && s.layout == size &&
           s.scale == s.layer.device_scale_factor() && s.binding.serial != 0 && !s.NeedsBind();
  }
  void SchedulePendingWake(SurfaceWin* preferred = nullptr) {
    if (policy_.is_fallen_back() || !wake_pending_) return;
    if (wake_immediate_) Schedule(0);
    else ScheduleVsync(FindVisibleCompositor(preferred));
  }
  void Schedule(int delay = 8) {
    if (policy_.is_fallen_back() || retry_pending_) return;
    if (!delay || !timer_.IsRunning())
      timer_.Start(FROM_HERE, base::Milliseconds(delay), this, &RemoteHostWin::Tick);
  }
  ui::Compositor* FindVisibleCompositor(SurfaceWin* preferred = nullptr) {
    if (preferred)
      if (auto* c = preferred->layer.GetCompositor(); c && c->IsVisible()) return c;
    for (auto& [id, s] : surfaces_)
      if (s.Showing())
        if (auto* c = s.layer.GetCompositor(); c && c->IsVisible()) return c;
    return nullptr;
  }
  void DetachVsync(bool force = false) {
    ui::Compositor* const current = vsync_compositor_;
    if (!vsync_step_.OnDetach(current, force)) return;
    vsync_compositor_->RemoveAnimationObserver(this);
    vsync_compositor_ = nullptr;
  }
  void ScheduleVsync(ui::Compositor* compositor) {
    if (policy_.is_fallen_back() || retry_pending_) return;
    ui::Compositor* const current = vsync_compositor_;
    const auto action = vsync_step_.OnSchedule(
        current, compositor, compositor && compositor->IsVisible());
    if (action.detach_current) {
      vsync_compositor_->RemoveAnimationObserver(this);
      vsync_compositor_ = nullptr;
    }
    if (action.attach_target) {
      vsync_compositor_ = compositor;
      vsync_compositor_->AddAnimationObserver(this);
    }
    Schedule(kVsyncFallbackMs);
  }
  void OnAnimationStep(base::TimeTicks) override {
    ui::Compositor* const current = vsync_compositor_;
    if (!vsync_step_.BeginStep(current)) return;
    if (!retry_pending_) Tick();
    ui::Compositor* const after = vsync_compositor_;
    if (vsync_step_.EndStep(after)) DetachVsync(/*force=*/true);
  }
  void OnCompositingShuttingDown(ui::Compositor* compositor) override {
    if (compositor != vsync_compositor_) return;
    DetachVsync(/*force=*/true);
    if (!policy_.is_fallen_back()) Schedule(0);
  }
  void ReportFallbackToSentry() const {
    const auto* cmd = base::CommandLine::ForCurrentProcess();
    const bool gpu_disabled_by_switch =
        cmd && (cmd->HasSwitch("disable-gpu") ||
                cmd->HasSwitch("disable-gpu-compositing"));
    uint32_t max_consecutive_failures =
        policy_.pre_reset_consecutive_failures();
    for (const auto& [id, s] : surfaces_) {
      if (s.encode_retry.consecutive_failures > max_consecutive_failures) {
        max_consecutive_failures = s.encode_retry.consecutive_failures;
      }
    }
    const uint32_t surface_count =
        surfaces_.size() > UINT32_MAX
            ? UINT32_MAX
            : static_cast<uint32_t>(surfaces_.size());
    const WinRemoteFallbackReportSnapshot snapshot{
        .reason = policy_.trip_reason(),
        .surface_count = surface_count,
        .consecutive_failures = max_consecutive_failures,
        .gpu_restarts = policy_.total_recoveries(),
    };
    static std::atomic<bool> g_fallback_dump_reported{false};
    DispatchWinRemoteFallbackReport(
        snapshot, gpu_disabled_by_switch, g_fallback_dump_reported,
        [](WinRemoteFallbackReportSnapshot snap) {
          base::ThreadPool::PostTask(
              FROM_HERE,
              {base::MayBlock(),
               base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
              base::BindOnce(&EmitWinRemoteFallbackCrashDump, snap));
        });
  }
  void ApplyDecision(WinRemoteDecision decision) {
    if (decision.action == WinRemoteAction::kDisableRemote) {
      TripFallback(decision.reason);
      return;
    }
    if (decision.action == WinRemoteAction::kRebuildRemote) {
      if (in_tick_) {
        deferred_rebuild_epoch_ = decision.epoch;
        retry_pending_ = true;
        return;
      }
      FinishRebuild(decision.epoch);
    }
  }
  void FinishRebuild(uint64_t epoch) {
    uint32_t max_consecutive_failures = 0;
    for (const auto& [id, s] : surfaces_) {
      if (s.encode_retry.consecutive_failures > max_consecutive_failures) {
        max_consecutive_failures = s.encode_retry.consecutive_failures;
      }
    }
    policy_.NotePreResetConsecutiveFailures(max_consecutive_failures);
    for (const auto& [id, _] : surfaces_)
      zan::SyncWinRemoteSurfacePause(api_, id, true);
    ResetGpu();
    if (api_ && !api_->restart(epoch)) {
      LOG(ERROR) << "[zan-remote-win] restart failed at epoch=" << epoch
                 << "; disabling remote host and failing open to native chrome";
      policy_.TripPermanentFailure(WinRemoteFallbackReason::kPermanentHostFailure);
      TripFallback(WinRemoteFallbackReason::kPermanentHostFailure);
      return;
    }
    policy_.ClearPreResetConsecutiveFailures();
    DetachVsync(/*force=*/true);
    retry_pending_ = true;
    timer_.Start(FROM_HERE, base::Milliseconds(kRetryBackoffMs), this, &RemoteHostWin::Tick);
  }
  void TripFallback(WinRemoteFallbackReason reason) {
    LOG(ERROR) << "[zan-remote-win] circuit breaker tripped: reason=" << WinRemoteFallbackReasonName(reason);
    policy_.RecordTripReason(reason);
    timer_.Stop();
    DetachVsync(/*force=*/true);
    if (in_tick_) {
      deferred_trip_reset_ = true;
      return;
    }
    FinishTrip();
  }
  void FinishTrip() {
    if (trip_notified_) return;
    trip_notified_ = true;
    ReportFallbackToSentry();
    gpu_data_observation_.Reset();
    if (receipts_) cc::SetZanFrameObserver(nullptr);
    ax_trees_.clear();
    ax_tree_pending_sync_.clear();
    ime_states_.clear();
    ResetGpu();
    fallback_callbacks_.Notify();
    while (!input_views_.empty()) {
      DetachView(input_views_.begin()->first);
    }
  }
  void Rebind(SurfaceWin& s, int id, bool show) {
    s.ResetWatch();
    if (auto stale = std::exchange(s.parked_cancel, std::nullopt)) api_->retire(*stale, 0);
    s.flow.DiscardPending([this](Lease key) { api_->retire(key, 1); });
    if (!show) {
      s.ReleaseShowLock();
      s.Clear();
    }
    if (s.flow.busy() || s.unbinding) return;
    if (s.binding.serial) {
      s.unbinding = true;
      Send(Action::kUnbind, s.binding, nullptr, {});
    } else if (show) {
      s.scale = s.layer.device_scale_factor();
      s.resizing = false;
      const auto& t = s.target;
      s.dirty = t == gfx::Rect(s.layout)
                    ? !api_->resize(id, t.width(), t.height(), s.scale)
                    : !api_->resize_region(id, s.layout.width(), s.layout.height(), s.scale,
                                           {t.x(), t.y(), t.width(), t.height(), 0});
    }
  }
  void Tick() {
    if (policy_.is_fallen_back()) return;
    retry_pending_ = false;
    DetachVsync();
    timer_.Stop();
    if (channel_ && channel_->IsLost()) {
      Lost();
      return;
    }
    const WinGpuState gpu_state = QueryWinGpuState(channel_.get());
    if (!gpu_state.compositing_available) {
      ApplyDecision(policy_.TripPermanentFailure(
          WinRemoteFallbackReason::kGpuCompositingUnavailable));
      return;
    }
    if (const auto luid_check = policy_.OnAdapterLuid(gpu_state.luid);
        luid_check.action != WinRemoteAction::kUseRemote) {
      ApplyDecision(luid_check);
      return;
    }
    const int64_t now_ms = NowMsInt();
    int min_retry_delay_ms = 0;
    bool can_tick = false;
    for (auto it = surfaces_.begin(); it != surfaces_.end();) {
      auto& [id, s] = *it;
      auto* compositor = s.layer.GetCompositor();
      bool mounted = s.layer.parent() && !s.layout.IsEmpty();
      s.ObserveVisibility();
      bool show = s.CanProduceFrame();
      if (show != s.visible) {
        s.visible = show;
        if (!s.parked && (!show || !s.binding.serial)) s.dirty = true;
      }
      if (show && !provider_) {
        provider_ = compositor->context_factory()->SharedMainThreadRasterContextProvider();
        if (provider_) provider_->AddObserver(this);
      }
      if (s.scale != s.layer.device_scale_factor() || !mounted) s.dirty = true;
      const int retry_rem = show ? s.encode_retry.DelayRemainingMs(now_ms) : 0;
      if (retry_rem > 0) {
        zan::SyncWinRemoteSurfacePause(api_, id, true);
        if (min_retry_delay_ms == 0 || retry_rem < min_retry_delay_ms)
          min_retry_delay_ms = retry_rem;
        ++it;
        continue;
      }
      if (s.NeedsBind()) {
        Rebind(s, id, show);
        if (!s.layer.parent() && !s.binding.serial) {
          top_resize_passthrough_dip_.erase(id);
          it = surfaces_.erase(it);
          continue;
        }
      }
      if (!s.NeedsBind() && !s.parked) FlushDeferredAxTree(id);
      if (!s.NeedsBind() && show && channel_) SubmitNext(s);
      if (policy_.is_fallen_back() || retry_pending_) return;
      const bool ready = zan::IsWinRemoteSurfaceReadyToTick(s, show);
      if (!ready) zan::SyncWinRemoteSurfacePause(api_, id, true);
      can_tick |= ready;
      ++it;
    }
    if (!can_tick) {
      if (min_retry_delay_ms > 0) Schedule(min_retry_delay_ms);
      return;
    }
    if (!channel_) {
      for (const auto& entry : surfaces_)
        zan::SyncWinRemoteSurfacePause(api_, entry.first, true);
      if (!connecting_) {
        connecting_ = true;
        content::GetGpuChannelEstablishFactory()->EstablishGpuChannel(
            base::BindOnce(&RemoteHostWin::Connected, base::Unretained(this), policy_.epoch()));
      }
      return;
    }
    in_tick_ = true;
    for (auto& [id, s] : surfaces_) {
      if (zan::IsWinRemoteSurfaceReadyToTick(s, s.CanProduceFrame()))
        zan::SyncWinRemoteSurfacePause(api_, id, false);
    }
    wake_pending_ = wake_immediate_ = false;
    api_->tick(NowMs());
    in_tick_ = false;
    if (policy_.is_fallen_back()) {
      deferred_rebuild_epoch_.reset();
      if (std::exchange(deferred_trip_reset_, false)) FinishTrip();
      return;
    }
    if (auto rebuild_epoch = std::exchange(deferred_rebuild_epoch_, std::nullopt)) {
      FinishRebuild(*rebuild_epoch);
      return;
    }
    for (auto key : std::exchange(skipped_, {})) api_->retire(key, 0);
    bool any_busy = false;
    for (auto& [id, s] : surfaces_) {
      if (ShouldReleaseShowLockAfterPrepareTick(s.preparing, s.flow.busy(), s.unbinding, s.NeedsBind()))
        s.ReleaseShowLock();
      else if (ShouldReleasePreShowCloakAfterTick(s.IsCloakedWaitingForFrame(),
                                                  s.NeedsBind(), s.flow.busy(),
                                                  s.unbinding))
        s.ReleasePreShowCloak();
      if (!zan::IsWinRemoteSurfaceReadyToTick(s, s.CanProduceFrame()))
        zan::SyncWinRemoteSurfacePause(api_, id, true);
      any_busy |= s.flow.busy();
    }
    if (!any_busy) SchedulePendingWake();
    if (min_retry_delay_ms > 0) Schedule(min_retry_delay_ms);
  }
  void Connected(uint64_t epoch, scoped_refptr<gpu::GpuChannelHost> channel) {
    if (policy_.is_fallen_back() || epoch != policy_.epoch()) return;
    connecting_ = false;
    if (!channel || !channel->AddObserverIfNotAlreadyLost(this)) {
      ApplyDecision(policy_.OnDeviceLost(NowMsInt()));
      return;
    }
    channel_ = std::move(channel);
    images_ = channel_->CreateClientSharedImageInterface();
    backdrop_.InvalidateSupportCache();
    SyncAllBackdrops();
    Schedule(0);
  }
  void OnGpuChannelLost() override {
    ui_->PostTask(FROM_HERE, base::BindOnce([] {
      auto& host = Get();
      if (host.channel_ && host.channel_->IsLost()) host.Lost();
    }));
  }
  void OnGpuInfoUpdate() override {
    ui_->PostTask(FROM_HERE, base::BindOnce([] {
      auto& host = Get();
      if (host.policy_.is_fallen_back()) return;
      auto* gpu = content::GpuDataManager::GetInstance();
      const bool uses_swiftshader = gpu && gpu->GetGPUInfo().UsesSwiftShader();
      if (ShouldTripWinRemoteOnGpuInfoUpdate(IsWinGpuCompositingDisabled(),
                                             uses_swiftshader)) {
        host.ApplyDecision(host.policy_.TripPermanentFailure(
            WinRemoteFallbackReason::kGpuCompositingUnavailable));
      }
    }));
  }
  void OnContextLost() override { Lost(); }
  void Lost() {
    backdrop_.ReleaseAll();
    if (!policy_.is_fallen_back()) ApplyDecision(policy_.OnDeviceLost(NowMsInt()));
  }
  void ResetGpu() {
    timer_.Stop();
    DetachVsync(/*force=*/true);
    skipped_.clear();
    deferred_rebuild_epoch_.reset();
    in_tick_ = pacing_settling_ = wake_pending_ = wake_immediate_ = connecting_ = false;
    if (provider_) {
      provider_->RemoveObserver(this);
      provider_.reset();
    }
    if (channel_) channel_->RemoveObserver(this);
    replies_.Clear();
    for (auto& [id, s] : surfaces_) {
      s.ReleaseShowLock();
      s.ResetWatch();
      if (policy_.is_fallen_back()) {
        s.watch.reset();
        s.visibility.Reset();
        if (auto* parent = s.layer.parent()) parent->Remove(&s.layer);
      }
      s.Clear();
      s.binding = {};
      s.parked_serial = 0;
      s.parked_cancel.reset();
      s.pool.Clear();
      s.encode_retry.Reset();
      s.flow = {};
      s.draw_verify = {};
      s.resizing = s.unbinding = false;
      s.dirty = !policy_.is_fallen_back();
    }
    if (policy_.is_fallen_back()) {
      surfaces_.clear();
      top_resize_passthrough_dip_.clear();
    }
    images_.reset();
    channel_.reset();
  }
  static int Packet(void* context, Lease key, const uint8_t* bytes, size_t size, uint32_t flags) {
    auto& self = *static_cast<RemoteHostWin*>(context);
    if (self.policy_.is_fallen_back() || self.deferred_rebuild_epoch_.has_value()) return 0;
    auto it = self.surfaces_.find(key.surface);
    if (it != self.surfaces_.end() && it->second.parked) {
      if (key.epoch != self.policy_.epoch() || key.slot >= 3) return 0;
      auto& s = it->second;
      if (!s.NeedsBind() && s.binding.serial && key.generation == s.binding.generation) {
        if (s.parked_cancel) self.skipped_.push_back(*s.parked_cancel);
        s.parked_cancel = key;
        return 1;
      }
      self.skipped_.push_back(key);
      return 1;
    }
    if (it == self.surfaces_.end() || it->second.NeedsBind() ||
        !it->second.visible || !it->second.CanProduceFrame()) {
      if (it != self.surfaces_.end() && !it->second.CanProduceFrame()) it->second.dirty = true;
      self.skipped_.push_back(key);
      return 1;
    }
    auto& s = it->second;
    if (key.epoch != self.policy_.epoch() || key.slot >= 3 || !bytes || !size || size > 8 * 1024 * 1024)
      return 0;
    const auto region = self.api_->region(key.surface);
    gfx::Rect target(s.layout);
    if (region.width) {
      target = gfx::Rect(region.x, region.y, region.width, region.height);
      if (target.IsEmpty() || !gfx::Rect(s.layout).Contains(target)) return self.Reject(s);
    }
    if (target != s.target) {
      s.target = target;
      s.dirty = true;
      self.skipped_.push_back(key);
      self.Schedule(0);
      return 1;
    }
    auto packet = base::ReadOnlySharedMemoryRegion::Create(size);
    if (!packet.IsValid()) return self.Reject(s);
    std::memcpy(packet.mapping.data(), bytes, size);
    if (!s.flow.Push(key, flags == 3, std::move(packet.region), region.shade,
                     s.watch ? s.watch->ticket() : 0))
      return self.Reject(s);
    self.SubmitNext(s);
    return 1;
  }
  int Reject(SurfaceWin& s) {
    s.dirty = true;
    Schedule();
    return 0;
  }
  bool CreateBuffer(SurfaceWin& s, Pool::Buffer& buffer) {
    const auto& target = s.target;
    const gfx::Size pixels(ZanRemotePixelExtent(target.x(), target.width(), s.scale),
                           ZanRemotePixelExtent(target.y(), target.height(), s.scale));
    gpu::SharedImageInfo info(
        viz::SinglePlaneFormat::kBGRA_8888, pixels, gfx::ColorSpace::CreateSRGB(),
        kTopLeft_GrSurfaceOrigin, kPremul_SkAlphaType,
        gpu::SHARED_IMAGE_USAGE_DISPLAY_READ | gpu::SHARED_IMAGE_USAGE_WEBGPU_WRITE,
        gpu::kZanUISharedImage);
    buffer.image = images_->CreateSharedImage(info, gpu::kNullSurfaceHandle);
    if (!buffer.image) return false;
    buffer.token = buffer.image->creation_sync_token();
    return true;
  }
  void SubmitNext(SurfaceWin& s) {
    if (policy_.is_fallen_back() || retry_pending_ || s.parked ||
        s.NeedsBind() || !s.flow.ready() || (s.watch && s.watch->waiting()))
      return;
    bool create_failed = false;
    auto* buffer = s.pool.Acquire([&](Pool::Buffer& fresh) {
      if (!CreateBuffer(s, fresh)) {
        create_failed = true;
        return false;
      }
      return true;
    });
    if (!buffer) {
      if (create_failed) {
        s.dirty = true;
        ApplyDecision(policy_.OnDeviceLost(NowMsInt()));
      }
      return;
    }
    auto& frame = s.flow.Start();
    buffer->lease = frame.key;
    s.binding = frame.key;
    s.frame_target = s.target;
    s.frame_layout = s.layout;
    s.frame_scale = s.scale;
    Send(Action::kDraw, frame.key, buffer, std::move(frame.packet));
  }
  void Send(Action action, Lease key, Pool::Buffer* buffer,
            base::ReadOnlySharedMemoryRegion packet, bool retire_on_release = false) {
    auto f = gpu::mojom::ZanFrame::New();
    f->action = action;
    f->mailbox = buffer ? buffer->image->mailbox() : gpu::Mailbox();
    f->epoch = key.epoch;
    f->generation = key.generation;
    f->serial = key.serial;
    f->surface = key.surface;
    f->slot = key.slot;
    f->packet = std::move(packet);
    Reply reply{key, action, buffer ? buffer->id : 0, retire_on_release};
    replies_.Add(this, f->client.InitWithNewPipeAndPassReceiver(), reply);
    if (action == Action::kUnbind) {
      channel_->SubmitZanFrame(std::move(f), {});
      return;
    }
    std::vector<gpu::SyncToken> deps;
    if (buffer->token.HasData()) deps.push_back(buffer->token);
    buffer->token = channel_->SubmitZanFrame(std::move(f), std::move(deps));
    buffer->image->UpdateDestructionSyncToken(buffer->token);
    if (action == Action::kDraw) {
      if (!buffer->token.verified_flush()) StartVerify(reply, buffer->token);
      else if (auto* surface = ForReply(reply)) surface->draw_verify = {};
    }
  }
  SurfaceWin* ForReply(Reply reply) {
    const auto key = reply.key;
    auto it = surfaces_.find(key.surface);
    if (key.epoch != policy_.epoch() || it == surfaces_.end() ||
        it->second.binding.generation != key.generation ||
        it->second.unbinding != (reply.action == Action::kUnbind))
      return nullptr;
    return &it->second;
  }
  void StartVerify(Reply reply, gpu::SyncToken token) {
    auto* surface = ForReply(reply);
    if (!surface) return;
    surface->draw_verify = {reply.key, reply.buffer_id, token, true, false, false, false, false};
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
        base::BindOnce([](scoped_refptr<gpu::SharedImageInterface> images, gpu::SyncToken sync) {
          images->VerifySyncToken(sync);
          return sync;
        }, images_, token),
        base::BindOnce(&RemoteHostWin::OnSyncTokenVerified, base::Unretained(this), reply));
  }
  void OnSyncTokenVerified(Reply reply, gpu::SyncToken token) {
    if (policy_.is_fallen_back() || reply.key.epoch != policy_.epoch()) return;
    if (!channel_ || channel_->IsLost()) {
      if (channel_) Lost();
      return;
    }
    auto* surface = ForReply(reply);
    if (!surface || !surface->draw_verify.Matches(reply.key, reply.buffer_id)) return;
    auto* buffer = surface->pool.FindInUse(reply.buffer_id, reply.key);
    if (!buffer) {
      surface->draw_verify = {};
      return;
    }
    surface->draw_verify.token = token;
    surface->draw_verify.verified = true;
    buffer->token = token;
    if (!surface->draw_verify.done) return;
    const bool success = surface->draw_verify.success;
    const bool settling = surface->draw_verify.settling;
    surface->draw_verify = {};
    Resolve(reply, success, settling, token);
  }
  void DeliverReport(const std::optional<std::vector<uint8_t>>& report) {
    if (!reports_ || !report || report->empty()) return;
    const uint8_t* data = report->data();
    const size_t total = report->size();
    constexpr size_t kReportV3Header = 56;
    constexpr size_t kReportV3Record = 16;
    size_t offset = 0;
    while (total - offset >= kReportV3Header) {
      uint32_t ver = 0;
      uint32_t count = 0;
      std::memcpy(&ver, data + offset, sizeof(ver));
      std::memcpy(&count, data + offset + 4, sizeof(count));
      if (ver != 3u) break;
      const uint64_t pkt_len =
          kReportV3Header + uint64_t{count} * kReportV3Record;
      if (pkt_len > total - offset) break;
      api_->report(data + offset, static_cast<size_t>(pkt_len));
      offset += static_cast<size_t>(pkt_len);
    }
    if (offset == 0) {
      api_->report(data, total);
    }
  }
  void Done(bool success, bool settling, const std::optional<std::vector<uint8_t>>& report) override {
    Reply reply = replies_.current_context();
    replies_.Remove(replies_.current_receiver());
    if (policy_.is_fallen_back() || reply.key.epoch != policy_.epoch()) return;
    auto key = reply.key;
    auto* surface = ForReply(reply);
    if (reply.action == Action::kDraw && !success) {
      if (!surface) {
        DeliverReport(report);
        return;
      }
      auto* buffer = surface->pool.FindInUse(reply.buffer_id, key);
      if (!buffer) {
        DeliverReport(report);
        return;
      }
      gpu::SyncToken token = buffer->token;
      surface->draw_verify = {};
      Resolve(reply, false, settling, token, report);
      return;
    }
    DeliverReport(report);
    if (!surface) return;
    gpu::SyncToken token;
    if (reply.action != Action::kUnbind) {
      auto* buffer = surface->pool.FindInUse(reply.buffer_id, key);
      if (!buffer) return;
      token = buffer->token;
    }
    if (reply.action == Action::kDraw) {
      if (surface->draw_verify.Matches(key, reply.buffer_id)) {
        if (surface->draw_verify.verified) {
          token = surface->draw_verify.token;
          surface->draw_verify = {};
          Resolve(reply, true, settling, token);
          return;
        }
        surface->draw_verify.done = surface->draw_verify.success = true;
        surface->draw_verify.settling = settling;
        return;
      }
      if (!token.verified_flush()) {
        StartVerify(reply, token);
        surface->draw_verify.done = surface->draw_verify.success = true;
        surface->draw_verify.settling = settling;
        return;
      }
    }
    Resolve(reply, success, settling, token);
  }
  void Resolve(Reply reply, bool success, bool settling, gpu::SyncToken token,
               const std::optional<std::vector<uint8_t>>& failed_report = std::nullopt) {
    auto [key, action, buffer_id, retire_on_release] = reply;
    if (policy_.is_fallen_back() || key.epoch != policy_.epoch()) return;
    if (channel_->IsLost()) {
      Lost();
      return;
    }
    auto* surface = ForReply(reply);
    if (!surface) return;
    auto& s = *surface;
    bool reschedule_now = false;
    bool presented_frame = false;
    if (action == Action::kUnbind) {
      s.unbinding = false;
      s.binding = {};
      s.parked_serial = 0;
      s.parked_cancel.reset();
      s.pool.Clear();
      s.draw_verify = {};
      if (ShouldReleaseShowLockOnUnbindDone(s.preparing, s.CanProduceFrame()))
        s.ReleaseShowLock(s.IsCloakedWaitingForFrame() && s.CanProduceFrame());
    } else if (action == Action::kRelease) {
      if (!s.pool.ReleaseBuffer(buffer_id, key, token)) return;
      if (!success) s.dirty = true;
      if (s.dirty) s.ResetWatch();
      if (retire_on_release && (!s.watch || !s.watch->DeferRelease(key))) api_->retire(key, !success);
      SubmitNext(s);
    } else {
      auto* buffer = s.pool.FindInUse(buffer_id, key);
      if (!buffer) {
        if (!success) DeliverReport(failed_report);
        if (!s.flow.busy() && !s.unbinding) s.ReleaseShowLock();
        return;
      }
      auto frame = s.flow.Finish(key);
      if (!frame) {
        if (!success) DeliverReport(failed_report);
        if (!s.flow.busy() && !s.unbinding) s.ReleaseShowLock();
        return;
      }
      buffer->token = token;
      bool keep_show_lock = false;
      bool keep_cloak = false;
      bool arm_cloak_uncloak = false;
      if (!success) {
        const bool device_preserved = failed_report.has_value();
        s.pool.ReleaseBuffer(buffer_id, key, token);
        s.dirty = true;
        api_->retire(key, 1);
        DeliverReport(failed_report);
        s.ReleaseShowLock();
        if (!device_preserved) {
          ApplyDecision(policy_.OnDeviceLost(NowMsInt()));
          return;
        }
        const int retry_delay_ms = s.encode_retry.RecordFailure(NowMsInt());
        if (retry_delay_ms <= 0) {
          ApplyDecision(policy_.TripPermanentFailure(
              WinRemoteFallbackReason::kPermanentHostFailure));
          return;
        }
        zan::SyncWinRemoteSurfacePause(api_, key.surface, true);
        Schedule(retry_delay_ms);
        return;
      } else if (s.dirty || !s.visible || !s.CanProduceFrame() || !token.verified_flush()) {
        if (!s.parked || !token.verified_flush()) s.dirty = true;
        keep_cloak = ShouldKeepPreShowCloakOnDirtyResolve(
            s.IsCloakedWaitingForFrame(), s.dirty, s.CanProduceFrame());
        Send(Action::kRelease, key, buffer, {}, /*retire_on_release=*/true);
      } else if (key.serial <= s.parked_serial) {
        Send(Action::kRelease, key, buffer, {}, /*retire_on_release=*/true);
        keep_show_lock = s.preparing;
        keep_cloak = s.IsCloakedWaitingForFrame();
        reschedule_now = true;
      } else if (s.watch && s.watch->ticket() && frame->ticket != s.watch->ticket()) {
        Send(Action::kRelease, key, buffer, {}, /*retire_on_release=*/true);
      } else {
        auto res = viz::TransferableResource::Make(
            buffer->image, viz::TransferableResource::ResourceSource::kUI, buffer->token);
        res.synchronization_type =
            viz::TransferableResource::SynchronizationType::kGpuCommandsCompleted;
        s.InstallFrameBounds();
        const bool watched = s.watch && s.watch->ticket();
        s.layer.SetTransferableResource(
            res, base::BindOnce(&RemoteHostWin::Release, base::Unretained(this),
                                buffer_id, key, buffer->image, watched),
            s.frame_target.size());
        presented_frame = true;
        policy_.OnPresentSuccess(NowMsInt());
        s.encode_retry.Reset();
        if (!watched) api_->retire(key, 0);
        s.Shade(frame->shade);
        if (watched && !s.NeedsBind()) s.watch->Begin(key, s.layer, buffer->image, buffer->token, frame->ticket);
        s.layer.SchedulePaint(gfx::Rect(s.frame_target.size()));
        keep_cloak = true;
        arm_cloak_uncloak = true;
        if (settling) {
          pacing_settling_ = true;
          api_->invalidate(key.surface);
          pacing_settling_ = false;
          ScheduleVsync(FindVisibleCompositor(&s));
        }
      }
      if (!keep_show_lock) s.ReleaseShowLock(keep_cloak);
      if (arm_cloak_uncloak) s.ArmPreShowCloakUncloak();
      SubmitNext(s);
    }
    if (policy_.is_fallen_back()) return;
    auto sit = surfaces_.find(key.surface);
    if (sit == surfaces_.end()) return;
    [&](auto* self) {
      bool deferred_wake = false;
      if constexpr (requires {
                      self->wake_pending_;
                      self->wake_immediate_;
                    }) {
        deferred_wake = self->wake_pending_ && !self->wake_immediate_;
      }
      if (zan::IsWinRemoteSurfaceReadyToTick(sit->second,
                                             sit->second.CanProduceFrame())) {
        const bool suppress_immediate =
            zan::ShouldSuppressImmediateWinRemoteUnpauseWake(
                settling, deferred_wake, presented_frame);
        const bool prev = suppress_immediate
                              ? std::exchange(self->pacing_settling_, true)
                              : self->pacing_settling_;
        zan::SyncWinRemoteSurfacePause(self->api_, key.surface, false);
        if (suppress_immediate) self->pacing_settling_ = prev;
      } else {
        zan::SyncWinRemoteSurfacePause(self->api_, key.surface, true);
      }
    }(this);
    if (sit->second.NeedsBind() || reschedule_now) Schedule(0);
    else SchedulePendingWake(&sit->second);
  }
  void Release(uint64_t buffer_id, Lease key, Image image, bool retire_on_release,
               const gpu::SyncToken& token, bool lost) {
    if (token.HasData()) image->UpdateDestructionSyncToken(token);
    if (policy_.is_fallen_back() || key.epoch != policy_.epoch()) return;
    auto it = surfaces_.find(key.surface);
    if (it == surfaces_.end() || !it->second.Accepts(key)) return;
    auto& s = it->second;
    auto* buffer = s.pool.FindInUse(buffer_id, key);
    if (!buffer || buffer->image != image) return;
    if (lost) {
      s.dirty = true;
      s.ResetWatch();
    }
    buffer->token = token;
    Send(Action::kRelease, key, buffer, {}, retire_on_release);
  }

  const scoped_refptr<base::SingleThreadTaskRunner> ui_ =
      base::SingleThreadTaskRunner::GetCurrentDefault();
  raw_ptr<const ZanRemoteWinApi> api_ = nullptr;
  scoped_refptr<viz::RasterContextProvider> provider_;
  scoped_refptr<gpu::GpuChannelHost> channel_;
  scoped_refptr<gpu::SharedImageInterface> images_;
  mojo::ReceiverSet<gpu::mojom::ZanFrameClient, Reply> replies_;
  std::map<int, SurfaceWin> surfaces_;
  std::map<int32_t, raw_ptr<ZanRemoteInputViewWin>> input_views_;
  std::map<int32_t, raw_ptr<views::NativeViewHost>> input_hosts_;
  std::map<int32_t, raw_ptr<views::NativeViewHost>> backdrop_hosts_;
  std::map<int32_t, int> top_resize_passthrough_dip_;
  struct RemoteImeState {
    bool active = false;
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
  };
  std::map<int32_t, RemoteAxTree> ax_trees_;
  std::unordered_set<int32_t> ax_tree_pending_sync_;
  std::map<int32_t, RemoteImeState> ime_states_;
  ZanRemoteBackdropWin backdrop_;
  std::vector<Lease> skipped_;
  WinRemoteWinPolicy policy_;
  bool connecting_ = false, receipts_ = false, lazy_boost_css_ = false, omnibox_delta_ = false,
       split_header_ = false, reports_ = false, pacing_settling_ = false, in_tick_ = false,
       wake_pending_ = false, wake_immediate_ = false, retry_pending_ = false,
       deferred_trip_reset_ = false, trip_notified_ = false;
  std::optional<uint64_t> deferred_rebuild_epoch_;
  uint32_t ui_capabilities_ = 0;
  const ZanWebViewApi* (*webview_api_getter_)() = nullptr;
  raw_ptr<const ZanWebViewApi> webview_api_ = nullptr;
  bool webview_api_init_failed_ = false;
  base::RepeatingClosureList fallback_callbacks_;
  base::CallbackListSubscription backdrop_fallback_sub_;
  base::ScopedObservation<content::GpuDataManager,
                          content::GpuDataManagerObserver>
      gpu_data_observation_{this};
  raw_ptr<ui::Compositor> vsync_compositor_ = nullptr;
  RemoteVsyncStepPolicy vsync_step_;
  base::OneShotTimer timer_;
};

void DetachWinRemoteSurfaceThunk(int32_t sid) {
  RemoteHostWin::Get().OnSurfaceDetached(sid);
}

}  // namespace

ZanInvarLoader* ZanInvarLoader::Remote() {
  static base::NoDestructor<ZanInvarLoader> loader;
  return loader.get();
}

ZanInvarLoader* ZanInvarLoader::RemoteIfLoaded() {
  return Remote()->is_loaded() && !RemoteHostWin::Get().is_fallen_back() ? Remote() : nullptr;
}

bool ZanInvarLoader::IsRemoteLoadAttempted() {
  return Remote()->load_attempted();
}

bool IsWinRemoteLoadAttempted() {
  return ZanInvarLoader::IsRemoteLoadAttempted();
}

const ZanWebViewApi* GetWinRemoteWebViewApi() {
  return RemoteHostWin::Get().GetWebViewApi();
}

ZanInvarLoader* ZanInvarLoader::ForSurface(std::string_view kind) {
  if (!std::ranges::any_of(kZanRemoteKinds, [kind](const auto& entry) {
        return (kWinRemoteSurfaces & entry.bit) && kind == entry.name;
      })) {
    return Get();
  }
  auto* loader = Remote();
  if (!loader->attempted_) {
    loader->attempted_ = true;
    if (const ZanRemoteWinApi* api = RemoteHostWin::Get().Start()) {
      loader->capabilities_ = ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_LITTLE_ZAN_BAR |
                              ZAN_INVAR_CAP_TOP_TOOLBAR | ZAN_INVAR_CAP_EMPTY_NTP |
                              ZAN_INVAR_CAP_SPACE_TIP;
      loader->attach_ = api->attach;
      loader->attach_ex_ = api->attach_ex;
      loader->native_view_ = &MakeWinRemoteNativeHandleThunk;
      loader->push_snapshot_ = api->snapshot;
      loader->invoke_reply_ = api->reply;
      loader->set_insets_ = api->insets;
      loader->put_site_icon_ = api->icon;
      loader->detach_ = &DetachWinRemoteSurfaceThunk;
      if (RemoteHostWin::Get().receipts())
        loader->capabilities_ |= ZAN_INVAR_CAP_PEEK_RAIL | ZAN_INVAR_CAP_PEEK_HEADER;
      if (RemoteHostWin::Get().lazy_boost_css()) loader->capabilities_ |= ZAN_INVAR_CAP_LAZY_BOOST_CSS;
      if (RemoteHostWin::Get().omnibox_delta()) loader->capabilities_ |= ZAN_INVAR_CAP_OMNIBOX_DELTA;
      if (RemoteHostWin::Get().split_header()) loader->capabilities_ |= ZAN_INVAR_CAP_SPLIT_HEADER;
      loader->capabilities_ |=
          RemoteHostWin::Get().ui_capabilities() &
          (ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL | ZAN_INVAR_CAP_FOLDER_DELETE_ASK |
           ZAN_INVAR_CAP_DOWNLOAD_FLIGHT | ZAN_INVAR_CAP_DOWNLOAD_HOLD |
           ZAN_INVAR_CAP_RAIL_IN_PLACE | ZAN_INVAR_CAP_PEEK_BAR |
           ZAN_INVAR_CAP_PERMISSION_PROMPT | ZAN_INVAR_CAP_LIVE_PAGES |
           ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN);
      loader->loaded_ = true;
    }
  }
  return (loader->is_loaded() && !RemoteHostWin::Get().is_fallen_back()) ? loader : Get();
}

void PrepareRemoteLayer(ZanInvarLoader* owner, int id, views::NativeViewHost* host, int radius) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded()) {
    RemoteHostWin::Get().SyncBackdrop(id, host);
    RemoteHostWin::Get().Prepare(id, host, radius);
  }
}
void SyncRemoteLayer(ZanInvarLoader* owner, int id, views::NativeViewHost* host, int radius) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded()) {
    RemoteHostWin::Get().SyncBackdrop(id, host);
    RemoteHostWin::Get().Sync(id, host, radius);
  }
}

void SyncRemoteSidebarLayer(ZanInvarLoader* owner,
                            int id,
                            views::NativeViewHost* host,
                            int radius,
                            bool align_right) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded()) {
    // Clip retained frames before a negative origin can cover web content.
    if (host && host->layer())
      host->layer()->SetMasksToBounds(true);
    RemoteHostWin::Get().SyncBackdrop(id, host);
    RemoteHostWin::Get().Sync(id, host, radius, align_right);
  }
}
void ParkRemoteLayer(ZanInvarLoader* owner, int id) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded() && id > 0) {
    RemoteHostWin::Get().ClearBackdrop(id);
    RemoteHostWin::Get().Park(id);
  }
}
void WatchRemotePresentation(ZanInvarLoader* owner, int id, base::RepeatingClosure changed) {
  if (owner && owner == ZanInvarLoader::RemoteIfLoaded()) RemoteHostWin::Get().Watch(id, std::move(changed));
}
bool RemoteLayerPresented(ZanInvarLoader* owner, int id) {
  return owner && owner == ZanInvarLoader::RemoteIfLoaded() && RemoteHostWin::Get().Presented(id);
}
int RemoteLayerWidth(ZanInvarLoader* owner, int id) {
  return owner && owner == ZanInvarLoader::RemoteIfLoaded() ? RemoteHostWin::Get().Width(id) : 0;
}
bool AttachWinRemoteSurfaceView(views::NativeViewHost* host, int32_t sid, bool forward_browser_shortcuts) {
  return RemoteHostWin::Get().AttachView(host, sid, forward_browser_shortcuts);
}
void SyncWinRemoteSurfaceBounds(views::NativeViewHost* host, int32_t sid) {
  RemoteHostWin::Get().SyncViewBounds(host, sid);
}
void DetachWinRemoteSurfaceView(views::NativeViewHost*, int32_t sid) {
  RemoteHostWin::Get().DetachView(sid);
}
void FocusWinRemoteSurface(views::NativeViewHost*, int32_t sid) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid)) v->RequestFocus();
}
void FocusWinRemoteSurfaceForTemporaryIme(int32_t sid) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid))
    v->FocusForTemporaryIme();
}
bool WinRemoteSurfaceHasFocus(int32_t sid) {
  auto* v = RemoteHostWin::Get().FindInputView(sid);
  return v && v->HasFocus();
}
bool WinRemoteSurfaceMounted(views::NativeViewHost* host, int32_t sid) {
  return RemoteHostWin::Get().ViewMounted(host, sid);
}
void SetWinRemoteBlurCallback(int32_t sid, base::RepeatingClosure blur) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid)) v->SetBlurCallback(std::move(blur));
}
void SetWinRemotePointerGestureCallback(
    int32_t sid,
    base::RepeatingCallback<void(bool left_down)> callback) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid))
    v->SetPointerGestureCallback(std::move(callback));
}
void SetWinRemoteFallbackFocusCallback(int32_t sid,
                                       base::RepeatingClosure fallback) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid))
    v->SetFallbackFocusCallback(std::move(fallback));
}
void SetWinRemoteTopResizePassthroughDip(int32_t sid, int dip) {
  RemoteHostWin::Get().SetTopResizePassthroughDip(sid, dip);
}
void SetWinRemotePopupShortcutTarget(int32_t sid, base::RepeatingCallback<void*()> target) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid)) v->SetPopupShortcutTarget(std::move(target));
}
bool WinRemotePointerStartedInSidebar(int32_t sid, bool keyboard) {
  auto* v = RemoteHostWin::Get().FindInputView(sid);
  return v ? v->PointerStartedInSidebar(keyboard) : keyboard;
}
void WinRemoteNotePopupPointerRequest(int32_t sid) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid)) v->NotePopupPointerRequest();
}
void WinRemoteFinishPopupPointer(int32_t sid) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid)) v->FinishPopupPointer();
}
void WinRemoteResetPopupPointer(int32_t sid) {
  if (auto* v = RemoteHostWin::Get().FindInputView(sid)) v->ResetPopupPointer();
}
bool IsWinRemoteSurfaceVisible(views::NativeViewHost* host, int32_t sid) {
  auto* v = RemoteHostWin::Get().FindInputView(sid);
  return v && host && v->parent() == host && host->IsDrawn() && !host->size().IsEmpty();
}
bool IsWinRemoteInputView(const views::View* view) {
  return RemoteHostWin::Get().FindInputViewByPtr(view) != nullptr;
}
bool WinRemoteInputViewHasActiveTextInput(const views::View* view) {
  auto* v = RemoteHostWin::Get().FindInputViewByPtr(view);
  return v && (v->GetTextInputType() != ui::TEXT_INPUT_TYPE_NONE ||
               v->HasCompositionText());
}

base::CallbackListSubscription RegisterWinRemoteFallbackCallback(
    base::RepeatingClosure callback) {
  return RemoteHostWin::Get().AddFallbackCallback(std::move(callback));
}

}  // namespace zan
