#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_UI_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_UI_H_

#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/webui_config.h"

namespace zan {

class ZanShellUI;

class ZanShellUIConfig : public content::DefaultWebUIConfig<ZanShellUI> {
 public:
  ZanShellUIConfig();
  ~ZanShellUIConfig() override;
};

class ZanShellUI : public content::WebUIController {
 public:
  explicit ZanShellUI(content::WebUI* web_ui);
  ZanShellUI(const ZanShellUI&) = delete;
  ZanShellUI& operator=(const ZanShellUI&) = delete;
  ~ZanShellUI() override;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_UI_H_
