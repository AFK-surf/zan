#!/usr/bin/env python3
"""Offline C++20 ASan/UBSan + cross-language wire regression test for B07
(`ZanPeekWidget` Route D multi-Profile alignment + `ZanInvarSidebar` native
Peek RPCs & snapshot producer -> real Pion `zan_shell` consumer).

Extracts and compiles the REAL production methods directly from:
  - `engine/overlay/chrome/browser/ui/zan/zan_peek_widget.cc`
    (`IsAllowedUrl`, `ResolveActiveBrowser`, `GetTargetBrowser`,
     `GetActiveMemberWidget`, `OnActiveProfileChanged`, `Open`, `TakeContents`,
     `Close`, `DeletePending`, `PromoteToTab`, `RequestClose`, `PromoteToSplit`,
     `IsOpen`, `IsActive`, `SerializeState`, `CanPromoteToSplit`,
     `CloseIfFocusMovedToBrowser`, `OnWidgetActivationChanged`,
     `OnWidgetDestroying`, `OnBrowserClosed`)
  - `engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc`
    (`openPeek`, `closePeek`, `promotePeekToTab`, `openPeekInSplit` RPC blocks
     and `canPeekActiveUrl` + `peek` snapshot serialization)
and verifies:
  1. Multi-Profile isolation (Host / Member A / Member B) & scheme guard.
  2. P1-1 (`RequestClose` beforeunload): promotes page and closes THAT EXACT
     `WebContents*` via `TabStripModel::CloseWebContentsAt` even if user
     selects a different unrelated tab before the posted task runs; skips
     safely when the browser closes or `IsDeleteScheduled()` becomes true.
  3. P1-2 (Hidden Peek across Profile switch / direct cross-Profile reopen):
     handles Profile switch even while Peek's parent widget is hidden, and
     preserves dirty `beforeunload` pages in their owning Profile on BOTH
     `OnActiveProfileChanged` and direct cross-Profile `Open()`.
  4. P1-3 (Closing Member browser with empty model / `IsDeleteScheduled()`):
     dirty Peek is NEVER re-inserted into a closing/empty member model.
  5. P2-1 (Late return from external app >120ms later): activating Host or
     Member dismisses Peek while external app / Command Bar keep Peek open.
  6. P2-2 (Host is also target on `OnBrowserClosed`): clears BOTH `browser_`
     and `target_browser_` before closing.
  7. P2-3 (Cross-language wire): compiled C++ producer emits REAL serialized
     JSON (`canPeekActiveUrl` + `peek` from `SerializeState()`), fed verbatim
     into a compiled Pion test importing `zan_shell` (`parse_snapshot_json` +
     `build_overlay_view` + `ui::Tester`), verifying end-to-end RPC dispatch!
"""

from __future__ import annotations

import json
import os
import pathlib
import platform
import shutil
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
PEEK_CC = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_peek_widget.cc"
SIDEBAR_CC = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc"
OVERLAY_CC = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_overlay_widget.cc"
SHELL_CC = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc"
OVERLAY_PION = ROOT / "ui/packages/zan_shell/src/overlay_view.pion"


