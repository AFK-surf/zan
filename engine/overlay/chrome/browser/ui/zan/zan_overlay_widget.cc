#include "chrome/browser/ui/zan/zan_overlay_widget.h"

#include "chrome/browser/ui/zan/zan_heartbeat.h"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_custom_shortcuts.h"
#include "chrome/browser/ui/zan/zan_default_browser_policy.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_live_pages_rail.h"
#include "chrome/browser/ui/zan/zan_mru_switcher.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/compositor/compositor.h"
#include "ui/display/screen.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/gfx/presentation_feedback.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/view.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/tabs/inactive_window_mouse_event_controller.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_overlay_command_policy.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#endif

#if BUILDFLAG(IS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <commctrl.h>
#include <dwmapi.h>
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "ui/views/win/hwnd_util.h"
#endif

namespace zan {

namespace {

ZanInvarLoader* OverlayLoader() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface("overlay");
#else
  return ZanInvarLoader::Get();
#endif
}

constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);
constexpr base::TimeDelta kShowActivationGrace = base::Milliseconds(300);
constexpr base::TimeDelta kDuplicateShowWindow = base::Milliseconds(150);
constexpr base::TimeDelta kHiddenOverlayReclaimDelay =
    base::Seconds(kZanHiddenOverlayReclaimDelaySeconds);
constexpr size_t kMaxWarmHiddenOverlays = 4;

std::vector<ZanOverlayWidget*>& HiddenWarmOverlays() {
  static base::NoDestructor<std::vector<ZanOverlayWidget*>> hidden;
  return *hidden;
}

// The longest the window stays unseen behind the first-run opening.
constexpr base::TimeDelta kStageLimit = base::Seconds(12);

base::DictValue RectDict(const gfx::Rect& rect) {
  base::DictValue d;
  d.Set("x", rect.x());
  d.Set("y", rect.y());
  d.Set("w", rect.width());
  d.Set("h", rect.height());
  return d;
}

// Reject malformed geometry before doing any coordinate arithmetic.
std::optional<gfx::Rect> ReadRect(const base::DictValue& d, const char* key) {
  const auto* rect = d.FindDict(key);
  if (!rect)
    return std::nullopt;
  auto x = rect->FindInt("x");
  auto y = rect->FindInt("y");
  auto w = rect->FindInt("w");
  auto h = rect->FindInt("h");
  if (!x || !y || !w || !h || *x < -65536 || *x > 65536 || *y < -65536 ||
      *y > 65536 || *w < 0 || *w > 65536 || *h < 0 || *h > 65536)
    return std::nullopt;
  return gfx::Rect(*x, *y, *w, *h);
}

std::string RequestSignature(const base::DictValue& request) {
  const std::string* intent = request.FindString("intent");
  const std::string* scope = request.FindString("scope");
  const std::string* q = request.FindString("initialQuery");
  std::string sig = (intent ? *intent : "") + "|" + (scope ? *scope : "") +
                    "|" + (q ? *q : "");
  // (centered and anchored, or one capsule and another, are not one show)
  if (const auto* anchor = request.FindDict("anchor"))
    sig += "|" + base::WriteJson(*anchor).value_or("");
  return sig;
}

gfx::Rect FloatingBoostBoundsFor(const gfx::Rect& client,
                                 const BrowserWindowInterface* browser) {
  const FloatingOverlayRect b = ComputeFloatingBoostBounds(
      {client.x(), client.y(), client.width(), client.height()},
      LivePagesRightRailInsetDip(browser));
  return gfx::Rect(b.x, b.y, b.width, b.height);
}

}  // namespace

// NativeViewHost subclass that forwards Views focus restoration back to the
// embedded Invar child surface (needed on Windows where AttachInvarNativeView
// reparents the child HWND directly via SetParent rather than NativeViewHost::
// Attach, and on macOS where the first responder is a subview of the root box).
class ZanOverlayNativeViewHost : public views::NativeViewHost {
  METADATA_HEADER(ZanOverlayNativeViewHost, views::NativeViewHost)

 public:
  explicit ZanOverlayNativeViewHost(base::RepeatingClosure on_focus)
      : on_focus_(std::move(on_focus)) {
    SetFocusBehavior(FocusBehavior::ALWAYS);
  }
  ZanOverlayNativeViewHost(const ZanOverlayNativeViewHost&) = delete;
  ZanOverlayNativeViewHost& operator=(const ZanOverlayNativeViewHost&) = delete;
  ~ZanOverlayNativeViewHost() override = default;

  void OnFocus() override {
    views::NativeViewHost::OnFocus();
    if (on_focus_) {
      on_focus_.Run();
    }
  }

 private:
  base::RepeatingClosure on_focus_;
};

BEGIN_METADATA(ZanOverlayNativeViewHost)
END_METADATA

ZanOverlayWidget::ZanOverlayWidget(views::View* anchor_view,
                                   BrowserWindowInterface* browser,
                                   ZanPeekWidget* peek,
                                   std::string window_id)
    : anchor_view_(anchor_view),
      browser_(browser),
      peek_(peek),
      window_id_(std::move(window_id)) {}

ZanOverlayWidget::~ZanOverlayWidget() {
  EndStage(/*tearing_down=*/true, /*browser_destroying=*/true);
  DestroyWidget();
}

views::Widget* ZanOverlayWidget::GetBrowserWidget() const {
  views::Widget* widget = anchor_view_ ? anchor_view_->GetWidget() : nullptr;
  return widget ? widget->GetTopLevelWidget() : nullptr;
}

// static
const ZanInvarHostVtable& ZanOverlayWidget::GetInvarVtable() {
  static constexpr ZanInvarHostVtable kVtable = {
      sizeof(ZanInvarHostVtable),
      ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES,
      &ZanOverlayWidget::OnInvarInvokeJsonThunk,
      &ZanOverlayWidget::OnInvarSetDragRectsThunk,
      /*on_unhandled_key=*/nullptr,
  };
  return kVtable;
}

// static
void ZanOverlayWidget::OnInvarInvokeJsonThunk(void* host_ctx,
                                              uint64_t req_id,
                                              const char* method,
                                              uint32_t method_len,
                                              const char* params_json,
                                              uint32_t params_len) {
  if (!host_ctx || !method) {
    return;
  }
  auto* self = static_cast<ZanOverlayWidget*>(host_ctx);
  std::string m(method, method_len);
  std::string p =
      (params_json && params_len > 0) ? std::string(params_json, params_len)
                                      : std::string("{}");
  self->HandleInvarInvoke(req_id, m, p);
}

// static
void ZanOverlayWidget::OnInvarSetDragRectsThunk(void* /*host_ctx*/,
                                                const ZanInvarRect* /*rects*/,
                                                uint32_t /*count*/) {}

void ZanOverlayWidget::SetInvarSidebar(ZanInvarSidebar* sidebar) {
  if (!sidebar && invar_surface_id_ > 0) {
    DestroyWidget();
  }
  invar_sidebar_ = sidebar;
}

void ZanOverlayWidget::MaybeRefreshDefaultBrowserStatus() {
  if (!invar_sidebar_) {
    return;
  }
  const std::string* intent = last_overlay_request_.FindString("intent");
  if (intent && ShouldRefreshDefaultBrowserOnOverlayIntent(*intent)) {
    invar_sidebar_->RefreshDefaultBrowserStatusAsync();
  }
}

bool ZanOverlayWidget::CanPushOmniboxDelta() const {
  ZanInvarLoader* loader = SurfaceLoader();
  return invar_surface_id_ > 0 && IsShowing() && popup_owner_.generation == 0 &&
         !IsFloatingBoost() && loader && loader->is_loaded() &&
         overlay_sync_state_.PlanOmniboxPush(
             /*overlay_showing=*/true,
             loader->HasCapability(ZAN_INVAR_CAP_OMNIBOX_DELTA)) ==
             OverlayOmniboxPushMode::kOmniboxDeltaOnly;
}

void ZanOverlayWidget::PushInvarOmniboxDeltaOnly(
    const base::DictValue& omnibox_dict) {
  if (!CanPushOmniboxDelta()) {
    return;
  }
  base::DictValue delta;
  delta.Set("omniboxOnly", true);
  delta.Set("omnibox", omnibox_dict.Clone());
  std::optional<std::string> encoded = base::WriteJson(delta);
  if (!encoded || encoded->empty() || *encoded == last_omnibox_delta_json_) {
    return;
  }
  last_omnibox_delta_json_ = *encoded;
  SurfaceLoader()->push_snapshot()(invar_surface_id_, encoded->data(),
                                   static_cast<uint32_t>(encoded->size()));
  KickVsyncPump();
}

void ZanOverlayWidget::OnSidebarSnapshotUpdated(
    const base::DictValue& base_snapshot,
    OverlaySnapshotUpdateKind kind) {
  if (invar_surface_id_ <= 0) {
    return;
  }
  if (!popup_owner_.generation && !floating_boost_profile_id_.empty()) {
    const auto* active = base_snapshot.FindString("activeProfileId");
    if (!active || *active != floating_boost_profile_id_) {
      if (kind == OverlaySnapshotUpdateKind::kBaseState) {
        overlay_sync_state_.Reset();
      }
      ++root_revision_;
      HideInternal(/*restore_member_focus=*/false,
                   /*externally_hidden=*/!IsShowing());
      return;
    }
  }
  if (!overlay_sync_state_.OnSnapshotUpdated(IsShowing(), kind)) {
    return;
  }
  if (popup_owner_.generation) {
    const auto* active = base_snapshot.FindString("activeProfileId");
    const bool origin_current =
        (invar_sidebar_ &&
         invar_sidebar_->CurrentPopupOrigin() == popup_owner_.origin) ||
        IsLivePagesRailPopupOriginCurrent(popup_owner_.origin);
    if (!active || *active != popup_owner_.origin.profile || !origin_current) {
      if (kind == OverlaySnapshotUpdateKind::kBaseState) {
        overlay_sync_state_.Reset();
      }
      DismissPopup();
      return;
    }
  }
  PushInvarOverlayState(last_overlay_request_, /*open=*/true, &base_snapshot);
}

#if BUILDFLAG(IS_WIN)
void ZanOverlayWidget::SyncPopupShortcutTarget(const base::DictValue& request,
                                               bool open) {
  auto* native_view = SurfaceLoader()->native_view()(invar_surface_id_);
  if (!open || !request.FindDict("popup")) {
    SetInvarPopupShortcutTarget(native_view, {});
    return;
  }
  // Views rejects accelerators on inactive top-level widgets. Closing the
  // popup returns activation to the host or its active Profile member.
  auto target = base::BindRepeating(
      [](base::WeakPtr<ZanOverlayWidget> self) -> void* {
        if (!self)
          return nullptr;
        const auto revision = self->root_revision_ + 1;
        if (!self->ClosePopup("dismiss") || !self ||
            self->root_revision_ != revision)
          return nullptr;
        auto* host = self->GetBrowserWidget();
        if (CanFocusPopupWindowPlatform(host))
          return views::HWNDForWidget(host);
        auto* mgr = ZanWindowGroupManager::GetInstance();
        auto* group = mgr ? mgr->GetGroupForHost(self->browser_) : nullptr;
        auto* member = group ? group->GetActiveMemberWidget() : nullptr;
        return CanFocusPopupWindowPlatform(member) ? views::HWNDForWidget(member)
                                                   : nullptr;
      },
      weak_factory_.GetWeakPtr());
  SetInvarPopupShortcutTarget(native_view, std::move(target));
}
#endif

