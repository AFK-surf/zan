"""Offline AppKit test of the real button bindings and Views removal callbacks."""

import subprocess
import sys
import tempfile
from pathlib import Path

from cpp_host_harness import (
    OVERLAY_DIR, ZAN_DIR, cxx_compiler, extract_braced, extract_slice, sanitizer_flags,
)


def main():
    if sys.platform != "darwin":
        return
    header = (ZAN_DIR / "zan_shell_view.h").read_text()
    source = (ZAN_DIR / "zan_shell_view.cc").read_text()
    mac = (ZAN_DIR / "zan_shell_view_mac.mm").read_text()
    code = HARNESS.replace("BUTTON_MEMBERS", extract_slice(
        header, "struct MacWindowButtons;", "#endif"))
    code = code.replace("DESTRUCTOR", extract_slice(
        source, "ZanShellView::~ZanShellView() {", "  empty_ntp_.reset();") + "}")
    code = code.replace("DESTROYING", extract_braced(
        source, "void ZanShellView::OnWidgetDestroying("))
    code = code.replace("REMOVAL", extract_slice(
        source, "void ZanShellView::RemovedFromWidget()",
        "  root_view_observation_.Reset();") + "}")
    code = code.replace("BUTTON_CODE", mac[mac.index("namespace zan {"):])
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "buttons.mm"
        exe = Path(tmp) / "buttons"
        src.write_text(code)
        subprocess.run([cxx_compiler(), "-std=c++20", "-fobjc-arc", "-Wall",
                        "-Wextra", "-Werror", *sanitizer_flags(), "-I", OVERLAY_DIR,
                        src, "-framework", "Cocoa", "-framework", "QuartzCore",
                        "-o", exe], check=True)
        subprocess.run([exe], check=True)
        print("mac_window_buttons_test: PASS (live, closing, frame, teardown, reentry)")


