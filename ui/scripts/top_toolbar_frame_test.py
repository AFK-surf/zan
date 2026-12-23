"""Mock host. Exercise the real toolbar transitions against a cached Mac frame."""

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice
from chromium_test_stubs import STD_INCLUDES

source = (ZAN_DIR / "zan_invar_top_toolbar.cc").read_text(encoding="utf-8")
prepare = extract_braced(source, "bool Prepare(")
frame = extract_slice(source, "uint64_t Key() const", "void Push()")
height = extract_braced(source, "int TopToolbarHeight(")

compile_and_run(STD_INCLUDES + r"""#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"

#define BUILDFLAG(x) x
#define IS_MAC 1
#define IS_WIN 0
#define FROM_HERE 0

namespace base {
struct SequencedTaskRunner {
  std::vector<std::function<void()>> tasks;
  static auto* GetCurrentDefault() {
    static SequencedTaskRunner runner;
    return &runner;
  }
  void PostTask(int, std::function<void()> task) { tasks.push_back(task); }
  void Drain() {
    for (auto& task : std::exchange(tasks, {})) task();
  }
};
template<class T> struct WeakFactory {
  T* ptr;
  std::shared_ptr<int> generation = std::make_shared<int>();
  struct Weak {
    T* ptr;
    std::weak_ptr<int> generation;
    explicit operator bool() const { return !generation.expired(); }
  };
  Weak GetWeakPtr() { return {ptr, generation}; }
  void InvalidateWeakPtrs() { generation = std::make_shared<int>(); }
};
auto BindOnce(auto method, auto weak, auto... args) {
  return [=] { if (weak) (weak.ptr->*method)(args...); };
}
auto BindRepeating(auto method, auto weak, auto... args) {
  return [=] { if (weak) (weak.ptr->*method)(args...); };
}
}

namespace views { class View {}; }
class BrowserView {
 public:
  bool fullscreen = false, closed = false;
  int height = 46, refreshes = 0;
  views::View container;
  BrowserView* browser_widget() { return this; }
  BrowserView* non_client_view() { return this; }
  BrowserView* GetFrameView() { return this; }
  bool IsFullscreen() const { return fullscreen; }
  bool IsClosed() const { return closed; }
  void InvalidateLayout() {}
  void OnTabStripStateChanged() {
    ++refreshes;
    height = zan::TopToolbarHeight(&container, 46);
  }
  static BrowserView* GetBrowserViewForBrowser(BrowserView* view) { return view; }
};

namespace zan {
constexpr char kKind[] = "top_toolbar";
void SetNativeTopToolbar(BrowserView*, bool) {}
bool IsMemberBrowser(BrowserView*) { return false; }
struct ZanInvarLoader {
  static ZanInvarLoader* ForSurface(const char*) {
    static ZanInvarLoader loader;
    return &loader;
  }
  static ZanInvarLoader* RemoteIfLoaded() { return nullptr; }
  bool EnsureLoaded() { return true; }
  unsigned capabilities() { return ZAN_INVAR_CAP_TOP_TOOLBAR; }
  auto attach_ex() { return +[](const char*, int, int, int, const void*, void*) { return 1; }; }
  auto native_view() { return [](int) { return 0; }; }
  auto detach() { return [](int) {}; }
};
struct ZanOverlayWidget { static bool ReclaimHiddenFor(auto) { return false; } };
bool AttachInvarNativeViewPlatform(auto...) { return true; }
void DetachInvarNativeViewPlatform(auto...) {}
void SyncRemoteLayer(auto...) {}
struct ZanInvarTopToolbar {
  base::WeakFactory<ZanInvarTopToolbar> weak_{this};
  base::WeakFactory<ZanInvarTopToolbar> alive_weak_{this};
  std::shared_ptr<BrowserView> browser_ = std::make_shared<BrowserView>();
  ZanInvarTopToolbar *sidebar_ = this, *host_ = this;
  struct Loader {
    ZanInvarLoader* value = nullptr;
    void operator=(ZanInvarLoader* v) { value = v; }
    operator ZanInvarLoader*() const { return value; }
    ZanInvarLoader* operator->() const { return value; }
    ZanInvarLoader* get() const { return value; }
  } loader_;
  ToolbarInsets insets_;
  ToolbarDragRects drag_;
  std::string last_;
  int remote_fallback_sub_ = 0;
  void OnWinRemoteFallback() {}
  int surface_ = -1, state_ = 0, anchor_ = 0, snapshot_syncs = 0;
  auto* GetWidget() { return browser_.get(); }
  bool IsAttached() const { return true; }
  void Sync() {}
  void Push() {}
  void SetVisible(bool) {}
  void ScheduleCoalescedSnapshot() { ++snapshot_syncs; }
  void CloseTopToolbarPopups(int) {}
  int InitialToolbarSnapshot() { return 0; }
  int ToolbarSnapshot(int) { return 0; }
  auto* layer() { return this; }
  void SetPaintToLayer() {}
  void SetFillsBoundsOpaquely(bool) {}
  static void Invoke(void*, uint64_t, const char*, uint32_t, const char*, uint32_t) {}
  static void DragRects(void*, const ZanInvarRect*, uint32_t) {}
""" + extract_braced(source, "bool mounted() const") + prepare + frame + r"""
};
ZanInvarTopToolbar bar;
ZanInvarTopToolbar* Find(views::View*) { return &bar; }
""" + height + r"""
}

int main() {
  using zan::bar;
  auto& frame = *bar.browser_;
  auto* queue = base::SequencedTaskRunner::GetCurrentDefault();
  auto toggle = [&](bool on) {
    const int before = frame.refreshes;
    assert(bar.Prepare(true, on, false, {}) == on);
    assert(frame.refreshes == before);  // No synchronous AppKit reentry in layout.
    queue->Drain();
  };
  const int initial = frame.height;
  toggle(true);
  // AppKit may also remeasure when the native view first appears.
  frame.OnTabStripStateChanged();
  assert(frame.height == 40);
  toggle(false);
  std::fprintf(stderr, "Mac frame after off/on/off: %d (expected %d)\n",
               frame.height, initial);
  assert(frame.height == initial);
  const int count = frame.refreshes;
  toggle(false);
  toggle(true);
  toggle(true);
  assert(frame.height == 40 && frame.refreshes == count + 1);
  bar.Prepare(true, false, false, {});
  toggle(true);
  assert(frame.height == 40 && frame.refreshes == count + 2);
  frame.fullscreen = true;
  bar.Prepare(true, false, true, {});
  queue->Drain();
  assert(frame.refreshes == count + 2);
  frame.fullscreen = false;
  bar.Prepare(true, true, false, {});
  toggle(false);
  assert(frame.height == initial && frame.refreshes == count + 3);
  bar.Prepare(true, true, false, {});
  frame.closed = true;
  queue->Drain();
  assert(frame.refreshes == count + 3);
}
""", "top_toolbar_frame")