void ZanOverlayWidget::PushInvarOverlayDeltaOnly(const base::DictValue& request,
                                                 bool open) {
  ZanInvarLoader* loader = SurfaceLoader();
  if (invar_surface_id_ <= 0 || !loader->is_loaded()) {
    return;
  }
  if (!loader->HasCapability(ZAN_INVAR_CAP_OVERLAY_DELTA)) {
    PushInvarOverlayState(request, open);
    return;
  }
#if BUILDFLAG(IS_WIN)
  SyncPopupShortcutTarget(request, open);
#endif
  base::DictValue delta;
  delta.Set("overlayOnly", true);
  delta.Set("overlay", ZanInvarSidebar::BuildOverlayPayloadDict(
                           request, open, static_cast<int>(overlay_open_seq_)));
  std::optional<std::string> encoded = base::WriteJson(delta);
  if (!encoded) {
    return;
  }
  if (!overlay_snapshot_gate_.ShouldPush(*encoded)) {
    return;
  }
  last_omnibox_delta_json_.clear();
  loader->push_snapshot()(invar_surface_id_, encoded->data(),
                          static_cast<uint32_t>(encoded->size()));
  if (open) {
    KickVsyncPump();
  }
}

void ZanOverlayWidget::PushInvarOverlayState(
    const base::DictValue& request,
    bool open,
    const base::DictValue* prebuilt_base) {
  if (!invar_sidebar_ || invar_surface_id_ <= 0 ||
      !SurfaceLoader()->is_loaded()) {
    return;
  }
#if BUILDFLAG(IS_WIN)
  SyncPopupShortcutTarget(request, open);
#endif
  const int seq = static_cast<int>(overlay_open_seq_);
  base::DictValue full =
      prebuilt_base
          ? invar_sidebar_->AttachOverlayToSnapshot(prebuilt_base->Clone(),
                                                    request, open, seq)
          : invar_sidebar_->FlushAndBuildOverlaySnapshot(request, open, seq);
  std::optional<std::string> encoded = base::WriteJson(full);
  if (!encoded) {
    return;
  }
  overlay_sync_state_.MarkBaseSynced();
  if (!overlay_snapshot_gate_.ShouldPush(*encoded)) {
    return;
  }
  last_omnibox_delta_json_.clear();
  SurfaceLoader()->push_snapshot()(
      invar_surface_id_, encoded->data(),
      static_cast<uint32_t>(encoded->size()));
  if (open) {
    KickVsyncPump();
  }
}

#if BUILDFLAG(IS_MAC)
static_assert(kZanIdcNewTab == IDC_NEW_TAB);
static_assert(kZanIdcFind == IDC_FIND);
static_assert(kZanIdcFindNext == IDC_FIND_NEXT);
static_assert(kZanIdcFindPrevious == IDC_FIND_PREVIOUS);
static_assert(kZanIdcFocusToolbar == IDC_FOCUS_TOOLBAR);
static_assert(kZanIdcFocusLocation == IDC_FOCUS_LOCATION);
static_assert(kZanIdcOptions == IDC_OPTIONS);
static_assert(kZanIdcTabSearch == IDC_TAB_SEARCH);
static_assert(ShouldDismissOverlayBeforeBrowserCommand(IDC_FIND));
static_assert(ShouldDismissOverlayBeforeBrowserCommand(IDC_FIND_NEXT));
static_assert(ShouldDismissOverlayBeforeBrowserCommand(IDC_FIND_PREVIOUS));
static_assert(ShouldDismissOverlayBeforeBrowserCommand(IDC_CLOSE_TAB));
static_assert(ShouldDismissOverlayBeforeBrowserCommand(IDC_RELOAD));
static_assert(ShouldDismissOverlayBeforeBrowserCommand(IDC_PRINT));
static_assert(!ShouldDismissOverlayBeforeBrowserCommand(IDC_NEW_TAB));
static_assert(!ShouldDismissOverlayBeforeBrowserCommand(IDC_FOCUS_TOOLBAR));
static_assert(!ShouldDismissOverlayBeforeBrowserCommand(IDC_FOCUS_LOCATION));
static_assert(!ShouldDismissOverlayBeforeBrowserCommand(IDC_OPTIONS));
static_assert(!ShouldDismissOverlayBeforeBrowserCommand(IDC_TAB_SEARCH));
static_assert(ShouldBypassMainMenuThrottleInPostKeyEquivalent(IDC_FOCUS_TOOLBAR));
static_assert(ShouldBypassMainMenuThrottleInPostKeyEquivalent(IDC_FOCUS_LOCATION));
static_assert(ShouldBypassMainMenuThrottleInPostKeyEquivalent(IDC_OPTIONS));
static_assert(ShouldBypassMainMenuThrottleInPostKeyEquivalent(IDC_TAB_SEARCH));
static_assert(!ShouldBypassMainMenuThrottleInPostKeyEquivalent(IDC_NEW_TAB));
static_assert(!ShouldBypassMainMenuThrottleInPostKeyEquivalent(IDC_FIND));
static_assert(!ShouldBypassMainMenuThrottleInPostKeyEquivalent(IDC_RELOAD));

void ZanOverlayWidget::ReplyToOverlay(int address, uint64_t request, bool ok,
                                      const std::string& payload) {
  if (address == surface().slot && invar_surface_id_ > 0)
    SurfaceLoader()->invoke_reply()(invar_surface_id_, request, ok,
                                    payload.data(), static_cast<uint32_t>(payload.size()));
}

bool ZanOverlayWidget::CanExecuteBrowserCommand(int command_id) const {
  if (!browser_ || !IsShowing() || popup_owner_.generation != 0 ||
      IsShortcutRecordingActive()) {
    return false;
  }
  BrowserWindowInterface* target =
      (invar_sidebar_ && invar_sidebar_->GetActiveBrowser())
          ? invar_sidebar_->GetActiveBrowser()
          : browser_.get();
  return target && chrome::IsCommandEnabled(target, command_id);
}

void ZanOverlayWidget::ExecuteBrowserCommand(int command_id) {
  if (!CanExecuteBrowserCommand(command_id)) {
    return;
  }
  BrowserWindowInterface* target =
      (invar_sidebar_ && invar_sidebar_->GetActiveBrowser())
          ? invar_sidebar_->GetActiveBrowser()
          : browser_.get();
  if (!target) {
    return;
  }
  if (ShouldDismissOverlayBeforeBrowserCommand(command_id)) {
    auto weak_target = target->GetWeakPtr();
    Hide();
    target = weak_target.get();
    if (!target) {
      return;
    }
  }
  chrome::ExecuteCommand(target, command_id);
}
#endif

void ZanOverlayWidget::HandleInvarInvoke(uint64_t req_id,
                                         const std::string& method,
                                         const std::string& params_json) {
  if (method == "onboardingDockShade") {
    // What the staged scene rests on the Dock is seen through the Dock under
    // it: a shade of its colour `rgb`, `w` wide about `cx` across the display.
    auto params = base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC);
    const int w = params ? params->FindInt("w").value_or(0) : 0;
    if (stage_ && stage_dock_ > 0 && w > 0) {
      SetUnderDockShadePlatform(
          stage_screen_bounds_.x() + params->FindInt("cx").value_or(0) - w / 2,
          stage_screen_bounds_.bottom() - stage_dock_, w, stage_dock_,
          params->FindInt("rgb").value_or(0),
          params->FindInt("a").value_or(0) / 100.0);
    }
    if (req_id != 0 && invar_surface_id_ > 0 && SurfaceLoader()->is_loaded())
      SurfaceLoader()->invoke_reply()(invar_surface_id_, req_id, true, "true",
                                      4);
    return;
  }
  if (method == "onboardingGlass") {
    // The staged scene's ground is glass: what is behind the overlay is seen
    // through glass within the window as it is drawn now, `w` by `h` with
    // corners `r`, `dx`, `dy` from the middle of the display.
    auto params = base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC);
    const int w = params ? params->FindInt("w").value_or(0) : 0;
    const int h = params ? params->FindInt("h").value_or(0) : 0;
    if (stage_ && widget_ && w > 0 && h > 0) {
      SetWindowGlassRegionPlatform(
          widget_.get(),
          (stage_screen_bounds_.width() - w) / 2 +
              params->FindInt("dx").value_or(0),
          (stage_screen_bounds_.height() - h) / 2 +
              params->FindInt("dy").value_or(0),
          w, h, params->FindInt("r").value_or(0),
          params->FindBool("dark").value_or(false),
          params->FindInt("a").value_or(100) / 100.0);
    }
    if (req_id != 0 && invar_surface_id_ > 0 && SurfaceLoader()->is_loaded())
      SurfaceLoader()->invoke_reply()(invar_surface_id_, req_id, true, "true",
                                      4);
    return;
  }
  if (method == "overlayGlassRegion") {
    auto p = base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC);
    const int seq = p ? p->FindInt("seq").value_or(0) : 0;
    const int w = p ? p->FindInt("w").value_or(0) : 0;
    const int h = p ? p->FindInt("h").value_or(0) : 0;
    const bool accepted = !stage_ && widget_ && !last_overlay_request_.empty() &&
                          seq > 0 && seq == static_cast<int>(overlay_open_seq_);
    if (accepted) {
      const bool show = w > 0 && h > 0;
      SetWindowGlassRegionPlatform(widget_.get(), p->FindInt("x").value_or(0),
          p->FindInt("y").value_or(0), show ? w : 0, show ? h : 0,
          p->FindInt("r").value_or(0), p->FindBool("dark").value_or(false),
          p->FindInt("a").value_or(100) / 100.0,
          p->FindInt("layers").value_or(1));
    }
    if (req_id != 0 && invar_surface_id_ > 0 && SurfaceLoader()->is_loaded())
      SurfaceLoader()->invoke_reply()(invar_surface_id_, req_id, true,
                                      accepted ? "true" : "false", accepted ? 4 : 5);
    return;
  }
  if (method == "onboardingStage") {
    // With a size: the opening is over, and the overlay becomes a window of
    // that size in the middle of the display, `dx`, `dy` from there once it has
    // been dragged. Without: the stage ends.
    auto params = base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC);
    const int w = params ? params->FindInt("w").value_or(0) : 0;
    const int h = params ? params->FindInt("h").value_or(0) : 0;
    if (w > 0 && h > 0)
      StageCard(gfx::Size(w, h),
                gfx::Vector2d(params->FindInt("dx").value_or(0),
                              params->FindInt("dy").value_or(0)));
    else
      EndStage();
    if (req_id != 0 && invar_surface_id_ > 0 && SurfaceLoader()->is_loaded())
      SurfaceLoader()->invoke_reply()(invar_surface_id_, req_id, true, "true",
                                      4);
    return;
  }
  if (method == "mruSwitcherCommit" || method == "mruSwitcherSelect" ||
      method == "mruSwitcherCancel") {
    auto weak_self = weak_factory_.GetWeakPtr();
    const auto caller = surface();
    bool ok = false;
    if (mru_switcher_) {
      if (method == "mruSwitcherCancel") {
        ok = mru_switcher_->HandleInvokeCancel();
      } else if (auto p = base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC)) {
        if (method == "mruSwitcherCommit") {
          if (auto id = p->FindInt("tabId")) ok = mru_switcher_->HandleInvokeCommit(*id);
        } else if (auto idx = p->FindInt("index")) {
          ok = mru_switcher_->HandleInvokeSelect(*idx);
        }
      }
    }
    if (weak_self && caller.slot > 0 && weak_self->surface() == caller &&
        req_id != 0 && SurfaceLoader()->is_loaded()) {
      SurfaceLoader()->invoke_reply()(invar_surface_id_, req_id, ok,
                                      ok ? "true" : "false", ok ? 4 : 5);
    }
    return;
  }
  if (method == "overlayClose") {
    base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
    const auto caller = surface();
    const bool accepted = popup_owner_.generation == 0;
    if (accepted)
      Hide();
    if (weak_self && caller.slot > 0 && weak_self->surface() == caller &&
        req_id != 0 && SurfaceLoader()->is_loaded()) {
      const char* result = accepted ? "true" : "false";
      SurfaceLoader()->invoke_reply()(invar_surface_id_, req_id, accepted,
                                            result, accepted ? 4 : 5);
    }
    return;
  }
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
#if BUILDFLAG(IS_WIN)
  const bool set_nav_focus =
      IsShowing() && popup_owner_.generation == 0 &&
      OverlayInvokeCommitsNavigation(method);
  if (set_nav_focus) {
    focus_active_web_contents_on_hide_ = true;
    if (invar_sidebar_) {
      invar_sidebar_->ConsumeOverlayNavigationCommitted();
    }
  }
