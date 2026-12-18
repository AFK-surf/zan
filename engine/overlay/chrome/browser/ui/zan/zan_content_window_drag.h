#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTENT_WINDOW_DRAG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTENT_WINDOW_DRAG_H_

#include <memory>

class BrowserWindowInterface;

namespace views {
class View;
class Widget;
}  // namespace views

namespace zan {

class ZanShellView;

// Per-window controller that enables Arc-style window dragging from the top
// blank strip of web content (DOM pages and full-viewport <canvas> apps).
// Owned by ZanShellView and torn down before widget destruction.
class ZanContentWindowDragController {
 public:
  virtual ~ZanContentWindowDragController() = default;

  virtual void SetViewportView(views::View* multi_contents_view) = 0;
  virtual void ResetDragState() = 0;
};

std::unique_ptr<ZanContentWindowDragController>
CreateContentWindowDragController(ZanShellView* shell_view,
                                  BrowserWindowInterface* browser,
                                  views::Widget* host_widget,
                                  views::View* multi_contents_view);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTENT_WINDOW_DRAG_H_
