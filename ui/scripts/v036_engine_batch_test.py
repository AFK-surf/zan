#!/usr/bin/env python3
"""Production C++20 regression tests for v0.3.6 core engine/ C++ batch.

Extracts and runs REAL production code from:
  1. `zan_invar_sidebar.h` & `zan_invar_sidebar.cc`:
     - `OnTabPinnedStateChanged` compiled under BOTH `CHROME_VERSION_MAJOR=159`
       (`TabInterface*, int`) and `CHROME_VERSION_MAJOR=160` (`tabs::TabHandle`)
       verifying exact `override` signature + snapshot push.
  2. `zan_shell_view.cc`:
     - `ZanShellView::CopyCurrentUrl` + `OnCopyCurrentUrlVerified` compiled under
       BOTH desktop (`IS_CHROMEOS=0`) and ChromeOS (`IS_CHROMEOS=1`), verifying:
         a) sharing disabled by policy -> `false`, 0 writes, 0 toasts;
         b) `about:blank` / `chrome://newtab/` -> `false`, 0 writes, 0 toasts;
         c) valid URL -> `true`, clipboard written, toast shown;
         d) Windows clipboard acquire failure (`seq_delta=0`) -> `false`, 0 writes, 0 toasts;
         e) Windows `EmptyClipboard()` succeeds (`seq_delta=1`) + `SetClipboardData()`
            fails (empty read-back) -> `false`, 0 writes, 0 toasts!
"""

from pathlib import Path
from tempfile import TemporaryDirectory
import os
import platform
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
SIDEBAR_H = (ZAN_DIR / "zan_invar_sidebar.h").read_text(encoding="utf-8")
SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SHELL_VIEW_CC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")


def take(src: str, start: str, end: str) -> str:
    i = src.index(start)
    j = src.index(end, i)
    return src[i:j]


PIN_HDR_BLOCK = re.search(
    r"#if CHROME_VERSION_MAJOR >= 160\n.*?#endif\n", SIDEBAR_H, re.S
)
PIN_CC_BLOCK = re.search(
    r"#if CHROME_VERSION_MAJOR >= 160\nvoid ZanInvarSidebar::OnTabPinnedStateChanged.*?#endif\n",
    SIDEBAR_CC,
    re.S,
)
assert PIN_HDR_BLOCK and PIN_CC_BLOCK, "Missing CHROME_VERSION_MAJOR >= 160 dual-compat OnTabPinnedStateChanged"

COPY_CURRENT_URL_FN = take(
    SHELL_VIEW_CC,
    "void ZanShellView::CopyCurrentUrl(",
    "bool ZanShellView::ShowCommandOverlay(",
)


def make_m160_pin_harness() -> str:
    return f"""
#include <cassert>
#include <iostream>

namespace tabs {{
class TabInterface {{}};
class TabHandle {{
 public:
  explicit TabHandle(TabInterface* t) : t_(t) {{}}
  TabInterface* Get() const {{ return t_; }}
 private:
  TabInterface* t_;
}};
}}  // namespace tabs

class TabStripModelObserver {{
 public:
  virtual ~TabStripModelObserver() = default;
#if CHROME_VERSION_MAJOR >= 160
  virtual void OnTabPinnedStateChanged(tabs::TabHandle) {{}}
#else
  virtual void OnTabPinnedStateChanged(tabs::TabInterface*, int) {{}}
#endif
}};

class ZanInvarSidebar : public TabStripModelObserver {{
 public:
  int push_count_ = 0;
  void PushSnapshot() {{ ++push_count_; }}
{PIN_HDR_BLOCK.group(0)}
}};

{PIN_CC_BLOCK.group(0)}

int main() {{
  ZanInvarSidebar sidebar;
  tabs::TabInterface tab;
  TabStripModelObserver* obs = &sidebar;
#if CHROME_VERSION_MAJOR >= 160
  obs->OnTabPinnedStateChanged(tabs::TabHandle(&tab));
  obs->OnTabPinnedStateChanged(tabs::TabHandle(nullptr));
#else
  obs->OnTabPinnedStateChanged(&tab, 0);
  obs->OnTabPinnedStateChanged(nullptr, 0);
#endif
  assert(sidebar.push_count_ == 2);
  std::cout << "ON_TAB_PINNED_M" << CHROME_VERSION_MAJOR << "_PASS\\n";
  return 0;
}}
"""


