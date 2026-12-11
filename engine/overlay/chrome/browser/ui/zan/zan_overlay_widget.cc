#include "chrome/browser/ui/zan/zan_overlay_widget.h"

#include <algorithm>
#include <map>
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
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/view.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include <commctrl.h>
#include <dwmapi.h>
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "ui/views/win/hwnd_util.h"
#endif

namespace zan {

namespace {

constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);
constexpr base::TimeDelta kShowActivationGrace = base::Milliseconds(300);
constexpr base::TimeDelta kDuplicateShowWindow = base::Milliseconds(150);
constexpr base::TimeDelta kHiddenOverlayReclaimDelay = base::Seconds(30);
constexpr size_t kMaxWarmHiddenOverlays = 4;

std::vector<ZanOverlayWidget*>& HiddenWarmOverlays() {
  static base::NoDestructor<std::vector<ZanOverlayWidget*>> hidden;
  return *hidden;
}

std::string RequestSignature(const base::DictValue& request) {
  const std::string* intent = request.FindString("intent");
  const std::string* scope = request.FindString("scope");
  const std::string* q = request.FindString("initialQuery");
  return (intent ? *intent : "") + "|" + (scope ? *scope : "") + "|" +
         (q ? *q : "");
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
      0u,
      &ZanOverlayWidget::OnInvarInvokeJsonThunk,
      &ZanOverlayWidget::OnInvarSetDragRectsThunk,
      &ZanOverlayWidget::OnInvarUnhandledKeyThunk,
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

// static
void ZanOverlayWidget::OnInvarUnhandledKeyThunk(void* /*host_ctx*/,
                                                uint32_t /*key_code*/,
                                                uint32_t /*mods*/) {}

void ZanOverlayWidget::SetInvarSidebar(ZanInvarSidebar* sidebar) {
  if (!sidebar && invar_surface_id_ > 0) {
    DestroyWidget();
  }
  invar_sidebar_ = sidebar;
}

void ZanOverlayWidget::OnSidebarSnapshotUpdated(
    const base::DictValue& base_snapshot) {
  if (invar_surface_id_ <= 0) {
    return;
  }
  if (!IsShowing()) {
    overlay_base_synced_ = false;
    return;
  }
  PushInvarOverlayState(last_overlay_request_, /*open=*/true, &base_snapshot);
}

void ZanOverlayWidget::PushInvarOverlayDeltaOnly(const base::DictValue& request,
                                                 bool open) {
  ZanInvarLoader* loader = ZanInvarLoader::Get();
  if (invar_surface_id_ <= 0 || !loader->is_loaded()) {
    return;
  }
  if (!loader->HasCapability(ZAN_INVAR_CAP_OVERLAY_DELTA)) {
    PushInvarOverlayState(request, open);
    return;
  }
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
      !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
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
  overlay_base_synced_ = true;
  if (!overlay_snapshot_gate_.ShouldPush(*encoded)) {
    return;
  }
  ZanInvarLoader::Get()->push_snapshot()(
      invar_surface_id_, encoded->data(),
      static_cast<uint32_t>(encoded->size()));
  if (open) {
    KickVsyncPump();
  }
}

void ZanOverlayWidget::HandleInvarInvoke(uint64_t req_id,
                                         const std::string& method,
                                         const std::string& params_json) {
  if (method == "overlayClose") {
    bool has_seq = false;
    uint64_t req_seq = 0;
    if (!params_json.empty()) {
      if (auto parsed =
              base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC)) {
        if (auto s = parsed->FindDouble("seq"); s && *s >= 0.0) {
          has_seq = true;
          req_seq = static_cast<uint64_t>(*s);
        }
      }
    }
    const bool accepted =
        ShouldAcceptOverlayClose(has_seq, req_seq, overlay_open_seq_);
    base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
    if (accepted) {
      Hide();
    }
    if (weak_self && req_id != 0 && weak_self->invar_surface_id_ > 0 &&
        ZanInvarLoader::Get()->is_loaded()) {
      const char* reply = accepted ? "true" : "false";
      const size_t reply_len = accepted ? 4 : 5;
      ZanInvarLoader::Get()->invoke_reply()(weak_self->invar_surface_id_,
                                            req_id, 1, reply, reply_len);
    }
    return;
  }
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  if (invar_sidebar_) {
    invar_sidebar_->HandleOverlayInvokeJson(req_id, invar_surface_id_, method,
                                            params_json);
  }
  if (weak_self) {
    weak_self->KickVsyncPump();
  }
}

bool ZanOverlayWidget::Show(base::DictValue request) {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_ || !browser_widget || !browser_widget->IsVisible()) {
    return false;
  }

