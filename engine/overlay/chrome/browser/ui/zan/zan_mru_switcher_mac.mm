#include "chrome/browser/ui/zan/zan_mru_switcher.h"

#import <Cocoa/Cocoa.h>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "base/memory/weak_ptr.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {

constexpr uint16_t kMacKeyCodeTab = 0x30;
constexpr uint16_t kMacKeyCodeEscape = 0x35;

class MacMruSwitcherMonitor : public ZanMruSwitcherPlatformMonitor {
 public:
  MacMruSwitcherMonitor(const std::vector<views::Widget*>& session_widgets,
                        MruSwitcherMonitorCallbacks callbacks)
      : callbacks_(std::move(callbacks)),
        allowed_windows_([NSHashTable weakObjectsHashTable]) {
    for (views::Widget* w : session_widgets) AddWindow(w);
    base::WeakPtr<MacMruSwitcherMonitor> weak = weak_factory_.GetWeakPtr();
    monitor_ = [NSEvent
        addLocalMonitorForEventsMatchingMask:(NSEventMaskFlagsChanged | NSEventMaskKeyDown)
                                     handler:^NSEvent*(NSEvent* event) {
                                       return (weak && event) ? weak->HandleEvent(event) : event;
                                     }];
  }
  ~MacMruSwitcherMonitor() override {
    if (monitor_) { [NSEvent removeMonitor:monitor_]; monitor_ = nil; }
  }
  void AttachOverlayWidget(views::Widget* overlay_widget) override { AddWindow(overlay_widget); }

 private:
  void AddWindow(views::Widget* w) {
    if (!w) return;
    if (NSWindow* ns = w->GetNativeWindow().GetNativeNSWindow()) [allowed_windows_ addObject:ns];
  }

  NSEvent* HandleEvent(NSEvent* event) {
    const NSEventModifierFlags mods = event.modifierFlags;
    const bool ctrl_down = (mods & NSEventModifierFlagControl) != 0;
    if (event.type == NSEventTypeFlagsChanged) {
      if (!ctrl_down && callbacks_.on_modifier_released) { auto cb = callbacks_.on_modifier_released; cb.Run(); }
      return event;
    }
    if (event.type != NSEventTypeKeyDown) return event;
    if (event.window && allowed_windows_.count > 0 && ![allowed_windows_ containsObject:event.window]) return event;
    if (event.keyCode == kMacKeyCodeEscape) {
      if (callbacks_.on_cancel) { auto cb = callbacks_.on_cancel; cb.Run(); }
      return nil;
    }
    if (event.keyCode == kMacKeyCodeTab) {
      if ([event isARepeat]) return nil;
      if (!ctrl_down) {
        if (callbacks_.on_modifier_released) { auto cb = callbacks_.on_modifier_released; cb.Run(); }
        return event;
      }
      if (callbacks_.on_step) {
        auto cb = callbacks_.on_step;
        cb.Run((mods & NSEventModifierFlagShift) ? MruStepDirection::kBackward : MruStepDirection::kForward);
      }
      return nil;
    }
    return event;
  }

  MruSwitcherMonitorCallbacks callbacks_;
  NSHashTable<NSWindow*>* __strong allowed_windows_ = nil;
  id __strong monitor_ = nil;
  base::WeakPtrFactory<MacMruSwitcherMonitor> weak_factory_{this};
};

}  // namespace

bool IsMruModifierCurrentlyDownPlatform() {
  return ([NSEvent modifierFlags] & NSEventModifierFlagControl) != 0;
}

std::unique_ptr<ZanMruSwitcherPlatformMonitor> CreateMruSwitcherPlatformMonitor(
    const std::vector<views::Widget*>& session_widgets,
    MruSwitcherMonitorCallbacks callbacks) {
  return std::make_unique<MacMruSwitcherMonitor>(session_widgets, std::move(callbacks));
}

}  // namespace zan
