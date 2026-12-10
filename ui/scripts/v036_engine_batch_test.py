#!/usr/bin/env python3
"""Production C++20 regression tests for v0.3.6 closing engine/ C++ batch.

Extracts and runs REAL production code from:
  1. `zan_invar_sidebar.h` & `zan_invar_sidebar.cc`:
     - `OnTabPinnedStateChanged` compiled under BOTH `CHROME_VERSION_MAJOR=159`
       (`TabInterface*, int`) and `CHROME_VERSION_MAJOR=160` (`tabs::TabHandle`)
       verifying exact `override` signature + null-handle safety + pin/unpin.
     - `ZanPinnedTabOriginData` (`WebContentsUserData`) + `HandleTabPinnedStateChanged`
       + `SeedPinnedTabOrigins` + `kReplaced` origin copy + cross-window rescue /
       standalone promotion survival + `~WebContents()` automatic reclamation.
  2. `zan_shell_view.cc`:
     - `ZanShellView::CopyCurrentUrl()` compiled under BOTH desktop (`IS_CHROMEOS=0`)
       and ChromeOS (`IS_CHROMEOS=1`), verifying `false` + 0 clipboard writes when
       sharing is disabled by policy or active tab is `about:blank` / NTP, and
       `true` + exact clipboard write + toast on normal pages.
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

PIN_DATA_CLASS = take(
    SIDEBAR_CC,
    "class ZanPinnedTabOriginData",
    "ZanInvarSidebar::PendingArchive::PendingArchive()",
)
SEED_PIN_FN = take(
    SIDEBAR_CC,
    "void ZanInvarSidebar::SeedPinnedTabOrigins()",
    "void ZanInvarSidebar::PushSnapshot()",
)
HANDLE_PIN_FN = take(
    SIDEBAR_CC,
    "void ZanInvarSidebar::HandleTabPinnedStateChanged(",
    "#if CHROME_VERSION_MAJOR >= 160\nvoid ZanInvarSidebar::OnTabPinnedStateChanged",
)
REPLACED_SNIP = take(
    SIDEBAR_CC,
    "if (replace->old_contents && replace->new_contents) {",
    "if (replace->old_contents) {",
)
COPY_CURRENT_URL_FN = take(
    SHELL_VIEW_CC,
    "bool ZanShellView::CopyCurrentUrl() {",
    "bool ZanShellView::ShowCommandOverlay(",
)


def make_sidebar_harness() -> str:
    return f"""
#include <cassert>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_toast_policy.h"

static int g_live_origin_objects = 0;

struct GURL {{
  std::string s;
  const std::string& spec() const {{ return s; }}
}};

namespace base {{
class SupportsUserData {{
 public:
  struct Data {{
    virtual ~Data() = default;
  }};
  virtual ~SupportsUserData() = default;
  void SetUserData(const void* key, std::unique_ptr<Data> data) {{
    if (data) {{
      map_[key] = std::move(data);
    }} else {{
      map_.erase(key);
    }}
  }}
  Data* GetUserData(const void* key) const {{
    auto it = map_.find(key);
    return it == map_.end() ? nullptr : it->second.get();
  }}
  void RemoveUserData(const void* key) {{ map_.erase(key); }}
 private:
  std::map<const void*, std::unique_ptr<Data>> map_;
}};
}}  // namespace base

namespace content {{
class WebContents : public base::SupportsUserData {{
 public:
  explicit WebContents(std::string url) : url_{{std::move(url)}} {{}}
  const GURL& GetVisibleURL() const {{ return url_; }}
  void SetVisibleURL(std::string url) {{ url_.s = std::move(url); }}
 private:
  GURL url_;
}};

template <typename T>
class WebContentsUserData : public base::SupportsUserData::Data {{
 public:
  explicit WebContentsUserData(WebContents&) {{ ++g_live_origin_objects; }}
  ~WebContentsUserData() override {{ --g_live_origin_objects; }}
  static void CreateForWebContents(WebContents* wc) {{
    if (wc && !FromWebContents(wc)) {{
      wc->SetUserData(UserDataKey(), std::unique_ptr<T>(new T(wc)));
    }}
  }}
  static T* FromWebContents(WebContents* wc) {{
    return wc ? static_cast<T*>(wc->GetUserData(UserDataKey())) : nullptr;
  }}
  static const void* UserDataKey() {{ return &T::kUserDataKey; }}
}};
}}  // namespace content