  if (!invar_sidebar_ || !IsInvarUiEnabled() ||
      !ZanInvarLoader::Get()->is_loaded()) {
    DestroyWidget();
    return false;
  }

  const base::TimeTicks now = base::TimeTicks::Now();
  const std::string sig = RequestSignature(request);
  const bool duplicate_burst =
      IsShowing() && sig == last_show_signature_ &&
      (now - last_show_time_) < kDuplicateShowWindow;

  release_hidden_timer_.Stop();
  UnregisterHiddenWarm();

  if (!widget_) {
    EnsureWidget();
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
    if (overlay_base_synced_ && !invar_sidebar_->HasPendingSnapshot()) {
      invar_sidebar_->StopOmniboxSession();
      PushInvarOverlayDeltaOnly(last_overlay_request_, /*open=*/true);
    } else {
      PushInvarOverlayState(last_overlay_request_, /*open=*/true);
    }
  }

  last_show_time_ = now;
  last_show_signature_ = sig;
  show_grace_until_ = now + kShowActivationGrace;

  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  views::Widget* const target_widget = widget_.get();
  if (!target_widget) {
    return false;
  }
  if (!paint_as_active_lock_) {
    auto lock = browser_widget->LockPaintAsActive();
    if (!weak_self || weak_self->widget_.get() != target_widget) {
      return false;
    }
    paint_as_active_lock_ = std::move(lock);
  }

  SyncBounds();
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return false;
  }
  widget_->Show();
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return false;
  }
  widget_->StackAtTop();
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return false;
  }
  widget_->Activate();
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return false;
  }
  FocusInvarSurface(/*request_view_focus=*/true);
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return false;
  }
  weak_self->KickVsyncPump();
  return true;
}

bool ZanOverlayWidget::ShowFromHost(const std::string& intent,
                                    const std::string& scope,
                                    const std::string& initial_query) {
  base::DictValue request;
  request.Set("kind", "cmdk");
  request.Set("intent", (intent == "navigate" || intent == "newTab" ||
                         intent == "settings")
                            ? intent
                            : std::string("command"));
  request.Set("scope", (scope == "tabs" || scope == "about")
                           ? scope
                           : std::string("all"));
  if (!initial_query.empty()) {
    request.Set("initialQuery", initial_query);
  }
  request.Set("targetWindowId", window_id_);
  return Show(std::move(request));
}

bool ZanOverlayWidget::Hide() {
  return HideInternal(/*restore_member_focus=*/true);
}

