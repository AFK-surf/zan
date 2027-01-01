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
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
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
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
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

}  // namespace

#if BUILDFLAG(IS_WIN)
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
  current_card_height_ = (std::max)(80, payload_.initial_card_height);
  on_decision_ = std::move(on_decision);
  on_fallback_ = std::move(on_fallback);
  fallback_triggered_ = false;
  if (!ComputePermissionCardPlacement(MakePlacement(anchor, current_card_height_))
           .placed) {
    return false;
  }

  parent_widget_ = anchor.parent_widget;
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
  activation_protector_.VisibilityChanged(true);
  if (!Reposition(anchor, false) || !PushSnapshot()) {
    TearDownSurfaceAndWidget();
    return false;
  }
  widget_->ShowInactive();  // Never steals focus on initial mount.
  if (!SyncSurfaceBounds()) {
    TearDownSurfaceAndWidget();
    return false;
  }
  shown_ = true;
  return true;
}

bool ZanPromptWidget::UpdateAnchor(const ZanPromptAnchorSnapshot& anchor) {
  return widget_ && anchor.valid && Reposition(anchor, true);
}

void ZanPromptWidget::FocusPrompt() {
  if (!widget_ || widget_->IsClosed()) return;
  widget_->Activate();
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
  return (widget_ && !widget_->IsClosed())
             ? std::optional<gfx::Rect>(widget_->GetWindowBoundsInScreen())
             : std::nullopt;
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

void ZanPromptWidget::OnWidgetBoundsChanged(views::Widget* widget, const gfx::Rect&) {
  if (widget_ && widget_->IsVisible() && (widget == parent_widget_ || widget == widget_.get())) {
    gate_.ResetCooldown(NowUs());
    activation_protector_.VisibilityChanged(true);
  }
}

void ZanPromptWidget::OnWidgetActivationChanged(views::Widget* widget, bool active) {
  if (active && (widget == parent_widget_ || widget == widget_.get())) {
    gate_.ResetCooldown(NowUs());
    activation_protector_.VisibilityChanged(true);
  }
}

void ZanPromptWidget::OnOcclusionStateChanged(bool occluded) {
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
  if (method == permission_prompt_wire::kDeviceListToggledMethod ||
      method == permission_prompt_wire::kPreviewToggledMethod) {
    gate_.ResetCooldown(NowUs());
    activation_protector_.VisibilityChanged(true);
    if (!PushSnapshot() && shown_) TriggerFallbackToNative();
    return;
  }
  if (method != permission_prompt_wire::kActionMethod) return;
  auto dict = base::JSONReader::ReadDict(params_json, base::JSON_PARSE_RFC);
  const std::string* act =
      dict ? dict->FindString(permission_prompt_wire::kAction) : nullptr;
  if (!act) return;
  uint64_t wire_id = 0u;
  if (auto n = dict->FindDouble(permission_prompt_wire::kPromptId); n && *n > 0.0)
    wire_id = static_cast<uint64_t>(*n);
  const auto eval = gate_.EvaluateDecision(wire_id, *act, NowUs());
  if (!eval.accepted || !on_decision_) return;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(std::move(on_decision_), eval.outcome));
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
  const auto place = ComputePermissionCardPlacement(
      MakePlacement(anchor, current_card_height_));
  if (!place.placed) return false;
  last_anchor_ = anchor;
  current_card_width_ = place.card_rect.w;
  flipped_above_ = place.flipped_above;
  if (reset_cooldown) {
    gate_.ResetCooldown(NowUs());
    activation_protector_.VisibilityChanged(true);
  }
  // permission_surface.pion adds 8 DIP shadow room on all 4 sides around card_rect.
  constexpr int kShadowRoomDip = 8;
  widget_->SetBounds({place.card_rect.x - kShadowRoomDip,
                      place.card_rect.y - kShadowRoomDip,
                      place.card_rect.w + 2 * kShadowRoomDip,
                      place.card_rect.h + 2 * kShadowRoomDip});
  return SyncSurfaceBounds();
}

bool ZanPromptWidget::SyncSurfaceBounds() {
  if (!invar_attached_ || !invar_host_) return false;
  void* nv = (invar_surface_id_ > 0 && owner_ && owner_->is_loaded())
                 ? owner_->native_view()(invar_surface_id_)
                 : nullptr;
  if (!nv) return false;
  SyncInvarNativeViewBoundsPlatform(invar_host_, nv);
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  if (widget_ && widget_->IsVisible() && owner_ == ZanInvarLoader::RemoteIfLoaded()) {
    widget_->LayoutRootViewIfNecessary();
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
  auto encoded = base::WriteJson(root);
  if (!encoded) return false;
  owner_->push_snapshot()(invar_surface_id_, encoded->data(),
                          static_cast<uint32_t>(encoded->size()));
  return true;
}

void ZanPromptWidget::DetachSurfaceAndObservers() {
  // S10 strict teardown: 1) detach surface -> 2) remove observers.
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
  pip_occlusion_.reset();
#if BUILDFLAG(IS_MAC)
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
  invar_host_ = nullptr;
}

void ZanPromptWidget::TearDownSurfaceAndWidget() {
  DetachSurfaceAndObservers();
  if (widget_) {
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
