#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "base/functional/callback.h"
#include "base/no_destructor.h"
#include "content/public/browser/native_event_processor_mac.h"
#include "content/public/browser/native_event_processor_observer_mac.h"

#include "chrome/browser/ui/zan/zan_download_drag_platform.h"
#include "chrome/browser/ui/zan/zan_invar_clip_mac.h"
#include "chrome/browser/ui/zan/zan_invar_mount.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_mac_hidden_pointer_drag.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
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
    __weak NSView* weak_box = box_;
    resign_observer_ = [[NSNotificationCenter defaultCenter]
        addObserverForName:NSWindowDidResignKeyNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification* note) {
                  NSView* current_box = weak_box;
                  if (!current_box || !note.object ||
                      note.object == current_box.window) {
                    NotifyPointerGesture(NO);
                  }
                }];
  }
  ~SidebarPointerDispatch() {
    if (resign_observer_) {
      [[NSNotificationCenter defaultCenter] removeObserver:resign_observer_];
      resign_observer_ = nil;
    }
    NotifyPointerGesture(NO);
    pointer_gesture_cb_ = nil;
    hidden_drag_.Reset();
    [(id<NativeEventProcessor>)NSApp removeNativeEventProcessorObserver:this];
  }
  void SetPointerGestureCallback(void (^cb)(BOOL)) {
    pointer_gesture_cb_ = [cb copy];
  }
  void WillRunNativeEvent(uintptr_t value) override {
    active_ = 0;
    focus.pressed.reset();
    NSEvent* event = (__bridge NSEvent*)reinterpret_cast<void*>(value);
    NSView* box = box_;
    if (!event)
      return;
    if (event.type == NSEventTypeLeftMouseDown) {
      NotifyPointerGesture(YES);
    } else if (event.type == NSEventTypeLeftMouseUp ||
               event.type == NSEventTypeRightMouseDown ||
               event.type == NSEventTypeOtherMouseDown) {
      NotifyPointerGesture(NO);
    }
    hidden_drag_.WillRunNativeEvent(box, event);
    if (!box || event.window != box.window ||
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
  void NotifyPointerGesture(BOOL left_down) {
    if (pointer_gesture_cb_) {
      void (^cb)(BOOL) = pointer_gesture_cb_;
      cb(left_down);
    }
  }
  __weak NSView* box_;
  uintptr_t active_ = 0;
  MacHiddenPointerDragRelay hidden_drag_;
  void (^pointer_gesture_cb_)(BOOL) = nil;
  id resign_observer_ = nil;
};

}  // namespace zan

@interface ZanSidebarInputObserver : NSObject {
 @public
  std::optional<zan::SidebarPointerDispatch> dispatch;
}
@end
@implementation ZanSidebarInputObserver
@end

@interface ZanSidebarPassthroughBoxView : NSView
@property(nonatomic) int shadowRoomDip;
@property(nonatomic) BOOL visualRightSide;
@end

@implementation ZanSidebarPassthroughBoxView

- (NSView*)hitTest:(NSPoint)p {
  if (_shadowRoomDip > 0) {
    const NSPoint local = [self convertPoint:p fromView:self.superview];
    const int w = static_cast<int>(std::lround(self.bounds.size.width));
    const int lx = static_cast<int>(std::floor(local.x));
    if (!zan::DoesRectIntersectRailInPlaceCardBand(
            lx, 1, w, _visualRightSide != NO, _shadowRoomDip)) {
      return nil;
    }
  }
  NSView* hit = [super hitTest:p];
  return hit == self ? nil : hit;
}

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

