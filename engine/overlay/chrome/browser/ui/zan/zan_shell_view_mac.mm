#include "chrome/browser/ui/zan/zan_shell_view.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <array>

#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_mac_sidebar_policy.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

constexpr std::array<NSWindowButton, 3> kButtonTypes = {
    NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton};

struct WindowButton {
  WindowButton() = default;
  ~WindowButton() { StopObserving(); }
  WindowButton(const WindowButton&) = delete;
  WindowButton& operator=(const WindowButton&) = delete;

  __weak NSButton* button = nil;
  id frame_observer = nil;
  bool hidden_by_us = false;
  MacWindowButtonsState placement;

  void StopObserving() {
    if (frame_observer) {
      [NSNotificationCenter.defaultCenter removeObserver:frame_observer];
      frame_observer = nil;
    }
  }
};

}  // namespace

struct ZanShellView::MacWindowButtons {
  std::array<WindowButton, kButtonTypes.size()> buttons;
};

void ZanShellView::DeleteMacWindowButtons::operator()(
    MacWindowButtons* buttons) const {
  delete buttons;
}

void ZanShellView::OnWidgetClosing(views::Widget*) {
  mac_window_buttons_.reset();
}

bool ZanShellView::HasLiveMacWindow() const {
  const views::Widget* widget = GetWidget();
  return widget && widget_observation_.GetSource() == widget &&
         !widget->IsClosed();
}

// AppKit setters can synchronously close the widget or start a newer layout.
// Never keep a slot across such a call without checking the update again.
struct ZanShellView::MacWindowButtonsUpdate {
  base::WeakPtr<ZanShellView> shell;
  uint64_t generation;

  bool IsCurrent() const {
    return shell && shell->mac_window_buttons_ &&
           shell->mac_window_buttons_generation_ == generation &&
           shell->HasLiveMacWindow();
  }

  void UpdateTranslation(NSButton* current, MacWindowButtonsState state) const {
    if (!current.wantsLayer) {
      current.wantsLayer = YES;
      if (!IsCurrent()) {
        return;
      }
    }
    const int dy = current.superview.isFlipped ? state.offset_y_dip
                                              : -state.offset_y_dip;
    const CATransform3D target =
        CATransform3DMakeTranslation(state.offset_x_dip, dy, 0);
    if (!CATransform3DEqualToTransform(current.layer.transform, target)) {
      current.layer.transform = target;
    }
  }

  void Apply(WindowButton& slot, MacWindowButtonsState state) const {
    NSButton* current = slot.button;
    if (!current) {
      return;
    }
    slot.placement = state;
    UpdateTranslation(current, state);
    if (!IsCurrent()) {
      return;
    }
    // Only undo our own visibility changes, one button at a time. A nested
    // layout must still know which of the remaining buttons we hid.
    if (state.hidden && !current.hidden) {
      slot.hidden_by_us = true;
      current.hidden = YES;
    } else if (!state.hidden && slot.hidden_by_us) {
      slot.hidden_by_us = false;
      current.hidden = NO;
    }
  }

  CGFloat Bind(size_t index, NSButton* current, bool rtl) const {
    auto& slot = shell->mac_window_buttons_->buttons[index];
    if (slot.button != current) {
      slot.StopObserving();
      Apply(slot, {});
      if (!IsCurrent()) {
        return 0;
      }
      slot.button = current;
      slot.hidden_by_us = false;
    }
    if (current && !slot.frame_observer) {
      // AppKit clears the layer transform on resize. Look up the current
      // binding at notification time, even if a nested layout replaced it.
      auto weak = shell;
      slot.frame_observer = [NSNotificationCenter.defaultCenter
          addObserverForName:NSViewFrameDidChangeNotification
                      object:current
                       queue:nil
                  usingBlock:^(NSNotification* notification) {
                    if (!weak || !weak->mac_window_buttons_) {
                      return;
                    }
                    if (!weak->HasLiveMacWindow()) {
                      weak->mac_window_buttons_.reset();
                      return;
                    }
                    const auto& bound = weak->mac_window_buttons_->buttons[index];
                    if (bound.button != notification.object) {
                      return;
                    }
                    MacWindowButtonsUpdate update{
                        weak, weak->mac_window_buttons_generation_};
                    [CATransaction begin];
                    [CATransaction setDisableActions:YES];
                    update.UpdateTranslation(notification.object, bound.placement);
                    [CATransaction commit];
                  }];
    }
    if (!current.superview) {
      return 0;
    }
    // The frame deliberately excludes our layer translation.
    NSRect rect = [current.superview convertRect:current.frame toView:nil];
    return rtl ? NSWidth(current.window.frame) - NSMinX(rect) : NSMaxX(rect);
  }
};

void ZanShellView::RestoreMacWindowButtons() {
  if (!mac_window_buttons_ || !HasLiveMacWindow()) {
    mac_window_buttons_.reset();
    return;
  }
  MacWindowButtonsUpdate update{weak_factory_.GetWeakPtr(),
                                ++mac_window_buttons_generation_};
  for (auto& button : mac_window_buttons_->buttons) {
    button.StopObserving();
  }
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  for (size_t i = 0; i < kButtonTypes.size() && update.IsCurrent(); ++i) {
    update.Apply(mac_window_buttons_->buttons[i], {});
  }
  if (update.IsCurrent()) {
    mac_window_buttons_.reset();
  }
  [CATransaction commit];
}

void ZanShellView::SyncMacWindowButtons(bool normal_host, bool fullscreen) {
  if (detaching_mac_window_buttons_) {
    return;
  }
  if (!HasLiveMacWindow()) {
    mac_window_buttons_.reset();
    return;
  }
  // BrowserView calls this after LayoutZanSidebar has set both the bounds
  // and visibility, including the frame that first reveals a hover flyout.
  const bool follow = MacWindowButtonsFollowSidebar(
      normal_host, fullscreen, IsTopToolbarHiddenForBrowser(browser_),
      SidebarModeForBrowser(browser_), IsSidebarOnRightForBrowser(browser_));
  const bool visible =
      GetVisible() && parent() && parent()->GetVisible() && !bounds().IsEmpty();
  if (!follow || (visible && bounds().origin().IsOrigin())) {
    RestoreMacWindowButtons();
    return;
  }
  NSWindow* window = GetWidget()->GetNativeWindow().GetNativeNSWindow();
  if (!window) {
    mac_window_buttons_.reset();
    return;
  }
  if (!mac_window_buttons_) {
    mac_window_buttons_.reset(new MacWindowButtons);
  }
  MacWindowButtonsUpdate update{weak_factory_.GetWeakPtr(),
                                ++mac_window_buttons_generation_};
  const bool rtl = window.windowTitlebarLayoutDirection ==
                   NSUserInterfaceLayoutDirectionRightToLeft;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  CGFloat span = 0;
  size_t index = 0;
  for (NSWindowButton type : kButtonTypes) {
    NSButton* button = [window standardWindowButton:type];
    if (!update.IsCurrent()) {
      break;
    }
    span = std::max(span, update.Bind(index++, button, rtl));
    if (!update.IsCurrent()) {
      break;
    }
  }
  if (update.IsCurrent()) {
    const auto state = ComputeMacWindowButtonsState(
        follow, visible, bounds().x(), bounds().y(), rtl, span);
    for (size_t i = 0; i < kButtonTypes.size() && update.IsCurrent(); ++i) {
      update.Apply(mac_window_buttons_->buttons[i], state);
    }
  }
  [CATransaction commit];
}

}  // namespace zan
