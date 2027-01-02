#include "chrome/browser/ui/zan/zan_prompt_widget.h"

#include "build/build_config.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/picture_in_picture/picture_in_picture_window_manager.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_prompt_media.h"
#include "chrome/browser/ui/zan/zan_ui_language_prefs.h"
#include "ui/base/ui_base_types.h"
#include "ui/color/color_id.h"
#include "ui/color/color_provider.h"
#include "ui/events/event.h"
#include "ui/events/event_handler.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/color_utils.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"
#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#elif BUILDFLAG(IS_WIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "ui/aura/window.h"
#include "ui/aura/window_targeter.h"
#include "ui/views/win/hwnd_util.h"
#endif

namespace zan {
namespace {

int64_t NowUs() { return base::TimeTicks::Now().since_origin().InMicroseconds(); }

ZanInvarLoader* PromptLoader() {
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  return ZanInvarLoader::ForSurface(permission_prompt_wire::kSurfaceKind);
#else
  return ZanInvarLoader::Get();
#endif
}

const ZanInvarHostVtable& PromptVtable(
    decltype(ZanInvarHostVtable::invoke_json) fn) {
  static ZanInvarHostVtable v = {sizeof(ZanInvarHostVtable), 0u, nullptr,
                                 nullptr, nullptr};
  v.invoke_json = fn;
  return v;
}

bool IsDarkWidget(views::Widget* w) {
  const auto* cp = w ? w->GetColorProvider() : nullptr;
  return cp && color_utils::IsDark(cp->GetColor(ui::kColorDialogBackground));
}

PermissionCardPlacementInput MakePlacement(const ZanPromptAnchorSnapshot& a,
                                           int h) {
  return {a.anchor_rect, a.viewport_bounds, a.page_bounds, a.back_button_rect,
          a.anchor_kind, a.align_trailing, h};
}

PermissionRect ToPermissionRect(const gfx::Rect& r) {
  return {r.x(), r.y(), r.width(), r.height()};
}

}  // namespace

#if BUILDFLAG(IS_WIN)
class PromptCardWindowTargeter final : public aura::WindowTargeter {
 public:
  bool GetHitTestRects(aura::Window* target,
                       gfx::Rect* hit_test_rect_mouse,
                       gfx::Rect* hit_test_rect_touch) const override {
    if (target) {
      const PermissionRect card = ComputePermissionCardBoundsFromWidgetBounds(
          ToPermissionRect(target->bounds()));
      if (!card.IsEmpty()) {
        const gfx::Rect hit_rect(card.x, card.y, card.w, card.h);
        if (hit_test_rect_mouse) *hit_test_rect_mouse = hit_rect;
        if (hit_test_rect_touch) *hit_test_rect_touch = hit_rect;
        return true;
      }
    }
    return aura::WindowTargeter::GetHitTestRects(target, hit_test_rect_mouse,
                                                 hit_test_rect_touch);
  }
};

class ZanPromptWidget::WinInputPreTargetHandler final : public ui::EventHandler {
 public:
  explicit WinInputPreTargetHandler(ZanPromptWidget* o) : owner_(o) {}
  void OnMouseEvent(ui::MouseEvent* e) override {
    if (owner_ && e && (e->type() == ui::EventType::kMousePressed ||
                        e->type() == ui::EventType::kMouseReleased)) {
      owner_->RecordOsInput(NowUs(), false, false);
    }
  }
  void OnKeyEvent(ui::KeyEvent* e) override {
    if (owner_ && e && e->type() == ui::EventType::kKeyPressed) {
      owner_->RecordOsInput(NowUs(), true, e->is_repeat());
    }
  }
 private:
  raw_ptr<ZanPromptWidget> owner_;
};
#endif

ZanPromptPayload::ZanPromptPayload() = default;
ZanPromptPayload::ZanPromptPayload(ZanPromptPayload&&) noexcept = default;
ZanPromptPayload& ZanPromptPayload::operator=(ZanPromptPayload&&) noexcept =
    default;
ZanPromptPayload::~ZanPromptPayload() = default;

ZanPromptWidget::ZanPromptWidget() = default;
ZanPromptWidget::~ZanPromptWidget() { Close(); }

bool ZanPromptWidget::Show(const ZanPromptAnchorSnapshot& anchor,
                           ZanPromptPayload payload,
                           DecisionCallback on_decision,
                           FallbackCallback on_fallback) {
  if (!anchor.valid || !anchor.parent_widget || anchor.parent_widget->IsClosed())
    return false;
  ZanInvarLoader* loader = PromptLoader();
  if (!loader || !loader->EnsureLoaded() || !loader->is_loaded() ||
      !loader->HasCapability(ZAN_INVAR_CAP_PERMISSION_PROMPT)) {
    return false;
  }
  payload_ = std::move(payload);
  media_ = std::move(payload_.media);
  device_list_state_.CloseAll();
  const int init_w = ComputePermissionCardWidth(
      anchor.viewport_bounds.IsEmpty() ? anchor.page_bounds.w
                                       : anchor.viewport_bounds.w);
  current_card_height_ = ComputeCurrentCardHeight(init_w);
  on_decision_ = std::move(on_decision);
  on_fallback_ = std::move(on_fallback);
  fallback_triggered_ = false;
  if (!ComputePermissionCardPlacement(MakePlacement(anchor, current_card_height_))
           .placed) {
    media_.reset();
    return false;
  }

  parent_widget_ = anchor.parent_widget;
  last_parent_bounds_ =
      ToPermissionRect(parent_widget_->GetWindowBoundsInScreen());
  parent_widget_->AddObserver(this);

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams p(views::Widget::InitParams::CLIENT_OWNS_WIDGET,
                              views::Widget::InitParams::TYPE_POPUP);
  p.parent = parent_widget_->GetNativeView();
  p.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  p.activatable = views::Widget::InitParams::Activatable::kYes;
  p.accept_events = true;
  p.z_order = ui::ZOrderLevel::kSecuritySurface;  // S9
#if BUILDFLAG(IS_WIN)
  p.dont_show_in_taskbar = true;
#endif
  p.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  p.name = "ZanPermissionPromptWidget";
  widget_->Init(std::move(p));
#if BUILDFLAG(IS_WIN)
  if (aura::Window* native_window = widget_->GetNativeView()) {
    native_window->SetEventTargeter(
        std::make_unique<PromptCardWindowTargeter>());
  }
#endif
  widget_->AddObserver(this);
  invar_host_ = widget_->SetContentsView(std::make_unique<views::NativeViewHost>());

  owner_ = loader;
  const std::string_view kind = permission_prompt_wire::kSurfaceKind;
  const auto& vt = PromptVtable(&ZanPromptWidget::OnInvokeJsonThunk);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (loader == ZanInvarLoader::RemoteIfLoaded() && loader->attach_ex()) {
    invar_surface_id_ = loader->attach_ex()(
        kind.data(), static_cast<uint32_t>(kind.size()), 1,
        ZAN_INVAR_EMBED_NON_ACTIVATING, &vt, this);
  } else
#endif
  {
    invar_surface_id_ = loader->attach()(
        kind.data(), static_cast<uint32_t>(kind.size()), 1, &vt, this);
  }
  void* nv = invar_surface_id_ > 0 ? loader->native_view()(invar_surface_id_) : nullptr;
  if (!nv || !AttachInvarNativeViewPlatform(invar_host_, nv, false, 0)) {
    TearDownSurfaceAndWidget();
    return false;
  }
  invar_attached_ = true;

  outer_widget_pip_occluded_ = false;
  pip_occlusion_poll_timer_.Stop();
  pip_occlusion_.emplace(this);
  pip_occlusion_->Observe(widget_.get());  // S4
#if BUILDFLAG(IS_MAC)
  mac_input_observer_ = CreateMacPromptOsInputObserver(
      widget_.get(), base::BindRepeating(&ZanPromptWidget::RecordOsInput,
                                         weak_factory_.GetWeakPtr()));
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    remote_fallback_sub_ = RegisterMacRemoteFallbackCallback(
        base::BindRepeating(&ZanPromptWidget::TriggerFallbackToNative,
                            weak_factory_.GetWeakPtr()));
  }
#elif BUILDFLAG(IS_WIN)
  win_input_handler_ = std::make_unique<WinInputPreTargetHandler>(this);
  if (auto* root = widget_->GetRootView())
    root->AddPreTargetHandler(win_input_handler_.get());
  if (owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
        base::BindRepeating(&ZanPromptWidget::TriggerFallbackToNative,
                            weak_factory_.GetWeakPtr()));
  }