void SetInvarPointerGestureCallbackPlatform(
    void* native_view,
    base::RepeatingCallback<void(bool left_down)> callback) {
  if (auto* observer = SidebarObserver((__bridge NSView*)native_view)) {
    if (callback) {
      __block base::RepeatingCallback<void(bool)> cb = std::move(callback);
      observer->SetPointerGestureCallback(^(BOOL left_down) {
        cb.Run(left_down != NO);
      });
    } else {
      observer->SetPointerGestureCallback(nil);
    }
  }
}

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts,
                                   uint64_t /*vsync_surface_key*/,
                                   bool wrap_shadow_room_passthrough) {
  if (!host || !native_view || !host->GetWidget()) {
    return false;
  }
  NSView* ns_view = (__bridge NSView*)native_view;
  if (wrap_shadow_room_passthrough) {
    ZanSidebarPassthroughBoxView* container =
        [[ZanSidebarPassthroughBoxView alloc] initWithFrame:NSZeroRect];
    container.autoresizesSubviews = YES;
    container.wantsLayer = YES;
    ns_view.frame = container.bounds;
    ns_view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [container addSubview:ns_view];
    host->Attach(gfx::NativeView(container));
  } else {
    host->Attach(gfx::NativeView(ns_view));
  }
  if (forward_browser_shortcuts) {
    ObserveSidebarPointer(ns_view);
  }
  return true;
}

void SetSidebarShadowRoomPassthroughPlatform(views::NativeViewHost* host,
                                             int shadow_room_dip,
                                             bool visual_right_side) {
  if (!host || !host->native_view()) {
    return;
  }
  NSView* attached = host->native_view().GetNativeNSView();
  if (!attached ||
      ![attached isKindOfClass:[ZanSidebarPassthroughBoxView class]]) {
    return;
  }
  ZanSidebarPassthroughBoxView* container =
      static_cast<ZanSidebarPassthroughBoxView*>(attached);
  container.shadowRoomDip = shadow_room_dip > 0 ? shadow_room_dip : 0;
  container.visualRightSide = visual_right_side ? YES : NO;
}

void SetWindowUnseenPlatform(views::Widget* widget, bool unseen) {
  NSWindow* window =
      widget ? widget->GetNativeWindow().GetNativeNSWindow() : nil;
  // (the widget keeps the opacity it was given: the window's own alpha does
  // not outlast its being shown)
  if (widget)
    widget->SetOpacity(unseen ? 0.f : 1.f);
  window.ignoresMouseEvents = unseen;
}

void SetOverlayFrameCloakedPlatform(views::Widget* widget, bool cloaked) {
  if (widget)
    widget->SetOpacity(cloaked ? 0.f : 1.f);
}