HARNESS = r"""
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <memory>
#include <utility>
#include "chrome/browser/ui/zan/zan_mac_sidebar_policy.h"

#define BUILDFLAG(flag) flag
#define IS_MAC 1
namespace views {
struct Widget {
  NSWindow* window;
  bool closed = false;
  bool IsClosed() const { return closed; }
  Widget& GetNativeWindow() { return *this; }
  NSWindow* GetNativeNSWindow() { return window; }
};
struct WidgetObserver {
  virtual ~WidgetObserver() = default;
  virtual void OnWidgetClosing(Widget*) {}
};
}

namespace base {
template<class T> struct WeakPtr {
  std::weak_ptr<T*> value;
  explicit operator bool() const { return !value.expired(); }
  T* operator->() const { return *value.lock(); }
};
template<class T> struct WeakPtrFactory {
  std::shared_ptr<T*> value;
  explicit WeakPtrFactory(T* ptr) : value(std::make_shared<T*>(ptr)) {}
  WeakPtr<T> GetWeakPtr() { return {value}; }
};
}

namespace zan {
struct ZanShellView : views::WidgetObserver {
  ~ZanShellView() override;
  base::WeakPtrFactory<ZanShellView> weak_factory_{this};
  BUTTON_MEMBERS
  struct Resettable {
    void reset() {}
    void Reset() {}
  } content_window_drag_, multi_contents_view_observation_;
  struct OverlayStub {
    void SetMruSwitcher(void*) {}
  } *overlay_ = nullptr;
  struct MruSwitcherStub {
    void Cancel() {}
    void reset() {}
    explicit operator bool() const { return false; }
    MruSwitcherStub* operator->() { return this; }
  } mru_switcher_;
  void* multi_contents_view_ = nullptr;
  struct Observation {
    views::Widget* widget;
    const views::Widget* GetSource() const { return widget; }
  } widget_observation_;
  views::Widget* attached;
  explicit ZanShellView(views::Widget* widget)
      : widget_observation_{widget}, attached(widget) {}
  views::Widget* GetWidget() { return attached; }
  const views::Widget* GetWidget() const { return attached; }
  void ResetSidebarObservation() { widget_observation_.widget = nullptr; }
  void OnWidgetDestroying(views::Widget*);
  void RemovedFromWidget();
  void SyncMacWindowButtons(bool normal, bool fullscreen);
  int browser_ = 0;
  int offset = -125;
  bool GetVisible() { return true; }
  ZanShellView* parent() { return this; }
  ZanShellView& bounds() { return *this; }
  ZanShellView& origin() { return *this; }
  bool IsEmpty() { return false; }
  bool IsOrigin() { return offset == 0; }
  int x() { return offset; }
  int y() { return 0; }
};
bool IsTopToolbarHiddenForBrowser(int) { return true; }
SidebarMode SidebarModeForBrowser(int) { return SidebarMode::kArc; }
bool IsSidebarOnRightForBrowser(int) { return false; }
DESTRUCTOR
DESTROYING
REMOVAL
}
BUTTON_CODE

@interface Hook : NSObject
@property(nonatomic, copy) void (^run)(void);
@end
@implementation Hook
- (void)observeValueForKeyPath:(NSString*)key ofObject:(id)object
                        change:(NSDictionary*)change context:(void*)context {
  void (^run)(void) = self.run;
  self.run = nil;
  if (run) run();
}
@end

@interface TestWindow : NSWindow
@property(nonatomic, strong) NSButton* replacement;
@end
@implementation TestWindow
- (NSButton*)standardWindowButton:(NSWindowButton)type {
  if (type == NSWindowCloseButton && self.replacement) return self.replacement;
  return [super standardWindowButton:type];
}
@end

enum class Exit {
  Expand, Mode, Remove, Destroy, Closed, Closing, Frame, Destructor,
  Reopen, Recollapse, RemoveDuringLayout, CloseOnTransform, CloseOnApply, CloseOnBind
};

void Check(Exit path) {
  TestWindow* window = [[TestWindow alloc] initWithContentRect:NSMakeRect(0, 0, 800, 600)
      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
      backing:NSBackingStoreBuffered defer:NO];
  NSButton* close = [window standardWindowButton:NSWindowCloseButton];
  NSButton* mini = [window standardWindowButton:NSWindowMiniaturizeButton];
  NSButton* zoom = [window standardWindowButton:NSWindowZoomButton];
  views::Widget widget{window};
  auto owner = std::make_unique<zan::ZanShellView>(&widget);
  auto& shell = *owner;
  shell.offset = -20;
  shell.SyncMacWindowButtons(true, false);
  assert(!close.hidden && close.layer.transform.m41 == -20);
  shell.offset = -125;
  shell.SyncMacWindowButtons(true, false);
  assert(close.hidden && close.layer.transform.m41 == -125);
  switch (path) {
    case Exit::Expand:
      shell.offset = 0;
      shell.SyncMacWindowButtons(true, false);
      break;
    case Exit::Mode:
      shell.SyncMacWindowButtons(false, false);
      break;
    case Exit::Remove:
      shell.RemovedFromWidget();
      break;
    case Exit::Destroy:
      shell.OnWidgetDestroying(&widget);
      shell.RemovedFromWidget();
      break;
    case Exit::Closed:
      widget.closed = true;
      shell.RemovedFromWidget();
      break;
    case Exit::Closing:
      widget.closed = true;
      shell.OnWidgetClosing(&widget);
      assert(!shell.mac_window_buttons_);
      shell.offset = 0;
      shell.SyncMacWindowButtons(true, false);
      break;
    case Exit::Frame:
      widget.closed = true;
      close.layer.transform = CATransform3DIdentity;
      [NSNotificationCenter.defaultCenter
          postNotificationName:NSViewFrameDidChangeNotification object:close];
      assert(CATransform3DIsIdentity(close.layer.transform));
      assert(!shell.mac_window_buttons_);
      break;
    case Exit::Destructor:
      owner.reset();
      break;
    default: {
      Hook* hook = [Hook new];
      bool nested = path == Exit::Reopen || path == Exit::Recollapse ||
                    path == Exit::RemoveDuringLayout;
      NSObject* target = nested ? (NSObject*)close : close.layer;
      NSString* key = nested ? @"hidden" : @"transform";
      auto* view = &shell;
      auto* host = &widget;
      hook.run = ^{
        if (nested) {
          view->offset = path == Exit::Reopen ? 0 : -125;
          view->SyncMacWindowButtons(true, false);
        } else {
          host->closed = true;
          view->OnWidgetClosing(host);
        }
      };
      [target addObserver:hook forKeyPath:key options:0 context:nullptr];
      if (path == Exit::CloseOnBind) {
        window.replacement = [NSButton new];
      }
      shell.offset = (path == Exit::CloseOnApply || path == Exit::CloseOnBind)
                         ? -12 : 0;
      if (path == Exit::RemoveDuringLayout) {
        shell.RemovedFromWidget();
      } else {
        shell.SyncMacWindowButtons(true, false);
      }
      [target removeObserver:hook forKeyPath:key];
      assert(!hook.run);
      if (path == Exit::Recollapse) {
        assert(close.hidden && mini.hidden && zoom.hidden);
        shell.offset = 0;
        shell.SyncMacWindowButtons(true, false);
      }
      break;
    }
  }
  bool restored = path == Exit::Expand || path == Exit::Mode ||
                  path == Exit::Remove || path == Exit::Reopen ||
                  path == Exit::Recollapse || path == Exit::RemoveDuringLayout;
  for (NSButton* button in @[close, mini, zoom]) {
    assert(button.hidden == !restored);
    if (restored) {
      assert(CATransform3DIsIdentity(button.layer.transform));
    } else if (button != close || path == Exit::Destroy || path == Exit::Closed ||
               path == Exit::Closing || path == Exit::Destructor) {
      assert(button.layer.transform.m41 == -125);
    }
    button.layer.transform = CATransform3DMakeTranslation(7, 0, 0);
    [NSNotificationCenter.defaultCenter
        postNotificationName:NSViewFrameDidChangeNotification object:button];
    assert(button.layer.transform.m41 == 7);
  }
}

int main() {
  @autoreleasepool {
    [NSApplication sharedApplication];
    for (auto path : {Exit::Expand, Exit::Mode, Exit::Remove, Exit::Destroy,
                      Exit::Closed, Exit::Closing, Exit::Frame, Exit::Destructor,
                      Exit::Reopen, Exit::Recollapse, Exit::RemoveDuringLayout,
                      Exit::CloseOnTransform,
                      Exit::CloseOnApply, Exit::CloseOnBind}) {
      Check(path);
    }
  }
}
"""

if __name__ == "__main__":
    main()