def make_copy_url_harness() -> str:
    return f"""
#include <cassert>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "chrome/browser/ui/zan/zan_toast_policy.h"

#define BUILDFLAG(X) BUILDFLAG_##X
#define BUILDFLAG_IS_ANDROID 0

namespace prefs {{
inline constexpr const char* kDesktopSharingHubEnabled = "desktop_sharing_hub_enabled";
}}
inline constexpr int IDC_COPY_URL = 35001;

struct GURL {{
  std::string s;
  bool valid = true;
  bool is_valid() const {{ return valid && !s.empty(); }}
  bool IsAboutBlank() const {{ return s == "about:blank"; }}
  const std::string& spec() const {{ return s; }}
}};

namespace base {{
std::u16string UTF8ToUTF16(const std::string& s) {{
  return std::u16string(s.begin(), s.end());
}}
template <typename Sig>
class OnceCallback;
template <typename R, typename... Args>
class OnceCallback<R(Args...)> {{
 public:
  OnceCallback() = default;
  OnceCallback(std::function<R(Args...)> fn) : fn_(std::move(fn)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn_); }}
  R Run(Args... args) && {{
    auto f = std::move(fn_);
    return f(std::forward<Args>(args)...);
  }}
 private:
  std::function<R(Args...)> fn_;
}};
template <typename T>
class WeakPtr {{
 public:
  explicit WeakPtr(T* p) : p_(p) {{}}
  T* p_;
}};
template <typename T>
class WeakPtrFactory {{
 public:
  explicit WeakPtrFactory(T* p) : p_(p) {{}}
  WeakPtr<T> GetWeakPtr() {{ return WeakPtr<T>(p_); }}
 private:
  T* p_;
}};
template <typename C, typename... Bound>
auto BindOnce(void (C::*m)(std::u16string, OnceCallback<void(bool)>, std::u16string),
              WeakPtr<C> self,
              std::u16string expected,
              OnceCallback<void(bool)> done) {{
  auto shared_done = std::make_shared<OnceCallback<void(bool)>>(std::move(done));
  return OnceCallback<void(std::u16string)>(
      [self, m, expected = std::move(expected), shared_done](std::u16string actual) mutable {{
        (self.p_->*m)(std::move(expected), std::move(*shared_done), std::move(actual));
      }});
}}
}}  // namespace base

enum class ClipboardMode {{ kOk, kAcquireFail, kEmptyOnlyFail }};
static std::u16string g_clipboard_text;
static int g_clipboard_writes = 0;
static int g_clipboard_seq = 1;
static ClipboardMode g_clipboard_mode = ClipboardMode::kOk;

namespace ui {{
enum class ClipboardBuffer {{ kCopyPaste }};
struct ClipboardSequenceNumberToken {{
  int v = 0;
  bool operator==(const ClipboardSequenceNumberToken&) const = default;
}};
struct DataTransferEndpoint {{}};
struct Clipboard {{
  ClipboardSequenceNumberToken tok{{1}};
  static Clipboard* GetForCurrentThread() {{
    static Clipboard inst;
    return &inst;
  }}
  const ClipboardSequenceNumberToken& GetSequenceNumber(ClipboardBuffer) {{
    tok.v = g_clipboard_seq;
    return tok;
  }}
  void ReadText(ClipboardBuffer,
                const std::optional<DataTransferEndpoint>&,
                base::OnceCallback<void(std::u16string)> cb) const {{
    std::move(cb).Run(g_clipboard_text);
  }}
}};
struct ScopedClipboardWriter {{
  explicit ScopedClipboardWriter(ClipboardBuffer) {{}}
  void WriteText(const std::u16string& text) {{
    if (g_clipboard_mode == ClipboardMode::kAcquireFail) {{
      return;
    }}
    if (g_clipboard_mode == ClipboardMode::kEmptyOnlyFail) {{
      g_clipboard_text.clear();
      ++g_clipboard_seq;
      return;
    }}
    g_clipboard_text = text;
    ++g_clipboard_writes;
    ++g_clipboard_seq;
  }}
}};
}}  // namespace ui

struct PrefService {{
  bool sharing_enabled = true;
  bool GetBoolean(const char*) const {{ return sharing_enabled; }}
}};
struct Profile {{
  PrefService prefs;
  const PrefService* GetPrefs() const {{ return &prefs; }}
}};
namespace content {{
struct WebContents {{
  GURL visible;
  GURL committed;
  const GURL& GetVisibleURL() const {{ return visible; }}
  const GURL& GetLastCommittedURL() const {{ return committed; }}
}};
}}  // namespace content
struct TabStripModel {{
  content::WebContents* active = nullptr;
  content::WebContents* GetActiveWebContents() {{ return active; }}
}};
struct BrowserWindowInterface {{
  Profile profile;
  TabStripModel model;
  bool copy_cmd_enabled = true;
  Profile* GetProfile() {{ return &profile; }}
  TabStripModel* GetTabStripModel() {{ return &model; }}
}};
namespace chrome {{
bool IsCommandEnabled(BrowserWindowInterface* b, int) {{
  return b && b->copy_cmd_enabled;
}}
}}  // namespace chrome
struct ZanWindowGroup {{
  BrowserWindowInterface* member = nullptr;
  BrowserWindowInterface* active_member() {{ return member; }}
}};
struct ZanWindowGroupManager {{
  static inline ZanWindowGroupManager* inst = nullptr;
  ZanWindowGroup* group = nullptr;
  static ZanWindowGroupManager* GetInstance() {{ return inst; }}
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface*) {{ return group; }}
}};

using zan::ShouldCopyTabUrl;

class ZanShellView {{
 public:
  BrowserWindowInterface* browser_ = nullptr;
  int toast_count_ = 0;
  std::string last_toast_;
  void ShowToast(const std::string& msg) {{
    ++toast_count_;
    last_toast_ = msg;
  }}
  void CopyCurrentUrl(base::OnceCallback<void(bool)> done);
  void OnCopyCurrentUrlVerified(std::u16string expected,
                                base::OnceCallback<void(bool)> done,
                                std::u16string actual);
  base::WeakPtrFactory<ZanShellView> weak_factory_{{this}};
}};

{COPY_CURRENT_URL_FN}

static bool RunCopySync(ZanShellView& view) {{
  bool called = false;
  bool result = false;
  view.CopyCurrentUrl(base::OnceCallback<void(bool)>(
      [&called, &result](bool ok) {{
        called = true;
        result = ok;
      }}));
  assert(called);
  return result;
}}

int main() {{
  BrowserWindowInterface host;
  BrowserWindowInterface member;
  ZanWindowGroup group{{&member}};
  ZanWindowGroupManager mgr{{&group}};
  ZanWindowGroupManager::inst = &mgr;

  content::WebContents wc;
  member.model.active = &wc;

  ZanShellView view;
  view.browser_ = &host;

  // 1. Member sharing disabled -> returns false, 0 clipboard writes, 0 toasts.
  wc.visible = GURL{{"https://example.org/docs", true}};
  member.profile.prefs.sharing_enabled = false;
  member.copy_cmd_enabled = false;
  assert(!RunCopySync(view));
  assert(g_clipboard_writes == 0 && view.toast_count_ == 0);

  // 2. Member sharing enabled, but about:blank / chrome://newtab -> returns false.
  member.profile.prefs.sharing_enabled = true;
  member.copy_cmd_enabled = true;
  wc.visible = GURL{{"about:blank", true}};
  assert(!RunCopySync(view));
  wc.visible = GURL{{"chrome://newtab/", true}};
  assert(!RunCopySync(view));
  assert(g_clipboard_writes == 0 && view.toast_count_ == 0);

  // 3. Valid web URL -> returns true, writes clipboard, shows toast.
  g_clipboard_mode = ClipboardMode::kOk;
  wc.visible = GURL{{"https://example.org/docs", true}};
  assert(RunCopySync(view));
  assert(g_clipboard_writes == 1 && view.toast_count_ == 1);
  assert(g_clipboard_text == u"https://example.org/docs");
  assert(view.last_toast_ == "Copied current URL!");

  // 4. Windows clipboard acquisition failure (seq_delta == 0) -> returns false, 0 writes, 0 toasts, preserves prior text.
  g_clipboard_mode = ClipboardMode::kAcquireFail;
  wc.visible = GURL{{"https://example.org/next", true}};
  assert(!RunCopySync(view));
  assert(g_clipboard_writes == 1 && view.toast_count_ == 1);
  assert(g_clipboard_text == u"https://example.org/docs");

  // 5. Windows EmptyClipboard succeeded (seq_delta == 1) + SetClipboardData failed (clipboard empty) -> returns false, 0 writes, 0 toasts!
  g_clipboard_mode = ClipboardMode::kEmptyOnlyFail;
  const int seq_before = g_clipboard_seq;
  wc.visible = GURL{{"https://example.org/empty-fail", true}};
  assert(!RunCopySync(view));
  assert(g_clipboard_seq - seq_before == 1);
  assert(g_clipboard_writes == 1 && view.toast_count_ == 1);
  assert(g_clipboard_text.empty());

  std::cout << "COPY_CURRENT_URL_RPC_PASS (IS_CHROMEOS=" << BUILDFLAG_IS_CHROMEOS << ")\\n";
  return 0;
}}
"""


