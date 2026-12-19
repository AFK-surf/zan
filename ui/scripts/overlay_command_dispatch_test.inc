// Exercise production ZanOverlayCommandHostView and Mount/UnmountOverlayViewPlatform
// under AppKit with ASan/UBSan (no Chromium build or WindowServer focus required).
#import <Cocoa/Cocoa.h>

#include <cassert>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_overlay_command_policy.h"

namespace base {
template <typename Signature>
class RepeatingCallback;

template <typename R, typename... Args>
class RepeatingCallback<R(Args...)> {
 public:
  RepeatingCallback() = default;
  RepeatingCallback(const RepeatingCallback&) = default;
  RepeatingCallback(RepeatingCallback&&) = default;
  RepeatingCallback& operator=(const RepeatingCallback&) = default;
  RepeatingCallback& operator=(RepeatingCallback&&) = default;
  template <typename F,
            typename = std::enable_if_t<
                !std::is_same_v<std::decay_t<F>, RepeatingCallback>>>
  explicit RepeatingCallback(F&& f)
      : fn_(std::make_shared<std::function<R(Args...)>>(std::forward<F>(f))) {}

  explicit operator bool() const { return fn_ && static_cast<bool>(*fn_); }
  void Reset() { fn_.reset(); }
  R Run(Args... args) const { return (*fn_)(std::forward<Args>(args)...); }

 private:
  std::shared_ptr<std::function<R(Args...)>> fn_;
};
}  // namespace base

namespace gfx {
class NativeView {
 public:
  explicit NativeView(NSView* view = nil) : view_(view) {}
  NSView* GetNativeNSView() const { return view_; }

 private:
  NSView* view_;
};
}  // namespace gfx

namespace views {
class Widget {};

class NativeViewHost {
 public:
  Widget* widget = nullptr;
  NSView* attached = nil;
  int attach_count = 0;
  int detach_count = 0;

  Widget* GetWidget() const { return widget; }
  gfx::NativeView native_view() const { return gfx::NativeView(attached); }
  void Attach(gfx::NativeView view) {
    ++attach_count;
    attached = view.GetNativeNSView();
  }
  void Detach() {
    ++detach_count;
    attached = nil;
  }
};
}  // namespace views

@interface FakeOverlayWindow : NSWindow
@property(nonatomic) BOOL fakeVisible;
@property(nonatomic) BOOL fakeKeyWindow;
@end

@implementation FakeOverlayWindow
- (BOOL)isVisible {
  return self.fakeVisible;
}
- (BOOL)isKeyWindow {
  return self.fakeKeyWindow;
}
@end

@interface FakeMenuItem : NSObject <NSValidatedUserInterfaceItem>
@property(nonatomic) SEL itemAction;
@property(nonatomic) NSInteger itemTag;
@end

@implementation FakeMenuItem
- (SEL)action {
  return self.itemAction;
}
- (NSInteger)tag {
  return self.itemTag;
}
@end

#include "overlay_command_host.inc"

class BrowserWindowInterface {
 public:
  class WeakPtr {
   public:
    explicit WeakPtr(std::shared_ptr<bool> alive, BrowserWindowInterface* ptr)
        : alive_(std::move(alive)), ptr_(ptr) {}
    BrowserWindowInterface* get() const {
      return (alive_ && *alive_) ? ptr_ : nullptr;
    }

   private:
    std::shared_ptr<bool> alive_;
    BrowserWindowInterface* ptr_;
  };

  WeakPtr GetWeakPtr() { return WeakPtr(alive_, this); }
  void InvalidateWeakPtrs() { *alive_ = false; }

 private:
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

namespace chrome {
std::set<std::pair<const BrowserWindowInterface*, int>> g_enabled;
std::vector<std::string> g_events;
std::function<void(BrowserWindowInterface*, int)> g_on_execute;

bool IsCommandEnabled(const BrowserWindowInterface* browser, int command_id) {
  return g_enabled.count({browser, command_id}) > 0;
}

void ExecuteCommand(BrowserWindowInterface* browser, int command_id) {
  g_events.push_back("exec:" + std::to_string(command_id));
  if (g_on_execute) {
    g_on_execute(browser, command_id);
  }
}
}  // namespace chrome

template <typename T>
class FakeRawPtr {
 public:
  FakeRawPtr(T* ptr = nullptr) : ptr_(ptr) {}
  explicit operator bool() const { return ptr_ != nullptr; }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  FakeRawPtr& operator=(T* ptr) {
    ptr_ = ptr;
    return *this;
  }