#endif
  if (invar_sidebar_) {
    invar_sidebar_->HandleOverlayInvokeJson(req_id, surface().slot, method,
                                            params_json);
  }
  if (weak_self) {
#if BUILDFLAG(IS_WIN)
    if (set_nav_focus &&
        (!weak_self->invar_sidebar_ ||
         !weak_self->invar_sidebar_->ConsumeOverlayNavigationCommitted())) {
      weak_self->focus_active_web_contents_on_hide_ = false;
    }
#endif
    weak_self->KickVsyncPump();
  }
}

base::Value ZanOverlayWidget::HandlePopup(
    const std::string& method,
    const base::DictValue& params,
    PopupSurface caller,
    const PopupOrigin& origin,
    const gfx::Rect& work_area,
    const gfx::Point& sidebar_origin_in_screen) {
  auto* browser = GetBrowserWidget();
  if (!browser || origin.surface.slot <= 0 || window_id_ != origin.window)
    return {};
  if (method == "popupGeometry") {
    if (caller == origin.surface && !work_area.IsEmpty()) {
      const auto* pid = params.FindString("popupId");
      popup_owner_.pending_origin = origin;
      popup_owner_.pending_id =
          (pid && !pid->empty() && pid->size() <= 128) ? *pid : std::string();
      popup_owner_.pending_keep_open = true;
      if (!popup_owner_.pending_id.empty()) {
        if (popup_owner_.pending_id == popup_owner_.cancelled_pending_id)
          popup_owner_.cancelled_pending_id.clear();
      } else {
        popup_owner_.cancelled_anonymous_pending = false;
      }
      return base::Value(RectDict(work_area));
    }
    return base::Value();
  }
  const bool opening = method == "popupOpen";
  const auto* id = params.FindString("popupId");
  if (!id || id->empty() || id->size() > 128) {
    if (opening)
      popup_owner_.ClearPendingMatching("");
    return {};
  }
  if (opening && popup_owner_.ConsumeCancelledPending(*id)) {
    return base::Value("dismissed");
  }
  if (opening) {
    if (caller != origin.surface || !CanPresentPopup() || IsShowing() ||
        overlay_open_seq_ >= std::numeric_limits<int>::max()) {
      popup_owner_.ClearPendingMatching(*id);
      return {};
    }
  } else {
    const auto* window = params.FindString("windowId");
    if (!IsShowing() || (caller != origin.surface && caller != surface()) ||
        !window || *window != origin.window ||
        !popup_owner_.Matches(origin, *id,
                              params.FindInt("generation").value_or(0)))
      return {};
    if (method == "popupClose") {
      const auto* reason = params.FindString("reason");
      if (!reason ||
          (*reason != "escape" && *reason != "outside" && *reason != "action"))
        return {};
      const auto* keys = params.FindString("focus");
      return base::Value(ClosePopup(*reason, keys && *keys == "sidebar"));
    }
    if (method != "popupUpdate")
      return {};
  }
  auto placement = ReadRect(params, "boundsLocalDip");
  if (!placement) {
    if (opening)
      popup_owner_.ClearPendingMatching(*id);
    return {};
  }
  // Only the UI chooses where to flip or inset. The host intersects its
  // proposed rectangle (including painted shadow) with the display work area.
  placement->Intersect(work_area);
  if (placement->IsEmpty()) {
    if (!opening)
      ClosePopup("outside");
    else
      popup_owner_.ClearPendingMatching(*id);
    return {};
  }
  const auto* anchor =
      opening ? &params : last_overlay_request_.FindDict("popup");
  const auto anchor_local =
      anchor ? ReadRect(*anchor, "anchorLocalDip") : std::nullopt;
  if (!anchor_local) {
    if (opening)
      popup_owner_.ClearPendingMatching(*id);
    return {};
  }
  gfx::Rect screen = *placement;
  screen.Offset(sidebar_origin_in_screen.x(), sidebar_origin_in_screen.y());
  base::DictValue popup;
  if (opening) {
    const auto* source = params.FindString("inputSource");
    const auto* token = params.FindString("openerToken");
    const auto* payload = params.FindString("payload");
    if (!source || (*source != "pointer" && *source != "keyboard") || !token ||
        token->empty() || token->size() > 128 || !payload ||
        payload->size() > kPopupPayloadBytes) {
      popup_owner_.ClearPendingMatching(*id);
      return {};
    }
    if (mru_switcher_) mru_switcher_->OnPreemptedByOverlay();
    popup_owner_.origin = origin;
    popup_owner_.id = *id;
    popup_owner_.generation = static_cast<int>(overlay_open_seq_ + 1);
    const auto rail_started =
        LivePagesRailPointerStarted(origin, *source == "keyboard");
    const bool pointer_in_opener =
        rail_started.has_value()
            ? *rail_started
            : (invar_sidebar_ &&
               invar_sidebar_->PointerStartedInSidebar(*source == "keyboard"));
    popup_owner_.focus = pointer_in_opener ? PopupFocusReturn::kSidebar
                                           : PopupFocusReturn::kPrevious;
    popup_owner_.ClearPendingMatching(*id);
    popup.Set("windowId", window_id_);
    popup.Set("originSurface", origin.surface.slot);
    popup.Set("popupId", *id);
    popup.Set("generation", popup_owner_.generation);
    popup.Set("openerToken", *token);
    popup.Set("inputSource", *source);
    popup.Set("payload", *payload);
    popup.Set("anchorLocalDip", RectDict(*anchor_local));
  } else {
    popup = anchor->Clone();
  }
  popup_screen_bounds_ = screen;
  gfx::Rect relative = *anchor_local;
  relative.Offset(-placement->x(), -placement->y());
  popup.Set("anchorInOverlayDip", RectDict(relative));
  popup.Set("workAreaLocalDip", RectDict(work_area));
  popup.Set("boundsLocalDip", RectDict(*placement));
  base::DictValue request;
  request.Set("intent", "popup");
  request.Set("popup", std::move(popup));
  auto weak = weak_factory_.GetWeakPtr();
  int generation = popup_owner_.generation;
  if (opening) {
    if (!Show(std::move(request))) {
      if (weak && popup_owner_.generation == generation)
        ClosePopup("failed");
      return {};
    }
  } else {
    last_overlay_request_ = std::move(request);
    PushInvarOverlayDeltaOnly(last_overlay_request_, true);
    if (weak && popup_owner_.generation == generation)
      SyncBounds();
  }
  if (!weak || popup_owner_.generation != generation)
    return {};
  return base::Value(generation);
}

bool ZanOverlayWidget::CanPresentPopup() const {
  if (CanFocusPopupWindowPlatform(widget_.get()) ||
      CanFocusPopupWindowPlatform(GetBrowserWidget()))
    return true;
  auto* manager = ZanWindowGroupManager::GetInstance();
  auto* group = manager ? manager->GetGroupForHost(browser_) : nullptr;
  return group && CanFocusPopupWindowPlatform(group->GetActiveMemberWidget());
}

void ZanOverlayWidget::RefreshPopupMouseAccess(bool key_window) {
#if BUILDFLAG(IS_MAC)
  popup_mouse_dispatch_.reset();
  popup_mouse_access_.clear();
  const bool is_popup = popup_owner_.generation != 0;
  const bool is_floating_boost = IsFloatingBoost();
  const bool popup_origin_current =
      !is_popup ||
      (invar_sidebar_ &&
       popup_owner_.origin == invar_sidebar_->CurrentPopupOrigin()) ||
      IsLivePagesRailPopupOriginCurrent(popup_owner_.origin);
  if (!key_window || !IsShowing() || (!is_popup && !is_floating_boost) ||
      !invar_sidebar_ || !popup_origin_current ||
      !CanFocusPopupWindowPlatform(widget_.get()))
    return;
  // The RWHV Cocoa delegate consults this per-tab count in acceptsFirstMouse:.
  // Give only visible page panes of the originating browser a scoped lease.
  auto* active_browser = invar_sidebar_->GetActiveBrowser();
  auto* model = active_browser ? active_browser->GetTabStripModel() : nullptr;
  if (!model || model->active_index() == TabStripModel::kNoTab)
    return;
  const int active = model->active_index();
  const auto split = model->GetSplitForTab(active);
  const auto acquire = [&](int index) {
    auto* tab = model->GetTabAtIndex(index);
    if (auto* controller = tabs::InactiveWindowMouseEventController::From(tab))
      popup_mouse_access_.push_back(
          controller->AcceptMouseEventsWhileWindowInactive());
  };
  popup_mouse_dispatch_ = ObservePopupMouseDispatch();
  acquire(active);
  if (split) {
    for (int i = 0; i < model->count(); ++i)
      if (i != active && model->GetSplitForTab(i) == split)
        acquire(i);
  }
#endif
}

void ZanOverlayWidget::ReleasePopupKeyboard(bool to_sidebar) {
  // Hide can transfer input to a clicked control, a sheet or another app.
  // Only touch focus while the hidden native overlay still owns it.
  auto* target = GetBrowserWidget();
  if (!to_sidebar) {
    auto* manager = ZanWindowGroupManager::GetInstance();
    auto* group = manager ? manager->GetGroupForHost(browser_) : nullptr;
    if (auto* member = group ? group->GetActiveMemberWidget() : nullptr;
        member && member->IsVisible() && !member->IsMinimized())
      target = member;
  }
  if (!target || !target->IsVisible() || target->IsMinimized())
    return;
#if BUILDFLAG(IS_WIN)
  HWND to = views::HWNDForWidget(target);
  HWND from = views::HWNDForWidget(widget_.get());
  if (!to || !::IsWindowEnabled(to) || !from || ::GetForegroundWindow() != from)
    return;
  auto weak = weak_factory_.GetWeakPtr();
  const auto revision = root_revision_;
  target->Activate();
  if (!weak || weak->root_revision_ != revision)
    return;
  HWND root = ::GetAncestor(to, GA_ROOT);
  HWND foreground = ::GetForegroundWindow();
  if (::IsWindow(to) && ::IsWindowEnabled(to) && foreground &&
      (foreground == to || foreground == root)) {
    HWND focus = ::GetFocus();
    if (!focus || focus == from || (::IsWindow(from) && ::IsChild(from, focus)))
      ::SetFocus(to);
  }
#else
  target->Activate();
#endif
}

