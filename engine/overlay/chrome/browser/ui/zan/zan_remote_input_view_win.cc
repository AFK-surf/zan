#include "chrome/browser/ui/zan/zan_remote_input_view_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <climits>
#include <cstddef>
#include <utility>

#include "base/functional/bind.h"
#include "base/time/time.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/base/ime/input_method.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/views/view_targeter.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {
namespace {

double NowMs() {
  return (base::TimeTicks::Now() - base::TimeTicks()).InMillisecondsF();
}

int EventMods(const ui::Event& event) {
  return TextureKeyMods(event.IsShiftDown(), event.IsControlDown(),
                        event.IsAltDown(), event.IsCommandDown());
}

int MapMouseButton(const ui::MouseEvent& event) {
  const int f = event.changed_button_flags();
  if (f & ui::EF_RIGHT_MOUSE_BUTTON) return 2;
  if (f & ui::EF_MIDDLE_MOUSE_BUTTON) return 3;
  return 0;
}

ui::mojom::CursorType MapRemoteCursor(int kind) {
  switch (NormalizeInvarCursorKind(kind)) {
    case kInvarCursorHand: return ui::mojom::CursorType::kHand;
    case kInvarCursorIBeam: return ui::mojom::CursorType::kIBeam;
    case kInvarCursorSizeWE: return ui::mojom::CursorType::kEastWestResize;
    case kInvarCursorSizeNS: return ui::mojom::CursorType::kNorthSouthResize;
    case kInvarCursorSizeAll:
    case kInvarCursorGrabbing: return ui::mojom::CursorType::kMove;
    case kInvarCursorCross: return ui::mojom::CursorType::kCross;
    case kInvarCursorNotAllowed: return ui::mojom::CursorType::kNotAllowed;
    case kInvarCursorSizeNWSE: return ui::mojom::CursorType::kNorthWestSouthEastResize;
    case kInvarCursorSizeNESW: return ui::mojom::CursorType::kNorthEastSouthWestResize;
    default: return ui::mojom::CursorType::kPointer;
  }
}

}  // namespace

ZanRemoteInputViewWin::ZanRemoteInputViewWin(int32_t sid,
                                             const ZanRemoteWinApi* api,
                                             bool forward_shortcuts,
                                             base::RepeatingClosure wake)
    : sid_(sid),
      api_(api),
      forward_shortcuts_(forward_shortcuts),
      wake_(std::move(wake)) {
  SetFocusBehavior(FocusBehavior::ALWAYS);
  SetEventTargeter(std::make_unique<views::ViewTargeter>(this));
}

ZanRemoteInputViewWin::~ZanRemoteInputViewWin() { EndInput(); }

void ZanRemoteInputViewWin::SetImeState(bool active, double x, double y, double w, double h) {
  gfx::Point origin;
  if (active && GetWidget())
    views::View::ConvertPointToScreen(this, &origin);
  const auto changes = ime_.Update(
      active, TextureScreenCaret(origin.x(), origin.y(), x, y, w, h),
      kInvarImeActionNone);
  if (changes.canceled_composition) {
    ime_.TakeComposition();
    if (api_ && api_->input_text_utf16)
      api_->input_text_utf16(sid_, 1, nullptr, 0, 0, 0);
  }
  if (!ime_.focused || (!changes.type && !changes.bounds))
    return;
  auto* input = GetInputMethod();
  if (!input || input->GetTextInputClient() != this)
    return;
  if (changes.type) {
    ++input_generation_;
    input->OnTextInputTypeChanged(this);
  }
  if (changes.bounds)
    input->OnCaretBoundsChanged(this);
}

void ZanRemoteInputViewWin::RequestNativeDrag() {
  views::Widget* widget = GetWidget();
  HWND root = widget ? views::HWNDForWidget(widget) : nullptr;
  if (!root || !::IsWindow(root))
    return;
  ::ReleaseCapture();
  ::SendMessageW(root, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
}

bool ZanRemoteInputViewWin::DoesIntersectRect(const views::View* target,
                                              const gfx::Rect& rect) const {
  if (!views::ViewTargeterDelegate::DoesIntersectRect(target, rect))
    return false;
  const gfx::Point c = rect.CenterPoint();
  if (top_resize_passthrough_dip_ > 0 && c.y() >= 0 &&
      c.y() < top_resize_passthrough_dip_) {
    if (const views::Widget* widget = GetWidget();
        widget && !widget->IsMaximized() && !widget->IsFullscreen() &&
        widget->widget_delegate() && widget->widget_delegate()->CanResize()) {
      return false;
    }
  }
  if (!api_ || !api_->hit_test)
    return true;
  return api_->hit_test(sid_, c.x(), c.y()) != 0;
}

bool ZanRemoteInputViewWin::OnMousePressed(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return false;
  pointer_focus_.Begin(HasFocus());
  ++input_generation_;
  if (IsFocusable())
    RequestFocus();
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_DOWN, event.x(), event.y(),
                      MapMouseButton(event), EventMods(event), NowMs());
  wake_.Run();
  return true;
}

