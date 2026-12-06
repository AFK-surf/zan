#include "chrome/browser/ui/zan/zan_shell_ui.h"

#include <memory>

#include "chrome/browser/ui/zan/zan_host_handler.h"
#include "chrome/browser/ui/zan/zan_shell_data_source.h"
#include "chrome/browser/ui/zan/zan_shell_tag.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "content/public/browser/url_data_source.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/common/url_constants.h"

namespace zan {

ZanShellUIConfig::ZanShellUIConfig()
    : content::DefaultWebUIConfig<ZanShellUI>(content::kChromeUIScheme,
                                              kZanShellHost) {}

ZanShellUIConfig::~ZanShellUIConfig() = default;

ZanShellUI::ZanShellUI(content::WebUI* web_ui)
    : content::WebUIController(web_ui) {
  content::WebContents* wc = web_ui->GetWebContents();
  content::URLDataSource::Add(wc->GetBrowserContext(),
                              std::make_unique<ZanShellDataSource>(GetShellDir()));

  if (auto* tag = ZanShellWebContentsTag::FromWebContents(wc)) {
    web_ui->AddMessageHandler(std::make_unique<ZanHostHandler>(tag));
  }
}

ZanShellUI::~ZanShellUI() = default;

}  // namespace zan
