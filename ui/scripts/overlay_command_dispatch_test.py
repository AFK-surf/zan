"""Verify macOS ZanOverlayWidget command dispatch host view and browser command gating."""
import os
import pathlib
import subprocess
import sys
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name

root = pathlib.Path(__file__).resolve().parents[2]
zan = root / "engine/overlay/chrome/browser/ui/zan"
sidebar_h = (zan / "zan_invar_sidebar.h").read_text(encoding="utf-8")
mac_mm = (zan / "zan_invar_view_mac.mm").read_text(encoding="utf-8")
overlay_h = (zan / "zan_overlay_widget.h").read_text(encoding="utf-8")
overlay_cc = (zan / "zan_overlay_widget.cc").read_text(encoding="utf-8")


def block(text, start, end):
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


# 1. Static wiring checks (all platforms).
assert "bool MountOverlayViewPlatform(" in sidebar_h
assert "void UnmountOverlayViewPlatform(" in sidebar_h
assert "bool CanExecuteBrowserCommand(int command_id) const;" in overlay_h
assert "void ExecuteBrowserCommand(int command_id);" in overlay_h

ensure_body = block(overlay_cc, "void ZanOverlayWidget::EnsureWidget()", "void ZanOverlayWidget::InvalidatePopupSurface()")
assert "MountOverlayViewPlatform(" in ensure_body
assert "CanExecuteBrowserCommand(command_id)" in ensure_body
assert "&ZanOverlayWidget::ExecuteBrowserCommand" in ensure_body

destroy_body = block(overlay_cc, "void ZanOverlayWidget::DestroyWidget()", "void ZanOverlayWidget::SyncBounds()")
assert "UnmountOverlayViewPlatform(invar_host_, nv);" in destroy_body

destroying_body = overlay_cc[overlay_cc.index("void ZanOverlayWidget::OnWidgetDestroying("):]
assert "UnmountOverlayViewPlatform(invar_host_, nv);" in destroying_body

exec_body = block(overlay_cc, "void ZanOverlayWidget::ExecuteBrowserCommand(", "#endif")
assert "ScopedBypassShortcutIntercept" not in exec_body
assert "chrome::ExecuteCommand(target, command_id);" in exec_body

