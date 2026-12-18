#include "chrome/browser/ui/zan/zan_content_window_drag.h"

namespace zan {

std::unique_ptr<ZanContentWindowDragController>
CreateContentWindowDragController(ZanShellView* /*shell_view*/,
                                  BrowserWindowInterface* /*browser*/,
                                  views::Widget* /*host_widget*/,
                                  views::View* /*multi_contents_view*/) {
  return nullptr;
}

}  // namespace zan
