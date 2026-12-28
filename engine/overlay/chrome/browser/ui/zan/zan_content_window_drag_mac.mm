#import <Cocoa/Cocoa.h>

#include <cmath>
#include <memory>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_content_window_drag.h"
#include "chrome/browser/ui/zan/zan_content_window_drag_policy.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

bool IsDefaultArrowCursor() {
  NSCursor* current = [NSCursor currentCursor];
  NSCursor* arrow = [NSCursor arrowCursor];
  return current != nil && arrow != nil &&
         (current == arrow || [current isEqual:arrow]);
}

bool HasDisqualifyingModifiers(NSEvent* event) {
  constexpr NSEventModifierFlags kDisqualifying =
      NSEventModifierFlagShift | NSEventModifierFlagControl |
      NSEventModifierFlagOption | NSEventModifierFlagCommand;
  return ([event modifierFlags] & kDisqualifying) != 0;
}

NSView* FindWebContentAncestor(NSView* hit_view) {
  Class rwhv_class = NSClassFromString(@"RenderWidgetHostViewCocoa");
  if (!rwhv_class) {
    return nil;
  }
  for (NSView* view = hit_view; view != nil; view = [view superview]) {
    if ([view isKindOfClass:rwhv_class]) {
      return view;
    }
  }
  return nil;
}

NSPoint EventLocationInHostWindow(NSEvent* event, NSWindow* host_win) {
  NSWindow* event_win = [event window];
  NSPoint pt = [event locationInWindow];
  if (event_win == host_win || !event_win) {
    return pt;
  }
  NSPoint screen_pt = [event_win convertPointToScreen:pt];
  return [host_win convertPointFromScreen:screen_pt];
}

ContentWindowDragRect ViewRectInHostTopDownDip(NSView* view,
                                               NSWindow* event_win,
                                               NSWindow* host_win,
                                               CGFloat host_content_height) {
  NSRect rect_in_event_win = [view convertRect:[view bounds] toView:nil];
  NSRect rect_in_host_win = rect_in_event_win;
  if (event_win != host_win) {
    NSRect screen_rect = [event_win convertRectToScreen:rect_in_event_win];
    rect_in_host_win = [host_win convertRectFromScreen:screen_rect];
  }
  const int x = static_cast<int>(std::lround(NSMinX(rect_in_host_win)));
  const int y = static_cast<int>(
      std::lround(host_content_height - NSMaxY(rect_in_host_win)));
  const int w = static_cast<int>(std::lround(NSWidth(rect_in_host_win)));
  const int h = static_cast<int>(std::lround(NSHeight(rect_in_host_win)));
  return ContentWindowDragRect{x, y, w, h};
}