void ZanOverlayWidget::DismissPopup() {
  popup_owner_.CancelPending();
  if (popup_owner_.generation)
    ClosePopup("dismiss");
}

bool ZanOverlayWidget::ClosePopup(const std::string& reason,
                                  bool field_in_sidebar) {
  if (!popup_owner_.generation)
    return false;
  base::DictValue event;
  event.Set("popupId", popup_owner_.id);
  event.Set("generation", popup_owner_.generation);
  event.Set("reason", reason);
  if (const auto* token =
          last_overlay_request_.FindStringByDottedPath("popup.openerToken"))
    event.Set("openerToken", *token);
  const bool owned_input = CanFocusPopupWindowPlatform(widget_.get());
  const auto focus =
      popup_owner_.FocusAfterClose(reason, field_in_sidebar, owned_input);
  const auto origin = popup_owner_.origin;
  popup_owner_.ClearPresented();
  RefreshPopupMouseAccess();
  auto weak = weak_factory_.GetWeakPtr();
  const auto revision = ++root_revision_;
  if (invar_sidebar_) {
    invar_sidebar_->FinishPopupPointer(origin, focus == PopupFocusReturn::kPrevious);
    if (!weak || revision != root_revision_)
      return true;
  }
#if BUILDFLAG(IS_MAC)
  // AppKit activates the parent during Hide. Select the sidebar responder in
  // that still-inactive window before Chromium restores its web responder.
  if (focus == PopupFocusReturn::kSidebar && invar_sidebar_) {
    invar_sidebar_->PreparePopupEscapeFocus(origin);
    if (!weak || revision != root_revision_)
      return true;
  }
#endif
  if (IsShowing() || reason == "hidden")
    HideInternal(false, reason == "hidden");
  // Win32 hides a tool window with SWP_NOACTIVATE. Focus may still belong
  // to the hidden overlay. Only in that case may we reactivate its owner.
  if (weak && revision == root_revision_ && owned_input &&
      CanFocusPopupWindowPlatform(widget_.get()))
    ReleasePopupKeyboard(focus == PopupFocusReturn::kSidebar);
  if (weak && revision == root_revision_ && invar_sidebar_)
    invar_sidebar_->PopupClosed(origin, revision, std::move(event), focus);
  return true;
}

bool ZanOverlayWidget::Show(base::DictValue request) {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_ || !browser_widget || !browser_widget->IsVisible()) {
    return false;
  }

  if (!invar_sidebar_ || !IsInvarUiEnabled() ||
      !OverlayLoader()->EnsureLoaded()) {
    DestroyWidget();
    return false;
  }

  auto lifecycle = weak_factory_.GetWeakPtr();
  const auto entered = root_revision_;
  const bool replacing_popup =
      !request.FindDict("popup") && popup_owner_.generation != 0;
  if (replacing_popup)
    DismissPopup();
  if (!lifecycle || root_revision_ != entered + (replacing_popup ? 1 : 0))
    return false;
  const bool is_mru_request = request.FindString("intent") &&
                              *request.FindString("intent") == "mruSwitcher";
  if (!is_mru_request && mru_switcher_) {
    mru_switcher_->OnPreemptedByOverlay();
    if (!lifecycle) return false;
  }
  if (widget_) {
    const std::string* pi = last_overlay_request_.FindString("intent");
    const std::string* ni = request.FindString("intent");
    if (stage_ || (pi ? *pi : std::string()) != (ni ? *ni : std::string()) ||
        (last_overlay_request_.FindDict("popup") != nullptr) != (request.FindDict("popup") != nullptr))
      SetWindowGlassRegionPlatform(widget_.get(), 0, 0, 0, 0, 0, false, 0.0);
  }
  const auto revision = ++root_revision_;
#if BUILDFLAG(IS_WIN)
  focus_active_web_contents_on_hide_ = false;
#endif
  const base::TimeTicks now = base::TimeTicks::Now();
  const std::string sig = RequestSignature(request);
  const bool duplicate_burst =
      IsShowing() && sig == last_show_signature_ &&
      (now - last_show_time_) < kDuplicateShowWindow;

  release_hidden_timer_.Stop();
  UnregisterHiddenWarm();

  if (widget_ && owner_ && owner_ != OverlayLoader()) {
    DestroyWidget();
  }
  if (!widget_) {
    EnsureWidget();
    if (!lifecycle || revision != root_revision_)
      return false;
    if (!widget_ || invar_surface_id_ <= 0 || !invar_attached_) {
      DestroyWidget();
      return false;
    }
    ++overlay_open_seq_;
    last_overlay_request_ = request.Clone();
    PushInvarOverlayState(last_overlay_request_, /*open=*/true);
  } else if (!duplicate_burst) {
    ++overlay_open_seq_;
    last_overlay_request_ = request.Clone();
    const bool has_delta_cap =
        SurfaceLoader()->HasCapability(ZAN_INVAR_CAP_OVERLAY_DELTA);
    if (overlay_sync_state_.PlanOpenPush(invar_sidebar_->HasPendingSnapshot(),
                                         has_delta_cap) ==
        OverlayOpenPushMode::kDeltaOnly) {
      invar_sidebar_->StopOmniboxSession();
      if (!lifecycle || revision != root_revision_)
        return false;
      PushInvarOverlayDeltaOnly(last_overlay_request_, /*open=*/true);
    } else {
      PushInvarOverlayState(last_overlay_request_, /*open=*/true);
    }
  }

  if (!lifecycle || revision != root_revision_)
    return false;
  MaybeRefreshDefaultBrowserStatus();
  if (IsFloatingBoost()) {
    floating_boost_profile_id_ = invar_sidebar_->GetActiveProfileId();
  } else {
    floating_boost_profile_id_.clear();
  }
  last_show_time_ = now;
  last_show_signature_ = sig;
  show_grace_until_ = now + kShowActivationGrace;

  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  views::Widget* const target_widget = widget_.get();
  const auto can_continue = [&] {
    return weak_self && weak_self->widget_.get() == target_widget &&
           weak_self->root_revision_ == revision &&
           (!weak_self->popup_owner_.generation ||
            weak_self->CanPresentPopup());
  };
  if (!target_widget || !can_continue()) {
    return false;
  }
  if (!paint_as_active_lock_) {
    auto lock = browser_widget->LockPaintAsActive();
    if (!can_continue()) {
      return false;
    }
    paint_as_active_lock_ = std::move(lock);
  }

  SyncBounds();
  if (!can_continue()) {
    return false;
  }
  const bool was_showing = IsShowing();
  ZanInvarLoader* loader = SurfaceLoader();
  if (!was_showing) {
    const WinPopupPresentMode present_mode = DecideWinPopupPresentMode({
        .visual_is_clean = visual_cleared_,
        .has_clear_visual =
            loader->is_loaded() && loader->clear_visual() != nullptr,
        .has_present_now_ex =
            loader->is_loaded() && loader->present_now_ex() != nullptr,
        .has_present_now =
            loader->is_loaded() && loader->present_now() != nullptr,
    });
    visual_cleared_ = false;
    std::optional<ScopedInvarRootCloak> cloak;
    if (present_mode != WinPopupPresentMode::kZeroVblankNoCloak &&
        loader->is_loaded() && invar_surface_id_ > 0) {
      cloak.emplace(loader->set_root_cloaked(), invar_surface_id_);
    }
    bool presented = false;
    if (loader->is_loaded() && invar_surface_id_ > 0) {
      if (loader->present_now_ex()) {
        const uint32_t flags =
            ZAN_INVAR_PRESENT_SYNC_PARENT |
            (present_mode == WinPopupPresentMode::kZeroVblankNoCloak
                 ? ZAN_INVAR_PRESENT_NO_DWM_FLUSH
                 : 0u);
        presented = loader->present_now_ex()(invar_surface_id_, flags) != 0;
        if (!can_continue()) {
          return false;
        }
      } else if (loader->present_now()) {
        presented = loader->present_now()(invar_surface_id_) != 0;
        if (!can_continue()) {
          return false;
        }
      }
    }
#if BUILDFLAG(IS_MAC)
    ApplyWindowCorners();
    if (!can_continue())
      return false;
#endif
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    PrepareRemoteLayer(loader, invar_surface_id_, invar_host_, 0);
    if (!can_continue())
      return false;
#endif
#if BUILDFLAG(IS_MAC)
    const bool cloak_stale_remote = BeginRemoteFrameCloak(loader);
    const uint64_t cloak_gen = remote_cloak_generation_;
#endif
    widget_->ShowInactive();
    if (!can_continue()) {
#if BUILDFLAG(IS_MAC)
      if (cloak_stale_remote && weak_self &&
          weak_self->remote_cloak_generation_ == cloak_gen) {
        weak_self->EndRemoteFrameCloak();
      }
#endif
      return false;
    }
#if BUILDFLAG(IS_MAC)
    if (cloak_stale_remote)
      ScheduleRemoteFrameUncloak();
#endif
    if (invar_attached_ && invar_host_ && invar_surface_id_ > 0 &&
        loader->is_loaded()) {
      if (void* nv = loader->native_view()(invar_surface_id_)) {
        SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
        if (!can_continue()) {
          return false;
        }
      }
    }
    if (!presented && loader->is_loaded()) {
      if (invar_surface_id_ > 0 && loader->present_now() &&
          !loader->present_now_ex()) {
        presented = loader->present_now()(invar_surface_id_) != 0;
        if (!can_continue()) {
          return false;
        }
      }
      if (!presented && loader->tick()) {
        loader->tick()();
        if (!can_continue()) {
          return false;
        }
      }
    }
    if (cloak) {
      cloak->Release();
    }
  } else {
    widget_->Show();
    if (!can_continue()) {
      return false;
    }
    if (!duplicate_burst && loader->is_loaded() && loader->tick()) {
      loader->tick()();
      if (!can_continue()) {
        return false;
      }
    }
  }
  widget_->StackAtTop();
  if (!can_continue()) {
    return false;
  }
  widget_->Activate();
  if (!can_continue()) {
    return false;
  }
  FocusInvarSurface(/*request_view_focus=*/true);
  if (!can_continue()) {
    return false;
  }
#if BUILDFLAG(IS_MAC)
  // SyncBounds clips before presentation. Reapply after AppKit has
  // ordered the window on its final screen, with its final scale.
  ApplyWindowCorners();
  if (!can_continue())
    return false;
#endif
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  SyncRemoteLayer(loader, invar_surface_id_, invar_host_, 0);
#endif
  RefreshPopupMouseAccess();
  weak_self->KickVsyncPump();
  return true;
}

