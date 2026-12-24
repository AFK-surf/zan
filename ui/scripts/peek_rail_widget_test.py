#!/usr/bin/env python3
"""Compiles zan_peek_rail_widget.cc as it is (and the real lease header) over
mock Chromium headers and a fake Invar (Mock host), with ASan/UBSan, and runs
the rail's lease, receipt and ownership cases: what is detached, unmounted,
pushed or told, and in what order."""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice

MOCKS = {
    "chrome/browser/ui/zan/zan_vsync_pump.h": r"""#pragma once
#include <cstdint>
namespace views { class Widget; }
namespace zan {
struct ZanWinVsyncPump {
  int kicks = 0;
  uint64_t key = 0;
  static ZanWinVsyncPump* Get() { static ZanWinVsyncPump pump; return &pump; }
  void RegisterSurface(uint64_t k, views::Widget*) { key = k; }
  void UnregisterSurface(uint64_t k) { if (key == k) key = 0; }
  void Kick(uint64_t k) { if (key && k == key) ++kicks; }
};
}
""",
    "build/build_config.h": "#pragma once\n#define BUILDFLAG(x) BUILDFLAG_##x\n#define BUILDFLAG_IS_WIN 1\n",
    "base/location.h": "#pragma once\n#define FROM_HERE 0\n",
    "base/callback_list.h": "#pragma once\nnamespace base { struct CallbackListSubscription {}; }\n",
    "base/memory/raw_ptr.h": "#pragma once\ntemplate <class T> using raw_ptr = T*;\n",
    "base/functional/callback.h": r'''#pragma once
#include <functional>
#include <utility>
namespace base {
struct RepeatingClosure {
  std::function<void()> f;
  explicit operator bool() const { return !!f; }
  void Run() const { f(); }
  void Reset() { f = nullptr; }
};
struct OnceClosure {  // moved from: null, as base's
  std::function<void()> f;
  OnceClosure() = default;
  explicit OnceClosure(std::function<void()> g) : f(std::move(g)) {}
  OnceClosure(OnceClosure&& o) noexcept : f(std::exchange(o.f, nullptr)) {}
  OnceClosure& operator=(OnceClosure&& o) noexcept { f = std::exchange(o.f, nullptr); return *this; }
  explicit operator bool() const { return static_cast<bool>(f); }
  void Run() && { auto g = std::exchange(f, nullptr); g(); }
  void Reset() { f = nullptr; }
};
}  // namespace base
''',
    "base/memory/weak_ptr.h": r'''#pragma once
#include <memory>
namespace base {
template <class T> struct WeakPtr {
  std::shared_ptr<bool> alive;
  T* ptr = nullptr;
  explicit operator bool() const { return alive && *alive; }
  T* get() const { return *this ? ptr : nullptr; }
  T* operator->() const { return get(); }
};
template <class T> struct WeakPtrFactory {
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  T* t;
  explicit WeakPtrFactory(T* p) : t(p) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() { return {alive, t}; }
};
}  // namespace base
''',
    "base/functional/bind.h": r'''#pragma once
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
namespace base {
template <class C, class... A, class... B>
OnceClosure BindOnce(void (C::*m)(A...), WeakPtr<C> w, B... b) {
  return OnceClosure([m, w, b...] { if (C* c = w.get()) (c->*m)(b...); });
}
template <class C, class... A, class... B>
RepeatingClosure BindRepeating(void (C::*m)(A...), WeakPtr<C> w, B... b) {
  return RepeatingClosure{[m, w, b...] { if (C* c = w.get()) (c->*m)(b...); }};
}
}  // namespace base
''',
    "base/no_destructor.h": r'''#pragma once
namespace base {
template <class T> struct NoDestructor {
  T* t = new T();  // leaked by design
  T& operator*() { return *t; }
};
}  // namespace base
''',
    "base/containers/flat_map.h": r'''#pragma once
#include <map>
namespace base { template <class K, class V> using flat_map = std::map<K, V>; }
''',
    "base/task/sequenced_task_runner.h": r'''#pragma once
#include <vector>
#include "base/functional/callback.h"
namespace base {
inline std::vector<OnceClosure> g_posted;
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() { static SequencedTaskRunner r; return &r; }
  void PostTask(int, OnceClosure c) { g_posted.push_back(std::move(c)); }
};
inline void RunPosted() {
  while (!g_posted.empty()) {
    auto tasks = std::move(g_posted);
    g_posted.clear();
    for (auto& t : tasks) std::move(t).Run();
  }
}
}  // namespace base
''',
    "base/values.h": r'''#pragma once
#include <optional>
#include <string>
namespace base {
struct DictValue {  // its JSON, as written
  std::string body;
  void Add(const std::string& k, const std::string& v) { body += (body.empty() ? "" : ",") + ("\"" + k + "\":" + v); }
  void Set(const std::string& k, int v) { Add(k, std::to_string(v)); }
  void Set(const std::string& k, bool v) { Add(k, v ? "true" : "false"); }
  void Set(const std::string& k, DictValue v) { Add(k, "{" + v.body + "}"); }
  std::optional<int> FindInt(const std::string& k) const {
    const auto at = body.find("\"" + k + "\":");
    if (at == std::string::npos) return std::nullopt;
    return std::stoi(body.substr(at + k.size() + 3));
  }
};
}  // namespace base
''',
    "base/json/json_writer.h": r'''#pragma once
#include "base/values.h"
namespace base {
inline std::optional<std::string> WriteJson(const DictValue& d) { return "{" + d.body + "}"; }
}  // namespace base
''',
    "base/json/json_reader.h": r'''#pragma once
#include <string_view>
#include "base/values.h"
namespace base {
inline constexpr int JSON_PARSE_RFC = 0;
struct JSONReader {
  static std::optional<DictValue> ReadDict(std::string_view s, int /*options*/) {
    if (s.size() < 2 || s.front() != '{' || s.back() != '}') return std::nullopt;
    return DictValue{std::string(s.substr(1, s.size() - 2))};
  }
};
}  // namespace base
''',
    "ui/gfx/geometry/rect.h": r'''#pragma once
namespace gfx {
struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
  bool operator==(const Rect&) const = default;
};
}  // namespace gfx
''',
    "ui/views/widget/widget_observer.h": r'''#pragma once
namespace views {
class Widget;
struct WidgetObserver {
  virtual ~WidgetObserver() = default;
  virtual void OnWidgetDestroying(Widget*) {}
};
}  // namespace views
''',
    "ui/views/controls/native/native_view_host.h": r'''#pragma once
namespace views { class View { public: virtual ~View() = default; }; class NativeViewHost : public View {}; }
''',
    "ui/views/widget/widget.h": r'''#pragma once
#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/widget/widget_observer.h"
namespace views {
inline int g_popups_shown = 0, g_popups_closed = 0;
class Widget;
inline Widget* g_last_popup = nullptr;
class Widget {
 public:
  struct InitParams {
    enum Ownership { CLIENT_OWNS_WIDGET };
    enum Type { TYPE_POPUP };
    enum class WindowOpacity { kTranslucent };
    enum class Activatable { kNo };
    enum class ShadowType { kNone };
    InitParams(Ownership, Type) {}
    void* parent = nullptr;
    WindowOpacity opacity{};
    Activatable activatable{};
    bool dont_show_in_taskbar = false;
    bool accept_events = true;
    ShadowType shadow_type{};
    std::string name;
  };
  ~Widget() { Destroying(); }
  void Init(InitParams) { g_last_popup = this; }
  void SetVisibilityChangedAnimationsEnabled(bool) {}
  void AddObserver(WidgetObserver* o) { obs.push_back(o); }
  void RemoveObserver(WidgetObserver* o) { obs.erase(std::remove(obs.begin(), obs.end(), o), obs.end()); }
  template <class T> T* SetContentsView(std::unique_ptr<T> v) { contents.reset(v.release()); return static_cast<T*>(contents.get()); }
  void ShowInactive() { ++g_popups_shown; shown = true; }
  void Hide() { shown = false; }
  bool IsClosed() const { return closed; }
  void CloseNow() { closed = true; ++g_popups_closed; Destroying(); }
  gfx::Rect GetWindowBoundsInScreen() const { return bounds; }
  void SetBounds(const gfx::Rect& b) { bounds = b; }
  void SetOpacity(float o) { opacity = o; }
  void* GetNativeView() { return this; }
  void Destroying() {
    if (gone) return;
    gone = true;
    for (WidgetObserver* o : std::vector<WidgetObserver*>(obs)) o->OnWidgetDestroying(this);
  }
  std::vector<WidgetObserver*> obs;
  std::unique_ptr<View> contents;
  gfx::Rect bounds;
  float opacity = 1;
  bool shown = false, closed = false, gone = false;
};
}  // namespace views
''',
    "chrome/browser/ui/zan/zan_switches.h": "#pragma once\nnamespace zan { inline bool IsInvarUiEnabled() { return true; } }\n",
    "chrome/browser/ui/zan/zan_remote_gpu_win.h": r'''#pragma once
#include "base/callback_list.h"
#include "base/functional/callback.h"
namespace views { class NativeViewHost; }
namespace zan {
class ZanInvarLoader;
inline void SyncRemoteLayer(ZanInvarLoader*, int, views::NativeViewHost*, int) {}
inline void WatchRemotePresentation(ZanInvarLoader*, int, base::RepeatingClosure) {}
inline bool RemoteLayerPresented(ZanInvarLoader*, int) { return false; }
inline base::CallbackListSubscription RegisterWinRemoteFallbackCallback(base::RepeatingClosure) { return {}; }
}
''',
    "chrome/browser/ui/zan/zan_overlay_widget.h": r'''#pragma once
namespace zan {
class ZanInvarLoader;
struct ZanOverlayWidget {
  static bool ReclaimOneHiddenOverlay() { return false; }
  static inline ZanInvarLoader* hidden = nullptr;
  static bool ReclaimHiddenFor(ZanInvarLoader* loader) {
    if (hidden != loader) return false;
    hidden = nullptr;
    return true;
  }
};
}
''',
    "chrome/browser/ui/zan/zan_invar_sidebar.h": r'''#pragma once
namespace views { class NativeViewHost; }
namespace zan {
bool MountPeekRailViewPlatform(views::NativeViewHost* host, void* view);
bool PeekRailViewMountedPlatform(views::NativeViewHost* host, void* view);
void UnmountPeekRailViewPlatform(views::NativeViewHost* host, void* view);
void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host, void* view, int = 0, int = 0, bool = false);
}  // namespace zan
''',
    "chrome/browser/ui/zan/zan_invar_loader.h": r'''#pragma once
#include <string_view>
#include "chrome/browser/ui/zan/zan_invar_abi.h"
namespace zan {
struct FakeInvar;
class ZanInvarLoader {
 public:
  static ZanInvarLoader* Get() { static ZanInvarLoader l; return &l; }
  static ZanInvarLoader* ForSurface(std::string_view) { return Get(); }
  static ZanInvarLoader* RemoteIfLoaded() { return nullptr; }
  bool EnsureLoaded() { return true; }
  bool is_loaded() const { return true; }
  bool HasCapability(uint32_t) const { return true; }
  bool HasPresentedReceipts() const { return receipts; }
  zan_invar_attach_fn attach() const;
  zan_invar_attach_ex_fn attach_ex() const;
  zan_invar_native_view_fn native_view() const;
  zan_invar_push_snapshot_fn push_snapshot() const;
  zan_invar_detach_fn detach() const;
  zan_invar_set_presented_callback_fn set_presented_callback() const;
  zan_invar_request_presented_fn request_presented() const;
  zan_invar_cancel_presented_fn cancel_presented() const;
  bool receipts = true;
};
}  // namespace zan
''',
}

