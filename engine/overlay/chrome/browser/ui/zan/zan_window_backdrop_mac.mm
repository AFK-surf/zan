#include "chrome/browser/ui/zan/zan_window_backdrop.h"

#import <Cocoa/Cocoa.h>

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/color/color_provider_key.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/cocoa/native_widget_mac_ns_window_host.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"

// Non-interactive behind-window vibrancy view; remote_cocoa SubviewSorter
// automatically places NSVisualEffectView below ViewsCompositorSuperview.
@interface ZanWindowVibrancyView : NSVisualEffectView
@end
@implementation ZanWindowVibrancyView
- (NSView*)hitTest:(NSPoint)point { return nil; }
@end

namespace zan {
namespace {

struct BackdropEntry {
  raw_ptr<views::Widget> widget = nullptr;
  raw_ptr<views::NativeWidgetMacNSWindowHost> host = nullptr;
  ZanWindowVibrancyView* __strong vibrancy_view = nil;
  bool is_fullscreen = false;
  bool translucent = false;
  std::optional<bool> forced_dark;
};
using CallbackEntry = std::pair<uint64_t, base::RepeatingClosure>;

auto& BackdropMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, BackdropEntry>> m;
  return *m;
}
auto& StandaloneMap() {
  static base::NoDestructor<std::map<const views::Widget*, ZanWindowVibrancyView* __strong>> m;
  return *m;
}
auto& CallbackMap() {
  static base::NoDestructor<std::map<const BrowserWindowInterface*, std::vector<CallbackEntry>>> m;
  return *m;
}
uint64_t g_next_backdrop_token = 1;

bool IsSoftwareRendererMac() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && (cmd->HasSwitch("disable-gpu") || cmd->HasSwitch(kDisableZanBackdropSwitch));
}

bool ShouldReduceTransparencyMac() {
  return [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceTransparency];
}

void ApplyAppearanceToView(ZanWindowVibrancyView* view,
                           views::NativeWidgetMacNSWindowHost* host,
                           std::optional<bool> forced_dark) {
  const BackdropAppearance appearance = ResolveBackdropAppearance(forced_dark);
  if (view) {
    view.appearance =
        appearance == BackdropAppearance::kDark
            ? [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua]
            : (appearance == BackdropAppearance::kLight
                   ? [NSAppearance appearanceNamed:NSAppearanceNameAqua]
                   : nil);
  }
  if (host && appearance != BackdropAppearance::kAuto) {
    host->SetColorMode(appearance == BackdropAppearance::kDark
                           ? ui::ColorProviderKey::ColorMode::kDark
                           : ui::ColorProviderKey::ColorMode::kLight);
  }
}

void ApplyVibrancyState(NSWindow* ns_window, views::NativeWidgetMacNSWindowHost* host,
                        ZanWindowVibrancyView* __strong* slot, bool want_translucent,
                        std::optional<bool> forced_dark) {
  if (!ns_window || !host) return;
  if (!want_translucent) {
    if (*slot) { [*slot removeFromSuperview]; *slot = nil; }
    host->SetLayerAndCompositorOpaque(true);
    [ns_window setOpaque:YES];
    [ns_window setBackgroundColor:[NSColor windowBackgroundColor]];
    return;
  }
  host->SetLayerAndCompositorOpaque(false);
  [ns_window setOpaque:NO];
  [ns_window setBackgroundColor:[[NSColor windowBackgroundColor] colorWithAlphaComponent:0.001]];
  NSView* content_view = [ns_window contentView];
  if (!content_view) return;
  if (!*slot) {
    ZanWindowVibrancyView* view = [[ZanWindowVibrancyView alloc] initWithFrame:content_view.bounds];
    view.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    view.material = NSVisualEffectMaterialHUDWindow;
    view.state = NSVisualEffectStateFollowsWindowActiveState;
    view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [content_view addSubview:view positioned:NSWindowBelow relativeTo:nil];
    *slot = view;
  } else {
    (*slot).frame = content_view.bounds;
    (*slot).hidden = NO;
    if ((*slot).superview != content_view) {
      [content_view addSubview:*slot positioned:NSWindowBelow relativeTo:nil];
    }
  }
  ApplyAppearanceToView(*slot, host, forced_dark);
}

void NotifyBackdropChanged(const BrowserWindowInterface* browser) {
  auto it = CallbackMap().find(browser);
  if (it == CallbackMap().end()) return;
  auto callbacks = it->second;
  for (const auto& entry : callbacks) { if (entry.second) entry.second.Run(); }
}

void SyncEntry(const BrowserWindowInterface* browser, BackdropEntry& entry) {
  const Profile* profile = browser ? browser->GetProfile() : nullptr;
  const bool want = ResolveWindowBackdropTranslucent({
      .shell_enabled = IsShellEnabled(),
      .is_normal = browser && browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL,
      .is_fullscreen = entry.is_fullscreen,
      .is_off_the_record = !profile || profile->IsOffTheRecord() || profile->IsGuestSession(),
      .is_member = IsMemberBrowser(browser),
      .os_supported = true,
      .reduce_transparency = ShouldReduceTransparencyMac(),
      .software_renderer = IsSoftwareRendererMac(),
  });
  const bool changed = (want != entry.translucent);
  entry.translucent = want;
  NSWindow* ns_window = entry.widget ? entry.widget->GetNativeWindow().GetNativeNSWindow() : nil;
  ApplyVibrancyState(ns_window, entry.host, &entry.vibrancy_view, want, entry.forced_dark);
  if (changed) {
    if (entry.widget && entry.widget->GetRootView()) entry.widget->GetRootView()->SchedulePaint();
    NotifyFrameThemeChangedForBrowser(browser);
    NotifyBackdropChanged(browser);
  }
}