bool ZanOverlayWidget::ShowFromHost(const std::string& intent,
                                    const std::string& scope,
                                    const std::string& initial_query) {
  if (mru_switcher_) mru_switcher_->OnPreemptedByOverlay();
  base::DictValue request;
  request.Set("kind", "cmdk");
  // (`spaceThemeDraft`: the theme editor on the theme of a Space being
  // created in the sidebar, kept by the shell until the Space is made)
  const bool space_theme =
      intent == "spaceTheme" || intent == "spaceThemeDraft";
  // (`confirmDeleteSpace`, `confirmDeleteFolder`: the window's dialog before a
  // Space or a folder is deleted, asked for by its menu, or by a redo with the
  // Space or the folder as `initial_query`; `confirmSpaceProfile`: the same
  // dialog before a Space is given to another Profile)
  request.Set("intent", (intent == "confirmDeleteSpace" ||
                         intent == "confirmDeleteFolder" ||
                         intent == "confirmSpaceProfile" ||
                         intent == "navigate" || intent == "newTab" ||
                         intent == "boost" ||
                         intent == "settings" || space_theme)
                            ? intent
                            : std::string("command"));
  // (Settings pages the Zan Menu and the macOS menu bar open directly)
  request.Set("scope", (scope == "tabs" || scope == "about" ||
                        scope == "import" || scope == "shortcuts" ||
                        scope == "spaces" || scope == "profiles" ||
                        scope == "boosts" || scope == "general" ||
                        scope == "editor" || scope == "code")
                           ? scope
                           : std::string("all"));
  if (!initial_query.empty()) {
    request.Set("initialQuery", initial_query);
  }
  // The address bar (not a new tab) opens from the sidebar's capsule while the
  // sidebar shows one, and the Space theme editor beside it (on a draft: beside
  // the whole sidebar, whose capsule Create a Space hides); otherwise either
  // stays centered.
  if ((intent == "navigate" || space_theme) && invar_sidebar_) {
    if (auto a = intent == "spaceThemeDraft"
                     ? invar_sidebar_->SidebarAnchorInOverlay()
                     : invar_sidebar_->AddressAnchorInOverlay()) {
      base::DictValue anchor;
      anchor.Set("x", a->x);
      anchor.Set("y", a->y);
      anchor.Set("w", a->w);
      anchor.Set("h", a->h);
      request.Set("anchor", std::move(anchor));
    }
  }
  request.Set("targetWindowId", window_id_);
  EndStage();
  return Show(std::move(request));
}

bool ZanOverlayWidget::ShowMruSwitcher(base::DictValue mru_switcher_payload) {
  base::DictValue request;
  request.Set("kind", "cmdk");
  request.Set("intent", "mruSwitcher");
  request.Set("scope", "all");
  request.Set("mruSwitcher", std::move(mru_switcher_payload));
  request.Set("targetWindowId", window_id_);

  const std::string* cur_intent = last_overlay_request_.FindString("intent");
  if (IsShowing() && popup_owner_.generation == 0 && cur_intent &&
      *cur_intent == "mruSwitcher") {
    const int prev_count = MruSwitcherItemCount();
    last_overlay_request_ = std::move(request);
    if (MruSwitcherItemCount() != prev_count) {
      base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
      views::Widget* const expected_widget = widget_.get();
      const uint64_t expected_rev = root_revision_;
      const uint64_t expected_seq = overlay_open_seq_;
      SyncBounds();
      if (!weak_self || !IsShowing() || widget_.get() != expected_widget ||
          root_revision_ != expected_rev || overlay_open_seq_ != expected_seq ||
          !IsMruSwitcher()) {
        return false;
      }
    }
    PushInvarOverlayDeltaOnly(last_overlay_request_, /*open=*/true);
    return true;
  }
  EndStage();
  return Show(std::move(request));
}

bool ZanOverlayWidget::ShowWelcome() {
  if (mru_switcher_) mru_switcher_->OnPreemptedByOverlay();
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_widget)
    return false;
  const uint64_t pre_end_revision = root_revision_;
  EndStage();
  if (!weak_self || root_revision_ != pre_end_revision)
    return false;
  if (popup_owner_.generation != 0) {
    const uint64_t pre_popup_revision = root_revision_;
    DismissPopup();
    if (!weak_self || root_revision_ != pre_popup_revision + 1 ||
        popup_owner_.generation != 0) {
      return false;
    }
  }
  browser_widget = GetBrowserWidget();
  if (!browser_widget)
    return false;
  base::DictValue request;
  request.Set("kind", "cmdk");
  request.Set("intent", "welcome");
  request.Set("scope", "all");
  request.Set("targetWindowId", window_id_);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (!browser_widget->IsFullscreen()) {
    const display::Display stage_display =
        display::Screen::Get()->GetDisplayNearestWindow(
            browser_widget->GetNativeWindow());
    stage_screen_bounds_ = stage_display.bounds();
    // A Dock/taskbar shown along the display's foot: the scene rests on it. The
    // anchor's y says how far up from the display's foot that room reaches
    // (0: none there).
    stage_dock_ = (std::max)(0, stage_display.bounds().bottom() -
                                  stage_display.work_area().bottom());
    request.Set("anchor", RectDict(gfx::Rect(gfx::Point(0, stage_dock_),
                                             stage_screen_bounds_.size())));
    stage_ = true;
  }
#endif
  const uint64_t pre_revision = root_revision_;
  const uint64_t expected_revision = pre_revision + 1;
  if (!Show(std::move(request))) {
    if (!weak_self)
      return false;
    if (root_revision_ == pre_revision || root_revision_ == expected_revision)
      stage_ = false;
    return false;
  }
  if (!weak_self || root_revision_ != expected_revision)
    return false;
  if (stage_) {
    if (views::Widget* current_browser_widget = GetBrowserWidget())
      SetWindowUnseenPlatform(current_browser_widget, true);
    // Over every other window, the menu bar and the Dock, and over the
    // desktop's warp under it.
    if (widget_)
      widget_->SetZOrderLevel(ui::ZOrderLevel::kSecuritySurface);
    stage_timer_.Start(FROM_HERE, kStageLimit, this,
                       &ZanOverlayWidget::OnStageTimeout);
  }
  return true;
}

void ZanOverlayWidget::StageCard(const gfx::Size& size,
                                 const gfx::Vector2d& moved) {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!stage_ || !browser_widget)
    return;
  auto ensure_watchdog = [&]() {
    if (!stage_timer_.IsRunning()) {
      stage_timer_.Start(FROM_HERE, kStageLimit, this,
                         &ZanOverlayWidget::OnStageTimeout);
    }
  };
  if (!widget_ || size.width() <= 0 || size.height() <= 0) {
    ensure_watchdog();
    return;
  }
  // The overlay keeps the whole display, so the scene never changes hands
  // between two windows (a translucent window's frame and its picture are not
  // changed in step). It stops being in front of everything, and takes the
  // pointer only over the scene's own window in the middle.
  gfx::Rect card(size);
  card.Offset(
      stage_screen_bounds_.x() + (stage_screen_bounds_.width() - size.width()) / 2,
      stage_screen_bounds_.y() + (stage_screen_bounds_.height() - size.height()) / 2);
  // (the scene's window can be dragged about the display inside the overlay)
  card.Offset(moved);
  void* native_view =
      invar_surface_id_ > 0 && SurfaceLoader()->is_loaded()
          ? SurfaceLoader()->native_view()(invar_surface_id_)
          : nullptr;
  if (!SetWindowPointerGatePlatform(widget_.get(), native_view, card.x(),
                                    card.y(), card.width(), card.height())) {
    ensure_watchdog();
    return;
  }
  widget_->SetZOrderLevel(ui::ZOrderLevel::kNormal);
#if BUILDFLAG(IS_WIN)
  widget_->Activate();
#endif
  stage_timer_.Stop();
}

void ZanOverlayWidget::EndStage(bool tearing_down, bool browser_destroying) {
  if (!stage_)
    return;
  stage_ = false;
  stage_timer_.Stop();
  SetUnderDockShadePlatform(0, 0, 0, 0, 0, 0.0);
  if (widget_ && !tearing_down)
    widget_->SetZOrderLevel(ui::ZOrderLevel::kNormal);
  if (widget_) {
    SetWindowPointerGatePlatform(widget_.get(), nullptr, 0, 0, 0, 0);
    SetWindowGlassRegionPlatform(widget_.get(), 0, 0, 0, 0, 0, false, 0.0);
  }
  if (!browser_destroying) {
    if (views::Widget* browser_widget = GetBrowserWidget();
        browser_widget && !browser_widget->IsClosed()) {
      SetWindowUnseenPlatform(browser_widget, false);
    }
  }
  if (!tearing_down)
    SyncBounds();
}

void ZanOverlayWidget::OnStageTimeout() {
  if (!stage_)
    return;
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  const uint64_t stage_revision = root_revision_;
  if (HideHostIntent("welcome"))
    return;
  if (weak_self && stage_ && root_revision_ == stage_revision)
    EndStage();
}

bool ZanOverlayWidget::HideHostIntent(const std::string& intent) {
  const std::string* shown = last_overlay_request_.FindString("intent");
  return IsShowing() && shown && *shown == intent && Hide();
}

bool ZanOverlayWidget::Hide() {
  if (popup_owner_.generation)
    return ClosePopup("dismiss");
  auto weak_self = weak_factory_.GetWeakPtr();
  const std::string* shown = last_overlay_request_.FindString("intent");
  const bool hiding_mru = IsShowing() && shown && *shown == "mruSwitcher";
  if (invar_sidebar_) {
    invar_sidebar_->StopOmniboxSession();
  }
  ++root_revision_;
  const bool hidden = HideInternal(/*restore_member_focus=*/true);
  if (weak_self && hidden && hiding_mru && mru_switcher_) {
    mru_switcher_->OnOverlayDismissed();
  }
  return hidden;
}

