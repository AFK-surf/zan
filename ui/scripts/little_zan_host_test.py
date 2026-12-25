#!/usr/bin/env python3
"""Compile the Little Zan keyboard, slot retry and cold/warm selection paths."""
from cpp_host_harness import REPO_ROOT, ZAN_DIR, compile_and_run, extract_slice

host = (ZAN_DIR / "zan_little_zan.cc").read_text()
win_view = (ZAN_DIR / "zan_invar_view_win.cc").read_text()
remote_input_cc = (ZAN_DIR / "zan_remote_input_view_win.cc").read_text()
assert "SetInvarChildTopResizePassthroughDip(NativeBar(), kLittleZanTopResizeDip);" in host, \
    "LittleZan::Init must wire SetInvarChildTopResizePassthroughDip on Windows"
remote_does_intersect = extract_slice(
    remote_input_cc,
    "bool ZanRemoteInputViewWin::DoesIntersectRect(",
    "bool ZanRemoteInputViewWin::OnMousePressed(",
)
frame_hit = extract_slice(
    host,
    "  int GetNonClientComponent(const gfx::Point& point) const override {",
    " private:\n  void RefreshBackdrop()",
).replace(" override", "")
win_subclass = extract_slice(
    win_view,
    "struct ChildInputConfig {",
    "void PositionChildHwnd(views::NativeViewHost* host,",
)
win_passthrough = extract_slice(
    win_view,
    "void SetInvarChildTopResizePassthroughDip(",
    "bool AttachInvarNativeViewPlatform(",
)
keyboard = extract_slice(host, "  content::KeyboardEventProcessingResult PreHandleKeyboardEvent(",
                         "  content::WebContents* OpenURLFromTab(").replace(" override", "")
unhandled = extract_slice(host, "  void RunUnhandledKey(", "  static void Invoke(").replace("LittleZan::", "Host::").replace("static_cast<LittleZan*>", "static_cast<Host*>")
kind = extract_slice(host, 'constexpr char kBarKind[]', 'ZanInvarLoader* LoaderFor(')
retry = extract_slice(host, '    do {\n      surface_ = owner_->attach_ex()', '    SetTitle(')
reclaim = extract_slice(host, '  bool ReclaimBarSlot()', '  uint64_t SurfaceKey()')
media = extract_slice(host, "  void RequestMediaAccessPermission(", "  void OnStoreChanged(").replace(" override", "")
bounds_anchor = extract_slice(host, "  void OnWidgetBoundsChanged(", "  void OnWidgetActivationChanged(").replace(" override", "")
activation = extract_slice(host, "  void OnWidgetActivationChanged(", "  void OnWidgetDestroying(").replace(" override", "")
patch = (REPO_ROOT / "engine/patches/0001-startup-and-crash.patch").read_text()
startup = "\n".join(line[1:] for line in patch.splitlines() if line.startswith("+"))
route = extract_slice(startup, "  if (!tabs.empty() && !is_incognito_or_guest", "#endif")
skip = extract_slice(startup, "  if (result.launch_result == LaunchResult::kWithGivenUrls", "#endif")