bool ZanOverlayWidget::HideInternal(bool restore_member_focus) {
  if (!IsShowing()) {
    return false;
  }
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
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
  if (!weak_self || !widget_) {
    return true;
  }
  widget_->Hide();
  if (!weak_self) {
    return true;
  }
  paint_as_active_lock_.reset();
  if (restore_member_focus) {
#if BUILDFLAG(IS_WIN)
    if (overlay_owned_focus) {
      views::Widget* restore_target = nullptr;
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
          if (!weak_self) {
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
              if (!cur_focus || focus_stuck_on_overlay) {
                ::SetFocus(target_hwnd);
              }
            }
          }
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
  if (!weak_self) {
    return true;
  }
  if (invar_surface_id_ > 0) {
    PushInvarOverlayDeltaOnly(base::DictValue(), /*open=*/false);
    // Keep up to kMaxWarmHiddenOverlays GPU swapchains warm for 30s so repeated
    // Cmd+K / Cmd+L / Settings opens pay 0 OS window & swapchain allocation,
    // while evicting oldest immediately on cap or surface-pool pressure.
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
  auto& hidden = HiddenWarmOverlays();
  while (!hidden.empty()) {
    ZanOverlayWidget* victim = hidden.front();
    hidden.erase(hidden.begin());
    if (victim && !victim->IsShowing() && victim->invar_surface_id_ > 0) {
      victim->DestroyWidget();
      return true;
    }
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

bool ZanOverlayWidget::IsShowing() const {
  return widget_ && widget_->IsVisible();
}

void ZanOverlayWidget::EnsureWidget() {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_widget || !invar_sidebar_ || !IsInvarUiEnabled() ||
      !ZanInvarLoader::Get()->is_loaded()) {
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
  widget_->SetVisibilityChangedAnimationsEnabled(false);

  ZanInvarLoader* loader = ZanInvarLoader::Get();
  constexpr char kKind[] = "overlay";
  invar_surface_id_ = loader->attach()(kKind, sizeof(kKind) - 1,
                                       /*clear_bg=*/1, &GetInvarVtable(),
                                       this);
  while (invar_surface_id_ <= 0 &&
         (ReclaimOneHiddenOverlay() || ZanToastWidget::ReclaimOneToast())) {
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
  if (!AttachInvarNativeViewPlatform(invar_host_, native_view,
                                     /*forward_browser_shortcuts=*/false,
                                     reinterpret_cast<uint64_t>(this))) {
    LOG(ERROR) << "[zan-invar] overlay platform attach failed";
    loader->detach()(invar_surface_id_);
    invar_surface_id_ = -1;
    invar_host_ = nullptr;
    widget_.reset();
    return;
  }
  invar_attached_ = true;
  InstallParentFocusSubclass();
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this),
                                          widget_.get());
#endif
  overlay_base_synced_ = false;
  overlay_snapshot_gate_.Reset();
  widget_observations_.AddObservation(widget_.get());
  if (!widget_observations_.IsObservingSource(browser_widget)) {
    browser_widget_ = browser_widget;
    widget_observations_.AddObservation(browser_widget);
  }
}

void ZanOverlayWidget::DestroyWidget() {
  release_hidden_timer_.Stop();
  UnregisterHiddenWarm();
  if (invar_sidebar_) {
    invar_sidebar_->StopOmniboxSession();
  }
#if BUILDFLAG(IS_WIN)
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
  UninstallParentFocusSubclass();
  widget_observations_.RemoveAllObservations();
  browser_widget_ = nullptr;
  paint_as_active_lock_.reset();
  if (invar_attached_ && invar_host_) {
    void* nv = (invar_surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded())
                   ? ZanInvarLoader::Get()->native_view()(invar_surface_id_)
                   : nullptr;
    DetachInvarNativeViewPlatform(invar_host_, nv);
    invar_attached_ = false;
  }
  if (invar_surface_id_ > 0) {
    if (ZanInvarLoader::Get()->is_loaded()) {
      ZanInvarLoader::Get()->detach()(invar_surface_id_);
    }
    invar_surface_id_ = -1;
  }
  invar_host_ = nullptr;
  overlay_base_synced_ = false;
  overlay_snapshot_gate_.Reset();
  widget_.reset();
}

void ZanOverlayWidget::SyncBounds() {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!widget_ || !browser_widget) {
    return;
  }
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  views::Widget* const target_widget = widget_.get();
  widget_->SetBounds(browser_widget->GetClientAreaBoundsInScreen());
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
      ZanInvarLoader::Get()->is_loaded()) {
    void* nv = ZanInvarLoader::Get()->native_view()(invar_surface_id_);
    if (nv) {
      SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
    }
  }
  if (!weak_self || weak_self->widget_.get() != target_widget) {
    return;
  }
  KickVsyncPump();
}

void ZanOverlayWidget::KickVsyncPump() {
#if BUILDFLAG(IS_WIN)
  if (widget_ && IsShowing()) {
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
#endif
}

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
  const bool square =
      browser_widget->IsMaximized() || browser_widget->IsFullscreen();
  const DWM_WINDOW_CORNER_PREFERENCE pref =
      square ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref,
                        sizeof(pref));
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
      invar_surface_id_ <= 0 || !ZanInvarLoader::Get()->is_loaded()) {
    return;
  }
  base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
  views::Widget* const target_widget = widget_.get();
  views::NativeViewHost* const target_host = invar_host_;
  const int32_t target_surface_id = invar_surface_id_;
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
  if (request_view_focus && !invar_host_->HasFocus()) {
    invar_host_->RequestFocus();
    if (!weak_self || weak_self->widget_.get() != target_widget ||
        weak_self->invar_host_ != target_host ||
        weak_self->invar_surface_id_ != target_surface_id || !IsShowing() ||
        !widget_ || !widget_->IsActive() || !invar_attached_ ||
        !ZanInvarLoader::Get()->is_loaded()) {
      return;
    }
  }
  if (void* nv = ZanInvarLoader::Get()->native_view()(invar_surface_id_)) {
    FocusInvarNativeViewPlatform(invar_host_, nv);
  }
}

