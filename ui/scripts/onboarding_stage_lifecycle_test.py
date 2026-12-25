#!/usr/bin/env python3
"""Offline C++20 (ASan+UBSan) regression test for ZanOverlayWidget onboarding
stage lifecycle: extracts verbatim ShowWelcome, StageCard, EndStage,
OnStageTimeout, HideHostIntent, Hide, and HideInternal from zan_overlay_widget.cc.
"""

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice

OVERLAY_CC = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")


def build_cpp_source(*, is_mac: bool = True, is_win: bool = False) -> str:
    stage_and_hide_block = extract_slice(
        OVERLAY_CC,
        "bool ZanOverlayWidget::ShowWelcome() {\n",
        "// static\nbool ZanOverlayWidget::ReclaimOneHiddenOverlay()",
    )

    return f"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <utility>

#define BUILDFLAG_INTERNAL_IS_MAC() ({1 if is_mac else 0})
#define BUILDFLAG_INTERNAL_IS_WIN() ({1 if is_win else 0})
#define BUILDFLAG(x) BUILDFLAG_INTERNAL_##x()
#define FROM_HERE 0

namespace gfx {{
struct Point {{
  int x_ = 0;
  int y_ = 0;
  Point() = default;
  Point(int x, int y) : x_(x), y_(y) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
}};
struct Size {{
  int w_ = 0;
  int h_ = 0;
  Size() = default;
  Size(int w, int h) : w_(w), h_(h) {{}}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
}};
struct Vector2d {{
  int dx_ = 0;
  int dy_ = 0;
  Vector2d() = default;
  Vector2d(int dx, int dy) : dx_(dx), dy_(dy) {{}}
  int x() const {{ return dx_; }}
  int y() const {{ return dy_; }}
}};
struct Rect {{
  int x_ = 0;
  int y_ = 0;
  int w_ = 0;
  int h_ = 0;
  Rect() = default;
  explicit Rect(const Size& s) : w_(s.width()), h_(s.height()) {{}}
  Rect(const Point& p, const Size& s)
      : x_(p.x()), y_(p.y()), w_(s.width()), h_(s.height()) {{}}
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int width() const {{ return w_; }}
  int height() const {{ return h_; }}
  int bottom() const {{ return y_ + h_; }}
  Size size() const {{ return Size(w_, h_); }}
  void Offset(int dx, int dy) {{
    x_ += dx;
    y_ += dy;
  }}
  void Offset(const Vector2d& v) {{ Offset(v.x(), v.y()); }}
}};
}}  // namespace gfx

namespace ui {{
enum class ZOrderLevel {{ kNormal, kSecuritySurface }};
}}  // namespace ui

namespace base {{
class DictValue {{
 public:
  void Set(const std::string& key, const std::string& value) {{
    strings_[key] = value;
  }}
  void Set(const std::string& key, DictValue value) {{
    dicts_[key] = std::move(value);
  }}
  const std::string* FindString(const std::string& key) const {{
    auto it = strings_.find(key);
    return it == strings_.end() ? nullptr : &it->second;
  }}
  void clear() {{
    strings_.clear();
    dicts_.clear();
  }}

 private:
  std::map<std::string, std::string> strings_;
  std::map<std::string, DictValue> dicts_;
}};

template <typename T>
class WeakPtr {{
 public:
  WeakPtr() = default;
  explicit WeakPtr(std::shared_ptr<bool> alive, T* ptr)
      : alive_(std::move(alive)), ptr_(ptr) {{}}
  explicit operator bool() const {{ return alive_ && *alive_; }}
  T* operator->() const {{ return ptr_; }}

 private:
  std::shared_ptr<bool> alive_;
  T* ptr_ = nullptr;
}};

template <typename T>
class WeakPtrFactory {{
 public:
  explicit WeakPtrFactory(T* ptr)
      : alive_(std::make_shared<bool>(true)), ptr_(ptr) {{}}
  ~WeakPtrFactory() {{ *alive_ = false; }}
  WeakPtr<T> GetWeakPtr() {{ return WeakPtr<T>(alive_, ptr_); }}

 private:
  std::shared_ptr<bool> alive_;
  T* ptr_;
}};

template <typename Fn, typename Obj>
std::function<void()> BindOnce(Fn fn, WeakPtr<Obj> obj) {{
  return [fn, obj = std::move(obj)]() {{
    if (obj) (obj.operator->()->*fn)();
  }};
}}

class OneShotTimer {{
 public:
  int start_calls = 0;
  template <typename T>
  void Start(int, int, T* obj, void (T::*fn)()) {{
    ++start_calls;
    running_ = true;
    cb_ = [obj, fn]() {{ (obj->*fn)(); }};
  }}
  void Start(int, int, std::function<void()> cb) {{
    ++start_calls;
    running_ = true;
    cb_ = std::move(cb);
  }}
  void Stop() {{
    running_ = false;
    cb_ = nullptr;
  }}
  bool IsRunning() const {{ return running_; }}
  void FireNow() {{
    if (!running_) return;
    auto fn = std::move(cb_);
    running_ = false;
    cb_ = nullptr;
    if (fn) fn();
  }}

 private:
  bool running_ = false;
  std::function<void()> cb_;
}};
}}  // namespace base

