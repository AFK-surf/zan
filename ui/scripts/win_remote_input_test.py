#!/usr/bin/env python3
"""Contract and C++20 runtime tests for ADR-012 Phase B2b-2 Windows remote input/surface/packaging."""

from __future__ import annotations

import pathlib
import unittest

from cpp_host_harness import compile_and_run

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"
INPUT_VIEW_CC = (ZAN / "zan_remote_input_view_win.cc").read_text(encoding="utf-8")
OVERLAY_WIDGET_CC = (ZAN / "zan_overlay_widget.cc").read_text(encoding="utf-8")
SURFACE_WIN_H = (ZAN / "zan_remote_surface_win.h").read_text(encoding="utf-8")
SWITCHES_CC = (ZAN / "zan_switches.cc").read_text(encoding="utf-8")
BUILD_GN = (ZAN / "BUILD.gn").read_text(encoding="utf-8")
PACKAGE_WIN = (ROOT / "scripts/release/package-win.mjs").read_text(encoding="utf-8")
REMOTE_WIN_DLL_CPP = (ROOT / "ui/native/zan_remote_win.cpp").read_text(encoding="utf-8")

CPP_TEST = r"""
#include <cassert>
#include <cstdint>

namespace base {
class RepeatingClosure {};
template <class T>
class RepeatingCallback {};
}  // namespace base

#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_receipt.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"

inline constexpr uintptr_t kMask = uintptr_t{0x5A414E52u} << 32;
inline void* MakeHandle(int32_t sid) {
  return sid > 0 ? reinterpret_cast<void*>(kMask | static_cast<uintptr_t>(static_cast<uint32_t>(sid))) : nullptr;
}
inline bool IsHandle(const void* h) {
  const uintptr_t bits = reinterpret_cast<uintptr_t>(h);
  return (bits & (uintptr_t{0xFFFFFFFFu} << 32)) == kMask && (bits & 0xFFFFFFFFu) != 0u;
}
inline int32_t SidFromHandle(const void* h) {
  return IsHandle(h) ? static_cast<int32_t>(reinterpret_cast<uintptr_t>(h) & 0xFFFFFFFFu) : 0;
}

static int g_order[4] = {};
static int g_order_n = 0;

static uint64_t FakePresented(ZanRemoteLease) {
  g_order[g_order_n++] = 1;
  return 42;
}
static void FakeRetire(ZanRemoteLease, int) {
  g_order[g_order_n++] = 2;
}

int main() {
  assert(MakeHandle(0) == nullptr);
  assert(MakeHandle(-5) == nullptr);
  assert(!IsHandle(nullptr));
  assert(!IsHandle(reinterpret_cast<void*>(uintptr_t{0x00120340u})));
  for (int32_t sid = 1; sid <= 64; ++sid) {
    void* h = MakeHandle(sid);
    assert(h != nullptr && IsHandle(h) && SidFromHandle(h) == sid);
  }

  ZanRemoteWinApi api = {};
  api.struct_size = sizeof(ZanRemoteWinApi);
  api.presented = FakePresented;
  api.retire = FakeRetire;
  zan::RemoteReceipt receipt;
  ZanRemoteLease lease{1, 1, 7, 3, 0};
  receipt.Begin(lease);
  assert(receipt.DeferRelease(lease));
  uint64_t ticket = 42;
  receipt.Finish(api, true, ticket);
  assert(ticket == 0 && g_order_n == 2 && g_order[0] == 1 && g_order[1] == 2);

  ZanRemoteWinInputCallbacks cb = {};
  cb.struct_size = sizeof(cb);
  cb.abi_version = ZAN_REMOTE_WIN_INPUT_ABI_V1;
  assert(cb.struct_size >= 64);

  zan::WinRemoteWinPolicy policy;
  zan::WinRemoteEnvConfig env{};
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  assert(policy.EvaluateStart(env, {0x1234, 0}).action == zan::WinRemoteAction::kFallbackToLegacy);

  zan::WinRemoteWinPolicy policy2;
  env.explicit_enable = true;
  assert(policy2.EvaluateStart(env, {0x1234, 0}).action == zan::WinRemoteAction::kUseRemote);
  assert(policy2.OnAdapterLuid({0x5678, 0}).action == zan::WinRemoteAction::kRebuildRemote);
  return 0;
}
"""


