#!/usr/bin/env python3
"""Compiles zan_drag_card_widget.cc as it is over the Peek rail test's mock
Chromium headers and a fake Invar (Mock host), with ASan/UBSan: the card's
surface is attached on its first show, pushed only what changed, centred on
the pointer, detached when the drag ends, and never written or detached once
the id names another surface's view."""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run
from peek_rail_widget_test import MOCKS as RAIL_MOCKS
from chromium_test_stubs import STD_INCLUDES

MOCKS = dict(RAIL_MOCKS)
MOCKS["base/functional/bind.h"] = r'''#pragma once
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
namespace base {
template <typename Fn, typename T>
RepeatingClosure BindRepeating(Fn fn, WeakPtr<T> self) {
  return RepeatingClosure([fn, self]() { if (self) (self.get()->*fn)(); });
}
}  // namespace base
'''
MOCKS["base/memory/weak_ptr.h"] = r'''#pragma once
namespace base {
template <typename T>
class WeakPtr {
 public:
  WeakPtr() = default;
  explicit WeakPtr(T* p) : p_(p) {}
  explicit operator bool() const { return p_ != nullptr; }
  T* get() const { return p_; }
 private:
  T* p_ = nullptr;
};
template <typename T>
class WeakPtrFactory {
 public:
  explicit WeakPtrFactory(T* p) : p_(p) {}
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>(p_); }
 private:
  T* p_;
};
}  // namespace base
'''
MOCKS["base/functional/callback_forward.h"] = '#include "base/functional/callback.h"\n'
MOCKS["chrome/browser/ui/zan/zan_remote_gpu_win.h"] = r'''#pragma once
#include "base/callback_list.h"
#include "base/functional/callback_forward.h"
namespace views { class NativeViewHost; }
namespace zan {
class ZanInvarLoader;
inline void SyncRemoteLayer(ZanInvarLoader*, int, views::NativeViewHost*, int) {}
inline void WatchRemotePresentation(ZanInvarLoader*, int, base::RepeatingClosure) {}
inline bool RemoteLayerPresented(ZanInvarLoader*, int) { return false; }
inline base::CallbackListSubscription RegisterWinRemoteFallbackCallback(base::RepeatingClosure) { return {}; }
}
'''
MOCKS["ui/gfx/geometry/point.h"] = r'''#pragma once
namespace gfx {
struct Point {
  int x_ = 0, y_ = 0;
  int x() const { return x_; }
  int y() const { return y_; }
};
}  // namespace gfx
'''
MOCKS["base/values.h"] = RAIL_MOCKS["base/values.h"].replace(
    '  void Set(const std::string& k, int v) { Add(k, std::to_string(v)); }',
    '  void Set(const std::string& k, int v) { Add(k, std::to_string(v)); }\n'
    '  void Set(const std::string& k, double v) { nums[k] = v; Add(k, std::to_string(v)); }\n'
    '  void Set(const std::string& k, const char* v) { Add(k, "\\"" + std::string(v) + "\\""); }\n'
    '  std::optional<double> FindDouble(const std::string& k) const { auto it = nums.find(k); return it == nums.end() ? std::nullopt : std::optional<double>(it->second); }',
)
MOCKS["ui/gfx/native_ui_types.h"] = "#pragma once\nnamespace gfx { using NativeWindow = void*; }"
MOCKS["base/values.h"] = "#include <map>\n#include <optional>\n" + MOCKS["base/values.h"].replace(
    "  std::string body;", r'''  std::string body;
  std::map<std::string, double> nums;
  bool operator==(const DictValue&) const = default;
  DictValue Clone() const { return *this; }
  void Set(const std::string& k, const std::string& v) { Add(k, "\"" + v + "\""); }''')
MOCKS["ui/views/widget/widget.h"] = (
    RAIL_MOCKS["ui/views/widget/widget.h"]
    .replace("inline int g_popups_shown = 0, g_popups_closed = 0;",
             "inline int g_popups_shown = 0, g_popups_closed = 0, g_popups_inited = 0;")
    .replace("  void Init(InitParams) { g_last_popup = this; }",
             "  void Init(InitParams) { ++g_popups_inited; g_last_popup = this; }")
    .replace("    std::string name;\n", "    std::string name;\n    gfx::Rect bounds;\n")
    .replace("  void* GetNativeView()", "  void* GetNativeWindow() { return this; }\n  void* GetNativeView()")
    .replace("  void Hide() { shown = false; }", "  void Hide() { shown = false; }\n  bool IsVisible() const { return shown; }")
)
MOCKS["chrome/browser/ui/zan/zan_invar_sidebar.h"] = RAIL_MOCKS["chrome/browser/ui/zan/zan_invar_sidebar.h"]

