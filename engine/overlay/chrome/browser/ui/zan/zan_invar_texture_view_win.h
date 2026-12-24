#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_

#include <cstdint>
#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"
#include "components/viz/common/gpu/context_lost_observer.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "ui/base/ime/text_input_client.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/view.h"

namespace views { class Widget; }

namespace zan {

class ZanInvarTextureViewWin : public views::View,
                               public ui::TextInputClient,
                               public viz::ContextLostObserver {
  METADATA_HEADER(ZanInvarTextureViewWin, views::View)

 public:
  explicit ZanInvarTextureViewWin(std::string surface_kind);
  ZanInvarTextureViewWin(const ZanInvarTextureViewWin&) = delete;
  ZanInvarTextureViewWin& operator=(const ZanInvarTextureViewWin&) = delete;
  ~ZanInvarTextureViewWin() override;

  using InvokeJsonCallback =
      base::RepeatingCallback<void(uint64_t req_id,
                                   int32_t surface_id,
                                   const std::string& method,
                                   const std::string& params_json)>;
  using DragRectsCallback =
      base::RepeatingCallback<void(const ZanInvarRect* rects, uint32_t count)>;
  using UnhandledKeyCallback =
      base::RepeatingCallback<bool(uint32_t key_code, uint32_t mods)>;

  bool AttachIfSupported();
  void PushSnapshot(const std::string& payload);
  void PushTransientSnapshot(const std::string& payload);
  void SetInsets(int top_inset, int leading_inset);
  void SetCornerRadii(int top_radius_dip, int bottom_radius_dip);
  void SetInteractive(bool interactive);
  void SetInvokeJsonCallback(InvokeJsonCallback callback);
  void SetDragRectsCallback(DragRectsCallback callback);
  void SetUnhandledKeyCallback(UnhandledKeyCallback callback);
  void SetHaltedCallback(base::RepeatingClosure callback);
  void SetFrameStateCallback(base::RepeatingClosure callback);
  void Detach();
  int32_t surface_id() const { return surface_id_; }
  uint64_t surface_epoch() const { return recovery_.context_epoch; }
  bool is_attached() const { return surface_id_ > 0; }
  bool is_recovering() const { return recovery_.needs_rebind && !recovery_.halted; }
  bool has_committed_frame() const { return recovery_.has_active_layer_resource; }
  bool is_halted() const { return recovery_.halted; }

  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
  void OnDeviceScaleFactorChanged(float old_scale, float new_scale) override;
  void VisibilityChanged(views::View* starting_from, bool is_visible) override;
  void RemovedFromWidget() override;
  bool OnMousePressed(const ui::MouseEvent& event) override;
  bool OnMouseDragged(const ui::MouseEvent& event) override;
  void OnMouseReleased(const ui::MouseEvent& event) override;
  void OnMouseMoved(const ui::MouseEvent& event) override;
  void OnMouseExited(const ui::MouseEvent& event) override;
  void OnMouseCaptureLost() override;
  bool OnMouseWheel(const ui::MouseWheelEvent& event) override;
  ui::Cursor GetCursor(const ui::MouseEvent& event) override;

  void SetBlurCallback(base::RepeatingClosure callback);
  bool PointerStartedInSidebar(bool keyboard) {
    return pointer_focus_.Open(keyboard || HasFocus(), keyboard);
  }
  void NotePopupPointerRequest() { pointer_focus_.Request(); }
  void FinishPopupPointer() { pointer_focus_.open.reset(); }
  void ResetPopupPointer() { pointer_focus_ = {}; }
  void OnFocus() override;
  void OnBlur() override;
  void OnKeyEvent(ui::KeyEvent* event) override;
  bool SkipDefaultKeyEventProcessing(const ui::KeyEvent& event) override;

  // ui::TextInputClient. Invar owns the document. Only the active preedit
  // and its UTF-16 selection are available to the embedding client.
  base::WeakPtr<ui::TextInputClient> AsWeakPtr() override;
  void SetCompositionText(const ui::CompositionText& composition) override;
  size_t ConfirmCompositionText(bool keep_selection) override;
  void ClearCompositionText() override;
  void InsertText(const std::u16string& text,
                  InsertTextCursorBehavior behavior) override;
  void InsertChar(const ui::KeyEvent& event) override;
  ui::TextInputType GetTextInputType() const override;
  ui::TextInputMode GetTextInputMode() const override;
  base::i18n::TextDirection GetTextDirection() const override {
    return base::i18n::UNKNOWN_DIRECTION;
  }
  int GetTextInputFlags() const override { return 0; }
  bool CanComposeInline() const override { return true; }
  gfx::Rect GetCaretBounds() const override;
  gfx::Rect GetSelectionBoundingBox() const override {
    return GetCaretBounds();
  }
  std::optional<gfx::Rect> GetProximateCharacterBounds(
      const gfx::Range&) const override {
    return std::nullopt;
  }
  std::optional<size_t> GetProximateCharacterIndexFromPoint(
      const gfx::Point&,
      ui::IndexFromPointFlags) const override {
    return std::nullopt;
  }
  bool GetCompositionCharacterBounds(size_t index,
                                     gfx::Rect* rect) const override;
  bool HasCompositionText() const override { return !ime_.marked.empty(); }
  FocusReason GetFocusReason() const override {
    return ime_.focused ? FOCUS_REASON_OTHER : FOCUS_REASON_NONE;
  }
  bool GetTextRange(gfx::Range* range) const override;
  bool GetCompositionTextRange(gfx::Range* range) const override;
  bool GetEditableSelectionRange(gfx::Range* range) const override;
  bool SetEditableSelectionRange(const gfx::Range&) override { return false; }
  bool GetTextFromRange(const gfx::Range& range,
                        std::u16string* text) const override;
  void OnInputMethodChanged() override {}
  bool ChangeTextDirectionAndLayoutAlignment(
      base::i18n::TextDirection) override {
    return false;
  }
  void ExtendSelectionAndDelete(size_t, size_t) override {}
  void EnsureCaretNotInRect(const gfx::Rect&) override {}
  bool IsTextEditCommandEnabled(ui::TextEditCommand) const override {
    return false;
  }
  void SetTextEditCommandForNextKeyEvent(ui::TextEditCommand) override {}
  ukm::SourceId GetClientSourceForMetrics() const override {
    return ukm::SourceId();
  }
  bool ShouldDoLearning() override { return false; }
  bool SetCompositionFromExistingText(
      const gfx::Range&,
      const std::vector<ui::ImeTextSpan>&) override {
    return false;
  }
  void GetActiveTextInputControlLayoutBounds(
      std::optional<gfx::Rect>* control,
      std::optional<gfx::Rect>* selection) override;
  void SetActiveCompositionForAccessibility(const gfx::Range&,
                                            const std::u16string&,
                                            bool) override {}

  // viz::ContextLostObserver:
  void OnContextLost() override;

 private:
  static void OnInvarTextureReadyThunk(void* host_ctx, int32_t sid,
                                       int32_t slot, void* nt_handle,
                                       uint64_t gen, int32_t pw, int32_t ph,
                                       uint64_t serial);
  static void OnInvokeJsonThunk(void* host_ctx,
                                uint64_t req_id,
                                const char* method,
                                uint32_t method_len,
                                const char* params_json,
                                uint32_t params_len);
  static void OnSetDragRectsThunk(void* host_ctx,
                                  const ZanInvarRect* rects,
                                  uint32_t count);
  static int32_t OnUnhandledKeyThunk(void* host_ctx,
                                     uint32_t key_code,
                                     uint32_t mods);
  bool IsAcceptingKeyboardInput() const;
  void BeginInput();
  void EndInput();
  void CancelMarkedText();
  TextureKey KeyForEvent(const ui::KeyEvent& event) const;
  void SyncImeState();
  void SendText(int kind,
                const std::u16string& text,
                int start = 0,
                int length = 0);
  void PasteText(uint64_t generation, std::u16string text);
  bool IsAcceptingPointerInput() const;
  void SyncEventProcessingEnabled();
  void InjectPointerEvent(const InvarPointerEvent& ev);
  void CancelPointerCaptureAndLeave();
  void RenewInputVsyncBurst();
  bool IsContextReady() const;
  void BindContextProvider();
  void UnbindContextProvider();
  void SyncTextureSize();
  void ClearLayerTexture();
  void DetachInvarSurfaceOnly();
  bool AttachInvarSurfaceWithLuid(uint32_t low, int32_t high);
  void UnbindLostProvider();
  void StartRecoveryTimer(int delay_ms);
  void StopRecoveryTimer();
  void StartFirstFrameTimerIfNeeded();
  void StopFirstFrameTimer();
  void OnFirstFrameTimeout();
  void AttemptRecovery();
  void NotifyHaltedIfNeeded();
  void NotifyFrameStateChanged();
  double CurrentScaleFactor() const;

  std::string surface_kind_;
  std::string last_snapshot_;
  std::string pending_transient_snapshot_;
  TextureVisibilityGate visibility_gate_;
  int top_inset_ = 0;
  int leading_inset_ = 0;
  int top_corner_radius_dip_ = 0;
  int bottom_corner_radius_dip_ = 0;
  float device_scale_factor_ = 0.0f;
  TexturePixelSize last_backing_px_{0, 0};
  double last_backing_scale_ = 0.0;
  int32_t surface_id_ = 0;
  TextureImeState ime_;
  gfx::Range composition_selection_;
  uint64_t input_generation_ = 0;
  base::RepeatingClosure blur_callback_;
  bool interactive_ = false;
  bool observing_context_ = false;
  bool halted_notified_ = false;
  int64_t last_input_vsync_kick_ms_ = 0;
  TexturePointerState pointer_state_;
  PopupPointerFocus<bool> pointer_focus_;
  InvokeJsonCallback on_invoke_json_;
  DragRectsCallback on_drag_rects_;
  UnhandledKeyCallback on_unhandled_key_;
  base::RepeatingClosure on_halted_;
  base::RepeatingClosure on_frame_state_changed_;
  scoped_refptr<viz::RasterContextProvider> context_provider_;
  TextureSlotCache<scoped_refptr<gpu::ClientSharedImage>> slots_;
  TextureRecoveryState recovery_;
  base::OneShotTimer recovery_timer_;
  base::OneShotTimer first_frame_timer_;
  base::WeakPtrFactory<ZanInvarTextureViewWin> weak_factory_{this};
};

class ZanWinTextureProbeHost {
 public:
  explicit ZanWinTextureProbeHost(views::Widget* parent_widget);
  ZanWinTextureProbeHost(const ZanWinTextureProbeHost&) = delete;
  ZanWinTextureProbeHost& operator=(const ZanWinTextureProbeHost&) = delete;
  ~ZanWinTextureProbeHost();

 private:
  void AdvanceCyclePattern();
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanInvarTextureViewWin> view_ = nullptr;
  base::RepeatingTimer cycle_timer_;
  size_t cycle_index_ = 0;
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_