void ZanOverlayWidget::OnInvarHostFocused() {
  FocusInvarSurface(/*request_view_focus=*/false);
}

void ZanOverlayWidget::HideIfFocusMovedToBrowser() {
  if (!IsShowing() || widget_->IsActive()) {
    return;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  if (now < show_grace_until_) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ZanOverlayWidget::HideIfFocusMovedToBrowser,
                       weak_factory_.GetWeakPtr()),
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
    SyncBounds();
  }
}

void ZanOverlayWidget::OnWidgetActivationChanged(views::Widget* widget,
                                                 bool active) {
  if (!IsShowing()) {
    return;
  }
  if (widget == widget_.get() && active) {
    base::WeakPtr<ZanOverlayWidget> weak_self = weak_factory_.GetWeakPtr();
    views::Widget* const target_widget = widget_.get();
    FocusInvarSurface(/*request_view_focus=*/true);
    if (weak_self && weak_self->widget_.get() == target_widget) {
      weak_self->KickVsyncPump();
    }
    return;
  }
  const bool overlay_deactivated = (widget == widget_.get() && !active);
  const bool browser_activated = (widget == browser_widget_ && active);
  if (!overlay_deactivated && !browser_activated) {
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&ZanOverlayWidget::HideIfFocusMovedToBrowser,
                     weak_factory_.GetWeakPtr()),
      kDeactivationSettleDelay);
}

void ZanOverlayWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == browser_widget_) {
    DestroyWidget();
    return;
  }
  if (widget == widget_.get()) {
    release_hidden_timer_.Stop();
    UnregisterHiddenWarm();
    if (invar_sidebar_) {
      invar_sidebar_->StopOmniboxSession();
    }
#if BUILDFLAG(IS_WIN)
    ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
#endif
    UninstallParentFocusSubclass();
    widget_observations_.RemoveObservation(widget);
    if (invar_attached_ && invar_host_) {
      void* nv = (invar_surface_id_ > 0 && ZanInvarLoader::Get()->is_loaded())
                     ? ZanInvarLoader::Get()->native_view()(invar_surface_id_)
                     : nullptr;
      DetachInvarNativeViewPlatform(invar_host_, nv);
      invar_attached_ = false;
    }
    if (invar_surface_id_ > 0) {
      if (ZanInvarLoader::Get()->is_loaded()) {
        ZanInvarLoader::Get()->detach()(invar_surface_id_);
      }
      invar_surface_id_ = -1;
    }
    invar_host_ = nullptr;
    paint_as_active_lock_.reset();
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

}  // namespace zan
