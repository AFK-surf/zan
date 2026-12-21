"""Exercise the Windows standalone DWM path without a Windows desktop."""
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice

win = (ZAN_DIR / "zan_window_backdrop_win.cc").read_text()
host = (ZAN_DIR / "zan_little_zan.cc").read_text()
apply = extract_slice(host, "  void ApplyFrame() {", "  void Push() {")
constants = extract_slice(win, "constexpr DWORD kDwmwa", "struct BackdropEntryWin")
renderer = extract_slice(win, "bool IsSoftwareRendererWin(", "void NotifyBackdropChanged(")
standalone = extract_slice(win, "void DetachStandaloneWindowBackdropWin(",
                           "void AttachWindowBackdropWin(")

compile_and_run(r'''
#include <cassert>
#include <memory>
#include <string>
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_window_backdrop_policy.h"
#define BUILDFLAG(flag) flag
#define IS_WIN 1
#define IS_MAC 0
using HWND = int;
using DWORD = unsigned;
using BOOL = int;
constexpr int TRUE = 1, FALSE = 0, GWL_EXSTYLE = 0, WS_EX_NOREDIRECTIONBITMAP = 1;
bool no_redirection = true, reduce = false, fail = false;
int GetWindowLongPtr(HWND, int) { return no_redirection; }
bool ShouldReduceTransparencyWin() { return reduce; }
bool IsShellEnabled() { return true; }
const char kDisableZanBackdropSwitch[] = "disable-zan-backdrop";
namespace base {
namespace win {
enum class Version { WIN10, WIN11_22H2 };
Version version = Version::WIN11_22H2;
Version GetVersion() { return version; }
}
struct CommandLine {
  std::string flag, angle;
  static CommandLine* ForCurrentProcess() { static CommandLine cmd; return &cmd; }
  bool HasSwitch(const char* name) const { return flag == name; }
  std::string GetSwitchValueASCII(const char*) const { return angle; }
};
}
namespace content {
struct GpuDataManager {
  bool enabled = true;
  static GpuDataManager* GetInstance() { static GpuDataManager gpu; return &gpu; }
  bool HardwareAccelerationEnabled() const { return enabled; }
};
}
namespace ui { struct Compositor {}; }
namespace views {
struct Widget {
  ui::Compositor compositor;
  bool fullscreen = false;
  bool fills = true;
  Widget* GetNativeWindow() { return this; }
  void SetFillsBoundsCompletely(bool value) { fills = value; }
  bool IsFullscreen() const { return fullscreen; }
  ui::Compositor* GetCompositor() { return &compositor; }
};
HWND HWNDForWidget(Widget*) { return 1; }
}
struct Profile {
  bool off_record = false, guest = false;
  bool IsOffTheRecord() const { return off_record; }
  bool IsGuestSession() const { return guest; }
};
DWORD type = 2;
BOOL dark = FALSE;
bool SUCCEEDED(int hr) { return hr >= 0; }
int DwmSetWindowAttribute(HWND, DWORD attr, const void* data, unsigned) {
  if (attr == 20) dark = *static_cast<const BOOL*>(data);
  if (attr == 38) {
    auto next = *static_cast<const DWORD*>(data);
    if (next == 3 && fail) return -1;
    type = next;
  }
  return 0;
}
namespace zan {
''' + constants + renderer + standalone + r'''
constexpr unsigned SK_ColorWHITE = 0xFFFFFFFF;
unsigned SkColorSetRGB(unsigned r, unsigned g, unsigned b) {
  return 0xFF000000 | (r << 16) | (g << 8) | b;
}
struct SkColor4f { static unsigned FromColor(unsigned rgb) { return rgb; } };
struct Host {
  std::unique_ptr<views::Widget> widget_;
  Profile* profile_;
  FrameThemeSpec frame_, painted;
  bool window_translucent_ = false;
  int pushes = 0;
  unsigned card = 0;
  Host* backing_ = this;
  Host* layer() { return this; }
  Host* AsSolidColor() { return this; }
  void SetColor(unsigned rgb) { card = rgb; }
  Host* GetContentsView() { return this; }
  FrameThemeSpec CreateZanFrameThemeBackground(FrameThemeSpec frame) { return frame; }
  void SetBackground(FrameThemeSpec frame) { painted = frame; }
  void SchedulePaint() {}
  void Push() { ++pushes; }
''' + apply + r'''
};
}
int main() {
  Profile profile;
  zan::Host host;
  host.profile_ = &profile;
  host.ApplyFrame();
  assert(host.pushes == 0 && !host.painted.translucent);
  host.widget_ = std::make_unique<views::Widget>();
  auto& widget = *host.widget_;
  assert(type == zan::kDwmsbtMainWindow);
  auto sync = [&](bool want, bool night = false) {
    const int pushes = host.pushes + (host.window_translucent_ != want);
    host.frame_.dark = night;
    host.ApplyFrame();
    assert(host.pushes == pushes && host.window_translucent_ == want);
    assert(host.painted.translucent == want && widget.fills != want);
    assert(host.card == (night ? 0xFF1B1D1Fu : 0xFFFFFFFFu));
    assert(type == (want ? 3u : 1u));
    if (want) assert(dark == night);
  };
  sync(true);
  assert(host.painted.alpha == 0.0);
  host.frame_.translucent = true;
  host.frame_.alpha = 0.45;
  sync(true, true);
  assert(host.painted.alpha == 0.45);
  sync(true);
  for (bool* block : {&reduce, &widget.fullscreen, &profile.off_record,
                      &profile.guest, &fail}) {
    *block = true;
    sync(false);
    assert(host.painted.alpha == 1.0);
    *block = false;
    sync(true);
  }
  auto* cmd = base::CommandLine::ForCurrentProcess();
  for (auto flag : {"disable-gpu", "disable-zan-backdrop"}) {
    cmd->flag = flag;
    sync(false);
  }
  cmd->flag.clear();
  for (auto angle : {"d3d11-warp", "swiftshader", "swiftshader-webgl"}) {
    cmd->angle = angle;
    sync(false);
  }
  cmd->angle.clear();
  for (bool* required : {&no_redirection, &content::GpuDataManager::GetInstance()->enabled}) {
    *required = false;
    sync(false);
    *required = true;
  }
  base::win::version = base::win::Version::WIN10;
  sync(false);
  base::win::version = base::win::Version::WIN11_22H2;
  sync(true);
  zan::DetachStandaloneWindowBackdropWin(1);
  assert(type == 1);
}
''', "little_zan_backdrop")