#endif

  prompt_id_ = gate_.BeginPrompt(NowUs(), payload_.buttons);
  ++deactivation_seq_;
  activation_tracker_.Reset(parent_widget_->IsActive(),
                            /*prompt_active=*/false);
  if (media_) {
    media_->Start(base::BindRepeating(&ZanPromptWidget::OnMediaStateChanged,
                                      weak_factory_.GetWeakPtr()));
  }
  if (!Reposition(anchor, false) || !PushSnapshot()) {
    TearDownSurfaceAndWidget();
    return false;
  }
  widget_->ShowInactive();  // Never steals focus on initial mount.
  if (!SyncSurfaceBounds()) {
    TearDownSurfaceAndWidget();
    return false;
  }
  const PermissionRect settled =
      ToPermissionRect(widget_->GetWindowBoundsInScreen());
  last_prompt_bounds_ = settled;
  last_settled_actual_bounds_ = settled;
#if BUILDFLAG(IS_MAC)
  SyncMacPointerGate();
#endif
  shown_ = true;
  return true;
}

bool ZanPromptWidget::UpdateAnchor(const ZanPromptAnchorSnapshot& anchor) {
  if (!widget_ || !anchor.valid) return false;
  const bool prev_flipped_above = flipped_above_;
  const int prev_card_width = current_card_width_;
  if (!Reposition(anchor, true)) return false;
  if (!fallback_triggered_ &&
      ShouldPushPermissionSnapshotAfterReposition(
          prev_flipped_above, prev_card_width, flipped_above_,
          current_card_width_, shown_, gate_.decided())) {
    if (!PushSnapshot()) return false;
  }
  return true;
}