def extract_function(src: str, signature_prefix: str) -> str:
    start = src.index(signature_prefix)
    brace = src.index("{", start)
    depth = 0
    i = brace
    while i < len(src):
        ch = src[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return src[start : i + 1]
        i += 1
    raise RuntimeError(f"Unmatched braces for {signature_prefix}")


def compile_and_run(compiler: str, cc_path: pathlib.Path, exe_path: pathlib.Path) -> str:
    cmd = [compiler, "-std=c++20", "-Wall", "-Wextra", "-Werror"]
    if platform.system() in ("Darwin", "Linux"):
        cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    cmd += [str(cc_path), "-o", str(exe_path)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"Compile failed ({res.returncode}):\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    run = subprocess.run([str(exe_path)], capture_output=True, text=True)
    if run.returncode != 0:
        raise RuntimeError(
            f"Probe failed ({run.returncode}):\nSTDOUT:\n{run.stdout}\nSTDERR:\n{run.stderr}"
        )
    return run.stdout.strip()


def run_peek_probes(compiler: str, tmp_path: pathlib.Path) -> dict[str, str]:
    peek_src = PEEK_CC.read_text(encoding="utf-8")
    sidebar_src = SIDEBAR_CC.read_text(encoding="utf-8")

    extracted_methods = "\n\n".join(
        extract_function(peek_src, sig)
        for sig in [
            "bool ZanPeekWidget::IsAllowedUrl(",
            "BrowserWindowInterface* ZanPeekWidget::ResolveActiveBrowser()",
            "BrowserWindowInterface* ZanPeekWidget::GetTargetBrowser()",
            "views::Widget* ZanPeekWidget::GetActiveMemberWidget()",
            "void ZanPeekWidget::OnActiveProfileChanged(",
            "bool ZanPeekWidget::Open(",
            "std::unique_ptr<content::WebContents> ZanPeekWidget::TakeContents()",
            "bool ZanPeekWidget::Close()",
            "void ZanPeekWidget::DeletePending()",
            "bool ZanPeekWidget::PromoteToTab(",
            "bool ZanPeekWidget::RequestClose()",
            "ZanPeekWidget::PromoteResult ZanPeekWidget::PromoteToSplit()",
            "bool ZanPeekWidget::IsOpen()",
            "bool ZanPeekWidget::IsActive()",
            "base::DictValue ZanPeekWidget::SerializeState()",
            "bool ZanPeekWidget::CanPromoteToSplit()",
            "void ZanPeekWidget::CloseIfFocusMovedToBrowser()",
            "void ZanPeekWidget::OnWidgetActivationChanged(",
            "void ZanPeekWidget::OnWidgetDestroying(",
            "void ZanPeekWidget::OnBrowserClosed(",
        ]
    )

    rpc_start = sidebar_src.index('  if (method == "openPeek") {')
    rpc_end = sidebar_src.index('  if (method == "deleteProfile") {', rpc_start)
    rpc_block = sidebar_src[rpc_start:rpc_end]

    probe_cc = f"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#define FROM_HERE 0

template <typename T>
class raw_ptr {{
 public:
  raw_ptr() = default;
  raw_ptr(std::nullptr_t) : ptr_(nullptr) {{}}
  raw_ptr(T* p) : ptr_(p) {{}}
  raw_ptr& operator=(T* p) {{ ptr_ = p; return *this; }}
  raw_ptr& operator=(std::nullptr_t) {{ ptr_ = nullptr; return *this; }}
  T* get() const {{ return ptr_; }}
  T* operator->() const {{ return ptr_; }}
  operator T*() const {{ return ptr_; }}
  explicit operator bool() const {{ return ptr_ != nullptr; }}
 private:
  T* ptr_ = nullptr;
}};

namespace url {{
inline constexpr const char* kHttpScheme = "http";
inline constexpr const char* kHttpsScheme = "https";
}}  // namespace url

class GURL {{
 public:
  GURL() = default;
  explicit GURL(std::string s) : spec_(std::move(s)) {{}}
  bool is_valid() const {{
    if (spec_.find(' ') != std::string::npos) return false;
    for (const char* p : {{"https://", "http://", "chrome://", "file://"}}) {{
      std::string pref(p);
      if (spec_.rfind(pref, 0) == 0) {{
        std::string rest = spec_.substr(pref.size());
        if (rest.empty() || rest[0] == '/' || rest[0] == '?' || rest[0] == '#' || rest[0] == ':') {{
          return std::string(p) == "file://" && !rest.empty();
        }}
        return true;
      }}
    }}
    return false;
  }}
  bool SchemeIs(const char* scheme) const {{
    std::string p = std::string(scheme) + "://";
    return spec_.rfind(p, 0) == 0;
  }}
  const std::string& spec() const {{ return spec_; }}
 private:
  std::string spec_;
}};

struct SessionID {{
  int32_t id = 0;
  bool is_valid() const {{ return id > 0; }}
  bool operator==(const SessionID&) const = default;
}};

namespace base {{
struct DictValue;
struct Value {{
  enum class Kind {{ kBool, kStr, kInt, kDict }} kind = Kind::kBool;
  bool b = false;
  int i = 0;
  std::string s;
  std::shared_ptr<DictValue> d;
  Value() = default;
  explicit Value(bool v) : kind(Kind::kBool), b(v) {{}}
  explicit Value(int v) : kind(Kind::kInt), i(v) {{}}
  explicit Value(const char* v) : kind(Kind::kStr), s(v) {{}}
  explicit Value(std::string v) : kind(Kind::kStr), s(std::move(v)) {{}}
  explicit Value(DictValue v);
}};

struct DictValue {{
  std::map<std::string, Value> kv;
  void Set(const std::string& k, bool v) {{ kv[k] = Value(v); }}
  void Set(const std::string& k, int v) {{ kv[k] = Value(v); }}
  void Set(const std::string& k, const char* v) {{ kv[k] = Value(v); }}
  void Set(const std::string& k, const std::string& v) {{ kv[k] = Value(v); }}
  void Set(const std::string& k, DictValue v) {{ kv[k] = Value(std::move(v)); }}
  const std::string* FindString(const std::string& k) const {{
    auto it = kv.find(k);
    if (it == kv.end() || it->second.kind != Value::Kind::kStr) return nullptr;
    return &it->second.s;
  }}
  bool FindBool(const std::string& k) const {{
    auto it = kv.find(k);
    return it != kv.end() && it->second.kind == Value::Kind::kBool && it->second.b;
  }}
}};

inline Value::Value(DictValue v)
    : kind(Kind::kDict), d(std::make_shared<DictValue>(std::move(v))) {{}}

inline std::string EscapeJson(const std::string& in) {{
  std::string out = "\\"";
  for (char c : in) {{
    if (c == '\\"' || c == '\\\\') {{ out.push_back('\\\\'); out.push_back(c); }}
    else {{ out.push_back(c); }}
  }}
  out.push_back('\\"');
  return out;
}}

inline std::string ToJson(const DictValue& d) {{
  std::string out = "{{";
  bool first = true;
  for (const auto& [k, v] : d.kv) {{
    if (!first) out.push_back(',');
    first = false;
    out += EscapeJson(k) + ":";
    if (v.kind == Value::Kind::kBool) out += (v.b ? "true" : "false");
    else if (v.kind == Value::Kind::kInt) out += std::to_string(v.i);
    else if (v.kind == Value::Kind::kStr) out += EscapeJson(v.s);
    else if (v.kind == Value::Kind::kDict && v.d) out += ToJson(*v.d);
  }}
  out.push_back('}}');
  return out;
}}

inline std::string UTF16ToUTF8(const std::u16string& s) {{
  std::string out;
  for (char16_t c : s) out.push_back(static_cast<char>(c));
  return out;
}}

template <typename T>
class WeakPtr {{
 public:
  WeakPtr() = default;
  WeakPtr(std::shared_ptr<T*> box) : box_(std::move(box)) {{}}
  T* get() const {{ return box_ ? *box_ : nullptr; }}
  T* operator->() const {{ return get(); }}
  explicit operator bool() const {{ return get() != nullptr; }}
 private:
  std::shared_ptr<T*> box_;
}};

template <typename T>
class WeakPtrFactory {{
 public:
  explicit WeakPtrFactory(T* owner) : box_(std::make_shared<T*>(owner)) {{}}
  ~WeakPtrFactory() {{ *box_ = nullptr; }}
  WeakPtr<T> GetWeakPtr() {{ return WeakPtr<T>(box_); }}
 private:
  std::shared_ptr<T*> box_;
}};

template <typename F, typename... Args>
std::function<void()> BindOnce(F&& f, Args&&... args) {{
  return [fn = std::forward<F>(f), ... a = std::forward<Args>(args)]() mutable {{
    if constexpr (std::is_member_function_pointer_v<std::decay_t<F>>) {{
      auto check_and_call = [&](auto& obj, auto&... rest) {{
        if (obj) (obj.operator->()->*fn)(rest...);
      }};
      check_and_call(a...);
    }} else {{
      fn(a...);
    }}
  }};
}}

struct SequencedTaskRunner {{
  std::deque<std::function<void()>> queue;
  static SequencedTaskRunner* GetCurrentDefault() {{
    static SequencedTaskRunner r;
    return &r;
  }}
  void PostTask(int, std::function<void()> cb) {{ queue.push_back(std::move(cb)); }}
  void PostDelayedTask(int, std::function<void()> cb, int) {{ queue.push_back(std::move(cb)); }}
  void RunAll() {{
    while (!queue.empty()) {{
      auto cb = std::move(queue.front());
      queue.pop_front();
      cb();
    }}
  }}
}};

template <typename Source, typename Observer>
class ScopedMultiSourceObservation {{
 public:
  explicit ScopedMultiSourceObservation(Observer*) {{}}
  void AddObservation(Source* s) {{ sources_.insert(s); }}
  void RemoveObservation(Source* s) {{
    if (!sources_.erase(s)) {{
      std::fprintf(stderr, "CHECK FAIL: RemoveObservation on unobserved source\\n");
      std::exit(1);
    }}
  }}
  bool IsObservingSource(Source* s) const {{ return sources_.count(s) > 0; }}
  void RemoveAllObservations() {{ sources_.clear(); }}
  size_t count() const {{ return sources_.size(); }}
 private:
  std::set<Source*> sources_;
}};
}}  // namespace base

namespace ui {{
enum PageTransition {{ PAGE_TRANSITION_LINK = 0 }};
}}  // namespace ui

namespace AddTabTypes {{
inline constexpr int ADD_ACTIVE = 1;
inline constexpr int ADD_FORCE_INDEX = 2;
}}  // namespace AddTabTypes

enum TabCloseTypes : uint32_t {{
  CLOSE_NONE = 0,
  CLOSE_USER_GESTURE = 1 << 0,
  CLOSE_CREATE_HISTORICAL_TAB = 1 << 1,
}};

namespace split_tabs {{
struct SplitTabId {{ int id = 1; }};
struct SplitTabVisualData {{}};
enum class SplitTabCreatedSource {{ kLinkContextMenu }};
}}  // namespace split_tabs

class Profile {{
 public:
  std::string name;
  explicit Profile(std::string n) : name(std::move(n)) {{}}
}};

namespace content {{
class WebContentsDelegate {{
 public:
  virtual ~WebContentsDelegate() = default;
}};

struct NavigationController {{
  struct LoadURLParams {{
    GURL url;
    ui::PageTransition transition_type = ui::PAGE_TRANSITION_LINK;
    explicit LoadURLParams(const GURL& u) : url(u) {{}}
  }};
  GURL* visible_url = nullptr;
  void LoadURLWithParams(const LoadURLParams& p) {{
    if (visible_url) *visible_url = p.url;
  }}
}};

class WebContents {{
 public:
  struct CreateParams {{
    Profile* profile;
    explicit CreateParams(Profile* p) : profile(p) {{}}
  }};
  static inline int live_count = 0;
  static std::unique_ptr<WebContents> Create(const CreateParams& p) {{
    auto wc = std::make_unique<WebContents>();
    wc->profile_ = p.profile;
    wc->controller_.visible_url = &wc->url_;
    ++live_count;
    return wc;
  }}
  ~WebContents() {{ --live_count; }}
  Profile* GetBrowserContext() const {{ return profile_; }}
  void SetDelegate(WebContentsDelegate* d) {{ delegate_ = d; }}
  NavigationController& GetController() {{ return controller_; }}
  const GURL& GetVisibleURL() const {{ return url_; }}
  std::u16string GetTitle() const {{ return title_; }}
  bool IsLoading() const {{ return loading_; }}
  bool NeedToFireBeforeUnload() const {{ return beforeunload_; }}
  void Focus() {{ focused_ = true; }}
  base::WeakPtr<WebContents> GetWeakPtr() {{ return weak_factory_.GetWeakPtr(); }}

  Profile* profile_ = nullptr;
  WebContentsDelegate* delegate_ = nullptr;
  NavigationController controller_;
  GURL url_;
  std::u16string title_ = u"Peek Page";
  bool loading_ = false;
  bool beforeunload_ = false;
  bool focused_ = false;
  base::WeakPtrFactory<WebContents> weak_factory_{{this}};
}};
}}  // namespace content

namespace views {{
struct Widget {{
  struct PaintAsActiveLock {{}};
  bool visible = true;
  bool active = false;
  bool IsVisible() const {{ return visible; }}
  bool IsActive() const {{ return active; }}
  void Hide() {{ visible = false; active = false; }}
  void Show() {{ visible = true; }}
  void StackAtTop() {{}}
  void Activate() {{ active = true; }}
}};
struct WebView {{
  content::WebContents* wc = nullptr;
  void SetWebContents(content::WebContents* c) {{ wc = c; }}
}};
struct WidgetObserver {{ virtual ~WidgetObserver() = default; }};
}}  // namespace views

class TabStripModel {{
 public:
  static constexpr int kNoTab = -1;
  int active = 0;
  bool active_in_split = false;
  int add_calls = 0;
  int insert_calls = 0;
  int split_calls = 0;
  int last_add_types = 0;
  std::vector<std::pair<content::WebContents*, uint32_t>> closed_contents;
  std::vector<std::unique_ptr<content::WebContents>> owned_tabs;
  int active_index() const {{ return active; }}
  bool empty() const {{ return owned_tabs.empty(); }}
  int GetIndexOfWebContents(const content::WebContents* wc) const {{
    for (size_t i = 0; i < owned_tabs.size(); ++i) {{
      if (owned_tabs[i].get() == wc) return static_cast<int>(i);
    }}
    return kNoTab;
  }}
  void CloseWebContentsAt(int index, uint32_t close_types) {{
    if (index < 0 || static_cast<size_t>(index) >= owned_tabs.size()) {{
      std::fprintf(stderr, "CHECK FAIL: CloseWebContentsAt OOB\\n");
      std::exit(1);
    }}
    closed_contents.push_back({{owned_tabs[index].get(), close_types}});
  }}
  std::optional<split_tabs::SplitTabId> GetSplitForTab(int idx) const {{
    if (idx == active && active_in_split) return split_tabs::SplitTabId{{1}};
    return std::nullopt;
  }}
  void AddWebContents(std::unique_ptr<content::WebContents> wc, int, ui::PageTransition, int add_types) {{
    ++add_calls;
    last_add_types = add_types;
    owned_tabs.push_back(std::move(wc));
    if (add_types & AddTabTypes::ADD_ACTIVE) {{
      active = static_cast<int>(owned_tabs.size()) - 1;
    }}
  }}
  int InsertWebContentsAt(int idx, std::unique_ptr<content::WebContents> wc, int) {{
    ++insert_calls;
    owned_tabs.push_back(std::move(wc));
    return idx;
  }}
  void AddToNewSplit(std::vector<int>, split_tabs::SplitTabVisualData, split_tabs::SplitTabCreatedSource) {{
    ++split_calls;
    active_in_split = true;
  }}
}};

class BrowserWindowInterface {{
 public:
  Profile* profile_ = nullptr;
  TabStripModel model_;
  bool has_model_ = true;
  bool delete_scheduled_ = false;
  SessionID session_id_{{1}};
  Profile* GetProfile() const {{ return profile_; }}
  TabStripModel* GetTabStripModel() {{ return has_model_ ? &model_ : nullptr; }}
  SessionID GetSessionID() const {{ return session_id_; }}
  bool IsDeleteScheduled() const {{ return delete_scheduled_; }}
}};

namespace BrowserCollection {{
enum class Order {{ kActivation }};
}}  // namespace BrowserCollection

class GlobalBrowserCollection {{
 public:
  std::vector<BrowserWindowInterface*> live_browsers;
  static GlobalBrowserCollection* GetInstance() {{
    static GlobalBrowserCollection inst;
    return &inst;
  }}
  template <typename Fn>
  void ForEach(Fn&& fn, BrowserCollection::Order) {{
    for (BrowserWindowInterface* b : live_browsers) {{
      if (!fn(b)) break;
    }}
  }}
}};

namespace zan {{
constexpr int kDeactivationSettleDelay = 120;

struct ZanWindowGroup {{
  BrowserWindowInterface* member = nullptr;
  views::Widget* member_widget = nullptr;
  BrowserWindowInterface* active_member() const {{ return member; }}
  views::Widget* GetActiveMemberWidget() const {{ return member_widget; }}
}};

struct ZanWindowGroupManager {{
  std::map<BrowserWindowInterface*, ZanWindowGroup*> groups;
  static ZanWindowGroupManager* GetInstance() {{
    static ZanWindowGroupManager mgr;
    return &mgr;
  }}
  ZanWindowGroup* GetGroupForHost(BrowserWindowInterface* h) {{
    auto it = groups.find(h);
    return it == groups.end() ? nullptr : it->second;
  }}
}};

struct ZanPeekRootView {{}};

class ZanPeekWidget : public content::WebContentsDelegate, public views::WidgetObserver {{
 public:
  enum class PromoteResult {{ kOk, kNotOpen, kNoActiveTab, kActiveTabAlreadySplit }};

  explicit ZanPeekWidget(BrowserWindowInterface* b, views::Widget* bw)
      : browser_(b), host_widget_(bw) {{}}

  static bool IsAllowedUrl(const GURL& url);
  BrowserWindowInterface* ResolveActiveBrowser() const;
  BrowserWindowInterface* GetTargetBrowser() const;
  views::Widget* GetBrowserWidget() const {{ return host_widget_; }}
  views::Widget* GetActiveMemberWidget() const;
  void OnActiveProfileChanged(BrowserWindowInterface* host, Profile* active_profile);
  bool Open(const GURL& url);
  std::unique_ptr<content::WebContents> TakeContents();
  bool Close();
  void DeletePending();
  bool PromoteToTab(bool activate = true);
  bool RequestClose();
  PromoteResult PromoteToSplit();
  bool IsOpen() const;
  bool IsActive() const;
  base::DictValue SerializeState();
  bool CanPromoteToSplit() const;
  void CloseIfFocusMovedToBrowser();
  void OnWidgetActivationChanged(views::Widget* widget, bool active);
  void OnWidgetDestroying(views::Widget* widget);
  void OnBrowserClosed(BrowserWindowInterface* browser);

  bool EnsureWidget() {{
    if (widget_) return true;
    views::Widget* bw = GetBrowserWidget();
    if (!bw || !contents_) return false;
    widget_ = std::make_unique<views::Widget>();
    widget_observations_.AddObservation(widget_.get());
    if (!widget_observations_.IsObservingSource(bw)) {{
      browser_widget_ = bw;
      widget_observations_.AddObservation(bw);
    }}
    if (target_browser_ && target_browser_ != browser_) {{
      if (views::Widget* mw = GetActiveMemberWidget();
          mw && mw != bw && !widget_observations_.IsObservingSource(mw)) {{
        target_widget_ = mw;
        widget_observations_.AddObservation(mw);
      }}
    }}
    return true;
  }}
  void ShowAndFocus() {{
    if (!widget_) return;
    widget_->Show();
    widget_->StackAtTop();
    widget_->Activate();
    if (contents_) contents_->Focus();
  }}
  void NotifyStateChanged() {{ ++state_notify_count; }}

  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  raw_ptr<BrowserWindowInterface> target_browser_ = nullptr;
  raw_ptr<views::Widget> host_widget_ = nullptr;
  raw_ptr<views::Widget> browser_widget_ = nullptr;
  raw_ptr<views::Widget> target_widget_ = nullptr;
  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanPeekRootView> root_view_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  std::unique_ptr<views::Widget::PaintAsActiveLock> paint_as_active_lock_;
  std::vector<std::unique_ptr<views::Widget>> pending_widgets_;
  std::vector<std::unique_ptr<content::WebContents>> pending_contents_;
  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver>
      widget_observations_{{this}};
  base::WeakPtrFactory<ZanPeekWidget> weak_factory_{{this}};
  int state_notify_count = 0;
}};

{extracted_methods}

struct SidebarRpcHarness {{
  ZanPeekWidget* peek_ = nullptr;
  bool last_ok = false;
  base::Value last_val;
  void Reply(int, uint64_t, bool ok, base::Value val) {{
    last_ok = ok;
    last_val = std::move(val);
  }}
  void Handle(const std::string& method, const base::DictValue& params) {{
    int reply_surface_id = 1;
    uint64_t req_id = 1;
{rpc_block}
    Reply(reply_surface_id, req_id, false, base::Value("unknown_method"));
  }}
}};

}}  // namespace zan

static int g_checks = 0;
static void check(bool cond, const char* msg) {{
  ++g_checks;
  if (!cond) {{
    std::fprintf(stderr, "PEEK PROBE FAIL: %s\\n", msg);
    std::exit(1);
  }}
}}

static void seed_tab(BrowserWindowInterface& b, const char* url) {{
  auto wc = content::WebContents::Create(content::WebContents::CreateParams(b.profile_));
  wc->url_ = GURL(url);
  b.model_.owned_tabs.push_back(std::move(wc));
  b.model_.active = static_cast<int>(b.model_.owned_tabs.size()) - 1;
}}

int main() {{
  Profile prof_host("Default"), prof_a("Profile 1"), prof_b("Profile 2");
  BrowserWindowInterface host_b, member_a, member_b;
  host_b.profile_ = &prof_host; host_b.session_id_ = {{10}};
  member_a.profile_ = &prof_a;  member_a.session_id_ = {{20}};
  member_b.profile_ = &prof_b;  member_b.session_id_ = {{30}};
  seed_tab(host_b, "https://host.example/");
  seed_tab(member_a, "https://a.example/");
  seed_tab(member_b, "https://b.example/");

  views::Widget host_w, member_a_w, member_b_w;
  zan::ZanWindowGroup group;
  group.member = &member_a;
  group.member_widget = &member_a_w;
  zan::ZanWindowGroupManager::GetInstance()->groups[&host_b] = &group;
  GlobalBrowserCollection::GetInstance()->live_browsers = {{&host_b, &member_a, &member_b}};

  zan::ZanPeekWidget peek(&host_b, &host_w);

  // 1. Scheme guard (aligned with GURL)
  check(zan::ZanPeekWidget::IsAllowedUrl(GURL("https://example.com/a")), "https allowed");
  check(zan::ZanPeekWidget::IsAllowedUrl(GURL("http://example.com/b")), "http allowed");
  check(!zan::ZanPeekWidget::IsAllowedUrl(GURL("chrome://settings")), "chrome:// rejected");
  check(!zan::ZanPeekWidget::IsAllowedUrl(GURL("file:///etc/passwd")), "file:// rejected");
  check(!zan::ZanPeekWidget::IsAllowedUrl(GURL("https://?q")), "https://?q rejected");
  check(!zan::ZanPeekWidget::IsAllowedUrl(GURL("https://#frag")), "https://#frag rejected");
  check(!zan::ZanPeekWidget::IsAllowedUrl(GURL("http://:80")), "http://:80 rejected");
  check(!zan::ZanPeekWidget::IsAllowedUrl(GURL("https://exa mple.test")), "space host rejected");

  // 2. Open on Member A pins target_browser_ and creates Profile 1 WebContents.
  check(peek.Open(GURL("https://a.example.com")), "Open on Member A succeeds");
  check(peek.IsOpen() && peek.IsActive(), "Peek open and active");
  check(peek.target_browser_.get() == &member_a, "target_browser_ pinned to Member A");
  check(peek.contents_->GetBrowserContext() == &prof_a, "WebContents created in Profile 1");
  check(peek.target_widget_.get() == &member_a_w, "Member A widget observed");

  // 3. Emit REAL compiled C++ snapshot JSONs for cross-language Pion wire test (P2-3)!
  {{
    base::DictValue snap_open;
    snap_open.Set("activeTabId", 1);
    snap_open.Set("activeUrl", "https://wire.example/doc");
    snap_open.Set("canPeekActiveUrl", zan::ZanPeekWidget::IsAllowedUrl(GURL("https://wire.example/doc")));
    snap_open.Set("splitActive", false);
    base::DictValue ov;
    ov.Set("open", true); ov.Set("seq", 1); ov.Set("intent", "command"); ov.Set("scope", "all");
    snap_open.Set("overlay", std::move(ov));
    snap_open.Set("peek", peek.SerializeState());
    std::printf("WIRE_JSON_OPEN=%s\\n", base::ToJson(snap_open).c_str());
  }}

  // 4. Clean Profile switch closes Peek.
  group.member = &member_b; group.member_widget = &member_b_w;
  peek.OnActiveProfileChanged(&host_b, &prof_b);
  check(!peek.IsOpen(), "Clean Peek closes on active Profile switch");
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
  check(peek.widget_observations_.count() == 0, "All widget observations cleared after Close");

  {{
    base::DictValue snap_closed;
    snap_closed.Set("activeTabId", 1);
    snap_closed.Set("activeUrl", "https://wire.example/doc");
    snap_closed.Set("canPeekActiveUrl", zan::ZanPeekWidget::IsAllowedUrl(GURL("https://wire.example/doc")));
    snap_closed.Set("splitActive", false);
    base::DictValue ov;
    ov.Set("open", true); ov.Set("seq", 2); ov.Set("intent", "command"); ov.Set("scope", "all");
    snap_closed.Set("overlay", std::move(ov));
    snap_closed.Set("peek", peek.SerializeState());
    std::printf("WIRE_JSON_CLOSED=%s\\n", base::ToJson(snap_closed).c_str());

    base::DictValue snap_bad;
    snap_bad.Set("activeTabId", 1);
    snap_bad.Set("activeUrl", "https://?q");
    snap_bad.Set("canPeekActiveUrl", zan::ZanPeekWidget::IsAllowedUrl(GURL("https://?q")));
    snap_bad.Set("splitActive", false);
    base::DictValue ov2;
    ov2.Set("open", true); ov2.Set("seq", 3); ov2.Set("intent", "command"); ov2.Set("scope", "all");
    snap_bad.Set("overlay", std::move(ov2));
    snap_bad.Set("peek", peek.SerializeState());
    std::printf("WIRE_JSON_DISALLOWED=%s\\n", base::ToJson(snap_bad).c_str());
  }}

  // 5. Astra R1 P1-1: RequestClose with beforeunload closes ONLY the promoted WebContents,
  //    even if user selects an unrelated regular tab before the posted task runs!
  group.member = &member_a; group.member_widget = &member_a_w;
  check(peek.Open(GURL("https://edit.example/form")), "Open dirty form on Member A");
  content::WebContents* promoted_ptr = peek.contents_.get();
  peek.contents_->beforeunload_ = true;
  member_a.model_.closed_contents.clear();
  check(peek.RequestClose(), "RequestClose promotes dirty Peek");
  // User switches to a brand-new unrelated tab BEFORE posted task fires:
  seed_tab(member_a, "https://unrelated.example/");
  check(member_a.model_.owned_tabs[member_a.model_.active].get() != promoted_ptr,
        "Unrelated tab is now active before posted close task fires");
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
  check(member_a.model_.closed_contents.size() == 1 &&
        member_a.model_.closed_contents[0].first == promoted_ptr &&
        member_a.model_.closed_contents[0].second ==
            (TabCloseTypes::CLOSE_USER_GESTURE | TabCloseTypes::CLOSE_CREATE_HISTORICAL_TAB),
        "Posted close targets exact promoted WebContents (never unrelated selected tab)");

  // Also confirm closed / delete-scheduled browser skips safely via SessionID lookup!
  check(peek.Open(GURL("https://closing-async.example/form")), "Open on Member A");
  peek.contents_->beforeunload_ = true;
  member_a.model_.closed_contents.clear();
  check(peek.RequestClose(), "RequestClose schedules close");
  member_a.delete_scheduled_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
  check(member_a.model_.closed_contents.empty(), "Delete-scheduled browser skips async close safely");
  member_a.delete_scheduled_ = false;

  // 6. Astra R1 P1-2: Hidden Peek (e.g. parent widget hidden) STILL reacts to Profile switch
  //    AND preserves dirty beforeunload page in owning Profile A (both on switch & direct reopen)!
  group.member = &member_a; group.member_widget = &member_a_w;
  check(peek.Open(GURL("https://private-a.example/form")), "Open hidden test on Member A");
  peek.contents_->beforeunload_ = true;
  peek.widget_->Hide();  // Parent hidden -> child hidden
  const size_t a_tabs_before = member_a.model_.owned_tabs.size();
  group.member = &member_b; group.member_widget = &member_b_w;
  peek.OnActiveProfileChanged(&host_b, &prof_b);
  check(!peek.contents_ && !peek.widget_, "Hidden Peek handled on Profile switch");
  check(member_a.model_.owned_tabs.size() == a_tabs_before + 1,
        "Hidden dirty Peek preserved as background tab in Profile A on switch");
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();

  // Direct cross-Profile Open() without prior OnActiveProfileChanged ALSO preserves dirty Profile A tab!
  group.member = &member_a; group.member_widget = &member_a_w;
  check(peek.Open(GURL("https://private-a2.example/form")), "Open second dirty Peek on Member A");
  peek.contents_->beforeunload_ = true;
  const size_t a_tabs_before_reopen = member_a.model_.owned_tabs.size();
  group.member = &member_b; group.member_widget = &member_b_w;
  check(peek.Open(GURL("https://public-b.example/")), "Direct reopen on Member B");
  check(member_a.model_.owned_tabs.size() == a_tabs_before_reopen + 1,
        "Direct cross-Profile Open preserves old Profile A dirty tab");
  check(peek.target_browser_.get() == &member_b && peek.contents_->GetBrowserContext() == &prof_b,
        "New Peek strictly owned by Profile B");
  peek.Close();
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();

  // 7. Astra R1 P1-3: Closing Member browser (empty model / IsDeleteScheduled) MUST NEVER
  //    receive a re-inserted dirty Peek tab when Group fires OnActiveProfileChanged first!
  group.member = &member_a; group.member_widget = &member_a_w;
  check(peek.Open(GURL("https://dying-member.example/form")), "Open dirty Peek on Member A");
  peek.contents_->beforeunload_ = true;
  member_a.model_.owned_tabs.clear();
  member_a.model_.active = -1;
  member_a.delete_scheduled_ = true;
  group.member = nullptr; group.member_widget = nullptr;
  peek.OnActiveProfileChanged(&host_b, &prof_host);
  peek.OnBrowserClosed(&member_a);
  check(member_a.model_.owned_tabs.empty(),
        "Dirty Peek NEVER re-inserted into closing/empty Member model");
  check(!peek.IsOpen(), "Peek closed cleanly when Member closes");
  member_a.delete_scheduled_ = false;
  seed_tab(member_a, "https://a-restored.example/");
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();

  // 8. Astra R1 P2-1: Late return from external app (>120ms after deactivation) to Host OR Member
  //    MUST dismiss Peek, while staying open when external app / Command Bar holds focus!
  group.member = &member_a; group.member_widget = &member_a_w;
  for (views::Widget* dest : {{&member_a_w, &host_w}}) {{
    check(peek.Open(GURL("https://focus-return.example/")), "Open for late-return focus test");
    peek.widget_->active = false;
    host_w.active = false;
    member_a_w.active = false;
    peek.OnWidgetActivationChanged(peek.widget_.get(), false);
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    check(peek.IsOpen(), "Stays open while focus is in external app / Command Bar");
    dest->active = true;
    peek.OnWidgetActivationChanged(dest, true);
    base::SequencedTaskRunner::GetCurrentDefault()->RunAll();
    check(!peek.IsOpen(), "Dismisses on late return to Host or Member widget");
    dest->active = false;
  }}

  // 9. Astra R1 P2-2: When Host IS target (no active Member), OnBrowserClosed(&host_b)
  //    MUST clear BOTH target_browser_ AND browser_!
  group.member = nullptr; group.member_widget = nullptr;
  check(peek.Open(GURL("https://host-target.example/")), "Open with Host as target");
  check(peek.target_browser_.get() == &host_b && peek.browser_.get() == &host_b, "Host is target");
  peek.OnBrowserClosed(&host_b);
  check(!peek.IsOpen() && peek.browser_.get() == nullptr && peek.target_browser_.get() == nullptr,
        "OnBrowserClosed clears BOTH browser_ and target_browser_ when Host is target");
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();

  // Restore host_b for RPC checks.
  peek.browser_ = &host_b;
  group.member = &member_b; group.member_widget = &member_b_w;

  // 10. Real extracted ZanInvarSidebar Peek RPC handler checks!
  zan::SidebarRpcHarness rpc;
  rpc.peek_ = &peek;
  base::DictValue bad_p; bad_p.Set("url", "chrome://settings");
  rpc.Handle("openPeek", bad_p);
  check(!rpc.last_ok && rpc.last_val.s == "peek_url_not_allowed", "RPC rejects chrome://");

  rpc.Handle("promotePeekToTab", {{}});
  check(!rpc.last_ok && rpc.last_val.s == "peek_not_open", "promotePeekToTab fails when closed");

  base::DictValue ok_p; ok_p.Set("url", "https://rpc.example.com");
  rpc.Handle("openPeek", ok_p);
  check(rpc.last_ok && rpc.last_val.b && peek.IsOpen(), "openPeek RPC opens Peek");

  member_b.model_.active_in_split = true;
  rpc.Handle("openPeekInSplit", {{}});
  check(!rpc.last_ok && rpc.last_val.s == "active_tab_already_split" && peek.IsOpen(),
        "openPeekInSplit returns active_tab_already_split and leaves Peek open");

  member_b.model_.active_in_split = false;
  rpc.Handle("openPeekInSplit", {{}});
  check(rpc.last_ok && rpc.last_val.b && !peek.IsOpen() && member_b.model_.split_calls == 1,
        "openPeekInSplit promotes into Split View and closes Peek");
  base::SequencedTaskRunner::GetCurrentDefault()->RunAll();

  host_b.model_.owned_tabs.clear();
  member_a.model_.owned_tabs.clear();
  member_b.model_.owned_tabs.clear();
  check(content::WebContents::live_count == 0, "Zero leaked WebContents at teardown");

  std::printf("PEEK_WIDGET_PROBE_PASS checks=%d\\n", g_checks);
  return 0;
}}
"""
    cc_path = tmp_path / "peek_widget_probe.cc"
    exe_path = tmp_path / (
        "peek_widget_probe.exe" if platform.system() == "Windows" else "peek_widget_probe"
    )
    cc_path.write_text(probe_cc, encoding="utf-8")
    out = compile_and_run(compiler, cc_path, exe_path)
    wires: dict[str, str] = {}
    for line in out.splitlines():
        if line.startswith("WIRE_JSON_"):
            k, v = line.split("=", 1)
            wires[k] = v
        else:
            print(line)
    assert "PEEK_WIDGET_PROBE_PASS" in out
    assert set(wires.keys()) == {"WIRE_JSON_OPEN", "WIRE_JSON_CLOSED", "WIRE_JSON_DISALLOWED"}
    return wires


def run_cross_language_pion_wire_test(wires: dict[str, str], tmp_path: pathlib.Path) -> None:
    """P2-3: Feed the EXACT raw JSON strings emitted by the compiled C++ producer
    directly into a compiled Pion test importing production `zan_shell`!"""
    # Always verify valid JSON schema regardless of Pion toolchain presence.
    j_open = json.loads(wires["WIRE_JSON_OPEN"])
    j_closed = json.loads(wires["WIRE_JSON_CLOSED"])
    j_bad = json.loads(wires["WIRE_JSON_DISALLOWED"])
    assert j_open["canPeekActiveUrl"] is True and j_open["peek"]["open"] is True
    assert j_closed["canPeekActiveUrl"] is True and j_closed["peek"]["open"] is False
    assert j_bad["canPeekActiveUrl"] is False and j_bad["peek"]["open"] is False

    pionc = os.environ.get("PIONC") or shutil.which("pionc")
    invar_dir = ROOT / "ui/deps/invar"
    if not pionc or not invar_dir.is_dir():
        print("PEEK_WIRE_SCHEMA_PASS (pionc/invar not present in standalone env)")
        return

    pkg_dir = tmp_path / "peek_wire_consumer"
    src_dir = pkg_dir / "src"
    src_dir.mkdir(parents=True)

    def toml_path(p: pathlib.Path) -> str:
        return p.resolve().as_posix()

    (pkg_dir / "pion.toml").write_text(
        f"""[package]
name = "peek_wire_consumer"
version = "0.1.0"
license = "MIT"

[dependencies]
zan_shell = {{ path = "{toml_path(ROOT / 'ui/packages/zan_shell')}" }}
ui = {{ path = "{toml_path(invar_dir / 'packages/ui')}" }}
view = {{ path = "{toml_path(invar_dir / 'packages/view')}" }}
lg = {{ path = "{toml_path(invar_dir / 'packages/lg')}" }}
""",
        encoding="utf-8",
    )

    def pion_str(s: str) -> str:
        return json.dumps(s)

    (src_dir / "wire_test.pion").write_text(
        f"""import "lg"
import "ui"
import "view"
import "zan_shell"

test "compiled C++ Peek snapshot producer -> raw JSON -> production Pion zan_shell consumer" {{
  let raw_closed = {pion_str(wires['WIRE_JSON_CLOSED'])}
  let raw_open = {pion_str(wires['WIRE_JSON_OPEN'])}
  let raw_bad = {pion_str(wires['WIRE_JSON_DISALLOWED'])}

  let calls : Array[String] = []
  let store = zan_shell::SidebarStore::new(777, fn(m, p) {{ calls.push(m + ":" + p) }}, fn(_, _, _, _) {{ () }})
  let snap_closed = zan_shell::parse_snapshot_json(raw_closed)
  debug_assert(snap_closed.can_peek_active_url && !snap_closed.peek.open, "C++ closed wire JSON decoded")
  store.apply_snapshot(snap_closed)

  let t = ui::Tester::tree(fn(root : view::View) -> Unit {{
    zan_shell::build_overlay_view(root, store)
  }}, w=900.0, h=700.0, theme=lg::ui_theme, corners_held=false)
  t.run_for(250.0)
  store.command_bar_field.focus()
  store.command_bar_field.set("Open Current Page in Peek")
  t.draw()
  calls.clear()
  t.key(ui::key_enter)
  debug_assert(
    calls.length() == 2 && calls[0] == "overlayClose:{{}}" &&
      calls[1] == "openPeek:{{\\"url\\":\\"https://wire.example/doc\\"}}",
    "C++ closed wire -> Pion Enter must emit overlayClose then openPeek, got " + calls.join(","),
  )

  let snap_open = zan_shell::parse_snapshot_json(raw_open)
  debug_assert(snap_open.peek.open && snap_open.peek.url == "https://a.example.com", "C++ open wire JSON decoded")
  store.apply_snapshot(snap_open)
  store.command_bar_field.focus()
  store.command_bar_field.set("Close Peek")
  t.draw()
  calls.clear()
  t.key(ui::key_enter)
  debug_assert(
    calls.length() == 2 && calls[0] == "overlayClose:{{}}" && calls[1] == "closePeek:{{}}",
    "C++ open wire -> Pion Enter Close Peek must emit overlayClose then closePeek, got " + calls.join(","),
  )

  let snap_bad = zan_shell::parse_snapshot_json(raw_bad)
  debug_assert(!snap_bad.can_peek_active_url, "C++ disallowed wire JSON sets can_peek_active_url=false")
  store.apply_snapshot(snap_bad)
  store.command_bar_field.focus()
  store.command_bar_field.set("Open Current Page in Peek")
  t.draw()
  calls.clear()
  t.key(ui::key_enter)
  for c in calls {{
    debug_assert(!c.starts_with("openPeek:"), "Disallowed C++ wire URL must NEVER invoke openPeek, got " + c)
  }}
  t.dispose()
}}
""",
        encoding="utf-8",
    )

    res = subprocess.run([pionc, "test", str(pkg_dir)], capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f"Cross-language Pion wire test failed ({res.returncode}):\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    print("PEEK_CROSS_LANG_WIRE_PASS")


def verify_structural_contracts() -> None:
    overlay = OVERLAY_CC.read_text(encoding="utf-8")
    shell = SHELL_CC.read_text(encoding="utf-8")
    peek = PEEK_CC.read_text(encoding="utf-8")
    sidebar = SIDEBAR_CC.read_text(encoding="utf-8")
    ov_pion = OVERLAY_PION.read_text(encoding="utf-8")

    assert "!(peek_ && peek_->IsOpen())" in overlay, (
        "ZanOverlayWidget::HideInternal must not steal member focus while Peek is open"
    )
    assert shell.index("invar_sidebar_.reset();") < shell.index("peek_.reset();"), (
        "ZanShellView::~ZanShellView must destroy invar_sidebar_ before peek_"
    )
    assert "widget_->StackAtTop();" in peek, "ZanPeekWidget::ShowAndFocus must stack above siblings"
    assert "CloseWebContentsAt(" in peek and "IDC_CLOSE_TAB" not in peek, (
        "RequestClose must close exact promoted WebContents instead of IDC_CLOSE_TAB"
    )
    assert 'snap.Set("canPeekActiveUrl", can_peek_active_url);' in sidebar, (
        "ZanInvarSidebar::BuildSnapshot must emit SSOT canPeekActiveUrl"
    )
    assert 'snap.Set("peek", peek_->SerializeState());' in sidebar, (
        "ZanInvarSidebar::BuildSnapshot must serialize peek state"
    )
    assert "ov_is_peek_allowed_url" not in ov_pion, (
        "Pion must not duplicate GURL eligibility logic; use host SSOT can_peek_active_url"
    )
    assert '("close_peek", "Close Peek", "")' in ov_pion, (
        "Command Bar Close Peek must not display misleading Esc shortcut hint"
    )
    print("PEEK_CONTRACTS_PASS")


def main() -> None:
    compiler = os.environ.get("CXX", "clang++")
    with tempfile.TemporaryDirectory(prefix="zan_peek_test_") as td:
        td_path = pathlib.Path(td)
        wires = run_peek_probes(compiler, td_path)
        run_cross_language_pion_wire_test(wires, td_path)
    verify_structural_contracts()
    print("PEEK_WIDGET_TEST_PASS")


if __name__ == "__main__":
    main()
