#!/usr/bin/env python3
"""Offline C++20 (ASan+UBSan, -Wunsafe-buffer-usage) regression test for native
Chromium Views Toast interception and routing to Zan's GPU Invar ZanToastWidget.

Extracts and runs the REAL production toast-handler registry from `zan_hooks.cc`
and verifies:
  1. Normal browser window routes non-empty messages to its registered handler.
  2. Route D member browser forwards to its owning host browser's handler.
  3. Empty messages, null browser, !IsShellEnabled(), and !IsInvarUiEnabled()
     return false without invoking any handler.
  4. Stale/mismatched tokens do not unregister a newer handler; matching token
     unregisters cleanly and subsequent calls fall back (return false).
  5. Re-entrant unregistration inside the callback is safe under ASan+UBSan.
  6. Repeated consecutive triggers ("Image copied", "Link copied", ...) succeed
     without blocking.
  7. ZanShellView constructor/destructor lifecycle wires RegisterToastHandler
     and UnregisterToastHandler before toast_.reset() (and on fail-open Init).
  8. 0009-native-toast-routing.patch places ShowToast interception strictly
     before `currently_showing_toast_id_ = params.toast_id;`.
"""

import os
from pathlib import Path
import platform
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
HOOKS_CC = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
SHELL_VIEW_CC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
PATCH_TEXT = (ROOT / "engine/patches/0009-native-toast-routing.patch").read_text(
    encoding="utf-8"
)


def extract_slice(source: str, start: str, end: str) -> str:
    idx = source.index(start)
    end_idx = source.index(end, idx)
    return source[idx:end_idx]


