#include "chrome/browser/ui/zan/zan_shell_view.h"

#import <Cocoa/Cocoa.h>

#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_mac_sidebar_policy.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget.h"

namespace zan {

void ZanShellView::SyncMacWindowButtons(bool normal_host, bool fullscreen) {
  // The widget may not yet be drawn on first layout. LayoutZanSidebar
  // sets the shell's visibility for both docked and floating presentations.
  const bool sidebar_visible =
      GetVisible() && parent() && parent()->GetVisible() && !bounds().IsEmpty();
  SetMacWindowButtonsHidden(ShouldHideMacWindowButtons(
      normal_host, fullscreen, IsTopToolbarHiddenForBrowser(browser_),
      SidebarModeForBrowser(browser_), sidebar_visible));
}

void ZanShellView::SetMacWindowButtonsHidden(bool hide) {
  if (!GetWidget()) {
    return;
  }
  NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow();
  if (!window) {
    return;
  }
  size_t index = 0;
  for (NSWindowButton type : {NSWindowCloseButton, NSWindowMiniaturizeButton,
                              NSWindowZoomButton}) {
    // Restore only buttons we hid. AppKit owns their fullscreen visibility.
    bool& owned = hidden_window_buttons_[index++];
    if (!hide && !owned) {
      continue;
    }
    NSButton* button = [window standardWindowButton:type];
    if (hide) {
      if (button && !button.hidden) {
        owned = true;
        button.hidden = YES;
      }
    } else {
      owned = false;
      button.hidden = NO;
    }
  }
}

}  // namespace zan
