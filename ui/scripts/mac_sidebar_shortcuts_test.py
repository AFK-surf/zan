"""Compile Cocoa bindings, menu validation and command routing with stub windows."""
import os
from pathlib import Path
import subprocess
import tempfile

from cpp_host_harness import cas_check_call, cxx_command
from patch_sources import patch_source


cocoa = patch_source("chrome/browser/ui/cocoa/accelerators_cocoa.mm")
start = cocoa.index("void UpdateSidebarAccelerators(")
update = cocoa[start:cocoa.index("\n}", start) + 2]
assert "UpdateSidebarAccelerators(accelerators_);" in cocoa
assert "UpdateSidebarAccelerators(GetInstance()->accelerators_);" in cocoa
assert "kVK_ANSI_S," not in patch_source("chrome/browser/global_keyboard_shortcuts_mac.mm")
assert "IDC_TOGGLE_VERTICAL_TABS" in patch_source(
    "chrome/browser/ui/cocoa/chrome_command_dispatcher_delegate.mm")

widget = patch_source("chrome/browser/ui/views/frame/browser_native_widget_mac.mm")
widget = widget.replace("[AppController.sharedController keyWindowIsModal]", "modal")


def section(start, end):
    first = widget.index(start)
    return widget[first:widget.index(end, first)]


helpers = section("bool UsesZanSidebarShortcut()", "bool IsCommandTriggeredFromMacMenu")
validate = section("case IDC_TOGGLE_VERTICAL_TABS: {", "// TODO(")
will = section("if (command == IDC_TOGGLE_VERTICAL_TABS &&", "// If a command is reserved")
execute = section("if (command == IDC_TOGGLE_VERTICAL_TABS) {", "if (auto* controller =")