class WinRemoteInputContract(unittest.TestCase):
    def test_input_surface_abi_and_packaging_contracts(self):
        for sym in ("input_capture_lost", "input_pointer", "input_wheel", "input_key", "input_text_utf16", "hit_test"):
            self.assertIn(sym, INPUT_VIEW_CC)
        self.assertIn("RailPresentationWin", SURFACE_WIN_H)
        self.assertIn("SurfaceWin", SURFACE_WIN_H)
        self.assertIn("kZanWinRemoteGpuSwitch", SWITCHES_CC)
        self.assertIn("kDisableZanWinRemoteGpuSwitch", SWITCHES_CC)
        self.assertIn("GetRemoteLibraryPath", SWITCHES_CC)
        self.assertIn("GetGpuReplayLibraryPath", SWITCHES_CC)
        self.assertIn("win_set_input_callbacks", REMOTE_WIN_DLL_CPP)
        self.assertIn("iv_remote_input_capture_lost", REMOTE_WIN_DLL_CPP)
        zan_target = BUILD_GN.split('source_set("zan")', 1)[1]
        win_gn = zan_target.split("} else if (is_win) {", 1)[1].split("} else {", 1)[0]
        for f in ("zan_remote_input_view_win.cc", "zan_remote_input_view_win.h", "zan_remote_surface_win.h", "zan_remote_win_api.h"):
            self.assertIn(f, win_gn)
        self.assertIn("zan_remote.dll", PACKAGE_WIN)
        self.assertIn("zan_invar_gpu.dll", PACKAGE_WIN)
        self.assertLess(PACKAGE_WIN.index("zan_remote.dll"), PACKAGE_WIN.index("signer.signTree"))
        self.assertLess(PACKAGE_WIN.index("zan_invar_gpu.dll"), PACKAGE_WIN.index("signer.signTree"))

    def test_cpp20_handle_receipt_and_policy_runtime(self):
        compile_and_run(CPP_TEST, "win_remote_input_runtime", include_overlay=True)

    def test_production_capture_lost_mixed_version_dll(self):
        start = INPUT_VIEW_CC.index("void ZanRemoteInputViewWin::OnMouseCaptureLost()")
        end = INPUT_VIEW_CC.index("\n}\n", start) + 3
        extracted = INPUT_VIEW_CC[start:end]
        harness = (
            r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace base {
struct RepeatingClosure {
  int* calls = nullptr;
  explicit operator bool() const { return calls != nullptr; }
  void Run() { if (calls) ++(*calls); }
};
template <class T> class RepeatingCallback {};
template <class T> struct WeakPtr {
  T* ptr = nullptr;
  explicit operator bool() const { return ptr != nullptr; }
};
template <class T> struct WeakPtrFactory {
  T* ptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  WeakPtr<T> GetWeakPtr() { return {ptr}; }
};
}  // namespace base

#include "chrome/browser/ui/zan/zan_remote_win_api.h"

static int g_capture_lost_sid = 0;
static int g_capture_lost_calls = 0;
static void FakeCaptureLost(int sid) {
  ++g_capture_lost_calls;
  g_capture_lost_sid = sid;
}

class ZanRemoteInputViewWin {
 public:
  struct PointerFocus { std::optional<int> pressed; } pointer_focus_;
  int32_t sid_ = 7;
  const ZanRemoteWinApi* api_ = nullptr;
  base::RepeatingClosure wake_;
  bool focus_acquired_for_drag_ = false;
  int release_temp_focus_calls = 0;
  base::WeakPtrFactory<ZanRemoteInputViewWin> weak_factory_{this};
  void ReleaseTemporaryFocus() { ++release_temp_focus_calls; }
  void OnMouseCaptureLost();
};
"""
            + extracted
            + r"""
int main() {
  static_assert(offsetof(ZanRemoteWinApi, report) >
                offsetof(ZanRemoteWinApi, input_capture_lost));
  int wakes = 0;
  ZanRemoteWinApi old_dll = {};
  // Pre-report DLL (272 bytes on x64): struct_size stops before `report`.
  old_dll.struct_size = offsetof(ZanRemoteWinApi, report);
  old_dll.input_capture_lost = FakeCaptureLost;

  ZanRemoteInputViewWin view;
  view.api_ = &old_dll;
  view.wake_.calls = &wakes;
  view.pointer_focus_.pressed = 1;
  view.OnMouseCaptureLost();
  assert(!view.pointer_focus_.pressed.has_value());
  assert(g_capture_lost_calls == 1 && g_capture_lost_sid == 7 && wakes == 1);

  // Full new DLL (sizeof(ZanRemoteWinApi)).
  ZanRemoteWinApi new_dll = old_dll;
  new_dll.struct_size = sizeof(ZanRemoteWinApi);
  view.api_ = &new_dll;
  view.OnMouseCaptureLost();
  assert(g_capture_lost_calls == 2 && wakes == 2);

  // Truncated table before input_capture_lost must NOT invoke callback.
  ZanRemoteWinApi short_dll = old_dll;
  short_dll.struct_size = offsetof(ZanRemoteWinApi, input_capture_lost);
  view.api_ = &short_dll;
  view.OnMouseCaptureLost();
  assert(g_capture_lost_calls == 2 && wakes == 2);
  return 0;
}
"""
        )
        compile_and_run(harness, "win_remote_input_capture_lost_mixed", include_overlay=True)

    def test_production_ime_pre_focus_and_blur_refocus_replay(self):
        def extract_fn(src: str, sig: str) -> str:
            start = src.index(sig)
            end = src.index("\n}\n", start) + 3
            return src[start:end]

        extracted = "\n".join([
            extract_fn(INPUT_VIEW_CC, "bool ZanRemoteInputViewWin::AcquireTemporaryFocus("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::ReleaseTemporaryFocus()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::SetImeState("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::ApplyRemoteImeState("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::OnFocus()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::OnBlur()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::InsertText("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::InsertChar("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::EndInput()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::SendText("),
        ])
        harness = (
            r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace base {
struct RepeatingClosure {
  int* calls = nullptr;
  explicit operator bool() const { return calls != nullptr; }
  void Run() { if (calls) ++(*calls); }
};
template <class T>
struct WeakPtr {
  T* ptr = nullptr;
  explicit operator bool() const { return ptr != nullptr; }
};
template <class T>
struct WeakPtrFactory {
  T* ptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  WeakPtr<T> GetWeakPtr() { return {ptr}; }
};
}  // namespace base

namespace gfx {
struct Point {
  int x_ = 0, y_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
};
}  // namespace gfx

namespace ui {
enum class InsertTextCursorBehavior { kMoveCursorAfterText };
struct KeyEvent {
  char16_t ch = 0;
  bool alt = false, ctrl = false, cmd = false, altgr = false;
  char16_t GetCharacter() const { return ch; }
  bool IsAltDown() const { return alt; }
  bool IsControlDown() const { return ctrl; }
  bool IsCommandDown() const { return cmd; }
  bool IsAltGrDown() const { return altgr; }
};
struct InputMethod {
  void* client = nullptr;
  int set_focus_calls = 0;
  int type_changed_calls = 0;
  int caret_changed_calls = 0;
  int detach_calls = 0;
  void SetFocusedTextInputClient(void* c) { client = c; ++set_focus_calls; }
  void DetachTextInputClient(void* c) { if (client == c) client = nullptr; ++detach_calls; }
  void* GetTextInputClient() const { return client; }
  void OnTextInputTypeChanged(void*) { ++type_changed_calls; }
  void OnCaretBoundsChanged(void*) { ++caret_changed_calls; }
};
}  // namespace ui

namespace views {
struct View;
struct FocusManager {
  View* focused = nullptr;
  int clear_calls = 0;
  int set_calls = 0;
  View* GetFocusedView() const { return focused; }
  void SetFocusedView(View* v);
  void ClearFocus();
};
struct Widget {
  bool active = true;
  FocusManager* fm = nullptr;
  bool IsActive() const { return active; }
  FocusManager* GetFocusManager() const { return fm; }
};
struct View {
  int screen_x = 100, screen_y = 200;
  bool focusable = true;
  Widget* owner_widget = nullptr;
  virtual ~View() = default;
  virtual void OnFocus() {}
  virtual void OnBlur() {}
  bool IsFocusable() const { return focusable; }
  virtual Widget* GetWidget() const { return owner_widget; }
  FocusManager* GetFocusManager() const {
    return GetWidget() ? GetWidget()->GetFocusManager() : nullptr;
  }
  bool HasFocus() const {
    auto* fm = GetFocusManager();
    return fm && fm->GetFocusedView() == this;
  }
  void RequestFocus() {
    if (auto* fm = GetFocusManager()) fm->SetFocusedView(this);
  }
  static void ConvertPointToScreen(const View* v, gfx::Point* p) {
    p->x_ = v->screen_x;
    p->y_ = v->screen_y;
  }
};
inline void FocusManager::SetFocusedView(View* v) {
  ++set_calls;
  if (focused == v) return;
  View* prev = focused;
  focused = v;
  if (prev) prev->OnBlur();
  if (focused) focused->OnFocus();
}
inline void FocusManager::ClearFocus() {
  ++clear_calls;
  View* prev = focused;
  focused = nullptr;
  if (prev) prev->OnBlur();
}
struct ViewTracker {
  View* tracked = nullptr;
  void SetView(View* v) { tracked = v; }
  View* view() const { return tracked; }
};
}  // namespace views

#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"

namespace zan {

static std::vector<std::pair<int, int>> g_focus_events;
static std::vector<std::u16string> g_text_events;
static void (*g_on_focus_hook)(int sid, int focused) = nullptr;

static void FakeInputFocus(int sid, int focused) {
  g_focus_events.push_back({sid, focused});
  if (g_on_focus_hook) g_on_focus_hook(sid, focused);
}
static void FakeInputText(int, int kind, const uint16_t* u, size_t len, int, int) {
  if (kind == 0)
    g_text_events.emplace_back(reinterpret_cast<const char16_t*>(u), len);
}

class ZanRemoteInputViewWin : public views::View {
 public:
  using InsertTextCursorBehavior = ui::InsertTextCursorBehavior;
  struct CachedImeState {
    bool active = false;
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
  };
  int32_t sid_ = 2;
  const ZanRemoteWinApi* api_ = nullptr;
  bool forward_shortcuts_ = false;
  base::RepeatingClosure wake_;
  base::RepeatingClosure blur_;
  base::RepeatingClosure fallback_focus_;
  TextureImeState ime_;
  CachedImeState remote_ime_;
  uint64_t input_generation_ = 0;
  bool focus_acquired_for_ime_ = false;
  bool focus_acquired_for_drag_ = false;
  bool pending_ime_focus_on_activate_ = false;
  views::ViewTracker pre_temp_focus_view_;
  views::Widget* widget_ = nullptr;
  ui::InputMethod* input_method_ = nullptr;
  base::WeakPtrFactory<ZanRemoteInputViewWin> weak_factory_{this};

  views::Widget* GetWidget() const override { return widget_; }
  ui::InputMethod* GetInputMethod() const { return input_method_; }
  bool AcquireTemporaryFocus(bool for_ime);
  void ReleaseTemporaryFocus();
  void SetImeState(bool active, double x, double y, double w, double h);
  void ApplyRemoteImeState(bool notify_input_method);
  void OnFocus() override;
  void OnBlur() override;
  void InsertText(const std::u16string& text, ui::InsertTextCursorBehavior);
  void InsertChar(const ui::KeyEvent& event);
  void ClearCompositionText() {}
  void EndInput();
  void SendText(int kind, const std::u16string& text, int start = 0, int length = 0);
};

"""
            + extracted
            + r"""

static ZanRemoteInputViewWin* g_sync_view = nullptr;

}  // namespace zan

int main() {
  using namespace zan;
  ZanRemoteWinApi api = {};
  api.struct_size = sizeof(api);
  api.input_focus = FakeInputFocus;
  api.input_text_utf16 = FakeInputText;

  views::Widget widget;
  ui::InputMethod im;
  int wakes = 0;
  ZanRemoteInputViewWin view;
  view.api_ = &api;
  view.wake_.calls = &wakes;
  view.widget_ = &widget;
  view.input_method_ = &im;

  // 1. P0 real-machine order: set_ime(active=1) arrives BEFORE OnFocus() (Ctrl+L).
  view.SetImeState(true, 56.0, 51.5, 2.0, 21.0);
  assert(!view.ime_.active && view.remote_ime_.active);
  view.OnFocus();
  assert(view.ime_.focused && view.ime_.active);
  assert(im.GetTextInputClient() == &view);
  assert(im.type_changed_calls == 1 && im.caret_changed_calls == 1);
  assert(view.ime_.caret.x == 156 && view.ime_.caret.y == 252);
  assert(RouteTextureKey('A', 0, view.ime_.active, false, false, 'A').route ==
         TextureKeyRoute::kCharacter);
  ui::KeyEvent ev_a{u'a'};
  view.InsertChar(ev_a);
  view.InsertText(u"\u6d4b\u8bd5", ui::InsertTextCursorBehavior::kMoveCursorAfterText);
  assert(g_text_events.size() == 2 && g_text_events[0] == u"a" &&
         g_text_events[1] == u"\u6d4b\u8bd5");

  // 2. P0 Alt-Tab / focus bounce: OnBlur() -> OnFocus() MUST restore active IME.
  view.OnBlur();
  assert(!view.ime_.focused && !view.ime_.active && view.remote_ime_.active);
  assert(im.GetTextInputClient() == nullptr);
  view.OnFocus();
  assert(view.ime_.focused && view.ime_.active);
  assert(im.GetTextInputClient() == &view);
  assert(im.type_changed_calls == 2 && im.caret_changed_calls == 2);
  view.InsertText(u"ok", ui::InsertTextCursorBehavior::kMoveCursorAfterText);
  assert(g_text_events.size() == 3 && g_text_events[2] == u"ok");

  // 3. set_ime(active=0) arriving while unfocused MUST NOT resurrect stale active IME.
  view.OnBlur();
  view.SetImeState(false, 0, 0, 0, 0);
  assert(!view.remote_ime_.active);
  view.OnFocus();
  assert(view.ime_.focused && !view.ime_.active);
  assert(im.type_changed_calls == 2);
  view.InsertText(u"drop", ui::InsertTextCursorBehavior::kMoveCursorAfterText);
  assert(g_text_events.size() == 3);

  // 4. Synchronous set_ime(active=1) emitted inside api_->input_focus(sid, 1).
  view.OnBlur();
  g_sync_view = &view;
  g_on_focus_hook = [](int, int focused) {
    if (focused && g_sync_view) g_sync_view->SetImeState(true, 10.0, 20.0, 2.0, 18.0);
  };
  view.OnFocus();
  g_on_focus_hook = nullptr;
  assert(view.ime_.focused && view.ime_.active);
  assert(view.ime_.caret.x == 110 && view.ime_.caret.y == 220);
  view.InsertText(u"sync", ui::InsertTextCursorBehavior::kMoveCursorAfterText);
  assert(g_text_events.size() == 4 && g_text_events[3] == u"sync");
  return 0;
}
"""
        )
        compile_and_run(harness, "win_remote_input_ime_replay", include_overlay=True)

    def test_production_chrome_mouse_focus_and_ime_handoff(self):
        def extract_fn(src: str, sig: str) -> str:
            start = src.index(sig)
            end = src.index("\n}\n", start) + 3
            return src[start:end]

        extracted = "\n".join([
            extract_fn(INPUT_VIEW_CC, "bool ZanRemoteInputViewWin::AcquireTemporaryFocus("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::ReleaseTemporaryFocus()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::FocusForTemporaryIme()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::SetImeState("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::ApplyRemoteImeState("),
            extract_fn(INPUT_VIEW_CC, "bool ZanRemoteInputViewWin::OnMousePressed("),
            extract_fn(INPUT_VIEW_CC, "bool ZanRemoteInputViewWin::OnMouseDragged("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::OnMouseReleased("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::OnMouseCaptureLost()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::OnFocus()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::OnBlur()"),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::OnWidgetActivationChanged("),
            extract_fn(INPUT_VIEW_CC, "void ZanRemoteInputViewWin::EndInput()"),
        ])
        harness = (
            r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace base {
struct RepeatingClosure {
  int* calls = nullptr;
  explicit operator bool() const { return calls != nullptr; }
  void Run() { if (calls) ++(*calls); }
};
template <class T>
struct WeakPtr {
  T* ptr = nullptr;
  explicit operator bool() const { return ptr != nullptr; }
};
template <class T>
struct WeakPtrFactory {
  T* ptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  WeakPtr<T> GetWeakPtr() { return {ptr}; }
};
}  // namespace base

namespace gfx {
struct Point {
  int x_ = 0, y_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
};
}  // namespace gfx

namespace ui {
struct MouseEvent {
  int x_ = 12, y_ = 24;
  int x() const { return x_; }
  int y() const { return y_; }
};
struct InputMethod {
  void* client = nullptr;
  int type_changed_calls = 0;
  int caret_changed_calls = 0;
  void SetFocusedTextInputClient(void* c) { client = c; }
  void DetachTextInputClient(void* c) { if (client == c) client = nullptr; }
  void* GetTextInputClient() const { return client; }
  void OnTextInputTypeChanged(void*) { ++type_changed_calls; }
  void OnCaretBoundsChanged(void*) { ++caret_changed_calls; }
};
}  // namespace ui

namespace views {
struct View;
struct FocusManager {
  View* focused = nullptr;
  int clear_calls = 0;
  View* GetFocusedView() const { return focused; }
  void SetFocusedView(View* v);
  void ClearFocus();
};
struct Widget {
  bool active = true;
  FocusManager* fm = nullptr;
  bool IsActive() const { return active; }
  FocusManager* GetFocusManager() const { return fm; }
};
struct View {
  int screen_x = 10, screen_y = 20;
  bool focusable = true;
  Widget* owner_widget = nullptr;
  virtual ~View() = default;
  virtual void OnFocus() {}
  virtual void OnBlur() {}
  bool IsFocusable() const { return focusable; }
  virtual Widget* GetWidget() const { return owner_widget; }
  FocusManager* GetFocusManager() const {
    return GetWidget() ? GetWidget()->GetFocusManager() : nullptr;
  }
  bool HasFocus() const {
    auto* fm = GetFocusManager();
    return fm && fm->GetFocusedView() == this;
  }
  void RequestFocus() {
    if (auto* fm = GetFocusManager()) fm->SetFocusedView(this);
  }
  static void ConvertPointToScreen(const View* v, gfx::Point* p) {
    p->x_ = v->screen_x;
    p->y_ = v->screen_y;
  }
};
inline void FocusManager::SetFocusedView(View* v) {
  if (focused == v) return;
  View* prev = focused;
  focused = v;
  if (prev) prev->OnBlur();
  if (focused) focused->OnFocus();
}
inline void FocusManager::ClearFocus() {
  ++clear_calls;
  View* prev = focused;
  focused = nullptr;
  if (prev) prev->OnBlur();
}
struct ViewTracker {
  View* tracked = nullptr;
  void SetView(View* v) { tracked = v; }
  View* view() const { return tracked; }
};
}  // namespace views

#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"

namespace zan {

static int g_pointer_calls = 0;
static int g_capture_lost_calls = 0;
static int g_focus_on_calls = 0;
static int g_focus_off_calls = 0;
static void FakePointer(int, int, double, double, int, int, double) { ++g_pointer_calls; }
static void FakeCaptureLost(int) { ++g_capture_lost_calls; }
static void FakeFocus(int, int focused) {
  if (focused) ++g_focus_on_calls;
  else ++g_focus_off_calls;
}
static int MapMouseButton(const ui::MouseEvent&) { return 0; }
static int EventMods(const ui::MouseEvent&) { return 0; }
static double NowMs() { return 1.0; }

class ZanRemoteInputViewWin : public views::View {
 public:
  struct CachedImeState {
    bool active = false;
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
  };
  int32_t sid_ = 1;
  const ZanRemoteWinApi* api_ = nullptr;
  bool forward_shortcuts_ = true;
  base::RepeatingClosure wake_;
  base::RepeatingClosure blur_;
  base::RepeatingClosure fallback_focus_;
  TextureImeState ime_;
  CachedImeState remote_ime_;
  uint64_t input_generation_ = 0;
  bool focus_acquired_for_ime_ = false;
  bool focus_acquired_for_drag_ = false;
  bool pending_ime_focus_on_activate_ = false;
  views::ViewTracker pre_temp_focus_view_;
  PopupPointerFocus<bool> pointer_focus_;
  views::Widget* widget_ = nullptr;
  ui::InputMethod* input_method_ = nullptr;
  base::WeakPtrFactory<ZanRemoteInputViewWin> weak_factory_{this};

  views::Widget* GetWidget() const override { return widget_; }
  ui::InputMethod* GetInputMethod() const { return input_method_; }
  bool AcquireTemporaryFocus(bool for_ime);
  void ReleaseTemporaryFocus();
  void FocusForTemporaryIme();
  void SetImeState(bool active, double x, double y, double w, double h);
  void ApplyRemoteImeState(bool notify_input_method);
  bool OnMousePressed(const ui::MouseEvent& event);
  bool OnMouseDragged(const ui::MouseEvent& event);
  void OnMouseReleased(const ui::MouseEvent& event);
  void OnMouseCaptureLost();
  void OnFocus() override;
  void OnBlur() override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active);
  void EndInput();
};

"""
            + extracted
            + r"""
}  // namespace zan

int main() {
  using namespace zan;
  ZanRemoteWinApi api = {};
  api.struct_size = sizeof(api);
  api.input_pointer = FakePointer;
  api.input_focus = FakeFocus;
  api.input_capture_lost = FakeCaptureLost;

  views::FocusManager fm;
  views::Widget browser_widget{true, &fm};
  views::FocusManager other_fm;
  views::Widget other_widget{true, &other_fm};
  ui::InputMethod im;
  views::View web_view;
  web_view.owner_widget = &browser_widget;
  fm.SetFocusedView(&web_view);

  int wakes = 0;
  int fallback_calls = 0;
  ZanRemoteInputViewWin sidebar;
  sidebar.api_ = &api;
  sidebar.forward_shortcuts_ = true;
  sidebar.wake_.calls = &wakes;
  sidebar.fallback_focus_.calls = &fallback_calls;
  sidebar.widget_ = &browser_widget;
  sidebar.input_method_ = &im;

  // 1. Clicking non-input sidebar area (press + release, no drag) MUST NOT steal focus!
  assert(sidebar.OnMousePressed(ui::MouseEvent{}));
  sidebar.OnMouseReleased(ui::MouseEvent{});
  assert(g_pointer_calls == 2);
  assert(fm.GetFocusedView() == &web_view);
  assert(!sidebar.HasFocus());
  assert(g_focus_on_calls == 0);

  // 2. Clicking an overlay surface (forward_shortcuts=false) STILL focuses the overlay!
  views::FocusManager ov_fm;
  views::Widget ov_widget{true, &ov_fm};
  ZanRemoteInputViewWin overlay;
  overlay.sid_ = 2;
  overlay.api_ = &api;
  overlay.forward_shortcuts_ = false;
  overlay.wake_.calls = &wakes;
  overlay.widget_ = &ov_widget;
  overlay.input_method_ = &im;
  assert(overlay.OnMousePressed(ui::MouseEvent{}));
  assert(ov_fm.GetFocusedView() == &overlay && overlay.HasFocus());
  assert(g_focus_on_calls == 1);

  // 3. Inline editable field activates in sidebar -> acquires focus & IME,
  //    then exiting editable field restores focus back to web_view!
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  assert(fm.GetFocusedView() == &sidebar && sidebar.HasFocus());
  assert(sidebar.ime_.focused && sidebar.ime_.active);
  assert(sidebar.focus_acquired_for_ime_);
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fm.GetFocusedView() == &web_view && !sidebar.HasFocus());
  assert(!sidebar.focus_acquired_for_ime_);

  // 4. P1-2 (M5): Edit active -> user clicks webpage (OnBlur, remote_ime_.active still true) ->
  //    (a) background SetImeState(true) tick MUST NOT yank focus away from webpage;
  //    (b) clicking back into sidebar (OnMousePressed while remote_ime_.active) DOES re-acquire focus;
  //    (c) exiting edit (SetImeState(false)) restores webpage!
  views::View find_bar;
  find_bar.owner_widget = &browser_widget;
  fm.SetFocusedView(&web_view);
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  assert(fm.GetFocusedView() == &sidebar && sidebar.focus_acquired_for_ime_);
  fm.SetFocusedView(&find_bar);
  assert(!sidebar.focus_acquired_for_ime_ && sidebar.remote_ime_.active);
  // (a) Background redraw SetImeState(true) must NOT steal focus from find_bar (kills M5!):
  sidebar.SetImeState(true, 18.0, 48.0, 2.0, 18.0);
  assert(fm.GetFocusedView() == &find_bar && !sidebar.HasFocus());
  // (b) Explicit click back into active input DOES re-acquire focus (P1-2):
  assert(sidebar.OnMousePressed(ui::MouseEvent{}));
  assert(fm.GetFocusedView() == &sidebar && sidebar.focus_acquired_for_ime_);
  // (c) Exiting edit restores find_bar:
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fm.GetFocusedView() == &find_bar && !sidebar.HasFocus());

  // 5. P1-2 (M4): SetImeState(true) arriving while browser widget is INACTIVE must NOT
  //    acquire focus immediately; once browser widget activates, OnWidgetActivationChanged
  //    acquires focus automatically!
  fm.SetFocusedView(&web_view);
  browser_widget.active = false;
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  assert(fm.GetFocusedView() == &web_view && !sidebar.HasFocus());
  assert(sidebar.pending_ime_focus_on_activate_);
  browser_widget.active = true;
  sidebar.OnWidgetActivationChanged(&browser_widget, true);
  assert(fm.GetFocusedView() == &sidebar && sidebar.focus_acquired_for_ime_);
  assert(!sidebar.pending_ime_focus_on_activate_);
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fm.GetFocusedView() == &web_view);

  // 6. P1-3: Tab drag -> OnMouseDragged borrows temporary focus so Esc cancels drag,
  //    then OnMouseReleased (and OnMouseCaptureLost) returns focus to web_view!
  fm.SetFocusedView(&web_view);
  assert(sidebar.OnMousePressed(ui::MouseEvent{}));
  assert(fm.GetFocusedView() == &web_view);  // press alone never steals focus
  assert(sidebar.OnMouseDragged(ui::MouseEvent{}));
  assert(fm.GetFocusedView() == &sidebar && sidebar.focus_acquired_for_drag_);
  sidebar.OnMouseReleased(ui::MouseEvent{});
  assert(fm.GetFocusedView() == &web_view && !sidebar.focus_acquired_for_drag_);
  // Same via OnMouseCaptureLost:
  assert(sidebar.OnMousePressed(ui::MouseEvent{}));
  assert(sidebar.OnMouseDragged(ui::MouseEvent{}));
  assert(fm.GetFocusedView() == &sidebar && sidebar.focus_acquired_for_drag_);
  sidebar.OnMouseCaptureLost();
  assert(fm.GetFocusedView() == &web_view && !sidebar.focus_acquired_for_drag_);

  // 7. P2: Right-click menu -> Rename -> FocusForTemporaryIme() -> Enter returns focus to web_view!
  fm.SetFocusedView(&web_view);
  sidebar.FocusForTemporaryIme();
  assert(fm.GetFocusedView() == &sidebar && sidebar.focus_acquired_for_ime_);
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  assert(sidebar.focus_acquired_for_ime_);
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fm.GetFocusedView() == &web_view && !sidebar.focus_acquired_for_ime_);

  // 8. Keyboard navigation (Tab/F6) or UIA kFocus directly focuses sidebar ->
  //    focus_acquired_for_ime_ stays false, so exiting an inline field keeps keyboard focus in sidebar.
  fm.SetFocusedView(&sidebar);
  assert(!sidebar.focus_acquired_for_ime_);
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  assert(!sidebar.focus_acquired_for_ime_);
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fm.GetFocusedView() == &sidebar);

  // 9. P2 + M6: Destroyed / null OR cross-widget pre_temp_focus_view_ invokes fallback_focus_
  //    instead of cross-widget SetFocusedView (CHECK) or leaving window unfocused!
  fm.SetFocusedView(&web_view);
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  assert(fm.GetFocusedView() == &sidebar);
  // (a) Reparented to a different widget (kills M6!):
  views::View foreign_view;
  foreign_view.owner_widget = &other_widget;
  sidebar.pre_temp_focus_view_.SetView(&foreign_view);
  int fb_before = fallback_calls;
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fm.GetFocusedView() != &foreign_view && fallback_calls == fb_before + 1);
  // (b) Null tracker invokes fallback_focus_ when set, and ClearFocus() when unset:
  fm.SetFocusedView(&web_view);
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  sidebar.pre_temp_focus_view_.SetView(nullptr);
  fb_before = fallback_calls;
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fallback_calls == fb_before + 1);
  sidebar.fallback_focus_.calls = nullptr;
  fm.SetFocusedView(&web_view);
  sidebar.SetImeState(true, 16.0, 48.0, 2.0, 18.0);
  sidebar.pre_temp_focus_view_.SetView(nullptr);
  int clears_before = fm.clear_calls;
  sidebar.SetImeState(false, 0.0, 0.0, 0.0, 0.0);
  assert(fm.GetFocusedView() == nullptr && fm.clear_calls == clears_before + 1);
  return 0;
}
"""
        )
        compile_and_run(harness, "win_remote_input_mouse_ime_handoff", include_overlay=True)

    def test_production_overlay_focus_skips_host_request_focus_for_remote(self):
        start = OVERLAY_WIDGET_CC.index("void ZanOverlayWidget::FocusInvarSurface(")
        end = OVERLAY_WIDGET_CC.index("\n}\n", start) + 3
        extracted = OVERLAY_WIDGET_CC[start:end]
        harness = (
            r"""
