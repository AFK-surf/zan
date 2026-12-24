#include "chrome/browser/ui/zan/zan_invar_texture_view_win.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ref.h"
#include "base/time/time.h"
#include "base/win/scoped_handle.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "components/viz/common/frame_timing_details.h"
#include "components/viz/common/resources/shared_image_format.h"
#include "components/viz/common/resources/transferable_resource.h"
#include "content/public/browser/gpu_data_manager.h"
#include "gpu/command_buffer/client/context_support.h"
#include "gpu/command_buffer/client/shared_image_interface.h"
#include "gpu/command_buffer/common/shared_image_info.h"
#include "gpu/command_buffer/common/shared_image_usage.h"
#include "gpu/config/gpu_info.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/gpu/ganesh/GrTypes.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/base/ime/input_method.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/compositor.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_type.h"
#include "ui/compositor/layer_with_external_texture.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/gfx/color_space.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/gpu_memory_buffer_handle.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {
constexpr int kProbeDipW = 240, kProbeDipH = 160;
constexpr std::array<const char*, 4> kProbePatterns = {
    "black", "white", "premul", "srgb_probe"};
void ReleaseSlotViaLoader(const TextureFrameQuad& q) {
  auto* l = ZanInvarLoader::Get();
  if (l->is_loaded() && l->release_texture_slot())
    l->release_texture_slot()(q.surface_id, q.slot_idx, q.gen, q.frame_serial);
}
LuidSnapshot QueryChromiumHardwareLuid() {
  LuidSnapshot out;
  auto* gpu = content::GpuDataManager::GetInstance();
  if (!gpu || !gpu->HardwareAccelerationEnabled()) return out;
  const gpu::GPUInfo info = gpu->GetGPUInfo();
  out.hardware_enabled = true;
  out.uses_swiftshader = info.UsesSwiftShader();
  out.low = static_cast<uint32_t>(info.active_gpu().luid.LowPart);
  out.high = static_cast<int32_t>(info.active_gpu().luid.HighPart);
  return out;
}
int32_t MapMouseEventButtonToInvar(const ui::MouseEvent& event) {
  return MapChangedButtonFlagsToInvar(event.changed_button_flags(),
                                      ui::EF_LEFT_MOUSE_BUTTON,
                                      ui::EF_RIGHT_MOUSE_BUTTON,
                                      ui::EF_MIDDLE_MOUSE_BUTTON);
}
ui::mojom::CursorType MapInvarCursorToMojom(int32_t kind) {
  switch (NormalizeInvarCursorKind(kind)) {
    case kInvarCursorHand:
      return ui::mojom::CursorType::kHand;
    case kInvarCursorIBeam:
      return ui::mojom::CursorType::kIBeam;
    case kInvarCursorSizeWE:
      return ui::mojom::CursorType::kEastWestResize;
    case kInvarCursorSizeNS:
      return ui::mojom::CursorType::kNorthSouthResize;
    case kInvarCursorSizeAll:
    case kInvarCursorGrabbing:
      return ui::mojom::CursorType::kMove;
    case kInvarCursorCross:
      return ui::mojom::CursorType::kCross;
    case kInvarCursorNotAllowed:
      return ui::mojom::CursorType::kNotAllowed;
    case kInvarCursorSizeNWSE:
      return ui::mojom::CursorType::kNorthWestSouthEastResize;
    case kInvarCursorSizeNESW:
      return ui::mojom::CursorType::kNorthEastSouthWestResize;
    default:
      return ui::mojom::CursorType::kPointer;
  }
}
}  // namespace

ZanInvarTextureViewWin::ZanInvarTextureViewWin(std::string surface_kind)
    : surface_kind_(std::move(surface_kind)) {
  SetCanProcessEventsWithinSubtree(false);
  SetPaintToLayer(ui::LAYER_WITH_EXTERNAL_TEXTURE);
  if (layer()) layer()->SetFillsBoundsOpaquely(false);
}

ZanInvarTextureViewWin::~ZanInvarTextureViewWin() {
  blur_callback_.Reset();
  Detach();
  UnbindContextProvider();
}

bool ZanInvarTextureViewWin::AttachInvarSurfaceWithLuid(uint32_t low,
                                                        int32_t high) {
  auto* loader = ZanInvarLoader::Get();
  if (!loader->is_loaded() || !loader->attach_texture()) return false;
  const double scale = CurrentScaleFactor();
  const TexturePixelSize px = ComputeTextureBackingSizePx(width(), height(), scale);
  ZanInvarTextureVtable vt = {};
  vt.struct_size = sizeof(vt);
  vt.base.struct_size = sizeof(vt.base);
  vt.base.host_flags = ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES;
  vt.base.invoke_json = &ZanInvarTextureViewWin::OnInvokeJsonThunk;
  vt.base.set_drag_rects = &ZanInvarTextureViewWin::OnSetDragRectsThunk;
  vt.base.on_unhandled_key = &ZanInvarTextureViewWin::OnUnhandledKeyThunk;
  vt.on_texture_ready = &ZanInvarTextureViewWin::OnInvarTextureReadyThunk;
  surface_id_ = loader->attach_texture()(
      surface_kind_.data(), static_cast<uint32_t>(surface_kind_.size()), px.w,
      px.h, scale, /*clear_bg=*/1, low, high, &vt, this);
  if (surface_id_ <= 0) return false;
  last_backing_px_ = px;
  last_backing_scale_ = scale;
  visibility_gate_.effective_visible = IsDrawn();
  if (!visibility_gate_.effective_visible && loader->set_texture_visible()) {
    loader->set_texture_visible()(surface_id_, 0);
  }
  if (loader->set_insets() && (top_inset_ != 0 || leading_inset_ != 0)) {
    loader->set_insets()(surface_id_, top_inset_, leading_inset_);
  }
  if (!last_snapshot_.empty() &&
      visibility_gate_.OnSnapshotPushed(/*attached=*/true) &&
      loader->push_snapshot()) {
    loader->push_snapshot()(surface_id_, last_snapshot_.data(),
                            static_cast<uint32_t>(last_snapshot_.size()));
  }
  return true;
}

