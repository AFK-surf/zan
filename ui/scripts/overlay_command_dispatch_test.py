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
build_gn = (zan / "BUILD.gn").read_text(encoding="utf-8")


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
assert "ShouldDismissOverlayBeforeBrowserCommand(command_id)" in exec_body
assert "target->GetWeakPtr()" in exec_body
assert "Hide();" in exec_body
assert "chrome::ExecuteCommand(target, command_id);" in exec_body
assert '"zan_overlay_command_policy.h"' in build_gn

# 1b. Static wiring checks for macOS postPerformKeyEquivalent NSMenu-throttle bypass (#1370).
commands_patch = (root / "engine/patches/0003-commands.patch").read_text(encoding="utf-8")
frame_patch = (root / "engine/patches/0004-sidebar-and-frame.patch").read_text(encoding="utf-8")
assert "ShouldBypassMainMenuThrottleInPostKeyEquivalent(" in commands_patch
assert "zan::IsShellEnabled()" in commands_patch
assert "ShouldBypassMainMenuThrottleInPostKeyEquivalent(command)" in frame_patch
assert "keyWindowIsModal" in frame_patch
assert "chrome::IsCommandEnabled(browser, command)" in frame_patch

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
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_overlay_command_policy.h"

class BrowserWindowInterface {
 public:
  class WeakPtr {
   public:
    explicit WeakPtr(std::shared_ptr<bool> alive, BrowserWindowInterface* ptr)
        : alive_(std::move(alive)), ptr_(ptr) {}
    BrowserWindowInterface* get() const {
      return (alive_ && *alive_) ? ptr_ : nullptr;
    }

   private:
    std::shared_ptr<bool> alive_;
    BrowserWindowInterface* ptr_;
  };

  WeakPtr GetWeakPtr() { return WeakPtr(alive_, this); }
  void InvalidateWeakPtrs() { *alive_ = false; }