def compile_and_run(cxx: str, is_unix: bool, tmp: Path, name: str, code: str, defs: list[str]) -> None:
    src = tmp / f"{name}.cc"
    exe = tmp / (f"{name}.exe" if not is_unix else name)
    src.write_text(code, encoding="utf-8")
    cmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'engine/overlay'}"]
    cmd += [f"-D{d}" for d in defs]
    if is_unix:
        cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    cmd += [str(src), "-o", str(exe)]
    subprocess.run(cmd, check=True)
    subprocess.run([str(exe)], check=True)


def main() -> int:
    cxx = os.environ.get("CXX", "clang++")
    is_unix = platform.system() in ("Darwin", "Linux")
    with TemporaryDirectory() as td:
        tmp = Path(td)
        pin_code = make_m160_pin_harness()
        compile_and_run(cxx, is_unix, tmp, "pin_m159", pin_code, ["CHROME_VERSION_MAJOR=159"])
        compile_and_run(cxx, is_unix, tmp, "pin_m160", pin_code, ["CHROME_VERSION_MAJOR=160"])
        copy_code = make_copy_url_harness()
        compile_and_run(cxx, is_unix, tmp, "copy_desktop", copy_code, ["BUILDFLAG_IS_CHROMEOS=0"])
        compile_and_run(cxx, is_unix, tmp, "copy_chromeos", copy_code, ["BUILDFLAG_IS_CHROMEOS=1"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