compile_and_run(r'''
#include <cassert>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>
#include <functional>
#include <memory>
#include <utility>
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
using zan::kLittleZanInvalidDisplayId;
using zan::LittleZanEscapeAction;
using zan::LittleZanEscapeActionFor;
using zan::LittleZanFullscreenDisplayId;
using zan::LittleZanUnhandledKey;
using zan::LittleZanUnhandledKeyFor;
#define BUILDFLAG(x) (IS_MAC_MODE)
#ifndef IS_MAC_MODE
#define IS_MAC_MODE 0
#endif
#define FROM_HERE 0
namespace base {
struct FilePath {
  std::string value;
};
template <typename T>
struct scoped_refptr {
  T* ptr = nullptr;
  scoped_refptr() = default;
  explicit scoped_refptr(T* p) : ptr(p) {}
  explicit operator bool() const { return ptr != nullptr; }
  T* operator->() const { return ptr; }
  T* get() const { return ptr; }
};
template <typename T>
struct WeakPtr {
  T* ptr = nullptr;
  std::shared_ptr<bool> alive;
  explicit operator bool() const { return ptr && alive && *alive; }
  T* operator->() const { return ptr; }
};
template <typename T>
struct WeakPtrFactory {
  T* ptr;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  explicit WeakPtrFactory(T* p) : ptr(p) {}
  WeakPtr<T> GetWeakPtr() { return {ptr, alive}; }
  void InvalidateWeakPtrs() { *alive = false; }
};
template <typename MemFn, typename Weak, typename... Args>
std::function<void()> BindOnce(MemFn fn, Weak weak, Args... args) {
  return [fn, weak, args...]() {
    if (weak) (weak.ptr->*fn)(args...);
  };
}
struct SequencedTaskRunner {
  std::deque<std::function<void()>> queue;
  static SequencedTaskRunner* GetCurrentDefault() {
    static SequencedTaskRunner inst;
    return &inst;
  }
  void PostTask(int, std::function<void()> cb) { queue.push_back(std::move(cb)); }
  void RunAll() {
    while (!queue.empty()) {
      auto fn = std::move(queue.front());
      queue.pop_front();
      fn();
    }
  }
};
}
namespace gfx { struct Rect {}; }
namespace views { struct Widget {}; }
namespace url { struct Origin {}; }
using base::scoped_refptr;
namespace prefs {
inline constexpr char kFullscreenAllowed[] = "fullscreen.allowed";
}
struct FakePrefs {
  bool fullscreen_allowed = true;
  bool GetBoolean(const char*) const { return fullscreen_allowed; }
};
struct Profile {
  FakePrefs prefs;
  FakePrefs* GetPrefs() { return &prefs; }
};
namespace display {
inline constexpr int64_t kInvalidDisplayId = -1;
struct Display {
  int64_t display_id = 10;
  int64_t id() const { return display_id; }
};
struct Screen {
  int64_t current_display_id = 10;
  std::vector<int64_t> online_displays{10, 42};
  static Screen* Get() {
    static Screen inst;
    return &inst;
  }
  Display GetDisplayNearestWindow(void*) const { return Display{current_display_id}; }
  bool GetDisplayWithDisplayId(int64_t id, Display* out) const {
    for (int64_t d : online_displays) {
      if (d == id) {
        if (out) *out = Display{d};
        return true;
      }
    }
    return false;
  }
};
}
namespace blink {
enum class PermissionType { WINDOW_MANAGEMENT };
}
namespace blink::mojom {
enum class PermissionStatus { GRANTED, DENIED };
enum class DisplayMode { kBrowser, kFullscreen };
struct StreamDevicesSet {};
enum class MediaStreamRequestResult { OK, INVALID_STATE };
enum class MediaStreamType { DEVICE_AUDIO_CAPTURE, DEVICE_VIDEO_CAPTURE };
struct FullscreenOptions {
  int64_t display_id = -1;
};
struct FileChooserParams {};
}
namespace content {
struct PermissionDescriptorUtil {
  static blink::PermissionType CreatePermissionDescriptorForPermissionType(
      blink::PermissionType t) {
    return t;
  }
};
struct RenderFrameHost;
struct PermissionController {
  blink::mojom::PermissionStatus window_management =
      blink::mojom::PermissionStatus::DENIED;
  blink::mojom::PermissionStatus GetPermissionStatusForCurrentDocument(
      blink::PermissionType,
      RenderFrameHost*) {
    return window_management;
  }
};
struct BrowserContext {
  PermissionController permissions;
  PermissionController* GetPermissionController() { return &permissions; }
};
struct FileSelectListener {
  int canceled = 0;
  void FileSelectionCanceled() { ++canceled; }
};
enum class PictureInPictureResult { kSuccess, kNotSupported };
struct WebContents {
  int exit_fullscreen_calls = 0;
  int notify_prefs_calls = 0;
  std::function<void()> on_exit_fullscreen;
  void ExitFullscreen(bool) {
    ++exit_fullscreen_calls;
    if (on_exit_fullscreen) on_exit_fullscreen();
  }
  void NotifyPreferencesChanged() { ++notify_prefs_calls; }
  static WebContents* FromRenderFrameHost(RenderFrameHost* rfh);
};
struct RenderFrameHost {
  WebContents* owner = nullptr;
  bool active = true;
  BrowserContext* browser_context = nullptr;
  bool IsActive() const { return active; }
  BrowserContext* GetBrowserContext() const { return browser_context; }
};
WebContents* WebContents::FromRenderFrameHost(RenderFrameHost* rfh) {
  return rfh ? rfh->owner : nullptr;
}
struct MediaStreamRequest {};
struct MediaResponseCallback {
  std::function<void(blink::mojom::StreamDevicesSet,
                     blink::mojom::MediaStreamRequestResult,
                     void*)> fn;
  void Run(blink::mojom::StreamDevicesSet s,
           blink::mojom::MediaStreamRequestResult r,
           void* ui) && {
    fn(s, r, ui);
  }
};
enum class KeyboardEventProcessingResult { NOT_HANDLED, HANDLED };
}
struct FileSelectHelper {
  static inline int run_calls = 0;
  static inline int enum_calls = 0;
  static void RunFileChooser(content::RenderFrameHost*,
                             scoped_refptr<content::FileSelectListener>,
                             const blink::mojom::FileChooserParams&) {
    ++run_calls;
  }
  static void EnumerateDirectory(content::WebContents*,
                                 scoped_refptr<content::FileSelectListener>,
                                 const base::FilePath&) {
    ++enum_calls;
  }
};
struct PictureInPictureWindowManager {
  int enter_calls = 0;
  int exit_calls = 0;
  static PictureInPictureWindowManager* GetInstance() {
    static PictureInPictureWindowManager inst;
    return &inst;
  }
  content::PictureInPictureResult EnterVideoPictureInPicture(
      content::WebContents*) {
    ++enter_calls;
    return content::PictureInPictureResult::kSuccess;
  }
  bool ExitPictureInPicture() {
    ++exit_calls;
    return true;
  }
};
namespace permissions {
struct PermissionRequestManager {
  int anchor_updates = 0;
  void UpdateAnchor() { ++anchor_updates; }
  static PermissionRequestManager* instance;
  static content::WebContents* expected_wc;
  static PermissionRequestManager* FromWebContents(content::WebContents* wc) {
    return wc == expected_wc ? instance : nullptr;
  }
};
PermissionRequestManager* PermissionRequestManager::instance = nullptr;
content::WebContents* PermissionRequestManager::expected_wc = nullptr;
}
struct MediaCaptureDevicesDispatcher {
  int processed = 0;
  int checked = 0;
  bool check_result = true;
  static MediaCaptureDevicesDispatcher* GetInstance() {
    static MediaCaptureDevicesDispatcher inst;
    return &inst;
  }
  void ProcessMediaAccessRequest(content::WebContents*,
                                 const content::MediaStreamRequest&,
                                 content::MediaResponseCallback cb) {
    ++processed;
    std::move(cb).Run(blink::mojom::StreamDevicesSet(),
                      blink::mojom::MediaStreamRequestResult::OK, nullptr);
  }
  bool CheckMediaAccessPermission(content::RenderFrameHost*,
                                  const url::Origin&,
                                  blink::mojom::MediaStreamType) {
    ++checked;
    return check_result;
  }
};
namespace blink { struct WebInputEvent { enum class Type { kRawKeyDown, kKeyUp }; }; }
using Type = blink::WebInputEvent::Type;
namespace input {
struct NativeWebKeyboardEvent {
  int code, mods;
  Type type = Type::kRawKeyDown;
  Type GetType() const { return type; }
  int key_code() const { return code; }
  int modifiers() const { return mods; }
};
}
using Event = input::NativeWebKeyboardEvent;
namespace ui {
constexpr int VKEY_ESCAPE = 27, EF_NONE = 0, EF_SHIFT_DOWN = 1, EF_CONTROL_DOWN = 2, EF_COMMAND_DOWN = 8;
constexpr int VKEY_C = 0x43, VKEY_L = 0x4C, VKEY_O = 0x4F, VKEY_W = 0x57, VKEY_R = 0x52, VKEY_0 = 0x30;
constexpr int VKEY_OEM_PLUS = 0xBB, VKEY_OEM_MINUS = 0xBD, VKEY_OEM_4 = 0xDB, VKEY_OEM_6 = 0xDD;
struct Accelerator : Event {
  Accelerator(int c, int m) : Event{c, m} {}
};
Event GetAcceleratorFromNativeWebKeyboardEvent(Event event) { return event; }
}
constexpr int kCommand = BUILDFLAG(IS_MAC) ? ui::EF_COMMAND_DOWN : ui::EF_CONTROL_DOWN;
struct Window {
  Window* GetFocusManager() { return this; }
  bool HasPriorityHandler(Event key) {
    return (key.code == 'O' && key.mods == 2) ||
           (key.code == 'R' && (key.mods == 2 || key.mods == 3));
  }
  bool ProcessAccelerator(Event) { ++commands; return true; }
  int commands = 0;
  bool maximized = false;
  bool minimized = false;
  bool active = true;
  bool closed = false;
  bool fullscreen = false;
  bool async_fullscreen = false;
  int set_fullscreen_calls = 0;
  int restore_calls = 0;
  int show_calls = 0;
  int activate_calls = 0;
  int64_t last_display_id = -1;
  bool IsMaximized() const { return maximized; }
  bool IsMinimized() const { return minimized; }
  bool IsActive() const { return active; }
  bool IsClosed() const { return closed; }
  bool IsFullscreen() const { return fullscreen; }
  void* GetNativeWindow() { return this; }
  void Restore() { ++restore_calls; minimized = false; }
  void Show() { ++show_calls; }
  void Activate() { ++activate_calls; active = true; }
  void SetFullscreen(bool fs, int64_t display_id = -1) {
    ++set_fullscreen_calls;
    last_display_id = display_id;
    if (!async_fullscreen) {
      fullscreen = fs;
      if (fs && display_id != display::kInvalidDisplayId) {
        display::Screen::Get()->current_display_id = display_id;
      }
    }
  }
};
struct StubUnhandledKeyboardEventHandler {
  int calls = 0;
  int last_code = 0;
  int last_mods = 0;
  Window* last_focus = nullptr;
  bool HandleKeyboardEvent(const Event& event, Window* focus) {
    ++calls;
    last_code = event.code;
    last_mods = event.mods;
    last_focus = focus;
    return event.type == Type::kRawKeyDown && event.code == 'A' && event.mods == 2;
  }
};
int slots;
struct ZanContextMenuWidget {
  static bool ReclaimOneWarmMenu() { if (slots != 3) return false; --slots; return true; }
};
struct Host;
Host* overlay_owner;
struct ZanOverlayWidget {
  static bool ReclaimHiddenFor(Host* owner) {
    if (owner != overlay_owner || slots != 2) return false;
    --slots;
    return true;
  }
};
struct ZanToastWidget {
  static bool ReclaimOneToast() { if (slots != 1) return false; --slots; return true; }
};
''' + kind + r'''
struct Host {
  Host* owner_ = this;
  Host* peers = this;
  Host* LoaderFor(std::string_view) const { return peers; }
''' + reclaim + r'''
  Window window;
  Window* widget_ = &window;
  Profile profile_storage_;
  Profile* profile_ = &profile_storage_;
  StubUnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  std::unique_ptr<content::WebContents> contents_ = std::make_unique<content::WebContents>();
  bool before_unload_ = false;
  bool menu_open_ = false;
  bool url_edit_open_ = false;
  bool OverlayOpen() const { return menu_open_ || url_edit_open_; }
  int menu_close_seq_ = 0, pushes = 0, closes = 0, attempts = 0;
  int surface_ = -1, kHost = 0, succeed_on = 4;
  bool maximized_ = false, active_ = true;
  zan::LittleZanFullscreenState fullscreen_;
  bool in_fullscreen_sync_ = false;
  int layouts = 0, omnibox_stops = 0;
  int last_accel_code = 0, last_accel_mods = 0;
  base::WeakPtrFactory<Host> weak_{this};
  // (as the host's Push tells the bar the window's state)
  void Push() { ++pushes; maximized_ = widget_->IsMaximized(); }
  void Layout() { ++layouts; }
  void StopOmnibox() { ++omnibox_stops; }
  bool AcceleratorPressed(Event e) {
    ++closes;
    last_accel_code = e.code;
    last_accel_mods = e.mods;
    return true;
  }
''' + unhandled + r'''
  auto attach_ex() {
    return [this](const char* name, unsigned len, int clear, int flags, int*, Host* owner) {
      assert(std::string_view(name, len) == "little_zan_bar" && clear == 1);
      assert(owner == this && flags == 0);
      return ++attempts == succeed_on ? 10 : -1;
    };
  }
  uint64_t mount_gen_ = 0;
  bool Mount() {
''' + retry + r'''
    return true;
  }
''' + keyboard + r'''
''' + media + r'''
''' + bounds_anchor + r'''
''' + activation + r'''
};
namespace chrome::startup { enum class IsProcessStartup { kYes, kNo }; }
using Startup = chrome::startup::IsProcessStartup;
namespace headless { bool ShouldProcessHeadlessCommands() { return false; } }
enum class LaunchResult { kNormally, kWithGivenUrls };
using Tabs = std::vector<int>;
struct Result { Tabs tabs; LaunchResult launch_result; };
struct Provider {
  Tabs prefs;
  Tabs GetPreferencesTabs(int, int) const { return prefs; }
};
bool IsKioskModeEnabled() { return false; }
namespace zan {
bool RouteLittleZanExternalLinks(int, Tabs& tabs, int enabled) {
  if (!enabled) return false;
  std::erase(tabs, 1);
  return true;
}
}
Result Select(Tabs tabs, Startup process_startup, Provider provider,
              int enabled = 1, bool is_incognito_or_guest = false, bool is_post_crash_launch = false) {
  int profile_ = 0;
  const int* command_line_ = &enabled;
  auto launch_result = tabs.empty() ? LaunchResult::kNormally : LaunchResult::kWithGivenUrls;
''' + route + r'''
  return {tabs, launch_result};
}
bool opens_browser;
void Launch(Result result) {
  auto& tabs = result.tabs;
  opens_browser = false;
''' + skip + r'''
  opens_browser = true;
}
int main() {
  Host host;
  overlay_owner = &host;
  slots = 3;
  assert(host.Mount() && slots == 0 && host.attempts == 4);
  Host exhausted;
  assert(!exhausted.Mount() && exhausted.attempts == 1);
  Host warm;
  warm.succeed_on = 1;
  slots = 3;
  assert(warm.Mount() && slots == 3);
  Host isolated;
  isolated.peers = &warm;
  assert(!isolated.Mount() && slots == 3 && isolated.attempts == 1);
  slots = 2;
  assert(!isolated.Mount() && slots == 2 && isolated.attempts == 2);
  overlay_owner = &isolated;
  isolated.succeed_on = 4;
  assert(isolated.Mount() && slots == 1 && isolated.attempts == 4);
  using K = content::KeyboardEventProcessingResult;
  Event f1{0x70, 0};
  assert(host.PreHandleKeyboardEvent(nullptr, f1) == K::NOT_HANDLED);
  assert(!host.HandleKeyboardEvent(nullptr, f1));
  assert(host.unhandled_keyboard_event_handler_.calls == 1 &&
         host.unhandled_keyboard_event_handler_.last_code == 0x70 &&
         host.unhandled_keyboard_event_handler_.last_focus == &host.window);
  // Unhandled edit shortcuts (e.g. Cmd+A in a web input) must reach
  // UnhandledKeyboardEventHandler so macOS redispatches them to NSApp.mainMenu.
  Event cmd_a{'A', 2};
  assert(host.PreHandleKeyboardEvent(nullptr, cmd_a) == K::NOT_HANDLED);
  assert(host.HandleKeyboardEvent(nullptr, cmd_a));
  assert(host.unhandled_keyboard_event_handler_.calls == 2 &&
         host.unhandled_keyboard_event_handler_.last_code == 'A' &&
         host.unhandled_keyboard_event_handler_.last_mods == 2 &&
         host.closes == 0);
  Event escape{27, 0};
  assert(host.PreHandleKeyboardEvent(nullptr, escape) == K::NOT_HANDLED);
  assert(host.closes == 0);
  assert(host.HandleKeyboardEvent(nullptr, escape) && host.closes == 1);
  assert(host.unhandled_keyboard_event_handler_.calls == 2);
  assert(!host.HandleKeyboardEvent(nullptr, Event{27, 0, Type::kKeyUp}));
  assert(host.unhandled_keyboard_event_handler_.calls == 3);
  host.menu_open_ = true;
  assert(host.PreHandleKeyboardEvent(nullptr, escape) == K::HANDLED);
  assert(host.menu_close_seq_ == 1 && host.pushes == 1 && host.closes == 1);
  assert(!host.HandleKeyboardEvent(nullptr, escape));
  assert(host.closes == 1);
  host.menu_open_ = false;
  host.url_edit_open_ = true;
  assert(host.PreHandleKeyboardEvent(nullptr, escape) == K::HANDLED);
  assert(host.menu_close_seq_ == 2 && host.pushes == 2 && host.closes == 1);
  assert(!host.HandleKeyboardEvent(nullptr, escape));
  assert(host.closes == 1);
  host.url_edit_open_ = false;
  assert(host.PreHandleKeyboardEvent(nullptr, Event{27, 1}) == K::NOT_HANDLED);
  assert(host.PreHandleKeyboardEvent(nullptr, Event{'O', 2}) == K::HANDLED);
  assert(host.window.commands == 1);
  assert(host.PreHandleKeyboardEvent(nullptr, Event{'R', 2}) == K::HANDLED);
  assert(host.PreHandleKeyboardEvent(nullptr, Event{'R', 3}) == K::HANDLED);
  assert(host.window.commands == 3);
  Provider prefs{{8, 9}};
  Launch(Select({1}, Startup::kYes, Provider{}));
  assert(!opens_browser);
  Launch(Select({1}, Startup::kNo, prefs));
  assert(!opens_browser);
  Launch(Select({}, Startup::kYes, Provider{}));
  assert(opens_browser);
  auto cold = Select({1}, Startup::kYes, prefs);
  assert(cold.tabs == prefs.prefs);
  Launch(cold);
  assert(opens_browser);
  assert(Select({1,2}, Startup::kYes, prefs).tabs == Tabs{2});
  assert(Select({1}, Startup::kYes, prefs, 0).tabs == Tabs{1});
  assert(Select({1}, Startup::kYes, prefs, 1, true).tabs == Tabs{1});
  auto* dispatcher = MediaCaptureDevicesDispatcher::GetInstance();
  blink::mojom::MediaStreamRequestResult media_result =
      blink::mojom::MediaStreamRequestResult::INVALID_STATE;
  host.RequestMediaAccessPermission(
      host.contents_.get(), content::MediaStreamRequest{},
      content::MediaResponseCallback{[&](blink::mojom::StreamDevicesSet,
          blink::mojom::MediaStreamRequestResult r, void*) { media_result = r; }});
  assert(dispatcher->processed == 1 &&
         media_result == blink::mojom::MediaStreamRequestResult::OK);
  host.before_unload_ = true;
  media_result = blink::mojom::MediaStreamRequestResult::OK;
  host.RequestMediaAccessPermission(
      host.contents_.get(), content::MediaStreamRequest{},
      content::MediaResponseCallback{[&](blink::mojom::StreamDevicesSet,
          blink::mojom::MediaStreamRequestResult r, void*) { media_result = r; }});
  assert(dispatcher->processed == 1 &&
         media_result == blink::mojom::MediaStreamRequestResult::INVALID_STATE);
  host.before_unload_ = false;
  content::WebContents other_wc;
  media_result = blink::mojom::MediaStreamRequestResult::OK;
  host.RequestMediaAccessPermission(
      &other_wc, content::MediaStreamRequest{},
      content::MediaResponseCallback{[&](blink::mojom::StreamDevicesSet,
          blink::mojom::MediaStreamRequestResult r, void*) { media_result = r; }});
  assert(dispatcher->processed == 1 &&
         media_result == blink::mojom::MediaStreamRequestResult::INVALID_STATE);
  assert(host.CheckMediaAccessPermission(
             nullptr, url::Origin{},
             blink::mojom::MediaStreamType::DEVICE_VIDEO_CAPTURE) &&
         dispatcher->checked == 1);
  permissions::PermissionRequestManager prm;
  permissions::PermissionRequestManager::instance = &prm;
  permissions::PermissionRequestManager::expected_wc = host.contents_.get();
  host.OnWidgetBoundsChanged(nullptr, gfx::Rect{});
  assert(prm.anchor_updates == 1);
  // Windows' window buttons: maximized or restored (by the bar's button, Win+Up
  // or a double click), the bar is told once; a move tells it nothing.
  int pushes = host.pushes;
  host.window.maximized = true;
  host.OnWidgetBoundsChanged(nullptr, gfx::Rect{});
  assert(host.pushes == pushes + 1 && host.maximized_);
  host.OnWidgetBoundsChanged(nullptr, gfx::Rect{});
  assert(host.pushes == pushes + 1);
  host.window.maximized = false;
  host.OnWidgetBoundsChanged(nullptr, gfx::Rect{});
  assert(host.pushes == pushes + 2 && !host.maximized_);
  // Active or not, the bar is told (its glyphs quieter): with no overlay open
  // too, and an open overlay is closed as the window loses the keys.
  pushes = host.pushes;
  host.OnWidgetActivationChanged(nullptr, false);
  assert(!host.active_ && host.pushes == pushes + 1 && host.menu_close_seq_ == 2);
  host.OnWidgetActivationChanged(nullptr, true);
  assert(host.active_ && host.pushes == pushes + 2 && host.layouts == 1);
  host.menu_open_ = true;
  host.OnWidgetActivationChanged(nullptr, false);
  assert(!host.active_ && host.pushes == pushes + 3 && host.menu_close_seq_ == 3 &&
         host.omnibox_stops == 1);
  host.menu_open_ = false;
  // Production LittleZan::UnhandledKey + RunUnhandledKey (Windows embed Win32 VK_*
  // and remote 1000+char codes): must consume handled shortcuts (return 1) and
  // dispatch the exact Accelerator while leaving editing keys / inactive windows alone.
  auto* runner = base::SequencedTaskRunner::GetCurrentDefault();
  auto run_unhandled = [&](uint32_t code, uint32_t mods) -> int32_t {
    int32_t consumed = Host::UnhandledKey(&host, code, mods);
    runner->RunAll();
    return consumed;
  };
  int base_closes = host.closes;
  assert(Host::UnhandledKey(nullptr, 0x57u, 2u) == 0 && runner->queue.empty());
  assert(run_unhandled(0x57u, 2u) == 1 && host.closes == base_closes + 1 &&
         host.last_accel_code == ui::VKEY_W && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x4Fu, 2u) == 1 && host.closes == base_closes + 2 &&
         host.last_accel_code == ui::VKEY_O && host.last_accel_mods == kCommand);
  assert(run_unhandled(0xDBu, 2u) == 1 && host.closes == base_closes + 3 &&
         host.last_accel_code == ui::VKEY_OEM_4 && host.last_accel_mods == kCommand);
  assert(run_unhandled(0xDDu, 2u) == 1 && host.closes == base_closes + 4 &&
         host.last_accel_code == ui::VKEY_OEM_6 && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x52u, 2u) == 1 && host.closes == base_closes + 5 &&
         host.last_accel_code == ui::VKEY_R && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x52u, 3u) == 1 && host.closes == base_closes + 6 &&
         host.last_accel_code == ui::VKEY_R &&
         host.last_accel_mods == (kCommand | ui::EF_SHIFT_DOWN));
  assert(run_unhandled(0x74u, 2u) == 1 && host.closes == base_closes + 7 &&
         host.last_accel_code == ui::VKEY_R &&
         host.last_accel_mods == (kCommand | ui::EF_SHIFT_DOWN));
  assert(run_unhandled(0x74u, 0u) == 1 && host.closes == base_closes + 8 &&
         host.last_accel_code == ui::VKEY_R && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x1Bu, 0u) == 1 && host.closes == base_closes + 9 &&
         host.last_accel_code == ui::VKEY_W && host.last_accel_mods == kCommand);
  // Remote 1000+char codes also dispatch cleanly.
  assert(run_unhandled(1119u, 2u) == 1 && host.closes == base_closes + 10 &&
         host.last_accel_code == ui::VKEY_W);
  assert(run_unhandled(1111u, 2u) == 1 && host.closes == base_closes + 11 &&
         host.last_accel_code == ui::VKEY_O);
  // New shortcuts via UnhandledKey: Copy URL, Focus URL, Alt+D, Alt+Left/Right, Zoom in/out/reset.
  assert(run_unhandled(0x43u, 3u) == 1 && host.closes == base_closes + 12 &&
         host.last_accel_code == ui::VKEY_C &&
         host.last_accel_mods == (kCommand | ui::EF_SHIFT_DOWN));
  assert(run_unhandled(0x4Cu, 2u) == 1 && host.closes == base_closes + 13 &&
         host.last_accel_code == ui::VKEY_L && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x44u, 4u) == 1 && host.closes == base_closes + 14 &&
         host.last_accel_code == ui::VKEY_L && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x25u, 4u) == 1 && host.closes == base_closes + 15 &&
         host.last_accel_code == ui::VKEY_OEM_4 && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x27u, 4u) == 1 && host.closes == base_closes + 16 &&
         host.last_accel_code == ui::VKEY_OEM_6 && host.last_accel_mods == kCommand);
  assert(run_unhandled(0xBBu, 2u) == 1 && host.closes == base_closes + 17 &&
         host.last_accel_code == ui::VKEY_OEM_PLUS && host.last_accel_mods == kCommand);
  assert(run_unhandled(0xBDu, 2u) == 1 && host.closes == base_closes + 18 &&
         host.last_accel_code == ui::VKEY_OEM_MINUS && host.last_accel_mods == kCommand);
  assert(run_unhandled(0x30u, 2u) == 1 && host.closes == base_closes + 19 &&
         host.last_accel_code == ui::VKEY_0 && host.last_accel_mods == kCommand);
  // Editing keys & Ctrl+Delete stay unconsumed (return 0, zero posted tasks).
  assert(run_unhandled('C', 2u) == 0 && run_unhandled('V', 2u) == 0 &&
         run_unhandled('Z', 2u) == 0 && run_unhandled(0x2Eu, 2u) == 0 &&
         host.closes == base_closes + 19);
  // Escape while menu/URL overlay is open stays unconsumed so the overlay closes first;
  // Ctrl+W / Ctrl+O still close/promote even while an overlay is open.
  host.url_edit_open_ = true;
  assert(run_unhandled(0x1Bu, 0u) == 0 && host.closes == base_closes + 19);
  assert(run_unhandled(0x57u, 2u) == 1 && host.closes == base_closes + 20);
  host.url_edit_open_ = false;
  // Inactive or closed window never consumes or dispatches.
  host.window.active = false;
  assert(run_unhandled(0x57u, 2u) == 0 && host.closes == base_closes + 20);
  host.window.active = true;
  host.window.closed = true;
  assert(run_unhandled(0x57u, 2u) == 0 && host.closes == base_closes + 20);
  host.window.closed = false;
  // Window deactivated after PostTask before RunAll must drop the queued task.
  assert(Host::UnhandledKey(&host, 0x57u, 2u) == 1 && runner->queue.size() == 1);
  host.window.active = false;
  runner->RunAll();
  assert(host.closes == base_closes + 20);
  host.window.active = true;

  // HTML5 tab fullscreen: CanEnterFullscreenModeForTab gate, WINDOW_MANAGEMENT
  // display permission & cross-display switching, Esc exits fullscreen without
  // closing, GetDisplayMode & ActivateContents, FileChooser & PiP.
  content::BrowserContext bc;
  content::RenderFrameHost rfh{host.contents_.get(), true, &bc};
  content::RenderFrameHost inactive_rfh{host.contents_.get(), false, &bc};
  content::RenderFrameHost foreign_rfh{&other_wc, true, &bc};
  host.contents_->on_exit_fullscreen = [&]() {
    host.ExitFullscreenModeForTab(host.contents_.get());
  };
  assert(host.CanEnterFullscreenModeForTab(&rfh));
  assert(!host.CanEnterFullscreenModeForTab(&inactive_rfh));
  assert(!host.CanEnterFullscreenModeForTab(&foreign_rfh));
  host.before_unload_ = true;
  assert(!host.CanEnterFullscreenModeForTab(&rfh));
  host.before_unload_ = false;
  host.profile_storage_.prefs.fullscreen_allowed = false;
  assert(!host.CanEnterFullscreenModeForTab(&rfh));
  host.profile_storage_.prefs.fullscreen_allowed = true;
  assert(host.GetDisplayMode(host.contents_.get()) ==
         blink::mojom::DisplayMode::kBrowser);
  blink::mojom::FullscreenOptions fs_opts;
  fs_opts.display_id = 42;
  // Foreign & inactive frames are rejected.
  host.EnterFullscreenModeForTab(&foreign_rfh, fs_opts);
  host.EnterFullscreenModeForTab(&inactive_rfh, fs_opts);
  assert(!host.IsFullscreenForTabOrPending(host.contents_.get()));
  // Without WINDOW_MANAGEMENT permission, display_id falls back to kInvalidDisplayId.
  display::Screen::Get()->current_display_id = 10;
  bc.permissions.window_management = blink::mojom::PermissionStatus::DENIED;
  host.menu_open_ = true;
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         !host.menu_open_ && host.window.fullscreen &&
         host.window.last_display_id == display::kInvalidDisplayId &&
         host.GetDisplayMode(host.contents_.get()) ==
             blink::mojom::DisplayMode::kFullscreen);
  // With WINDOW_MANAGEMENT permission, switching to display 42 calls SetFullscreen(true, 42).
  bc.permissions.window_management = blink::mojom::PermissionStatus::GRANTED;
  int fs_calls_before_switch = host.window.set_fullscreen_calls;
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.window.set_fullscreen_calls == fs_calls_before_switch + 1 &&
         host.window.last_display_id == 42 &&
         display::Screen::Get()->current_display_id == 42);
  // Same display 42 again does NOT re-enter OS fullscreen.
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.window.set_fullscreen_calls == fs_calls_before_switch + 1);
  // Pressing Escape in tab fullscreen exits fullscreen and does NOT close window.
  int closes_before_esc = host.closes;
  assert(host.PreHandleKeyboardEvent(nullptr, escape) == K::HANDLED);
  assert(!host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         !host.window.fullscreen && host.closes == closes_before_esc &&
         host.GetDisplayMode(host.contents_.get()) ==
             blink::mojom::DisplayMode::kBrowser);
  // Already OS-fullscreen on display 10 -> granted cross-display tab fullscreen
  // on display 42 -> repeated pending request deduplicated -> Esc restores
  // OS fullscreen back to display 10 and GetDisplayMode stays kFullscreen.
  host.window.fullscreen = true;
  display::Screen::Get()->current_display_id = 10;
  assert(host.GetDisplayMode(host.contents_.get()) ==
         blink::mojom::DisplayMode::kFullscreen);
  host.window.async_fullscreen = true;
  fs_calls_before_switch = host.window.set_fullscreen_calls;
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.window.set_fullscreen_calls == fs_calls_before_switch + 1 &&
         host.window.last_display_id == 42);
  // Still reporting display 10 while async switch is in flight: duplicate 42 is ignored.
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.window.set_fullscreen_calls == fs_calls_before_switch + 1);
  // Transition completes on display 42.
  host.window.async_fullscreen = false;
  display::Screen::Get()->current_display_id = 42;
  host.OnFullscreenTransitionComplete();
  // Esc exits tab fullscreen and restores OS fullscreen back to display 10.
  assert(host.PreHandleKeyboardEvent(nullptr, escape) == K::HANDLED);
  assert(!host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         host.window.fullscreen && host.window.last_display_id == 10 &&
         display::Screen::Get()->current_display_id == 10 &&
         host.GetDisplayMode(host.contents_.get()) ==
             blink::mojom::DisplayMode::kFullscreen);
  host.window.fullscreen = false;
  assert(host.GetDisplayMode(host.contents_.get()) ==
         blink::mojom::DisplayMode::kBrowser);
  // Offline requested display_id falls back to kInvalidDisplayId (current display).
  blink::mojom::FullscreenOptions offline_opts;
  offline_opts.display_id = 999;
  display::Screen::Get()->current_display_id = 10;
  host.EnterFullscreenModeForTab(&rfh, offline_opts);
  assert(host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         host.window.fullscreen &&
         host.window.last_display_id == display::kInvalidDisplayId);
  host.ExitFullscreenModeForTab(host.contents_.get());
  assert(!host.window.fullscreen);
  // OS fullscreen on display A (10) -> tab fullscreen switches to B (42) ->
  // A is unplugged -> Esc exits tab fullscreen WITHOUT calling SetFullscreen(true, 10),
  // staying OS-fullscreen on B with bar restored and GetDisplayMode == kFullscreen.
  host.window.fullscreen = true;
  display::Screen::Get()->current_display_id = 10;
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         display::Screen::Get()->current_display_id == 42);
  display::Screen::Get()->online_displays = {42};  // display 10 unplugged
  int fs_calls_before_unplugged_exit = host.window.set_fullscreen_calls;
  int layouts_before_unplugged_exit = host.layouts;
  host.ExitFullscreenModeForTab(host.contents_.get());
  assert(!host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         host.window.fullscreen &&
         host.window.set_fullscreen_calls == fs_calls_before_unplugged_exit &&
         host.layouts == layouts_before_unplugged_exit + 1 &&
         host.GetDisplayMode(host.contents_.get()) ==
             blink::mojom::DisplayMode::kFullscreen);
  display::Screen::Get()->online_displays = {10, 42};
  host.window.fullscreen = false;
  // ActivateContents restores minimized window and brings it to front (PiP back-to-tab).
  host.window.minimized = true;
  host.window.active = false;
  host.ActivateContents(&other_wc);
  assert(host.window.restore_calls == 0 && host.window.activate_calls == 0);
  host.ActivateContents(host.contents_.get());
  assert(host.window.restore_calls == 1 && host.window.show_calls == 1 &&
         host.window.activate_calls == 1 && !host.window.minimized &&
         host.window.active);
  // Unhandled Escape from bar while tab fullscreen also exits fullscreen, never closes.
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.IsFullscreenForTabOrPending(host.contents_.get()));
  assert(run_unhandled(0x1Bu, 0u) == 1 &&
         !host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         host.closes == closes_before_esc);
  // Async enter transition: intermediate bounds with !IsFullscreen does not false-exit;
  // failed transition_complete rolls back cleanly.
  host.window.async_fullscreen = true;
  host.EnterFullscreenModeForTab(&rfh, fs_opts);
  assert(host.IsFullscreenForTabOrPending(host.contents_.get()) &&
         !host.window.fullscreen);
  host.OnWidgetBoundsChanged(nullptr, gfx::Rect{});
  assert(host.IsFullscreenForTabOrPending(host.contents_.get()));
  host.OnFullscreenTransitionComplete();
  assert(!host.IsFullscreenForTabOrPending(host.contents_.get()));
  host.window.async_fullscreen = false;
  // FileChooser & EnumerateDirectory: valid vs foreign/before_unload.
  content::FileSelectListener listener;
  host.RunFileChooser(&rfh, scoped_refptr<content::FileSelectListener>(&listener),
                      blink::mojom::FileChooserParams{});
  assert(FileSelectHelper::run_calls == 1 && listener.canceled == 0);
  host.RunFileChooser(&foreign_rfh,
                      scoped_refptr<content::FileSelectListener>(&listener),
                      blink::mojom::FileChooserParams{});
  assert(FileSelectHelper::run_calls == 1 && listener.canceled == 1);
  host.EnumerateDirectory(host.contents_.get(),
                          scoped_refptr<content::FileSelectListener>(&listener),
                          base::FilePath{"/tmp"});
  assert(FileSelectHelper::enum_calls == 1 && listener.canceled == 1);
  host.before_unload_ = true;
  host.EnumerateDirectory(host.contents_.get(),
                          scoped_refptr<content::FileSelectListener>(&listener),
                          base::FilePath{"/tmp"});
  assert(FileSelectHelper::enum_calls == 1 && listener.canceled == 2);
  host.before_unload_ = false;
  // PiP: valid vs foreign/before_unload.
  auto* pip = PictureInPictureWindowManager::GetInstance();
  assert(host.EnterPictureInPicture(host.contents_.get()) ==
             content::PictureInPictureResult::kSuccess &&
         pip->enter_calls == 1);
  assert(host.EnterPictureInPicture(&other_wc) ==
             content::PictureInPictureResult::kNotSupported &&
         pip->enter_calls == 1);
  host.ExitPictureInPicture();
  assert(pip->exit_calls == 1);
}
''', "little_zan_host")
print("LITTLE_ZAN_HOST_PASS keyboard slot-pressure cold/warm startup window-state (Mock host)")

