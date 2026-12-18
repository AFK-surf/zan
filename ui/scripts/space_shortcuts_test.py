"""Run BrowserView's registration and press code for the Space keys, and hold the host's wiring to one policy."""
from pathlib import Path

from cpp_host_harness import compile_and_run, extract_slice
from patch_sources import patch_source

ROOT = Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"

view = patch_source("chrome/browser/ui/views/frame/browser_view.cc")
pressed = extract_slice(view, "if (const int space =", "return true;\n    }", include_end=True)
# (answered before the command table is asked: the keys have no command id)
assert view.index(pressed) < view.index("if (it->second == IDC_COPY_URL)")
registration = extract_slice(view, "for (int space = 0; space < zan::kSpaceShortcutCount", "\n    }\n", include_end=True)

compile_and_run(r"""
#include <cassert>
#include <map>
#include <set>
#include <vector>

#include "chrome/browser/ui/zan/zan_space_shortcut_policy.h"

#define BUILDFLAG(x) x
bool IS_MAC;
namespace ui {
enum KeyboardCode { VKEY_0 = 0x30, VKEY_1 = 0x31, VKEY_9 = 0x39, VKEY_T = 0x54 };
enum { EF_SHIFT_DOWN = 2, EF_CONTROL_DOWN = 4, EF_ALT_DOWN = 8, EF_IS_REPEAT = 1 << 20 };
struct Accelerator {
  Accelerator(KeyboardCode key, int modifiers) : key_(key), modifiers_(modifiers) {}
  KeyboardCode key_code() const { return key_; }
  bool IsRepeat() const { return modifiers_ & EF_IS_REPEAT; }
  bool operator==(const Accelerator& o) const {
    return key_ == o.key_ && (modifiers_ & ~EF_IS_REPEAT) == (o.modifiers_ & ~EF_IS_REPEAT);
  }
  bool operator<(const Accelerator& o) const {
    return key_ != o.key_ ? key_ < o.key_ : (modifiers_ & ~EF_IS_REPEAT) < (o.modifiers_ & ~EF_IS_REPEAT);
  }
  KeyboardCode key_;
  int modifiers_;
};
struct AcceleratorManager { enum { kNormalPriority }; };
}
std::vector<int> shown;
namespace zan {
bool TryHandleSpaceShortcut(void*, int index) {
  shown.push_back(index);
  return index < 3;  // a window of three Spaces
}
}
struct View {
  std::map<ui::Accelerator, int> accelerator_table_;
  std::set<ui::Accelerator> registered;
  void* browser_ = nullptr;
  void RegisterAccelerator(ui::Accelerator key, int, View*) { assert(registered.insert(key).second); }
  void LoadAccelerators() {
    auto* focus_manager = this;
    """ + registration + r"""
  }
  // True where the press code answered the key itself.
  bool AcceleratorPressed(const ui::Accelerator& accelerator) {
    """ + pressed + r"""
    return false;
  }
};
int main() {
  for (bool mac : {false, true}) {
    IS_MAC = mac;
    const int own = mac ? ui::EF_CONTROL_DOWN : ui::EF_ALT_DOWN;
    const int other = mac ? ui::EF_ALT_DOWN : ui::EF_CONTROL_DOWN;
    View view;
    // (a table that already binds one of the keys keeps its registration: never registered twice)
    view.accelerator_table_.emplace(ui::Accelerator(ui::VKEY_9, own), 7);
    view.LoadAccelerators();
    assert(view.registered.size() == 8);
    for (int i = 0; i < 9; ++i) {
      const auto key = static_cast<ui::KeyboardCode>(ui::VKEY_1 + i);
      assert(view.registered.contains({key, own}) == (i < 8));
      assert(!view.registered.contains({key, other}));
      shown.clear();
      // All nine are answered (a Space there or not), and shown once: a held key does not show it again.
      assert(view.AcceleratorPressed({key, own}));
      assert(view.AcceleratorPressed({key, own | ui::EF_IS_REPEAT}));
      assert(shown == std::vector<int>{i});
      // The other platform's keys, more modifiers and other keys stay Chromium's.
      assert(!view.AcceleratorPressed({key, other}));
      assert(!view.AcceleratorPressed({key, own | ui::EF_SHIFT_DOWN}));
      assert(!view.AcceleratorPressed({key, 0}));
      assert(shown == std::vector<int>{i});
    }
    assert(!view.AcceleratorPressed({ui::VKEY_0, own}));
    assert(!view.AcceleratorPressed({ui::VKEY_T, own}));
  }
}
""", "space_shortcuts")

# One policy says the keys: the hook's action, the shell's reading of it, and the snapshot's label.
hooks = (ZAN / "zan_hooks.cc").read_text(encoding="utf-8")
handle = extract_slice(hooks, "bool TryHandleSpaceShortcut(", "\n}\n")
assert "SpaceShortcutAction(index)" in handle and "GetHostForMemberBrowser(browser)" in handle
shell = (ZAN / "zan_shell_view.cc").read_text(encoding="utf-8")
shortcut = extract_slice(shell, "bool ZanShellView::HandleBrowserShortcut(", "DecideCommandOnEmptyPlaceholder(")
assert "SpaceIndexFromShortcutAction(action)" in shortcut and "HandleSelectSpaceShortcut(space)" in shortcut
sidebar = (ZAN / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
select = extract_slice(sidebar, "bool ZanInvarSidebar::HandleSelectSpaceShortcut(", "\n}\n")
snapshot = extract_slice(sidebar, "const bool space_keys = SpaceShortcutsAvailable();", 'snap.Set("spaces"')
# (the Space a key shows and the Space whose tip shows that key are counted the same way, and neither in a window
# that cannot show another Profile)
assert "for (const base::Value& item : cached_spaces_)" in select and "item.GetIfDict()" in select
assert "for (const base::Value& item : cached_spaces_)" in snapshot and "item.GetIfDict()" in snapshot
assert "SpaceShortcutsAvailable()" in select and "SpaceShortcutsAvailable()" in snapshot
assert "SpaceShortcutLabel(" in snapshot and "spaces_out.size()" in snapshot
assert '"showProfileInWindow"' in select
print("space_shortcuts_test: PASS")