namespace display {{
struct Display {{
  gfx::Rect bounds_rect{{0, 0, 1440, 900}};
  gfx::Rect work_area_rect{{0, 0, 1440, 840}};
  gfx::Rect bounds() const {{ return bounds_rect; }}
  gfx::Rect work_area() const {{ return work_area_rect; }}
}};
struct Screen {{
  Display display_;
  static Screen* Get() {{
    static Screen s;
    return &s;
  }}
  Display GetDisplayNearestWindow(void*) const {{ return display_; }}
}};
}}  // namespace display

using HWND = void*;
[[maybe_unused]] constexpr unsigned int GA_ROOT = 2;
static HWND g_win_foreground = nullptr;
[[maybe_unused]] inline int IsWindow(HWND h) {{ return h != nullptr; }}
[[maybe_unused]] inline HWND GetForegroundWindow() {{ return g_win_foreground; }}
[[maybe_unused]] inline HWND GetFocus() {{ return nullptr; }}
[[maybe_unused]] inline int IsChild(HWND, HWND) {{ return 0; }}
[[maybe_unused]] inline HWND GetAncestor(HWND h, unsigned int) {{ return h; }}
[[maybe_unused]] inline HWND SetFocus(HWND h) {{ return h; }}

namespace views {{
struct PaintAsActiveLock {{}};
struct Widget {{
  bool fullscreen = false;
  bool visible = false;
  bool minimized = false;
  bool active = false;
  bool closed = false;
  int hide_calls = 0;
  ui::ZOrderLevel z_order = ui::ZOrderLevel::kNormal;
  bool IsFullscreen() const {{ return fullscreen; }}
  bool IsVisible() const {{ return visible; }}
  bool IsMinimized() const {{ return minimized; }}
  bool IsActive() const {{ return active; }}
  bool IsClosed() const {{ return closed; }}
  void* GetNativeWindow() {{ return this; }}
  void SetZOrderLevel(ui::ZOrderLevel level) {{ z_order = level; }}
  void Hide() {{
    ++hide_calls;
    visible = false;
  }}
  void Activate() {{ active = true; }}
}};
[[maybe_unused]] inline HWND HWNDForWidget(Widget* w) {{ return w; }}
}}  // namespace views

namespace zan {{

constexpr int kStageLimit = 12;
constexpr int kHiddenOverlayReclaimDelay = 5;

static bool g_browser_unseen = false;
static int g_under_dock_shade_clears = 0;
static int g_pointer_gate_calls = 0;
static bool g_pointer_gate_result = true;
static int g_glass_region_calls = 0;

static base::DictValue RectDict(const gfx::Rect&) {{ return base::DictValue{{}}; }}

static void SetWindowUnseenPlatform(views::Widget*, bool unseen) {{
  g_browser_unseen = unseen;
}}
static void SetUnderDockShadePlatform(int, int, int, int, int, double) {{
  ++g_under_dock_shade_clears;
}}
static bool SetWindowPointerGatePlatform(views::Widget*, void*, int, int, int w, int h) {{
  ++g_pointer_gate_calls;
  if (w <= 0 || h <= 0)
    return true;
  return g_pointer_gate_result;
}}
static void SetWindowGlassRegionPlatform(views::Widget*, int, int, int, int, int, bool, double) {{
  ++g_glass_region_calls;
}}

struct ZanInvarLoader {{
  bool is_loaded() const {{ return false; }}
  void* (*native_view())(int32_t) {{ return nullptr; }}
  int (*clear_visual())(int32_t) {{ return nullptr; }}
}};
static ZanInvarLoader* OverlayLoader() {{
  static ZanInvarLoader loader;
  return &loader;
}}
[[maybe_unused]] inline void ParkRemoteLayer(ZanInvarLoader*, int32_t) {{}}

struct ZanWindowGroup {{
  views::Widget* GetActiveMemberWidget() const {{ return nullptr; }}
}};
struct ZanWindowGroupManager {{
  static ZanWindowGroupManager* GetInstance() {{ return nullptr; }}
  ZanWindowGroup* GetGroupForHost(void*) const {{ return nullptr; }}
}};

struct MockSidebar {{
  int stop_omnibox_calls = 0;
  int focus_active_wc_calls = 0;
  void StopOmniboxSession() {{ ++stop_omnibox_calls; }}
  void FocusActiveWebContents() {{ ++focus_active_wc_calls; }}
}};

class ZanOverlayWidget {{
 public:
  ZanInvarLoader* SurfaceLoader() const {{ return OverlayLoader(); }}
  void OnRemoteFrameHidden() {{}}
  struct PopupOwner {{
    uint64_t generation = 0;
  }};

  void* browser_ = nullptr;
  views::Widget* browser_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_ = std::make_unique<views::Widget>();
  std::unique_ptr<views::PaintAsActiveLock> paint_as_active_lock_;
  MockSidebar* invar_sidebar_ = nullptr;
  struct MruSwitcherStub {{ void OnPreemptedByOverlay() {{}} void OnOverlayDismissed() {{}} }} *mru_switcher_ = nullptr;
  std::string window_id_ = "1";
  std::string floating_boost_profile_id_;
  PopupOwner popup_owner_;
  bool IsStaged() const {{ return stage_; }}
  bool stage_ = false;
  bool visual_cleared_ = false;
  bool focus_active_web_contents_on_hide_ = false;
  gfx::Rect stage_screen_bounds_;
  int stage_dock_ = 0;
  base::OneShotTimer stage_timer_;
  base::OneShotTimer release_hidden_timer_;
  uint64_t root_revision_ = 0;
  int32_t invar_surface_id_ = 1;
  base::DictValue last_overlay_request_;
  int sync_bounds_calls_ = 0;
  int dismiss_popup_calls_ = 0;
  int close_popup_calls_ = 0;
  int push_delta_calls_ = 0;
  std::function<bool(base::DictValue)> on_show;
  std::function<void()> on_sync_bounds;
  std::function<void()> on_dismiss_popup;

