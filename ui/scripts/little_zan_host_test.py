#!/usr/bin/env python3
"""Compile the Little Zan keyboard, slot retry and cold/warm selection paths."""
from cpp_host_harness import REPO_ROOT, ZAN_DIR, compile_and_run, extract_slice

host = (ZAN_DIR / "zan_little_zan.cc").read_text()
keyboard = extract_slice(host, "  content::KeyboardEventProcessingResult PreHandleKeyboardEvent(",
                         "  content::WebContents* OpenURLFromTab(").replace(" override", "")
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
#include <string_view>
#include <vector>
#include <functional>
#include <memory>
#include <utility>
namespace gfx { struct Rect {}; }
namespace views { struct Widget {}; }
namespace url { struct Origin {}; }
namespace blink::mojom {
struct StreamDevicesSet {};
enum class MediaStreamRequestResult { OK, INVALID_STATE };
enum class MediaStreamType { DEVICE_AUDIO_CAPTURE, DEVICE_VIDEO_CAPTURE };
}
namespace content {
struct WebContents {};
struct RenderFrameHost {};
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
constexpr int VKEY_ESCAPE = 27, EF_NONE = 0;
Event GetAcceleratorFromNativeWebKeyboardEvent(Event event) { return event; }
}
struct Window {
  Window* GetFocusManager() { return this; }
  bool HasPriorityHandler(Event key) {
    return (key.code == 'O' && key.mods == 2) ||
           (key.code == 'R' && (key.mods == 2 || key.mods == 3));
  }
  bool ProcessAccelerator(Event) { ++commands; return true; }
  int commands = 0;
  bool maximized = false;
  bool IsMaximized() const { return maximized; }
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
  StubUnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  std::unique_ptr<content::WebContents> contents_ = std::make_unique<content::WebContents>();
  bool before_unload_ = false;
  bool menu_open_ = false;
  bool url_edit_open_ = false;
  bool OverlayOpen() const { return menu_open_ || url_edit_open_; }
  int menu_close_seq_ = 0, pushes = 0, closes = 0, attempts = 0;
  int surface_ = -1, kHost = 0, succeed_on = 4;
  bool maximized_ = false, active_ = true;
  int layouts = 0, omnibox_stops = 0;
  // (as the host's Push tells the bar the window's state)
  void Push() { ++pushes; maximized_ = widget_->IsMaximized(); }
  void Layout() { ++layouts; }
  void StopOmnibox() { ++omnibox_stops; }
  bool AcceleratorPressed(Event) { ++closes; return true; }
  auto attach_ex() {
    return [this](const char* name, unsigned len, int clear, int flags, int*, Host* owner) {
      assert(std::string_view(name, len) == "little_zan_bar" && clear == 1);
      assert(owner == this && flags == 0);
      return ++attempts == succeed_on ? 10 : -1;
    };
  }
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
}
''', "little_zan_host")
print("LITTLE_ZAN_HOST_PASS keyboard slot-pressure cold/warm startup window-state (Mock host)")