# 2. Pure C++20 test of production CanExecuteBrowserCommand / ExecuteBrowserCommand (all platforms).
cxx = os.environ.get("CXX", "clang++")
with tempfile.TemporaryDirectory() as tmp:
    work = pathlib.Path(tmp)
    (work / "overlay_cmd_methods.inc").write_text(
        block(overlay_cc, "bool ZanOverlayWidget::CanExecuteBrowserCommand(", "#endif"),
        encoding="utf-8",
    )
    cpp_test = work / "overlay_cmd_cpp_test.cc"
    cpp_test.write_text(
        r'''#include <cassert>
#include <set>
#include <vector>

class BrowserWindowInterface {};

namespace chrome {
std::set<std::pair<const BrowserWindowInterface*, int>> g_enabled;
std::vector<std::pair<const BrowserWindowInterface*, int>> g_executed;

bool IsCommandEnabled(const BrowserWindowInterface* browser, int command_id) {
  return g_enabled.count({browser, command_id}) > 0;
}

void ExecuteCommand(BrowserWindowInterface* browser, int command_id) {
  g_executed.push_back({browser, command_id});
}
}  // namespace chrome

template <typename T>
class FakeRawPtr {
 public:
  FakeRawPtr(T* ptr = nullptr) : ptr_(ptr) {}
  explicit operator bool() const { return ptr_ != nullptr; }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  FakeRawPtr& operator=(T* ptr) {
    ptr_ = ptr;
    return *this;
  }

 private:
  T* ptr_;
};

namespace zan {
struct ZanInvarSidebar {
  BrowserWindowInterface* active_browser = nullptr;
  BrowserWindowInterface* GetActiveBrowser() const { return active_browser; }
};

struct PopupOwner {
  int generation = 0;
};

class ZanOverlayWidget {
 public:
  bool showing = false;
  PopupOwner popup_owner_;
  FakeRawPtr<BrowserWindowInterface> browser_;
  FakeRawPtr<ZanInvarSidebar> invar_sidebar_;

  bool IsShowing() const { return showing; }
  bool CanExecuteBrowserCommand(int command_id) const;
  void ExecuteBrowserCommand(int command_id);
};

#include "overlay_cmd_methods.inc"
}  // namespace zan

int main() {
  constexpr int kIdcFind = 37000;
  constexpr int kIdcFocusLocation = 39000;
  BrowserWindowInterface host_browser;
  BrowserWindowInterface member_browser;
  zan::ZanInvarSidebar sidebar;
  zan::ZanOverlayWidget overlay;

  chrome::g_enabled.insert({&host_browser, kIdcFind});
  chrome::g_enabled.insert({&member_browser, kIdcFocusLocation});

  // Guard: null browser.
  overlay.showing = true;
  assert(!overlay.CanExecuteBrowserCommand(kIdcFind));
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(chrome::g_executed.empty());

  // Guard: not showing.
  overlay.browser_ = &host_browser;
  overlay.showing = false;
  assert(!overlay.CanExecuteBrowserCommand(kIdcFind));
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(chrome::g_executed.empty());

  // Guard: popup active.
  overlay.showing = true;
  overlay.popup_owner_.generation = 1;
  assert(!overlay.CanExecuteBrowserCommand(kIdcFind));
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(chrome::g_executed.empty());

  // Normal overlay without active member browser -> falls back to browser_.
  overlay.popup_owner_.generation = 0;
  assert(overlay.CanExecuteBrowserCommand(kIdcFind));
  assert(!overlay.CanExecuteBrowserCommand(kIdcFocusLocation));
  overlay.ExecuteBrowserCommand(kIdcFocusLocation);
  assert(chrome::g_executed.empty());
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(chrome::g_executed.size() == 1);
  assert(chrome::g_executed[0].first == &host_browser);
  assert(chrome::g_executed[0].second == kIdcFind);

  // Active member browser via invar_sidebar_->GetActiveBrowser() takes precedence.
  sidebar.active_browser = &member_browser;
  overlay.invar_sidebar_ = &sidebar;
  assert(!overlay.CanExecuteBrowserCommand(kIdcFind));
  assert(overlay.CanExecuteBrowserCommand(kIdcFocusLocation));
  overlay.ExecuteBrowserCommand(kIdcFocusLocation);
  assert(chrome::g_executed.size() == 2);
  assert(chrome::g_executed[1].first == &member_browser);
  assert(chrome::g_executed[1].second == kIdcFocusLocation);

  // Sidebar present with null active browser -> falls back to browser_.
  sidebar.active_browser = nullptr;
  assert(overlay.CanExecuteBrowserCommand(kIdcFind));
  return 0;
}
''',
        encoding="utf-8",
    )
    exe = work / exe_name("overlay_cmd_cpp_test")
    cas_check_call(
        [*cxx_command(cxx), "-std=c++20", "-Wall", "-Wextra", "-Werror",
         "-I" + str(work), str(cpp_test), "-o", str(exe)],
        exe,
        work=work,
    )
    subprocess.run([str(exe)], check=True)

    # 3. Objective-C++ AppKit protocol & re-entrancy test (macOS).
    if sys.platform == "darwin":
        (work / "overlay_command_host.inc").write_text(
            mac_mm[mac_mm.index("@interface ZanOverlayCommandHostView"):],
            encoding="utf-8",
        )
        mac_exe = work / "overlay_command_dispatch_mac_test"
        subprocess.run(
            [*cxx_command(cxx), "-std=c++20", "-fobjc-arc",
             "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             "-I" + str(work), "-x", "objective-c++",
             str(pathlib.Path(__file__).with_suffix(".inc")),
             "-framework", "Cocoa", "-o", str(mac_exe)],
            check=True,
        )
        subprocess.run([str(mac_exe)], check=True)
print("OVERLAY_COMMAND_DISPATCH_TEST_OK")