bool ZanRemoteInputViewWin::OnMouseDragged(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return false;
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_MOVE, event.x(), event.y(),
                      MapMouseButton(event), EventMods(event), NowMs());
  wake_.Run();
  return true;
}

void ZanRemoteInputViewWin::OnMouseReleased(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return;
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_UP, event.x(), event.y(),
                      MapMouseButton(event), EventMods(event), NowMs());
  pointer_focus_.pressed.reset();
  wake_.Run();
}

void ZanRemoteInputViewWin::OnMouseMoved(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return;
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_MOVE, event.x(), event.y(),
                      0, EventMods(event), NowMs());
  wake_.Run();
}

void ZanRemoteInputViewWin::OnMouseExited(const ui::MouseEvent& event) {
  if (!api_ || !api_->input_pointer)
    return;
  api_->input_pointer(sid_, ZAN_REMOTE_WIN_POINTER_LEAVE, -1, -1, 0,
                      EventMods(event), NowMs());
  wake_.Run();
}

void ZanRemoteInputViewWin::OnMouseCaptureLost() {
  pointer_focus_.pressed.reset();
  if (api_ &&
      api_->struct_size >=
          offsetof(ZanRemoteWinApi, input_capture_lost) +
              sizeof(api_->input_capture_lost) &&
      api_->input_capture_lost) {
    api_->input_capture_lost(sid_);
    wake_.Run();
  }
}

bool ZanRemoteInputViewWin::OnMouseWheel(const ui::MouseWheelEvent& event) {
  if (!api_ || !api_->input_wheel)
    return false;
  UINT scroll_lines = 3;
  ::SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &scroll_lines, 0);
  const InvarWheelParams w = TranslateWheelEventToInvar(
      event.x_offset(), event.y_offset(), event.IsShiftDown(),
      event.IsControlDown(), event.IsAltDown(),
      static_cast<uint32_t>(scroll_lines));
  api_->input_wheel(sid_, event.x(), event.y(), w.dx, w.dy, /*phase=*/4,
                    EventMods(event), NowMs());
  wake_.Run();
  return true;
}

ui::Cursor ZanRemoteInputViewWin::GetCursor(const ui::MouseEvent&) {
  return ui::Cursor(MapRemoteCursor(cursor_kind_));
}

void ZanRemoteInputViewWin::OnFocus() {
  views::View::OnFocus();
  if (ime_.focused || !api_ || !api_->input_focus)
    return;
  ime_.focused = true;
  api_->input_focus(sid_, 1);
  if (auto* input = GetInputMethod())
    input->SetFocusedTextInputClient(this);
  wake_.Run();
}

void ZanRemoteInputViewWin::OnBlur() {
  const bool was_focused = ime_.focused;
  EndInput();
  views::View::OnBlur();
  if (was_focused && blur_) {
    auto cb = blur_;
    cb.Run();
  }
}

bool ZanRemoteInputViewWin::SkipDefaultKeyEventProcessing(const ui::KeyEvent& event) {
  return ime_.focused &&
         (event.IsUnicodeKeyCode() ||
          KeyForEvent(event).SkipDefault(ime_.active, HasCompositionText(),
                                         event.IsAltGrDown()));
}

void ZanRemoteInputViewWin::OnKeyEvent(ui::KeyEvent* event) {
  if (!ime_.focused || !api_ || !api_->input_key || event->is_char() ||
      event->IsUnicodeKeyCode()) {
    return;
  }
  const auto vk = static_cast<unsigned>(event->key_code());
  if (vk == 0u || vk > 0xFEu)
    return;
  const bool up = event->type() == ui::EventType::kKeyReleased;
  const int mods = EventMods(*event);
  if (!up && (forward_shortcuts_ || popup_target_) &&
      ShouldForwardChildHwndKeyToParent(vk, event->IsControlDown(),
                                        event->IsAltDown(),
                                        event->IsShiftDown(), false)) {
    if (popup_target_) {
      HWND target = static_cast<HWND>(popup_target_.Run());
      if (target && ::IsWindow(target))
        ::SendMessageW(target, WM_KEYDOWN, vk, 0);
      event->SetHandled();
    }
    return;
  }
  const TextureKey key = KeyForEvent(*event);
  using R = TextureKeyRoute;
  int code = key.code;
  if (up && key.route != R::kModifier) {
    code = std::exchange(ime_.held[vk], 0);
    if (!code)
      return;
  } else if (key.route == R::kBrowser || key.route == R::kIgnore ||
             key.route == R::kCharacter) {
    if (key.route == R::kCharacter && HasCompositionText())
      event->SetHandled();
    return;
  } else if (key.route == R::kPaste) {
    event->SetHandled();
    if (auto* clipboard = ui::Clipboard::GetForCurrentThread()) {
      clipboard->ReadText(
          ui::ClipboardBuffer::kCopyPaste, std::nullopt,
          base::BindOnce(&ZanRemoteInputViewWin::PasteText,
                         weak_factory_.GetWeakPtr(), input_generation_));
    }
    return;
  }
  if (!up)
    ime_.held[vk] = code;
  if (api_->input_key(sid_, up ? 0 : 1, code,
                      up ? mods : key.InjectionMods(mods), NowMs())) {
    event->SetHandled();
  }
  wake_.Run();
}