MAIN = r'''
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "build/build_config.h"
#if !BUILDFLAG(IS_WIN) || BUILDFLAG(IS_MAC)
#error Expected only the Windows rail
#endif
#include "chrome/browser/ui/zan/zan_peek_rail_widget.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_vsync_pump.h"
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "ui/views/widget/widget.h"

namespace zan {

// ---- a fake Invar: ids and views (both given out again once freed), its receipts, every call logged
struct Slot { uintptr_t view; const ZanInvarHostVtable* vt; void* ctx; std::string kind; };
std::map<int32_t, Slot> g_slots;
std::map<uintptr_t, bool> g_mounted;  // view -> where the rail put it
std::vector<std::string> g_log;
zan_invar_presented_fn g_presented = nullptr;
uint64_t g_next_ticket = 0;
std::map<int32_t, uint64_t> g_asked;
int32_t g_next_id = 5;
uintptr_t g_next_view = 0x100;
std::vector<int32_t> g_free_ids;
std::vector<uintptr_t> g_free_views;
bool g_mount_ok = true;

int32_t Attach(const char* kind, uint32_t n, int32_t, const ZanInvarHostVtable* vt, void* ctx) {
  int32_t id = g_next_id++;
  if (!g_free_ids.empty()) { id = g_free_ids.back(); g_free_ids.pop_back(); }
  uintptr_t view = g_next_view += 0x10;
  if (!g_free_views.empty()) { view = g_free_views.back(); g_free_views.pop_back(); }
  g_slots[id] = {view, vt, ctx, std::string(kind, n)};
  return id;
}
void* NativeView(int32_t id) { auto it = g_slots.find(id); return it == g_slots.end() ? nullptr : (void*)it->second.view; }
void Push(int32_t id, const char* json, uint32_t n) {
  g_log.push_back("push " + g_slots[id].kind + " " + std::string(json, n));
}
void Free(int32_t id) {
  auto it = g_slots.find(id);
  if (it == g_slots.end()) return;
  g_free_ids.push_back(id);
  g_free_views.push_back(it->second.view);
  g_mounted.erase(it->second.view);
  g_asked.erase(id);
  g_slots.erase(it);
}
void Detach(int32_t id) {
  g_log.push_back("detach " + (g_slots.count(id) ? g_slots[id].kind : std::string("none")));
  Free(id);
}
void SetPresented(zan_invar_presented_fn fn) { g_presented = fn; }
uint64_t Request(int32_t id) {
  if (!g_slots.count(id)) return 0;
  g_log.push_back("ask");
  return g_asked[id] = ++g_next_ticket;
}
void CancelPresented(int32_t id, uint64_t t) {
  g_log.push_back("cancel " + std::to_string(t));
  if (g_asked.count(id) && g_asked[id] == t) g_asked.erase(id);
}
// A frame of `id` presented: its ticket told (Invar's block on the main queue).
void Present(int32_t id) {
  auto it = g_asked.find(id);
  if (it == g_asked.end()) return;
  const uint64_t t = it->second;
  g_asked.erase(it);
  g_presented(id, t);
}
// Invar closes `id` itself: the bridge tells its host "gone" with its lease (Pion's surface_closed).
void Close(int32_t id) {
  Slot s = g_slots[id];
  Free(id);
  const std::string params = "{\"lease\":" + std::to_string((uintptr_t)s.ctx) + "}";
  s.vt->invoke_json(s.ctx, 0, "peekRailGone", 12, params.data(), (uint32_t)params.size());
}

int32_t g_last_attach_flags = 0;
int32_t AttachEx(const char* kind, uint32_t n, int32_t clear_bg, int32_t flags, const ZanInvarHostVtable* vt, void* ctx) {
  if (ZanOverlayWidget::hidden) return -1;
  g_last_attach_flags = flags;
  return Attach(kind, n, clear_bg, vt, ctx);
}
zan_invar_attach_fn ZanInvarLoader::attach() const { return Attach; }
zan_invar_attach_ex_fn ZanInvarLoader::attach_ex() const { return AttachEx; }
zan_invar_native_view_fn ZanInvarLoader::native_view() const { return NativeView; }
zan_invar_push_snapshot_fn ZanInvarLoader::push_snapshot() const { return Push; }
zan_invar_detach_fn ZanInvarLoader::detach() const { return Detach; }
zan_invar_set_presented_callback_fn ZanInvarLoader::set_presented_callback() const { return SetPresented; }
zan_invar_request_presented_fn ZanInvarLoader::request_presented() const { return Request; }
zan_invar_cancel_presented_fn ZanInvarLoader::cancel_presented() const { return CancelPresented; }

bool MountPeekRailViewPlatform(views::NativeViewHost* host, void* view) {
  if (!host || !g_mount_ok) return false;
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
void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost*, void*, int, int, bool) {
  g_log.push_back(views::g_last_popup->shown ? "sync bounds" : "sync while hidden");
}

}  // namespace zan

using zan::ZanPeekRailWidget;

static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "PEEK_RAIL_WIDGET_FAIL: %s\n", what); std::exit(1); }
}
static int Count(const std::string& s) {
  int n = 0;
  for (auto& l : zan::g_log) n += l == s;
  return n;
}
static base::DictValue State(int shown) { base::DictValue d; d.Set("buttonSize", 34); d.Set("shown", shown); return d; }

struct Peek {
  views::Widget parent;
  int lost = 0, drawn = 0;
  std::unique_ptr<ZanPeekRailWidget> rail;
  Peek() {
    rail = std::make_unique<ZanPeekRailWidget>(&parent, base::OnceClosure([this] { ++lost; }),
                                               base::RepeatingClosure{[this] { ++drawn; }});
  }
};

int main() {
  auto* pump = zan::ZanWinVsyncPump::Get();
  {
    static_assert(ZAN_INVAR_CAP_PEEK_HEADER == (1u << 11));
    static_assert(ZAN_INVAR_CAP_PEEK_ARC_RAIL == (1u << 15));
    static_assert(ZAN_INVAR_CAP_PEEK_BAR == (1u << 22));
    auto* loader = zan::ZanInvarLoader::Get();
    Peek p;
    for (auto cap : {ZAN_INVAR_CAP_PEEK_BAR,
                     ZAN_INVAR_CAP_PEEK_RAIL,
                     ZAN_INVAR_CAP_PEEK_RAIL | ZAN_INVAR_CAP_PEEK_ARC_RAIL |
                         ZAN_INVAR_CAP_PEEK_HEADER}) {
      loader->caps = cap;
      Check(!p.rail->Attach() && !views::g_last_popup,
            "both PEEK_RAIL and PEEK_BAR required (an older library paints over the address field)");
    }
    loader->caps = ZAN_INVAR_CAP_PEEK_RAIL | ZAN_INVAR_CAP_PEEK_BAR;
    Check(ZanPeekRailWidget::IsAvailable(),
          "PEEK_RAIL + PEEK_BAR: Invar draws the header");
  }
  {  // 1. its first frame: asked once its buttons are pushed, told once, checked on a posted task
    zan::g_log.clear();
    Peek p;
    Check(p.rail->Attach() && p.rail->drawing() && views::g_popups_shown == 1, "attached, mounted, shown at once");
    Check(zan::g_last_attach_flags == (ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH),
          "peek_rail attaches with Order #1 NON_ACTIVATING | CLICK_THROUGH flags");
    Check(views::g_last_popup->opacity == 0, "hidden before header receipt");
    p.rail->Push(State(0), false);
    Check(Count("ask") == 0, "no button laid out: nothing asked");
    Check(pump->key == reinterpret_cast<uint64_t>(p.rail.get()), "live Win32 rail registered");
    const int before = pump->kicks;
    p.rail->Push(State(3), true);
    p.rail->Push(State(3), true);
    Check(pump->kicks == before + 1, "first visible payload kicks once, duplicate stays idle");
    Check(Count("ask") == 1 && Count("push peek_rail {\"peekRailOnly\":true,\"peekRail\":{\"buttonSize\":34,\"shown\":3,\"lease\":1}}") == 1,
          "asked once; the same payload pushed once, with its lease");
    zan::Present(5);
    Check(p.drawn == 0, "told: not in Invar's call");
    base::RunPosted();
    Check(p.drawn == 1, "drawn once its posted check passed");
    zan::Present(5);
    p.rail->Push(State(2), true);
    base::RunPosted();
    Check(pump->kicks == before + 2, "later state changes restart the pump");
    Check(p.drawn == 1 && Count("ask") == 1, "never asked nor told again");
  }
  Check(!pump->key, "lease end releases frame pump");
  {  // 2. emptied before its frame: withdrawn; laid out again: asked anew; an old ticket counts for nothing
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    const int32_t id = (int32_t)zan::g_slots.rbegin()->first;
    p.rail->Push(State(3), true);
    const uint64_t first = zan::g_asked[id];
    p.rail->Push(State(0), false);
    Check(Count("cancel " + std::to_string(first)) == 1 && !zan::g_asked.count(id), "withdrawn");
    zan::g_presented(id, first);  // late
    base::RunPosted();
    Check(p.drawn == 0, "the withdrawn ticket told late: nothing");
    p.rail->Push(State(1), true);
    zan::Present(id);  // told, its check posted...
    p.rail->Push(State(0), false);  // ...emptied and laid out again before it runs
    p.rail->Push(State(2), true);
    base::RunPosted();
    Check(p.drawn == 0, "a ticket replaced before its check: nothing (the latest layout counts)");
    zan::Present(id);
    base::RunPosted();
    Check(p.drawn == 1, "the newest: drawn");
  }
  {  // 3. told, but its view no longer where the rail put it by the check: not drawn
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    const int32_t id = (int32_t)zan::g_slots.rbegin()->first;
    p.rail->Push(State(3), true);
    zan::Present(id);
    zan::g_mounted[zan::g_slots[id].view] = false;
    base::RunPosted();
    Check(p.drawn == 0 && !p.rail->drawing(), "unmounted before the check: stock stays");
  }
  {  // 4. a normal end: unmounted, then its id detached (the ABI's order), once
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    p.rail->Push(State(3), true);
    p.rail->EndLease();
    p.rail->EndLease();
    Check(zan::g_log.size() == 5 && zan::g_log[2].rfind("cancel", 0) == 0 && zan::g_log[3] == "unmount view" &&
          zan::g_log[4] == "detach peek_rail", "withdrawn, unmounted, then detached, once");
    p.rail->Push(State(3), true);
    Check(zan::g_log.size() == 5, "ended: nothing pushed or asked");
  }
  {  // 5. Invar closes it ("gone"); the id and its view handle given to a sidebar: none of it touched
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    const int32_t id = (int32_t)zan::g_slots.rbegin()->first;
    const uintptr_t view = zan::g_slots[id].view;
    p.rail->Push(State(3), true);
    zan::Close(id);
    Check(p.lost == 0, "lost told later, not in Invar's call");
    zan::Attach("sidebar", 7, 0, nullptr, nullptr);
    zan::g_mounted[view] = true;  // the sidebar's, mounted by it
    Check(zan::g_slots[id].view == view, "the same id and view handle given out again");
    base::RunPosted();
    Check(p.lost == 1, "lost told once");
    zan::g_log.clear();
    p.rail->Push(State(3), true);
    p.rail->SetBoundsInScreen({1, 2, 3, 4});
    p.rail->EndLease();
    Check(zan::g_log.size() == 1 && zan::g_log[0] == "let go of host" && zan::g_slots.count(id),
          "nothing written, unmounted nor detached: only its own host let go of");
  }
  {  // 6. gone told late, of another lease, or as anything else: nothing
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    const int32_t id = (int32_t)zan::g_slots.rbegin()->first;
    zan::Slot s = zan::g_slots[id];
    s.vt->invoke_json(s.ctx, 0, "peekRailGone", 12, "{\"lease\":999}", 13);
    s.vt->invoke_json(s.ctx, 0, "peekRailDrawn", 13, "{\"lease\":6}", 11);
    s.vt->invoke_json((void*)(uintptr_t)999, 0, "peekRailGone", 12, "{\"lease\":999}", 13);
    s.vt->invoke_json(nullptr, 0, "peekRailGone", 12, "{}", 2);
    base::RunPosted();
    Check(p.lost == 0 && p.rail->drawing(), "the lease lives on");
  }
  {  // 7. taken or orphaned (its own, not where the rail put it): not a return; nothing of it touched, id kept
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    const int32_t id = (int32_t)zan::g_slots.rbegin()->first;
    zan::g_mounted[zan::g_slots[id].view] = false;
    Check(!p.rail->drawing(), "not drawing once moved");
    p.rail->EndLease();
    Check(zan::g_log.size() == 1 && zan::g_log[0] == "let go of host" && zan::g_slots.count(id),
          "only its own host let go of; the id stays registered");
    zan::Free(id);
  }
  {  // 8. Peek's widget going: the lease ends while still mounted; nothing told after; its popup closed with it
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    p.rail->Push(State(3), true);
    p.parent.Destroying();
    views::g_last_popup->Destroying();  // its child popup torn down with it
    zan::Present((int32_t)5);
    base::RunPosted();
    Check(Count("detach peek_rail") == 1 && p.lost == 0 && p.drawn == 0, "detached once, neither lost nor drawn told");
    p.rail.reset();
    Check(Count("detach peek_rail") == 1, "its destruction after: nothing more");
  }
  {  // 9. the rail destroyed (Peek hidden): its popup closed, its id detached, no loss told
    zan::g_log.clear();
    Peek p;
    p.rail->Attach();
    const int closed = views::g_popups_closed;
    p.rail.reset();
    Check(views::g_popups_closed == closed + 1 && Count("detach peek_rail") == 1, "destroyed: popup closed, id detached");
    Check(p.lost == 0, "its own end is no loss");
  }
  {  // 10. never mounted: its id detached as its own, stock; no token left: nothing attached
    zan::g_log.clear();
    zan::g_mount_ok = false;
    Peek p;
    Check(!p.rail->Attach() && Count("detach peek_rail") == 1 && !p.rail->drawing(), "not mounted: detached, stock");
    zan::g_mount_ok = true;
    zan::ZanInvarLoader::Get()->receipts = false;
    Check(!ZanPeekRailWidget::IsAvailable(), "no receipts from the library: never Invar's buttons");
    zan::ZanInvarLoader::Get()->receipts = true;
  }
  {  // 11. the receipt of a rail destroyed before it is told: nothing (ASan: no use after free)
    zan::g_log.clear();
    auto p = std::make_unique<Peek>();
    p->rail->Attach();
    const int32_t id = (int32_t)zan::g_slots.rbegin()->first;
    p->rail->Push(State(3), true);
    const uint64_t t = zan::g_asked[id];
    zan::g_presented(id, t);  // told, its check posted
    p.reset();
    base::RunPosted();
    zan::g_presented(id, t);
    base::RunPosted();
  }
  {  // 12. the lease itself: Invar's gone of another lease, or late, ends nothing; a receipt once
    zan::PeekRailLease lease;
    lease.Begin(7, 0x10);
    Check(!lease.OnGone(8) && lease.live(), "another lease's gone: nothing");
    lease.Asked(3);
    Check(!lease.OnPresented(2, 0x10, true) && !lease.OnPresented(3, 0x20, true) && !lease.OnPresented(3, 0x10, false),
          "an older ticket, another view, not mounted: no");
    Check(lease.OnPresented(3, 0x10, true) && !lease.OnPresented(3, 0x10, true), "once");
    Check(lease.OnGone(7) && !lease.live() && !lease.OnGone(7), "its own gone: ended, once");
    Check(lease.EndLease(0x10, true) == zan::PeekRailLease::End::kHostOnly &&
          lease.EndLease(0x10, true) == zan::PeekRailLease::End::kNone, "after gone: its host only, then nothing");
    zan::PeekRailTokens tokens;
    tokens.SkipTo(0x7fffffffLL);
    Check(tokens.Next() == 0x7fffffff && tokens.Next() == 0 && tokens.Next() == 0, "INT32_MAX the last; then none");
  }
  {  // 13. pure translation (same size, moved origin) updates popup bounds and syncs child view; Hide() hides at once
    zan::g_log.clear();
    Peek p;
    Check(p.rail->Attach(), "attached");
    p.rail->SetBoundsInScreen({100, 120, 1014, 41});
    Check(views::g_last_popup->GetWindowBoundsInScreen() == (gfx::Rect{100, 120, 1014, 41}) &&
          Count("sync bounds") == 1, "initial bounds synced");
    p.rail->SetBoundsInScreen({100, 120, 1014, 41});
    Check(Count("sync bounds") == 1, "identical bounds: no-op");
    p.rail->SetBoundsInScreen({260, 210, 1014, 41});
    Check(views::g_last_popup->GetWindowBoundsInScreen() == (gfx::Rect{260, 210, 1014, 41}) &&
          Count("sync bounds") == 2, "pure translation updates screen bounds and syncs native child");
    auto* rail_ = p.rail.get();
    auto PushRail = [&](gfx::Rect bounds) { rail_->SetBoundsInScreen(bounds); };
    auto sync = [&](bool present, gfx::Rect layout, bool invar) {
      @SYNC_POPUP@
    };
    const int shows = views::g_popups_shown;
    const gfx::Rect same{260, 210, 1014, 41};
    sync(false, same, false);
    Check(!views::g_last_popup->shown && views::g_last_popup->opacity == 0.0f, "Hide() hides popup and zeroes opacity");
    sync(true, same, true);
    sync(true, same, true);
    Check(views::g_last_popup->shown && views::g_last_popup->opacity == 1 &&
          views::g_popups_shown == shows + 1 && Count("sync bounds") == 3,
          "unchanged bounds: show before syncing the native child, exactly once");
    sync(false, same, false);
    const gfx::Rect moved{300, 220, 800, 41};
    sync(true, moved, false);
    Check(views::g_last_popup->shown && views::g_last_popup->bounds == moved &&
          views::g_last_popup->opacity == 0 && Count("sync bounds") == 4,
          "restore at the new bounds while waiting for a first frame");
  }
  std::printf("peek_rail_widget_test: PASS\n");
  return 0;
}
'''