void SetUnderDockShadePlatform(int x,
                               int y,
                               int width,
                               int height,
                               int rgb,
                               double alpha) {
  static NSWindow* shade = nil;
  if (width <= 0 || height <= 0 || alpha <= 0.0) {
    [shade orderOut:nil];
    shade = nil;
    return;
  }
  if (!shade) {
    shade = [[NSWindow alloc] initWithContentRect:NSZeroRect
                                        styleMask:NSWindowStyleMaskBorderless
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
    shade.releasedWhenClosed = NO;
    shade.opaque = NO;
    shade.hasShadow = NO;
    shade.backgroundColor = NSColor.clearColor;
    shade.ignoresMouseEvents = YES;
    shade.level = kCGDockWindowLevel - 1;
    shade.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                               NSWindowCollectionBehaviorStationary |
                               NSWindowCollectionBehaviorIgnoresCycle;
    // Whole in the middle, thinning out to nothing at either side.
    CAGradientLayer* body = [CAGradientLayer layer];
    NSColor* ink = [NSColor colorWithSRGBRed:((rgb >> 16) & 0xFF) / 255.0
                                       green:((rgb >> 8) & 0xFF) / 255.0
                                        blue:(rgb & 0xFF) / 255.0
                                       alpha:1.0];
    CGColorRef none = [ink colorWithAlphaComponent:0.0].CGColor;
    body.colors = @[ (__bridge id)none, (__bridge id)ink.CGColor,
                     (__bridge id)ink.CGColor, (__bridge id)none ];
    body.locations = @[ @0.0, @0.16, @0.84, @1.0 ];
    body.startPoint = CGPointMake(0.0, 0.5);
    body.endPoint = CGPointMake(1.0, 0.5);
    body.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
    shade.contentView.wantsLayer = YES;
    body.frame = shade.contentView.layer.bounds;
    [shade.contentView.layer addSublayer:body];
  }
  // (AppKit measures up from the foot of the first screen)
  const CGFloat top = NSScreen.screens.firstObject.frame.size.height;
  [shade setFrame:NSMakeRect(x, top - y - height, width, height) display:YES];
  shade.alphaValue = alpha;
  [shade orderFront:nil];
}

namespace {
std::map<uintptr_t, NSTimer* __strong>& PointerGates() {
  static base::NoDestructor<std::map<uintptr_t, NSTimer* __strong>> kMap;
  return *kMap;
}
}  // namespace

bool SetWindowPointerGatePlatform(views::Widget* widget,
                                  void* native_view,
                                  int x,
                                  int y,
                                  int width,
                                  int height) {
  NSWindow* window =
      widget ? widget->GetNativeWindow().GetNativeNSWindow() : nil;
  const bool clearing = width <= 0 || height <= 0;
  if (!window)
    return clearing;

  auto& gates = PointerGates();
  const uintptr_t key = reinterpret_cast<uintptr_t>((__bridge void*)window);
  if (auto it = gates.find(key); it != gates.end()) {
    [it->second invalidate];
    gates.erase(it);
  }
  if (clearing) {
    window.ignoresMouseEvents = NO;
    return true;
  }
  NSScreen* primary = NSScreen.screens.firstObject;
  if (!primary) {
    window.ignoresMouseEvents = NO;
    return false;
  }
  // (AppKit measures up from the foot of the primary screen)
  const CGFloat top = NSMaxY(primary.frame);
  const NSRect gate = NSMakeRect(x, top - (y + height), width, height);
  __weak NSWindow* weak_window = window;
  __weak NSView* weak_view = (__bridge NSView*)native_view;
  __block NSPoint last = NSMakePoint(-1, -1);
  // A window that lets the pointer through hears nothing of it, so where the
  // pointer is gets read each frame instead of waited for.
  void (^update)(NSTimer*) = ^(NSTimer* timer) {
    NSWindow* w = weak_window;
    if (!w) {
      [timer invalidate];
      auto& map = PointerGates();
      if (auto it = map.find(key); it != map.end() && it->second == timer)
        map.erase(it);
      return;
    }
    const NSPoint at = NSEvent.mouseLocation;
    const bool inside = NSPointInRect(at, gate);
    // A press that began on either side of the gate ends on that side.
    if (!NSEvent.pressedMouseButtons)
      w.ignoresMouseEvents = !inside;
    NSView* view = weak_view;
    if (inside || !view || NSEqualPoints(at, last))
      return;
    last = at;
    NSEvent* moved =
        [NSEvent mouseEventWithType:NSEventTypeMouseMoved
                           location:[w convertPointFromScreen:at]
                      modifierFlags:0
                          timestamp:NSProcessInfo.processInfo.systemUptime
                       windowNumber:w.windowNumber
                            context:nil
                        eventNumber:0
                         clickCount:0
                           pressure:0];
    // (`native_view` holds the view that takes the pointer)
    NSView* hit = [w.contentView.superview hitTest:moved.locationInWindow];
    if (hit && [hit isDescendantOf:view]) {
      // INFRA-WORKAROUND(invar): Invar's remote input view drops every move
      // while its window ignores mouse events, and has no way to say "let
      // presses through here but keep telling me where the pointer is". Until
      // Invar has a pointer-through region for a window (or reports the
      // pointer's place on the screen), the window takes the pointer for the
      // length of this one call.
      const BOOL through = w.ignoresMouseEvents;
      w.ignoresMouseEvents = NO;
      [hit mouseMoved:moved];
      w.ignoresMouseEvents = through;
    }
  };
  NSTimer* timer = [NSTimer timerWithTimeInterval:1.0 / 60.0
                                          repeats:YES
                                            block:update];
  if (!timer) {
    window.ignoresMouseEvents = NO;
    return false;
  }
  gates[key] = timer;
  [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
  update(timer);
  return true;
}

namespace {

// Lays, moves or (`width` 0) lets go of the one sheet of glass named `sheet_id`
// in `content`, under everything the window draws and over `below`, if any.
NSView* SyncGlassSheet(NSView* content,
                       NSString* sheet_id,
                       NSView* below,
                       int x,
                       int y,
                       int width,
                       int height,
                       int radius,
                       bool dark,
                       double alpha) {
  NSView* glass = nil;
  for (NSView* v in content.subviews) {
    if ([v.identifier isEqualToString:sheet_id]) {
      glass = v;
      break;
    }
  }
  if (width <= 0 || height <= 0) {
    [glass removeFromSuperview];
    return nil;
  }
  // The system's glass where it has it (macOS 26; reached by name, the
  // build's SDK may be older), its frosted material before that. Either way
  // under everything the window draws, so the pointer never finds it.
  Class system_glass = NSClassFromString(@"NSGlassEffectView");
  if (!glass) {
    if (system_glass) {
      glass = [[system_glass alloc] initWithFrame:NSZeroRect];
      // (NSGlassEffectViewStyleRegular: it blurs what is behind it)
      [glass setValue:@0 forKey:@"style"];
    } else {
      NSVisualEffectView* frost =
          [[NSVisualEffectView alloc] initWithFrame:NSZeroRect];
      frost.blendingMode = NSVisualEffectBlendingModeBehindWindow;
      frost.material = NSVisualEffectMaterialPopover;
      frost.state = NSVisualEffectStateActive;
      glass = frost;
    }
    glass.identifier = sheet_id;
    glass.autoresizingMask = NSViewNotSizable;
    [content addSubview:glass
             positioned:below ? NSWindowAbove : NSWindowBelow
             relativeTo:below];
  }
  // (as the scene over it is drawn, whatever the system is)
  NSAppearanceName look = dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua;
  if (![glass.appearance.name isEqualToString:look])
    glass.appearance = [NSAppearance appearanceNamed:look];
  glass.alphaValue = std::clamp(alpha, 0.0, 1.0);
  const CGFloat r = std::max(radius, 0);
  if (system_glass) {
    [glass setValue:@(r) forKey:@"cornerRadius"];
  } else {
    NSVisualEffectView* frost = (NSVisualEffectView*)glass;
    const CGFloat side = 2 * r + 1;
    if (!frost.maskImage || frost.maskImage.size.width != side) {
      NSImage* mask = [NSImage imageWithSize:NSMakeSize(side, side)
                                     flipped:NO
                              drawingHandler:^BOOL(NSRect rect) {
                                [NSColor.blackColor set];
                                [[NSBezierPath bezierPathWithRoundedRect:rect
                                                                 xRadius:r
                                                                 yRadius:r] fill];
                                return YES;
                              }];
      mask.capInsets = NSEdgeInsetsMake(r, r, r, r);
      mask.resizingMode = NSImageResizingModeStretch;
      frost.maskImage = mask;
    }
  }
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  glass.frame = NSMakeRect(x, content.bounds.size.height - y - height, width,
                           height);
  [CATransaction commit];
  return glass;
}

}  // namespace

void SetWindowGlassRegionPlatform(views::Widget* widget,
                                  int x,
                                  int y,
                                  int width,
                                  int height,
                                  int radius,
                                  bool dark,
                                  double alpha,
                                  int layers) {
  NSWindow* window =
      widget ? widget->GetNativeWindow().GetNativeNSWindow() : nil;
  NSView* content = window.contentView;
  if (!content)
    return;
  NSView* first = SyncGlassSheet(content, @"zan-glass-region", nil, x, y, width,
                                 height, radius, dark, alpha);
  // A second sheet melts what the first leaves readable. (Only of the system's
  // glass: the frosted material before macOS 26 blurs enough alone.)
  const bool twice =
      first && layers > 1 && NSClassFromString(@"NSGlassEffectView");
  SyncGlassSheet(content, @"zan-glass-region-2", first, x, y,
                 twice ? width : 0, twice ? height : 0, radius, dark, alpha);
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
    NSView* attached = host->native_view().GetNativeNSView();
    if (native_view && attached &&
        [attached isKindOfClass:[ZanSidebarPassthroughBoxView class]]) {
      NSView* box = (__bridge NSView*)native_view;
      if (box.superview == attached) {
        [box removeFromSuperview];
      }
    }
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
