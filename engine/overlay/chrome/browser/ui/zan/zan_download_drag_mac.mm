#include "chrome/browser/ui/zan/zan_download_drag_platform.h"

#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <sys/stat.h>

#include "base/files/file_path.h"
#include "base/strings/sys_string_conversions.h"
#include "chrome/browser/ui/zan/zan_download_drag_policy.h"
#include "ui/gfx/native_ui_types.h"
#include "ui/views/widget/widget.h"

@interface ZanDownloadDragSource : NSObject <NSDraggingSource>
@end

@implementation ZanDownloadDragSource

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
  (void)session;
  (void)context;
  return NSDragOperationCopy | NSDragOperationLink;
}

@end

namespace zan {

namespace {

ZanDownloadDragSource* SharedDragSource() {
  static ZanDownloadDragSource* source = [[ZanDownloadDragSource alloc] init];
  return source;
}

NSImage* BuildDragPreviewImageMac(NSString* ns_path,
                                  const std::vector<uint8_t>& thumbnail_png) {
  const CGFloat side = static_cast<CGFloat>(kZanDownloadDragPreviewSizeDip);
  NSImage* image = nil;
  if (!thumbnail_png.empty()) {
    NSData* data = [NSData dataWithBytes:thumbnail_png.data()
                                  length:thumbnail_png.size()];
    if (data) {
      image = [[NSImage alloc] initWithData:data];
    }
  }
  if (!image) {
    // Resolve generic file-type icon by extension via UTType so we never
    // synchronously stat a network/offline volume on the UI thread.
    NSString* ext = ns_path ? [ns_path pathExtension] : nil;
    UTType* ut_type = (ext && ext.length > 0)
                          ? [UTType typeWithFilenameExtension:ext]
                          : nil;
    if (!ut_type) {
      ut_type = UTTypeData;
    }
    image = [[NSWorkspace sharedWorkspace] iconForContentType:ut_type];
  }
  if (image) {
    image.size = NSMakeSize(side, side);
  }
  return image;
}

}  // namespace

ZanDownloadDragDiskProbe ProbeDownloadDragFileOnWorker(
    const base::FilePath& file_path) {
  ZanDownloadDragDiskProbe probe;
  if (file_path.empty()) {
    return probe;
  }
  struct stat st {};
  if (::stat(file_path.value().c_str(), &st) == 0) {
    probe.path_exists_on_disk = true;
    probe.is_directory = S_ISDIR(st.st_mode);
    probe.is_regular_file = S_ISREG(st.st_mode);
  }
  return probe;
}

bool StartDownloadFileDragPlatform(views::Widget* widget,
                                   const base::FilePath& file_path,
                                   const std::string& display_name,
                                   const std::vector<uint8_t>& thumbnail_png) {
  (void)display_name;
  @autoreleasepool {
    if (!widget || widget->IsClosed() || file_path.empty()) {
      return false;
    }
    if (([NSEvent pressedMouseButtons] & 1u) == 0u) {
      return false;
    }
    NSWindow* window = widget->GetNativeWindow().GetNativeNSWindow();
    NSView* content_view = window ? [window contentView] : nil;
    if (!window || !content_view) {
      return false;
    }

    NSString* ns_path = base::SysUTF8ToNSString(file_path.AsUTF8Unsafe());
    NSURL* file_url = (ns_path && ns_path.length > 0)
                          ? [NSURL fileURLWithPath:ns_path isDirectory:NO]
                          : nil;
    if (!file_url) {
      return false;
    }

    // Release any Views mouse capture before AppKit takes over the drag loop.
    widget->ReleaseCapture();

    // NSURL conforms to NSPasteboardWriting and writes NSPasteboardTypeFileURL.
    NSDraggingItem* drag_item =
        [[NSDraggingItem alloc] initWithPasteboardWriter:file_url];
    if (!drag_item) {
      return false;
    }

    NSPoint window_pt = [window mouseLocationOutsideOfEventStream];
    NSPoint view_pt = [content_view convertPoint:window_pt fromView:nil];
    view_pt = [content_view backingAlignedRect:NSMakeRect(view_pt.x, view_pt.y, 0, 0)
                                       options:NSAlignAllEdgesOutward]
                  .origin;

    NSImage* preview = BuildDragPreviewImageMac(ns_path, thumbnail_png);
    const CGFloat side = static_cast<CGFloat>(kZanDownloadDragPreviewSizeDip);
    NSRect frame = NSMakeRect(view_pt.x - side / 2.0, view_pt.y - side / 2.0,
                              side, side);
    [drag_item setDraggingFrame:frame contents:preview];

    NSEvent* current = [NSApp currentEvent];
    const NSTimeInterval ts = current ? [current timestamp] : 0.0;
    NSEvent* drag_event =
        [NSEvent mouseEventWithType:NSEventTypeLeftMouseDragged
                           location:window_pt
                      modifierFlags:0
                          timestamp:ts
                       windowNumber:[window windowNumber]
                            context:nil
                        eventNumber:0
                         clickCount:1
                           pressure:1.0];
    if (!drag_event) {
      return false;
    }

    NSDraggingSession* session =
        [content_view beginDraggingSessionWithItems:@[ drag_item ]
                                              event:drag_event
                                             source:SharedDragSource()];
    return session != nil;
  }
}

}  // namespace zan
