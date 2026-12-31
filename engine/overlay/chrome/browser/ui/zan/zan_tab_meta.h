#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/values.h"

class BrowserWindowInterface;
class SkBitmap;

namespace content {
class BrowserContext;
class WebContents;
}

namespace gfx {
class Image;
}

namespace zan {

void PopulateTabMeta(content::WebContents* wc, base::DictValue& entry);
SkBitmap ExtractBestFaviconBitmap(const gfx::Image& image);
SkBitmap ResizeFaviconBitmapForPush(const SkBitmap& bitmap);
void RequestExtensionFaviconAsync(
    content::BrowserContext* ctx,
    const std::string& scope,
    const std::string& host_key,
    base::OnceClosure on_async_pushed = base::NullCallback());
bool PushFaviconBitmapIfChanged(const std::string& scope,
                                const std::string& host_key,
                                const SkBitmap& bitmap,
                                uintptr_t source_key = 0,
                                bool overwrite_existing = true,
                                bool allow_resolution_downgrade = false,
                                bool persist_to_disk = true);
bool PushPreEncodedFaviconPngIfChanged(const std::string& scope,
                                       const std::string& host_key,
                                       std::span<const uint8_t> png_bytes,
                                       bool overwrite_existing = false,
                                       bool persist_to_disk = false);
bool PushEphemeralSiteIconPngIfChanged(const std::string& scope,
                                       const std::string& raw_key,
                                       std::span<const uint8_t> png_bytes,
                                       bool overwrite_existing = true);
void EraseSiteIcon(const std::string& scope, const std::string& raw_key);
bool SyncFaviconForWebContents(
    content::WebContents* wc,
    const std::string& scope,
    base::OnceClosure on_async_pushed = base::NullCallback());
size_t SyncDeferredFaviconsForWebContents(
    std::span<content::WebContents* const> tabs,
    content::WebContents* active_wc,
    const std::string& scope,
    base::RepeatingClosure on_async_pushed = base::NullCallback());
void ForgetFaviconSource(const content::WebContents* wc);
void ForgetFaviconScope(const std::string& scope);
bool IsFaviconHostCached(const std::string& scope,
                         const std::string& host_key);
bool SetTabMuted(content::WebContents* wc, bool muted);
bool SetTabMediaPlaying(content::WebContents* wc, std::optional<bool> playing);
bool DuplicateTabAtIndex(BrowserWindowInterface* browser, int index);
bool IsTabDiscarded(content::WebContents* wc);
bool DiscardTabExternal(content::WebContents* wc);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_META_H_