probe = r"""
#include <cassert>
#include <map>
#include <optional>
#include <string>
enum { IDC_SAVE_PAGE, IDC_TOGGLE_VERTICAL_TABS };
namespace ui {
enum { VKEY_S = 83, EF_COMMAND_DOWN = 1, EF_SHIFT_DOWN = 2 };
struct Accelerator {
  int key, modifiers;
  bool operator==(const Accelerator&) const = default;
};
}
struct AcceleratorsCocoa {
  using AcceleratorMap = std::map<int, ui::Accelerator>;
  AcceleratorMap map;
  static AcceleratorsCocoa* GetInstance() {
    static AcceleratorsCocoa instance;
    return &instance;
  }
  const ui::Accelerator* GetAcceleratorForCommand(int id) {
    return map.contains(id) ? &map.at(id) : nullptr;
  }
};
bool is_for_pwa, enabled, forced;
namespace zan { bool IsShellEnabled() { return enabled; } }
bool IsRunningInForcedAppMode() { return forced; }
""" + update + r"""
namespace tabs {
enum class VerticalTabStripCollapseState { kExpanded, kCollapsing, kCollapsed };
struct VerticalTabStripStateController {
  enum class Type { TYPE_NORMAL, TYPE_POPUP } type = Type::TYPE_NORMAL;
  Type GetType() const { return type; }
  bool exists = true, vertical = true;
  static const auto* From(const VerticalTabStripStateController* b) {
    return b->exists ? b : nullptr;
  }
  bool ShouldDisplayVerticalTabs() const { return vertical; }
  VerticalTabStripCollapseState state = VerticalTabStripCollapseState::kExpanded;
  auto GetCollapseState() const { return state; }
};
}
using BrowserWindowInterface = tabs::VerticalTabStripStateController;
BrowserWindowInterface focused, host;
bool member, modal, fullscreen, handler, command_enabled = true;
int attempts, native_toggles;
namespace zan {
const auto* GetHostForMemberBrowser(const BrowserWindowInterface* browser) {
  assert(browser == &focused);
  return member ? &host : nullptr;
}
bool TryHandleBrowserShortcut(BrowserWindowInterface* b, int id) {
  assert(b == &focused && id == IDC_TOGGLE_VERTICAL_TABS);
  ++attempts;
  return handler;
}
}
namespace chrome {
bool IsCommandEnabled(BrowserWindowInterface*, int) { return command_enabled; }
}
""" + helpers + r"""
struct Result {
  bool enable = command_enabled, set_toggle_state = true;
  bool set_hidden_state = false, new_hidden_state = false;
  std::optional<std::u16string> new_title;
};
Result Validate(int command = IDC_TOGGLE_VERTICAL_TABS) {
  Result item;
  auto* result = &item;
  auto* browser = &focused;
  switch (command) {
""" + validate + r"""
    break;
    }
  }
  return item;
}
struct View { bool IsFullscreen() const { return fullscreen; } };
bool BeforeResponder(int command = IDC_TOGGLE_VERTICAL_TABS) {
  View view;
  auto* browser_view_ = &view;
  auto* browser = &focused;
""" + will + r"""
  return false;
}
bool Execute(int command = IDC_TOGGLE_VERTICAL_TABS) {
  auto* browser = &focused;
""" + execute + r"""
    ++native_toggles;
  }
  return false;
}
int main() {
  auto& map = AcceleratorsCocoa::GetInstance()->map;
  for (bool shell : {true, false, true}) {
    enabled = shell;
    for (bool app : {false, true, false}) {
      forced = app;
      for (bool pwa : {false, true, false}) {
        is_for_pwa = pwa;
        UpdateSidebarAccelerators(map);
        const bool zan = shell && !app && !pwa;
        assert(map.at(IDC_SAVE_PAGE) == ui::Accelerator(83, zan ? 3 : 1));
        assert(map.contains(IDC_TOGGLE_VERTICAL_TABS) == zan);
        assert(UsesZanSidebarShortcut() == zan);
        if (zan) {
          assert(map.at(IDC_TOGGLE_VERTICAL_TABS) == ui::Accelerator(83, 1));
        }
      }
    }
  }
  using State = tabs::VerticalTabStripCollapseState;
  assert(Validate().new_title == u"Hide Sidebar");
  member = true;
  for (auto state : {State::kCollapsed, State::kCollapsing}) {
    host.state = state;
    auto item = Validate();
    assert(item.enable && !item.set_toggle_state && item.set_hidden_state);
    assert(!item.new_hidden_state && item.new_title == u"Show Sidebar");
  }
  handler = true;
  assert(BeforeResponder() && !BeforeResponder(IDC_SAVE_PAGE));
  assert(Execute() && attempts == 1);
  handler = false;
  assert(!Execute() && attempts == 2 && !native_toggles);
  fullscreen = true;
  assert(!BeforeResponder());
  fullscreen = false;
  modal = true;
  assert(!Validate().enable && !Validate().new_hidden_state);
  assert(!BeforeResponder() && !Execute());
  modal = false;
  command_enabled = false;
  assert(!Validate().enable && !BeforeResponder() && !Execute());
  command_enabled = true;
  auto unavailable = [] {
    assert(Validate().new_hidden_state && !Validate().enable);
    assert(!BeforeResponder() && !Execute());
  };
  focused.type = BrowserWindowInterface::Type::TYPE_POPUP;
  unavailable();
  focused.type = BrowserWindowInterface::Type::TYPE_NORMAL;
  host.vertical = false;
  unavailable();
  host.vertical = true;
  host.exists = false;
  unavailable();
  assert(attempts == 2 && !native_toggles);
  is_for_pwa = true;
  UpdateSidebarAccelerators(map);
  assert(!Validate().new_title && !BeforeResponder());
  assert(!Execute() && native_toggles == 1);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / "shortcuts.cc"
    exe = Path(tmp) / "shortcuts.exe"
    src.write_text(probe, encoding="utf-8")
    cas_check_call([*cxx_command(os.environ.get("CXX", "clang++")), "-std=c++20", "-Wall",
                    "-Wextra", "-Werror", str(src), "-o", str(exe)], exe, work=tmp)
    subprocess.run([str(exe)], check=True)
print("mac_sidebar_shortcuts_test: PASS (Cmd+S, Shift+Cmd+S, menus, Route D, dispatch, fallback)")