bool ZanOverlayWidget::HideInternal(bool restore_member_focus,
                                    bool externally_hidden) {
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  const auto revision = root_revision_;
#if BUILDFLAG(IS_WIN)
  const bool focus_web_contents =
      std::exchange(focus_active_web_contents_on_hide_, false);
#endif
  EndStage();
  if (!weak_self || root_revision_ != revision)
    return false;
  const bool showing = IsShowing();
  if (!showing && (!externally_hidden || !widget_))
    return false;
#if BUILDFLAG(IS_WIN)
  bool overlay_owned_focus = widget_->IsActive();
  HWND overlay_hwnd = views::HWNDForWidget(widget_.get());
  if (!overlay_owned_focus && overlay_hwnd && ::IsWindow(overlay_hwnd)) {
    HWND fg = ::GetForegroundWindow();
    HWND foc = ::GetFocus();
    overlay_owned_focus =
        (fg == overlay_hwnd) || (foc == overlay_hwnd) ||
        (foc && ::IsChild(overlay_hwnd, foc));
  }
#endif
  if (invar_sidebar_) {
    invar_sidebar_->StopOmniboxSession();
  }
  if (!weak_self || !widget_ || revision != root_revision_) {
    return true;
  }
  // Cocoa preserves the requested child visibility when its parent orders out.
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  ParkRemoteLayer(SurfaceLoader(), invar_surface_id_);
#endif
  if (widget_) SetWindowGlassRegionPlatform(widget_.get(), 0, 0, 0, 0, 0, false, 0.0);
  widget_->Hide();
  if (!weak_self || revision != root_revision_) {
    return true;
  }
#if BUILDFLAG(IS_MAC)
  OnRemoteFrameHidden();
#endif
  paint_as_active_lock_.reset();
  floating_boost_profile_id_.clear();
  last_overlay_request_.clear();
  RefreshPopupMouseAccess(false);
  if (restore_member_focus) {
#if BUILDFLAG(IS_WIN)
    views::Widget* restore_target = nullptr;
    if (overlay_owned_focus || focus_web_contents) {
      if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
        if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
          if (views::Widget* mw = group->GetActiveMemberWidget();
              mw && mw->IsVisible() && !mw->IsMinimized()) {
            restore_target = mw;
          }
        }
      }
      if (!restore_target) {
        if (views::Widget* bw = GetBrowserWidget();
            bw && bw->IsVisible() && !bw->IsMinimized()) {
          restore_target = bw;
        }
      }
    }
    if (restore_target) {
      // Chromium's Win32 HWNDMessageHandler::Hide() uses SWP_NOACTIVATE, so
      // hiding an active WS_EX_TOOLWINDOW overlay leaves fg/active/focus
      // stuck on the hidden overlay HWND (and its embedded child HWND).
      HWND target_hwnd = views::HWNDForWidget(restore_target);
      HWND target_root_hwnd =
          (target_hwnd && ::IsWindow(target_hwnd))
              ? ::GetAncestor(target_hwnd, GA_ROOT)
              : nullptr;
      if (!target_root_hwnd) {
        target_root_hwnd = target_hwnd;
      }
      if (overlay_owned_focus) {
        // Re-verify foreground after Hide(): only restore activation when we
        // can positively confirm foreground still belongs to the overlay or
        // target window (GetForegroundWindow() can return nullptr during
        // cross-window handoff, or already belong to another window).
        HWND fg_after_hide = ::GetForegroundWindow();
        const bool fg_still_ours =
            fg_after_hide != nullptr &&
            (fg_after_hide == overlay_hwnd || fg_after_hide == target_hwnd ||
             (target_root_hwnd && fg_after_hide == target_root_hwnd));
        if (fg_still_ours) {
          restore_target->Activate();
          if (!weak_self || revision != root_revision_) {
            return true;
          }
          // Never dereference raw `restore_target` after Activate(): validate
          // the pre-captured HWND and confirm foreground ownership before
          // SetFocus() (GetFocus() == nullptr can mean another thread has focus).
          if (target_hwnd && ::IsWindow(target_hwnd)) {
            HWND fg_after_activate = ::GetForegroundWindow();
            const bool target_owns_foreground =
                fg_after_activate == target_hwnd ||
                (target_root_hwnd && fg_after_activate == target_root_hwnd);
            if (target_owns_foreground) {
              HWND cur_focus = ::GetFocus();
              const bool focus_stuck_on_overlay =
                  overlay_hwnd && ::IsWindow(overlay_hwnd) && cur_focus &&
                  (cur_focus == overlay_hwnd ||
                   ::IsChild(overlay_hwnd, cur_focus));
              const bool focus_stuck_on_member_root =
                  target_root_hwnd && target_hwnd != target_root_hwnd &&
                  cur_focus == target_root_hwnd;
              if (!cur_focus || focus_stuck_on_overlay ||
                  focus_stuck_on_member_root) {
                ::SetFocus(target_hwnd);
              }
            }
          }
        }
      }
      if (focus_web_contents && weak_self && revision == root_revision_ &&
          invar_sidebar_ && target_hwnd && ::IsWindow(target_hwnd)) {
        HWND fg_final = ::GetForegroundWindow();
        const bool target_owns_foreground =
            fg_final == target_hwnd ||
            (target_root_hwnd && fg_final == target_root_hwnd);
        if (target_owns_foreground) {
          invar_sidebar_->FocusActiveWebContents();
        }
      }
    }
#else
    // On macOS/Linux, NSWindow orderOut:/platform hide naturally hands key
    // status back for single-window browsers; only restore Split View members.
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
        if (views::Widget* mw = group->GetActiveMemberWidget();
            mw && mw->IsVisible() && !mw->IsMinimized()) {
          mw->Activate();
          if (!weak_self) {
            return true;
          }
        }
      }
    }
#endif
  }
  if (!weak_self || revision != root_revision_) {
    return true;
  }
  if (invar_surface_id_ > 0) {
    PushInvarOverlayDeltaOnly(base::DictValue(), /*open=*/false);
    if (!weak_self || revision != root_revision_ || IsShowing())
      return true;
    ZanInvarLoader* hide_loader = SurfaceLoader();
    visual_cleared_ = (hide_loader->is_loaded() && hide_loader->clear_visual())
                          ? (hide_loader->clear_visual()(invar_surface_id_) != 0)
                          : false;
    if (!weak_self || revision != root_revision_ || IsShowing())
      return true;
    // Remote overlays park the input view and keep their GPU binding warm until reclaimed.
    RegisterHiddenWarm();
    release_hidden_timer_.Start(
        FROM_HERE, kHiddenOverlayReclaimDelay,
        base::BindOnce(&ZanOverlayWidget::ReleaseHiddenInvarOverlay,
                       weak_factory_.GetWeakPtr()));
  }
  return true;
}

// static
bool ZanOverlayWidget::ReclaimOneHiddenOverlay() {
  return ReclaimHiddenFor(ZanInvarLoader::Get());
}

bool ZanOverlayWidget::BeginRemoteFrameCloak(ZanInvarLoader* loader) {
#if BUILDFLAG(IS_MAC)
  if (!remote_frame_stale_ || !widget_ ||
      loader != ZanInvarLoader::RemoteIfLoaded()) {
    return false;
  }
  remote_frame_stale_ = false;
  remote_cloak_fallback_timer_.Stop();
  ++remote_cloak_generation_;
  remote_frame_cloaked_ = true;
  SetOverlayFrameCloakedPlatform(widget_.get(), true);
  return true;
#else
  (void)loader;
  return false;
#endif
}

void ZanOverlayWidget::ScheduleRemoteFrameUncloak() {
  if (!remote_frame_cloaked_)
    return;
  ui::Compositor* compositor = widget_ ? widget_->GetCompositor() : nullptr;
  if (!compositor) {
    EndRemoteFrameCloak();
    return;
  }
  const uint64_t expected_gen = remote_cloak_generation_;
  compositor->ScheduleDraw();
  compositor->RequestPresentationTimeForNextFrame(base::BindOnce(
      [](base::WeakPtr<ZanOverlayWidget> self, uint64_t gen,
         const gfx::PresentationFeedback&) {
        if (self && self->remote_cloak_generation_ == gen) {
          self->EndRemoteFrameCloak();
        }
      },
      weak_factory_.GetWeakPtr(), expected_gen));
  remote_cloak_fallback_timer_.Start(
      FROM_HERE, base::Milliseconds(64),
      base::BindOnce(&ZanOverlayWidget::EndRemoteFrameCloak,
                     weak_factory_.GetWeakPtr()));
}

void ZanOverlayWidget::EndRemoteFrameCloak() {
  remote_cloak_fallback_timer_.Stop();
  ++remote_cloak_generation_;
  if (!remote_frame_cloaked_)
    return;
  remote_frame_cloaked_ = false;
  if (widget_ && !widget_->IsClosed()) {
    SetOverlayFrameCloakedPlatform(widget_.get(), false);
  }
}

void ZanOverlayWidget::OnRemoteFrameHidden() {
  EndRemoteFrameCloak();
#if BUILDFLAG(IS_MAC)
  if (SurfaceLoader() == ZanInvarLoader::RemoteIfLoaded() &&
      invar_surface_id_ > 0) {
    remote_frame_stale_ = true;
  }
#endif
}

bool ZanOverlayWidget::ReclaimHiddenFor(ZanInvarLoader* loader) {
  auto& hidden = HiddenWarmOverlays();
  for (auto it = hidden.begin(); it != hidden.end();) {
    ZanOverlayWidget* victim = *it;
    if (!victim || victim->IsShowing() || victim->invar_surface_id_ <= 0) {
      it = hidden.erase(it);
      continue;
    }
    if (victim->owner_ != loader) {
      ++it;
      continue;
    }
    hidden.erase(it);
    victim->DestroyWidget();
    return true;
  }
  return false;
}

void ZanOverlayWidget::RegisterHiddenWarm() {
  UnregisterHiddenWarm();
  auto& hidden = HiddenWarmOverlays();
  hidden.push_back(this);
  while (hidden.size() > kMaxWarmHiddenOverlays) {
    ZanOverlayWidget* oldest = hidden.front();
    hidden.erase(hidden.begin());
    if (oldest && oldest != this && !oldest->IsShowing() &&
        oldest->invar_surface_id_ > 0) {
      oldest->DestroyWidget();
    }
  }
}

void ZanOverlayWidget::UnregisterHiddenWarm() {
  auto& hidden = HiddenWarmOverlays();
  hidden.erase(std::remove(hidden.begin(), hidden.end(), this), hidden.end());
}

void ZanOverlayWidget::ReleaseHiddenInvarOverlay() {
  UnregisterHiddenWarm();
  if (!IsShowing() && invar_surface_id_ > 0) {
    DestroyWidget();
  }
}

bool ZanOverlayWidget::HasOpenSidebarPopup() const {
  return invar_sidebar_ &&
         popup_owner_.HasSidebarPopupFor(invar_sidebar_->CurrentPopupOrigin(),
                                         window_id_);
}

bool ZanOverlayWidget::HasPendingOrPresentedSidebarPopup() const {
  return invar_sidebar_ &&
         popup_owner_.HasPendingOrPresentedSidebarPopupFor(
             invar_sidebar_->CurrentPopupOrigin(), window_id_);
}

bool ZanOverlayWidget::ConsumeCancelledPendingPopup(std::string_view popup_id) {
  return popup_owner_.ConsumeCancelledPending(popup_id);
}

void ZanOverlayWidget::OnBrowserWindowDeactivated() {
  if (popup_owner_.generation == 0) {
    popup_owner_.CancelPending();
    return;
  }
  if (!IsShowing() || IsActive()) {
    return;
  }
  const int generation = popup_owner_.generation;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<ZanOverlayWidget> self, int expected_generation) {
            if (!self || self->popup_owner_.generation != expected_generation ||
                !self->IsShowing() || self->IsActive()) {
              return;
            }
            views::Widget* browser_widget = self->GetBrowserWidget();
            if (browser_widget && browser_widget->IsActive()) {
              return;
            }
            self->ClosePopup("deactivate");
          },
          weak_factory_.GetWeakPtr(), generation));
}

void ZanOverlayWidget::ArmPendingSidebarPopupExpiry(const PopupOrigin& origin) {
  pending_popup_timer_.Start(
      FROM_HERE, base::Milliseconds(250),
      base::BindOnce(
          [](ZanOverlayWidget* self, PopupOrigin expected) {
            if (self->popup_owner_.pending_origin == expected)
              self->popup_owner_.ExpirePendingKeepOpen();
          },
          base::Unretained(this), origin));
}

bool ZanOverlayWidget::IsShowing() const {
  return widget_ && widget_->IsVisible();
}

bool ZanOverlayWidget::IsFloatingBoost() const {
  if (popup_owner_.generation != 0) {
    return false;
  }
  const std::string* intent = last_overlay_request_.FindString("intent");
  return intent && *intent == "boost";
}

bool ZanOverlayWidget::IsMruSwitcher() const {
  if (popup_owner_.generation != 0 || stage_) {
    return false;
  }
  const std::string* intent = last_overlay_request_.FindString("intent");
  return intent && *intent == "mruSwitcher";
}

int ZanOverlayWidget::MruSwitcherItemCount() const {
  const base::DictValue* mru = last_overlay_request_.FindDict("mruSwitcher");
  const base::ListValue* items = mru ? mru->FindList("items") : nullptr;
  const int count = items ? static_cast<int>(items->size()) : 1;
  return (std::max)(kMruSwitcherMinItems,
                    (std::min)(static_cast<int>(kMruSwitcherMaxItems), count));
}

