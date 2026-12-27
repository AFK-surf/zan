"""Mock Chromium headers a widget that hosts an Invar surface is compiled over
(zan_drag_card_widget.cc: drag_card_widget_test.py)."""

MOCKS = {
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
inline int RemoteLayerWidth(ZanInvarLoader*, int) { return 0; }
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