bool ZanInvarTextureViewWin::AttachIfSupported() {
  if (recovery_.halted) return false;
  if (surface_id_ > 0 || recovery_.needs_rebind) return true;
  auto* loader = ZanInvarLoader::Get();
  if (!loader->EnsureLoaded() ||
      !IsTextureHostEligibleForAttach(interactive_,
                                      loader->HasTextureSurfaceSupport(),
                                      loader->HasTexturePointerInputSupport())) {
    return false;
  }
  struct Ops {
    raw_ptr<ZanInvarTextureViewWin> self;
    void BindContextProvider() { self->BindContextProvider(); }
    void UnbindContextProvider() { self->UnbindContextProvider(); }
    bool IsContextReady() const { return self->IsContextReady(); }
    LuidSnapshot QueryChromiumLuid() const { return QueryChromiumHardwareLuid(); }
    bool AttachWithLuid(uint32_t low, int32_t high) {
      return self->AttachInvarSurfaceWithLuid(low, high);
    }
  } ops{this};
  if (!BindAndVerifyAdapterBeforeAttach(ops)) {
    LOG(WARNING) << "[zan-tex] attach rejected (context/LUID/WARP); legacy";
    return false;
  }
  if (views::Widget* w = GetWidget()) {
    ZanWinVsyncPump::Get()->RegisterSurface(reinterpret_cast<uint64_t>(this), w);
    if (visibility_gate_.effective_visible) {
      ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
      StartFirstFrameTimerIfNeeded();
    }
  }
  return true;
}

void ZanInvarTextureViewWin::PushSnapshot(const std::string& payload) {
  last_snapshot_ = payload;
  auto* l = ZanInvarLoader::Get();
  if (!visibility_gate_.OnSnapshotPushed(surface_id_ > 0) || !l->is_loaded() ||
      !l->push_snapshot()) {
    return;
  }
  l->push_snapshot()(surface_id_, payload.data(), static_cast<uint32_t>(payload.size()));
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}

void ZanInvarTextureViewWin::PushTransientSnapshot(const std::string& payload) {
  if (surface_id_ <= 0) {
    return;
  }
  auto* l = ZanInvarLoader::Get();
  if (!visibility_gate_.effective_visible || !l->is_loaded() ||
      !l->push_snapshot()) {
    pending_transient_snapshot_ = payload;
    return;
  }
  pending_transient_snapshot_.clear();
  l->push_snapshot()(surface_id_, payload.data(),
                     static_cast<uint32_t>(payload.size()));
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
}

void ZanInvarTextureViewWin::SetInsets(int top_inset, int leading_inset) {
  if (top_inset_ == top_inset && leading_inset_ == leading_inset) return;
  top_inset_ = top_inset;
  leading_inset_ = leading_inset;
  auto* l = ZanInvarLoader::Get();
  if (surface_id_ > 0 && l->is_loaded() && l->set_insets()) {
    l->set_insets()(surface_id_, top_inset_, leading_inset_);
  }
}

void ZanInvarTextureViewWin::SetCornerRadii(int top_radius_dip,
                                            int bottom_radius_dip) {
  const int top = std::max(0, top_radius_dip);
  const int bottom = std::max(0, bottom_radius_dip);
  if (top_corner_radius_dip_ == top && bottom_corner_radius_dip_ == bottom) {
    return;
  }
  top_corner_radius_dip_ = top;
  bottom_corner_radius_dip_ = bottom;
  if (layer()) {
    layer()->SetRoundedCornerRadius(
        gfx::RoundedCornersF(top, top, bottom, bottom));
    layer()->SetIsFastRoundedCorner(top > 0 || bottom > 0);
  }
}

void ZanInvarTextureViewWin::SetInteractive(bool interactive) {
  if (interactive_ == interactive) return;
  interactive_ = interactive;
  if (!interactive_) CancelPointerCaptureAndLeave();
  SyncEventProcessingEnabled();
}

void ZanInvarTextureViewWin::SetInvokeJsonCallback(InvokeJsonCallback callback) {
  on_invoke_json_ = std::move(callback);
}

void ZanInvarTextureViewWin::SetDragRectsCallback(DragRectsCallback callback) {
  on_drag_rects_ = std::move(callback);
}

void ZanInvarTextureViewWin::SetUnhandledKeyCallback(
    UnhandledKeyCallback callback) {
  on_unhandled_key_ = std::move(callback);
}

void ZanInvarTextureViewWin::SetHaltedCallback(base::RepeatingClosure callback) {
  on_halted_ = std::move(callback);
}

void ZanInvarTextureViewWin::SetFrameStateCallback(base::RepeatingClosure callback) {
  on_frame_state_changed_ = std::move(callback);
}

void ZanInvarTextureViewWin::NotifyHaltedIfNeeded() {
  if (!recovery_.halted || halted_notified_) return;
  halted_notified_ = true;
  StopFirstFrameTimer();
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
  if (on_halted_) on_halted_.Run();
}

void ZanInvarTextureViewWin::NotifyFrameStateChanged() {
  if (on_frame_state_changed_) on_frame_state_changed_.Run();
}

void ZanInvarTextureViewWin::DetachInvarSurfaceOnly() {
  EndInput();
  pending_transient_snapshot_.clear();
  last_backing_px_ = {0, 0};
  last_backing_scale_ = 0.0;
  if (surface_id_ > 0) {
    const int32_t sid = surface_id_;
    surface_id_ = 0;
    if (auto* l = ZanInvarLoader::Get(); l->is_loaded() && l->detach()) l->detach()(sid);
  }
}

void ZanInvarTextureViewWin::Detach() {
  EndInput();
  CancelPointerCaptureAndLeave();
  ResetPopupPointer();
  StopRecoveryTimer();
  StopFirstFrameTimer();
  ZanWinVsyncPump::Get()->UnregisterSurface(reinterpret_cast<uint64_t>(this));
  ClearLayerTexture();
  ResetRecoveryForDetach(recovery_);
  slots_.Clear();
  DetachInvarSurfaceOnly();
  SyncEventProcessingEnabled();
}