# Production probe for Windows LittleZanFrame::GetNonClientComponent +
# ZanInvarShortcutSubclassProc WM_NCHITTEST top-edge resize passthrough.
compile_and_run(r'''
#include <cassert>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace base {
template <typename T>
struct NoDestructor {
  T val;
  T& operator*() { return val; }
  T* operator->() { return &val; }
};
template <class Sig>
struct RepeatingCallback : std::function<Sig> {
  using std::function<Sig>::function;
  auto Run() const { return (*this)(); }
};
struct RepeatingClosure {
  std::function<void()> fn;
  explicit operator bool() const { return static_cast<bool>(fn); }
  void Run() const { fn(); }
};
struct TimeDelta {
  int64_t ms = 0;
  int64_t InMilliseconds() const { return ms; }
};
struct TimeTicks {
  int64_t ms = 0;
  static TimeTicks Now() { return TimeTicks{1000}; }
  TimeDelta operator-(const TimeTicks& o) const { return TimeDelta{ms - o.ms}; }
};
}  // namespace base

namespace gfx {
struct Point {
  int px = 0, py = 0;
  int x() const { return px; }
  int y() const { return py; }
};
}  // namespace gfx

using HWND = void*;
using UINT = unsigned int;
using UINT32 = uint32_t;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using LRESULT = intptr_t;
using UINT_PTR = uintptr_t;
using DWORD_PTR = uintptr_t;
using BOOL = int;
using SHORT = short;
#define CALLBACK
#define GET_POINTERID_WPARAM(w) ((w) & 0xffff)

struct RECT { long left, top, right, bottom; };
struct POINT { long x, y; };

constexpr UINT WM_NCDESTROY = 0x0082;
constexpr UINT WM_NCHITTEST = 0x0084;
constexpr UINT WM_MOUSEACTIVATE = 0x0021;
constexpr UINT WM_SETFOCUS = 0x0007;
constexpr UINT WM_KILLFOCUS = 0x0008;
constexpr UINT WM_KEYDOWN = 0x0100;
constexpr UINT WM_KEYUP = 0x0101;
constexpr UINT WM_SYSKEYDOWN = 0x0104;
constexpr UINT WM_SYSKEYUP = 0x0105;
constexpr UINT WM_SYSCHAR = 0x0106;
constexpr UINT WM_LBUTTONDOWN = 0x0201;
constexpr UINT WM_RBUTTONDOWN = 0x0204;
constexpr UINT WM_MBUTTONDOWN = 0x0207;
constexpr UINT WM_XBUTTONDOWN = 0x020B;
constexpr UINT WM_CANCELMODE = 0x001F;
constexpr UINT WM_POINTERDOWN = 0x0246;
constexpr UINT WM_POINTERUP = 0x0247;
constexpr UINT WM_POINTERCAPTURECHANGED = 0x024C;
constexpr LRESULT MA_ACTIVATE = 1;
constexpr LRESULT MA_ACTIVATEANDEAT = 2;
constexpr int HTTRANSPARENT = -1;
constexpr int HTNOWHERE = 0;
constexpr int HTCLIENT = 1;
constexpr int HTCAPTION = 2;
constexpr int HTTOP = 12;
constexpr int HTTOPLEFT = 13;
constexpr int HTTOPRIGHT = 14;
constexpr UINT GA_ROOT = 2;
constexpr int GWL_STYLE = -16;
constexpr long WS_THICKFRAME = 0x00040000L;
constexpr int VK_CONTROL = 0x11;
constexpr int VK_MENU = 0x12;
constexpr int VK_SHIFT = 0x10;

static HWND g_root_hwnd = reinterpret_cast<HWND>(0x1000);
static UINT g_dpi = 96;
static int g_client_width = 1080;
static int g_root_origin_x = 100;
static int g_root_origin_y = 200;
static bool g_zoomed = false;
static long g_style = WS_THICKFRAME;

inline int GET_X_LPARAM(LPARAM lp) {
  return static_cast<int>(static_cast<short>(lp & 0xffff));
}
inline int GET_Y_LPARAM(LPARAM lp) {
  return static_cast<int>(static_cast<short>((lp >> 16) & 0xffff));
}
inline LPARAM MakePointLParam(int x, int y) {
  return static_cast<LPARAM>((static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16) |
                             static_cast<uint16_t>(x));
}
HWND GetAncestor(HWND, UINT) { return g_root_hwnd; }
HWND GetParent(HWND) { return g_root_hwnd; }
BOOL IsWindow(HWND h) { return h != nullptr; }
BOOL IsChild(HWND, HWND) { return 0; }
BOOL ScreenToClient(HWND, POINT* pt) {
  pt->x -= g_root_origin_x;
  pt->y -= g_root_origin_y;
  return 1;
}
BOOL GetClientRect(HWND, RECT* r) {
  *r = {0, 0, g_client_width, 760};
  return 1;
}
UINT GetDpiForWindow(HWND) { return g_dpi; }
int MulDiv(int n, int num, int den) {
  return (n * num + den / 2) / den;
}
BOOL IsZoomed(HWND) { return g_zoomed ? 1 : 0; }
long GetWindowLongW(HWND, int) { return g_style; }
SHORT GetKeyState(int) { return 0; }
LRESULT SendMessageW(HWND, UINT, WPARAM, LPARAM) { return 0; }
using SUBCLASSPROC = LRESULT (*)(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
BOOL RemoveWindowSubclass(HWND, SUBCLASSPROC, UINT_PTR) { return 1; }
LRESULT DefSubclassProc(HWND, UINT, WPARAM, LPARAM) { return HTCLIENT; }

struct HWND__;

namespace zan {
inline constexpr uintptr_t kWinRemoteHandleMask = uintptr_t{0x5A414E52u} << 32;
class WinNativeSurfaceHandle {
 public:
  static WinNativeSurfaceHandle FromRaw(void* raw) {
    return WinNativeSurfaceHandle(raw);
  }
  bool is_null() const { return raw_ == nullptr; }
  bool is_remote() const {
    const uintptr_t bits = reinterpret_cast<uintptr_t>(raw_);
    return (bits & (uintptr_t{0xFFFFFFFFu} << 32)) == kWinRemoteHandleMask &&
           (bits & 0xFFFFFFFFu) != 0u;
  }
  int32_t remote_surface_id() const {
    return is_remote()
               ? static_cast<int32_t>(reinterpret_cast<uintptr_t>(raw_) & 0xFFFFFFFFu)
               : 0;
  }
  void* local_raw_handle() const { return (is_null() || is_remote()) ? nullptr : raw_; }
  ::HWND__* local_hwnd() const { return static_cast<::HWND__*>(local_raw_handle()); }
 private:
  explicit WinNativeSurfaceHandle(void* raw) : raw_(raw) {}
  void* raw_ = nullptr;
};
inline void* MakeWinRemoteNativeHandle(int32_t sid) {
  return sid > 0 ? reinterpret_cast<void*>(kWinRemoteHandleMask |
                                           static_cast<uintptr_t>(static_cast<uint32_t>(sid)))
                 : nullptr;
}
inline bool IsWinRemoteNativeHandle(const void* handle) {
  const uintptr_t bits = reinterpret_cast<uintptr_t>(handle);
  return (bits & (uintptr_t{0xFFFFFFFFu} << 32)) == kWinRemoteHandleMask &&
         (bits & 0xFFFFFFFFu) != 0u;
}
inline int32_t WinRemoteSurfaceIdFromHandle(const void* handle) {
  return IsWinRemoteNativeHandle(handle)
             ? static_cast<int32_t>(reinterpret_cast<uintptr_t>(handle) & 0xFFFFFFFFu)
             : 0;
}
static int32_t g_last_remote_sid = 0;
static int g_last_remote_dip = -1;
void SetWinRemoteTopResizePassthroughDip(int32_t sid, int dip) {
  g_last_remote_sid = sid;
  g_last_remote_dip = dip;
}
struct ZanWinVsyncPump {
  static ZanWinVsyncPump* Get() {
    static ZanWinVsyncPump p;
    return &p;
  }
  void Kick(uint64_t) {}
};
bool InvarNativeViewHasFocusPlatform(void*) { return false; }

''' + win_subclass + "\n" + win_passthrough + r'''

struct DesktopWindowTreeHostWin {
  bool maximized = false;
  bool fullscreen = false;
  bool bar_hidden_for_fullscreen_ = false;
  int fallback_calls = 0;
  HWND GetHWND() const { return g_root_hwnd; }
  bool IsMaximized() const { return maximized; }
  bool IsFullscreen() const { return fullscreen; }
  int GetNonClientComponent(const gfx::Point&) const {
    const_cast<DesktopWindowTreeHostWin*>(this)->fallback_calls++;
    return HTCLIENT;
  }
};

struct FrameProbe : DesktopWindowTreeHostWin {
''' + frame_hit + r'''
};
}  // namespace zan

int main() {
  using namespace zan;
  FrameProbe frame;
  // 100% DPI (top=5, corner=16, bar=41)
  g_dpi = 96;
  g_client_width = 1080;
  g_style = WS_THICKFRAME;
  assert(frame.GetNonClientComponent({0, 0}) == HTTOPLEFT);
  assert(frame.GetNonClientComponent({15, 4}) == HTTOPLEFT);
  assert(frame.GetNonClientComponent({16, 4}) == HTTOP);
  assert(frame.GetNonClientComponent({540, 0}) == HTTOP);
  assert(frame.GetNonClientComponent({1063, 4}) == HTTOP);
  assert(frame.GetNonClientComponent({1064, 4}) == HTTOPRIGHT);
  assert(frame.GetNonClientComponent({1079, 0}) == HTTOPRIGHT);
  assert(frame.GetNonClientComponent({540, 5}) == HTCAPTION);
  assert(frame.GetNonClientComponent({540, 40}) == HTCAPTION);
  assert(frame.GetNonClientComponent({540, 41}) == HTCLIENT && frame.fallback_calls == 1);

  // 150% DPI (top=8, corner=24, bar=62)
  g_dpi = 144;
  g_client_width = 1620;
  assert(frame.GetNonClientComponent({23, 7}) == HTTOPLEFT);
  assert(frame.GetNonClientComponent({24, 7}) == HTTOP);
  assert(frame.GetNonClientComponent({1596, 7}) == HTTOPRIGHT);
  assert(frame.GetNonClientComponent({500, 8}) == HTCAPTION);
  assert(frame.GetNonClientComponent({500, 62}) == HTCLIENT && frame.fallback_calls == 2);

  // Maximized, fullscreen, non-resizable fall back to HTCAPTION in top band.
  g_dpi = 96;
  g_client_width = 1080;
  frame.maximized = true;
  assert(frame.GetNonClientComponent({540, 0}) == HTCAPTION);
  frame.maximized = false;
  frame.fullscreen = true;
  assert(frame.GetNonClientComponent({540, 0}) == HTCAPTION);
  // When tab fullscreen hides the top bar, the top 41px must hit client content.
  frame.bar_hidden_for_fullscreen_ = true;
  assert(frame.GetNonClientComponent({540, 0}) == HTCLIENT);
  frame.bar_hidden_for_fullscreen_ = false;
  frame.fullscreen = false;
  g_style = 0;
  assert(frame.GetNonClientComponent({540, 0}) == HTCAPTION);
  g_style = WS_THICKFRAME;

  // Child HWND WM_NCHITTEST passthrough via ZanInvarShortcutSubclassProc.
  HWND bar_hwnd = reinterpret_cast<HWND>(0x2000);
  HWND other_hwnd = reinterpret_cast<HWND>(0x2001);
  // Safe no-op for unregistered / remote handles and nullptr.
  SetInvarChildTopResizePassthroughDip(nullptr, kLittleZanTopResizeDip);
  SetInvarChildTopResizePassthroughDip(other_hwnd, kLittleZanTopResizeDip);
  ChildInputConfigs()[reinterpret_cast<uintptr_t>(bar_hwnd)] =
      ChildInputConfig{.forward_shortcuts = false, .vsync_surface_key = 1};
  ChildInputConfigs()[reinterpret_cast<uintptr_t>(other_hwnd)] =
      ChildInputConfig{.forward_shortcuts = true, .vsync_surface_key = 2};
  SetInvarChildTopResizePassthroughDip(bar_hwnd, kLittleZanTopResizeDip);

  auto hittest = [&](HWND h, int client_x, int client_y) {
    return ZanInvarShortcutSubclassProc(
        h, WM_NCHITTEST, 0,
        MakePointLParam(g_root_origin_x + client_x, g_root_origin_y + client_y),
        kZanInvarShortcutSubclassId, 0);
  };
  // 100% DPI: y in [0, 5) returns HTTRANSPARENT; y=5 returns HTCLIENT.
  g_dpi = 96;
  g_zoomed = false;
  g_style = WS_THICKFRAME;
  assert(hittest(bar_hwnd, 500, 0) == HTTRANSPARENT);
  assert(hittest(bar_hwnd, 500, 4) == HTTRANSPARENT);
  assert(hittest(bar_hwnd, 500, 5) == HTCLIENT);
  assert(hittest(bar_hwnd, 500, -1) == HTCLIENT);
  // Unconfigured child (sidebar/overlay) is unaffected.
  assert(hittest(other_hwnd, 500, 0) == HTCLIENT);
  // 150% DPI: y in [0, 8) returns HTTRANSPARENT; y=8 returns HTCLIENT.
  g_dpi = 144;
  assert(hittest(bar_hwnd, 500, 7) == HTTRANSPARENT);
  assert(hittest(bar_hwnd, 500, 8) == HTCLIENT);
  // Negative multi-monitor coordinates sign-extend properly.
  g_dpi = 96;
  g_root_origin_x = -1920;
  g_root_origin_y = -1080;
  assert(hittest(bar_hwnd, 10, 2) == HTTRANSPARENT);
  assert(hittest(bar_hwnd, 10, 5) == HTCLIENT);
  // Maximized or non-resizable stops passing through.
  g_zoomed = true;
  assert(hittest(bar_hwnd, 10, 0) == HTCLIENT);
  g_zoomed = false;
  g_style = 0;
  assert(hittest(bar_hwnd, 10, 0) == HTCLIENT);
  g_style = WS_THICKFRAME;
  // Clearing passthrough restores HTCLIENT.
  SetInvarChildTopResizePassthroughDip(bar_hwnd, 0);
  assert(hittest(bar_hwnd, 10, 0) == HTCLIENT);
  // Remote handle dispatches to SetWinRemoteTopResizePassthroughDip.
  void* remote_bar = MakeWinRemoteNativeHandle(7);
  SetInvarChildTopResizePassthroughDip(remote_bar, kLittleZanTopResizeDip);
  assert(g_last_remote_sid == 7 && g_last_remote_dip == kLittleZanTopResizeDip);
  SetInvarChildTopResizePassthroughDip(remote_bar, 0);
  assert(g_last_remote_sid == 7 && g_last_remote_dip == 0);
}
''', "little_zan_win_top_resize_host")
print("LITTLE_ZAN_WIN_TOP_RESIZE_PASS frame+subclass-passthrough (Mock host)")

