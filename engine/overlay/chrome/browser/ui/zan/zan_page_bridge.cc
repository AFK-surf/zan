#include "chrome/browser/ui/zan/zan_page_bridge.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/download/download_prefs.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/chrome_isolated_world_ids.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_constants.h"

namespace zan {

namespace {

struct CaptureWriteResult {
  bool ok = false;
  std::string error;
  std::string path;
  std::string filename;
  int width = 0;
  int height = 0;
  double size_bytes = 0;
};

CaptureWriteResult EncodeAndSavePngOnPool(SkBitmap bitmap,
                                          base::FilePath download_dir) {
  CaptureWriteResult out;
  if (bitmap.drawsNothing() || bitmap.width() <= 0 || bitmap.height() <= 0) {
    out.error = "empty_capture";
    return out;
  }
  auto encoded = gfx::PNGCodec::EncodeBGRASkBitmap(
      bitmap, /*discard_transparency=*/false);
  if (!encoded || encoded->empty()) {
    out.error = "png_encode_failed";
    return out;
  }
  if (download_dir.empty() || !base::CreateDirectory(download_dir)) {
    out.error = "download_dir_unavailable";
    return out;
  }

  base::Time::Exploded now;
  base::Time::Now().LocalExplode(&now);
  std::string base_name = base::StringPrintf(
      "zan-capture-%04d%02d%02d-%02d%02d%02d-%03d", now.year, now.month,
      now.day_of_month, now.hour, now.minute, now.second, now.millisecond);

  base::File file;
  std::string filename;
  base::FilePath full_path;
  for (int attempt = 0; attempt < 32; ++attempt) {
    filename = attempt == 0 ? base_name + ".png"
                            : base::StringPrintf("%s-%d.png", base_name.c_str(),
                                                 attempt);
    full_path = download_dir.AppendASCII(filename);
    file.Initialize(full_path,
                    base::File::FLAG_CREATE | base::File::FLAG_WRITE);
    if (file.IsValid()) {
      break;
    }
    if (file.error_details() != base::File::FILE_ERROR_EXISTS) {
      break;
    }
  }
  if (!file.IsValid() || !file.WriteAtCurrentPosAndCheck(*encoded)) {
    out.error = "write_capture_failed";
    return out;
  }

  out.ok = true;
  out.path = full_path.AsUTF8Unsafe();
  out.filename = filename;
  out.width = bitmap.width();
  out.height = bitmap.height();
  out.size_bytes = static_cast<double>(encoded->size());
  return out;
}

}  // namespace

bool IsScriptableWebUrl(const content::WebContents* wc) {
  if (!wc) {
    return false;
  }
  content::RenderFrameHost* rfh =
      const_cast<content::WebContents*>(wc)->GetPrimaryMainFrame();
  if (!rfh || !rfh->IsRenderFrameLive() || rfh->IsErrorDocument()) {
    return false;
  }
  const GURL& committed_url = rfh->GetLastCommittedURL();
  if (!committed_url.is_valid() || !committed_url.SchemeIsHTTPOrHTTPS()) {
    return false;
  }
  const url::Origin& origin = rfh->GetLastCommittedOrigin();
  return !origin.opaque() && (origin.scheme() == url::kHttpScheme ||
                              origin.scheme() == url::kHttpsScheme);
}

void InjectStyle(content::WebContents* wc,
                 const std::string& css,
                 const std::string& key,
                 PageResultCallback callback) {
  if (!wc || key.empty()) {
    std::move(callback).Run(false, base::Value("invalid_style_args"));
    return;
  }
  if (!IsScriptableWebUrl(wc)) {
    std::move(callback).Run(false, base::Value("restricted_url"));
    return;
  }
  content::RenderFrameHost* rfh = wc->GetPrimaryMainFrame();
  if (!rfh || !rfh->IsRenderFrameLive()) {
    std::move(callback).Run(false, base::Value("frame_unavailable"));
    return;
  }
  auto key_json = base::WriteJson(base::Value(key));
  auto css_json = base::WriteJson(base::Value(css));
  if (!key_json || !css_json) {
    std::move(callback).Run(false, base::Value("json_encode_failed"));
    return;
  }

  std::string script =
      "((k, c) => {"
      "  const attr = 'data-zan-style-key';"
      "  let el = null;"
      "  for (const s of document.querySelectorAll('style[' + attr + ']')) {"
      "    if (s.getAttribute(attr) === k) { el = s; break; }"
      "  }"
      "  if (!el) {"
      "    el = document.createElement('style');"
      "    el.setAttribute(attr, k);"
      "    (document.head || document.documentElement).appendChild(el);"
      "  }"
      "  el.textContent = c;"
      "  return true;"
      "})(" +
      *key_json + "," + *css_json + ");";

  rfh->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(script),
      base::BindOnce(
          [](PageResultCallback cb, base::Value val) {
            if (val.is_bool() && val.GetBool()) {
              std::move(cb).Run(true, base::Value(true));
            } else {
              std::move(cb).Run(false, base::Value("inject_style_failed"));
            }
          },
          std::move(callback)),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void RemoveStyle(content::WebContents* wc,
                 const std::string& key,
                 PageResultCallback callback) {
  if (!wc || key.empty()) {
    std::move(callback).Run(false, base::Value("invalid_style_args"));
    return;
  }
  if (!IsScriptableWebUrl(wc)) {
    std::move(callback).Run(false, base::Value("restricted_url"));
    return;
  }
  content::RenderFrameHost* rfh = wc->GetPrimaryMainFrame();
  if (!rfh || !rfh->IsRenderFrameLive()) {
    std::move(callback).Run(false, base::Value("frame_unavailable"));
    return;
  }
  auto key_json = base::WriteJson(base::Value(key));
  if (!key_json) {
    std::move(callback).Run(false, base::Value("json_encode_failed"));
    return;
  }

  std::string script =
      "((k) => {"
      "  const attr = 'data-zan-style-key';"
      "  let removed = false;"
      "  for (const s of document.querySelectorAll('style[' + attr + ']')) {"
      "    if (s.getAttribute(attr) === k) { s.remove(); removed = true; }"
      "  }"
      "  return removed;"
      "})(" +
      *key_json + ");";

  rfh->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(script),
      base::BindOnce(
          [](PageResultCallback cb, base::Value val) {
            std::move(cb).Run(
                true, base::Value(val.is_bool() ? val.GetBool() : false));
          },
          std::move(callback)),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void ExtractReadableText(content::WebContents* wc,
                         PageResultCallback callback) {
  if (!wc) {
    std::move(callback).Run(false, base::Value("tab_not_found"));
    return;
  }
  if (!IsScriptableWebUrl(wc)) {
    std::move(callback).Run(false, base::Value("restricted_url"));
    return;
  }
  content::RenderFrameHost* rfh = wc->GetPrimaryMainFrame();
  if (!rfh || !rfh->IsRenderFrameLive()) {
    std::move(callback).Run(false, base::Value("frame_unavailable"));
    return;
  }

  static constexpr char16_t kExtractScript[] = uR"JS(
(() => {
  const root =
    document.querySelector('article') ||
    document.querySelector('main') ||
    document.querySelector('[role="main"]') ||
    document.body;
  if (!root) {
    return { title: document.title || '', url: location.href, byline: '', excerpt: '', text: '', wordCount: 0 };
  }
  const clone = root.cloneNode(true);
  for (const sel of ['script', 'style', 'noscript', 'iframe', 'svg', 'nav', 'footer', 'aside']) {
    for (const el of clone.querySelectorAll(sel)) el.remove();
  }
  const raw = (clone.innerText || clone.textContent || '')
    .replace(/\r\n/g, '\n')
    .replace(/\n{3,}/g, '\n\n')
    .trim();
  const text = raw.length > 200000 ? raw.slice(0, 200000) : raw;
  const authorMeta = document.querySelector('meta[name="author"]');
  const descMeta = document.querySelector('meta[name="description"]');
  const words = text ? text.split(/\s+/).filter(Boolean).length : 0;
  return {
    title: document.title || '',
    url: location.href,
    byline: authorMeta ? (authorMeta.getAttribute('content') || '') : '',
    excerpt: descMeta ? (descMeta.getAttribute('content') || '') : text.slice(0, 240),
    text,
    wordCount: words,
  };
})();
)JS";

  rfh->ExecuteJavaScriptInIsolatedWorld(
      kExtractScript,
      base::BindOnce(
          [](PageResultCallback cb, base::Value val) {
            if (!val.is_dict()) {
              std::move(cb).Run(false, base::Value("extract_failed"));
              return;
            }
            std::move(cb).Run(true, std::move(val));
          },
          std::move(callback)),
      ISOLATED_WORLD_ID_CHROME_INTERNAL);
}

void CaptureVisibleTab(Profile* profile,
                       content::WebContents* wc,
                       PageResultCallback callback) {
  if (!profile || !wc) {
    std::move(callback).Run(false, base::Value("tab_not_found"));
    return;
  }
  if (profile->GetPrefs() &&
      profile->GetPrefs()->GetBoolean(prefs::kDisableScreenshots)) {
    std::move(callback).Run(false, base::Value("screenshots_disabled"));
    return;
  }
  if (wc->GetVisibility() != content::Visibility::VISIBLE) {
    std::move(callback).Run(false, base::Value("tab_not_visible"));
    return;
  }
  if (!IsScriptableWebUrl(wc)) {
    std::move(callback).Run(false, base::Value("restricted_url"));
    return;
  }
  content::RenderWidgetHostView* view = wc->GetRenderWidgetHostView();
  if (!view || !view->IsSurfaceAvailableForCopy()) {
    std::move(callback).Run(false, base::Value("surface_unavailable"));
    return;
  }
  base::FilePath download_dir =
      DownloadPrefs::FromBrowserContext(profile)->DownloadPath();

  view->CopyFromSurface(
      gfx::Rect(), gfx::Size(), base::Seconds(5),
      base::BindOnce(
          [](base::FilePath dir, PageResultCallback cb,
             const content::CopyFromSurfaceResult& result) {
            if (!result.has_value()) {
              std::move(cb).Run(false, base::Value("capture_failed"));
              return;
            }
            base::ThreadPool::PostTaskAndReplyWithResult(
                FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
                base::BindOnce(&EncodeAndSavePngOnPool, result->bitmap,
                               std::move(dir)),
                base::BindOnce(
                    [](PageResultCallback inner_cb, CaptureWriteResult res) {
                      if (!res.ok) {
                        std::move(inner_cb).Run(false, base::Value(res.error));
                        return;
                      }
                      base::DictValue dict;
                      dict.Set("path", res.path);
                      dict.Set("filename", res.filename);
                      dict.Set("width", res.width);
                      dict.Set("height", res.height);
                      dict.Set("sizeBytes", res.size_bytes);
                      std::move(inner_cb).Run(true,
                                              base::Value(std::move(dict)));
                    },
                    std::move(cb)));
          },
          std::move(download_dir), std::move(callback)));
}

}  // namespace zan