void ZanInvarTextureViewWin::OnBoundsChanged(const gfx::Rect&) {
  SyncTextureSize();
  SyncImeState();
}
void ZanInvarTextureViewWin::OnDeviceScaleFactorChanged(float old_s, float new_s) {
  views::View::OnDeviceScaleFactorChanged(old_s, new_s);
  if (new_s > 0.0f) device_scale_factor_ = new_s;
  SyncTextureSize();
  SyncImeState();
}
void ZanInvarTextureViewWin::SyncTextureSize() {
  auto* l = ZanInvarLoader::Get();
  if (surface_id_ <= 0 || !l->is_loaded() || !l->resize_texture()) return;
  const double s = CurrentScaleFactor();
  const TexturePixelSize px = ComputeTextureBackingSizePx(width(), height(), s);
  if (px == last_backing_px_ && s == last_backing_scale_) return;
  last_backing_px_ = px;
  last_backing_scale_ = s;
  l->resize_texture()(surface_id_, px.w, px.h, s);
  if (visibility_gate_.effective_visible) {
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
}
void ZanInvarTextureViewWin::VisibilityChanged(views::View* starting_from,
                                               bool visible) {
  auto weak = weak_factory_.GetWeakPtr();
  const bool drawn = visible && IsDrawn();
  if (!drawn) {
    SyncEventProcessingEnabled();
    if (!weak)
      return;
  }
  const bool should_flush = visibility_gate_.OnVisibilityChanged(
      drawn, surface_id_ > 0, !last_snapshot_.empty());
  auto* l = ZanInvarLoader::Get();
  if (surface_id_ <= 0 || !l->is_loaded() || !l->set_texture_visible()) return;
  if (!drawn) {
    CancelPointerCaptureAndLeave();
    StopFirstFrameTimer();
    ClearLayerTexture();
    if (!weak)
      return;
    l->set_texture_visible()(surface_id_, 0);
    if (starting_from != this) {
      NotifyFrameStateChanged();
    }
    return;
  }
  l->set_texture_visible()(surface_id_, 1);
  if (!pending_transient_snapshot_.empty() && l->push_snapshot()) {
    std::string transient = std::move(pending_transient_snapshot_);
    pending_transient_snapshot_.clear();
    l->push_snapshot()(surface_id_, transient.data(),
                       static_cast<uint32_t>(transient.size()));
  }
  if (should_flush && l->push_snapshot()) {
    l->push_snapshot()(surface_id_, last_snapshot_.data(),
                       static_cast<uint32_t>(last_snapshot_.size()));
  }
  SyncTextureSize();
  ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  StartFirstFrameTimerIfNeeded();
  SyncEventProcessingEnabled();
  if (!weak)
    return;
  if (starting_from != this && !recovery_.has_active_layer_resource) {
    NotifyFrameStateChanged();
  }
}
void ZanInvarTextureViewWin::RemovedFromWidget() {
  Detach();
  UnbindContextProvider();
  views::View::RemovedFromWidget();
}
bool ZanInvarTextureViewWin::IsAcceptingPointerInput() const {
  auto* l = ZanInvarLoader::Get();
  return interactive_ && surface_id_ > 0 && recovery_.has_active_layer_resource &&
         !recovery_.needs_rebind && !recovery_.halted && l->is_loaded() &&
         l->HasTexturePointerInputSupport();
}
bool ZanInvarTextureViewWin::IsAcceptingKeyboardInput() const {
  return ShouldTextureViewAcceptKeyboardFocus(
      IsAcceptingPointerInput(), IsDrawn(),
      ZanInvarLoader::Get()->HasTextureTextInputSupport());
}
void ZanInvarTextureViewWin::SyncEventProcessingEnabled() {
  auto weak = weak_factory_.GetWeakPtr();
  const bool keyboard = IsAcceptingKeyboardInput();
  if (!keyboard)
    EndInput();
  if (!weak)
    return;
  SetCanProcessEventsWithinSubtree(IsAcceptingPointerInput());
  SetFocusBehavior(keyboard ? FocusBehavior::ALWAYS : FocusBehavior::NEVER);
  if (weak && keyboard)
    BeginInput();
}
void ZanInvarTextureViewWin::SetBlurCallback(base::RepeatingClosure callback) {
  blur_callback_ = std::move(callback);
}

base::WeakPtr<ui::TextInputClient> ZanInvarTextureViewWin::AsWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

void ZanInvarTextureViewWin::OnFocus() {
  views::View::OnFocus();
  BeginInput();
}

void ZanInvarTextureViewWin::BeginInput() {
  // Views can retain focus while an ancestor hides or the GPU rebinds.
  if (ime_.focused || !ime_.Begin(IsAcceptingKeyboardInput(), HasFocus()))
    return;
  auto weak = weak_factory_.GetWeakPtr();
  ZanInvarLoader::Get()->inject_focus()(surface_id_, 1);
  if (!weak || !ime_.focused)
    return;
  RenewInputVsyncBurst();
  if (auto* input = GetInputMethod())
    input->SetFocusedTextInputClient(this);
  if (weak)
    SyncImeState();
}

void ZanInvarTextureViewWin::EndInput() {
  if (!ime_.focused)
    return;
  auto weak = weak_factory_.GetWeakPtr();
  const int32_t sid = surface_id_;
  ++input_generation_;
  ime_.Detach(GetInputMethod(), this);
  if (!weak || surface_id_ != sid || ime_.focused)
    return;
  RenewInputVsyncBurst();
  ZanInvarLoader::Get()->inject_focus()(surface_id_, 0);
}

void ZanInvarTextureViewWin::OnBlur() {
  const bool notify = ime_.focused;
  auto weak = weak_factory_.GetWeakPtr();
  EndInput();
  if (!weak)
    return;
  views::View::OnBlur();
  if (notify && blur_callback_) {
    auto cb = blur_callback_;
    cb.Run();
  }
}

void ZanInvarTextureViewWin::CancelMarkedText() {
  // Both callers have cleared the local mark before either side can reenter.
  auto weak = weak_factory_.GetWeakPtr();
  const auto sid = surface_id_;
  if (is_attached())
    SendText(1, {});
  if (!weak || !ime_.focused || surface_id_ != sid || HasCompositionText())
    return;
  if (auto* input = GetInputMethod();
      input && input->GetTextInputClient() == this)
    input->CancelComposition(this);
}

void ZanInvarTextureViewWin::SyncImeState() {
  if (!ime_.focused)
    return;
  auto* loader = ZanInvarLoader::Get();
  int32_t active = 0;
  double x = 0, y = 0, w = 0, h = 0;
  if (!loader->get_ime_state()(surface_id_, &active, &x, &y, &w, &h))
    active = 0;
  const int32_t ime_action =
      active && loader->get_ime_action()
          ? loader->get_ime_action()(surface_id_)
          : kInvarImeActionNone;
  gfx::Point origin;
  if (active)
    views::View::ConvertPointToScreen(this, &origin);
  const auto changes = ime_.Update(
      active != 0, TextureScreenCaret(origin.x(), origin.y(), x, y, w, h),
      ime_action);
  if (changes.canceled_composition) {
    const auto want_kind = ime_.InputKind();
    auto weak = weak_factory_.GetWeakPtr();
    CancelMarkedText();
    if (!weak || !ime_.focused || ime_.InputKind() != want_kind)
      return;
  }
  if (!changes.type && !changes.bounds)
    return;
  if (changes.type)
    ++input_generation_;
  auto* input = GetInputMethod();
  if (!input || input->GetTextInputClient() != this)
    return;
  auto weak = weak_factory_.GetWeakPtr();
  if (changes.type)
    input->OnTextInputTypeChanged(this);
  if (weak && changes.bounds && ime_.focused && GetInputMethod() == input &&
      input->GetTextInputClient() == this)
    input->OnCaretBoundsChanged(this);
}

ui::TextInputType ZanInvarTextureViewWin::GetTextInputType() const {
  switch (ime_.InputKind()) {
    case TextureTextInputKind::kNone:
      return ui::TEXT_INPUT_TYPE_NONE;
    case TextureTextInputKind::kSearch:
      return ui::TEXT_INPUT_TYPE_SEARCH;
    case TextureTextInputKind::kUrl:
      return ui::TEXT_INPUT_TYPE_URL;
    case TextureTextInputKind::kNumber:
    case TextureTextInputKind::kDecimal:
      return ui::TEXT_INPUT_TYPE_NUMBER;
    case TextureTextInputKind::kPassword:
      return ui::TEXT_INPUT_TYPE_PASSWORD;
    case TextureTextInputKind::kEmail:
      return ui::TEXT_INPUT_TYPE_EMAIL;
    case TextureTextInputKind::kText:
    default:
      return ui::TEXT_INPUT_TYPE_TEXT;
  }
}

ui::TextInputMode ZanInvarTextureViewWin::GetTextInputMode() const {
  switch (ime_.InputKind()) {
    case TextureTextInputKind::kSearch:
      return ui::TEXT_INPUT_MODE_SEARCH;
    case TextureTextInputKind::kUrl:
      return ui::TEXT_INPUT_MODE_URL;
    case TextureTextInputKind::kNumber:
      return ui::TEXT_INPUT_MODE_NUMERIC;
    case TextureTextInputKind::kDecimal:
      return ui::TEXT_INPUT_MODE_DECIMAL;
    case TextureTextInputKind::kEmail:
      return ui::TEXT_INPUT_MODE_EMAIL;
    default:
      return ui::TEXT_INPUT_MODE_DEFAULT;
  }
}

gfx::Rect ZanInvarTextureViewWin::GetCaretBounds() const {
  const auto& r = ime_.caret;
  return gfx::Rect(r.x, r.y, r.w, r.h);
}

bool ZanInvarTextureViewWin::GetCompositionCharacterBounds(
    size_t index,
    gfx::Rect* rect) const {
  // TSF GetTextExt (including Pinyin's zero-length query) needs an anchor
  // during preedit. Invar exposes one caret, not individual glyph advances.
  if (!ime_.HasCompositionAnchor(index))
    return false;
  *rect = GetCaretBounds();
  rect->set_width(0);
  return true;
}

void ZanInvarTextureViewWin::GetActiveTextInputControlLayoutBounds(
    std::optional<gfx::Rect>* control,
    std::optional<gfx::Rect>* selection) {
  control->reset();
  selection->reset();
  if (ime_.active) {
    *control = GetBoundsInScreen();
    *selection = GetCaretBounds();
  }
}

bool ZanInvarTextureViewWin::GetTextRange(gfx::Range* range) const {
  if (!ime_.active)
    return false;
  *range = gfx::Range(0, ime_.marked.size());
  return true;
}

bool ZanInvarTextureViewWin::GetCompositionTextRange(gfx::Range* range) const {
  return HasCompositionText() && GetTextRange(range);
}

bool ZanInvarTextureViewWin::GetEditableSelectionRange(
    gfx::Range* range) const {
  if (!ime_.active)
    return false;
  *range = HasCompositionText() ? composition_selection_ : gfx::Range(0);
  return true;
}

bool ZanInvarTextureViewWin::GetTextFromRange(const gfx::Range& range,
                                              std::u16string* text) const {
  gfx::Range available;
  if (!GetTextRange(&available) || !range.IsBoundedBy(available))
    return false;
  *text = ime_.marked.substr(range.GetMin(), range.length());
  return true;
}

void ZanInvarTextureViewWin::SendText(int kind,
                                      const std::u16string& text,
                                      int start,
                                      int length) {
  if (!ime_.focused || text.size() > INT32_MAX)
    return;
  auto weak = weak_factory_.GetWeakPtr();
  ZanInvarLoader::Get()->inject_text()(
      surface_id_, kind, reinterpret_cast<const uint16_t*>(text.data()),
      static_cast<int32_t>(text.size()), start, length);
  if (!weak)
    return;
  RenewInputVsyncBurst();
  SyncImeState();
}

void ZanInvarTextureViewWin::SetCompositionText(const ui::CompositionText& c) {
  if (!ime_.AllowsImeComposition() || c.text.size() > INT32_MAX)
    return;
  const auto sel = ime_.Mark(c.text, c.selection.start(), c.selection.end());
  composition_selection_ = gfx::Range(sel.start, sel.start + sel.length);
  SendText(1, c.text, sel.start, sel.length);
}

size_t ZanInvarTextureViewWin::ConfirmCompositionText(bool) {
  auto text = ime_.TakeComposition();
  if (!text.empty())
    SendText(0, text);
  return text.size();
}

void ZanInvarTextureViewWin::ClearCompositionText() {
  // Invar's Win32 ime_compose(NULL, 0, 0) clears the mark without a commit.
  if (!ime_.TakeComposition().empty())
    SendText(1, {});
}

void ZanInvarTextureViewWin::InsertText(const std::u16string& text,
                                        InsertTextCursorBehavior) {
  if (!ime_.active)
    return;
  if (text.empty()) {
    ClearCompositionText();
    return;
  }
  ime_.TakeComposition();
  SendText(0, text);
}

void ZanInvarTextureViewWin::InsertChar(const ui::KeyEvent& event) {
  if (!ShouldInsertTextureChar(event.IsAltDown(), event.IsControlDown(),
                               event.IsCommandDown(), event.IsAltGrDown()))
    return;
  auto text = ime_.Character(event.GetCharacter());
  if (!text.empty())
    InsertText(text, InsertTextCursorBehavior::kMoveCursorAfterText);
}

void ZanInvarTextureViewWin::PasteText(uint64_t generation,
                                       std::u16string text) {
  if (generation != input_generation_ || !ime_.focused || text.empty())
    return;
  SendText(8, NormalizeTexturePaste(std::move(text)));
}

namespace {
int EventMods(const ui::KeyEvent& event) {
  return TextureKeyMods(event.IsShiftDown(), event.IsControlDown(),
                        event.IsAltDown(), event.IsCommandDown());
}
}  // namespace

TextureKey ZanInvarTextureViewWin::KeyForEvent(
    const ui::KeyEvent& event) const {
  const auto vk = static_cast<unsigned>(event.key_code());
  if (vk >= ime_.held.size() || event.is_char())
    return {TextureKeyRoute::kIgnore};
  return RouteTextureKey(vk, EventMods(event), ime_.active,
                         HasCompositionText(), event.IsAltGrDown(),
                         ::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7fff);
}

bool ZanInvarTextureViewWin::SkipDefaultKeyEventProcessing(
    const ui::KeyEvent& event) {
  return ime_.focused &&
         (event.IsUnicodeKeyCode() ||
          KeyForEvent(event).SkipDefault(ime_.active, HasCompositionText(),
                                         event.IsAltGrDown()));
}

void ZanInvarTextureViewWin::OnKeyEvent(ui::KeyEvent* event) {
  if (!ime_.focused || event->is_char() || event->IsUnicodeKeyCode())
    return;
  const auto vk = static_cast<unsigned>(event->key_code());
  if (vk == 0u || vk > 0xFEu)
    return;
  const bool up = event->type() == ui::EventType::kKeyReleased;
  const auto key = KeyForEvent(*event);
  using R = TextureKeyRoute;
  if (auto inject_vk = ZanInvarLoader::Get()->inject_vk()) {
    bool has_native_key = false;
    uint32_t native_lparam = 0u;
    if (event->HasNativeEvent()) {
      const auto& msg = event->native_event();
      if (msg.message == WM_KEYDOWN || msg.message == WM_KEYUP ||
          msg.message == WM_SYSKEYDOWN || msg.message == WM_SYSKEYUP) {
        has_native_key = true;
        native_lparam = static_cast<uint32_t>(msg.lParam);
      }
    }
    const uint32_t scan_code =
        has_native_key ? 0u : ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    const uint32_t lparam = TextureEmbedVkLparam(
        has_native_key, native_lparam, scan_code, event->IsAltDown(),
        event->IsControlDown(), event->IsAltGrDown(), event->is_repeat(), up);
    auto weak = weak_factory_.GetWeakPtr();
    const int32_t sid = surface_id_;
    struct VkOps {
      zan_invar_inject_vk_fn fn;
      int32_t sid;
      base::WeakPtr<ZanInvarTextureViewWin> weak;
      int32_t InjectVk(uint32_t key_vk, uint32_t lp, int32_t is_up_flag) {
        return fn(sid, key_vk, lp, is_up_flag);
      }
      bool IsAlive() const { return static_cast<bool>(weak); }
    } ops{inject_vk, sid, weak};
    const auto res = DispatchTextureVkKey(ime_, vk, lparam, up, key.route, ops);
    if (res.set_handled)
      event->SetHandled();
    if (!res.alive || !res.forwarded)
      return;
    RenewInputVsyncBurst();
    SyncImeState();
    return;
  }
  int code = key.code;
  if (up && key.route != R::kModifier) {
    // Release the original code even if Ctrl or the editor lost focus first.
    code = std::exchange(ime_.held[vk], 0);
    if (!code)
      return;
  } else if (key.route == R::kBrowser || key.route == R::kIgnore ||
             key.route == R::kCharacter) {
    // InputMethodWinBase dispatches WM_CHAR after post-IME key dispatch.
    if (key.route == R::kCharacter && HasCompositionText())
      event->SetHandled();
    return;
  } else if (key.route == R::kPaste) {
    event->SetHandled();
    if (!::IsClipboardFormatAvailable(CF_HDROP) &&
        !::IsClipboardFormatAvailable(::RegisterClipboardFormatW(L"PNG")) &&
        !::IsClipboardFormatAvailable(CF_DIB) &&
        !::IsClipboardFormatAvailable(CF_DIBV5) &&
        !::IsClipboardFormatAvailable(CF_BITMAP)) {
      auto* clipboard = ui::Clipboard::GetForCurrentThread();
      if (!clipboard)
        return;
      clipboard->ReadText(
          ui::ClipboardBuffer::kCopyPaste, std::nullopt,
          base::BindOnce(&ZanInvarTextureViewWin::PasteText,
                         weak_factory_.GetWeakPtr(), input_generation_));
      return;
    }
    code = 1000 + 'v';
  }
  if (!up)
    ime_.held[vk] = code;
  event->SetHandled();
  auto weak = weak_factory_.GetWeakPtr();
  // Modifier changes use code 0 on both edges, never an outside key-up.
  ZanInvarLoader::Get()->inject_key()(
      surface_id_, code,
      up ? EventMods(*event) : key.InjectionMods(EventMods(*event)),
      up && code != 0);
  if (!weak)
    return;
  RenewInputVsyncBurst();
  SyncImeState();
}

void ZanInvarTextureViewWin::RenewInputVsyncBurst() {
  const int64_t now_ms =
      (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds();
  if (ShouldKickInputVsyncPump(last_input_vsync_kick_ms_, now_ms)) {
    last_input_vsync_kick_ms_ = now_ms;
    ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(this));
  }
}
void ZanInvarTextureViewWin::InjectPointerEvent(const InvarPointerEvent& ev) {
  auto* l = ZanInvarLoader::Get();
  if (surface_id_ <= 0 || !l->is_loaded() || !l->inject_pointer()) return;
  auto weak = weak_factory_.GetWeakPtr();
  l->inject_pointer()(surface_id_, ev.kind, ev.x, ev.y, ev.button);
  if (!weak)
    return;
  RenewInputVsyncBurst();
  if (ev.kind == 0 || ev.kind == 2)
    SyncImeState();
}
void ZanInvarTextureViewWin::CancelPointerCaptureAndLeave() {
  pointer_focus_.pressed.reset();
  pointer_state_.CancelAllAndLeave([this](const InvarPointerEvent& ev) {
    auto* l = ZanInvarLoader::Get();
    if (surface_id_ > 0 && l->is_loaded() && l->inject_pointer()) {
      l->inject_pointer()(surface_id_, ev.kind, ev.x, ev.y, ev.button);
    }
  });
}
bool ZanInvarTextureViewWin::OnMousePressed(const ui::MouseEvent& event) {
  if (!IsAcceptingPointerInput()) return false;
  const int32_t btn = MapMouseEventButtonToInvar(event);
  InvarPointerEvent ev;
  if (!pointer_state_.OnDown(btn, event.x(), event.y(), &ev)) return false;
  auto weak = weak_factory_.GetWeakPtr();
  pointer_focus_.Begin(HasFocus());
  ++input_generation_;
  if (IsFocusable())
    RequestFocus();
  if (weak)
    BeginInput();
  if (weak && HasCompositionText()) {
    ime_.TakeComposition();
    CancelMarkedText();
  }
  if (weak && IsAcceptingPointerInput())
    InjectPointerEvent(ev);
  return true;
}
bool ZanInvarTextureViewWin::OnMouseDragged(const ui::MouseEvent& event) {
  if (!IsAcceptingPointerInput()) return false;
  InjectPointerEvent(pointer_state_.OnMove(event.x(), event.y()));
  return true;
}
void ZanInvarTextureViewWin::OnMouseReleased(const ui::MouseEvent& event) {
  if (surface_id_ <= 0) return;
  const int32_t btn = MapMouseEventButtonToInvar(event);
  InvarPointerEvent ev;
  if (pointer_state_.OnUp(btn, event.x(), event.y(), &ev)) {
    InjectPointerEvent(ev);
  }
  pointer_focus_.pressed.reset();
}
void ZanInvarTextureViewWin::OnMouseMoved(const ui::MouseEvent& event) {
  if (!IsAcceptingPointerInput()) return;
  InjectPointerEvent(pointer_state_.OnMove(event.x(), event.y()));
}
void ZanInvarTextureViewWin::OnMouseExited(const ui::MouseEvent&) {
  InvarPointerEvent ev;
  if (pointer_state_.OnExited(&ev)) {
    InjectPointerEvent(ev);
  }
}
void ZanInvarTextureViewWin::OnMouseCaptureLost() {
  CancelPointerCaptureAndLeave();
}
bool ZanInvarTextureViewWin::OnMouseWheel(const ui::MouseWheelEvent& event) {
  if (!IsAcceptingPointerInput()) return false;
  auto* l = ZanInvarLoader::Get();
  if (!l->is_loaded() || !l->inject_wheel()) return false;
  UINT scroll_lines = 3;
  ::SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &scroll_lines, 0);
  const InvarWheelParams w = TranslateWheelEventToInvar(
      event.x_offset(), event.y_offset(), event.IsShiftDown(),
      event.IsControlDown(), event.IsAltDown(),
      static_cast<uint32_t>(scroll_lines));
  l->inject_wheel()(surface_id_, event.x(), event.y(), w.dx, w.dy, w.mods);
  RenewInputVsyncBurst();
  return true;
}
ui::Cursor ZanInvarTextureViewWin::GetCursor(const ui::MouseEvent&) {
  auto* l = ZanInvarLoader::Get();
  if (!IsAcceptingPointerInput() || !l->is_loaded() || !l->get_cursor()) {
    return ui::Cursor();
  }
  return ui::Cursor(MapInvarCursorToMojom(l->get_cursor()(surface_id_)));
}
// static
void ZanInvarTextureViewWin::OnInvokeJsonThunk(void* host_ctx,
                                               uint64_t req_id,
                                               const char* method,
                                               uint32_t method_len,
                                               const char* params_json,
                                               uint32_t params_len) {
  auto* self = static_cast<ZanInvarTextureViewWin*>(host_ctx);
  if (!self || !method || self->surface_id_ <= 0 || !self->on_invoke_json_) {
    return;
  }
  std::string m(method, method_len);
  std::string p = (params_json && params_len > 0)
                      ? std::string(params_json, params_len)
                      : std::string("{}");
  self->on_invoke_json_.Run(req_id, self->surface_id_, m, p);
}
// static
void ZanInvarTextureViewWin::OnSetDragRectsThunk(void* host_ctx,
                                                 const ZanInvarRect* rects,
                                                 uint32_t count) {
  auto* self = static_cast<ZanInvarTextureViewWin*>(host_ctx);
  if (!self || !self->on_drag_rects_) return;
  self->on_drag_rects_.Run(rects, count);
}
// static
int32_t ZanInvarTextureViewWin::OnUnhandledKeyThunk(void* host_ctx,
                                                    uint32_t key_code,
                                                    uint32_t mods) {
  auto* self = static_cast<ZanInvarTextureViewWin*>(host_ctx);
  if (!self || !self->on_unhandled_key_) return 0;
  return self->on_unhandled_key_.Run(key_code, mods) ? 1 : 0;
}
bool ZanInvarTextureViewWin::IsContextReady() const {
  return context_provider_ && !context_provider_->IsLost() &&
         context_provider_->SharedImageInterface() != nullptr;
}
void ZanInvarTextureViewWin::BindContextProvider() {
  if (context_provider_) return;
  auto* gpu = content::GpuDataManager::GetInstance();
  if (gpu && !gpu->HardwareAccelerationEnabled()) return;
  views::Widget* w = GetWidget();
  ui::Compositor* c = w ? w->GetCompositor() : nullptr;
  if (c && c->context_factory()) {
    context_provider_ = c->context_factory()->SharedMainThreadRasterContextProvider();
    if (context_provider_) {
      context_provider_->AddObserver(this);
      observing_context_ = true;
    }
  }
}
void ZanInvarTextureViewWin::UnbindContextProvider() {
  if (context_provider_ && observing_context_) context_provider_->RemoveObserver(this);
  observing_context_ = false;
  context_provider_.reset();
}
void ZanInvarTextureViewWin::ClearLayerTexture() {
  InvalidatePendingPresentations(recovery_);
  if (layer() && layer()->type() == ui::LAYER_WITH_EXTERNAL_TEXTURE)
    layer()->AsWithExternalTexture()->ClearTexture();
  SyncEventProcessingEnabled();
}
void ZanInvarTextureViewWin::UnbindLostProvider() {
  CancelPointerCaptureAndLeave();
  StopFirstFrameTimer();
  UnbindContextProvider();
  ClearLayerTexture();
  // Retire the dead Invar surface so recovery allocates a fresh 3-slot ring.
  DetachInvarSurfaceOnly();
}
void ZanInvarTextureViewWin::StartRecoveryTimer(int delay_ms) {
  recovery_timer_.Start(FROM_HERE, base::Milliseconds(delay_ms), this,
                        &ZanInvarTextureViewWin::AttemptRecovery);
}
void ZanInvarTextureViewWin::StopRecoveryTimer() { recovery_timer_.Stop(); }
void ZanInvarTextureViewWin::StartFirstFrameTimerIfNeeded() {
  if (surface_id_ <= 0 || recovery_.has_active_layer_resource ||
      recovery_.halted || recovery_.needs_rebind ||
      !visibility_gate_.effective_visible || first_frame_timer_.IsRunning()) {
    return;
  }
  first_frame_timer_.Start(FROM_HERE, base::Milliseconds(kFirstFrameTimeoutMs),
                           this, &ZanInvarTextureViewWin::OnFirstFrameTimeout);
}
void ZanInvarTextureViewWin::StopFirstFrameTimer() { first_frame_timer_.Stop(); }
void ZanInvarTextureViewWin::OnFirstFrameTimeout() {
  struct HaltOps {
    raw_ptr<ZanInvarTextureViewWin> v;
    void StopRecoveryTimer() { v->StopRecoveryTimer(); }
    void UnbindLostProvider() { v->UnbindLostProvider(); }
  } h_ops{this};
  if (HandleFirstFrameTimeout(slots_, recovery_, h_ops)) {
    NotifyHaltedIfNeeded();
  }
}
void ZanInvarTextureViewWin::OnContextLost() {
  struct Ops {
    raw_ptr<ZanInvarTextureViewWin> v;
    void UnbindLostProvider() { v->UnbindLostProvider(); }
    void StopRecoveryTimer() { v->StopRecoveryTimer(); }
    void StartRecoveryTimer(int ms) { v->StartRecoveryTimer(ms); }
  } ops{this};
  HandleContextLostForEpoch(slots_, recovery_, recovery_.context_epoch, ops);
  NotifyHaltedIfNeeded();
  NotifyFrameStateChanged();
}
void ZanInvarTextureViewWin::AttemptRecovery() {
  struct Ops {
    raw_ptr<ZanInvarTextureViewWin> v;
    void UnbindLostProvider() { v->UnbindLostProvider(); }
    void StopRecoveryTimer() { v->StopRecoveryTimer(); }
    void StartRecoveryTimer(int ms) { v->StartRecoveryTimer(ms); }
    void BindContextProvider() { v->BindContextProvider(); }
    void UnbindContextProvider() { v->UnbindContextProvider(); }
    bool IsContextReady() const { return v->IsContextReady(); }
    LuidSnapshot QueryChromiumLuid() const { return QueryChromiumHardwareLuid(); }
    bool AttachWithLuid(uint32_t low, int32_t high) { return v->AttachInvarSurfaceWithLuid(low, high); }
    void RequestInvarRedraw() {
      // AttachInvarSurfaceWithLuid already pushed `last_snapshot_` once when
      // drawn (or marked it dirty when hidden); only kick VSync here.
      if (v->visibility_gate_.effective_visible) {
        ZanWinVsyncPump::Get()->Kick(reinterpret_cast<uint64_t>(v.get()));
        v->StartFirstFrameTimerIfNeeded();
      }
    }
  } ops{this};
  const bool recovered = AttemptBoundedRecovery(slots_, recovery_, ops);
  NotifyHaltedIfNeeded();
  if (recovered) {
    NotifyFrameStateChanged();
  }
}
double ZanInvarTextureViewWin::CurrentScaleFactor() const {
  if (device_scale_factor_ > 0.0f) return device_scale_factor_;
  const views::Widget* w = GetWidget();
  const ui::Compositor* c = w ? w->GetCompositor() : nullptr;
  return (c && c->device_scale_factor() > 0.0f) ? c->device_scale_factor() : 1.0;
}