#define WEB_CONTENTS_USER_DATA_KEY_DECL() static const int kUserDataKey
#define WEB_CONTENTS_USER_DATA_KEY_IMPL(Type) const int Type::kUserDataKey = 0

namespace tabs {{
class TabInterface {{
 public:
  content::WebContents* wc = nullptr;
  bool pinned = false;
  content::WebContents* GetContents() const {{ return wc; }}
  bool IsPinned() const {{ return pinned; }}
}};
class TabHandle {{
 public:
  explicit TabHandle(TabInterface* t) : t_(t) {{}}
  TabInterface* Get() const {{ return t_; }}
 private:
  TabInterface* t_;
}};
}}  // namespace tabs

class TabStripModel {{
 public:
  std::vector<tabs::TabInterface*> tabs;
  int count() const {{ return static_cast<int>(tabs.size()); }}
  bool IsTabPinned(int i) const {{ return tabs[i]->pinned; }}
  content::WebContents* GetWebContentsAt(int i) const {{ return tabs[i]->wc; }}
}};

class BrowserWindowInterface {{
 public:
  TabStripModel model;
  TabStripModel* GetTabStripModel() {{ return &model; }}
}};

class TabStripModelObserver {{
 public:
  virtual ~TabStripModelObserver() = default;
#if CHROME_VERSION_MAJOR >= 160
  virtual void OnTabPinnedStateChanged(tabs::TabHandle) {{}}
#else
  virtual void OnTabPinnedStateChanged(tabs::TabInterface*, int) {{}}
#endif
}};

{PIN_DATA_CLASS}

class ZanInvarSidebar : public TabStripModelObserver {{
 public:
  BrowserWindowInterface* active_browser_ = nullptr;
  TabStripModel* observed_model_ = nullptr;
  int push_count_ = 0;

  BrowserWindowInterface* GetActiveBrowser() {{ return active_browser_; }}
  void PushSnapshot() {{ ++push_count_; }}
  void SeedPinnedTabOrigins();
  void HandleTabPinnedStateChanged(content::WebContents* wc, bool is_pinned);
{PIN_HDR_BLOCK.group(0)}
}};

{SEED_PIN_FN}
{HANDLE_PIN_FN}
{PIN_CC_BLOCK.group(0)}

struct ReplaceChange {{
  content::WebContents* old_contents;
  content::WebContents* new_contents;
}};

static void RunReplacedCopy(const ReplaceChange* replace) {{
  {REPLACED_SNIP}
}}

