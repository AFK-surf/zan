#include "chrome/browser/ui/zan/zan_download_thumbnail_platform.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <Foundation/Foundation.h>
#include <ImageIO/ImageIO.h>
#include <QuickLookThumbnailing/QuickLookThumbnailing.h>

#include <utility>
#include <vector>

#include "base/apple/scoped_cftyperef.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/sys_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "chrome/browser/ui/zan/zan_download_thumbnail_policy.h"

namespace zan {
namespace {

bool IsSafeLocalThumbnailUrlMac(NSURL* url) {
  if (!url || !url.isFileURL) return false;
  NSNumber* is_reg = nil;
  if (![url getResourceValue:&is_reg forKey:NSURLIsRegularFileKey error:nil] || !is_reg.boolValue) {
    return false;
  }
  NSNumber* is_local = nil;
  if ([url getResourceValue:&is_local forKey:NSURLVolumeIsLocalKey error:nil] && is_local && !is_local.boolValue) {
    return false;
  }
  NSNumber* is_ubiq = nil;
  if ([url getResourceValue:&is_ubiq forKey:NSURLIsUbiquitousItemKey error:nil] && is_ubiq && is_ubiq.boolValue) {
    NSString* st = nil;
    if ([url getResourceValue:&st forKey:NSURLUbiquitousItemDownloadingStatusKey error:nil] &&
        st && [st isEqualToString:NSURLUbiquitousItemDownloadingStatusNotDownloaded]) {
      return false;
    }
  }
  NSNumber* sz = nil;
  if (![url getResourceValue:&sz forKey:NSURLFileSizeKey error:nil] || !sz) return false;
  const unsigned long long bytes = sz.unsignedLongLongValue;
  return bytes > 0ull && bytes <= kZanDownloadThumbMaxFileBytes;
}

std::vector<uint8_t> CropAndEncodeCgImageToPng(CGImageRef cg_image, int target_px) {
  if (!cg_image) return {};
  const auto plan = ComputeDownloadThumbSquareCrop(
      static_cast<int>(CGImageGetWidth(cg_image)), static_cast<int>(CGImageGetHeight(cg_image)), target_px);
  if (!plan.valid) return {};

  base::apple::ScopedCFTypeRef<CGImageRef> cropped;
  CGImageRef square_img = cg_image;
  if (plan.needs_crop) {
    cropped.reset(CGImageCreateWithImageInRect(
        cg_image, CGRectMake(plan.crop_x, plan.crop_y, plan.crop_side, plan.crop_side)));
    if (!cropped) return {};
    square_img = cropped.get();
  }
  base::apple::ScopedCFTypeRef<CGImageRef> resized;
  CGImageRef out_img = square_img;
  if (plan.needs_resize) {
    base::apple::ScopedCFTypeRef<CGColorSpaceRef> cs(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    if (!cs) return {};
    base::apple::ScopedCFTypeRef<CGContextRef> ctx(CGBitmapContextCreate(
        nullptr, static_cast<size_t>(plan.out_side), static_cast<size_t>(plan.out_side), 8, 0, cs.get(),
        static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Host)));
    if (!ctx) return {};
    CGContextSetInterpolationQuality(ctx.get(), kCGInterpolationHigh);
    CGContextDrawImage(ctx.get(), CGRectMake(0, 0, plan.out_side, plan.out_side), square_img);
    resized.reset(CGBitmapContextCreateImage(ctx.get()));
    if (!resized) return {};
    out_img = resized.get();
  }

  base::apple::ScopedCFTypeRef<CFMutableDataRef> data(CFDataCreateMutable(kCFAllocatorDefault, 0));
  if (!data) return {};
  base::apple::ScopedCFTypeRef<CGImageDestinationRef> dest(
      CGImageDestinationCreateWithData(data.get(), CFSTR("public.png"), 1, nullptr));
  if (!dest) return {};
  CGImageDestinationAddImage(dest.get(), out_img, nullptr);
  if (!CGImageDestinationFinalize(dest.get())) return {};
  const CFIndex len = CFDataGetLength(data.get());
  const uint8_t* ptr = CFDataGetBytePtr(data.get());
  if (!ptr || len <= 0 || static_cast<size_t>(len) > kZanDownloadThumbMaxPngBytes) return {};
  const auto bytes = UNSAFE_BUFFERS(base::span<const uint8_t>(ptr, static_cast<size_t>(len)));
  return std::vector<uint8_t>(bytes.begin(), bytes.end());
}

void StartQuickLookOnWorker(base::FilePath path,
                            int pixel_size,
                            scoped_refptr<base::SequencedTaskRunner> reply_runner,
                            base::OnceCallback<void(std::vector<uint8_t>)> callback) {
  @autoreleasepool {
    NSString* ns_path = base::SysUTF8ToNSString(path.AsUTF8Unsafe());
    NSURL* url = (ns_path && ns_path.length > 0) ? [NSURL fileURLWithPath:ns_path isDirectory:NO] : nil;
    if (!IsSafeLocalThumbnailUrlMac(url)) {
      reply_runner->PostTask(FROM_HERE, base::BindOnce(std::move(callback), std::vector<uint8_t>()));
      return;
    }
    const CGFloat req = static_cast<CGFloat>(kZanDownloadThumbMacRequestSize);
    QLThumbnailGenerationRequest* request = [[QLThumbnailGenerationRequest alloc]
        initWithFileAtURL:url
                     size:CGSizeMake(req, req)
                    scale:1.0
        representationTypes:QLThumbnailGenerationRequestRepresentationTypeThumbnail];
    request.iconMode = NO;

    __block base::OnceCallback<void(std::vector<uint8_t>)> reply_cb = std::move(callback);
    [[QLThumbnailGenerator sharedGenerator]
        generateBestRepresentationForRequest:request
                           completionHandler:^(QLThumbnailRepresentation* _Nullable rep, NSError* _Nullable err) {
                             std::vector<uint8_t> png;
                             if (!err && rep && rep.type == QLThumbnailRepresentationTypeThumbnail) {
                               png = CropAndEncodeCgImageToPng(rep.CGImage, pixel_size);
                             }
                             if (reply_cb) {
                               reply_runner->PostTask(FROM_HERE, base::BindOnce(std::move(reply_cb), std::move(png)));
                             }
                           }];
  }
}

}  // namespace

void GenerateDownloadThumbnailAsync(const base::FilePath& path,
                                    int pixel_size,
                                    base::OnceCallback<void(std::vector<uint8_t>)> callback) {
  auto reply_runner = base::SequencedTaskRunner::GetCurrentDefault();
  if (path.empty() || pixel_size <= 0) {
    reply_runner->PostTask(FROM_HERE, base::BindOnce(std::move(callback), std::vector<uint8_t>()));
    return;
  }
  base::ThreadPool::PostTask(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::BEST_EFFORT, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&StartQuickLookOnWorker, path, pixel_size, std::move(reply_runner), std::move(callback)));
}

}  // namespace zan