base::WeakPtr<ui::TextInputClient> ZanRemoteInputViewWin::AsWeakPtr() {
  return weak_factory_.GetWeakPtr();
}

void ZanRemoteInputViewWin::SetCompositionText(const ui::CompositionText& c) {
  if (!ime_.AllowsImeComposition() || c.text.size() > INT_MAX)
    return;
  const auto sel = ime_.Mark(c.text, c.selection.start(), c.selection.end());
  composition_selection_ = gfx::Range(sel.start, sel.start + sel.length);
  SendText(1, c.text, sel.start, sel.length);
}

size_t ZanRemoteInputViewWin::ConfirmCompositionText(bool) {
  auto text = ime_.TakeComposition();
  if (!text.empty())
    SendText(0, text);
  return text.size();
}

void ZanRemoteInputViewWin::ClearCompositionText() {
  if (!ime_.TakeComposition().empty())
    SendText(1, {});
}

void ZanRemoteInputViewWin::InsertText(const std::u16string& text,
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

void ZanRemoteInputViewWin::InsertChar(const ui::KeyEvent& event) {
  if (!ShouldInsertTextureChar(event.IsAltDown(), event.IsControlDown(),
                               event.IsCommandDown(), event.IsAltGrDown())) {
    return;
  }
  auto text = ime_.Character(event.GetCharacter());
  if (!text.empty())
    InsertText(text, InsertTextCursorBehavior::kMoveCursorAfterText);
}

gfx::Rect ZanRemoteInputViewWin::GetCaretBounds() const {
  const auto& r = ime_.caret;
  return gfx::Rect(r.x, r.y, r.w, r.h);
}

bool ZanRemoteInputViewWin::GetCompositionCharacterBounds(size_t index,
                                                          gfx::Rect* rect) const {
  if (!ime_.HasCompositionAnchor(index))
    return false;
  *rect = GetCaretBounds();
  rect->set_width(0);
  return true;
}

bool ZanRemoteInputViewWin::GetTextRange(gfx::Range* range) const {
  if (!ime_.active)
    return false;
  *range = gfx::Range(0, ime_.marked.size());
  return true;
}

bool ZanRemoteInputViewWin::GetCompositionTextRange(gfx::Range* range) const {
  return HasCompositionText() && GetTextRange(range);
}

bool ZanRemoteInputViewWin::GetEditableSelectionRange(gfx::Range* range) const {
  if (!ime_.active)
    return false;
  *range = HasCompositionText() ? composition_selection_ : gfx::Range(0);
  return true;
}

bool ZanRemoteInputViewWin::GetTextFromRange(const gfx::Range& range,
                                             std::u16string* text) const {
  gfx::Range available;
  if (!GetTextRange(&available) || !range.IsBoundedBy(available))
    return false;
  *text = ime_.marked.substr(range.GetMin(), range.length());
  return true;
}

void ZanRemoteInputViewWin::GetActiveTextInputControlLayoutBounds(
    std::optional<gfx::Rect>* control,
    std::optional<gfx::Rect>* selection) {
  control->reset();
  selection->reset();
  if (ime_.active) {
    *control = GetBoundsInScreen();
    *selection = GetCaretBounds();
  }
}

void ZanRemoteInputViewWin::EndInput() {
  if (!ime_.focused)
    return;
  ++input_generation_;
  ime_.Detach(GetInputMethod(), this);
  if (api_ && api_->input_focus) {
    api_->input_focus(sid_, 0);
    wake_.Run();
  }
}

TextureKey ZanRemoteInputViewWin::KeyForEvent(const ui::KeyEvent& event) const {
  const auto vk = static_cast<unsigned>(event.key_code());
  if (vk >= ime_.held.size() || event.is_char())
    return {TextureKeyRoute::kIgnore};
  return RouteTextureKey(vk, EventMods(event), ime_.active,
                         HasCompositionText(), event.IsAltGrDown(),
                         ::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7fff);
}

void ZanRemoteInputViewWin::SendText(int kind, const std::u16string& text,
                                     int start, int length) {
  if (!ime_.focused || !api_ || !api_->input_text_utf16)
    return;
  api_->input_text_utf16(sid_, kind,
                         reinterpret_cast<const uint16_t*>(text.data()),
                         text.size(), start, length);
  wake_.Run();
}

void ZanRemoteInputViewWin::PasteText(uint64_t generation, std::u16string text) {
  if (generation != input_generation_ || !ime_.focused || text.empty())
    return;
  SendText(8, NormalizeTexturePaste(std::move(text)));
}

BEGIN_METADATA(ZanRemoteInputViewWin)
END_METADATA

}  // namespace zan