int main() {{
  // 1. Pin tab A in source member sidebar, navigate to B, rescue/promote to a NEW sidebar.
  BrowserWindowInterface member_win;
  BrowserWindowInterface promoted_win;
  ZanInvarSidebar source_sidebar;
  source_sidebar.active_browser_ = &member_win;
  source_sidebar.observed_model_ = &member_win.model;

  auto wc_a = std::make_unique<content::WebContents>("https://docs.example/start");
  tabs::TabInterface tab_a{{wc_a.get(), true}};
  member_win.model.tabs.push_back(&tab_a);

  TabStripModelObserver* obs = &source_sidebar;
#if CHROME_VERSION_MAJOR >= 160
  obs->OnTabPinnedStateChanged(tabs::TabHandle(&tab_a));
  obs->OnTabPinnedStateChanged(tabs::TabHandle(nullptr));
#else
  obs->OnTabPinnedStateChanged(&tab_a, 0);
  obs->OnTabPinnedStateChanged(nullptr, 0);
#endif
  assert(source_sidebar.push_count_ == 2);
  assert(ZanPinnedTabOriginData::Get(wc_a.get()) == "https://docs.example/start");
  assert(g_live_origin_objects == 1);

  // Navigate away to B, then rescue/promote tab into a brand-new sidebar.
  wc_a->SetVisibleURL("https://docs.example/subpage");
  promoted_win.model.tabs.push_back(&tab_a);
  ZanInvarSidebar new_sidebar;
  new_sidebar.active_browser_ = &promoted_win;
  new_sidebar.observed_model_ = &promoted_win.model;
  new_sidebar.SeedPinnedTabOrigins();  // must NOT clobber existing origin A with B

  const std::string origin_after_rescue = ZanPinnedTabOriginData::Get(wc_a.get());
  assert(origin_after_rescue == "https://docs.example/start");
  assert(zan::DecideResetPinnedTabAction(true, wc_a->GetVisibleURL().spec(), origin_after_rescue) ==
         zan::ResetPinnedTabAction::kResetToOrigin);

  // Once reset back to A, second reset returns kUnload.
  wc_a->SetVisibleURL("https://docs.example/start");
  assert(zan::DecideResetPinnedTabAction(true, wc_a->GetVisibleURL().spec(), origin_after_rescue) ==
         zan::ResetPinnedTabAction::kUnload);

  // 2. Discard/reload replacement (`kReplaced`) preserves pinned origin on new WebContents.
  auto wc_reloaded = std::make_unique<content::WebContents>("https://docs.example/start");
  ReplaceChange rep{{wc_a.get(), wc_reloaded.get()}};
  RunReplacedCopy(&rep);
  tab_a.wc = wc_reloaded.get();
  assert(ZanPinnedTabOriginData::Get(wc_reloaded.get()) == "https://docs.example/start");
  assert(g_live_origin_objects == 2);

  // 3. Closing old WebContents reclaims origin data automatically (0 leaks).
  wc_a.reset();
  assert(g_live_origin_objects == 1);

  // 4. Session-restored pinned tab (never saw OnTabPinnedStateChanged) gets seeded once.
  auto wc_restored = std::make_unique<content::WebContents>("https://mail.example/inbox");
  tabs::TabInterface tab_restored{{wc_restored.get(), true}};
  promoted_win.model.tabs.push_back(&tab_restored);
  new_sidebar.SeedPinnedTabOrigins();
  assert(ZanPinnedTabOriginData::Get(wc_restored.get()) == "https://mail.example/inbox");
  assert(g_live_origin_objects == 2);

  // 5. Unpin clears origin data immediately.
  tab_restored.pinned = false;
  TabStripModelObserver* obs2 = &new_sidebar;
#if CHROME_VERSION_MAJOR >= 160
  obs2->OnTabPinnedStateChanged(tabs::TabHandle(&tab_restored));
#else
  obs2->OnTabPinnedStateChanged(&tab_restored, 1);
#endif
  assert(ZanPinnedTabOriginData::Get(wc_restored.get()).empty());
  assert(g_live_origin_objects == 1);

  wc_reloaded.reset();
  wc_restored.reset();
  assert(g_live_origin_objects == 0);
  std::cout << "PINNED_ORIGIN_M" << CHROME_VERSION_MAJOR << "_PASS\\n";
  return 0;
}}
"""


def make_copy_url_harness() -> str:
    return f"""
#include <cassert>
#include <iostream>
#include <string>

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
}}  // namespace base

static std::u16string g_clipboard_text;
static int g_clipboard_writes = 0;

namespace ui {{
enum class ClipboardBuffer {{ kCopyPaste }};
struct ScopedClipboardWriter {{
  explicit ScopedClipboardWriter(ClipboardBuffer) {{}}
  void WriteText(const std::u16string& text) {{
    g_clipboard_text = text;
    ++g_clipboard_writes;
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
  bool CopyCurrentUrl();
}};

{COPY_CURRENT_URL_FN}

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
  assert(!view.CopyCurrentUrl());
  assert(g_clipboard_writes == 0 && view.toast_count_ == 0);

  // 2. Member sharing enabled, but about:blank / chrome://newtab -> returns false.
  member.profile.prefs.sharing_enabled = true;
  member.copy_cmd_enabled = true;
  wc.visible = GURL{{"about:blank", true}};
  assert(!view.CopyCurrentUrl());
  wc.visible = GURL{{"chrome://newtab/", true}};
  assert(!view.CopyCurrentUrl());
  assert(g_clipboard_writes == 0 && view.toast_count_ == 0);

  // 3. Valid web URL -> returns true, writes clipboard, shows toast.
  wc.visible = GURL{{"https://example.org/docs", true}};
  assert(view.CopyCurrentUrl());
  assert(g_clipboard_writes == 1 && view.toast_count_ == 1);
  assert(g_clipboard_text == u"https://example.org/docs");
  assert(view.last_toast_ == "Copied current URL!");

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
        sidebar_code = make_sidebar_harness()
        compile_and_run(cxx, is_unix, tmp, "pinned_m159", sidebar_code, ["CHROME_VERSION_MAJOR=159"])
        compile_and_run(cxx, is_unix, tmp, "pinned_m160", sidebar_code, ["CHROME_VERSION_MAJOR=160"])
        copy_code = make_copy_url_harness()
        compile_and_run(cxx, is_unix, tmp, "copy_desktop", copy_code, ["BUILDFLAG_IS_CHROMEOS=0"])
        compile_and_run(cxx, is_unix, tmp, "copy_chromeos", copy_code, ["BUILDFLAG_IS_CHROMEOS=1"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
