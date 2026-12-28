#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_INPUT_VIEW_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_INPUT_VIEW_WIN_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_remote_ax_tree.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "ui/base/ime/text_input_client.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view.h"
#include "ui/views/view_targeter_delegate.h"
#include "ui/views/view_tracker.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

namespace ui {
struct AXActionData;
}  // namespace ui

namespace views {
class AXVirtualView;
}  // namespace views

namespace zan {

// Windowless Aura input/IME/cursor/hit-test view for Windows ADR-012 remote
// surfaces (`zan_remote.dll`). Mounted inside `views::NativeViewHost*` so
// Chromium owns all OS input without creating any Win32 child HWND.
class ZanRemoteInputViewWin final : public views::View,
                                    public views::ViewTargeterDelegate,
                                    public views::WidgetObserver,
                                    public ui::TextInputClient {
  METADATA_HEADER(ZanRemoteInputViewWin, views::View)

 public:
  ZanRemoteInputViewWin(int32_t sid,
                        const ZanRemoteWinApi* api,
                        bool forward_shortcuts,
                        base::RepeatingClosure wake);
  ZanRemoteInputViewWin(const ZanRemoteInputViewWin&) = delete;
  ZanRemoteInputViewWin& operator=(const ZanRemoteInputViewWin&) = delete;
  ~ZanRemoteInputViewWin() override;

  int32_t surface_id() const { return sid_; }
  bool forward_shortcuts() const { return forward_shortcuts_; }
  void SetCursorKind(int kind) { cursor_kind_ = kind; }
  void SetTopResizePassthroughDip(int dip) {
    top_resize_passthrough_dip_ = dip > 0 ? dip : 0;
  }
  void SetImeState(bool active, double x, double y, double w, double h);
  void SyncAxTree(const RemoteAxTree& tree);
  void ClearAxTree();
  bool DispatchAxAction(int32_t widget,
                        std::string_view verb,
                        std::optional<std::string_view> text = std::nullopt);
  void RequestNativeDrag();
  void SetBlurCallback(base::RepeatingClosure blur) { blur_ = std::move(blur); }
  void SetPointerGestureCallback(
      base::RepeatingCallback<void(bool left_down)> cb) {
    pointer_gesture_cb_ = std::move(cb);
  }
  void SetFallbackFocusCallback(base::RepeatingClosure fallback) {
    fallback_focus_ = std::move(fallback);
  }
  void FocusForTemporaryIme();
  void SetPopupShortcutTarget(base::RepeatingCallback<void*()> target) {
    popup_target_ = std::move(target);
  }
  bool PointerStartedInSidebar(bool keyboard) {
    return pointer_focus_.Open(keyboard || HasFocus(), keyboard);
  }
  void NotePopupPointerRequest() { pointer_focus_.Request(); }
  void FinishPopupPointer() { pointer_focus_.open.reset(); }
  void ResetPopupPointer() { pointer_focus_ = {}; }

  bool CanAcceptEvent(const ui::Event& event) override;
  bool DoesIntersectRect(const views::View* target,
                         const gfx::Rect& rect) const override;
  void OnMouseEvent(ui::MouseEvent* event) override;
  bool OnMousePressed(const ui::MouseEvent& event) override;
  bool OnMouseDragged(const ui::MouseEvent& event) override;
  void OnMouseReleased(const ui::MouseEvent& event) override;
  void OnMouseMoved(const ui::MouseEvent& event) override;
  void OnMouseExited(const ui::MouseEvent& event) override;
  void OnMouseCaptureLost() override;
  bool OnMouseWheel(const ui::MouseWheelEvent& event) override;
  ui::Cursor GetCursor(const ui::MouseEvent& event) override;
  void VisibilityChanged(views::View* starting_from, bool is_visible) override;
  void OnFocus() override;
  void OnBlur() override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnWidgetDestroying(views::Widget* widget) override;
  bool HandleAccessibleAction(const ui::AXActionData& action_data) override;
  bool SkipDefaultKeyEventProcessing(const ui::KeyEvent& event) override;
  void OnKeyEvent(ui::KeyEvent* event) override;

  base::WeakPtr<ui::TextInputClient> AsWeakPtr() override;
  void SetCompositionText(const ui::CompositionText& composition) override;
  size_t ConfirmCompositionText(bool keep_selection) override;
  void ClearCompositionText() override;
  void InsertText(const std::u16string& text,
                  InsertTextCursorBehavior behavior) override;
  void InsertChar(const ui::KeyEvent& event) override;
  ui::TextInputType GetTextInputType() const override {
    return ime_.active ? ui::TEXT_INPUT_TYPE_TEXT : ui::TEXT_INPUT_TYPE_NONE;
  }
  ui::TextInputMode GetTextInputMode() const override {
    return ui::TEXT_INPUT_MODE_DEFAULT;
  }
  base::i18n::TextDirection GetTextDirection() const override {
    return base::i18n::UNKNOWN_DIRECTION;
  }
  int GetTextInputFlags() const override { return 0; }
  bool CanComposeInline() const override { return true; }
  gfx::Rect GetCaretBounds() const override;
  gfx::Rect GetSelectionBoundingBox() const override { return GetCaretBounds(); }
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
  bool ChangeTextDirectionAndLayoutAlignment(base::i18n::TextDirection) override {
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

 private:
  struct CachedImeState {
    bool active = false;
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;
  };
  void SyncHiddenPointerAfterCollapse();
  void ApplyRemoteImeState(bool notify_input_method);
  bool AcquireTemporaryFocus(bool for_ime);
  void ReleaseTemporaryFocus();
  void EndInput();
  TextureKey KeyForEvent(const ui::KeyEvent& event) const;
  void SendText(int kind, const std::u16string& text, int start = 0, int length = 0);
  void PasteText(uint64_t generation, std::u16string text);

  const int32_t sid_;
  const raw_ptr<const ZanRemoteWinApi> api_;
  const bool forward_shortcuts_;
  base::RepeatingClosure wake_;
  TextureImeState ime_;
  CachedImeState remote_ime_;
  gfx::Range composition_selection_;
  uint64_t input_generation_ = 0;
  int cursor_kind_ = 0;
  int top_resize_passthrough_dip_ = 0;
  bool focus_acquired_for_ime_ = false;
  bool focus_acquired_for_drag_ = false;
  bool pending_ime_focus_on_activate_ = false;
  bool has_dragged_ = false;
  gfx::Rect last_drawn_bounds_;
  views::ViewTracker pre_temp_focus_view_;
  PopupPointerFocus<bool> pointer_focus_;
  base::RepeatingClosure blur_;
  base::RepeatingCallback<void(bool left_down)> pointer_gesture_cb_;
  base::RepeatingClosure fallback_focus_;
  base::RepeatingCallback<void*()> popup_target_;
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  std::unordered_map<int32_t, raw_ptr<views::AXVirtualView>> ax_nodes_;
  int32_t focused_ax_id_ = 0;
  base::WeakPtrFactory<ZanRemoteInputViewWin> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_INPUT_VIEW_WIN_H_
