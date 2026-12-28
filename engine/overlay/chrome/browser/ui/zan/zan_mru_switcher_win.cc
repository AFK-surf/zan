#include "chrome/browser/ui/zan/zan_mru_switcher.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/scoped_multi_source_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "ui/aura/window.h"
#include "ui/aura/window_observer.h"
#include "ui/events/event.h"
#include "ui/events/event_handler.h"
#include "ui/events/event_target.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/events/types/event_type.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {
namespace {

bool IsWinControlKeyDown() { return (::GetKeyState(VK_CONTROL) & 0x8000) != 0; }
bool IsWinShiftKeyDown() { return (::GetKeyState(VK_SHIFT) & 0x8000) != 0; }

class WinMruSwitcherMonitor;
thread_local WinMruSwitcherMonitor* g_active_win_mru_monitor = nullptr;

class WinMruSwitcherMonitor : public ZanMruSwitcherPlatformMonitor,
                              public ui::EventHandler,
                              public aura::WindowObserver {
 public:
  WinMruSwitcherMonitor(const std::vector<views::Widget*>& session_widgets,
                        MruSwitcherMonitorCallbacks callbacks)
      : callbacks_(std::move(callbacks)) {
    for (views::Widget* w : session_widgets) AttachWidget(w);
    g_active_win_mru_monitor = this;
    // INFRA-WORKAROUND(invar): On Windows, when focus is inside an Invar native
    // Win32 child HWND, keyboard messages bypass aura::Window::PreTargetHandler,
    // so a thread-local WH_GETMESSAGE hook is required to intercept Ctrl+Tab,
    // Esc, and Ctrl key-up across session windows. Retire once the Invar Win32
    // host layer exposes a unified shortcut and modifier-release forwarding
    // callback.
    get_msg_hook_ = ::SetWindowsHookExW(
        WH_GETMESSAGE, &WinMruSwitcherMonitor::GetMsgProc, nullptr,
        ::GetCurrentThreadId());
    modifier_poll_timer_.Start(
        FROM_HERE, base::Milliseconds(25),
        base::BindRepeating(&WinMruSwitcherMonitor::CheckModifierFallback,
                            base::Unretained(this)));
  }
  ~WinMruSwitcherMonitor() override {
    if (get_msg_hook_) {
      ::UnhookWindowsHookEx(get_msg_hook_);
      get_msg_hook_ = nullptr;
    }
    if (g_active_win_mru_monitor == this) {
      g_active_win_mru_monitor = nullptr;
    }
    modifier_poll_timer_.Stop();
    for (aura::Window* w : attached_windows_) {
      if (w) w->RemovePreTargetHandler(this);
    }
    attached_windows_.clear();
    window_hwnds_.clear();
    allowed_root_hwnds_.clear();
    window_observations_.RemoveAllObservations();
  }
  void AttachOverlayWidget(views::Widget* overlay_widget) override {
    AttachWidget(overlay_widget);
  }

  void OnKeyEvent(ui::KeyEvent* event) override {
    if (!event) return;
    const ui::KeyboardCode code = event->key_code();
    if (event->type() == ui::EventType::kKeyReleased) {
      if ((code == ui::VKEY_CONTROL || code == ui::VKEY_LCONTROL ||
           code == ui::VKEY_RCONTROL) &&
          !IsWinControlKeyDown()) {
        if (callbacks_.on_modifier_released) {
          auto cb = callbacks_.on_modifier_released;
          cb.Run();
        }
      }
      return;
    }
    if (event->type() != ui::EventType::kKeyPressed) return;
    if (code == ui::VKEY_ESCAPE) {
      event->SetHandled();
      event->StopPropagation();
      if (callbacks_.on_cancel) {
        auto cb = callbacks_.on_cancel;
        cb.Run();
      }
      return;
    }
    if (code == ui::VKEY_TAB) {
      if (event->is_repeat()) {
        event->SetHandled();
        event->StopPropagation();
        return;
      }
      if (!IsWinControlKeyDown() && !event->IsControlDown()) {
        if (callbacks_.on_modifier_released) {
          auto cb = callbacks_.on_modifier_released;
          cb.Run();
        }
        return;
      }
      event->SetHandled();
      event->StopPropagation();
      if (callbacks_.on_step) {
        const bool shift = event->IsShiftDown() || IsWinShiftKeyDown();
        auto cb = callbacks_.on_step;
        cb.Run(shift ? MruStepDirection::kBackward
                     : MruStepDirection::kForward);
      }
    }
  }

  void OnWindowDestroying(aura::Window* window) override {
    if (!window) return;
    window->RemovePreTargetHandler(this);
    attached_windows_.erase(
        std::remove(attached_windows_.begin(), attached_windows_.end(), window),
        attached_windows_.end());
    HWND removed_hwnd = nullptr;
    for (auto it = window_hwnds_.begin(); it != window_hwnds_.end(); ++it) {
      if (it->first == window) {
        removed_hwnd = it->second;
        window_hwnds_.erase(it);
        break;
      }
    }
    if (removed_hwnd) {
      const bool still_referenced = std::any_of(
          window_hwnds_.begin(), window_hwnds_.end(),
          [removed_hwnd](const auto& p) { return p.second == removed_hwnd; });
      if (!still_referenced) {
        allowed_root_hwnds_.erase(
            std::remove(allowed_root_hwnds_.begin(), allowed_root_hwnds_.end(),
                        removed_hwnd),
            allowed_root_hwnds_.end());
      }
    }
    if (window_observations_.IsObservingSource(window)) {
      window_observations_.RemoveObservation(window);
    }
  }

 private:
  static LRESULT CALLBACK GetMsgProc(int code, WPARAM wparam, LPARAM lparam) {
    WinMruSwitcherMonitor* self = g_active_win_mru_monitor;
    HHOOK hook = self ? self->get_msg_hook_ : nullptr;
    if (code == HC_ACTION && wparam == PM_REMOVE && self && lparam != 0) {
      MSG* msg = reinterpret_cast<MSG*>(lparam);
      if (msg) self->HandleQueuedMessage(msg);
    }
    return ::CallNextHookEx(hook, code, wparam, lparam);
  }

  void HandleQueuedMessage(MSG* msg) {
    HWND root = msg->hwnd ? ::GetAncestor(msg->hwnd, GA_ROOT) : nullptr;
    const bool hwnd_in_session =
        root != nullptr &&
        std::find(allowed_root_hwnds_.begin(), allowed_root_hwnds_.end(),
                  root) != allowed_root_hwnds_.end();

    WinMruKeyMessage key_msg;
    key_msg.message = static_cast<uint32_t>(msg->message);
    key_msg.vk = static_cast<uint32_t>(msg->wParam);
    key_msg.lparam = static_cast<int64_t>(msg->lParam);
    key_msg.ctrl_down = IsWinControlKeyDown();
    key_msg.shift_down = IsWinShiftKeyDown();
    key_msg.hwnd_in_session = hwnd_in_session;

    const WinMruKeyAction action = ClassifyWinMruKeyMessage(key_msg);
    if (ShouldConsumeWinMruKeyAction(action)) {
      // Clear before invoking callbacks so neither PreTargetHandler nor native
      // child HWNDs see the key, and `this` may be destroyed synchronously.
      msg->message = WM_NULL;
    }

    switch (action) {
      case WinMruKeyAction::kStepForward:
        if (callbacks_.on_step) {
          auto cb = callbacks_.on_step;
          cb.Run(MruStepDirection::kForward);
        }
        break;
      case WinMruKeyAction::kStepBackward:
        if (callbacks_.on_step) {
          auto cb = callbacks_.on_step;
          cb.Run(MruStepDirection::kBackward);
        }
        break;
      case WinMruKeyAction::kCancel:
        if (callbacks_.on_cancel) {
          auto cb = callbacks_.on_cancel;
          cb.Run();
        }
        break;
      case WinMruKeyAction::kCommitModifierReleased:
        if (callbacks_.on_modifier_released) {
          auto cb = callbacks_.on_modifier_released;
          cb.Run();
        }
        break;
      case WinMruKeyAction::kIgnore:
      case WinMruKeyAction::kConsumeNoop:
        break;
    }
  }

  void AttachWidget(views::Widget* widget) {
    if (!widget) return;
    HWND hwnd = views::HWNDForWidget(widget);
    HWND root_hwnd = hwnd ? ::GetAncestor(hwnd, GA_ROOT) : nullptr;
    if (!root_hwnd) root_hwnd = hwnd;
    if (root_hwnd &&
        std::find(allowed_root_hwnds_.begin(), allowed_root_hwnds_.end(),
                  root_hwnd) == allowed_root_hwnds_.end()) {
      allowed_root_hwnds_.push_back(root_hwnd);
    }

    aura::Window* win = widget->GetNativeWindow();
    if (!win) return;
    if (aura::Window* root = win->GetRootWindow()) win = root;
    if (std::find(attached_windows_.begin(), attached_windows_.end(), win) !=
        attached_windows_.end()) {
      return;
    }
    win->AddPreTargetHandler(this, ui::EventTarget::Priority::kSystem);
    attached_windows_.push_back(win);
    if (root_hwnd) {
      window_hwnds_.emplace_back(win, root_hwnd);
    }
    window_observations_.AddObservation(win);
  }
  void CheckModifierFallback() {
    if (!IsWinControlKeyDown() && callbacks_.on_modifier_released) {
      auto cb = callbacks_.on_modifier_released;
      cb.Run();
    }
  }
  MruSwitcherMonitorCallbacks callbacks_;
  HHOOK get_msg_hook_ = nullptr;
  std::vector<aura::Window*> attached_windows_;
  std::vector<std::pair<aura::Window*, HWND>> window_hwnds_;
  std::vector<HWND> allowed_root_hwnds_;
  base::ScopedMultiSourceObservation<aura::Window, aura::WindowObserver>
      window_observations_{this};
  base::RepeatingTimer modifier_poll_timer_;
};
}  // namespace

bool IsMruModifierCurrentlyDownPlatform() { return IsWinControlKeyDown(); }

std::unique_ptr<ZanMruSwitcherPlatformMonitor> CreateMruSwitcherPlatformMonitor(
    const std::vector<views::Widget*>& session_widgets,
    MruSwitcherMonitorCallbacks callbacks) {
  return std::make_unique<WinMruSwitcherMonitor>(session_widgets,
                                                 std::move(callbacks));
}

}  // namespace zan