MAC_MAIN = r'''
namespace zan {
static int remote_sync, watches;
static bool painted;
static base::RepeatingClosure notify;
void SyncRemoteLayer(ZanInvarLoader* loader, int id, views::NativeViewHost* host, int) {
  if (loader != ZanInvarLoader::RemoteIfLoaded()) return;
  Check(g_slots.count(id), "sync before detach");
  ++remote_sync;
  if (!host) {
    painted = false;
    notify.Reset();
  }
}
void WatchRemotePresentation(ZanInvarLoader* loader, int id, base::RepeatingClosure changed) {
  Check(loader == ZanInvarLoader::RemoteIfLoaded() && g_slots.count(id), "owned subscription");
  ++watches;
  notify = changed;
}
bool RemoteLayerPresented(ZanInvarLoader* loader, int id) {
  return loader == ZanInvarLoader::RemoteIfLoaded() && g_slots.count(id) && painted;
}
}

int main() {
  using namespace zan;
  int id;
  {
    // A sidebar has already loaded the remote library. The rail still uses
    // its local callback and must never clear the remote layer of the same id.
    Peek p;
    ZanOverlayWidget::hidden = ZanInvarLoader::RemoteIfLoaded();
    Check(!p.rail->Attach() && ZanOverlayWidget::hidden, "leave remote slot alone");
    ZanOverlayWidget::hidden = ZanInvarLoader::Get();
    Check(p.rail->Attach() && !p.rail->remote() && !ZanOverlayWidget::hidden,
          "retry after reclaiming local slot");
    id = g_slots.rbegin()->first;
    p.rail->SetBoundsInScreen({0, 0, 720, 41});
    p.rail->Push(State(1), true);
    g_presented(id + 1, g_asked[id]);
    base::RunPosted();
    Check(p.drawn == 0 && !remote_sync && !watches, "wrong id ignored");
    Present(id);
    base::RunPosted();
    Check(p.drawn == 1 && !remote_sync && !watches, "local ticket");
  }
  Check(!remote_sync, "mixed mode detach isolated");
  ZanInvarLoader::all = true;
  g_presented = nullptr;
  {
    Peek p;
    ZanOverlayWidget::hidden = ZanInvarLoader::Get();
    Check(!p.rail->Attach() && ZanOverlayWidget::hidden, "leave local slot alone");
    ZanOverlayWidget::hidden = ZanInvarLoader::RemoteIfLoaded();
    Check(p.rail->Attach() && p.rail->remote() && g_slots.count(id) && !ZanOverlayWidget::hidden,
          "retry after reclaiming remote slot, same id");
    p.rail->SetBoundsInScreen({0, 0, 720, 41});
    p.rail->Push(State(1), true);
    p.rail->Push(State(1), true);
    Check(!g_presented && !g_asked.count(id) && remote_sync && watches == 1 &&
          !p.rail->remote_presented(), "no local ticket or early switch");
    p.rail->Push(State(2), true);
    Check(watches == 2, "replace unpresented layout");
    painted = true;
    notify.Run();
    Check(p.rail->remote_presented(), "presented");
    p.rail->Hide();
    Check(!notify && !p.rail->remote_presented(), "hide cancels");
    p.rail->SetBoundsInScreen({0, 0, 720, 41});
    p.rail->Push(State(2), true);
    Check(watches == 3 && !p.rail->remote_presented(), "same size rearmed");
  }
  Check(!notify && g_slots.empty(), "unsubscribed before detach");
  puts("peek_rail_mac_test: PASS same-loader reclaim, mixed loader, same id, hide, rearm and detach");
  return 0;
}
'''