#include <cassert>
#include <cstdint>
#include <memory>

#define BUILDFLAG(X) 1

namespace base {
template <class T>
struct WeakPtr {
  T* ptr = nullptr;
  explicit operator bool() const { return ptr != nullptr; }
  T* operator->() const { return ptr; }
};
template <class T>
struct WeakPtrFactory {
  T* ptr;
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  WeakPtr<T> GetWeakPtr() { return {ptr}; }
};
class CallbackListSubscription {};
template <class T> class RepeatingCallback {};
}  // namespace base

namespace views {
struct Widget {
  bool active = true;
  bool IsActive() const { return active; }
};
class NativeViewHost {
 public:
  bool focused = false;
  int request_focus_calls = 0;
  bool HasFocus() const { return focused; }
  void RequestFocus() { ++request_focus_calls; focused = true; }
};
}  // namespace views

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"

static int g_platform_focus_calls = 0;
static void* g_platform_focused_nv = nullptr;
void FocusInvarNativeViewPlatform(views::NativeViewHost*, void* nv) {
  ++g_platform_focus_calls;
  g_platform_focused_nv = nv;
}

struct FakeLoader {
  void* nv = nullptr;
  bool is_loaded() const { return true; }
  auto native_view() const { return [this](int32_t) { return nv; }; }
};