  views::Widget* GetBrowserWidget() const {{ return browser_widget_; }}
  bool IsShowing() const {{ return widget_ && widget_->visible; }}
  void RefreshPopupMouseAccess(bool = true) {{}}
  void RegisterHiddenWarm() {{}}
  void ReleaseHiddenInvarOverlay() {{}}
  void PushInvarOverlayDeltaOnly(const base::DictValue&, bool) {{
    ++push_delta_calls_;
  }}
  void SyncBounds() {{
    ++sync_bounds_calls_;
    if (on_sync_bounds) {{
      auto cb = on_sync_bounds;
      cb();
    }}
  }}
  bool ClosePopup(const std::string&) {{
    ++close_popup_calls_;
    if (!popup_owner_.generation) return false;
    popup_owner_.generation = 0;
    ++root_revision_;
    if (on_dismiss_popup) {{
      auto cb = std::move(on_dismiss_popup);
      cb();
      return true;
    }}
    HideInternal(/*restore_member_focus=*/false);
    return true;
  }}
  void DismissPopup() {{
    ++dismiss_popup_calls_;
    ClosePopup("dismiss");
  }}
  bool Show(base::DictValue request) {{
    if (on_show) {{
      auto cb = on_show;
      return cb(std::move(request));
    }}
    if (popup_owner_.generation != 0) {{
      DismissPopup();
      return false;
    }}
    ++root_revision_;
    last_overlay_request_ = std::move(request);
    widget_->visible = true;
    return true;
  }}

  bool ShowWelcome();
  void StageCard(const gfx::Size& size, const gfx::Vector2d& moved);
  void EndStage(bool tearing_down = false, bool browser_destroying = false);
  void OnStageTimeout();
  bool HideHostIntent(const std::string& intent);
  bool Hide();
  bool HideInternal(bool restore_member_focus, bool externally_hidden = false);

  base::WeakPtrFactory<ZanOverlayWidget> weak_factory_{{this}};
}};

{stage_and_hide_block}

}}  // namespace zan

