#include "chrome/browser/ui/zan/zan_mru_switcher.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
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

namespace zan {
namespace {

bool IsWinControlKeyDown() { return (::GetKeyState(VK_CONTROL) & 0x8000) != 0; }

class WinMruSwitcherMonitor : public ZanMruSwitcherPlatformMonitor,
                              public ui::EventHandler,
                              public aura::WindowObserver {
 public:
  WinMruSwitcherMonitor(const std::vector<views::Widget*>& session_widgets,
                        MruSwitcherMonitorCallbacks callbacks)
      : callbacks_(std::move(callbacks)) {
    for (views::Widget* w : session_widgets) AttachWidget(w);
    modifier_poll_timer_.Start(FROM_HERE, base::Milliseconds(25),
        base::BindRepeating(&WinMruSwitcherMonitor::CheckModifierFallback, base::Unretained(this)));
  }
  ~WinMruSwitcherMonitor() override {
    modifier_poll_timer_.Stop();
    for (aura::Window* w : attached_windows_) { if (w) w->RemovePreTargetHandler(this); }
    attached_windows_.clear();
    window_observations_.RemoveAllObservations();
  }
  void AttachOverlayWidget(views::Widget* overlay_widget) override { AttachWidget(overlay_widget); }

  void OnKeyEvent(ui::KeyEvent* event) override {
    if (!event) return;
    const ui::KeyboardCode code = event->key_code();
    if (event->type() == ui::EventType::kKeyReleased) {
      if ((code == ui::VKEY_CONTROL || code == ui::VKEY_LCONTROL ||
           code == ui::VKEY_RCONTROL) && !IsWinControlKeyDown()) {
        if (callbacks_.on_modifier_released) { auto cb = callbacks_.on_modifier_released; cb.Run(); }
      }
      return;
    }
    if (event->type() != ui::EventType::kKeyPressed) return;
    if (code == ui::VKEY_ESCAPE) {
      event->SetHandled(); event->StopPropagation();
      if (callbacks_.on_cancel) { auto cb = callbacks_.on_cancel; cb.Run(); }
      return;
    }
    if (code == ui::VKEY_TAB) {
      if (event->is_repeat()) { event->SetHandled(); event->StopPropagation(); return; }
      if (!IsWinControlKeyDown() && !event->IsControlDown()) {
        if (callbacks_.on_modifier_released) { auto cb = callbacks_.on_modifier_released; cb.Run(); }
        return;
      }
      event->SetHandled(); event->StopPropagation();
      if (callbacks_.on_step) {
        const bool shift = event->IsShiftDown() || ((::GetKeyState(VK_SHIFT) & 0x8000) != 0);
        auto cb = callbacks_.on_step;
        cb.Run(shift ? MruStepDirection::kBackward : MruStepDirection::kForward);
      }
    }
  }

  void OnWindowDestroying(aura::Window* window) override {
    if (!window) return;
    window->RemovePreTargetHandler(this);
    attached_windows_.erase(std::remove(attached_windows_.begin(), attached_windows_.end(), window),
                            attached_windows_.end());
    if (window_observations_.IsObservingSource(window)) window_observations_.RemoveObservation(window);
  }

 private:
  void AttachWidget(views::Widget* widget) {
    aura::Window* win = widget ? widget->GetNativeWindow() : nullptr;
    if (!win) return;
    if (aura::Window* root = win->GetRootWindow()) win = root;
    if (std::find(attached_windows_.begin(), attached_windows_.end(), win) != attached_windows_.end()) return;
    win->AddPreTargetHandler(this, ui::EventTarget::Priority::kSystem);
    attached_windows_.push_back(win);
    window_observations_.AddObservation(win);
  }
  void CheckModifierFallback() {
    if (!IsWinControlKeyDown() && callbacks_.on_modifier_released) {
      auto cb = callbacks_.on_modifier_released; cb.Run();
    }
  }
  MruSwitcherMonitorCallbacks callbacks_;
  std::vector<aura::Window*> attached_windows_;
  base::ScopedMultiSourceObservation<aura::Window, aura::WindowObserver> window_observations_{this};
  base::RepeatingTimer modifier_poll_timer_;
};
}  // namespace

bool IsMruModifierCurrentlyDownPlatform() { return IsWinControlKeyDown(); }

std::unique_ptr<ZanMruSwitcherPlatformMonitor> CreateMruSwitcherPlatformMonitor(
    const std::vector<views::Widget*>& session_widgets,
    MruSwitcherMonitorCallbacks callbacks) {
  return std::make_unique<WinMruSwitcherMonitor>(session_widgets, std::move(callbacks));
}

}  // namespace zan
