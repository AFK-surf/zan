#!/usr/bin/env python3
"""Compiles the real zan_space_tip_widget.cc against the real zan_invar_abi.h,
zan_switches.h, zan_remote_gpu_mac.h, zan_remote_gpu_win.h, and
zan_space_tip_policy.h headers (over mock Chromium headers) for both IS_MAC=1
and IS_WIN=1 with -Wall -Wextra -Werror -Wunsafe-buffer-usage and ASan/UBSan.

Verifies:
1. IsAvailable() branches: IsInvarUiEnabled()==false, missing
   ZAN_INVAR_CAP_SPACE_TIP, and ready.
2. Show() mounts kind="space_tip" with a valid ZanInvarHostVtable
   (struct_size == sizeof(ZanInvarHostVtable), non-null invoke_json), pushes
   the spaceTip snapshot, and calls SyncRemoteLayer for remote surfaces.
3. Hide() pushes visible:false and calls ParkRemoteLayer.
4. Destroy() / DetachInvarSurface() calls SyncRemoteLayer(..., nullptr, 0),
   DetachInvarNativeViewPlatform, and loader->detach() in order.
5. On Windows, remote 'ZANR'-tagged native handles are never passed to
   ::IsWindow / ::SetWindowLongPtrW, whereas local HWNDs receive
   WS_EX_TRANSPARENT | WS_EX_NOACTIVATE and EnableWindow(FALSE).
"""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run