int main() {{
  using namespace zan;

  // 1. ShowWelcome synchronous destruction inside Show() -> 0 UAF under ASan.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    auto ov = std::make_unique<ZanOverlayWidget>();
    ov->browser_widget_ = &bw;
    ov->on_show = [&](base::DictValue) -> bool {{
      ++ov->root_revision_;
      ov.reset();
      return false;
    }};
    const bool ok = ov->ShowWelcome();
    assert(!ok);
    assert(!ov);
    assert(!g_browser_unseen);
  }}

  // 2. ShowWelcome normal failure inside Show() resets stage_ to false.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    ov.on_show = [&](base::DictValue) -> bool {{
      ++ov.root_revision_;
      return false;
    }};
    assert(!ov.ShowWelcome());
    assert(!ov.stage_);
    assert(!ov.stage_timer_.IsRunning());
    assert(!g_browser_unseen);
  }}

  // 3. Re-entrant ShowWelcome inside Show() must not have its stage_ clobbered
  //    by the unwinding outer ShowWelcome().
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    bool outer_ran = false;
    ov.on_show = [&](base::DictValue) -> bool {{
      if (!outer_ran) {{
        outer_ran = true;
        ++ov.root_revision_;
        ov.on_show = nullptr;
        assert(ov.ShowWelcome());
        return false;
      }}
      return false;
    }};
    assert(!ov.ShowWelcome());
    assert(ov.stage_);
    assert(ov.stage_timer_.IsRunning());
    assert(g_browser_unseen);
  }}

  // 4. ShowWelcome pre-EndStage() -> SyncBounds() sync destroy -> 0 UAF.
  {{
    views::Widget bw;
    auto ov = std::make_unique<ZanOverlayWidget>();
    ov->browser_widget_ = &bw;
    ov->stage_ = true;
    ov->on_sync_bounds = [&]() {{ ov.reset(); }};
    assert(!ov->ShowWelcome());
    assert(!ov);
  }}

  // 5. ShowWelcome pre-EndStage() -> SyncBounds() re-entrant new root aborts outer.
  {{
    views::Widget bw;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    ov.stage_ = true;
    ov.on_sync_bounds = [&]() {{
      ov.on_sync_bounds = nullptr;
      ++ov.root_revision_;
      ov.last_overlay_request_.Set("intent", "settings");
      ov.widget_->visible = true;
    }};
    assert(!ov.ShowWelcome());
    assert(!ov.stage_);
    assert(*ov.last_overlay_request_.FindString("intent") == "settings");
  }}

  // 6a. Replacing a visible popup: DismissPopup() runs BEFORE stage_=true so
  //     ClosePopup -> HideInternal -> EndStage does not wipe stage_, and the
  //     new welcome stage + 12s timer stay armed.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    ov.popup_owner_.generation = 7;
    ov.widget_->visible = true;
    assert(ov.ShowWelcome());
    assert(ov.dismiss_popup_calls_ == 1);
    assert(ov.popup_owner_.generation == 0);
    assert(ov.stage_);
    assert(ov.stage_timer_.IsRunning());
    assert(ov.IsShowing());
    assert(g_browser_unseen);
  }}

  // 6b. Replacing a popup where DismissPopup() re-entrantly opens a new
  //     welcome: outer ShowWelcome() must abort without clobbering new stage_.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    ov.popup_owner_.generation = 9;
    ov.widget_->visible = true;
    ov.on_dismiss_popup = [&]() {{
      assert(ov.ShowWelcome());
    }};
    assert(!ov.ShowWelcome());
    assert(ov.stage_);
    assert(ov.stage_timer_.IsRunning());
    assert(ov.IsShowing());
    assert(g_browser_unseen);
  }}

  // 7. OnStageTimeout -> real HideHostIntent -> real Hide -> real HideInternal:
  //    closes welcome overlay, clears stage_, and un-hides browser window.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    assert(ov.stage_);
    assert(ov.stage_timer_.IsRunning());
    assert(ov.IsShowing());
    assert(g_browser_unseen);
    assert(ov.widget_->z_order == ui::ZOrderLevel::kSecuritySurface);

    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 1);
    assert(!ov.IsShowing());
    assert(!ov.stage_);
    assert(!g_browser_unseen);
    assert(ov.widget_->z_order == ui::ZOrderLevel::kNormal);
  }}

  // 8. OnStageTimeout -> real HideInternal -> EndStage() -> SyncBounds()
  //    synchronously destroys `this`: 0 UAF under ASan.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    auto ov = std::make_unique<ZanOverlayWidget>();
    ov->browser_widget_ = &bw;
    assert(ov->ShowWelcome());
    ov->on_sync_bounds = [&]() {{ ov.reset(); }};
    ov->stage_timer_.FireNow();
    assert(!ov);
    assert(!g_browser_unseen);
  }}

  // 9. OnStageTimeout -> real HideInternal -> EndStage() -> SyncBounds()
  //    re-entrantly opens a new welcome root: HideInternal must abort without
  //    hiding the new overlay, and OnStageTimeout must not EndStage() it.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    ov.on_sync_bounds = [&]() {{
      ov.on_sync_bounds = nullptr;
      assert(ov.ShowWelcome());
    }};
    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 0);
    assert(ov.IsShowing());
    assert(ov.stage_);
    assert(ov.stage_timer_.IsRunning());
    assert(g_browser_unseen);
  }}

  // 10. OnStageTimeout when another intent is showing does NOT hide the other
  //     intent, but still calls EndStage() to un-hide the browser window.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    ov.last_overlay_request_.Set("intent", "settings");
    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 0);
    assert(ov.IsShowing());
    assert(!ov.stage_);
    assert(!g_browser_unseen);
  }}

  // 11. Normal StageCard() cancels stage_timer_ and lowers ZOrder when pointer
  //     gate installation succeeds.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    g_pointer_gate_result = true;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    assert(ov.stage_timer_.IsRunning());
    ov.StageCard(gfx::Size(640, 480), gfx::Vector2d(0, 0));
    assert(!ov.stage_timer_.IsRunning());
    assert(ov.stage_);
    assert(ov.IsShowing());
    assert(ov.widget_->z_order == ui::ZOrderLevel::kNormal);
    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 0);
    assert(ov.IsShowing());
  }}

  // 11b. StageCard() when SetWindowPointerGatePlatform returns false keeps
  //      stage_timer_ armed and ZOrder elevated so OnStageTimeout() recovers
  //      the browser window.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    g_pointer_gate_result = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    assert(ov.stage_timer_.IsRunning());
    assert(ov.stage_timer_.start_calls == 1);
    assert(ov.widget_->z_order == ui::ZOrderLevel::kSecuritySurface);
    ov.StageCard(gfx::Size(640, 480), gfx::Vector2d(0, 0));
    assert(ov.stage_timer_.IsRunning());
    assert(ov.stage_timer_.start_calls == 1);  // original deadline preserved
    assert(ov.widget_->z_order == ui::ZOrderLevel::kSecuritySurface);
    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 1);
    assert(!ov.IsShowing());
    assert(!ov.stage_);
    assert(!g_browser_unseen);
    assert(ov.widget_->z_order == ui::ZOrderLevel::kNormal);
    g_pointer_gate_result = true;
  }}

  // 11c. StageCard() with non-positive size does not stop stage_timer_, does
  //      not call SetWindowPointerGatePlatform, and allows timeout recovery.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    g_pointer_gate_result = true;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    const int prev_gate_calls = g_pointer_gate_calls;
    ov.StageCard(gfx::Size(0, 480), gfx::Vector2d(0, 0));
    ov.StageCard(gfx::Size(640, 0), gfx::Vector2d(0, 0));
    assert(g_pointer_gate_calls == prev_gate_calls);
    assert(ov.stage_timer_.IsRunning());
    assert(ov.widget_->z_order == ui::ZOrderLevel::kSecuritySurface);
    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 1);
    assert(!ov.stage_);
    assert(!g_browser_unseen);
  }}

  // 11d. StageCard() with null widget_ keeps stage_timer_ armed.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    ov.widget_.reset();
    ov.StageCard(gfx::Size(640, 480), gfx::Vector2d(0, 0));
    assert(ov.stage_timer_.IsRunning());
    assert(ov.stage_timer_.start_calls == 1);
  }}

  // 11e. After initial StageCard() succeeds and stops stage_timer_, a
  //      subsequent drag/page update where SetWindowPointerGatePlatform
  //      returns false re-arms stage_timer_ so OnStageTimeout() recovers the
  //      browser window and dismisses the overlay.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    g_pointer_gate_result = true;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    assert(ov.stage_timer_.IsRunning());
    assert(ov.stage_timer_.start_calls == 1);
    ov.StageCard(gfx::Size(640, 480), gfx::Vector2d(0, 0));
    assert(!ov.stage_timer_.IsRunning());
    assert(ov.stage_);
    assert(g_browser_unseen);

    g_pointer_gate_result = false;
    ov.StageCard(gfx::Size(640, 480), gfx::Vector2d(24, 12));
    assert(ov.stage_timer_.IsRunning());
    assert(ov.stage_timer_.start_calls == 2);

    // A second consecutive failure must keep the re-armed deadline without
    // restarting stage_timer_ again.
    ov.StageCard(gfx::Size(640, 480), gfx::Vector2d(36, 18));
    assert(ov.stage_timer_.IsRunning());
    assert(ov.stage_timer_.start_calls == 2);

    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 1);
    assert(!ov.IsShowing());
    assert(!ov.stage_);
    assert(!g_browser_unseen);
    g_pointer_gate_result = true;
  }}

  // 11f. After initial StageCard() succeeds, a subsequent invalid size
  //      (<= 0) also re-arms stage_timer_ for timeout recovery.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    g_pointer_gate_result = true;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    ov.StageCard(gfx::Size(640, 480), gfx::Vector2d(0, 0));
    assert(!ov.stage_timer_.IsRunning());
    ov.StageCard(gfx::Size(0, 480), gfx::Vector2d(0, 0));
    assert(ov.stage_timer_.IsRunning());
    assert(ov.stage_timer_.start_calls == 2);
    ov.stage_timer_.FireNow();
    assert(ov.widget_->hide_calls == 1);
    assert(!ov.stage_);
    assert(!g_browser_unseen);
  }}

  // 12. Teardown EndStage(true) clears stage_ and restores browser visibility
  //     without calling SetZOrderLevel or SyncBounds on a destroying widget.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    assert(ov.stage_);
    assert(ov.widget_->z_order == ui::ZOrderLevel::kSecuritySurface);
    assert(g_browser_unseen);
    const int prev_sync = ov.sync_bounds_calls_;
    ov.EndStage(/*tearing_down=*/true);
    assert(!ov.stage_);
    assert(!ov.stage_timer_.IsRunning());
    assert(!g_browser_unseen);
    assert(ov.sync_bounds_calls_ == prev_sync);
    assert(ov.widget_->z_order == ui::ZOrderLevel::kSecuritySurface);
  }}

  // 12b. When browser_widget is already closing (e.g. Win32 destroys owned
  //      overlay HWND before browser OnWidgetDestroying), EndStage skips
  //      SetWindowUnseenPlatform so SetWindowPos(SWP_FRAMECHANGED) never
  //      re-enters a closing browser HWND.
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(ov.ShowWelcome());
    assert(g_browser_unseen);
    bw.closed = true;
    const int prev_sync = ov.sync_bounds_calls_;
    ov.EndStage(/*tearing_down=*/true);
    assert(!ov.stage_);
    assert(g_browser_unseen);
    assert(ov.sync_bounds_calls_ == prev_sync);
  }}

  // 13. StageCard activates the overlay widget on Windows so the Welcome card
  //     accepts keyboard/pointer focus directly, and IsStaged() accurately
  //     reflects whether ShowWelcome() entered the fullscreen stage (false
  //     when the browser window is fullscreen).
  {{
    views::Widget bw;
    g_browser_unseen = false;
    ZanOverlayWidget ov;
    ov.browser_widget_ = &bw;
    assert(!ov.IsStaged());
    assert(ov.ShowWelcome());
    assert(ov.IsStaged());
    ov.widget_->active = false;
    ov.StageCard(gfx::Size(440, 560), gfx::Vector2d(0, 0));
#if BUILDFLAG(IS_WIN)
    assert(ov.widget_->active);
    // Navigation commit on Win32 overlay hands focus to active WebContents once on Hide().
    MockSidebar nav_sb;
    bw.visible = true;
    ov.invar_sidebar_ = &nav_sb;
    ov.focus_active_web_contents_on_hide_ = true;
    g_win_foreground = views::HWNDForWidget(&bw);
    assert(ov.Hide());
    assert(nav_sb.focus_active_wc_calls == 1);
    assert(!ov.focus_active_web_contents_on_hide_);
    ov.invar_sidebar_ = nullptr;
    g_win_foreground = nullptr;
#else
    assert(!ov.widget_->active);
#endif
    ov.EndStage();
    assert(!ov.IsStaged());
    assert(!g_browser_unseen);

    // Fullscreen browser: ShowWelcome() succeeds without staging.
    bw.fullscreen = true;
    assert(ov.ShowWelcome());
    assert(!ov.IsStaged());
    assert(!g_browser_unseen);
  }}

  std::cout << "ONBOARDING_STAGE_LIFECYCLE_TEST_OK\\n";
  return 0;
}}
"""


def verify_sidebar_welcome_host_cap() -> None:
    sidebar_cc = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
    assert '#include "chrome/browser/ui/zan/zan_onboarding_policy.h"' in sidebar_cc, (
        "zan_invar_sidebar.cc must include zan_onboarding_policy.h"
    )
    caps_block = extract_slice(
        sidebar_cc,
        "  base::DictValue caps;\n",
        '  snap.Set("hostCaps", std::move(caps));',
    )
    assert 'caps.Set("welcomeOverlayV1", true);' not in caps_block, (
        "zan_invar_sidebar.cc must gate welcomeOverlayV1 instead of hardcoding true"
    )
    assert "#if BUILDFLAG(IS_WIN)" in caps_block, (
        "zan_invar_sidebar.cc must guard welcomeOverlayV1 with BUILDFLAG(IS_WIN)"
    )
    assert "IsOnboardingEnabledForPlatform(" in caps_block, (
        "zan_invar_sidebar.cc must compute welcomeOverlayV1 via IsOnboardingEnabledForPlatform"
    )
    assert "kWinOnboardingSwitch" in caps_block, (
        "zan_invar_sidebar.cc must gate Windows welcomeOverlayV1 on kWinOnboardingSwitch"
    )
    assert 'caps.Set("welcomeOverlayV1", welcome_overlay_enabled);' in caps_block, (
        "zan_invar_sidebar.cc must pass welcome_overlay_enabled into hostCaps.welcomeOverlayV1"
    )


def verify_shell_view_welcome_gating() -> None:
    shell_cc = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
    helper_block = extract_slice(
        shell_cc,
        "bool IsPlatformOnboardingEnabled(const base::CommandLine* cmd) {\n",
        "}  // namespace\n",
    )
    assert "#if BUILDFLAG(IS_WIN)" in helper_block
    assert "IsOnboardingEnabledForPlatform(" in helper_block
    assert "kWinOnboardingSwitch" in helper_block

    cmd_overlay = extract_slice(
        shell_cc,
        "bool ZanShellView::ShowCommandOverlay(",
        "PopupSurface ZanShellView::FlyoutTextureSurface()",
    )
    assert 'if (intent == "welcome")' in cmd_overlay
    assert "!IsPlatformOnboardingEnabled(base::CommandLine::ForCurrentProcess())" in cmd_overlay

    show_welcome = extract_slice(
        shell_cc,
        "void ZanShellView::ShowWelcome(bool mark_seen) {\n",
        "void ZanShellView::OnWidgetActivationChanged(",
    )
    assert "!IsPlatformOnboardingEnabled(base::CommandLine::ForCurrentProcess())" in show_welcome

    activation = extract_slice(
        shell_cc,
        "views::Widget* ZanShellView::PreWelcomeTargetWidget() {\n",
        "void ZanShellView::ResetSidebarObservation()",
    )
    assert "IsPlatformOnboardingEnabled(cmd)" in activation
    assert "ShouldAutoShowOnboardingNow()" in activation
    assert "overlay_->IsStaged()" in show_welcome


def build_win_pointer_gate_cpp_source() -> str:
    win_cc = (ZAN_DIR / "zan_invar_view_win.cc").read_text(encoding="utf-8")
    gate_helpers = extract_slice(
        win_cc,
        "constexpr UINT_PTR kZanOnboardingPointerGateTimerId = ",
        "std::map<uintptr_t, LONG_PTR>& UnseenSavedExStyles()",
    )
    gate_setter = extract_slice(
        win_cc,
        "bool SetWindowPointerGatePlatform(",
        "void SetWindowGlassRegionPlatform(",
    )

    return f"""