// static
void ZanInvarTextureViewWin::OnInvarTextureReadyThunk(
    void* host_ctx, int32_t sid, int32_t slot, void* nt_handle, uint64_t gen,
    int32_t pw, int32_t ph, uint64_t serial) {
  auto* self = static_cast<ZanInvarTextureViewWin*>(host_ctx);
  if (!self || self->surface_id_ != sid || self->recovery_.halted ||
      self->recovery_.needs_rebind) {
    ReleaseSlotViaLoader({sid, slot, gen, serial});
    return;
  }
  const base::TimeTicks ready_ts = base::TimeTicks::Now();
  const uint64_t submitted_epoch = self->recovery_.context_epoch;
  struct Ops {
    raw_ptr<ZanInvarTextureViewWin> self;
    uint64_t epoch;
    bool IsContextReady() const { return self->IsContextReady(); }
    void ReleaseInvarSlot(const TextureFrameQuad& q) { ReleaseSlotViaLoader(q); }
    scoped_refptr<gpu::ClientSharedImage> ImportSharedTexture(
        uintptr_t h, int32_t w, int32_t ht) {
      HANDLE dup = nullptr;
      if (!::DuplicateHandle(::GetCurrentProcess(), reinterpret_cast<HANDLE>(h),
                             ::GetCurrentProcess(), &dup, 0, FALSE,
                             DUPLICATE_SAME_ACCESS) || !dup) return nullptr;
      gfx::GpuMemoryBufferHandle gmb(gfx::DXGIHandle{base::win::ScopedHandle(dup)});
      gpu::SharedImageInfo info(viz::SinglePlaneFormat::kBGRA_8888, gfx::Size(w, ht),
                                gfx::ColorSpace::CreateSRGB(), kTopLeft_GrSurfaceOrigin,
                                kPremul_SkAlphaType, gpu::SHARED_IMAGE_USAGE_DISPLAY_READ,
                                "ZanInvarSharedTexture");
      return self->context_provider_->SharedImageInterface()->CreateSharedImage(
          info, std::move(gmb));
    }
    void SubmitAndSchedulePaint(const scoped_refptr<gpu::ClientSharedImage>& si,
                                const TextureFrameQuad& q, int32_t dw, int32_t dh) {
      if (!self->layer() || self->layer()->type() != ui::LAYER_WITH_EXTERNAL_TEXTURE) {
        ReleaseSlotViaLoader(q);
        return;
      }
      auto* sii = self->context_provider_->SharedImageInterface();
      sii->UpdateSharedImage(gpu::SyncToken(), si->mailbox());
      auto res = viz::TransferableResource::Make(
          si, viz::TransferableResource::ResourceSource::kUI, sii->GenVerifiedSyncToken());
      res.synchronization_type =
          viz::TransferableResource::SynchronizationType::kGpuCommandsCompleted;
      self->layer()->AsWithExternalTexture()->SetTransferableResource(
          res,
          base::BindOnce(
              [](scoped_refptr<gpu::ClientSharedImage> held,
                 scoped_refptr<viz::RasterContextProvider> prov,
                 base::WeakPtr<ZanInvarTextureViewWin> weak_self,
                 uint64_t frame_epoch, TextureFrameQuad quad,
                 const gpu::SyncToken& tok, bool is_lost) {
                if (tok.HasData()) {
                  held->EndDisplayCompositorAccess(tok);
                  held->UpdateDestructionSyncToken(tok);
                }
                using WinSlotLease = SlotLease<scoped_refptr<gpu::ClientSharedImage>,
                                               void (*)(const TextureFrameQuad&)>;
                struct DeferOps {
                  raw_ptr<ZanInvarTextureViewWin> v;
                  raw_ptr<viz::RasterContextProvider> p;
                  raw_ref<const gpu::SyncToken> t;
                  void OnRetiredAfterLost() {}
                  void UnbindLostProvider() { if (v) v->UnbindLostProvider(); }
                  void StopRecoveryTimer() { if (v) v->StopRecoveryTimer(); }
                  void StartRecoveryTimer(int ms) { if (v) v->StartRecoveryTimer(ms); }
                  bool CanSignalSyncToken() const { return p && !p->IsLost() && p->ContextSupport(); }
                  void SignalSyncToken(WinSlotLease lease) {
                    p->ContextSupport()->SignalSyncToken(*t, base::BindOnce([](WinSlotLease) {}, std::move(lease)));
                  }
                } d_ops{weak_self.get(), prov.get(), raw_ref<const gpu::SyncToken>(tok)};
                CompleteOrDeferTextureRelease(
                    weak_self ? &weak_self->slots_ : nullptr, std::move(held),
                    quad, tok.HasData(), is_lost, &ReleaseSlotViaLoader, d_ops,
                    weak_self ? &weak_self->recovery_ : nullptr, frame_epoch);
                if (weak_self) {
                  weak_self->NotifyHaltedIfNeeded();
                  if (!weak_self->recovery_.has_active_layer_resource) {
                    weak_self->NotifyFrameStateChanged();
                  }
                }
              },
              si, self->context_provider_, self->weak_factory_.GetWeakPtr(), epoch, q),
          gfx::Size(dw, dh));
      self->recovery_.has_active_layer_resource = true;
      // SchedulePaint ONLY when Invar delivers a new frame (0 idle redraws).
      self->layer()->SchedulePaint(gfx::Rect(0, 0, dw, dh));
    }
  } ops{self, submitted_epoch};
  const bool had_active_frame = self->recovery_.has_active_layer_resource;
  const bool ok = HandleTextureFrameReady(
      self->slots_,
      TextureFrameDesc{sid, slot, reinterpret_cast<uintptr_t>(nt_handle), gen, pw, ph,
                       serial, std::max(1, self->width()), std::max(1, self->height())},
      ops);
  if (!ok) {
    struct HaltOps {
      raw_ptr<ZanInvarTextureViewWin> v;
      void StopRecoveryTimer() { v->StopRecoveryTimer(); }
      void UnbindLostProvider() { v->UnbindLostProvider(); }
    } h_ops{self};
    if (HandleFirstFrameImportFailure(self->slots_, self->recovery_, h_ops)) {
      self->NotifyHaltedIfNeeded();
    }
    return;
  }
  self->StopFirstFrameTimer();
  auto weak_view = self->weak_factory_.GetWeakPtr();
  self->SyncImeState();
  if (!weak_view || self->surface_id_ != sid)
    return;
  if (!had_active_frame && self->recovery_.has_active_layer_resource) {
    self->SyncEventProcessingEnabled();
    if (!weak_view || self->surface_id_ != sid)
      return;
    self->NotifyFrameStateChanged();
    if (!weak_view || self->surface_id_ != sid)
      return;
  }
  if (ok) {
    const uint64_t pres_gen = self->recovery_.presentation_gen;
    if (views::Widget* w = self->GetWidget(); w && w->GetCompositor()) {
      w->GetCompositor()->RequestSuccessfulPresentationTimeForNextFrame(base::BindOnce(
          [](base::WeakPtr<ZanInvarTextureViewWin> weak_self, uint64_t ep,
             uint64_t pg, bool log_probe, uint64_t s, base::TimeTicks t,
             const viz::FrameTimingDetails& d) {
            if (weak_self) MarkPresentedForEpoch(weak_self->recovery_, ep, pg);
            if (log_probe) {
              LOG(INFO) << "[zan-tex-probe] next_present serial=" << s
                        << " next_present_after_ready_us="
                        << (d.presentation_feedback.timestamp - t).InMicroseconds();
            }
          },
          self->weak_factory_.GetWeakPtr(), submitted_epoch, pres_gen,
          self->surface_kind_ == "tex_probe", serial, ready_ts));
    }
  }
}