def build_cpp_source() -> str:
    toast_struct = extract_slice(
        HOOKS_CC,
        "struct RegisteredToastHandler {\n",
        "int g_bypass_depth = 0;\n",
    )
    toast_map = extract_slice(
        HOOKS_CC,
        "std::map<const BrowserWindowInterface*, RegisteredToastHandler>&\nToastHandlerMap() {",
        "std::map<const BrowserWindowInterface*, const BrowserWindowInterface*>&\nMemberHostMap() {",
    )
    member_map = extract_slice(
        HOOKS_CC,
        "std::map<const BrowserWindowInterface*, const BrowserWindowInterface*>&\nMemberHostMap() {",
        "std::set<const BrowserWindowInterface*>& RouteDHiddenHosts() {",
    )
    toast_fns = extract_slice(
        HOOKS_CC,
        "uint64_t RegisterToastHandler(",
        "ScopedPendingMemberProfile::ScopedPendingMemberProfile(",
    )
    member_fns = extract_slice(
        HOOKS_CC,
        "void RegisterMemberBrowser(",
        "bool IsMemberBrowser(",
    )

    return f"""
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class BrowserWindowInterface {{}};

namespace base {{
template <typename T>
class NoDestructor {{
 public:
  T& operator*() {{ return value_; }}
 private:
  T value_{{}};
}};

template <typename Sig>
class RepeatingCallback;

template <typename R, typename... Args>
class RepeatingCallback<R(Args...)> {{
 public:
  RepeatingCallback() = default;
  explicit RepeatingCallback(std::function<R(Args...)> fn) : fn_(std::move(fn)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn_); }}
  R Run(Args... args) const {{ return fn_(std::forward<Args>(args)...); }}
 private:
  std::function<R(Args...)> fn_;
}};
}}  // namespace base

namespace zan {{

using ToastHandler = base::RepeatingCallback<bool(const std::string& message)>;

bool g_shell_enabled = true;
bool g_invar_enabled = true;

bool IsShellEnabled() {{ return g_shell_enabled; }}
bool IsInvarUiEnabled() {{ return g_invar_enabled; }}

const BrowserWindowInterface* GetHostForMemberBrowser(
    const BrowserWindowInterface* browser);

namespace {{
{toast_struct}
uint64_t g_next_toast_token = 1;
{toast_map}
{member_map}
}}  // namespace

{toast_fns}
{member_fns}

}}  // namespace zan

namespace {{
int g_checks = 0;
void Check(bool ok, std::string_view what) {{
  ++g_checks;
  if (!ok) {{
    std::cerr << "NATIVE_TOAST_ROUTING_FAIL: " << what << "\\n";
    std::exit(1);
  }}
}}
}}  // namespace

int main() {{
  BrowserWindowInterface host;
  BrowserWindowInterface member;
  BrowserWindowInterface orphan;

  std::vector<std::string> delivered;
  auto make_cb = [&delivered]() {{
    return zan::ToastHandler([&delivered](const std::string& msg) -> bool {{
      delivered.push_back(msg);
      return true;
    }});
  }};

  // 1. Unregistered browser returns false (falls back to native Chromium toast).
  Check(!zan::MaybeShowZanToastForBrowser(&host, "Image copied"),
        "unregistered host returns false");
  Check(delivered.empty(), "no delivery when unregistered");

  // 2. Null browser / null callback rejected.
  Check(zan::RegisterToastHandler(nullptr, make_cb()) == 0,
        "RegisterToastHandler rejects null browser");
  Check(zan::RegisterToastHandler(&host, zan::ToastHandler()) == 0,
        "RegisterToastHandler rejects null handler");

  // 3. Normal host registration + consecutive triggers never block.
  const uint64_t tok1 = zan::RegisterToastHandler(&host, make_cb());
  Check(tok1 != 0, "valid registration returns non-zero token");
  Check(zan::MaybeShowZanToastForBrowser(&host, "Image copied"),
        "first Image copied routed to ZanToastWidget");
  Check(zan::MaybeShowZanToastForBrowser(&host, "Link copied"),
        "second Link copied routed without blocking");
  Check(zan::MaybeShowZanToastForBrowser(&host, "Image copied"),
        "repeated Image copied routed without blocking");
  Check(delivered.size() == 3 && delivered[0] == "Image copied" &&
            delivered[1] == "Link copied" && delivered[2] == "Image copied",
        "all 3 messages delivered in order");

  // 4. Empty message, null browser, shell disabled, Invar disabled -> false.
  Check(!zan::MaybeShowZanToastForBrowser(&host, ""),
        "empty message rejected");
  Check(!zan::MaybeShowZanToastForBrowser(nullptr, "Image copied"),
        "null browser rejected");
  zan::g_shell_enabled = false;
  Check(!zan::MaybeShowZanToastForBrowser(&host, "Image copied"),
        "shell disabled returns false");
  zan::g_shell_enabled = true;
  zan::g_invar_enabled = false;
  Check(!zan::MaybeShowZanToastForBrowser(&host, "Image copied"),
        "invar disabled returns false");
  zan::g_invar_enabled = true;
  Check(delivered.size() == 3, "rejected calls did not invoke handler");

  // 5. Route D member browser forwards to host handler.
  zan::RegisterMemberBrowser(&member, &host);
  Check(zan::MaybeShowZanToastForBrowser(&member, "Image copied"),
        "member browser forwards toast to host handler");
  Check(delivered.size() == 4 && delivered[3] == "Image copied",
        "member forwarded message reached host");

  // Orphan member without host returns false.
  zan::RegisterMemberBrowser(&orphan, nullptr);
  Check(!zan::MaybeShowZanToastForBrowser(&orphan, "Image copied"),
        "member without host returns false");
  zan::UnregisterMemberBrowser(&orphan);

  // 6. Stale token cannot remove a newer registration; matching token does.
  std::vector<std::string> delivered2;
  const uint64_t tok2 = zan::RegisterToastHandler(
      &host, zan::ToastHandler([&delivered2](const std::string& msg) -> bool {{
        delivered2.push_back(msg);
        return true;
      }}));
  Check(tok2 != tok1 && tok2 != 0, "re-registration issues fresh token");
  zan::UnregisterToastHandler(&host, tok1);
  Check(zan::MaybeShowZanToastForBrowser(&host, "Link copied"),
        "stale token did not unregister newer handler");
  Check(delivered2.size() == 1 && delivered2[0] == "Link copied",
        "newer handler received message");

  // 7. Handler returning false triggers runtime fail-open fallback to Chromium.
  std::vector<std::string> failed_attempts;
  const uint64_t fail_tok = zan::RegisterToastHandler(
      &host, zan::ToastHandler([&failed_attempts](const std::string& msg) -> bool {{
        failed_attempts.push_back(msg);
        return false;
      }}));
  Check(fail_tok != 0, "fail-open handler registered");
  Check(!zan::MaybeShowZanToastForBrowser(&host, "Image copied"),
        "handler returning false propagates false for Chromium fallback");
  Check(!zan::MaybeShowZanToastForBrowser(&member, "Link copied"),
        "member forwarding also propagates false on runtime show failure");
  Check(failed_attempts.size() == 2,
        "fail-open handler was invoked for both host and member");

  // 8. Re-entrant unregistration inside callback is memory-safe (ASan+UBSan).
  uint64_t reentrant_tok = 0;
  std::string reentrant_seen;
  reentrant_tok = zan::RegisterToastHandler(
      &host, zan::ToastHandler([&](const std::string& msg) -> bool {{
        reentrant_seen = msg;
        zan::UnregisterToastHandler(&host, reentrant_tok);
        return true;
      }}));
  Check(zan::MaybeShowZanToastForBrowser(&host, "Added to reading list"),
        "re-entrant unregister during callback succeeds");
  Check(reentrant_seen == "Added to reading list",
        "re-entrant callback received message");
  Check(!zan::MaybeShowZanToastForBrowser(&host, "Image copied"),
        "after re-entrant unregister, host returns false");
  Check(!zan::MaybeShowZanToastForBrowser(&member, "Image copied"),
        "after host unregister, member returns false");

  zan::UnregisterMemberBrowser(&member);
  std::cout << "NATIVE_TOAST_ROUTING_CPP_OK: " << g_checks << " checks passed\\n";
  return 0;
}}
"""