#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"

#define CALLBACK
using UINT = unsigned int;
using UINT_PTR = uintptr_t;
using DWORD = uint32_t;
using LONG = int32_t;
using LONG_PTR = intptr_t;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using BOOL = int;
using BYTE = uint8_t;
using COLORREF = uint32_t;
using SHORT = int16_t;

struct RECT {{
  LONG left;
  LONG top;
  LONG right;
  LONG bottom;
}};

struct POINT {{
  LONG x;
  LONG y;
}};

struct HWND__ {{
  bool valid = true;
  LONG_PTR ex_style = 0;
  int layered_alpha = 255;
  int layered_calls = 0;
  bool timer_active = false;
  UINT_PTR timer_id = 0;
  int set_timer_calls = 0;
  int kill_timer_calls = 0;
  int mouse_move_msgs = 0;
}};

using FakeHwnd = HWND__;
using HWND = HWND__*;
using TIMERPROC = void (*)(HWND, UINT, UINT_PTR, DWORD);

constexpr int GWL_EXSTYLE = -20;
constexpr LONG_PTR WS_EX_TRANSPARENT = 0x00000020L;
constexpr LONG_PTR WS_EX_LAYERED = 0x00080000L;
constexpr LONG_PTR WS_EX_NOREDIRECTIONBITMAP = 0x00200000L;
constexpr DWORD LWA_ALPHA = 0x00000002u;
constexpr UINT WM_TIMER = 0x0113u;
constexpr UINT WM_MOUSEMOVE = 0x0200u;
constexpr int VK_LBUTTON = 0x01;

