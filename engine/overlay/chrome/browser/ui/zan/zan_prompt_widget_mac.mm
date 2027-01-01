#include "chrome/browser/ui/zan/zan_prompt_widget.h"

#import <Cocoa/Cocoa.h>

#include <utility>

#include "base/time/time.h"
#include "content/public/browser/native_event_processor_mac.h"
#include "content/public/browser/native_event_processor_observer_mac.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {

// S6 (macOS): Observes AppKit mouse/key events targeting the prompt NSWindow.
class MacPromptOsInputObserver final
    : public PromptOsInputObserver,
      public content::NativeEventProcessorObserver {
 public:
  MacPromptOsInputObserver(
      NSWindow* window,
      base::RepeatingCallback<void(int64_t, bool, bool)> on_input)
      : window_(window), on_input_(std::move(on_input)) {
    if (window_ &&
        [NSApp conformsToProtocol:@protocol(NativeEventProcessor)]) {
      [(id<NativeEventProcessor>)NSApp addNativeEventProcessorObserver:this];
      registered_ = true;
    }
  }
  ~MacPromptOsInputObserver() override {
    if (registered_) {
      [(id<NativeEventProcessor>)NSApp removeNativeEventProcessorObserver:this];
    }
  }

  void WillRunNativeEvent(uintptr_t value) override {
    NSWindow* target = window_;
    NSEvent* event = (__bridge NSEvent*)reinterpret_cast<void*>(value);
    if (!target || !on_input_ || !event || event.window != target) return;
    const NSEventType type = event.type;
    const bool is_ptr = (type == NSEventTypeLeftMouseDown ||
                         type == NSEventTypeLeftMouseUp);
    const bool is_key = (type == NSEventTypeKeyDown);
    if (!is_ptr && !is_key) return;
    on_input_.Run(base::TimeTicks::Now().since_origin().InMicroseconds(),
                  is_key, is_key && event.isARepeat);
  }
  void DidRunNativeEvent(uintptr_t) override {}

 private:
  __weak NSWindow* window_ = nil;
  base::RepeatingCallback<void(int64_t, bool, bool)> on_input_;
  bool registered_ = false;
};

}  // namespace

std::unique_ptr<PromptOsInputObserver> CreateMacPromptOsInputObserver(
    views::Widget* widget,
    base::RepeatingCallback<void(int64_t, bool, bool)> on_input) {
  NSWindow* ns_window =
      widget ? widget->GetNativeWindow().GetNativeNSWindow() : nil;
  return ns_window ? std::make_unique<MacPromptOsInputObserver>(
                         ns_window, std::move(on_input))
                   : nullptr;
}

}  // namespace zan