gfx::Rect ZanOverlayWidget::MruSwitcherBoundsFor(
    views::Widget* browser_widget) const {
  const gfx::Rect client = browser_widget->GetClientAreaBoundsInScreen();
  display::Screen* screen = display::Screen::Get();
  const gfx::Rect work_area =
      screen ? screen->GetDisplayNearestWindow(browser_widget->GetNativeWindow())
                   .work_area()
             : gfx::Rect();
  const FloatingOverlayRect b = ComputeMruSwitcherBounds(
      {client.x(), client.y(), client.width(), client.height()},
      {work_area.x(), work_area.y(), work_area.width(), work_area.height()},
      MruSwitcherItemCount());
  return gfx::Rect(b.x, b.y, b.width, b.height);
}

void ZanOverlayWidget::EnsureWidget() {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_widget || !invar_sidebar_ || !IsInvarUiEnabled() ||
      !OverlayLoader()->is_loaded()) {
    return;
  }

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  params.name = "ZanOverlayWidget";
  params.parent = browser_widget->GetNativeView();
  params.context = browser_widget->GetNativeWindow();
  params.bounds = browser_widget->GetClientAreaBoundsInScreen();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kYes;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
#if BUILDFLAG(IS_WIN)
  // Mark the translucent overlay as a floating tool window at CreateWindowEx
  // time (WS_EX_TOOLWINDOW) so Chromium's Win32 occlusion tracker never treats
  // it as fully opaque and freezes background video/web playback underneath.
  params.dont_show_in_taskbar = true;
#endif
  widget_->Init(std::move(params));
  heartbeat_ = HeartbeatWindow::Observe(widget_.get());
  widget_->SetVisibilityChangedAnimationsEnabled(false);

  ZanInvarLoader* loader = OverlayLoader();
  constexpr char kKind[] = "overlay";
#if BUILDFLAG(IS_MAC)
  routed_ = ZanInvarLoader::ForSidebar() != ZanInvarLoader::Get();
#endif
  invar_surface_id_ = loader->attach()(kKind, sizeof(kKind) - 1,
                                       /*clear_bg=*/1, &GetInvarVtable(),
                                       this);
  while (invar_surface_id_ <= 0 && ReclaimHiddenFor(loader)) {
    invar_surface_id_ = loader->attach()(kKind, sizeof(kKind) - 1,
                                         /*clear_bg=*/1, &GetInvarVtable(),
                                         this);
  }
  if (invar_surface_id_ <= 0) {
    LOG(ERROR) << "[zan-invar] overlay attach failed";
    widget_.reset();
    return;
  }
  void* native_view = loader->native_view()(invar_surface_id_);
  if (!native_view) {
    LOG(ERROR) << "[zan-invar] overlay native_view returned null";
    loader->detach()(invar_surface_id_);
    invar_surface_id_ = -1;
    widget_.reset();
    return;
  }
  invar_host_ = widget_->SetContentsView(
      std::make_unique<ZanOverlayNativeViewHost>(base::BindRepeating(
          &ZanOverlayWidget::OnInvarHostFocused, weak_factory_.GetWeakPtr())));
#if BUILDFLAG(IS_MAC)
  const bool mounted = MountOverlayViewPlatform(
      invar_host_, native_view,
      base::BindRepeating(
          [](base::WeakPtr<ZanOverlayWidget> self, int command_id) {
            return self && self->CanExecuteBrowserCommand(command_id);
          },
          weak_factory_.GetWeakPtr()),
      base::BindRepeating(&ZanOverlayWidget::ExecuteBrowserCommand,
                          weak_factory_.GetWeakPtr()));
#else
  const bool mounted = AttachInvarNativeViewPlatform(
      invar_host_, native_view, /*forward_browser_shortcuts=*/false,
      reinterpret_cast<uint64_t>(this));
#endif
  if (!mounted) {
    LOG(ERROR) << "[zan-invar] overlay platform attach failed";
    loader->detach()(invar_surface_id_);
    invar_surface_id_ = -1;
    invar_host_ = nullptr;
    widget_.reset();
    return;
  }
  owner_ = loader;
  invar_attached_ = true;
  visual_cleared_ = true;
  remote_frame_stale_ = false;
  remote_frame_cloaked_ = false;
  remote_cloak_fallback_timer_.Stop();
  InstallParentFocusSubclass();
#if BUILDFLAG(IS_WIN)
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
        base::BindRepeating(&ZanOverlayWidget::OnWinRemoteFallback,
                            weak_factory_.GetWeakPtr()));
  }
#endif
  overlay_sync_state_.Reset();
  overlay_snapshot_gate_.Reset();
  last_omnibox_delta_json_.clear();
  widget_observations_.AddObservation(widget_.get());
  if (!widget_observations_.IsObservingSource(browser_widget)) {
    browser_widget_ = browser_widget;
    widget_observations_.AddObservation(browser_widget);
  }
}

void ZanOverlayWidget::InvalidatePopupSurface() {
  if (popup_owner_.generation && invar_sidebar_)
    invar_sidebar_->FinishPopupPointer(popup_owner_.origin, false);
  ++surface_instance_;
  ++root_revision_;
  popup_owner_ = {};
  RefreshPopupMouseAccess(false);
}

ZanInvarLoader* ZanOverlayWidget::SurfaceLoader() const {
  return owner_ ? owner_.get() : OverlayLoader();
}

#if BUILDFLAG(IS_WIN)
void ZanOverlayWidget::OnWinRemoteFallback() {
  remote_fallback_sub_ = {};
  if (invar_surface_id_ > 0 && owner_ && owner_ != ZanInvarLoader::Get()) {
    DestroyWidget();
  }
}
#endif

void ZanOverlayWidget::DestroyWidget() {
  EndRemoteFrameCloak();
  remote_frame_stale_ = false;
  floating_boost_profile_id_.clear();
  last_overlay_request_.clear();
  EndStage(/*tearing_down=*/true);
  InvalidatePopupSurface();
  release_hidden_timer_.Stop();
  UnregisterHiddenWarm();
  if (invar_sidebar_) {
    invar_sidebar_->StopOmniboxSession();
  }
#if BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
#endif
  UninstallParentFocusSubclass();
  widget_observations_.RemoveAllObservations();
  browser_widget_ = nullptr;
  paint_as_active_lock_.reset();
  ZanInvarLoader* loader = SurfaceLoader();
  if (invar_attached_ && invar_host_) {
    void* nv = (invar_surface_id_ > 0 && loader->is_loaded())
                   ? loader->native_view()(invar_surface_id_)
                   : nullptr;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    SyncRemoteLayer(loader, invar_surface_id_, nullptr, 0);
#endif
#if BUILDFLAG(IS_MAC)
    UnmountOverlayViewPlatform(invar_host_, nv);
#else
    DetachInvarNativeViewPlatform(invar_host_, nv);
#endif
    invar_attached_ = false;
  }
  if (invar_surface_id_ > 0) {
    if (loader->is_loaded()) {
      loader->detach()(invar_surface_id_);
    }
    invar_surface_id_ = -1;
  }
  owner_ = nullptr;
  visual_cleared_ = false;
  invar_host_ = nullptr;
  overlay_sync_state_.Reset();
  overlay_snapshot_gate_.Reset();
  last_omnibox_delta_json_.clear();
  widget_.reset();
}

void ZanOverlayWidget::SyncBounds() {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!widget_ || !browser_widget) {
    return;
  }
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  views::Widget* const target_widget = widget_.get();
  widget_->SetBounds(
      popup_owner_.generation
          ? popup_screen_bounds_
          : stage_ ? stage_screen_bounds_
                   : (IsFloatingBoost()
                          ? FloatingBoostBoundsFor(
                                browser_widget->GetClientAreaBoundsInScreen(),
                                browser_)
                          : (IsMruSwitcher()
                                 ? MruSwitcherBoundsFor(browser_widget)
                                 : browser_widget->GetClientAreaBoundsInScreen())));
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return;
  }
  widget_->LayoutRootViewIfNecessary();
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return;
  }
  ApplyWindowCorners();
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return;
  }
  if (invar_attached_ && invar_host_ && invar_surface_id_ > 0 &&
      SurfaceLoader()->is_loaded()) {
    void* nv = SurfaceLoader()->native_view()(invar_surface_id_);
    if (nv) {
      SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
    }
  }
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return;
  }
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (invar_attached_)
    SyncRemoteLayer(SurfaceLoader(), invar_surface_id_, invar_host_, 0);
#endif
  KickVsyncPump();
}

void ZanOverlayWidget::KickVsyncPump() {}

void ZanOverlayWidget::ApplyWindowCorners() {
#if BUILDFLAG(IS_WIN)
  views::Widget* browser_widget = GetBrowserWidget();
  if (!widget_ || !browser_widget) {
    return;
  }
  HWND hwnd = views::HWNDForWidget(widget_.get());
  if (!hwnd) {
    return;
  }
  // A popup's, floating boost's, or staged onboarding overlay's HWND includes
  // transparent padding. Restore the system border when the same HWND covers
  // the browser again.
  const bool is_floating =
      stage_ || ShouldUseFloatingWindowStyle(popup_owner_.generation != 0,
                                             IsFloatingBoost(),
                                             IsMruSwitcher());
  const bool square = is_floating || browser_widget->IsMaximized() ||
                      browser_widget->IsFullscreen();
  const DWM_WINDOW_CORNER_PREFERENCE pref =
      square ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref,
                        sizeof(pref));
  const COLORREF border = is_floating ? DWMWA_COLOR_NONE : DWMWA_COLOR_DEFAULT;
  DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
#elif BUILDFLAG(IS_MAC)
  if (widget_ && browser_widget_)
    ApplyMacWindowCorners(browser_widget_);
#endif
}

#if BUILDFLAG(IS_WIN)
namespace {

constexpr UINT_PTR kZanOverlayParentFocusSubclassId = 0x5A414E01u;

// Track installed parent HWNDs in Win32-only .cc storage (as uintptr_t) so
// zan_overlay_widget.h keeps zero raw pointer fields under [chromium-rawptr].
std::map<uintptr_t, uintptr_t>& ParentFocusSubclasses() {
  static base::NoDestructor<std::map<uintptr_t, uintptr_t>> kMap;
  return *kMap;
}

LRESULT CALLBACK ZanOverlayParentFocusSubclassProc(HWND hwnd,
                                                   UINT msg,
                                                   WPARAM wParam,
                                                   LPARAM lParam,
                                                   UINT_PTR uIdSubclass,
                                                   DWORD_PTR dwRefData) {
  const uintptr_t key = static_cast<uintptr_t>(dwRefData);
  if (msg == WM_NCDESTROY) {
    RemoveWindowSubclass(hwnd, &ZanOverlayParentFocusSubclassProc, uIdSubclass);
    ParentFocusSubclasses().erase(key);
    return DefSubclassProc(hwnd, msg, wParam, lParam);
  }
  const LRESULT result = DefSubclassProc(hwnd, msg, wParam, lParam);
  if (msg == WM_SETFOCUS && GetFocus() == hwnd) {
    auto& subclasses = ParentFocusSubclasses();
    auto it = subclasses.find(key);
    if (it != subclasses.end() &&
        it->second == reinterpret_cast<uintptr_t>(hwnd)) {
      reinterpret_cast<ZanOverlayWidget*>(dwRefData)
          ->HandleParentNativeSetFocus();
    }
  }
  return result;
}

}  // namespace
#endif

