"""Exercise the actual Zan startup block with a minimal command line."""
import os
from pathlib import Path
import subprocess
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name

root = Path(__file__).resolve().parents[2]
patch = (root / "engine/patches/0001-startup-and-crash.patch").read_text()
start = patch.index("+  // ZAN_AUTO_PIP_FEATURE")
end = patch.index("\n #if BUILDFLAG(IS_WIN)", start)
block = "\n".join(line[1:] for line in patch[start:end].splitlines())
cpp = r'''
#include <cassert>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#define BUILDFLAG(x) 1
namespace switches { enum { kEnableFeatures, kDisableFeatures }; }
namespace base {
enum { TRIM_WHITESPACE, SPLIT_WANT_NONEMPTY };
auto SplitStringPiece(std::string_view list, const char*, int, int) {
  std::vector<std::string_view> result;
  while (!list.empty()) {
    auto i = list.find(',');
    auto token = list.substr(0, i);
    if (!token.empty()) result.push_back(token);
    if (i == list.npos) break;
    list.remove_prefix(i + 1);
  }
  return result;
}
struct CommandLine {
  bool disabled = false;
  bool enable_trial_config = false;
  std::map<int, std::string> args;
  static CommandLine* ForCurrentProcess() { static CommandLine cl; return &cl; }
  bool HasSwitch(std::string_view s) const { return disabled && s=="disable-zan-shell"; }
  std::string GetSwitchValueASCII(int k) { return args[k]; }
  void RemoveSwitch(int k) { args.erase(k); }
  void RemoveSwitch(std::string_view key) {
    assert(key == "enable-field-trial-config");
    enable_trial_config = false;
  }
  void AppendSwitchASCII(int k, std::string v) { assert(args.emplace(k, v).second); }
};
}
void startup(bool is_browser) {
  const auto& command_line = *base::CommandLine::ForCurrentProcess();
''' + block + r'''
}
int main() {
  auto& cl = *base::CommandLine::ForCurrentProcess();
  startup(false);
  cl.disabled = true;
  startup(true);
  assert(cl.args.empty());
  const std::string blocked =
      "WebUIOmniboxAimPopup,WebUIOmniboxPopup,AimEnabled,"
      "AimServerEligibilityEnabled,AimServerRequestOnStartupEnabled,NtpComposebox,"
      "OmniboxEverywhere,IPH_OmniboxEverywhereLensPromo";
  cl.disabled = false;
  startup(true);
  assert(cl.args[1]=="PreloadTopChromeWebUI,Prewarm,TransientKeepAlivePolicy," + blocked);
  assert(cl.args[0]=="BrowserInitiatedAutomaticPictureInPicture,"
                     "SonomaAccessibilityActivationRefinements,OverlayScrollbar:mode/device");
  auto original = cl.args;
  startup(true);
  assert(original==cl.args);
  cl.args = {{0, "OmniboxEverywhere"}};
  cl.enable_trial_config = true;
  original = cl.args;
  startup(false);
  assert(cl.enable_trial_config && cl.args == original);
  cl.disabled = true;
  startup(true);
  assert(cl.enable_trial_config && cl.args == original);
  cl.disabled = false;
  startup(true);
  assert(!cl.enable_trial_config);
  assert(cl.args[1] == "PreloadTopChromeWebUI,Prewarm,TransientKeepAlivePolicy," + blocked);
  cl.args[0]="Prewarm<Study,TransientKeepAlivePolicy:count/1,PreloadTopChromeWebUILessNavigations";
  cl.args[1]="Other,OverlayScrollbar";
  startup(true);
  assert(cl.args[1]=="Other,OverlayScrollbar,PreloadTopChromeWebUI," + blocked);
  assert(cl.args[0].ends_with(",BrowserInitiatedAutomaticPictureInPicture,"
                              "SonomaAccessibilityActivationRefinements"));
  cl.args[0]="PreloadTopChromeWebUI";
  cl.args[1]="Prewarm,TransientKeepAlivePolicy";
  startup(true);
  assert(cl.args[1]=="Prewarm,TransientKeepAlivePolicy," + blocked);
  // Explicit enables and similarly named features cannot bypass the block.
  cl.args[0] = blocked + ",Prewarm,TransientKeepAlivePolicy,PreloadTopChromeWebUI";
  cl.args[1] = "NtpComposeboxExtra,WebUIOmniboxAimPopup<Study";
  startup(true);
  assert(cl.args[1] == "NtpComposeboxExtra,WebUIOmniboxAimPopup<Study,"
                       "WebUIOmniboxPopup,AimEnabled,AimServerEligibilityEnabled,"
                       "AimServerRequestOnStartupEnabled,NtpComposebox,"
                       "OmniboxEverywhere,IPH_OmniboxEverywhereLensPromo");
  original = cl.args;
  startup(true);
  assert(original == cl.args);
  cl.args[0] = "*Prewarm,*BrowserInitiatedAutomaticPictureInPicture";
  cl.args[1] = "*PreloadTopChromeWebUI,*TransientKeepAlivePolicy,*AimEnabled,"
               "*NtpComposebox<Study,*OmniboxEverywhere<Study,*Unrelated";
  startup(true);
  assert(cl.args[0] == "*Prewarm,*BrowserInitiatedAutomaticPictureInPicture,"
                       "SonomaAccessibilityActivationRefinements,OverlayScrollbar:mode/device");
  assert(cl.args[1] == "*PreloadTopChromeWebUI,*TransientKeepAlivePolicy,AimEnabled,"
                       "NtpComposebox<Study,OmniboxEverywhere<Study,*Unrelated,"
                       "WebUIOmniboxAimPopup,WebUIOmniboxPopup,AimServerEligibilityEnabled,"
                       "AimServerRequestOnStartupEnabled,IPH_OmniboxEverywhereLensPromo");
  original = cl.args;
  startup(true);
  assert(original == cl.args);
  // The command line can still keep the web tree from being built on demand.
  cl.args = {{1, "SonomaAccessibilityActivationRefinements"}};
  startup(true);
  assert(cl.args[0] == "BrowserInitiatedAutomaticPictureInPicture,OverlayScrollbar:mode/device");
  assert(cl.args[1].starts_with("SonomaAccessibilityActivationRefinements,PreloadTopChromeWebUI,"));
}
'''
with tempfile.TemporaryDirectory() as d:
    path = Path(d) / "startup.cc"
    path.write_text(cpp)
    exe = Path(d) / exe_name(path.stem)
    cas_check_call([*cxx_command(os.environ.get("CXX", "c++")), "-std=c++20", "-Wall", "-Wextra",
                    "-Werror", str(path), "-o", str(exe)], exe, work=d)
    subprocess.run([str(exe)], check=True)