void ZanPromptWidget::FocusPrompt() {
  if (!widget_ || widget_->IsClosed()) return;
  auto weak_self = weak_factory_.GetWeakPtr();
  widget_->Activate();
  if (!weak_self) return;
  if (invar_attached_ && invar_host_ && invar_surface_id_ > 0 && owner_ &&
      owner_->is_loaded()) {
    if (void* nv = owner_->native_view()(invar_surface_id_))
      FocusInvarNativeViewPlatform(invar_host_, nv);
  }
}

void ZanPromptWidget::Close() {
  on_decision_.Reset();
  on_fallback_.Reset();
  TearDownSurfaceAndWidget();
}

std::optional<gfx::Rect> ZanPromptWidget::GetBoundsInScreen() const {
  if (!widget_ || widget_->IsClosed()) return std::nullopt;
  const PermissionRect card = ComputePermissionCardBoundsFromWidgetBounds(
      ToPermissionRect(widget_->GetWindowBoundsInScreen()));
  if (card.IsEmpty()) return std::nullopt;
  return gfx::Rect(card.x, card.y, card.w, card.h);
}

void ZanPromptWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == parent_widget_) {
    parent_widget_->RemoveObserver(this);
    parent_widget_ = nullptr;
    Close();
  } else if (widget == widget_.get()) {
    on_decision_.Reset();
    on_fallback_.Reset();
    DetachSurfaceAndObservers();
    widget->RemoveObserver(this);
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

void ZanPromptWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                            const gfx::Rect& new_bounds) {
  if (!widget_ || !widget_->IsVisible()) return;
  const bool is_parent = (widget == parent_widget_);
  const bool is_prompt = (widget == widget_.get());
  if (!is_parent && !is_prompt) return;

  const PermissionRect current = ToPermissionRect(new_bounds);
  std::optional<PermissionRect>& last_bounds =
      is_parent ? last_parent_bounds_ : last_prompt_bounds_;
  if (ShouldResetPermissionCooldownOnBoundsChange(last_bounds, current)) {
    last_bounds = current;
    gate_.ResetCooldown(NowUs());
    if (outer_widget_pip_occluded_) RecomputePipOcclusion();
  }
  if (is_prompt) {
#if BUILDFLAG(IS_MAC)
    SyncMacPointerGate();
#elif BUILDFLAG(IS_WIN)
    if (invar_attached_ && invar_host_ && invar_surface_id_ > 0 && owner_ &&
        owner_->is_loaded()) {
      if (void* nv = owner_->native_view()(invar_surface_id_)) {
        widget_->LayoutRootViewIfNecessary();
        SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
      }
    }
#endif
  }
}