 private:
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

namespace chrome {
std::set<std::pair<const BrowserWindowInterface*, int>> g_enabled;
std::vector<std::pair<const BrowserWindowInterface*, int>> g_executed;
std::vector<std::string> g_events;
std::function<void(BrowserWindowInterface*, int)> g_on_execute;

bool IsCommandEnabled(const BrowserWindowInterface* browser, int command_id) {
  return g_enabled.count({browser, command_id}) > 0;
}

void ExecuteCommand(BrowserWindowInterface* browser, int command_id) {
  g_executed.push_back({browser, command_id});
  g_events.push_back("exec:" + std::to_string(command_id));
  if (g_on_execute) {
    g_on_execute(browser, command_id);
  }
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
  int hide_count = 0;
  std::function<void()> on_hide;
  PopupOwner popup_owner_;
  FakeRawPtr<BrowserWindowInterface> browser_;
  FakeRawPtr<ZanInvarSidebar> invar_sidebar_;

  bool IsShowing() const { return showing; }
  bool Hide() {
    ++hide_count;
    showing = false;
    chrome::g_events.push_back("hide");
    if (on_hide) {
      on_hide();
    }
    return true;
  }
  bool CanExecuteBrowserCommand(int command_id) const;
  void ExecuteBrowserCommand(int command_id);
};

#include "overlay_cmd_methods.inc"
}  // namespace zan

int main() {
  constexpr int kIdcReload = 33002;
  constexpr int kIdcNewTab = 34014;
  constexpr int kIdcCloseTab = 34015;
  constexpr int kIdcPrint = 35003;
  constexpr int kIdcFind = 37000;
  constexpr int kIdcFindNext = 37001;
  constexpr int kIdcFindPrevious = 37002;
  constexpr int kIdcFocusToolbar = 39000;
  constexpr int kIdcFocusLocation = 39001;
  constexpr int kIdcFocusSearch = 39002;
  constexpr int kIdcOptions = 40015;
  constexpr int kIdcTabSearch = 52500;

  // Policy unit checks: default-dismiss everything except overlay-retargeting commands.
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcFind));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcFindNext));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcFindPrevious));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcCloseTab));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcReload));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcPrint));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(0));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcNewTab));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcFocusToolbar));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcFocusLocation));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcFocusSearch));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcOptions));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcTabSearch));

  BrowserWindowInterface host_browser;
  BrowserWindowInterface member_browser;
  zan::ZanInvarSidebar sidebar;
  zan::ZanOverlayWidget overlay;

  chrome::g_enabled.insert({&host_browser, kIdcFind});
  chrome::g_enabled.insert({&host_browser, kIdcFindNext});
  chrome::g_enabled.insert({&host_browser, kIdcFindPrevious});
  chrome::g_enabled.insert({&host_browser, kIdcCloseTab});
  chrome::g_enabled.insert({&host_browser, kIdcReload});
  chrome::g_enabled.insert({&host_browser, kIdcPrint});
  chrome::g_enabled.insert({&host_browser, kIdcNewTab});
  chrome::g_enabled.insert({&host_browser, kIdcFocusToolbar});
  chrome::g_enabled.insert({&host_browser, kIdcFocusSearch});
  chrome::g_enabled.insert({&host_browser, kIdcOptions});
  chrome::g_enabled.insert({&host_browser, kIdcTabSearch});
  chrome::g_enabled.insert({&member_browser, kIdcFocusLocation});
  chrome::g_enabled.insert({&member_browser, kIdcFind});

  // Guard: null browser.
  overlay.showing = true;
  assert(!overlay.CanExecuteBrowserCommand(kIdcFind));
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(chrome::g_executed.empty());
  assert(overlay.hide_count == 0);

  // Guard: not showing.
  overlay.browser_ = &host_browser;
  overlay.showing = false;
  assert(!overlay.CanExecuteBrowserCommand(kIdcFind));
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(chrome::g_executed.empty());
  assert(overlay.hide_count == 0);

  // Guard: popup active.
  overlay.showing = true;
  overlay.popup_owner_.generation = 1;
  assert(!overlay.CanExecuteBrowserCommand(kIdcFind));
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(chrome::g_executed.empty());
  assert(overlay.hide_count == 0);

  // IDC_FIND must dismiss overlay BEFORE executing browser command.
  overlay.popup_owner_.generation = 0;
  assert(overlay.CanExecuteBrowserCommand(kIdcFind));
  assert(!overlay.CanExecuteBrowserCommand(kIdcFocusLocation));
  overlay.ExecuteBrowserCommand(kIdcFocusLocation);
  assert(chrome::g_executed.empty());
  assert(overlay.hide_count == 0);

  bool showing_at_exec = true;
  chrome::g_on_execute = [&](BrowserWindowInterface*, int) {
    showing_at_exec = overlay.showing;
  };
  chrome::g_events.clear();
  overlay.ExecuteBrowserCommand(kIdcFind);
  assert(!overlay.showing);
  assert(!showing_at_exec);
  assert(overlay.hide_count == 1);
  assert(chrome::g_executed.size() == 1);
  assert(chrome::g_executed[0].first == &host_browser);
  assert(chrome::g_executed[0].second == kIdcFind);
  assert((chrome::g_events == std::vector<std::string>{"hide", "exec:37000"}));

  // IDC_FIND_NEXT / IDC_FIND_PREVIOUS / IDC_CLOSE_TAB / IDC_RELOAD / IDC_PRINT
  // also dismiss before execute.
  for (int cmd :
       {kIdcFindNext, kIdcFindPrevious, kIdcCloseTab, kIdcReload, kIdcPrint}) {
    overlay.showing = true;
    chrome::g_events.clear();
    showing_at_exec = true;
    overlay.ExecuteBrowserCommand(cmd);
    assert(!overlay.showing);
    assert(!showing_at_exec);
    assert((chrome::g_events ==
            std::vector<std::string>{"hide", "exec:" + std::to_string(cmd)}));
  }

  // Overlay-retargeting commands (ShowFromHost) must NOT dismiss overlay before executing.
  for (int cmd : {kIdcNewTab, kIdcFocusToolbar, kIdcOptions,
                  kIdcTabSearch}) {
    overlay.showing = true;
    const int hides_before = overlay.hide_count;
    chrome::g_events.clear();
    showing_at_exec = false;
    overlay.ExecuteBrowserCommand(cmd);
    assert(overlay.showing);
    assert(showing_at_exec);
    assert(overlay.hide_count == hides_before);
    assert((chrome::g_events ==
            std::vector<std::string>{"exec:" + std::to_string(cmd)}));
  }

  // Active member browser via invar_sidebar_->GetActiveBrowser() takes precedence,
  // and IDC_FOCUS_LOCATION must NOT dismiss overlay before executing.
  sidebar.active_browser = &member_browser;
  overlay.invar_sidebar_ = &sidebar;
  overlay.showing = true;
  const int hides_before_focus = overlay.hide_count;
  chrome::g_events.clear();
  showing_at_exec = false;
  assert(overlay.CanExecuteBrowserCommand(kIdcFocusLocation));
  overlay.ExecuteBrowserCommand(kIdcFocusLocation);
  assert(overlay.showing);
  assert(showing_at_exec);
  assert(overlay.hide_count == hides_before_focus);
  assert(chrome::g_executed.back().first == &member_browser);
  assert(chrome::g_executed.back().second == kIdcFocusLocation);
  assert((chrome::g_events == std::vector<std::string>{"exec:39001"}));

  // Target is resolved BEFORE Hide() so state changes inside Hide() do not
  // reroute execution away from the pre-resolved live member browser.
  overlay.showing = true;
  chrome::g_events.clear();
  overlay.on_hide = [&]() { sidebar.active_browser = nullptr; };
  overlay.ExecuteBrowserCommand(kIdcFind);
  overlay.on_hide = nullptr;
  assert(chrome::g_executed.back().first == &member_browser);
  assert(chrome::g_executed.back().second == kIdcFind);
  assert((chrome::g_events == std::vector<std::string>{"hide", "exec:37000"}));

  // If Hide() destroys/invalidates target, ExecuteCommand must be skipped safely.
  BrowserWindowInterface dying_browser;
  chrome::g_enabled.insert({&dying_browser, kIdcFind});
  sidebar.active_browser = &dying_browser;
  overlay.showing = true;
  const size_t executed_before_dying = chrome::g_executed.size();
  chrome::g_events.clear();
  overlay.on_hide = [&]() { dying_browser.InvalidateWeakPtrs(); };
  overlay.ExecuteBrowserCommand(kIdcFind);
  overlay.on_hide = nullptr;
  assert(!overlay.showing);
  assert(chrome::g_executed.size() == executed_before_dying);
  assert((chrome::g_events == std::vector<std::string>{"hide"}));

  // Sidebar present with null active browser -> falls back to browser_.
  sidebar.active_browser = nullptr;
  overlay.showing = true;
  assert(overlay.CanExecuteBrowserCommand(kIdcFind));
  return 0;
}
''',
        encoding="utf-8",
    )
    exe = work / exe_name("overlay_cmd_cpp_test")
    cas_check_call(
        [*cxx_command(cxx), "-std=c++20", "-Wall", "-Wextra", "-Werror",
         "-I" + str(work), "-I" + str(root / "engine/overlay"),
         str(cpp_test), "-o", str(exe)],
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
             "-I" + str(work), "-I" + str(root / "engine/overlay"),
             "-x", "objective-c++",
             str(pathlib.Path(__file__).with_suffix(".inc")),
             "-framework", "Cocoa", "-o", str(mac_exe)],
            check=True,
        )
        subprocess.run([str(mac_exe)], check=True)
print("OVERLAY_COMMAND_DISPATCH_TEST_OK")