 private:
  T* ptr_;
};

namespace zan {
struct ZanInvarSidebar {
  BrowserWindowInterface* active_browser = nullptr;
  BrowserWindowInterface* GetActiveBrowser() const { return active_browser; }
};

struct PopupOwner {
  int generation = 0;
};

class ZanOverlayWidget {
 public:
  bool showing = false;
  int hide_count = 0;
  std::function<void()> on_hide;
  PopupOwner popup_owner_;
  FakeRawPtr<BrowserWindowInterface> browser_;
  FakeRawPtr<ZanInvarSidebar> invar_sidebar_;

  bool IsShowing() const { return showing; }
  bool Hide() {
    ++hide_count;
    showing = false;
    chrome::g_events.push_back("hide");
    if (on_hide) {
      on_hide();
    }
    return true;
  }
  bool CanExecuteBrowserCommand(int command_id) const;
  void ExecuteBrowserCommand(int command_id);
};

#include "overlay_cmd_methods.inc"
}  // namespace zan

int main() {
  @autoreleasepool {
    FakeOverlayWindow* window = [[FakeOverlayWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 400, 300)
                  styleMask:NSWindowStyleMaskBorderless
                    backing:NSBackingStoreBuffered
                      defer:NO];
    views::Widget fake_widget;

    // 1. Mount / responder-chain / selector isolation / visibility & keyWindow gates.
    {
      views::NativeViewHost host;
      host.widget = &fake_widget;
      NSView* box = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];

      std::vector<int> validated;
      std::vector<int> executed;
      const bool ok = zan::MountOverlayViewPlatform(
          &host, (__bridge void*)box,
          base::RepeatingCallback<bool(int)>([&](int cmd) {
            validated.push_back(cmd);
            return cmd == 37000 || cmd == 39001 || cmd == 39002 || cmd == 34014;
          }),
          base::RepeatingCallback<void(int)>([&](int cmd) {
            executed.push_back(cmd);
          }));
      assert(ok);
      assert(host.attach_count == 1);
      assert([host.attached isKindOfClass:[ZanOverlayCommandHostView class]]);
      ZanOverlayCommandHostView* container =
          (ZanOverlayCommandHostView*)host.attached;
      assert(container.autoresizesSubviews);
      assert(container.wantsLayer);
      assert(box.superview == container);
      assert(box.autoresizingMask ==
             (NSViewWidthSizable | NSViewHeightSizable));
      [window.contentView addSubview:container];
      assert([box nextResponder] == container);

      // Must respond to commandDispatch selectors and NEVER to AppKit edit selectors.
      assert([container respondsToSelector:@selector(commandDispatch:)]);
      assert([container
          respondsToSelector:@selector(commandDispatchUsingKeyModifiers:)]);
      assert(![container respondsToSelector:@selector(copy:)]);
      assert(![container respondsToSelector:@selector(paste:)]);
      assert(![container respondsToSelector:@selector(cut:)]);
      assert(![container respondsToSelector:@selector(selectAll:)]);
      assert(![container respondsToSelector:@selector(undo:)]);
      assert(![container respondsToSelector:@selector(redo:)]);

      FakeMenuItem* find_item = [[FakeMenuItem alloc] init];
      find_item.itemAction = @selector(commandDispatch:);
      find_item.itemTag = 37000;  // IDC_FIND

      FakeMenuItem* mod_item = [[FakeMenuItem alloc] init];
      mod_item.itemAction = @selector(commandDispatchUsingKeyModifiers:);
      mod_item.itemTag = 34014;  // IDC_NEW_TAB

      FakeMenuItem* copy_item = [[FakeMenuItem alloc] init];
      copy_item.itemAction = @selector(copy:);
      copy_item.itemTag = 37000;

      // Non-visible / non-keyWindow must reject validation and ignore dispatch.
      for (int mask = 0; mask < 3; ++mask) {
        window.fakeVisible = (mask & 1) != 0;
        window.fakeKeyWindow = (mask & 2) != 0;
        assert(![container validateUserInterfaceItem:find_item]);
        assert(![container validateUserInterfaceItem:mod_item]);
        [container commandDispatch:find_item];
        [container commandDispatchUsingKeyModifiers:mod_item];
      }
      assert(validated.empty());
      assert(executed.empty());

      // Visible + keyWindow: only commandDispatch* pass validation and execute.
      window.fakeVisible = YES;
      window.fakeKeyWindow = YES;
      assert(![container validateUserInterfaceItem:copy_item]);
      assert(validated.empty());
      assert([container validateUserInterfaceItem:find_item]);
      assert([container validateUserInterfaceItem:mod_item]);
      assert(validated.size() == 2);

      FakeMenuItem* disabled_item = [[FakeMenuItem alloc] init];
      disabled_item.itemAction = @selector(commandDispatch:);
      disabled_item.itemTag = 99999;
      assert(![container validateUserInterfaceItem:disabled_item]);

      [container commandDispatch:find_item];
      [container commandDispatchUsingKeyModifiers:mod_item];
      assert(executed.size() == 2);
      assert(executed[0] == 37000);
      assert(executed[1] == 34014);

      // 4. Unmount clears callbacks, removes box from container, and detaches host.
      ZanOverlayCommandHostView* retained_container = container;
      zan::UnmountOverlayViewPlatform(&host, (__bridge void*)box);
      assert(box.superview == nil);
      assert(host.detach_count == 1);
      assert(host.attached == nil);
      assert(![retained_container validateUserInterfaceItem:find_item]);
      [retained_container commandDispatch:find_item];
      assert(executed.size() == 2);
      [retained_container removeFromSuperview];
    }

    // 3. Re-entrant destroy inside execute callback must not UAF (ASan + UBSan).
    {
      __weak ZanOverlayCommandHostView* weak_container = nil;
      int executed_cmd = 0;
      @autoreleasepool {
        views::NativeViewHost host;
        host.widget = &fake_widget;
        NSView* box = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];

        const bool ok = zan::MountOverlayViewPlatform(
            &host, (__bridge void*)box,
            base::RepeatingCallback<bool(int)>([](int) { return true; }),
            base::RepeatingCallback<void(int)>([&](int cmd) {
              executed_cmd = cmd;
              NSView* c = host.attached;
              zan::UnmountOverlayViewPlatform(&host, (__bridge void*)box);
              [c removeFromSuperview];
            }));
        assert(ok);
        ZanOverlayCommandHostView* container =
            (ZanOverlayCommandHostView*)host.attached;
        weak_container = container;
        [window.contentView addSubview:container];
        window.fakeVisible = YES;
        window.fakeKeyWindow = YES;

        FakeMenuItem* item = [[FakeMenuItem alloc] init];
        item.itemAction = @selector(commandDispatch:);
        item.itemTag = 39001;  // IDC_FOCUS_LOCATION
        [container commandDispatch:item];
        assert(executed_cmd == 39001);
        assert(box.superview == nil);
        assert(host.detach_count == 1);
      }
      assert(weak_container == nil);
    }