void ZanPromptWidget::OnWidgetActivationChanged(views::Widget* widget, bool active) {
  if (!widget) return;
  const bool is_parent = (widget == parent_widget_);
  const bool is_prompt = (widget == widget_.get());
  if (!is_parent && !is_prompt) return;

  const auto member =
      is_parent ? PromptFamilyMember::kParent : PromptFamilyMember::kPrompt;
  const auto update = activation_tracker_.OnActivationChanged(member, active);
  if (active) {
    ++deactivation_seq_;
  } else if (update.schedule_deactivation_settle) {
    const uint64_t seq = ++deactivation_seq_;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanPromptWidget::SettleFamilyDeactivation,
                                  weak_factory_.GetWeakPtr(), seq));
  }
  if (update.should_reset_cooldown) {
    gate_.ResetCooldown(NowUs());
  }
}

void ZanPromptWidget::SettleFamilyDeactivation(uint64_t seq) {
  if (seq != deactivation_seq_) return;
  bool any_active =
      (parent_widget_ && !parent_widget_->IsClosed() &&
       parent_widget_->IsActive()) ||
      (widget_ && !widget_->IsClosed() && widget_->IsActive());
#if BUILDFLAG(IS_WIN)
  if (!any_active) {
    HWND fg = ::GetForegroundWindow();
    if (fg && !::IsIconic(fg)) {
      HWND parent_hwnd = (parent_widget_ && !parent_widget_->IsClosed())
                             ? views::HWNDForWidget(parent_widget_.get())
                             : nullptr;
      HWND prompt_hwnd = (widget_ && !widget_->IsClosed())
                             ? views::HWNDForWidget(widget_.get())
                             : nullptr;
      if (fg == parent_hwnd || fg == prompt_hwnd) {
        any_active = true;
      }
    }
  }
#endif
  activation_tracker_.CommitPendingDeactivation(any_active);
}

void ZanPromptWidget::OnWidgetVisibilityChanged(views::Widget* widget,
                                                bool visible) {
  if (widget != widget_.get()) return;
#if BUILDFLAG(IS_MAC)
  if (!visible) {
    SetWindowPointerGatePlatform(widget_.get(), nullptr, 0, 0, 0, 0);
  } else if (shown_) {
    SyncMacPointerGate();
  }
#endif
  if (!shown_ || !media_) return;
  if (!visible) {
    media_->StopCapture();
  } else if (!gate_.decided() && !fallback_triggered_) {
    media_->Start(base::BindRepeating(&ZanPromptWidget::OnMediaStateChanged,
                                      weak_factory_.GetWeakPtr()));
  }
}