class MacContentWindowDragController final
    : public ZanContentWindowDragController {
 public:
  MacContentWindowDragController(ZanShellView* shell_view,
                                 BrowserWindowInterface* browser,
                                 views::Widget* host_widget,
                                 views::View* multi_contents_view)
      : shell_view_(shell_view),
        browser_(browser),
        host_widget_(host_widget),
        multi_contents_view_(multi_contents_view) {
    InstallMonitor();
  }

  ~MacContentWindowDragController() override { RemoveMonitor(); }

  void SetViewportView(views::View* multi_contents_view) override {
    multi_contents_view_ = multi_contents_view;
  }

  void ResetDragState() override {
    state_machine_.Reset();
    has_last_screen_pt_ = false;
  }

 private:
  void InstallMonitor() {
    base::WeakPtr<MacContentWindowDragController> weak =
        weak_factory_.GetWeakPtr();
    constexpr NSEventMask kMask = NSEventMaskLeftMouseDown |
                                  NSEventMaskLeftMouseDragged |
                                  NSEventMaskLeftMouseUp;
    monitor_ = [NSEvent
        addLocalMonitorForEventsMatchingMask:kMask
                                     handler:^NSEvent*(NSEvent* event) {
                                       if (!weak) {
                                         return event;
                                       }
                                       return weak->HandleEvent(event);
                                     }];
  }

  void RemoveMonitor() {
    if (monitor_) {
      [NSEvent removeMonitor:monitor_];
      monitor_ = nil;
    }
    ResetDragState();
  }

  NSWindow* GetHostWindow() const {
    if (!host_widget_ || host_widget_->IsClosed()) {
      return nil;
    }
    return host_widget_->GetNativeWindow().GetNativeNSWindow();
  }

  NSWindow* GetActiveMemberWindow() const {
    if (!browser_) {
      return nil;
    }
    auto* mgr = ZanWindowGroupManager::GetInstance();
    if (!mgr) {
      return nil;
    }
    ZanWindowGroup* group = mgr->GetGroupForHost(browser_);
    if (!group) {
      return nil;
    }
    views::Widget* member_widget = group->GetActiveMemberWidget();
    if (!member_widget || member_widget->IsClosed()) {
      return nil;
    }
    return member_widget->GetNativeWindow().GetNativeNSWindow();
  }

  NSEvent* HandleEvent(NSEvent* event) {
    if (!event || !shell_view_ || !host_widget_ || host_widget_->IsClosed()) {
      return event;
    }
    NSWindow* host_win = GetHostWindow();
    if (!host_win) {
      return event;
    }
    NSWindow* event_win = [event window];
    NSWindow* member_win = GetActiveMemberWindow();
    const bool matches_window =
        (event_win == host_win) || (member_win && event_win == member_win);
    if (!matches_window) {
      if ([event type] == NSEventTypeLeftMouseUp) {
        ResetDragState();
      }
      return event;
    }

    switch ([event type]) {
      case NSEventTypeLeftMouseDown: {
        OnLeftMouseDown(event, event_win, host_win);
        return event;
      }
      case NSEventTypeLeftMouseDragged: {
        if (OnLeftMouseDragged(event, event_win, host_win)) {
          return nil;
        }
        return event;
      }
      case NSEventTypeLeftMouseUp: {
        state_machine_.OnMouseUp();
        has_last_screen_pt_ = false;
        return event;
      }
      default:
        return event;
    }
  }

  void OnLeftMouseDown(NSEvent* event, NSWindow* event_win, NSWindow* host_win) {
    has_last_screen_pt_ = false;
    if (!multi_contents_view_) {
      state_machine_.Reset();
      return;
    }
    NSView* event_cv = [event_win contentView];
    NSView* host_cv = [host_win contentView];
    if (!event_cv || !host_cv) {
      state_machine_.Reset();
      return;
    }

    NSView* hit = [event_cv hitTest:[event locationInWindow]];
    NSView* rwhv = FindWebContentAncestor(hit);

    const CGFloat host_h = NSHeight([host_cv bounds]);
    const NSPoint loc_in_host = EventLocationInHostWindow(event, host_win);
    const gfx::Rect mcv_in_widget = multi_contents_view_->ConvertRectToWidget(
        multi_contents_view_->GetLocalBounds());

    ContentWindowDragStartInput in;
    in.window_movable = !host_widget_->IsFullscreen() && [host_win isMovable];
    in.is_normal_window =
        browser_ && browser_->GetType() == BrowserWindowInterface::TYPE_NORMAL;
    in.overlay_or_modal_open =
        shell_view_->overlay() &&
        shell_view_->overlay()->BlocksContentWindowDrag();
    in.is_empty_ntp = shell_view_->IsEmptyNtpShowing();
    in.is_left_button_only = !HasDisqualifyingModifiers(event);
    in.hit_web_content = (rwhv != nil);
    in.is_arrow_cursor = IsDefaultArrowCursor();
    in.click_count = static_cast<int>([event clickCount]);
    in.point_x = static_cast<int>(std::lround(loc_in_host.x));
    in.point_y = static_cast<int>(std::lround(host_h - loc_in_host.y));
    in.viewport_bounds = ContentWindowDragRect{
        mcv_in_widget.x(), mcv_in_widget.y(), mcv_in_widget.width(),
        mcv_in_widget.height()};
    if (rwhv) {
      in.pane_bounds = ViewRectInHostTopDownDip(rwhv, event_win, host_win, host_h);
    }

    state_machine_.OnMouseDown(in);
    if (state_machine_.is_pending()) {
      last_screen_pt_ = [event_win convertPointToScreen:[event locationInWindow]];
      has_last_screen_pt_ = true;
    }
  }

  bool OnLeftMouseDragged(NSEvent* event,
                          NSWindow* event_win,
                          NSWindow* host_win) {
    if (!state_machine_.is_pending()) {
      return false;
    }
    const NSPoint cur_screen =
        [event_win convertPointToScreen:[event locationInWindow]];
    double dx = 0.0;
    double dy = 0.0;
    if (has_last_screen_pt_) {
      dx = cur_screen.x - last_screen_pt_.x;
      dy = cur_screen.y - last_screen_pt_.y;
    } else {
      dx = [event deltaX];
      dy = [event deltaY];
    }
    last_screen_pt_ = cur_screen;
    has_last_screen_pt_ = true;

    const auto action =
        state_machine_.OnMouseDragged(dx, dy, IsDefaultArrowCursor());
    if (action == ContentWindowDragAction::kStartWindowDrag) {
      has_last_screen_pt_ = false;
      [host_win performWindowDragWithEvent:event];
      return true;
    }
    return false;
  }

  raw_ptr<ZanShellView> shell_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<views::Widget> host_widget_;
  raw_ptr<views::View> multi_contents_view_;
  id monitor_ = nil;
  ContentWindowDragStateMachine state_machine_;
  NSPoint last_screen_pt_ = NSZeroPoint;
  bool has_last_screen_pt_ = false;
  base::WeakPtrFactory<MacContentWindowDragController> weak_factory_{this};
};

}  // namespace

std::unique_ptr<ZanContentWindowDragController>
CreateContentWindowDragController(ZanShellView* shell_view,
                                  BrowserWindowInterface* browser,
                                  views::Widget* host_widget,
                                  views::View* multi_contents_view) {
  if (!shell_view || !host_widget || host_widget->IsClosed()) {
    return nullptr;
  }
  return std::make_unique<MacContentWindowDragController>(
      shell_view, browser, host_widget, multi_contents_view);
}

}  // namespace zan