inline LPARAM MAKELPARAM(short lo, short hi) {{
  return static_cast<LPARAM>(
      (static_cast<uint32_t>(static_cast<uint16_t>(hi)) << 16) |
      static_cast<uint16_t>(lo));
}}

static bool g_fail_set_timer = false;
static bool g_screen_win_available = true;
static POINT g_cursor{{0, 0}};
static bool g_lbutton_down = false;

static BOOL IsWindow(HWND h) {{ return h && h->valid ? 1 : 0; }}

static LONG_PTR GetWindowLongPtrW(HWND h, int idx) {{
  assert(idx == GWL_EXSTYLE && h);
  return h->ex_style;
}}

static LONG_PTR SetWindowLongPtrW(HWND h, int idx, LONG_PTR val) {{
  assert(idx == GWL_EXSTYLE && h);
  LONG_PTR prev = h->ex_style;
  h->ex_style = val;
  return prev;
}}

static BOOL SetLayeredWindowAttributes(HWND h, COLORREF, BYTE alpha, DWORD) {{
  assert(h);
  h->layered_alpha = alpha;
  ++h->layered_calls;
  return 1;
}}

static UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT, TIMERPROC) {{
  assert(h);
  ++h->set_timer_calls;
  if (g_fail_set_timer)
    return 0;
  h->timer_active = true;
  h->timer_id = id;
  return id;
}}