loader = "chrome/browser/ui/zan/zan_invar_loader.h"
MOCKS[loader] = MOCKS[loader].replace(
    "  static ZanInvarLoader* ForSurface(std::string_view) { return Get(); }\n"
    "  static ZanInvarLoader* RemoteIfLoaded() { return nullptr; }", r"""
  static ZanInvarLoader* RemoteIfLoaded() {
#if BUILDFLAG(IS_MAC)
    static ZanInvarLoader remote;
    return &remote;
#else
    return nullptr;
#endif
  }
  static ZanInvarLoader* ForSurface(std::string_view name) {
#if BUILDFLAG(IS_MAC)
    return name == "drag_card" ? RemoteIfLoaded() : Get();
#else
    (void)name;
    return Get();
#endif
  }""").replace("bool HasCapability(uint32_t) const { return true; }",
                               "bool HasCapability(uint32_t) const { return this == Get(); }")
MOCKS[loader] = '#include <string_view>\n#include "build/build_config.h"\n' + MOCKS[loader].replace(
    "zan_invar_cancel_presented_fn cancel_presented() const;",
    "zan_invar_cancel_presented_fn cancel_presented() const;\n  int32_t (*present_now() const)(int32_t);",
)
widget = "ui/views/widget/widget.h"
MOCKS[widget] = MOCKS[widget].replace("  void Hide()", "  void LayoutRootViewIfNecessary() {}\n  void Hide()")

