#import <AppKit/AppKit.h>
#include <crt_externs.h>
#include "desktop.hpp"

extern "C" void zan_diag_remote(int sid, int kind, int detail, int64_t us) {
  frame_log::recorder().remote({frame_log::now_ms(), sid, kind, detail, us});
}

extern "C" void* mb_embed_view(int32_t sid);
extern "C" double zan_diag_display_hz(int sid) {
  if (!frame_log::slot(sid)) return 0;
  NSView* view = (__bridge NSView*)mb_embed_view(sid);
  return view.window.screen.maximumFramesPerSecond;
}

namespace frame_log {
fs::path user_data_dir() {
  char** argv = *_NSGetArgv();
  fs::path found;
  for (int i = 1; i < *_NSGetArgc(); ++i) {
    std::string arg(argv[i]);
    if (arg == "--") break;
    if (arg.compare(0, 16, "--user-data-dir=") == 0) found = arg.substr(16);
  }
  return found.is_absolute() ? found : fs::path();
}
std::string os_version() {
  @autoreleasepool {
    auto v = NSProcessInfo.processInfo.operatingSystemVersion;
    return "macOS " + std::to_string(v.majorVersion) + "." + std::to_string(v.minorVersion) +
        "." + std::to_string(v.patchVersion);
  }
}
fs::path choose_destination(int) {
  NSSavePanel* panel = [NSSavePanel savePanel];
  panel.nameFieldStringValue = @"Zan diagnostics.json";
  return [panel runModal] == NSModalResponseOK ? fs::path(panel.URL.fileSystemRepresentation) : fs::path();
}
bool save_atomically(const fs::path& path, const std::string& body) {
  @autoreleasepool {
    NSData* data = [NSData dataWithBytesNoCopy:(void*)body.data() length:body.size() freeWhenDone:NO];
    NSString* name = [NSFileManager.defaultManager stringWithFileSystemRepresentation:path.c_str() length:path.native().size()];
    return [data writeToFile:name options:NSDataWritingAtomic error:nullptr];
  }
}
}  // namespace frame_log
