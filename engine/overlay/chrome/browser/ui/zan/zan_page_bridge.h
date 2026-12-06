#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PAGE_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PAGE_BRIDGE_H_

#include <string>

#include "base/functional/callback.h"
#include "base/values.h"

class Profile;

namespace content {
class WebContents;
}

namespace zan {

using PageResultCallback =
    base::OnceCallback<void(bool ok, base::Value result_or_error)>;

bool IsScriptableWebUrl(const content::WebContents* wc);

void InjectStyle(content::WebContents* wc,
                 const std::string& css,
                 const std::string& key,
                 PageResultCallback callback);

void RemoveStyle(content::WebContents* wc,
                 const std::string& key,
                 PageResultCallback callback);

void ExtractReadableText(content::WebContents* wc, PageResultCallback callback);

void CaptureVisibleTab(Profile* profile,
                       content::WebContents* wc,
                       PageResultCallback callback);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PAGE_BRIDGE_H_
