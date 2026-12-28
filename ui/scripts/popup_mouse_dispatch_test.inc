// Shipping Chromium event observer and AppKit tracking queue.
// No event is delivered to a system window or web renderer.
#import <Cocoa/Cocoa.h>
#include <cassert>
#include <future>
#include <memory>
#include <utility>

namespace base {
struct OnceClosure {
  std::packaged_task<void()> task;
  OnceClosure() = default;
  template<class F> OnceClosure(F f) : task(std::move(f)) {}
  explicit operator bool() const { return task.valid(); }
  void Run() && { std::move(task)(); }
};
}
namespace content {
struct NativeEventProcessorObserver {
  virtual void WillRunNativeEvent(uintptr_t) = 0;
  virtual void DidRunNativeEvent(uintptr_t) = 0;
};
}
@protocol NativeEventProcessor
- (void)addNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)obs;
- (void)removeNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)obs;
@end
@interface DispatchApp : NSApplication <NativeEventProcessor>
@property(nonatomic, strong) NSEvent* testEvent;
@property(nonatomic) content::NativeEventProcessorObserver* observer;
@end
@implementation DispatchApp
- (NSEvent*)currentEvent { return self.testEvent; }
- (void)addNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)obs {
  assert(!_observer); _observer = obs;
}
- (void)removeNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)obs {
  assert(_observer == obs); _observer = nullptr;
}
@end

namespace zan {
namespace views {
struct Widget {
  NSWindow* window;
  bool may_focus;
  Widget& GetNativeWindow() { return *this; }
  NSWindow* GetNativeNSWindow() { return window; }
};
}
bool CanFocusPopupWindowPlatform(views::Widget* w) { return w && w->may_focus; }
#include "popup_dispatch_interface.inc"
#include "dispatch.inc"
}

int main() {
  @autoreleasepool {
    auto* app = (DispatchApp*)[DispatchApp sharedApplication];
    NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,100,80)
        styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    auto mouse = [&](NSEventType type, NSInteger number) {
      return [NSEvent mouseEventWithType:type location:NSMakePoint(10,10) modifierFlags:0
          timestamp:1 windowNumber:window.windowNumber context:nil eventNumber:number
          clickCount:1 pressure:0.5];
    };
    NSEvent* down = mouse(NSEventTypeLeftMouseDown,17);
    NSEvent* second = mouse(NSEventTypeLeftMouseDown,4242);
    NSEvent* up = mouse(NSEventTypeLeftMouseUp,17);
    auto id_of = [](NSEvent* e) { return reinterpret_cast<uintptr_t>((__bridge void*)e); };
    zan::views::Widget target{window,true}, other{nil,true};
    for (int scenario=0; scenario<5; ++scenario) {
      int ended=0;
      auto tracker = zan::ObservePopupMouseDispatch();
      assert(tracker && app.observer);
      app.testEvent=down;
      assert(!tracker->RetainForOwner(&target,[&] { ++ended; }));
      app.observer->WillRunNativeEvent(id_of(second));
      assert(!tracker->RetainForOwner(&target,[&] { ++ended; }));
      app.observer->WillRunNativeEvent(id_of(up)); app.testEvent=up;
      assert(!tracker->RetainForOwner(&target,[&] { ++ended; }));
      app.observer->WillRunNativeEvent(id_of(down)); app.testEvent=down;
      assert(!tracker->RetainForOwner(&other,[&] { ++ended; }));
      target.may_focus=false;
      assert(!tracker->RetainForOwner(&target,[&] { ++ended; }));
      target.may_focus=true;
      // Locally constructed input is eligible when the exact object is dispatched.
      assert(tracker->RetainForOwner(&target,[&] { ++ended; }));
      app.observer->DidRunNativeEvent(id_of(second)); assert(!ended);
      if (scenario==0) app.observer->DidRunNativeEvent(id_of(down));
      if (scenario==1) app.observer->WillRunNativeEvent(id_of(second));
      if (scenario==2) {
        [app postEvent:second atStart:YES];
        auto read = [&](BOOL dequeue) {
          return [app nextEventMatchingMask:NSEventMaskLeftMouseDown
              untilDate:[NSDate dateWithTimeIntervalSinceNow:1]
              inMode:NSEventTrackingRunLoopMode dequeue:dequeue];
        };
        assert(read(NO).eventNumber==4242 && !ended);
        NSEvent* nested = read(YES);
        assert(nested.eventNumber==4242 && !ended);
        app.testEvent=nested;
        assert(!tracker->RetainForOwner(&target,[&] { ++ended; }));
        app.observer->DidRunNativeEvent(id_of(down));
        assert(ended==1);
      }
      if (scenario==3) app.observer->WillRunNativeEvent(id_of(down));
      assert(ended==(scenario==4 ? 0 : 1));
      tracker.reset(); assert(!app.observer);
    }
  }
}
