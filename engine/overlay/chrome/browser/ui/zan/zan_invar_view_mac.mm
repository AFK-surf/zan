#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

#include "base/functional/callback.h"
#include "content/public/browser/native_event_processor_mac.h"
#include "content/public/browser/native_event_processor_observer_mac.h"

#include "chrome/browser/ui/zan/zan_invar_clip_mac.h"
#include "chrome/browser/ui/zan/zan_invar_mount.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

class ObservedPopupDispatch final
    : public PopupMouseDispatch,
      public content::NativeEventProcessorObserver {
 public:
  ObservedPopupDispatch() {
    [(id<NativeEventProcessor>)NSApp addNativeEventProcessorObserver:this];
  }
  ~ObservedPopupDispatch() override {
    [(id<NativeEventProcessor>)NSApp removeNativeEventProcessorObserver:this];
  }

  void WillRunNativeEvent(uintptr_t event) override {
    // A nested dispatch supersedes the outer even if its event is identical.
    ReplaceEvent(event);
  }
  void DidRunNativeEvent(uintptr_t event) override {
    if (event == event_)
      ReplaceEvent(0);
  }
  bool RetainForOwner(views::Widget* owner, base::OnceClosure finished) override {
    NSEvent* event = NSApp.currentEvent;
    if (!event || reinterpret_cast<uintptr_t>((__bridge void*)event) != event_ ||
        (event.type != NSEventTypeLeftMouseDown &&
         event.type != NSEventTypeRightMouseDown &&
         event.type != NSEventTypeOtherMouseDown) ||
        !CanFocusPopupWindowPlatform(owner) ||
        event.window != owner->GetNativeWindow().GetNativeNSWindow())
      return false;
    if (!finished_)
      finished_ = std::move(finished);
    return true;
  }

 private:
  void ReplaceEvent(uintptr_t event) {
    event_ = event;
    auto finished = std::move(finished_);
    if (finished)
      std::move(finished).Run();
  }
  uintptr_t event_ = 0;
  base::OnceClosure finished_;
};

}  // namespace

std::unique_ptr<PopupMouseDispatch> ObservePopupMouseDispatch() {
  if (![NSApp conformsToProtocol:@protocol(NativeEventProcessor)])
    return nullptr;
  return std::make_unique<ObservedPopupDispatch>();
}

bool InvarNativeViewHasFocusPlatform(void* native_view) {
  NSView* box = (__bridge NSView*)native_view;
  NSResponder* responder = box.window.firstResponder;
  return box && [responder isKindOfClass:[NSView class]] &&
         [(NSView*)responder isDescendantOf:box];
}

struct ResponderTarget {
  bool sidebar;
  __weak NSView* view;

  static ResponderTarget Current(NSView* box) {
    NSResponder* current = box.window.firstResponder;
    NSView* view = [current isKindOfClass:[NSView class]] ? (NSView*)current : nil;
    return {box.window.isKeyWindow && view && [view isDescendantOf:box], view};
  }
};

// Observe before Invar's mouseDown: can replace the parent's first responder.
// The observer is owned by the attached sidebar view, never by the responder.
class SidebarPointerDispatch final : public content::NativeEventProcessorObserver {
 public:
  explicit SidebarPointerDispatch(NSView* box) : box_(box) {
    [(id<NativeEventProcessor>)NSApp addNativeEventProcessorObserver:this];
  }
  ~SidebarPointerDispatch() {
    [(id<NativeEventProcessor>)NSApp removeNativeEventProcessorObserver:this];
  }
  void WillRunNativeEvent(uintptr_t value) override {
    active_ = 0;
    focus.pressed.reset();
    NSEvent* event = (__bridge NSEvent*)reinterpret_cast<void*>(value);
    NSView* box = box_;
    if (!box || !event || event.window != box.window ||
        (event.type != NSEventTypeLeftMouseDown &&
         event.type != NSEventTypeRightMouseDown &&
         event.type != NSEventTypeOtherMouseDown))
      return;
    NSView* root = box.window.contentView;
    NSView* hit = [root hitTest:[root.superview convertPoint:event.locationInWindow fromView:nil]];
    if ([hit isDescendantOf:box]) {
      active_ = value;
      focus.Begin(ResponderTarget::Current(box));
    }
  }
  void DidRunNativeEvent(uintptr_t value) override {
    if (value == active_) {
      active_ = 0;
      focus.pressed.reset();
    }
  }
  PopupPointerFocus<ResponderTarget> focus;

 private:
  __weak NSView* box_;
  uintptr_t active_ = 0;
};

}  // namespace zan

