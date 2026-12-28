#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#include <cassert>
#include "chrome/browser/ui/zan/zan_mac_hidden_pointer_drag.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
namespace content {
struct NativeEventProcessorObserver {
  virtual void WillRunNativeEvent(uintptr_t) = 0;
  virtual void DidRunNativeEvent(uintptr_t) = 0;
};
}
@protocol NativeEventProcessor
- (void)addNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)observer;
- (void)removeNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)observer;
@end
@interface FocusApp : NSApplication <NativeEventProcessor>
@property(nonatomic) content::NativeEventProcessorObserver* observer;
@end
@implementation FocusApp
- (void)addNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)o { self.observer=o; }
- (void)removeNativeEventProcessorObserver:(content::NativeEventProcessorObserver*)o {
  assert(o==self.observer); self.observer=nullptr;
}
@end
namespace zan {
#include "sidebar_focus.inc"
}

@interface FocusWindow : NSWindow @end
@implementation FocusWindow
- (BOOL)isKeyWindow { return YES; }
@end
@interface KeySink : NSView
@property(nonatomic, strong) NSMutableString* typed;
@end
@implementation KeySink
- (BOOL)acceptsFirstResponder { return YES; }
- (void)keyDown:(NSEvent*)e { [self.typed appendString:e.characters]; }
@end
static bool down_secondary, last_down_dragged, down_dragged, wants_menu;
static NSEvent* down_event;
#define view_wid(self_view) ((void)(self_view), 0)
#define mac_view_embed_flags(self_view) ((void)(self_view), 0)
#define mb_embed_should_focus(emb, flags) ((void)(emb), (void)(flags), 1)
#define clear_stale_sleep_if_active(...)
#define mac_pinch_pointer_event(...)
#define mac_embed_hit_button_down(...)
#define mac_embed_hit_clear_drag(...)
#define mac_canvas_enter(...)
static int embed_mode = 0;
static void* win_slots = nullptr;
@interface MBWinSlot : NSObject
@property(nonatomic) BOOL embedded;
@end
@implementation MBWinSlot
@end
static inline MBWinSlot* win_slot_of(int wid) { (void)wid; return nil; }
#define mouse_button(wid,kind,p,event,button) do { (void)(wid); (void)(p); if (wants_menu) zan::NotePopupPointerRequestPlatform((__bridge void*)self); } while (0)
#define mouse(wid,kind,p,event) do { (void)(wid); (void)(p); } while (0)
// (mac_app.m's callbacks, as the drag session ended after mouseDown calls them: none in this probe)
static struct { void (*pointer)(int, int, double, double, int); } mb_cb;
@interface SidebarSink : KeySink @end
@implementation SidebarSink
- (NSPoint)pt:(NSEvent*)event { return event.locationInWindow; }
#include "mouseDown.inc"
#include "rightMouseDown.inc"
@end

int main() {
  @autoreleasepool {
    auto* app=(FocusApp*)[FocusApp sharedApplication];
    auto* win=[[FocusWindow alloc] initWithContentRect:NSMakeRect(0,0,200,90)
        styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    auto* side=[[SidebarSink alloc] initWithFrame:NSMakeRect(0,0,80,90)];
    auto* page=[[KeySink alloc] initWithFrame:NSMakeRect(80,0,120,90)];
    [win.contentView addSubview:side]; [win.contentView addSubview:page];
    auto native=(__bridge void*)side;
    zan::ObserveSidebarPointer(side);
    auto press=[&](NSEventType type, NSEventModifierFlags mods, bool menu) {
      auto* e=[NSEvent mouseEventWithType:type location:NSMakePoint(20,20)
          modifierFlags:mods timestamp:1 windowNumber:win.windowNumber context:nil
          eventNumber:17 clickCount:1 pressure:1];
      auto id=reinterpret_cast<uintptr_t>((__bridge void*)e);
      app.observer->WillRunNativeEvent(id);
      wants_menu=menu;
      if (type==NSEventTypeLeftMouseDown) [side mouseDown:e]; else [side rightMouseDown:e];
      app.observer->DidRunNativeEvent(id);
    };
    for (int mode=0;mode<7;++mode) {
      side.typed=[NSMutableString string]; page.typed=[NSMutableString string];
      assert([win makeFirstResponder:page]);
      if (mode==2 || mode==3 || mode==5) press(NSEventTypeLeftMouseDown,0,false);
      if (mode==6) {
        press(NSEventTypeLeftMouseDown,NSEventModifierFlagControl,true);
        assert(!zan::PointerStartedInSidebarPlatform(native,false));
        press(NSEventTypeRightMouseDown,0,true); // B claims A's original owner
        zan::FinishPopupPointerPlatform(native,false);
        zan::NotePopupPointerRequestPlatform(native); // B's deferred geometry
      }
      if (mode<=2) press(mode==1 ? NSEventTypeLeftMouseDown : NSEventTypeRightMouseDown,
                         mode==1 ? NSEventModifierFlagControl : 0,true);
      // A canceled Control-click never requested geometry. A later AX open
      // uses live focus. Shift+F10 always goes to the initiating row.
      if (mode==4) press(NSEventTypeLeftMouseDown,NSEventModifierFlagControl,false);
      bool sidebar=zan::PointerStartedInSidebarPlatform(native,mode==3);
      // While a popup is key its owner's first responder may have changed.
      zan::FinishPopupPointerPlatform(native,!sidebar);
      if (sidebar) assert([win makeFirstResponder:side]);
      auto* x=[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
          modifierFlags:0 timestamp:2 windowNumber:win.windowNumber context:nil
          characters:@"x" charactersIgnoringModifiers:@"x" isARepeat:NO keyCode:7];
      [win sendEvent:x];
      assert([page.typed isEqualToString:((mode<2 || mode==6) ? @"x" : @"")]);
      assert([side.typed isEqualToString:((mode<2 || mode==6) ? @"" : @"x")]);
    }
    // A claimed geometry during Control-click but never opened. B requests
    // geometry without another press, after Invar has focused the sidebar.
    zan::FinishPopupPointerPlatform(native,false);
    assert([win makeFirstResponder:page]);
    press(NSEventTypeLeftMouseDown,NSEventModifierFlagControl,true);
    assert(win.firstResponder==side);
    zan::NotePopupPointerRequestPlatform(native);
    bool restore_side=zan::PointerStartedInSidebarPlatform(native,false);
    zan::FinishPopupPointerPlatform(native,!restore_side);
    side.typed=[NSMutableString string]; page.typed=[NSMutableString string];
    [win sendEvent:[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
        modifierFlags:0 timestamp:3 windowNumber:win.windowNumber context:nil
        characters:@"x" charactersIgnoringModifiers:@"x" isARepeat:NO keyCode:7]];
    assert([side.typed isEqualToString:@"x"] && page.typed.length==0);
    objc_setAssociatedObject(side,&zan::kSidebarPointerObserver,nil,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    assert(!app.observer);
  }
}