static BOOL KillTimer(HWND h, UINT_PTR id) {{
  if (!h)
    return 0;
  ++h->kill_timer_calls;
  if (h->timer_active && h->timer_id == id) {{
    h->timer_active = false;
    h->timer_id = 0;
  }}
  return 1;
}}

static BOOL GetCursorPos(POINT* pt) {{
  *pt = g_cursor;
  return 1;
}}

static BOOL PtInRect(const RECT* r, POINT pt) {{
  return (pt.x >= r->left && pt.x < r->right &&
          pt.y >= r->top && pt.y < r->bottom)
             ? 1
             : 0;
}}

static SHORT GetAsyncKeyState(int vk) {{
  if (vk == VK_LBUTTON && g_lbutton_down)
    return static_cast<SHORT>(0x8000);
  return 0;
}}

static BOOL ScreenToClient(HWND h, POINT*) {{ return h && h->valid ? 1 : 0; }}

static BOOL PostMessageW(HWND h, UINT msg, WPARAM, LPARAM) {{
  if (h && msg == WM_MOUSEMOVE)
    ++h->mouse_move_msgs;
  return 1;
}}

namespace base {{
template <typename T>
class NoDestructor {{
 public:
  T& operator*() {{ return value_; }}
 private:
  T value_;
}};
}}  // namespace base

namespace gfx {{
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  int x() const {{ return x_; }}
  int y() const {{ return y_; }}
  int right() const {{ return x_ + w_; }}
  int bottom() const {{ return y_ + h_; }}
}};
}}  // namespace gfx

namespace display::win {{
struct ScreenWin {{
  gfx::Rect DIPToScreenRect(HWND, const gfx::Rect& r) const {{ return r; }}
}};
static ScreenWin* GetScreenWin() {{
  static ScreenWin s;
  return g_screen_win_available ? &s : nullptr;
}}
}}  // namespace display::win

namespace views {{
struct Widget {{
  HWND hwnd = nullptr;
}};
inline HWND HWNDForWidget(Widget* w) {{ return w ? w->hwnd : nullptr; }}
}}  // namespace views

namespace zan {{
namespace {{
{gate_helpers}
}}  // namespace

{gate_setter}
}}  // namespace zan