# Production probe for windowless Windows remote ZanRemoteInputViewWin::DoesIntersectRect
# top-edge resize passthrough.
compile_and_run(r'''
#include <cassert>
#include <cstdint>

namespace gfx {
struct Point {
  int px = 0, py = 0;
  int x() const { return px; }
  int y() const { return py; }
};
struct Rect {
  int x = 0, y = 0, w = 1, h = 1;
  Point CenterPoint() const { return {x + w / 2, y + h / 2}; }
};
}  // namespace gfx

namespace views {
struct View {};
struct ViewTargeterDelegate {
  static bool DoesIntersectRect(const View*, const gfx::Rect& r) {
    return r.x + r.w > 0 && r.y + r.h > 0 && r.x < 1080 && r.y < 41;
  }
};
struct WidgetDelegate {
  bool can_resize = true;
  bool CanResize() const { return can_resize; }
};
struct Widget {
  bool maximized = false;
  bool fullscreen = false;
  WidgetDelegate delegate;
  bool IsMaximized() const { return maximized; }
  bool IsFullscreen() const { return fullscreen; }
  const WidgetDelegate* widget_delegate() const { return &delegate; }
};
}  // namespace views

struct ZanRemoteWinApi {
  int (*hit_test)(int32_t sid, double x, double y) = nullptr;
};

namespace zan {
class ZanRemoteInputViewWin {
 public:
  int32_t sid_ = 7;
  const ZanRemoteWinApi* api_ = nullptr;
  int top_resize_passthrough_dip_ = 0;
  const views::Widget* widget_ = nullptr;
  const views::Widget* GetWidget() const { return widget_; }
  void SetTopResizePassthroughDip(int dip) {
    top_resize_passthrough_dip_ = dip > 0 ? dip : 0;
  }
  bool DoesIntersectRect(const views::View* target, const gfx::Rect& rect) const;
};

''' + remote_does_intersect + r'''
}  // namespace zan

static int g_hit_calls = 0;
static int g_hit_return = 1;
static int FakeHitTest(int32_t, double, double) {
  ++g_hit_calls;
  return g_hit_return;
}

int main() {
  ZanRemoteWinApi api{&FakeHitTest};
  views::Widget widget;
  zan::ZanRemoteInputViewWin view;
  view.api_ = &api;
  view.widget_ = &widget;
  view.SetTopResizePassthroughDip(5);

  // 1. Normal resizable window: y in [0, 5) passes through without calling hit_test;
  //    straddling rect with CenterPoint().y() < 0 does NOT pass through; y >= 5 delegates to hit_test.
  assert(!view.DoesIntersectRect(nullptr, {500, 0, 1, 1}));
  assert(!view.DoesIntersectRect(nullptr, {500, 4, 1, 1}));
  assert(g_hit_calls == 0);
  g_hit_return = 1;
  assert(view.DoesIntersectRect(nullptr, {500, -4, 1, 6}));
  assert(g_hit_calls == 1);
  assert(view.DoesIntersectRect(nullptr, {500, 5, 1, 1}));
  assert(g_hit_calls == 2);
  g_hit_return = 0;
  assert(!view.DoesIntersectRect(nullptr, {500, 10, 1, 1}));
  assert(g_hit_calls == 3);

  // 2. Maximized, fullscreen, or non-resizable window: y < 5 does NOT pass through.
  g_hit_return = 1;
  widget.maximized = true;
  assert(view.DoesIntersectRect(nullptr, {500, 2, 1, 1}));
  assert(g_hit_calls == 4);
  widget.maximized = false;

  widget.fullscreen = true;
  assert(view.DoesIntersectRect(nullptr, {500, 2, 1, 1}));
  assert(g_hit_calls == 5);
  widget.fullscreen = false;

  widget.delegate.can_resize = false;
  assert(view.DoesIntersectRect(nullptr, {500, 2, 1, 1}));
  assert(g_hit_calls == 6);
  widget.delegate.can_resize = true;

  // 3. Clearing passthrough restores normal hit_test at y < 5.
  view.SetTopResizePassthroughDip(0);
  assert(view.DoesIntersectRect(nullptr, {500, 2, 1, 1}));
  assert(g_hit_calls == 7);
  return 0;
}
''', "little_zan_win_remote_top_resize_host")
print("LITTLE_ZAN_WIN_REMOTE_TOP_RESIZE_PASS remote-input-passthrough (Mock host)")