void ZanPromptWidget::OnOcclusionStateChanged(bool occluded) {
  outer_widget_pip_occluded_ = occluded;
  if (occluded) {
    if (!pip_occlusion_poll_timer_.IsRunning()) {
      pip_occlusion_poll_timer_.Start(
          FROM_HERE, base::Milliseconds(50),
          base::BindRepeating(&ZanPromptWidget::RecomputePipOcclusion,
                              weak_factory_.GetWeakPtr()));
    }
  } else {
    pip_occlusion_poll_timer_.Stop();
  }
  RecomputePipOcclusion();
}

void ZanPromptWidget::RecomputePipOcclusion() {
  if (!widget_ || widget_->IsClosed()) {
    pip_occlusion_poll_timer_.Stop();
    outer_widget_pip_occluded_ = false;
    return;
  }
  std::optional<PermissionRect> pip_rect;
  if (outer_widget_pip_occluded_) {
    if (auto* mgr = PictureInPictureWindowManager::GetInstance()) {
      if (auto b = mgr->GetPictureInPictureWindowBoundsInScreen();
          b.has_value()) {
        pip_rect = ToPermissionRect(*b);
      }
    }
  }
  const bool occluded = ComputePermissionCardOccludedByPip(
      outer_widget_pip_occluded_,
      ToPermissionRect(widget_->GetWindowBoundsInScreen()), pip_rect);
  if (occluded == gate_.pip_occluded()) return;
  gate_.SetPipOccluded(occluded, NowUs());
  if (!PushSnapshot() && shown_) TriggerFallbackToNative();
}

// static
void ZanPromptWidget::OnInvokeJsonThunk(void* ctx, uint64_t, const char* m,
                                        uint32_t mlen, const char* p,
                                        uint32_t plen) {
  if (!ctx || !m || mlen == 0) return;
  static_cast<ZanPromptWidget*>(ctx)->HandleInvokeJson(
      std::string(m, mlen), (p && plen > 0) ? std::string(p, plen) : "");
}

void ZanPromptWidget::HandleInvokeJson(std::string method,
                                       std::string params_json) {
  namespace w = permission_prompt_wire;
  auto dict = base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC);
  uint64_t wire_id = 0u;
  if (dict) {
    if (auto n = dict->FindDouble(w::kPromptId); n.has_value()) {
      if (auto parsed = ParseStrictPromptIdDouble(*n); parsed.has_value()) {
        wire_id = *parsed;
      }
    }
  }

  if (method == w::kDeviceListToggledMethod) {
    if (prompt_id_ == 0u || wire_id != prompt_id_ || !dict) return;
    const std::string* kind = dict->FindString(w::kKind);
    const std::optional<bool> open = dict->FindBool(w::kOpen);
    if (!kind || !open.has_value()) return;
    const bool is_camera = (*kind == w::kDeviceKindCamera);
    if (!is_camera && *kind != w::kDeviceKindMic) return;
    device_list_state_.ApplyToggle(is_camera, *open);
    gate_.ResetCooldown(NowUs());
    if (last_anchor_.valid && !Reposition(last_anchor_, false)) {
      if (shown_) TriggerFallbackToNative();
      return;
    }
    if (!PushSnapshot() && shown_) TriggerFallbackToNative();
    return;
  }

  if (method == w::kPreviewToggledMethod) {
    if (prompt_id_ == 0u || wire_id != prompt_id_) return;
    gate_.ResetCooldown(NowUs());
    if (!PushSnapshot() && shown_) TriggerFallbackToNative();
    return;
  }

  if (method == w::kDeviceSelectedMethod) {
    if (prompt_id_ == 0u || wire_id != prompt_id_ || gate_.decided() || !dict ||
        !media_) {
      return;
    }
    const std::string* kind = dict->FindString(w::kKind);
    const std::string* dev_id = dict->FindString(w::kDeviceId);
    if (!kind || !dev_id) return;
    const bool is_camera = (*kind == w::kDeviceKindCamera);
    if (!is_camera && *kind != w::kDeviceKindMic) return;
    if (media_->SelectDevice(is_camera, *dev_id)) {
      if (!PushSnapshot() && shown_) TriggerFallbackToNative();
    }
    return;
  }

  if (method != w::kActionMethod) return;
  const std::string* act = dict ? dict->FindString(w::kAction) : nullptr;
  if (!act) return;
  if (outer_widget_pip_occluded_) RecomputePipOcclusion();
  const auto eval = gate_.EvaluateDecision(wire_id, *act, NowUs());
  if (!eval.accepted || !on_decision_) return;
  if (media_) {
    // Strictly stop capture first (preserves selected device IDs), then write
    // Chromium device preference ranking before invoking delegate Accept.
    media_->StopCapture();
    if (eval.outcome == PermissionDelegateOutcome::kAccept ||
        eval.outcome == PermissionDelegateOutcome::kAcceptThisTime) {
      media_->CommitSelectedDevices();
    }
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(std::move(on_decision_), eval.outcome));
}