MOCKS = {
    "base/files/file_path.h": "#pragma once\nnamespace base { class FilePath {}; }\n",
    "base/location.h": "#pragma once\n#define FROM_HERE 0\n",
    "base/callback_list.h": "#pragma once\nnamespace base { struct CallbackListSubscription {}; }\n",
    "base/memory/weak_ptr.h": r'''#pragma once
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
''',
    "base/functional/bind.h": r'''#pragma once
#include "base/functional/callback_forward.h"
namespace base {
template <class Fn, class... Args>
RepeatingClosure BindRepeating(Fn, Args...) { return {}; }
template <class T>
T* Unretained(T* p) { return p; }
}  // namespace base
''',
    "base/task/sequenced_task_runner.h": r'''#pragma once
#include <functional>
#include <memory>
#include <utility>
#include <vector>
namespace base {
inline int g_delete_soon_scheduled = 0;
inline std::vector<std::function<void()>> g_delete_soon_queue;
struct SequencedTaskRunner {
  static SequencedTaskRunner* GetCurrentDefault() {
    static SequencedTaskRunner runner;
    return &runner;
  }
  template <class T>
  void DeleteSoon(int /*from_here*/, std::unique_ptr<T> object) {
    ++g_delete_soon_scheduled;
    T* raw = object.release();
    g_delete_soon_queue.push_back([raw]() { delete raw; });
  }
};
inline void FlushDeleteSoon() {
  while (!g_delete_soon_queue.empty()) {
    auto pending = std::move(g_delete_soon_queue);
    g_delete_soon_queue.clear();
    for (auto& fn : pending) {
      fn();
    }
  }
}
}  // namespace base
''',
    "base/functional/callback_forward.h": r'''#pragma once
namespace base {
template <typename Sig>
class RepeatingCallback {};
using RepeatingClosure = RepeatingCallback<void()>;
}  // namespace base
''',
    "base/memory/raw_ptr.h": "#pragma once\ntemplate <class T> using raw_ptr = T*;\n",
    "base/no_destructor.h": r'''#pragma once
namespace base {
template <class T>
struct NoDestructor {
  T* t = new T();
  T& operator*() { return *t; }
};
}  // namespace base
''',
    "base/values.h": r'''#pragma once
#include <string>
namespace base {
struct ListValue {
  std::string body;
  void Append(const std::string& v) {
    body += (body.empty() ? "" : ",") + ("\"" + v + "\"");
  }
};
struct DictValue {
  std::string body;
  void Add(const std::string& k, const std::string& v) {
    body += (body.empty() ? "" : ",") + ("\"" + k + "\":" + v);
  }
  void Set(const std::string& k, bool v) { Add(k, v ? "true" : "false"); }
  void Set(const std::string& k, int v) { Add(k, std::to_string(v)); }
  void Set(const std::string& k, const std::string& v) {
    Add(k, "\"" + v + "\"");
  }
  void Set(const std::string& k, ListValue v) { Add(k, "[" + v.body + "]"); }
  void Set(const std::string& k, DictValue v) { Add(k, "{" + v.body + "}"); }
};
}  // namespace base
''',
    "base/json/json_writer.h": r'''#pragma once
#include <optional>
#include <string>
#include "base/values.h"
namespace base {
inline std::optional<std::string> WriteJson(const DictValue& d) {
  return "{" + d.body + "}";
}
}  // namespace base
''',
    "ui/gfx/geometry/rect.h": r'''#pragma once
namespace gfx {
class Rect {
 public:
  Rect() = default;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  int x() const { return x_; }
  int y() const { return y_; }
  int width() const { return w_; }
  int height() const { return h_; }
  bool operator==(const Rect&) const = default;

 private:
  int x_ = 0;
  int y_ = 0;
  int w_ = 0;
  int h_ = 0;
};
}  // namespace gfx
''',
    "ui/views/widget/widget_observer.h": r'''#pragma once
namespace gfx {
class Rect;
}
namespace views {
class Widget;
struct WidgetObserver {
  virtual ~WidgetObserver() = default;
  virtual void OnWidgetDestroying(Widget*) {}
  virtual void OnWidgetBoundsChanged(Widget*, const gfx::Rect&) {}
  virtual void OnWidgetVisibilityChanged(Widget*, bool) {}
};
}  // namespace views
''',
    "ui/views/controls/native/native_view_host.h": r'''#pragma once
namespace views {
class View {
 public:
  virtual ~View() = default;
};
class NativeViewHost : public View {
 public:
  void Detach() { ++detach_calls; }
  int detach_calls = 0;
};
}  // namespace views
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
inline int g_popups_shown = 0;
inline int g_popups_closed = 0;
inline int g_widgets_destroyed = 0;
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
  ~Widget() {
    Destroying();
    ++g_widgets_destroyed;
  }
  void Init(InitParams) { g_last_popup = this; }
  void AddObserver(WidgetObserver* o) { obs.push_back(o); }
  void RemoveObserver(WidgetObserver* o) {
    obs.erase(std::remove(obs.begin(), obs.end(), o), obs.end());
  }
  template <class T>
  T* SetContentsView(std::unique_ptr<T> v) {
    contents.reset(v.release());
    return static_cast<T*>(contents.get());
  }
  void ShowInactive() {
    ++g_popups_shown;
    shown = true;
  }
  void Hide() { shown = false; }
  bool IsClosed() const { return closed; }
  void CloseNow() {
    closed = true;
    ++g_popups_closed;
    Destroying();
  }
  void SetBounds(const gfx::Rect& b) { bounds = b; }
  void* GetNativeView() { return this; }
  void LayoutRootViewIfNecessary() { ++layout_calls; }
  void Destroying() {
    if (gone) return;
    gone = true;
    for (WidgetObserver* o : std::vector<WidgetObserver*>(obs)) {
      o->OnWidgetDestroying(this);
    }
    // Mirror Chromium HandleWidgetDestroying() continuing to access members
    // after observer notification returns (ASan catches synchronous reset).
    post_notify_touch = 1;
  }
  std::vector<WidgetObserver*> obs;
  std::unique_ptr<View> contents;
  gfx::Rect bounds;
  int layout_calls = 0;
  int post_notify_touch = 0;
  bool shown = false;
  bool closed = false;
  bool gone = false;
};
}  // namespace views
''',
    "chrome/browser/ui/zan/zan_hooks.h": "#pragma once\n",
    "chrome/browser/ui/zan/zan_overlay_widget.h": r'''#pragma once
namespace zan {
class ZanInvarLoader;
struct ZanOverlayWidget {
  static bool ReclaimOneHiddenOverlay() { return false; }
  static bool ReclaimHiddenFor(ZanInvarLoader*) { return false; }
};
}  // namespace zan
''',
    "chrome/browser/ui/zan/zan_invar_sidebar.h": r'''#pragma once
#include <cstdint>
namespace views {
class NativeViewHost;
}
namespace zan {
bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts = false,
                                   uint64_t vsync_surface_key = 0);
void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view,
                                       int flyout_top_radius_dip = 0,
                                       int flyout_bottom_radius_dip = 0,
                                       bool flyout_active = false,
                                       bool composited_corners = false,
                                       bool force_raise = false,
                                       int caption_width_dip = 0,
                                       int caption_height_dip = 0);
void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view);
}  // namespace zan
''',
    "chrome/browser/ui/zan/zan_invar_loader.h": r'''#pragma once
#include <cstdint>
#include <string_view>
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
namespace zan {
class ZanInvarLoader {
 public:
  static inline bool use_remote = true;
  static ZanInvarLoader* Get() {
    static ZanInvarLoader local;
    return &local;
  }
  static ZanInvarLoader* RemoteIfLoaded() {
    static ZanInvarLoader remote;
    return use_remote ? &remote : nullptr;
  }
  static ZanInvarLoader* ForSurface(std::string_view) {
    return use_remote ? RemoteIfLoaded() : Get();
  }
  bool EnsureLoaded() { return loaded; }
  bool is_loaded() const { return loaded; }
  uint32_t capabilities() const { return caps; }
  zan_invar_attach_fn attach() const;
  zan_invar_attach_ex_fn attach_ex() const;
  zan_invar_native_view_fn native_view() const;
  zan_invar_push_snapshot_fn push_snapshot() const;
  zan_invar_detach_fn detach() const;

  bool loaded = true;
  uint32_t caps = ZAN_INVAR_CAP_SPACE_TIP;
};
}  // namespace zan
''',
}