def check_shell_view_wiring() -> None:
    ctor = extract_slice(
        SHELL_VIEW_CC,
        "ZanShellView::ZanShellView(",
        "ZanShellView::~ZanShellView()",
    )
    dtor = extract_slice(
        SHELL_VIEW_CC,
        "ZanShellView::~ZanShellView()",
        "bool ZanShellView::ShowToast(",
    )
    added = extract_slice(
        SHELL_VIEW_CC,
        "void ZanShellView::AddedToWidget()",
        "void ZanShellView::RemovedFromWidget()",
    )
    assert "toast_handler_token_ = RegisterToastHandler(" in ctor
    assert "base::BindRepeating(&ZanShellView::ShowToast, base::Unretained(this))" in ctor
    # Fail-open path when invar_sidebar_->Init() fails also unregisters toast handler.
    init_fail = ctor[ctor.index("if (!invar_sidebar_->Init()) {") :]
    assert "UnregisterToastHandler(browser_, toast_handler_token_);" in init_fail
    # Fail-open path when invar_sidebar_->OnAddedToWidget() fails also unregisters toast handler.
    added_fail = added[added.index("if (!invar_sidebar_->OnAddedToWidget()) {") :]
    assert "UnregisterToastHandler(browser_, toast_handler_token_);" in added_fail
    assert "toast_handler_token_ = 0;" in added_fail
    # Destructor unregisters BEFORE toast_.reset() to prevent UAF.
    unreg_idx = dtor.index("UnregisterToastHandler(browser_, toast_handler_token_);")
    reset_idx = dtor.index("toast_.reset();")
    assert unreg_idx < reset_idx, "UnregisterToastHandler must precede toast_.reset()"


def check_patch_structure() -> None:
    assert "index 77b520e599e7aac412305de3a27885ae7215fa5b.." in PATCH_TEXT
    assert "!is_actionable && !current_toast_spec->is_actionable() &&" in PATCH_TEXT
    assert "!current_toast_spec->has_throbber();" in PATCH_TEXT
    show_idx = PATCH_TEXT.index("if (can_route_to_zan && zan::IsShellEnabled() && browser_window_interface_)")
    id_idx = PATCH_TEXT.index("+  currently_showing_toast_id_ = params.toast_id;")
    assert show_idx < id_idx, "ShowToast intercept must precede currently_showing_toast_id_"
    assert "+      params.toast_close_callback.RunAndReset();" in PATCH_TEXT


def main() -> None:
    check_shell_view_wiring()
    check_patch_structure()

    cxx = os.environ.get("CXX", "clang++")
    flags = [
        cxx,
        "-std=c++20",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wunsafe-buffer-usage",
    ]
    if platform.system() in ("Darwin", "Linux"):
        flags.extend(["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])

    with tempfile.TemporaryDirectory(prefix="zan-native-toast-test-") as work:
        src = Path(work) / "native_toast_routing_test.cc"
        exe = Path(work) / "native_toast_routing_test"
        src.write_text(build_cpp_source(), encoding="utf-8")
        subprocess.run([*flags, str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