void ZanOverlayWidget::InstallParentFocusSubclass() {
#if BUILDFLAG(IS_WIN)
  UninstallParentFocusSubclass();
  if (!widget_) {
    return;
  }
  HWND hwnd = views::HWNDForWidget(widget_.get());
  if (!hwnd || !IsWindow(hwnd)) {
    return;
  }
  if (SetWindowSubclass(hwnd, &ZanOverlayParentFocusSubclassProc,
                        kZanOverlayParentFocusSubclassId,
                        reinterpret_cast<DWORD_PTR>(this))) {
    ParentFocusSubclasses()[reinterpret_cast<uintptr_t>(this)] =
        reinterpret_cast<uintptr_t>(hwnd);
  }
#endif
}

void ZanOverlayWidget::UninstallParentFocusSubclass() {
#if BUILDFLAG(IS_WIN)
  auto& subclasses = ParentFocusSubclasses();
  auto it = subclasses.find(reinterpret_cast<uintptr_t>(this));
  if (it == subclasses.end()) {
    return;
  }
  HWND hwnd = reinterpret_cast<HWND>(it->second);
  subclasses.erase(it);
  if (IsWindow(hwnd)) {
    RemoveWindowSubclass(hwnd, &ZanOverlayParentFocusSubclassProc,
                         kZanOverlayParentFocusSubclassId);
  }
#endif
}

void ZanOverlayWidget::HandleParentNativeSetFocus() {
  if (!IsShowing() || !widget_ || !widget_->IsActive()) {
    return;
  }
  FocusInvarSurface(/*request_view_focus=*/false);
}

void ZanOverlayWidget::FocusInvarSurface(bool request_view_focus) {
  if (focusing_invar_surface_ || !IsShowing() || !widget_ ||
      !widget_->IsActive() || !invar_attached_ || !invar_host_ ||
      invar_surface_id_ <= 0 || !SurfaceLoader()->is_loaded()) {
    return;
  }
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  views::Widget* const target_widget = widget_.get();
  views::NativeViewHost* const target_host = invar_host_;
  const int32_t target_surface_id = invar_surface_id_;
  const auto revision = root_revision_;
  struct WeakFocusGuard {
    base::WeakPtr<ZanOverlayWidget> self;
    ~WeakFocusGuard() {
      if (self) {
        self->focusing_invar_surface_ = false;
      }
    }
  };
  focusing_invar_surface_ = true;
  WeakFocusGuard guard{weak_self};
  void* nv = SurfaceLoader()->native_view()(invar_surface_id_);
  bool skip_host_request_focus = false;
#if BUILDFLAG(IS_WIN)
  // On Windows remote surfaces, `ZanRemoteInputViewWin` is a child `views::View`
  // of `invar_host_`. Focusing `invar_host_` first steals Views focus from the
  // remote input view, causing a spurious `OnBlur -> OnFocus` cycle.
  skip_host_request_focus = WinNativeSurfaceHandle::FromRaw(nv).is_valid();
#endif
  if (request_view_focus && !skip_host_request_focus &&
      !invar_host_->HasFocus()) {
    invar_host_->RequestFocus();
    if (!weak_self || weak_self->widget_.get() != target_widget ||
        weak_self->invar_host_ != target_host ||
        weak_self->invar_surface_id_ != target_surface_id ||
        root_revision_ != revision || !IsShowing() || !widget_ ||
        !widget_->IsActive() || !invar_attached_ ||
        !SurfaceLoader()->is_loaded()) {
      return;
    }
    nv = SurfaceLoader()->native_view()(invar_surface_id_);
  }
  if (nv) {
    FocusInvarNativeViewPlatform(invar_host_, nv);
  }
}

void ZanOverlayWidget::OnInvarHostFocused() {
  FocusInvarSurface(/*request_view_focus=*/false);
}

void ZanOverlayWidget::HideIfFocusMovedToBrowser(uint64_t revision) {
  if (revision != root_revision_ || !IsShowing() || widget_->IsActive()) {
    return;
  }
  // First run's window stays until it is done with: the browser window behind
  // it is unseen, and taking the focus there closes nothing.
  if (stage_)
    return;
  if (const std::string* intent = last_overlay_request_.FindString("intent");
      intent && *intent == "welcome") {
    return;
  }
  if (!ShouldAutoDismissOverlayOnFocusLoss(popup_owner_.generation != 0,
                                           IsFloatingBoost())) {
    return;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  if (popup_owner_.generation) {
    ClosePopup("deactivate");
    return;
  }
  if (now < show_grace_until_) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ZanOverlayWidget::HideIfFocusMovedToBrowser,
                       weak_factory_.GetWeakPtr(), revision),
        (show_grace_until_ - now) + base::Milliseconds(16));
    return;
  }
  views::Widget* browser_widget = GetBrowserWidget();
  const bool browser_active = browser_widget && browser_widget->IsActive();
  views::Widget* member_widget = nullptr;
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      member_widget = group->GetActiveMemberWidget();
    }
  }
  const bool member_active = member_widget && member_widget->IsActive();
  const bool peek_active = peek_ && peek_->IsActive();
  if (browser_active || member_active || peek_active) {
    HideInternal(/*restore_member_focus=*/false);
  }
}

void ZanOverlayWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                             const gfx::Rect& new_bounds) {
  if (widget == browser_widget_ && IsShowing()) {
    if (popup_owner_.generation) {
      ClosePopup("geometry");
      return;
    }
    SyncBounds();
  }
}

#if BUILDFLAG(IS_MAC)
void ZanOverlayWidget::OnWidgetShowStateChanged(views::Widget* widget) {
  // AppKit may complete a fullscreen transition after the last resize.
  if (widget == browser_widget_ && IsShowing())
    ApplyWindowCorners();
}
#endif

void ZanOverlayWidget::OnWidgetVisibilityChanged(views::Widget* widget,
                                                 bool visible) {
  if (!visible && (widget == widget_.get() || widget == browser_widget_)) {
    if (popup_owner_.generation != 0) {
      ClosePopup("hidden");
      return;
    }
    if (!floating_boost_profile_id_.empty() || IsFloatingBoost()) {
      RefreshPopupMouseAccess(false);
      paint_as_active_lock_.reset();
    }
    return;
  }
  if (visible && widget == widget_.get() &&
      (!floating_boost_profile_id_.empty() || IsFloatingBoost())) {
    if (!invar_sidebar_ ||
        invar_sidebar_->GetActiveProfileId() != floating_boost_profile_id_) {
      ++root_revision_;
      HideInternal(/*restore_member_focus=*/false);
      return;
    }
    RefreshPopupMouseAccess(widget_->IsActive());
  }
}

void ZanOverlayWidget::OnWidgetVisibilityOnScreenChanged(views::Widget* widget,
                                                         bool visible) {
  // AppKit can order out the native child along with its parent.
  OnWidgetVisibilityChanged(widget, visible);
}

void ZanOverlayWidget::OnWidgetActivationChanged(views::Widget* widget,
                                                 bool active) {
  if (!IsShowing()) {
    if (!active)
      OnWidgetVisibilityChanged(widget, false);
    return;
  }
  if (widget == widget_.get() && active) {
    MaybeRefreshDefaultBrowserStatus();
    base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
    views::Widget* const target_widget = widget_.get();
    const uint64_t saved_revision = root_revision_;
    const bool was_floating_boost = IsFloatingBoost();
    if (!paint_as_active_lock_) {
      if (views::Widget* browser_widget = GetBrowserWidget()) {
        auto lock = browser_widget->LockPaintAsActive();
        if (!weak_self || weak_self->widget_.get() != target_widget ||
            weak_self->root_revision_ != saved_revision ||
            !weak_self->IsShowing() || !weak_self->widget_->IsActive() ||
            weak_self->IsFloatingBoost() != was_floating_boost) {
          return;
        }
        paint_as_active_lock_ = std::move(lock);
      }
    }
    RefreshPopupMouseAccess();
    if (!popup_owner_.generation || CanPresentPopup())
      FocusInvarSurface(/*request_view_focus=*/true);
    if (weak_self && weak_self->widget_.get() == target_widget) {
      weak_self->KickVsyncPump();
    }
    return;
  }
  const bool overlay_deactivated = (widget == widget_.get() && !active);
  if (overlay_deactivated) {
#if BUILDFLAG(IS_MAC)
    auto* manager = ZanWindowGroupManager::GetInstance();
    auto* group = manager ? manager->GetGroupForHost(browser_) : nullptr;
    auto* member = group ? group->GetActiveMemberWidget() : nullptr;
    if (!popup_mouse_dispatch_ || !popup_mouse_dispatch_->RetainForOwner(
            member ? member : GetBrowserWidget(),
            base::BindOnce(&ZanOverlayWidget::RefreshPopupMouseAccess,
                           weak_factory_.GetWeakPtr(), false)))
#endif
      RefreshPopupMouseAccess(false);
    if (IsFloatingBoost()) {
      paint_as_active_lock_.reset();
    }
  }
  const bool browser_activated = (widget == browser_widget_ && active);
  if (browser_activated) {
    MaybeRefreshDefaultBrowserStatus();
  }
  if (!overlay_deactivated && !browser_activated) {
    return;
  }
  if (!ShouldAutoDismissOverlayOnFocusLoss(popup_owner_.generation != 0,
                                           IsFloatingBoost())) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&ZanOverlayWidget::HideIfFocusMovedToBrowser,
                     weak_factory_.GetWeakPtr(), root_revision_),
      kDeactivationSettleDelay);
}

void ZanOverlayWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == browser_widget_) {
    EndStage(/*tearing_down=*/true, /*browser_destroying=*/true);
    DestroyWidget();
    return;
  }
  if (widget == widget_.get()) {
    floating_boost_profile_id_.clear();
    last_overlay_request_.clear();
    EndStage(/*tearing_down=*/true);
    InvalidatePopupSurface();
    release_hidden_timer_.Stop();
    UnregisterHiddenWarm();
    if (invar_sidebar_) {
      invar_sidebar_->StopOmniboxSession();
    }
#if BUILDFLAG(IS_WIN)
    remote_fallback_sub_ = {};
#endif
    UninstallParentFocusSubclass();
    widget_observations_.RemoveObservation(widget);
    ZanInvarLoader* loader = SurfaceLoader();
    if (invar_attached_ && invar_host_) {
      void* nv = (invar_surface_id_ > 0 && loader->is_loaded())
                     ? loader->native_view()(invar_surface_id_)
                     : nullptr;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
      SyncRemoteLayer(loader, invar_surface_id_, nullptr, 0);
#endif
#if BUILDFLAG(IS_MAC)
      UnmountOverlayViewPlatform(invar_host_, nv);
#else
      DetachInvarNativeViewPlatform(invar_host_, nv);
#endif
      invar_attached_ = false;
    }
    if (invar_surface_id_ > 0) {
      if (loader->is_loaded()) {
        loader->detach()(invar_surface_id_);
      }
      invar_surface_id_ = -1;
    }
    owner_ = nullptr;
    remote_cloak_fallback_timer_.Stop();
    remote_frame_cloaked_ = false;
    remote_frame_stale_ = false;
#if BUILDFLAG(IS_WIN)
    visual_cleared_ = false;
    focus_active_web_contents_on_hide_ = false;
#endif
    invar_host_ = nullptr;
    overlay_sync_state_.Reset();
    overlay_snapshot_gate_.Reset();
    last_omnibox_delta_json_.clear();
    paint_as_active_lock_.reset();
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

}  // namespace zan