int main() {{
  using namespace zan;

  // 1. SetTimer failure returns false, leaves no click-through style and no
  //    leaked map entry.
  {{
    FakeHwnd ov_a;
    ov_a.ex_style = 0x100;
    views::Widget w_a{{&ov_a}};
    g_cursor = POINT{{0, 0}};  // outside gate (100..300, 100..300)
    g_fail_set_timer = true;
    const bool ok = SetWindowPointerGatePlatform(&w_a, nullptr, 100, 100, 200, 200);
    assert(!ok);
    assert(ov_a.ex_style == 0x100);
    assert(!ov_a.timer_active);
    assert(PointerGates().empty());
    g_fail_set_timer = false;
  }}

  // 2. Null GetScreenWin returns false with no leaked map entry.
  {{
    FakeHwnd ov_a;
    ov_a.ex_style = 0x100;
    views::Widget w_a{{&ov_a}};
    g_screen_win_available = false;
    assert(!SetWindowPointerGatePlatform(&w_a, nullptr, 100, 100, 200, 200));
    assert(ov_a.ex_style == 0x100);
    assert(PointerGates().empty());
    g_screen_win_available = true;
  }}

  // 3. Concurrent dual overlays (HWND A & HWND B): setting or clearing B
  //    must never kill A's timer or alter A's GWL_EXSTYLE.
  {{
    FakeHwnd ov_a, ov_b;
    ov_a.ex_style = 0x100;
    ov_b.ex_style = 0x200;
    views::Widget w_a{{&ov_a}};
    views::Widget w_b{{&ov_b}};

    // Cursor at (150, 150): outside A (500..700), inside B (100..300).
    g_cursor = POINT{{150, 150}};
    assert(SetWindowPointerGatePlatform(&w_a, nullptr, 500, 500, 200, 200));
    assert(ov_a.timer_active);
    assert(ov_a.ex_style == (0x100 | WS_EX_LAYERED | WS_EX_TRANSPARENT));
    assert(PointerGates().size() == 1);

    assert(SetWindowPointerGatePlatform(&w_b, nullptr, 100, 100, 200, 200));
    assert(ov_b.timer_active);
    assert(ov_b.ex_style == 0x200);
    // A is untouched.
    assert(ov_a.timer_active);
    assert(ov_a.kill_timer_calls == 0);
    assert(ov_a.ex_style == (0x100 | WS_EX_LAYERED | WS_EX_TRANSPARENT));
    assert(PointerGates().size() == 2);

    // Clearing B only removes B; A stays active and click-through.
    assert(SetWindowPointerGatePlatform(&w_b, nullptr, 0, 0, 0, 0));
    assert(!ov_b.timer_active);
    assert(ov_b.ex_style == 0x200);
    assert(ov_a.timer_active);
    assert(ov_a.kill_timer_calls == 0);
    assert(ov_a.ex_style == (0x100 | WS_EX_LAYERED | WS_EX_TRANSPARENT));
    assert(PointerGates().size() == 1);

    // Clearing A restores A's original ex_style.
    assert(SetWindowPointerGatePlatform(&w_a, nullptr, 0, 0, 0, 0));
    assert(!ov_a.timer_active);
    assert(ov_a.ex_style == 0x100);
    assert(PointerGates().empty());
  }}

  // 4. Repeated updates on the same HWND while click_through == true must
  //    preserve initial orig_ex without polluting it with WS_EX_TRANSPARENT.
  {{
    FakeHwnd ov_a;
    ov_a.ex_style = 0x100;
    views::Widget w_a{{&ov_a}};
    g_cursor = POINT{{10, 10}};  // outside gate
    assert(SetWindowPointerGatePlatform(&w_a, nullptr, 100, 100, 200, 200));
    assert(ov_a.ex_style == (0x100 | WS_EX_LAYERED | WS_EX_TRANSPARENT));

    // Repeated drag-rect updates while cursor remains outside (click-through).
    assert(SetWindowPointerGatePlatform(&w_a, nullptr, 120, 120, 200, 200));
    assert(SetWindowPointerGatePlatform(&w_a, nullptr, 140, 140, 200, 200));
    const uintptr_t key_a = reinterpret_cast<uintptr_t>(&ov_a);
    assert(PointerGates().at(key_a).orig_ex == 0x100);
    assert(ov_a.ex_style == (0x100 | WS_EX_LAYERED | WS_EX_TRANSPARENT));

    // If SetTimer fails on a subsequent update, window is restored cleanly to
    // orig_ex (non-click-through) and entry is removed.
    g_fail_set_timer = true;
    assert(!SetWindowPointerGatePlatform(&w_a, nullptr, 160, 160, 200, 200));
    assert(ov_a.ex_style == 0x100);
    assert(!ov_a.timer_active);
    assert(PointerGates().empty());
    g_fail_set_timer = false;
  }}

  // 5. Destroyed HWND cleans up its own entry in TimerProc without touching
  //    sibling overlays.
  {{
    FakeHwnd ov_a, ov_b;
    ov_a.ex_style = 0x100;
    ov_b.ex_style = 0x200;
    views::Widget w_a{{&ov_a}};
    views::Widget w_b{{&ov_b}};
    g_cursor = POINT{{150, 150}};
    assert(SetWindowPointerGatePlatform(&w_a, nullptr, 500, 500, 200, 200));
    assert(SetWindowPointerGatePlatform(&w_b, nullptr, 100, 100, 200, 200));
    ov_a.valid = false;
    OnboardingPointerGateTimerProc(&ov_a, WM_TIMER,
                                   kZanOnboardingPointerGateTimerId, 0);
    assert(!ov_a.timer_active);
    assert(PointerGates().size() == 1);
    assert(ov_b.timer_active);
    assert(SetWindowPointerGatePlatform(&w_b, nullptr, 0, 0, 0, 0));
    assert(PointerGates().empty());
  }}

  std::cout << "ONBOARDING_WIN_POINTER_GATE_TEST_OK\\n";
  return 0;
}}
"""


def main() -> None:
    verify_sidebar_welcome_host_cap()
    verify_shell_view_welcome_gating()
    compile_and_run(
        build_cpp_source(is_mac=True, is_win=False),
        "onboarding_stage_lifecycle_test_mac",
        prefix="zan-onboarding-stage-",
        include_overlay=True,
    )
    compile_and_run(
        build_cpp_source(is_mac=False, is_win=True),
        "onboarding_stage_lifecycle_test_win",
        prefix="zan-onboarding-stage-win-",
        include_overlay=True,
    )
    compile_and_run(
        build_win_pointer_gate_cpp_source(),
        "onboarding_win_pointer_gate_test",
        prefix="zan-win-pointer-gate-",
        include_overlay=True,
        mock_headers={
            "base/callback_list.h": (
                "namespace base { class CallbackListSubscription {}; }\n"
            ),
            "base/functional/callback_forward.h": (
                "namespace base {\n"
                "class RepeatingClosure {};\n"
                "template <class T> class RepeatingCallback {};\n"
                "}  // namespace base\n"
            ),
        },
    )


if __name__ == "__main__":
    main()