void EnsureAccessibilityObserverRegistered() {
  static bool registered = false;
  if (registered) return;
  registered = true;
  [[[NSWorkspace sharedWorkspace] notificationCenter]
      addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification
                  object:nil queue:[NSOperationQueue mainQueue]
              usingBlock:^(NSNotification*) {
                std::vector<const BrowserWindowInterface*> browsers;
                for (const auto& kv : BackdropMap()) browsers.push_back(kv.first);
                for (const BrowserWindowInterface* b : browsers) {
                  if (auto it = BackdropMap().find(b); it != BackdropMap().end()) SyncEntry(b, it->second);
                }
              }];
}

}  // namespace

void AttachWindowBackdrop(const BrowserWindowInterface* browser, views::Widget* widget,
                          views::NativeWidgetMacNSWindowHost* host) {
  if (!browser || !widget || !host) return;
  EnsureAccessibilityObserverRegistered();
  auto& entry = BackdropMap()[browser];
  entry.widget = widget;
  entry.host = host;
  entry.is_fullscreen = widget->IsFullscreen();
  SyncEntry(browser, entry);
}

void SyncWindowBackdrop(const BrowserWindowInterface* browser, bool is_fullscreen) {
  if (!browser) return;
  auto it = BackdropMap().find(browser);
  if (it == BackdropMap().end()) return;
  it->second.is_fullscreen = is_fullscreen;
  SyncEntry(browser, it->second);
}

void DetachWindowBackdrop(const BrowserWindowInterface* browser) {
  if (!browser) return;
  if (auto it = BackdropMap().find(browser); it != BackdropMap().end()) {
    if (it->second.vibrancy_view) {
      [it->second.vibrancy_view removeFromSuperview];
      it->second.vibrancy_view = nil;
    }
    BackdropMap().erase(it);
  }
  CallbackMap().erase(browser);
}

bool SyncStandaloneWindowBackdrop(views::Widget* widget, std::optional<bool> forced_dark) {
  if (!widget) return false;
  auto* host = views::NativeWidgetMacNSWindowHost::GetFromNativeWindow(widget->GetNativeWindow());
  NSWindow* ns_window = widget->GetNativeWindow().GetNativeNSWindow();
  if (!host || !ns_window) return false;
  const bool want = ResolveWindowBackdropTranslucent({
      .shell_enabled = IsShellEnabled(), .is_normal = true,
      .is_fullscreen = widget->IsFullscreen(), .is_off_the_record = false,
      .is_member = false, .os_supported = true,
      .reduce_transparency = ShouldReduceTransparencyMac(),
      .software_renderer = IsSoftwareRendererMac(),
  });
  ApplyVibrancyState(ns_window, host, &StandaloneMap()[widget], want, forced_dark);
  return want;
}

void DetachStandaloneWindowBackdrop(views::Widget* widget) {
  if (!widget) return;
  auto it = StandaloneMap().find(widget);
  if (it == StandaloneMap().end()) return;
  if (it->second) { [it->second removeFromSuperview]; it->second = nil; }
  StandaloneMap().erase(it);
}

bool IsWindowBackdropTranslucent(const BrowserWindowInterface* browser) {
  if (!browser) return false;
  auto it = BackdropMap().find(browser);
  return it != BackdropMap().end() && it->second.translucent;
}

void SyncWindowBackdropAppearance(const BrowserWindowInterface* browser,
                                  std::optional<bool> forced_dark) {
  if (!browser) return;
  auto it = BackdropMap().find(browser);
  if (it == BackdropMap().end()) return;
  it->second.forced_dark = forced_dark;
  if (it->second.translucent) {
    ApplyAppearanceToView(it->second.vibrancy_view, it->second.host, forced_dark);
  }
}

uint64_t RegisterWindowBackdropChangedCallback(const BrowserWindowInterface* browser,
                                               base::RepeatingClosure callback) {
  if (!browser || !callback) return 0;
  const uint64_t token = g_next_backdrop_token++;
  CallbackMap()[browser].emplace_back(token, std::move(callback));
  return token;
}

void UnregisterWindowBackdropChangedCallback(const BrowserWindowInterface* browser, uint64_t token) {
  if (!browser || token == 0) return;
  auto it = CallbackMap().find(browser);
  if (it == CallbackMap().end()) return;
  auto& list = it->second;
  list.erase(std::remove_if(list.begin(), list.end(),
                            [token](const CallbackEntry& e) { return e.first == token; }),
             list.end());
  if (list.empty()) CallbackMap().erase(it);
}

}  // namespace zan