def run_mac() -> str:
    mocks = dict(MOCKS)
    mocks["build/build_config.h"] = mocks["build/build_config.h"].replace(
        "BUILDFLAG_IS_WIN 1", "BUILDFLAG_IS_WIN 0\n#define BUILDFLAG_IS_MAC 1")
    mocks["base/functional/callback_forward.h"] = '#include "base/functional/callback.h"\n'
    widget = "ui/views/widget/widget.h"
    mocks[widget] = mocks[widget].replace(
        "  bool IsClosed()", "  void LayoutRootViewIfNecessary() {}\n"
        "  bool IsVisible() const { return shown; }\n  bool IsClosed()")
    loader = "chrome/browser/ui/zan/zan_invar_loader.h"
    mocks[loader] = mocks[loader].replace(
        "  static ZanInvarLoader* ForSurface(std::string_view) { return Get(); }\n"
        "  static ZanInvarLoader* RemoteIfLoaded() { return nullptr; }", """
  static inline bool all = false;
  static ZanInvarLoader* RemoteIfLoaded() { static ZanInvarLoader r; return &r; }
  static ZanInvarLoader* ForSurface(const char* kind) {
    return all && std::string(kind) == "peek_rail" ? RemoteIfLoaded() : Get();
  }""")
    mac = MAIN[:MAIN.index("int main()")].replace(
        "#if !BUILDFLAG(IS_WIN) || BUILDFLAG(IS_MAC)", "#if !BUILDFLAG(IS_MAC)")
    return compile_and_run(mac + MAC_MAIN, "peek_rail_mac_test",
                           extra_flags=["-Wno-unused-parameter", "-Wno-unused-function"],
                           extra_sources=[ZAN_DIR / "zan_peek_rail_widget.cc"], mock_headers=mocks,
                           capture_output=True)