BEGIN_METADATA(ZanInvarTextureViewWin)
END_METADATA

ZanWinTextureProbeHost::ZanWinTextureProbeHost(views::Widget* parent) {
  if (!parent || !IsWinTextureProbeEnabled()) return;
  views::Widget::InitParams p(views::Widget::InitParams::CLIENT_OWNS_WIDGET,
                              views::Widget::InitParams::TYPE_POPUP);
  p.activatable = views::Widget::InitParams::Activatable::kNo;
  p.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  p.accept_events = false;
  p.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  p.parent = parent->GetNativeView();
  const gfx::Rect wb = parent->GetWindowBoundsInScreen();
  p.bounds = gfx::Rect(wb.x() + 40, wb.y() + 40, kProbeDipW, kProbeDipH);
  p.name = "ZanWinTextureProbe";
  widget_ = std::make_unique<views::Widget>();
  widget_->Init(std::move(p));
  auto view = std::make_unique<ZanInvarTextureViewWin>("tex_probe");
  view->SetBounds(0, 0, kProbeDipW, kProbeDipH);
  view_ = widget_->SetContentsView(std::move(view));
  if (!view_->AttachIfSupported()) { view_ = nullptr; widget_.reset(); return; }
  widget_->ShowInactive();
  if (const std::string mode = GetWinTextureProbeMode(); mode == "cycle") {
    AdvanceCyclePattern();
    cycle_timer_.Start(FROM_HERE, base::Milliseconds(750), this,
                       &ZanWinTextureProbeHost::AdvanceCyclePattern);
  } else {
    view_->PushSnapshot(mode);
  }
}

ZanWinTextureProbeHost::~ZanWinTextureProbeHost() {
  cycle_timer_.Stop();
  if (view_) { view_->Detach(); view_ = nullptr; }
  if (widget_) { widget_->CloseNow(); widget_.reset(); }
}

void ZanWinTextureProbeHost::AdvanceCyclePattern() {
  if (!view_) return;
  view_->PushSnapshot(kProbePatterns.at(cycle_index_++ % kProbePatterns.size()));
}

}  // namespace zan