compile_and_run(STD_INCLUDES + r"""#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"

#define BUILDFLAG(x) x
#define IS_MAC 0
#define IS_WIN 1
#define FROM_HERE 0

namespace base {
struct SequencedTaskRunner {
  std::vector<std::function<void()>> tasks;
  static auto* GetCurrentDefault() {
    static SequencedTaskRunner runner;
    return &runner;
  }
  void PostTask(int, std::function<void()> task) { tasks.push_back(task); }
  void Drain() {
    for (auto& task : std::exchange(tasks, {})) task();
  }
};
template<class T> struct WeakFactory {
  T* ptr;
  std::shared_ptr<int> generation = std::make_shared<int>();
  struct Weak {
    T* ptr;
    std::weak_ptr<int> generation;
    explicit operator bool() const { return !generation.expired(); }
  };
  Weak GetWeakPtr() { return {ptr, generation}; }
  void InvalidateWeakPtrs() { generation = std::make_shared<int>(); }
};
auto BindOnce(auto method, auto weak, auto... args) {
  return [=] { if (weak) (weak.ptr->*method)(args...); };
}
auto BindRepeating(auto method, auto weak, auto... args) {
  return [=] { if (weak) (weak.ptr->*method)(args...); };
}
}

namespace views { class View {}; }
struct WinFrame {
  int nc_invalidates = 0, frame_invalidates = 0;
  struct FrameView {
    int* count;
    void InvalidateLayout() { ++(*count); }
  } fv{&frame_invalidates};
  WinFrame* non_client_view() { return this; }
  FrameView* frame_view() { return &fv; }
  void InvalidateLayout() { ++nc_invalidates; }
};

namespace zan {
constexpr char kKind[] = "top_toolbar";
void SetNativeTopToolbar(WinFrame*, bool) {}
struct ZanWinVsyncPump {
  static ZanWinVsyncPump* Get() { static ZanWinVsyncPump p; return &p; }
  void RegisterSurface(uint64_t, WinFrame*) {}
  void UnregisterSurface(uint64_t) {}
};
struct ZanInvarLoader {
  static ZanInvarLoader* Get() { static ZanInvarLoader l; return &l; }
  static ZanInvarLoader* ForSurface(const char*) { return Get(); }
  static ZanInvarLoader* RemoteIfLoaded() { return nullptr; }
  bool EnsureLoaded() { return true; }
  unsigned capabilities() { return ZAN_INVAR_CAP_TOP_TOOLBAR; }
  auto attach_ex() { return +[](const char*, int, int, int, const void*, void*) { return 1; }; }
  auto native_view() { return [](int) { return 0; }; }
  auto detach() { return [](int) {}; }
};
struct ZanOverlayWidget {
  static bool ReclaimHiddenFor(ZanInvarLoader*) { return false; }
};
void SyncRemoteLayer(auto...) {}
bool AttachInvarNativeViewPlatform(auto...) { return true; }
void DetachInvarNativeViewPlatform(auto...) {}
int RegisterWinRemoteFallbackCallback(auto) { return 0; }
struct ZanInvarTopToolbar {
  base::WeakFactory<ZanInvarTopToolbar> weak_{this};
  base::WeakFactory<ZanInvarTopToolbar> alive_weak_{this};
  std::shared_ptr<WinFrame> browser_ = std::make_shared<WinFrame>();
  ZanInvarTopToolbar *sidebar_ = this, *host_ = this;
  struct Loader {
    ZanInvarLoader* value = nullptr;
    void operator=(ZanInvarLoader* v) { value = v; }
    operator ZanInvarLoader*() const { return value; }
    ZanInvarLoader* operator->() const { return value; }
    ZanInvarLoader* get() const { return value; }
  } loader_;
  ToolbarInsets insets_;
  ToolbarDragRects drag_;
  std::string last_;
  int remote_fallback_sub_ = 0;
  void OnWinRemoteFallback() {}
  int surface_ = -1, state_ = 0, anchor_ = 0, snapshot_syncs = 0;
  auto* GetWidget() { return browser_.get(); }
  bool IsAttached() const { return true; }
  void Sync() {}
  void Push() {}
  void SetVisible(bool) {}
  void ScheduleCoalescedSnapshot() { ++snapshot_syncs; }
  void CloseTopToolbarPopups(int) {}
  int InitialToolbarSnapshot() { return 0; }
  int ToolbarSnapshot(int) { return 0; }
  static void Invoke(void*, uint64_t, const char*, uint32_t, const char*, uint32_t) {}
  static void DragRects(void*, const ZanInvarRect*, uint32_t) {}
""" + extract_braced(source, "bool mounted() const") + prepare + frame + r"""
};
}

int main() {
  zan::ZanInvarTopToolbar bar;
  auto& frame = *bar.browser_;
  auto* queue = base::SequencedTaskRunner::GetCurrentDefault();
  assert(bar.Prepare(true, true, false, {}));
  queue->Drain();
  assert(frame.nc_invalidates == 1 && frame.frame_invalidates == 1 && bar.snapshot_syncs == 1);
  assert(!bar.Prepare(true, false, false, {}));
  queue->Drain();
  assert(frame.nc_invalidates == 2 && frame.frame_invalidates == 2 && bar.snapshot_syncs == 2);
}
""", "top_toolbar_frame_win")
