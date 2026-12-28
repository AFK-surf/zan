#!/usr/bin/env python3
"""Lay the glass behind a window with the production AppKit code and look at the view tree it leaves."""
import os
import pathlib
import subprocess
import sys
import tempfile

from cpp_host_harness import cxx_command, extract_slice

ROOT = pathlib.Path(__file__).resolve().parents[2]
MAC_MM = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm"

# The system's glass is reached by name, so a stand-in class (or none, as before macOS 26) runs the same on every Mac.
FIXTURE = r"""
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>

@interface FakeGlass : NSView
@property NSInteger style;
@property CGFloat cornerRadius;
@end
@implementation FakeGlass
@end

static bool g_has_system_glass = true;
static Class FakeClassFromString(NSString* name) {
  return g_has_system_glass && [name isEqualToString:@"NSGlassEffectView"] ? FakeGlass.class : nil;
}
#define NSClassFromString FakeClassFromString

namespace views {
struct NativeWindow {
  NSWindow* window;
  NSWindow* GetNativeNSWindow() const { return window; }
};
class Widget {
 public:
  explicit Widget(NSWindow* window) : window_{window} {}
  NativeWindow GetNativeWindow() const { return window_; }
 private:
  NativeWindow window_;
};
}  // namespace views

namespace zan {
void SetWindowGlassRegionPlatform(views::Widget*, int, int, int, int, int, bool, double, int layers = 1);
#include "glass.inc"
}  // namespace zan

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

static NSString* Tree(NSView* content) {
  NSMutableArray* names = [NSMutableArray array];
  for (NSView* v in content.subviews) [names addObject:v.identifier];
  return [names componentsJoinedByString:@","];
}

int main() {
  @autoreleasepool {
    [NSApplication sharedApplication];
    NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 400, 300)
                                                   styleMask:NSWindowStyleMaskBorderless
                                                     backing:NSBackingStoreBuffered
                                                       defer:YES];
    window.releasedWhenClosed = NO;
    NSView* content = window.contentView;
    NSView* host = [[NSView alloc] initWithFrame:content.bounds];
    host.identifier = @"host";
    [content addSubview:host];
    views::Widget widget(window);
    auto lay = [&](int w, int h, bool dark, double alpha, int layers) {
      zan::SetWindowGlassRegionPlatform(&widget, 10, 20, w, h, 16, dark, alpha, layers);
    };
    NSString* const two = @"zan-glass-region,zan-glass-region-2,host";
    NSString* const one = @"zan-glass-region,host";

    // Two sheets, both under what the window draws, both on the region.
    lay(200, 100, false, 0.5, 2);
    CHECK([Tree(content) isEqualToString:two]);
    NSArray* laid = [content.subviews subarrayWithRange:NSMakeRange(0, 2)];
    for (FakeGlass* sheet in laid) {
      CHECK(NSEqualRects(sheet.frame, NSMakeRect(10, 180, 200, 100)));
      CHECK(sheet.alphaValue == 0.5 && sheet.cornerRadius == 16);
      CHECK([sheet.appearance.name isEqualToString:NSAppearanceNameAqua]);
    }

    // The opening's frames move the same two views.
    lay(240, 120, true, 1.0, 2);
    CHECK([Tree(content) isEqualToString:two]);
    for (NSUInteger i = 0; i < 2; ++i) {
      NSView* sheet = content.subviews[i];
      CHECK(sheet == laid[i] && NSEqualRects(sheet.frame, NSMakeRect(10, 160, 240, 120)));
      CHECK(sheet.alphaValue == 1.0 && [sheet.appearance.name isEqualToString:NSAppearanceNameDarkAqua]);
    }

    // One sheet asked for lets the second go; asked for again, it is back over the first.
    lay(240, 120, true, 1.0, 1);
    CHECK([Tree(content) isEqualToString:one]);
    lay(240, 120, true, 1.0, 2);
    CHECK([Tree(content) isEqualToString:two]);

    // An empty region takes both away, whatever it says of `layers`.
    zan::SetWindowGlassRegionPlatform(&widget, 0, 0, 0, 0, 0, false, 1.0);
    CHECK([Tree(content) isEqualToString:@"host"]);
    lay(200, 100, false, 1.0, 2);
    lay(0, 0, false, 1.0, 2);
    CHECK([Tree(content) isEqualToString:@"host"]);

    // Before macOS 26: one sheet of the frosted material.
    g_has_system_glass = false;
    lay(200, 100, false, 1.0, 2);
    CHECK([Tree(content) isEqualToString:one]);
    CHECK([content.subviews[0] isKindOfClass:NSVisualEffectView.class]);
  }
  std::puts("window_glass_sheets_test: OK");
}
"""


def main() -> int:
    if sys.platform != "darwin":
        print("window_glass_sheets_test: skipped (AppKit)")
        return 0
    glass = extract_slice(MAC_MM.read_text(encoding="utf-8"), "namespace {\n\n// Lays, moves",
                          "void SyncInvarNativeViewBoundsPlatform(")
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        (work / "glass.inc").write_text(glass, encoding="utf-8")
        (work / "main.mm").write_text(FIXTURE, encoding="utf-8")
        exe = work / "window_glass_sheets_test"
        subprocess.run([*cxx_command(os.environ.get("CXX", "clang++")), "-std=c++20", "-fobjc-arc", "-Wall", "-Wextra",
                        "-Werror", "-fsanitize=address,undefined", "-I" + tmp, str(work / "main.mm"),
                        "-framework", "Cocoa", "-framework", "QuartzCore", "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
