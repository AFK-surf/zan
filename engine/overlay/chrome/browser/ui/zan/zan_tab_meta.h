#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_

#include <cstdint>
#include <string>

#include "base/values.h"

class BrowserWindowInterface;
class SkBitmap;

namespace content {
class WebContents;
}

namespace zan {

void PopulateTabMeta(content::WebContents* wc, base::DictValue& entry);
bool PushFaviconBitmapIfChanged(const std::string& scope,
                                const std::string& host_key,
                                const SkBitmap& bitmap,
                                uintptr_t source_key = 0,
                                bool overwrite_existing = true);
bool SyncFaviconForWebContents(content::WebContents* wc,
                               const std::string& scope);
void ForgetFaviconSource(const content::WebContents* wc);
void ForgetFaviconScope(const std::string& scope);
bool IsFaviconHostCached(const std::string& scope,
                         const std::string& host_key);
bool SetTabMuted(content::WebContents* wc, bool muted);
bool SetTabZoom(content::WebContents* wc, int percent);
bool DuplicateTabAtIndex(BrowserWindowInterface* browser, int index);
bool DiscardTabContents(content::WebContents* wc);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_
