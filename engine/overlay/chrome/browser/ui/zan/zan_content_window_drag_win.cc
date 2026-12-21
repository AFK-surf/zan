#include "chrome/browser/ui/zan/zan_content_window_drag.h"

#include <windows.h>

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_content_window_drag_policy.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "ui/aura/window.h"
#include "ui/aura/window_observer.h"
#include "ui/events/event.h"
#include "ui/events/event_handler.h"
#include "ui/events/event_target.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"

namespace zan {

namespace {

bool IsDefaultArrowCursorWin() {
  const HCURSOR current = ::GetCursor();
  const HCURSOR arrow = ::LoadCursorW(nullptr, IDC_ARROW);
  return current != nullptr && arrow != nullptr && current == arrow;
}

const aura::Window* FindWebContentAuraWindow(const aura::Window* window) {
  for (const aura::Window* cur = window; cur != nullptr; cur = cur->parent()) {
    if (cur->GetName() == "RenderWidgetHostViewAura") {
      return cur;
    }
  }
  return nullptr;
}

ContentWindowDragRect ToDragRect(const gfx::Rect& r) {
  return ContentWindowDragRect{r.x(), r.y(), r.width(), r.height()};
}

class WinContentWindowDragController final
    : public ZanContentWindowDragController,
      public ui::EventHandler,
      public aura::WindowObserver {
 public:
  WinContentWindowDragController(ZanShellView* shell_view,
                                 BrowserWindowInterface* browser,
                                 views::Widget* host_widget,
                                 views::View* multi_contents_view)
      : shell_view_(shell_view),
        browser_(browser),
        host_widget_(host_widget),
        multi_contents_view_(multi_contents_view) {
    if (host_widget_ && !host_widget_->IsClosed()) {
      if (aura::Window* native_window = host_widget_->GetNativeWindow()) {
        observed_window_ = native_window;
        window_observation_.Observe(native_window);
        native_window->AddPreTargetHandler(
            this, ui::EventTarget::Priority::kSystem);
      }
    }
  }

  ~WinContentWindowDragController() override { DetachWindow(); }

  void SetViewportView(views::View* multi_contents_view) override {
    multi_contents_view_ = multi_contents_view;
  }

  void ResetDragState() override {
    state_machine_.Reset();
    has_last_screen_pt_ = false;
  }

  // aura::WindowObserver:
  void OnWindowDestroying(aura::Window* window) override {
    if (window == observed_window_) {
      DetachWindow();
    }
  }

  // ui::EventHandler:
  void OnMouseEvent(ui::MouseEvent* event) override {
    if (!event || !shell_view_ || !host_widget_ || host_widget_->IsClosed()) {
      return;
    }
    switch (event->type()) {
      case ui::EventType::kMousePressed:
        HandleMousePressed(event);
        break;
      case ui::EventType::kMouseDragged:
        HandleMouseDragged(event);
        break;
      case ui::EventType::kMouseReleased:
      case ui::EventType::kMouseCaptureChanged:
        state_machine_.OnMouseUp();
        has_last_screen_pt_ = false;
        break;
      default:
        break;
    }
  }

 private:
  void DetachWindow() {
    if (observed_window_) {
      observed_window_->RemovePreTargetHandler(this);
      window_observation_.Reset();
      observed_window_ = nullptr;
    }
    ResetDragState();
  }

  gfx::Point EventScreenLocationDip(const ui::MouseEvent* event) const {
    gfx::Point pt = event->root_location();
    if (observed_window_) {
      const aura::Window* root = observed_window_->GetRootWindow();
      const gfx::Rect root_screen =
          root ? root->GetBoundsInScreen() : observed_window_->GetBoundsInScreen();
      pt.Offset(root_screen.x(), root_screen.y());
    }
    return pt;
  }

  void HandleMousePressed(ui::MouseEvent* event) {
    has_last_screen_pt_ = false;
    if (!multi_contents_view_) {
      state_machine_.Reset();
      return;
    }

    auto* target_win = static_cast<aura::Window*>(event->target());
    const aura::Window* rwhv_win = FindWebContentAuraWindow(target_win);
    const gfx::Point screen_pt = EventScreenLocationDip(event);
    const gfx::Rect mcv_screen = multi_contents_view_->GetBoundsInScreen();

    ContentWindowDragStartInput in;
    in.window_movable = !host_widget_->IsFullscreen();
    in.is_normal_window =
        browser_ && browser_->GetType() == BrowserWindowInterface::TYPE_NORMAL;
    in.overlay_or_modal_open =
        shell_view_->overlay() &&
        shell_view_->overlay()->BlocksContentWindowDrag();
    in.is_empty_ntp = shell_view_->IsEmptyNtpShowing();
    in.is_left_button_only = event->IsOnlyLeftMouseButton() &&
                             !event->IsShiftDown() &&
                             !event->IsControlDown() &&
                             !event->IsAltDown() &&
                             !event->IsCommandDown();
    in.hit_web_content = (rwhv_win != nullptr);
    in.is_arrow_cursor = IsDefaultArrowCursorWin();
    in.click_count = event->GetClickCount();
    in.point_x = screen_pt.x();
    in.point_y = screen_pt.y();
    in.viewport_bounds = ToDragRect(mcv_screen);
    if (rwhv_win) {
      in.pane_bounds = ToDragRect(rwhv_win->GetBoundsInScreen());
    }

    state_machine_.OnMouseDown(in);
    if (state_machine_.is_pending()) {
      last_screen_pt_ = screen_pt;
      has_last_screen_pt_ = true;
    }
  }

  void HandleMouseDragged(ui::MouseEvent* event) {
    if (!state_machine_.is_pending()) {
      return;
    }
    const gfx::Point screen_pt = EventScreenLocationDip(event);
    double dx = 0.0;
    double dy = 0.0;
    if (has_last_screen_pt_) {
      dx = static_cast<double>(screen_pt.x() - last_screen_pt_.x());
      dy = static_cast<double>(screen_pt.y() - last_screen_pt_.y());
    }
    last_screen_pt_ = screen_pt;
    has_last_screen_pt_ = true;

    const auto action =
        state_machine_.OnMouseDragged(dx, dy, IsDefaultArrowCursorWin());
    if (action == ContentWindowDragAction::kStartWindowDrag) {
      has_last_screen_pt_ = false;
      event->StopPropagation();
      event->SetHandled();
      HWND host_hwnd = views::HWNDForWidget(host_widget_);
      if (host_hwnd && ::IsWindow(host_hwnd)) {
        ::ReleaseCapture();
        POINT pt{};
        if (::GetCursorPos(&pt)) {
          ::PostMessageW(host_hwnd, WM_NCLBUTTONDOWN, HTCAPTION,
                         MAKELPARAM(pt.x, pt.y));
        }
      }
    }
  }

  raw_ptr<ZanShellView> shell_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<views::Widget> host_widget_;
  raw_ptr<views::View> multi_contents_view_;
  raw_ptr<aura::Window> observed_window_ = nullptr;
  base::ScopedObservation<aura::Window, aura::WindowObserver>
      window_observation_{this};
  ContentWindowDragStateMachine state_machine_;
  gfx::Point last_screen_pt_;
  bool has_last_screen_pt_ = false;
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
  return std::make_unique<WinContentWindowDragController>(
      shell_view, browser, host_widget, multi_contents_view);
}

}  // namespace zan
