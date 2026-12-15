#!/usr/bin/env python3
"""Exercise the patched M160 control family and popup presenters offline."""
import re

from cpp_host_harness import REPO_ROOT, ZAN_DIR, compile_and_run, extract_braced

patch = (REPO_ROOT / "engine/patches/0010-toolbar-webui.patch").read_text()
src = "\n".join(line[1:] for line in patch.splitlines() if line.startswith((" ", "+")))
buttons = re.findall(r"^bool IsWebUI(\w+)Enabled\(\)", src, re.M)
buttons = [name for name in buttons if name not in ("Toolbar", "ToolbarFully")]
assert len(buttons) == 13
controls = [f"bool IsWebUI{name}Enabled()" for name in buttons + ["Toolbar", "ToolbarFully"]]
policy = extract_braced(src, "bool UsesInitialWebUIForToolbar()")
hooks = (ZAN_DIR / "zan_hooks.cc").read_text()
hidden = extract_braced(hooks, "bool IsTopToolbarHiddenForBrowser(")
apply = extract_braced(src, "void OmniboxPopupPresenterBase::ApplyWebUIContentCreationStrategy(")

compile_and_run(r"""
#include <cassert>
#include <map>
struct BrowserWindowInterface {
  enum Type { TYPE_NORMAL, TYPE_POPUP } type;
  Type GetType() const { return type; }
  bool member = false;
};
namespace zan {
bool shell = true, show = false;
bool IsShellEnabled() { return shell; }
bool IsTopToolbarHiddenByDefault() { return shell && !show; }
bool IsMemberBrowser(const BrowserWindowInterface* b) { return b->member; }
auto& ToolbarHiddenMap() {
  static std::map<const BrowserWindowInterface*, bool> map;
  return map;
}
""" + hidden + r"""
}
namespace base {
using Feature = bool;
struct FeatureList { static bool IsEnabled(Feature f) { return f; } };
}
namespace features {
bool kInitialWebUI, kWebUIToolbar;
""" + "".join(f"bool kWebUI{b};\n" for b in buttons) + policy +
"\n".join(extract_braced(src, sig) for sig in controls) + r"""
}
struct LocationBar {
  BrowserWindowInterface* browser;
  auto* GetBrowser() { return browser; }
};
enum class WebUIContentCreationStrategy { kEager, kAfterWindowPresentation, kOnOmniboxFocus, kOnDemand };
using Strategy = WebUIContentCreationStrategy;
struct OmniboxPopupPresenterBase {
  LocationBar* location_bar_;
  Strategy selected = Strategy::kEager;
  Strategy GetWebUIContentCreationStrategy(bool defer) {
    return defer ? Strategy::kAfterWindowPresentation : Strategy::kEager;
  }
  Strategy GetDeferredWebUIContentCreationStrategy() { return Strategy::kOnOmniboxFocus; }
  void ApplyWebUIContentCreationStrategy(Strategy strategy) { selected = strategy; }
  void ApplyWebUIContentCreationStrategy(const base::Feature&);
};
""" + apply + r"""
int main() {
  using namespace features;
  BrowserWindowInterface normal{BrowserWindowInterface::TYPE_NORMAL};
  BrowserWindowInterface popup{BrowserWindowInterface::TYPE_POPUP};
  for (int flags = 0; flags < 16; ++flags) {
    zan::shell = flags & 1;
    zan::show = flags & 2;
    kInitialWebUI = flags & 4;
    kWebUIToolbar = flags & 8;
    const bool replaced = zan::shell && !zan::show;
    const bool allowed = kInitialWebUI && !replaced;
    for (int mask = 0; mask < (1 << 13); ++mask) {
""" + "".join(f"""
      kWebUI{b} = mask & (1 << {i});
      assert(IsWebUI{b}Enabled() == (allowed && (kWebUIToolbar || kWebUI{b})));
""" for i, b in enumerate(buttons)) + r"""
      assert(IsWebUIToolbarEnabled() == (allowed && (kWebUIToolbar || mask)));
      assert(IsWebUIToolbarFullyEnabled() == (allowed && (kWebUIToolbar || mask == 8191)));
    }
    LocationBar bar{&normal};
    OmniboxPopupPresenterBase presenter{&bar};
    auto check = [&](bool on_demand) {
      presenter.ApplyWebUIContentCreationStrategy(false);
      assert(presenter.selected == (on_demand ? Strategy::kOnDemand : Strategy::kEager));
      presenter.ApplyWebUIContentCreationStrategy(true);
      assert(presenter.selected == (on_demand ? Strategy::kOnDemand : Strategy::kOnOmniboxFocus));
    };
    check(replaced);
    zan::ToolbarHiddenMap()[&normal] = false;
    check(false);
    assert(UsesInitialWebUIForToolbar() == allowed);
    normal.member = true;
    check(zan::shell);
    normal.member = false;
    zan::ToolbarHiddenMap().clear();
    bar.browser = &popup;
    check(false);
    presenter.location_bar_ = nullptr;
    check(false);
  }
}
""", "toolbar_webui")
