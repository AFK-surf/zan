#!/usr/bin/env python3
"""Exercise the patched M160 control family and popup presenters offline."""
import re

from cpp_host_harness import REPO_ROOT, ZAN_DIR, compile_and_run, extract_braced

patch = (REPO_ROOT / "engine/patches/0010-toolbar-webui.patch").read_text()


def post_image(path):
    header = f"diff --git a/{path} b/{path}\n"
    block = patch.split(header, 1)[1].split("\ndiff --git ", 1)[0]
    return "\n".join(line[1:] for line in block.splitlines() if line.startswith((" ", "+")))


src = post_image("chrome/browser/ui/ui_features.cc")
presenter = post_image("chrome/browser/ui/views/omnibox/omnibox_popup_presenter_base.cc")
omnibox = post_image("chrome/browser/ui/omnibox/omnibox_next_features.cc")
buttons = re.findall(r"^bool IsWebUI(\w+)Enabled\(\)", src, re.M)
buttons = [name for name in buttons if name not in ("Toolbar", "ToolbarFully")]
assert len(buttons) == 13
controls = [f"bool IsWebUI{name}Enabled()" for name in buttons + ["Toolbar", "ToolbarFully"]]
policy = extract_braced(src, "bool UsesInitialWebUIForToolbar()")
hooks = (ZAN_DIR / "zan_hooks.cc").read_text()
hidden = "".join(extract_braced(hooks, "bool " + name + "(") for name in (
    "IsTopToolbarHiddenForBrowser", "IsNativeTopToolbarActiveForBrowser",
    "IsViewsToolbarHiddenForBrowser"))
suppress = extract_braced(presenter, "bool OmniboxPopupPresenterBase::ShouldSuppressZanPopup()")
aim_feature = extract_braced(omnibox, "bool IsAimPopupFeatureEnabled()")
apply = extract_braced(presenter, "void OmniboxPopupPresenterBase::ApplyWebUIContentCreationStrategy(")

compile_and_run(r"""
#include <cassert>
#include <map>
struct BrowserWindowInterface {
  enum Type { TYPE_NORMAL, TYPE_POPUP } type;
  Type GetType() const { return type; }
  bool member = false;
};
namespace zan {
auto& NativeTopToolbars() {
  static std::map<const BrowserWindowInterface*, bool> active;
  return active;
}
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
namespace internal { bool kWebUIOmniboxAimPopup = true; }
""" + aim_feature + r"""
enum class OmniboxPopupState { kClassic, kFull, kAim };
struct OmniboxPopupPresenterBase {
  LocationBar* location_bar_;
  OmniboxPopupState kind = OmniboxPopupState::kClassic;
  auto GetSharedPopupKind() const { return kind; }
  bool ShouldSuppressZanPopup() const;
  Strategy selected = Strategy::kEager;
  Strategy GetWebUIContentCreationStrategy(bool defer) {
    return defer ? Strategy::kAfterWindowPresentation : Strategy::kEager;
  }
  Strategy GetDeferredWebUIContentCreationStrategy() { return Strategy::kOnOmniboxFocus; }
  void ApplyWebUIContentCreationStrategy(Strategy strategy) { selected = strategy; }
  void ApplyWebUIContentCreationStrategy(const base::Feature&);
};
""" + suppress + apply + r"""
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
      assert(IsAimPopupFeatureEnabled() == !zan::shell);
      for (auto kind : {OmniboxPopupState::kClassic, OmniboxPopupState::kFull,
                        OmniboxPopupState::kAim}) {
        presenter.kind = kind;
        const bool blocked = on_demand ||
            (kind == OmniboxPopupState::kAim && zan::shell);
        assert(presenter.ShouldSuppressZanPopup() == blocked);
        presenter.ApplyWebUIContentCreationStrategy(false);
        assert(presenter.selected == (blocked ? Strategy::kOnDemand : Strategy::kEager));
        presenter.ApplyWebUIContentCreationStrategy(true);
        assert(presenter.selected == (blocked ? Strategy::kOnDemand : Strategy::kOnOmniboxFocus));
      }
    };
    check(replaced);
    zan::ToolbarHiddenMap()[&normal] = false;
    assert(!zan::IsNativeTopToolbarActiveForBrowser(&normal));
    check(false);  // Visible Views fallback.
    zan::NativeTopToolbars()[&normal] = true;
    assert(!zan::IsTopToolbarHiddenForBrowser(&normal));
    assert(zan::IsNativeTopToolbarActiveForBrowser(&normal));
    check(true);  // Same visible row, all popup kinds suppressed.
    bar.browser = &popup;
    check(false);
    bar.browser = &normal;
    zan::NativeTopToolbars().clear();
    check(false);  // Detached, Views can open Classic and Full again.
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

# Execute M160's patched state changes with two synchronous observers. The
# second must see the original event before the close, even if the first vetoes.
manager = post_image("chrome/browser/ui/omnibox/omnibox_popup_state_manager.cc")
set_state = extract_braced(manager, "void OmniboxPopupStateManager::SetPopupState(")
reject = extract_braced(manager, "void OmniboxPopupStateManager::RejectPopupState(")
compile_and_run(r"""
#include <cassert>
#include <functional>
#include <vector>
enum class OmniboxPopupState { kNone, kClassic, kFull, kAim };
using State = OmniboxPopupState;
struct Observers {
  std::function<void(State, State)> first, second;
  void Notify(State from, State to) { first(from, to); second(from, to); }
};
struct OmniboxPopupStateManager {
  State popup_state_ = State::kNone;
  bool reset_after_notification_ = false;
  Observers popup_state_changed_callbacks_;
  void SetPopupState(State);
  void RejectPopupState(State);
};
""" + set_state + reject + r"""
int main() {
  for (State prior : {State::kNone, State::kClassic, State::kFull, State::kAim}) {
    for (State target : {State::kClassic, State::kFull, State::kAim}) {
      if (prior == target) continue;
      OmniboxPopupStateManager manager;
      manager.popup_state_ = prior;
      std::vector<State> seen;
      manager.popup_state_changed_callbacks_.first = [&](State, State next) {
        manager.RejectPopupState(next);
      };
      manager.popup_state_changed_callbacks_.second = [&](State old, State next) {
        assert(old == (seen.empty() ? prior : target));
        assert(manager.popup_state_ == next);
        seen.push_back(next);
      };
      manager.SetPopupState(target);
      assert((seen == std::vector<State>{target, State::kNone}));
      assert(manager.popup_state_ == State::kNone);
    }
  }
  OmniboxPopupStateManager manager;
  manager.popup_state_changed_callbacks_.first = [&](State, State next) {
    if (next == State::kAim) manager.RejectPopupState(next);
  };
  manager.popup_state_changed_callbacks_.second = [&](State, State next) {
    if (next == State::kAim) manager.SetPopupState(State::kClassic);
  };
  manager.SetPopupState(State::kAim);
  assert(manager.popup_state_ == State::kClassic);
}
""", "toolbar_popup_notifications")