    // Null native_view unmount is safe and clears callbacks.
    {
      views::NativeViewHost host;
      host.widget = &fake_widget;
      NSView* box = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];
      assert(zan::MountOverlayViewPlatform(
          &host, (__bridge void*)box,
          base::RepeatingCallback<bool(int)>([](int) { return true; }),
          base::RepeatingCallback<void(int)>([](int) {})));
      ZanOverlayCommandHostView* container =
          (ZanOverlayCommandHostView*)host.attached;
      [window.contentView addSubview:container];
      window.fakeVisible = YES;
      window.fakeKeyWindow = YES;
      zan::UnmountOverlayViewPlatform(&host, nullptr);
      assert(host.detach_count == 1);
      FakeMenuItem* item = [[FakeMenuItem alloc] init];
      item.itemAction = @selector(commandDispatch:);
      item.itemTag = 37000;
      assert(![container validateUserInterfaceItem:item]);
      [container removeFromSuperview];
    }

    // 5. End-to-end AppKit commandDispatch -> ZanOverlayWidget::ExecuteBrowserCommand:
    //    Non-overlay commands (IDC_FIND*, IDC_CLOSE_TAB, IDC_RELOAD, IDC_PRINT)
    //    must Hide() before ExecuteCommand, while IDC_FOCUS_LOCATION /
    //    IDC_FOCUS_SEARCH / IDC_NEW_TAB must NEVER Hide() beforehand.
    {
      views::NativeViewHost host;
      host.widget = &fake_widget;
      NSView* box = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];

      BrowserWindowInterface host_browser;
      zan::ZanOverlayWidget overlay;
      overlay.browser_ = &host_browser;
      overlay.showing = true;

      constexpr int kIdcReload = 33002;
      constexpr int kIdcNewTab = 34014;
      constexpr int kIdcCloseTab = 34015;
      constexpr int kIdcPrint = 35003;
      constexpr int kIdcFind = 37000;
      constexpr int kIdcFindNext = 37001;
      constexpr int kIdcFindPrevious = 37002;
      constexpr int kIdcFocusToolbar = 39000;
      constexpr int kIdcFocusLocation = 39001;
      constexpr int kIdcFocusSearch = 39002;
      constexpr int kIdcOptions = 40015;
      constexpr int kIdcTabSearch = 52500;
      chrome::g_enabled.clear();
      chrome::g_enabled.insert({&host_browser, kIdcFind});
      chrome::g_enabled.insert({&host_browser, kIdcFindNext});
      chrome::g_enabled.insert({&host_browser, kIdcFindPrevious});
      chrome::g_enabled.insert({&host_browser, kIdcCloseTab});
      chrome::g_enabled.insert({&host_browser, kIdcReload});
      chrome::g_enabled.insert({&host_browser, kIdcPrint});
      chrome::g_enabled.insert({&host_browser, kIdcFocusToolbar});
      chrome::g_enabled.insert({&host_browser, kIdcFocusLocation});
      chrome::g_enabled.insert({&host_browser, kIdcFocusSearch});
      chrome::g_enabled.insert({&host_browser, kIdcNewTab});
      chrome::g_enabled.insert({&host_browser, kIdcOptions});
      chrome::g_enabled.insert({&host_browser, kIdcTabSearch});

      const bool ok = zan::MountOverlayViewPlatform(
          &host, (__bridge void*)box,
          base::RepeatingCallback<bool(int)>([&](int cmd) {
            return overlay.CanExecuteBrowserCommand(cmd);
          }),
          base::RepeatingCallback<void(int)>([&](int cmd) {
            overlay.ExecuteBrowserCommand(cmd);
          }));
      assert(ok);
      ZanOverlayCommandHostView* container =
          (ZanOverlayCommandHostView*)host.attached;
      [window.contentView addSubview:container];
      window.fakeVisible = YES;
      window.fakeKeyWindow = YES;

      bool showing_at_exec = true;
      chrome::g_on_execute = [&](BrowserWindowInterface*, int) {
        showing_at_exec = overlay.showing;
      };

      // Non-overlay commands -> Hide() then ExecuteCommand.
      for (int cmd : {kIdcFind, kIdcFindNext, kIdcFindPrevious, kIdcCloseTab,
                      kIdcReload, kIdcPrint}) {
        overlay.showing = true;
        window.fakeVisible = YES;
        chrome::g_events.clear();
        showing_at_exec = true;
        FakeMenuItem* item = [[FakeMenuItem alloc] init];
        item.itemAction = @selector(commandDispatch:);
        item.itemTag = cmd;
        assert([container validateUserInterfaceItem:item]);
        [container commandDispatch:item];
        assert(!overlay.showing);
        assert(!showing_at_exec);
        assert((chrome::g_events ==
                std::vector<std::string>{"hide", "exec:" + std::to_string(cmd)}));
      }

      // Overlay-retargeting commands (ShowFromHost) -> ExecuteCommand without prior Hide().
      for (int cmd : {kIdcFocusToolbar, kIdcFocusLocation, kIdcFocusSearch,
                      kIdcNewTab, kIdcOptions, kIdcTabSearch}) {
        overlay.showing = true;
        window.fakeVisible = YES;
        const int hides_before = overlay.hide_count;
        chrome::g_events.clear();
        showing_at_exec = false;
        FakeMenuItem* item = [[FakeMenuItem alloc] init];
        item.itemAction = cmd == kIdcNewTab
                              ? @selector(commandDispatchUsingKeyModifiers:)
                              : @selector(commandDispatch:);
        item.itemTag = cmd;
        assert([container validateUserInterfaceItem:item]);
        if (cmd == kIdcNewTab) {
          [container commandDispatchUsingKeyModifiers:item];
        } else {
          [container commandDispatch:item];
        }
        assert(overlay.showing);
        assert(showing_at_exec);
        assert(overlay.hide_count == hides_before);
        assert((chrome::g_events ==
                std::vector<std::string>{"exec:" + std::to_string(cmd)}));
      }

      // Target destroyed inside Hide() during IDC_FIND must skip ExecuteCommand safely.
      BrowserWindowInterface dying_browser;
      chrome::g_enabled.insert({&dying_browser, kIdcFind});
      overlay.browser_ = &dying_browser;
      overlay.showing = true;
      chrome::g_events.clear();
      overlay.on_hide = [&]() { dying_browser.InvalidateWeakPtrs(); };
      FakeMenuItem* find_item = [[FakeMenuItem alloc] init];
      find_item.itemAction = @selector(commandDispatch:);
      find_item.itemTag = kIdcFind;
      assert([container validateUserInterfaceItem:find_item]);
      [container commandDispatch:find_item];
      overlay.on_hide = nullptr;
      assert(!overlay.showing);
      assert((chrome::g_events == std::vector<std::string>{"hide"}));

      chrome::g_on_execute = nullptr;
      zan::UnmountOverlayViewPlatform(&host, (__bridge void*)box);
      [container removeFromSuperview];
    }
  }
  return 0;
}