void ZanPromptWidget::OnMediaStateChanged() {
  if (!shown_ || fallback_triggered_) return;
  const int desired_h = ComputeCurrentCardHeight(current_card_width_);
  if (desired_h != current_card_height_ && last_anchor_.valid &&
      !Reposition(last_anchor_, false)) {
    TriggerFallbackToNative();
    return;
  }
  if (!PushSnapshot() && shown_) TriggerFallbackToNative();
}

int ZanPromptWidget::ComputeCurrentCardHeight(int card_width) const {
  PermissionCardHeightInput in;
  in.has_camera = payload_.has_camera;
  in.has_mic = payload_.has_mic;
  in.multi_item_count = static_cast<int>(payload_.item_keys.size());
  in.has_note = payload_.has_note;
  in.open_device_rows = media_ ? device_list_state_.OpenRowCount(
                                     media_->camera_count(), media_->mic_count())
                               : 0;
  in.card_width = card_width;
  in.allow_once_enabled = payload_.buttons.show_allow_once;
  in.vertical_buttons = ShouldStackPermissionButtonsVertically(
      card_width, payload_.buttons.show_allow_once, payload_.allow_label_utf8,
      payload_.allow_once_label_utf8, payload_.block_label_utf8);
  in.long_title = payload_.title.size() > 34u;
  return ComputePermissionCardHeight(in);
}

void ZanPromptWidget::RecordOsInput(int64_t event_us, bool is_keyboard,
                                    bool is_repeat) {
  if (++next_input_event_id_ == 0u) ++next_input_event_id_;
  gate_.RecordOsInputEvent(next_input_event_id_, event_us, is_keyboard,
                           is_repeat);
}

bool ZanPromptWidget::Reposition(const ZanPromptAnchorSnapshot& anchor,
                                 bool reset_cooldown) {
  if (!widget_ || !invar_host_ || !anchor.valid) return false;
  const PermissionRect vp = anchor.viewport_bounds.IsEmpty()
                                ? anchor.page_bounds
                                : anchor.viewport_bounds;
  const int card_w = ComputePermissionCardWidth(vp.w);
  current_card_height_ = ComputeCurrentCardHeight(card_w);
  const auto place = ComputePermissionCardPlacement(
      MakePlacement(anchor, current_card_height_));
  if (!place.placed) return false;
  last_anchor_ = anchor;
  current_card_width_ = place.card_rect.w;
  flipped_above_ = place.flipped_above;
  const PermissionRect wb = ComputePermissionPromptWidgetBounds(place.card_rect);
  const bool visible = widget_->IsVisible();
  const PermissionRect current_actual =
      ToPermissionRect(widget_->GetWindowBoundsInScreen());
  const auto decision = DecidePermissionPromptReposition(
      last_placed_card_rect_, place.card_rect, last_widget_bounds_, wb,
      last_settled_actual_bounds_, current_actual, reset_cooldown, visible);
  if (decision.should_reset_cooldown) {
    gate_.ResetCooldown(NowUs());
  }
  last_placed_card_rect_ = place.card_rect;
  last_widget_bounds_ = wb;
  if (decision.needs_set_bounds) {
    widget_->SetBounds({wb.x, wb.y, wb.w, wb.h});
    if (widget_->IsVisible()) {
      last_settled_actual_bounds_ =
          ToPermissionRect(widget_->GetWindowBoundsInScreen());
    }
  }
#if BUILDFLAG(IS_MAC)
  if (widget_->IsVisible()) SyncMacPointerGate();
#endif
  return SyncSurfaceBounds();
}