MAIN = STD_INCLUDES + r'''
#include "base/functional/callback.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_drag_card_widget.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "ui/views/widget/widget.h"

namespace zan {

#if BUILDFLAG(IS_MAC)
int binds = 0, unbinds = 0, watches = 0;
bool g_remote_presented = false;
base::RepeatingClosure g_remote_cb;
void SyncRemoteLayer(ZanInvarLoader* loader, int, views::NativeViewHost* host, int) {
  if (loader != ZanInvarLoader::RemoteIfLoaded()) std::abort();
  if (host) ++binds;
  else ++unbinds;
}
void WatchRemotePresentation(ZanInvarLoader* loader, int, base::RepeatingClosure cb) {
  if (loader != ZanInvarLoader::RemoteIfLoaded()) std::abort();
  ++watches;
  g_remote_cb = std::move(cb);
}
bool RemoteLayerPresented(ZanInvarLoader*, int) { return g_remote_presented; }
#endif
int32_t g_present_now_ret = 1;
int32_t PresentNow(int32_t) { return g_present_now_ret; }
struct Slot { uintptr_t view; std::string kind; };
std::map<int32_t, Slot> g_slots;
std::map<uintptr_t, bool> g_mounted;
std::vector<std::string> g_log;
int32_t g_next_id = 5;
uintptr_t g_next_view = 0x100;

int32_t Attach(const char* kind, uint32_t n, int32_t, const ZanInvarHostVtable*, void*) {
  const int32_t id = g_next_id++;
  g_slots[id] = {g_next_view += 0x10, std::string(kind, n)};
  g_log.push_back("attach " + g_slots[id].kind);
  return id;
}
void* NativeView(int32_t id) { auto it = g_slots.find(id); return it == g_slots.end() ? nullptr : (void*)it->second.view; }
void Push(int32_t id, const char* json, uint32_t n) { g_log.push_back("push " + g_slots[id].kind + " " + std::string(json, n)); }
void Detach(int32_t id) {
  g_log.push_back("detach " + (g_slots.count(id) ? g_slots[id].kind : std::string("none")));
  g_slots.erase(id);
}
int32_t g_last_attach_flags = 0;
int32_t AttachEx(const char* kind, uint32_t n, int32_t clear_bg, int32_t flags, const ZanInvarHostVtable* vt, void* ctx) {
  g_last_attach_flags = flags;
  return Attach(kind, n, clear_bg, vt, ctx);
}
zan_invar_attach_fn ZanInvarLoader::attach() const { return Attach; }
zan_invar_attach_ex_fn ZanInvarLoader::attach_ex() const { return AttachEx; }
zan_invar_native_view_fn ZanInvarLoader::native_view() const { return NativeView; }
zan_invar_push_snapshot_fn ZanInvarLoader::push_snapshot() const { return Push; }
zan_invar_detach_fn ZanInvarLoader::detach() const { return Detach; }
zan_invar_set_presented_callback_fn ZanInvarLoader::set_presented_callback() const { return nullptr; }
zan_invar_request_presented_fn ZanInvarLoader::request_presented() const { return nullptr; }
zan_invar_cancel_presented_fn ZanInvarLoader::cancel_presented() const { return nullptr; }
int32_t (*ZanInvarLoader::present_now() const)(int32_t) { return PresentNow; }

bool MountPeekRailViewPlatform(views::NativeViewHost* host, void* view) {
  if (!host) return false;
  g_mounted[(uintptr_t)view] = true;
  return true;
}
bool PeekRailViewMountedPlatform(views::NativeViewHost* host, void* view) {
  return host && view && g_mounted.count((uintptr_t)view) && g_mounted[(uintptr_t)view];
}
void UnmountPeekRailViewPlatform(views::NativeViewHost*, void* view) {
  g_log.push_back(view ? "unmount view" : "let go of host");
  if (view) g_mounted[(uintptr_t)view] = false;
}
// Windows hides Invar's child while its host is not drawn: a sync only counts once the popup shows.
void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost*, void*, int, int, bool) {
  g_log.push_back(views::g_last_popup && views::g_last_popup->shown ? "sync shown" : "sync hidden");
}

}  // namespace zan

static void Check(bool ok, const char* what) {
  if (!ok) { std::cerr << "DRAG_CARD_WIDGET_FAIL: " << what << "\n"; std::exit(1); }
}
static int Count(const std::string& s) {
  int n = 0;
  for (auto& l : zan::g_log) n += l == s;
  return n;
}
static base::DictValue Card(bool sideways) {
  base::DictValue d;
  d.Set("title", "Hacker News");
  d.Set("sideways", sideways);
  return d;
}

int main() {
  {
    views::Widget parent;
    zan::ZanDragCardWidget card(&parent);
    Check(card.Show({800, 400}, Card(false)), "first show attaches and draws");
    views::Widget* popup = views::g_last_popup;
    Check(Count("attach drag_card") == 1 && popup && popup->shown, "one drag_card surface, popup shown");
    Check(zan::g_last_attach_flags == (ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH),
          "drag_card attaches with Order #1 NON_ACTIVATING | CLICK_THROUGH flags");
    Check(popup->bounds.x == 800 - 123 && popup->bounds.y == 400 - 105 &&
              popup->bounds.w == 246 && popup->bounds.h == 211,
          "popup the largest card plus 18pt (3 sigma) room, centred on the pointer");
    Check(Count("sync shown") == 1 && Count("sync hidden") == 0,
          "Invar's view placed only once the popup is shown (never left hidden)");
    Check(Count("push drag_card {\"dragCardOnly\":true,\"dragCard\":{\"title\":\"Hacker News\",\"sideways\":false,\"thumbnailDataUrl\":\"\",\"thumbnailWidth\":0,\"thumbnailHeight\":0}}") == 1,
          "pushed as a dragCardOnly payload");
    const size_t pushes = zan::g_log.size();
    Check(card.Show({810, 402}, Card(false)), "moved");
    Check(zan::g_log.size() == pushes + 1 && zan::g_log.back() == "sync shown" &&
              popup->bounds.x == 810 - 123,
          "the same card is not pushed again; the popup follows and its view with it");
    Check(card.Show({1500, 400}, Card(true)), "out past the window");
    Check(zan::g_log.back().find("\"sideways\":true") != std::string::npos, "sideways pushed");
    Check(card.GetNativeWindow() == popup, "exclude only visible popup from hits");
    const zan::DragThumbnail jpeg{"data:image/jpeg;base64,AAAA", 399, 213};
    Check(card.Show({1500, 400}, Card(true), jpeg) &&
              zan::g_log.back().find(jpeg.data_url) != std::string::npos &&
              zan::g_log.back().find("\"thumbnailWidth\":399,\"thumbnailHeight\":213") != std::string::npos,
          "stationary cursor receives thumbnail");
    const auto n = zan::g_log.size();
    Check(card.Show({1500, 400}, Card(true), jpeg) && n == zan::g_log.size(),
          "unchanged thumbnail is not pushed again");
    Check(card.Show({1500, 400}, Card(true), {jpeg.data_url, 220, 101}) &&
              zan::g_log.back().find("\"thumbnailWidth\":220,\"thumbnailHeight\":101") != std::string::npos,
          "dimensions participate in snapshot deduplication");
    Check(card.Show({1500, 400}, Card(true)) &&
              zan::g_log.back().find("\"thumbnailWidth\":0,\"thumbnailHeight\":0") != std::string::npos,
          "title fallback clears real dimensions");
    card.End();
#if BUILDFLAG(IS_MAC)
    Check(zan::binds == 1 && zan::unbinds == 1, "motion retains the binding until End");
#endif
    Check(!card.GetNativeWindow(), "hidden popup no longer excluded");
    Check(!popup->shown && Count("unmount view") == 1 && Count("detach drag_card") == 1,
          "the drag ends: hidden, unmounted, its id given back");
    Check(card.Show({500, 300}, Card(false)) && Count("attach drag_card") == 2,
          "the next drag attaches again");
    base::DictValue row_card = Card(false);
    row_card.Set("rowW", 244.0);
    row_card.Set("rowH", 36.0);
    row_card.Set("grabX", 40.0);
    row_card.Set("grabY", 18.0);
    Check(card.Show({250, 200}, row_card), "row handover card shown");
    Check((popup->bounds.w % 2) == 0 && (popup->bounds.h % 2) == 0 &&
              popup->bounds.x + popup->bounds.w / 2 == 250 &&
              popup->bounds.y + popup->bounds.h / 2 == 200 &&
              popup->bounds.w == 444 && popup->bounds.h == 212,
          "row handover popup has even dimensions centred on cursor with 18pt room");
    card.End();
    Check(!card.IsPresented(), "End resets IsPresented");
    // Prewarm attaches surface while keeping popup hidden and !IsPresented.
    const int attaches_before_prewarm = Count("attach drag_card");
    Check(card.Prewarm() && Count("attach drag_card") == attaches_before_prewarm + 1 &&
              !popup->shown && !card.IsPresented(),
          "Prewarm attaches drag_card surface while keeping popup hidden");
#if BUILDFLAG(IS_MAC)
    zan::g_remote_presented = false;
    Check(card.Show({250, 200}, row_card) && !card.IsPresented(),
          "macOS remote card is NOT presented before Viz confirmation");
    zan::g_remote_presented = true;
    if (zan::g_remote_cb) zan::g_remote_cb.Run();
    Check(card.IsPresented(), "macOS remote card becomes presented after Viz confirmation");
#else
    zan::g_present_now_ret = 0;
    Check(card.Show({250, 200}, row_card) && !card.IsPresented(),
          "Windows card is NOT presented if present_now fails");
    zan::g_present_now_ret = 1;
    Check(card.Show({252, 200}, row_card) && card.IsPresented(),
          "Windows card becomes presented once present_now succeeds");
#endif
  }
  Check(Count("detach drag_card") == 3, "destroyed mid-drag: detached");
  {
    // Its own popup's native window goes mid-drag: detached, and the dying widget never hidden.
    views::Widget parent;
    zan::ZanDragCardWidget card(&parent);
    Check(card.Show({1, 1}, Card(false)), "shown");
    views::Widget* popup = views::g_last_popup;
    const int detached = Count("detach drag_card");
    const int inited = views::g_popups_inited;
    popup->Destroying();
    Check(Count("detach drag_card") == detached + 1 && popup->shown,
          "popup destroyed: detached, no Hide() on it");
    Check(card.Show({1, 1}, Card(false)) &&
              views::g_popups_inited == inited + 1 &&
              views::g_last_popup && !views::g_last_popup->gone,
          "the next show makes a new popup");
  }
  {
    // Invar gave the id to another surface (its view changed): nothing of the card's written to it.
    views::Widget parent;
    zan::ZanDragCardWidget card(&parent);
    Check(card.Show({1, 1}, Card(false)), "shown");
    const int32_t id = zan::g_next_id - 1;
    zan::g_slots[id] = {0x9999, "sidebar"};
    const size_t log_before = zan::g_log.size();
    Check(!card.Show({2, 2}, Card(true)), "a lost surface is not drawn on");
    for (size_t i = log_before; i < zan::g_log.size(); ++i) {
      Check(zan::g_log[i].rfind("push", 0) != 0 && zan::g_log[i] != "detach sidebar",
            "nothing pushed to, nor detached from, the other surface");
    }
    Check(Count("let go of host") == 1, "only the card's own host let go of");
  }
  {
    // The browser window goes first: the card ends with it.
    auto parent = std::make_unique<views::Widget>();
    zan::ZanDragCardWidget card(parent.get());
    Check(card.Show({1, 1}, Card(false)), "shown");
    const int detached = Count("detach drag_card");
    parent.reset();
    Check(Count("detach drag_card") == detached + 1, "parent destroyed: detached");
    Check(!card.Show({1, 1}, Card(false)), "no parent: no card");
  }
  std::printf("DRAG_CARD_WIDGET_TEST_OK\n");
  return 0;
}
'''


def _run_variant(win: bool) -> str:
    mocks = dict(MOCKS)
    mocks["build/build_config.h"] = (
        "#pragma once\n#define BUILDFLAG(x) BUILDFLAG_##x\n"
        f"#define BUILDFLAG_IS_WIN {int(win)}\n#define BUILDFLAG_IS_MAC {int(not win)}\n"
    )
    return compile_and_run(
        MAIN,
        "drag_card_widget_test",
        unsafe_buffer_usage=True,
        extra_sources=[ZAN_DIR / "zan_drag_card_widget.cc"],
        mock_headers=mocks,
        capture_output=True,
    )


def main() -> int:
    from concurrent.futures import ThreadPoolExecutor

    with ThreadPoolExecutor(max_workers=2) as pool:
        futs = [pool.submit(_run_variant, win) for win in (False, True)]
        for fut in futs:
            sys.stdout.write(fut.result())
    return 0


if __name__ == "__main__":
    sys.exit(main())
