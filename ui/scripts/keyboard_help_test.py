"""Run the BrowserView registration code with both shell settings."""
import re

from cpp_host_harness import compile_and_run, extract_slice
from patch_sources import patch_source


view = patch_source("chrome/browser/ui/views/frame/browser_view.cc")
registration = extract_slice(view, "if (entry.command_id == IDC_HELP_PAGE_VIA_KEYBOARD",
                             "\n  }")
assert "accelerator_table_[accelerator] = entry.command_id;" in registration
assert "focus_manager->RegisterAccelerator(" in registration
pre = extract_slice(view, "ZAN_WAVE5_PREHANDLE_KBD", "browser_widget_->PreHandleKeyboardEvent")
assert not re.search(r"\bVKEY_F1\b|IDC_HELP_PAGE_VIA_KEYBOARD", pre)
controller = patch_source("chrome/browser/ui/browser_command_controller.cc")
assert controller.index("zan::TryHandleBrowserShortcut(browser_, id)") < controller.index(
    "command_updater_->ExecuteCommandWithDisposition(")

compile_and_run(r"""
#include <cassert>
#include <map>
#include <set>
#include <utility>

namespace zan {
bool enabled;
bool IsShellEnabled() { return enabled; }
}
namespace ui {
using Accelerator = std::pair<int, int>;
struct AcceleratorManager { enum { kNormalPriority }; };
enum { VKEY_F1 = 0x70, VKEY_F3 = 0x72, EF_NONE = 0, EF_SHIFT_DOWN = 2 };
}
enum { IDC_HELP_PAGE_VIA_KEYBOARD, IDC_FIND_NEXT };
struct Entry { int keycode, modifiers, command_id; };
struct View {
  std::map<ui::Accelerator, int> accelerator_table_;
  std::set<ui::Accelerator> registered;
  void RegisterAccelerator(ui::Accelerator key, int, View*) {
    registered.insert(key);
  }
  void LoadAccelerators() {
    auto* focus_manager = this;
    const Entry entries[] = {
        {ui::VKEY_F1, ui::EF_NONE, IDC_HELP_PAGE_VIA_KEYBOARD},
        // Synthetic alias to catch filters that only check for bare F1.
        {ui::VKEY_F1, ui::EF_SHIFT_DOWN, IDC_HELP_PAGE_VIA_KEYBOARD},
        {ui::VKEY_F3, ui::EF_NONE, IDC_FIND_NEXT},
    };
    for (const auto& entry : entries) {
""" + registration + r"""
    }
  }
};
int main() {
  for (bool enabled : {false, true}) {
    zan::enabled = enabled;
    View view;
    view.LoadAccelerators();
    for (int flags : {ui::EF_NONE, ui::EF_SHIFT_DOWN}) {
      ui::Accelerator f1(ui::VKEY_F1, flags);
      assert(view.registered.contains(f1) == !enabled);
      assert(view.accelerator_table_.contains(f1) == !enabled);
    }
    ui::Accelerator f3(ui::VKEY_F3, ui::EF_NONE);
    assert(view.registered.contains(f3));
    assert(view.accelerator_table_.at(f3) == IDC_FIND_NEXT);
  }
}
""", "keyboard_help")
print("keyboard_help_test: PASS")