#if BUILDFLAG(IS_MAC)
void ZanPromptWidget::SyncMacPointerGate() {
  if (!widget_) return;
  if (widget_->IsClosed() || !widget_->IsVisible()) {
    SetWindowPointerGatePlatform(widget_.get(), nullptr, 0, 0, 0, 0);
    return;
  }
  const std::optional<gfx::Rect> card = GetBoundsInScreen();
  if (!card.has_value() || card->IsEmpty()) {
    SetWindowPointerGatePlatform(widget_.get(), nullptr, 0, 0, 0, 0);
    return;
  }
  SetWindowPointerGatePlatform(widget_.get(), nullptr, card->x(), card->y(),
                               card->width(), card->height());
}
#endif

bool ZanPromptWidget::SyncSurfaceBounds() {
  if (!invar_attached_ || !invar_host_) return false;
  void* nv = (invar_surface_id_ > 0 && owner_ && owner_->is_loaded())
                 ? owner_->native_view()(invar_surface_id_)
                 : nullptr;
  if (!nv) return false;
  if (widget_) widget_->LayoutRootViewIfNecessary();
  SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (widget_ && widget_->IsVisible() && owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    SyncRemoteLayer(owner_, invar_surface_id_, invar_host_, 0);
  }
#endif
  return true;
}

bool ZanPromptWidget::PushSnapshot() {
  if (invar_surface_id_ <= 0 || !owner_ || !owner_->is_loaded()) return false;
  namespace w = permission_prompt_wire;
  base::DictValue root;
  root.Set(w::kPromptId, static_cast<double>(prompt_id_));
  root.Set(w::kOrigin, payload_.origin);
  root.Set(w::kKind, payload_.kind_wire);
  root.Set(w::kTitle, payload_.title);
  base::ListValue items;
  for (const auto& k : payload_.item_keys) items.Append(k);
  root.Set(w::kItems, std::move(items));
  root.Set(w::kAllowLabel, payload_.allow_label_utf8);
  root.Set(w::kAllowOnceEnabled, payload_.buttons.show_allow_once);
  root.Set(w::kAllowOnceLabel, payload_.allow_once_label_utf8);
  root.Set(w::kBlockLabel, payload_.block_label_utf8);
  root.Set(w::kAnchorEdge, flipped_above_ ? "bottom" : "top");
  root.Set(w::kCardWidth, current_card_width_);
  root.Set(w::kDark, IsDarkWidget(parent_widget_));
  root.Set(w::kBackdrop, "material");
  root.Set(w::kReducedMotion, gfx::Animation::PrefersReducedMotion());
  root.Set(w::kCooldownActive,
           gate_.IsCooldownActive(NowUs()) || gate_.pip_occluded());
  root.Set(w::kCameraPreviewEnabled, false);  // Live camera preview lands in PR 6.
  const PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  root.Set(w::kUiLanguage, std::string(ReadUiLanguageFromLocalState(local_state)));
  root.Set(w::kMicLevel,
           media_ ? static_cast<double>(media_->mic_level()) : 0.0);
  if (payload_.has_camera || payload_.has_mic) {
    base::DictValue devices;
    base::ListValue cameras;
    const std::string sel_cam = media_ ? media_->selected_camera_id() : "";
    if (media_ && payload_.has_camera) {
      for (const auto& d : media_->cameras()) {
        base::DictValue entry;
        entry.Set(w::kId, d.id);
        entry.Set(w::kLabel, d.label);
        entry.Set(w::kSelected, d.id == sel_cam);
        cameras.Append(std::move(entry));
      }
    }
    base::ListValue mics;
    const std::string sel_mic = media_ ? media_->selected_mic_id() : "";
    if (media_ && payload_.has_mic) {
      for (const auto& d : media_->mics()) {
        base::DictValue entry;
        entry.Set(w::kId, d.id);
        entry.Set(w::kLabel, d.label);
        entry.Set(w::kSelected, d.id == sel_mic);
        mics.Append(std::move(entry));
      }
    }
    devices.Set(w::kCameras, std::move(cameras));
    devices.Set(w::kMics, std::move(mics));
    devices.Set(w::kSelectedCameraId, sel_cam);
    devices.Set(w::kSelectedMicId, sel_mic);
    devices.Set(w::kMicState,
                std::string(MicMeterStateWireName(
                    media_ ? media_->mic_state() : MicMeterState::kNone)));
    root.Set(w::kDevices, std::move(devices));
  }
  auto encoded = base::WriteJson(root);
  if (!encoded) return false;
  owner_->push_snapshot()(invar_surface_id_, encoded->data(),
                          static_cast<uint32_t>(encoded->size()));
  return true;
}