def run_win() -> str:
    # The drag card imports MOCKS and supplies its own visibility method.
    mocks = dict(MOCKS)
    widget = "ui/views/widget/widget.h"
    mocks[widget] = mocks[widget].replace(
        "  bool IsClosed()", "  void LayoutRootViewIfNecessary() {}\n"
        "  bool IsVisible() const { return shown; }\n  bool IsClosed()")
    loader = "chrome/browser/ui/zan/zan_invar_loader.h"
    mocks[loader] = mocks[loader].replace(
        "  bool HasCapability(uint32_t) const { return true; }",
        "  uint32_t caps = 0;\n  bool HasCapability(uint32_t bit) const { return (caps & bit) == bit; }")
    src = (ZAN_DIR / "zan_peek_widget.cc").read_text(encoding="utf-8")
    sync = extract_braced(src, "void SyncRail(const pm::Frame& frame)")
    popup = extract_slice(sync, "if (!present)", "rail_->SetOpacity(invar ? 1.0f : 0.0f);", include_end=True)
    return compile_and_run(
        MAIN.replace("@SYNC_POPUP@", popup),
        "peek_rail_widget_test",
        extra_flags=["-Wno-unused-parameter"],
        extra_sources=[ZAN_DIR / "zan_peek_rail_widget.cc"],
        mock_headers=mocks,
        capture_output=True,
    )


def main() -> int:
    from concurrent.futures import ThreadPoolExecutor

    with ThreadPoolExecutor(max_workers=2) as pool:
        mac_fut = pool.submit(run_mac)
        win_fut = pool.submit(run_win)
        mac_out = mac_fut.result()
        win_out = win_fut.result()
    sys.stdout.write(mac_out)
    sys.stdout.write(win_out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