class ZanOverlayWidget {
 public:
  bool focusing_invar_surface_ = false;
  bool showing_ = true;
  bool invar_attached_ = true;
  int32_t invar_surface_id_ = 2;
  uint64_t root_revision_ = 1;
  std::unique_ptr<views::Widget> widget_ = std::make_unique<views::Widget>();
  views::NativeViewHost* invar_host_ = nullptr;
  FakeLoader loader_;
  base::WeakPtrFactory<ZanOverlayWidget> weak_factory_{this};

  bool IsShowing() const { return showing_; }
  FakeLoader* SurfaceLoader() { return &loader_; }
  void FocusInvarSurface(bool request_view_focus);
};

using zan::WinNativeSurfaceHandle;
"""
            + extracted
            + r"""
int main() {
  ZanOverlayWidget ov;
  views::NativeViewHost host;
  ov.invar_host_ = &host;

  // Remote tagged handle: must NOT steal focus onto invar_host_, must forward to platform focus.
  void* remote_nv = WinNativeSurfaceHandle::FromRemoteSurfaceId(2).raw_handle();
  ov.loader_.nv = remote_nv;
  ov.FocusInvarSurface(/*request_view_focus=*/true);
  assert(host.request_focus_calls == 0);
  assert(g_platform_focus_calls == 1 && g_platform_focused_nv == remote_nv);

  // Local Win32 HWND: must still call invar_host_->RequestFocus() before platform focus.
  void* local_nv = reinterpret_cast<void*>(uintptr_t{0x00120340u});
  ov.loader_.nv = local_nv;
  ov.FocusInvarSurface(/*request_view_focus=*/true);
  assert(host.request_focus_calls == 1);
  assert(g_platform_focus_calls == 2 && g_platform_focused_nv == local_nv);
  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_overlay_focus_no_bounce",
            include_overlay=True,
            mock_headers={
                "base/callback_list.h": "#pragma once\n",
                "base/functional/callback_forward.h": (
                    "#pragma once\n"
                    "namespace base { class RepeatingClosure {}; }\n"
                ),
            },
        )


if __name__ == "__main__":
    unittest.main()