void ZanPromptWidget::DetachSurfaceAndObservers() {
  // S10 strict teardown: 0) stop capture -> 1) detach surface -> 2) remove observers.
  if (media_) {
    media_->StopCapture();
    media_.reset();
  }
  if (invar_attached_ && invar_host_) {
    void* nv = (invar_surface_id_ > 0 && owner_ && owner_->is_loaded())
                   ? owner_->native_view()(invar_surface_id_)
                   : nullptr;
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
    if (nv) SyncRemoteLayer(owner_, invar_surface_id_, nullptr, 0);
#endif
    DetachInvarNativeViewPlatform(invar_host_, nv);
    invar_attached_ = false;
  }
  if (invar_surface_id_ > 0 && owner_ && owner_->is_loaded()) {
    owner_->detach()(invar_surface_id_);
    invar_surface_id_ = -1;
  }
  owner_ = nullptr;
  pip_occlusion_poll_timer_.Stop();
  outer_widget_pip_occluded_ = false;
  pip_occlusion_.reset();
#if BUILDFLAG(IS_MAC)
  if (widget_) SetWindowPointerGatePlatform(widget_.get(), nullptr, 0, 0, 0, 0);
  remote_fallback_sub_ = {};
  mac_input_observer_.reset();
#elif BUILDFLAG(IS_WIN)
  remote_fallback_sub_ = {};
  if (win_input_handler_ && widget_ && widget_->GetRootView())
    widget_->GetRootView()->RemovePreTargetHandler(win_input_handler_.get());
  win_input_handler_.reset();
#endif
  if (parent_widget_) {
    parent_widget_->RemoveObserver(this);
    parent_widget_ = nullptr;
  }
  ++deactivation_seq_;
  activation_tracker_.Reset(false, false);
  invar_host_ = nullptr;
}

void ZanPromptWidget::TearDownSurfaceAndWidget() {
  DetachSurfaceAndObservers();
  last_placed_card_rect_.reset();
  last_widget_bounds_.reset();
  last_settled_actual_bounds_.reset();
  last_parent_bounds_.reset();
  last_prompt_bounds_.reset();
  if (widget_) {
#if BUILDFLAG(IS_MAC)
    SetWindowPointerGatePlatform(widget_.get(), nullptr, 0, 0, 0, 0);
#endif
    widget_->RemoveObserver(this);
    if (!widget_->IsClosed()) widget_->CloseNow();
    widget_.reset();
  }
}

void ZanPromptWidget::TriggerFallbackToNative() {
  if (fallback_triggered_) return;
  fallback_triggered_ = true;
  shown_ = false;
  on_decision_.Reset();
  FallbackCallback fb = std::move(on_fallback_);
  TearDownSurfaceAndWidget();
  // Run synchronously so owner records fallback guard before RecreateView().
  if (fb) std::move(fb).Run();
}

}  // namespace zan