WIN_MOCK_HEADER = r'''#pragma once
#include <cstdint>
using HWND = void*;
using LONG_PTR = intptr_t;
using BOOL = int;
inline constexpr BOOL FALSE = 0;
inline constexpr BOOL TRUE = 1;
inline constexpr int GWL_EXSTYLE = -20;
inline constexpr LONG_PTR WS_EX_TRANSPARENT = 0x00000020L;
inline constexpr LONG_PTR WS_EX_NOACTIVATE = 0x08000000L;
BOOL IsWindow(HWND hwnd);
LONG_PTR GetWindowLongPtrW(HWND hwnd, int index);
LONG_PTR SetWindowLongPtrW(HWND hwnd, int index, LONG_PTR new_long);
BOOL EnableWindow(HWND hwnd, BOOL enable);
'''

MAIN = r'''
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "build/build_config.h"
#if BUILDFLAG(IS_WIN)
#include <windows.h>
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#else
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#endif
#include "base/task/sequenced_task_runner.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_space_tip_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/views/widget/widget.h"

#if BUILDFLAG(IS_WIN)
namespace {
int g_is_window_calls = 0;
int g_set_exstyle_calls = 0;
int g_enable_window_calls = 0;
LONG_PTR g_last_exstyle = 0;
HWND g_last_hwnd = nullptr;
}  // namespace

BOOL IsWindow(HWND hwnd) {
  ++g_is_window_calls;
  g_last_hwnd = hwnd;
  return hwnd != nullptr ? TRUE : FALSE;
}
LONG_PTR GetWindowLongPtrW(HWND, int) { return 0; }
LONG_PTR SetWindowLongPtrW(HWND hwnd, int, LONG_PTR new_long) {
  ++g_set_exstyle_calls;
  g_last_hwnd = hwnd;
  g_last_exstyle = new_long;
  return 0;
}
BOOL EnableWindow(HWND hwnd, BOOL enable) {
  ++g_enable_window_calls;
  g_last_hwnd = hwnd;
  (void)enable;
  return TRUE;
}
#endif

namespace zan {

bool g_invar_ui_enabled = true;
bool IsInvarUiEnabled() { return g_invar_ui_enabled; }

struct Slot {
  void* view = nullptr;
  std::string kind;
  ZanInvarHostVtable vtable{};
  int32_t flags = 0;
};

std::map<int32_t, Slot> g_slots;
std::vector<std::string> g_log;
int32_t g_next_id = 11;
uintptr_t g_next_local_view = 0x1000;
int g_sync_bind_calls = 0;
int g_sync_unbind_calls = 0;
int g_park_calls = 0;
int g_detach_platform_calls = 0;

void* MakeViewForId(int32_t id) {
#if BUILDFLAG(IS_WIN)
  if (ZanInvarLoader::use_remote) {
    return MakeWinRemoteNativeHandle(id);
  }
#endif
  (void)id;
  g_next_local_view += 0x10;
  return reinterpret_cast<void*>(g_next_local_view);
}

int32_t FakeAttach(const char* kind,
                   uint32_t kind_len,
                   int32_t clear_bg,
                   const ZanInvarHostVtable* vtable,
                   void* /*host_ctx*/) {
  (void)clear_bg;
  const int32_t id = g_next_id++;
  Slot s;
  s.view = MakeViewForId(id);
  s.kind = std::string(kind, kind_len);
  if (vtable) s.vtable = *vtable;
  g_slots[id] = s;
  g_log.push_back("attach:" + s.kind);
  return id;
}

int32_t FakeAttachEx(const char* kind,
                     uint32_t kind_len,
                     int32_t clear_bg,
                     int32_t flags,
                     const ZanInvarHostVtable* vtable,
                     void* host_ctx) {
  const int32_t id = FakeAttach(kind, kind_len, clear_bg, vtable, host_ctx);
  g_slots[id].flags = flags;
  g_log.back() = "attach_ex:" + g_slots[id].kind;
  return id;
}

void* FakeNativeView(int32_t id) {
  auto it = g_slots.find(id);
  return it == g_slots.end() ? nullptr : it->second.view;
}

void FakePushSnapshot(int32_t id, const char* json, uint32_t json_len) {
  g_log.push_back("push:" + g_slots[id].kind + ":" + std::string(json, json_len));
}

void FakeDetach(int32_t id) {
  g_log.push_back("detach:" + (g_slots.count(id) ? g_slots[id].kind : "none"));
  g_slots.erase(id);
}

zan_invar_attach_fn ZanInvarLoader::attach() const { return FakeAttach; }
zan_invar_attach_ex_fn ZanInvarLoader::attach_ex() const { return FakeAttachEx; }
zan_invar_native_view_fn ZanInvarLoader::native_view() const { return FakeNativeView; }
zan_invar_push_snapshot_fn ZanInvarLoader::push_snapshot() const {
  return FakePushSnapshot;
}
zan_invar_detach_fn ZanInvarLoader::detach() const { return FakeDetach; }

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool,
                                   uint64_t) {
  if (!host || !native_view) return false;
  g_log.push_back("attach_platform");
  return true;
}

void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost*,
                                       void*,
                                       int,
                                       int,
                                       bool,
                                       bool,
                                       bool,
                                       int,
                                       int) {
  g_log.push_back("sync_bounds");
}

void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* /*native_view*/) {
  if (host) host->Detach();
  ++g_detach_platform_calls;
  g_log.push_back("detach_platform");
}

base::CallbackListSubscription RegisterWinRemoteFallbackCallback(
    base::RepeatingClosure) {
  return {};
}

void SyncRemoteLayer(ZanInvarLoader* /*owner*/,
                     int /*id*/,
                     views::NativeViewHost* host,
                     int /*radius*/) {
  if (host) {
    ++g_sync_bind_calls;
    g_log.push_back("sync_remote_bind");
  } else {
    ++g_sync_unbind_calls;
    g_log.push_back("sync_remote_unbind");
  }
}

void ParkRemoteLayer(ZanInvarLoader* /*owner*/, int /*id*/) {
  ++g_park_calls;
  g_log.push_back("park_remote");
}

}  // namespace zan

namespace {

void Check(bool ok, const char* what) {
  if (!ok) {
    std::cerr << "SPACE_TIP_WIDGET_TEST_FAIL: " << what << "\n";
    std::exit(1);
  }
}

int IndexOf(const std::string& entry) {
  for (size_t i = 0; i < zan::g_log.size(); ++i) {
    if (zan::g_log[i] == entry) return static_cast<int>(i);
  }
  return -1;
}

}  // namespace

int main() {
  using namespace zan;

  // 1. IsAvailable() branches.
  auto* remote_loader = ZanInvarLoader::RemoteIfLoaded();
  Check(remote_loader != nullptr, "remote loader present");

  g_invar_ui_enabled = false;
  remote_loader->caps = ZAN_INVAR_CAP_SPACE_TIP;
  Check(!ZanSpaceTipWidget::IsAvailable(),
        "IsAvailable() false when IsInvarUiEnabled() is false");

  g_invar_ui_enabled = true;
  remote_loader->caps = 0;
  Check(!ZanSpaceTipWidget::IsAvailable(),
        "IsAvailable() false when ZAN_INVAR_CAP_SPACE_TIP is missing");

  remote_loader->caps = ZAN_INVAR_CAP_SPACE_TIP;
  Check(ZanSpaceTipWidget::IsAvailable(),
        "IsAvailable() true when enabled and capability bit set");

  // 2. Remote Show() -> Hide() -> Destroy() lifecycle.
  {
    g_log.clear();
    g_sync_bind_calls = 0;
    g_sync_unbind_calls = 0;
    g_park_calls = 0;
    g_detach_platform_calls = 0;

    views::Widget anchor;
    ZanSpaceTipWidget tip;
    const bool shown = tip.Show(
        &anchor, gfx::Rect(10, 200, 32, 32), gfx::Rect(0, 0, 1440, 900),
        "Work", "Default", {"Pinned"}, /*dark=*/true, 260, /*prefer_top=*/true,
        "space-1");
    Check(shown, "Show() returns true on remote loader");
    Check(g_slots.size() == 1, "one space_tip surface attached");

    const auto& [sid, slot] = *g_slots.begin();
    (void)sid;
    Check(slot.kind == "space_tip", "mounted kind is space_tip");
    Check(slot.vtable.struct_size == sizeof(ZanInvarHostVtable),
          "vtable struct_size matches ZanInvarHostVtable");
    Check(slot.vtable.invoke_json != nullptr, "vtable invoke_json non-null");
    Check(slot.flags ==
              (ZAN_INVAR_EMBED_NON_ACTIVATING | ZAN_INVAR_EMBED_CLICK_THROUGH),
          "remote attach_ex passes NON_ACTIVATING | CLICK_THROUGH");
    Check(g_sync_bind_calls == 1, "Show() calls SyncRemoteLayer(..., host, 0)");

    bool saw_visible_snapshot = false;
    for (const auto& entry : g_log) {
      if (entry.rfind("push:space_tip:", 0) == 0 &&
          entry.find("\"visible\":true") != std::string::npos &&
          entry.find("\"name\":\"Work\"") != std::string::npos) {
        saw_visible_snapshot = true;
      }
    }
    Check(saw_visible_snapshot, "Show() pushed visible spaceTip snapshot");

#if BUILDFLAG(IS_WIN)
    Check(g_is_window_calls == 0 && g_set_exstyle_calls == 0 &&
              g_enable_window_calls == 0,
          "Windows remote 'ZANR' handle never passed to ::IsWindow / ::SetWindowLongPtrW");
#endif

    // 3. Hide() pushes visible:false and parks remote layer.
    tip.Hide();
    Check(g_park_calls == 1, "Hide() calls ParkRemoteLayer");
    bool saw_hidden_snapshot = false;
    for (const auto& entry : g_log) {
      if (entry == "push:space_tip:{\"spaceTip\":{\"visible\":false}}") {
        saw_hidden_snapshot = true;
      }
    }
    Check(saw_hidden_snapshot, "Hide() pushed visible:false snapshot");

    // 4. Destroy() unbinds remote layer, detaches platform view, then detaches surface.
    g_log.clear();
    tip.Destroy();
    Check(g_sync_unbind_calls == 1,
          "Destroy() calls SyncRemoteLayer(..., nullptr, 0)");
    Check(g_detach_platform_calls == 1,
          "Destroy() calls DetachInvarNativeViewPlatform");
    Check(g_slots.empty(), "Destroy() detached space_tip surface");
    const int idx_unbind = IndexOf("sync_remote_unbind");
    const int idx_detach_plat = IndexOf("detach_platform");
    const int idx_detach = IndexOf("detach:space_tip");
    Check(idx_unbind >= 0 && idx_detach_plat > idx_unbind &&
              idx_detach > idx_detach_plat,
          "Destroy() ordering: SyncRemoteLayer(nullptr) -> DetachInvarNativeViewPlatform -> loader->detach");
  }

  // 5. Popup self-destroying (OS tears down popup before anchor): must never
  // synchronously CloseNow()/reset() inside OnWidgetDestroying; defers deletion
  // via DeleteSoon, detaches surface & anchor observer, and cleanly rebuilds on
  // a subsequent Show().
  {
    g_log.clear();
    g_sync_bind_calls = 0;
    g_sync_unbind_calls = 0;
    g_detach_platform_calls = 0;
    base::g_delete_soon_scheduled = 0;
    base::FlushDeleteSoon();

    views::Widget anchor;
    ZanSpaceTipWidget tip;
    Check(tip.Show(&anchor, gfx::Rect(10, 200, 32, 32),
                   gfx::Rect(0, 0, 1440, 900), "PopupSelf", "Default", {},
                   /*dark=*/false, 260, /*prefer_top=*/true, "space-self"),
          "Show() before popup self-destroying");
    views::Widget* popup = views::g_last_popup;
    Check(popup != nullptr && !anchor.obs.empty(),
          "popup created and observing anchor");

    g_log.clear();
    const int closed_before = views::g_popups_closed;
    const int destroyed_before = views::g_widgets_destroyed;
    popup->Destroying();
    Check(views::g_popups_closed == closed_before,
          "popup self-destroying must not call CloseNow() synchronously");
    Check(views::g_widgets_destroyed == destroyed_before,
          "popup self-destroying must not delete widget_ synchronously");
    Check(base::g_delete_soon_scheduled == 1,
          "popup self-destroying schedules DeleteSoon(widget_)");
    Check(anchor.obs.empty(),
          "popup self-destroying removes observer from anchor");
    Check(g_slots.empty(), "popup self-destroying detached space_tip surface");
    const int idx_unbind = IndexOf("sync_remote_unbind");
    const int idx_detach_plat = IndexOf("detach_platform");
    const int idx_detach = IndexOf("detach:space_tip");
    Check(idx_unbind >= 0 && idx_detach_plat > idx_unbind &&
              idx_detach > idx_detach_plat,
          "popup self-destroying ordering: SyncRemoteLayer(nullptr) -> DetachInvarNativeViewPlatform -> loader->detach");

    base::FlushDeleteSoon();
    Check(views::g_widgets_destroyed == destroyed_before + 1,
          "FlushDeleteSoon() destroys deferred popup widget");

    // Subsequent Show() cleanly creates a fresh popup and surface.
    g_log.clear();
    const int shown_before_rebuild = views::g_popups_shown;
    Check(tip.Show(&anchor, gfx::Rect(10, 200, 32, 32),
                   gfx::Rect(0, 0, 1440, 900), "PopupRebuilt", "Default", {},
                   /*dark=*/true, 260, /*prefer_top=*/true, "space-rebuilt"),
          "Show() after popup self-destroying cleanly rebuilds");
    Check(views::g_popups_shown == shown_before_rebuild + 1 &&
              views::g_last_popup != nullptr && views::g_last_popup->shown &&
              !views::g_last_popup->gone && g_slots.size() == 1,
          "rebuilt popup and space_tip surface active");
    Check(views::g_last_popup->bounds.width() > 0 &&
              views::g_last_popup->bounds.height() > 0,
          "rebuilt popup received SetBounds after last_bounds_ reset");
    tip.Destroy();
    Check(g_slots.empty(), "rebuilt popup Destroy() cleans up");
  }

  // 6. Anchor widget destroying first: normal Destroy() closes popup and
  // detaches surface cleanly.
  {
    g_log.clear();
    g_sync_unbind_calls = 0;
    g_detach_platform_calls = 0;

    views::Widget anchor;
    ZanSpaceTipWidget tip;
    Check(tip.Show(&anchor, gfx::Rect(10, 200, 32, 32),
                   gfx::Rect(0, 0, 1440, 900), "AnchorFirst", "Default", {},
                   /*dark=*/false, 260, /*prefer_top=*/true, "space-anchor"),
          "Show() before anchor destroying");
    g_log.clear();
    const int closed_before = views::g_popups_closed;
    anchor.Destroying();
    Check(views::g_popups_closed == closed_before + 1,
          "anchor destroying closes popup via Destroy()/CloseNow()");
    Check(g_slots.empty(), "anchor destroying detached space_tip surface");
    const int idx_unbind = IndexOf("sync_remote_unbind");
    const int idx_detach_plat = IndexOf("detach_platform");
    const int idx_detach = IndexOf("detach:space_tip");
    Check(idx_unbind >= 0 && idx_detach_plat > idx_unbind &&
              idx_detach > idx_detach_plat,
          "anchor destroying ordering: SyncRemoteLayer(nullptr) -> DetachInvarNativeViewPlatform -> loader->detach");
  }

#if BUILDFLAG(IS_WIN)
  // 7. Windows local HWND branch configures WS_EX_TRANSPARENT | WS_EX_NOACTIVATE.
  {
    ZanInvarLoader::use_remote = false;
    ZanInvarLoader::Get()->caps = ZAN_INVAR_CAP_SPACE_TIP;
    g_is_window_calls = 0;
    g_set_exstyle_calls = 0;
    g_enable_window_calls = 0;
    g_last_exstyle = 0;
    g_log.clear();

    views::Widget anchor;
    ZanSpaceTipWidget tip;
    Check(tip.Show(&anchor, gfx::Rect(10, 200, 32, 32),
                   gfx::Rect(0, 0, 1440, 900), "Local", "", {}, false, 260,
                   true, "space-local"),
          "Windows local HWND Show() succeeds");
    Check(g_is_window_calls == 1 && g_set_exstyle_calls == 1 &&
              g_enable_window_calls == 1,
          "Windows local HWND calls IsWindow, SetWindowLongPtrW, EnableWindow");
    Check((g_last_exstyle & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) ==
              (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE),
          "Windows local HWND sets WS_EX_TRANSPARENT | WS_EX_NOACTIVATE");
    tip.Destroy();
    Check(g_slots.empty(), "Windows local Destroy() detached surface");
    ZanInvarLoader::use_remote = true;
  }
#endif

#if BUILDFLAG(IS_WIN)
  std::printf("SPACE_TIP_WIDGET_TEST_WIN_OK\n");
#else
  std::printf("SPACE_TIP_WIDGET_TEST_MAC_OK\n");
#endif
  return 0;
}
'''


def _run_variant(win: bool) -> str:
    mocks = dict(MOCKS)
    mocks["build/build_config.h"] = (
        "#pragma once\n#define BUILDFLAG(x) BUILDFLAG_##x\n"
        f"#define BUILDFLAG_IS_WIN {int(win)}\n#define BUILDFLAG_IS_MAC {int(not win)}\n"
    )
    if win:
        mocks["windows.h"] = WIN_MOCK_HEADER
    return compile_and_run(
        MAIN,
        "space_tip_widget_test_win" if win else "space_tip_widget_test_mac",
        unsafe_buffer_usage=True,
        extra_sources=[ZAN_DIR / "zan_space_tip_widget.cc"],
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
