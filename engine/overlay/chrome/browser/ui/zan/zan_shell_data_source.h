#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_DATA_SOURCE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_DATA_SOURCE_H_

#include <string>

#include "base/files/file_path.h"
#include "content/public/browser/url_data_source.h"

namespace zan {

class ZanShellDataSource : public content::URLDataSource {
 public:
  explicit ZanShellDataSource(base::FilePath shell_dir);
  ZanShellDataSource(const ZanShellDataSource&) = delete;
  ZanShellDataSource& operator=(const ZanShellDataSource&) = delete;
  ~ZanShellDataSource() override;

  std::string GetSource() override;
  void StartDataRequest(
      const GURL& url,
      const content::WebContents::Getter& wc_getter,
      content::URLDataSource::GotDataCallback callback) override;
  std::string GetMimeType(const GURL& url) override;
  bool ShouldServeMimeTypeAsContentTypeHeader() override;
  bool AllowCaching() override;
  std::string GetContentSecurityPolicy(
      network::mojom::CSPDirectiveName directive) override;

 private:
  base::FilePath shell_dir_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_DATA_SOURCE_H_