@interface ZanSidebarInputObserver : NSObject {
 @public
  std::optional<zan::SidebarPointerDispatch> dispatch;
}
@end
@implementation ZanSidebarInputObserver
@end

namespace zan {
namespace {
char kSidebarPointerObserver;

SidebarPointerDispatch* SidebarObserver(NSView* box) {
  ZanSidebarInputObserver* holder = objc_getAssociatedObject(box, &kSidebarPointerObserver);
  return holder ? &*holder->dispatch : nullptr;
}

void ObserveSidebarPointer(NSView* box) {
  if (![NSApp conformsToProtocol:@protocol(NativeEventProcessor)])
    return;
  auto* holder = [[ZanSidebarInputObserver alloc] init];
  holder->dispatch.emplace(box);
  objc_setAssociatedObject(box, &kSidebarPointerObserver, holder, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
}  // namespace

bool PointerStartedInSidebarPlatform(void* native_view, bool keyboard) {
  NSView* box = (__bridge NSView*)native_view;
  auto target = ResponderTarget::Current(box);
  if (keyboard)
    target = {true, box.subviews.lastObject ?: box};
  if (auto* observer = SidebarObserver(box))
    target = observer->focus.Open(target, keyboard);
  return target.sidebar;
}

void NotePopupPointerRequestPlatform(void* native_view) {
  if (auto* observer = SidebarObserver((__bridge NSView*)native_view))
    observer->focus.Request();
}

bool FinishPopupPointerPlatform(void* native_view, bool restore_previous) {
  NSView* box = (__bridge NSView*)native_view;
  if (auto* observer = SidebarObserver(box)) {
    auto previous = std::exchange(observer->focus.open, {});
    NSView* target = previous ? previous->view : nil;
    if (restore_previous) {
      return target && target.window == box.window &&
             (box.window.firstResponder == target || [box.window makeFirstResponder:target]);
    }
  }
  return !restore_previous;
}

void ResetPopupPointerPlatform(void* native_view) {
  if (auto* observer = SidebarObserver((__bridge NSView*)native_view))
    observer->focus = {};
}

bool CanFocusPopupWindowPlatform(views::Widget* widget) {
  NSWindow* window =
      widget ? widget->GetNativeWindow().GetNativeNSWindow() : nil;
  return window && NSApp.active && NSApp.keyWindow == window &&
         !window.attachedSheet && !NSApp.modalWindow;
}

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts,
                                   uint64_t /*vsync_surface_key*/) {
  if (!host || !native_view || !host->GetWidget()) {
    return false;
  }
  NSView* ns_view = (__bridge NSView*)native_view;
  host->Attach(gfx::NativeView(ns_view));
  if (forward_browser_shortcuts)
    ObserveSidebarPointer(ns_view);
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* /*host*/,
                                       void* native_view,
                                       int flyout_top_radius_dip,
                                       int flyout_bottom_radius_dip,
                                       bool flyout_active,
                                       bool /*composited_corners*/,
                                       bool /*force_raise*/,
                                       int /*caption_width_dip*/,
                                       int /*caption_height_dip*/) {
  if (!native_view) {
    return;
  }
  NSView* ns_view = (__bridge NSView*)native_view;
  const int r = flyout_active
                    ? std::max(0, std::max(flyout_top_radius_dip,
                                           flyout_bottom_radius_dip))
                    : 0;
  ZanApplyNativeClip(ns_view, r);
}

namespace {
struct MacViews {
  bool Alive(NSView* view) const { return view.window != nil; }
  NSView* ParentOf(NSView* view) const { return view.superview; }
};
}  // namespace

bool MountPeekRailViewPlatform(views::NativeViewHost* host, void* view) {
  if (!host || !view || !host->GetWidget()) {
    return false;
  }
  // Every release of NativeViewHostMac hides and removes the view it holds:
  // the container, the rail's own.
  NSView* container = [[NSView alloc] initWithFrame:NSZeroRect];
  container.autoresizesSubviews = YES;
  container.wantsLayer = YES;
  NSView* box = (__bridge NSView*)view;
  box.frame = container.bounds;
  box.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  [container addSubview:box];
  host->Attach(gfx::NativeView(container));
  return true;
}

bool PeekRailViewMountedPlatform(views::NativeViewHost* host, void* view) {
  views::Widget* widget = host ? host->GetWidget() : nullptr;
  if (!widget) {
    return false;
  }
  NSView* container = host->native_view().GetNativeNSView();
  return InvarViewMounted((__bridge NSView*)view, container,
                          std::optional<NSView*>(), MacViews()) &&
         InvarViewMounted(container, widget->GetNativeView().GetNativeNSView(),
                          std::optional<NSView*>(container), MacViews());
}

void UnmountPeekRailViewPlatform(views::NativeViewHost* host, void* view) {
  NSView* container = host ? host->native_view().GetNativeNSView() : nil;
  if (view && container &&
      ((__bridge NSView*)view).superview == container) {
    [(__bridge NSView*)view removeFromSuperview];
  }
  if (container) {
    host->Detach();
  }
}

void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view) {
  if (native_view)
    objc_setAssociatedObject((__bridge NSView*)native_view, &kSidebarPointerObserver, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  if (host) {
    host->Detach();
  }
}

void FocusInvarNativeViewPlatform(views::NativeViewHost* /*host*/,
                                  void* native_view) {
  if (!native_view) {
    return;
  }
  NSView* box = (__bridge NSView*)native_view;
  NSView* target = box.subviews.lastObject ?: box;
  if (target.window && target.window.firstResponder != target) {
    [target.window makeFirstResponder:target];
  }
}

}  // namespace zan

@interface ZanOverlayCommandHostView : NSView <NSUserInterfaceValidations> {
 @private
  base::RepeatingCallback<bool(int)> _canExecute;
  base::RepeatingCallback<void(int)> _execute;
}
- (instancetype)initWithFrame:(NSRect)frame
                   canExecute:(base::RepeatingCallback<bool(int)>)canExecute
                      execute:(base::RepeatingCallback<void(int)>)execute;
- (void)clearCallbacks;
- (void)commandDispatch:(id)sender;
- (void)commandDispatchUsingKeyModifiers:(id)sender;
@end

@implementation ZanOverlayCommandHostView

- (instancetype)initWithFrame:(NSRect)frame
                   canExecute:(base::RepeatingCallback<bool(int)>)canExecute
                      execute:(base::RepeatingCallback<void(int)>)execute {
  if ((self = [super initWithFrame:frame])) {
    self.autoresizesSubviews = YES;
    self.wantsLayer = YES;
    _canExecute = std::move(canExecute);
    _execute = std::move(execute);
  }
  return self;
}

- (void)clearCallbacks {
  _canExecute.Reset();
  _execute.Reset();
}

- (BOOL)validateUserInterfaceItem:(id<NSValidatedUserInterfaceItem>)item {
  if (!self.window.isVisible || !self.window.isKeyWindow || !_canExecute) {
    return NO;
  }
  const SEL action = [item action];
  if (action != @selector(commandDispatch:) &&
      action != @selector(commandDispatchUsingKeyModifiers:)) {
    return NO;
  }
  auto canExecute = _canExecute;
  return canExecute.Run(static_cast<int>([item tag])) ? YES : NO;
}

- (void)commandDispatch:(id)sender {
  if (!self.window.isVisible || !self.window.isKeyWindow || !_execute ||
      ![sender respondsToSelector:@selector(tag)]) {
    return;
  }
  const int command_id = static_cast<int>([sender tag]);
  auto execute = _execute;
  execute.Run(command_id);
}

- (void)commandDispatchUsingKeyModifiers:(id)sender {
  [self commandDispatch:sender];
}

@end

namespace zan {

bool MountOverlayViewPlatform(views::NativeViewHost* host,
                              void* native_view,
                              base::RepeatingCallback<bool(int)> can_execute,
                              base::RepeatingCallback<void(int)> execute) {
  if (!host || !native_view || !host->GetWidget()) {
    return false;
  }
  ZanOverlayCommandHostView* container =
      [[ZanOverlayCommandHostView alloc] initWithFrame:NSZeroRect
                                            canExecute:std::move(can_execute)
                                               execute:std::move(execute)];
  NSView* box = (__bridge NSView*)native_view;
  box.frame = container.bounds;
  box.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  [container addSubview:box];
  host->Attach(gfx::NativeView(container));
  return true;
}

void UnmountOverlayViewPlatform(views::NativeViewHost* host,
                                void* native_view) {
  NSView* container = host ? host->native_view().GetNativeNSView() : nil;
  if ([container isKindOfClass:[ZanOverlayCommandHostView class]]) {
    [(ZanOverlayCommandHostView*)container clearCallbacks];
  }
  if (native_view && container &&
      ((__bridge NSView*)native_view).superview == container) {
    [(__bridge NSView*)native_view removeFromSuperview];
  }
  if (container) {
    host->Detach();
  }
}

}  // namespace zan
