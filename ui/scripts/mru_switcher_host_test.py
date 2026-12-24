#!/usr/bin/env python3
"""Offline Mock-host C++20 & contract test for Track 26 PR 2 (Ctrl+Tab MRU switcher).

Verifies:
1. Real `ZanInvarSidebar::BuildOverlayPayloadDict` extracted from
   `zan_invar_sidebar.cc` preserves the exact PR 1 <-> PR 2 wire contract.
2. Real `overlayGlassRegion` IPC and `Show()` glass-cleanup blocks extracted
   verbatim from `zan_overlay_widget.cc` enforce:
   - Stale `seq` after `HideInternal()` or switching to a new overlay (`seq=2`)
     is rejected (`"false"`, no `SetWindowGlassRegionPlatform` call).
   - Transition from a normal `mruSwitcher` overlay to Welcome stage (`stage_=true`)
     clears the prior glass region (`w=0, h=0`) and rejects `overlayGlassRegion`
     while `stage_` is active.
3. Single-map `in_flight_gen_` interleaved sequence (stale gen1 callback never
   clears active gen2; closed tab leaves zero entries in `in_flight_gen_` /
   `last_tab_url_`) and production source contracts across all R3-R6 invariants.
"""

import sys

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice as take

SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SHELL_CC = (ZAN_DIR / "zan_shell_view.cc").read_text(encoding="utf-8")
HOOKS_CC = (ZAN_DIR / "zan_hooks.cc").read_text(encoding="utf-8")
OVERLAY_H = (ZAN_DIR / "zan_overlay_widget.h").read_text(encoding="utf-8")
OVERLAY_CC = (ZAN_DIR / "zan_overlay_widget.cc").read_text(encoding="utf-8")
OVERLAY_MAC_MM = (ZAN_DIR / "zan_overlay_widget_mac.mm").read_text(encoding="utf-8")
MRU_H = (ZAN_DIR / "zan_mru_switcher.h").read_text(encoding="utf-8")
MRU_CC = (ZAN_DIR / "zan_mru_switcher.cc").read_text(encoding="utf-8")
MAC_MM = (ZAN_DIR / "zan_mru_switcher_mac.mm").read_text(encoding="utf-8")
WIN_CC = (ZAN_DIR / "zan_mru_switcher_win.cc").read_text(encoding="utf-8")
BUILD_GN = (ZAN_DIR / "BUILD.gn").read_text(encoding="utf-8")

BUILD_OVERLAY = take(
    SIDEBAR_CC,
    "base::DictValue ZanInvarSidebar::BuildOverlayPayloadDict(",
    "base::DictValue ZanInvarSidebar::AttachOverlayToSnapshot(",
)
GLASS_IPC_SLICE = take(
    OVERLAY_CC,
    '  if (method == "overlayGlassRegion") {',
    '  if (method == "onboardingStage") {',
)
SHOW_GLASS_CLEANUP_SLICE = take(
    OVERLAY_CC,
    "  if (widget_) {\n    const std::string* pi = last_overlay_request_.FindString(\"intent\");",
    "  const auto revision = ++root_revision_;",
)
SHOW_MRU_SLICE = take(
    OVERLAY_CC,
    "bool ZanOverlayWidget::ShowMruSwitcher(",
    "bool ZanOverlayWidget::ShowWelcome(",
)
MRU_HELPERS_SLICE = take(
    OVERLAY_CC,
    "bool ZanOverlayWidget::IsMruSwitcher() const {",
    "gfx::Rect ZanOverlayWidget::MruSwitcherBoundsFor(",
)
WIN_MONITOR_SLICE = take(
    WIN_CC,
    "namespace zan {\n",
    "\n}  // namespace zan",
    include_end=True,
)

HARNESS = (
    stubs.STD_INCLUDES
    + r"""#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_favicon_policy.h"
#include "chrome/browser/ui/zan/zan_mru_switcher_policy.h"
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"

namespace base {
"""
    + stubs.BASE_VALUES
    + r"""
template <typename T>
struct WeakPtr {
  T* ptr = nullptr;
  explicit operator bool() const { return ptr != nullptr; }
  T* operator->() const { return ptr; }
};
template <typename T>
struct WeakPtrFactory {
  T* owner = nullptr;
  explicit WeakPtrFactory(T* o) : owner(o) {}
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{owner}; }
};
constexpr int JSON_PARSE_RFC = 0;
struct JSONReader {
  static std::optional<DictValue> ReadDict(const std::string& json, int) {
    DictValue d;
    auto parse_int = [&](const char* key) {
      std::string pat = std::string("\"") + key + "\":";
      size_t p = json.find(pat);
      if (p == std::string::npos) return;
      d.Set(key, std::atoi(json.c_str() + p + pat.size()));
    };
    for (const char* k : {"seq", "x", "y", "w", "h", "r", "a", "layers"}) parse_int(k);
    if (json.find("\"dark\":true") != std::string::npos) d.Set("dark", true);
    else if (json.find("\"dark\":false") != std::string::npos) d.Set("dark", false);
    return d;
  }
};
}  // namespace base

namespace views { struct Widget {}; }

namespace zan {

class ZanInvarSidebar {
 public:
  static base::DictValue BuildOverlayPayloadDict(
      const base::DictValue& overlay_request, bool open, int seq);
};

"""
    + BUILD_OVERLAY
    + r"""

struct GlassCall {
  views::Widget* widget = nullptr;
  int x = 0, y = 0, w = 0, h = 0, r = 0;
  bool dark = false;
  double alpha = 0.0;
  int layers = 0;
};

struct GlassOverlayHarness {
  std::vector<GlassCall> glass_calls;
  std::string last_reply;
  uint64_t last_req_id = 0;
  bool stage_ = false;
  std::unique_ptr<views::Widget> widget_ = std::make_unique<views::Widget>();
  base::DictValue last_overlay_request_;
  int overlay_open_seq_ = 0;
  int32_t invar_surface_id_ = 7;

  struct Loader {
    GlassOverlayHarness* owner = nullptr;
    bool is_loaded() const { return true; }
    auto invoke_reply() const {
      return [o = owner](int32_t, uint64_t req_id, bool, const char* payload, size_t len) {
        o->last_req_id = req_id;
        o->last_reply.assign(payload, len);
      };
    }
  } loader_{this};

  Loader* OverlayLoader() { return &loader_; }
  Loader* SurfaceLoader() { return &loader_; }

  void SetWindowGlassRegionPlatform(views::Widget* w, int x, int y, int width, int height,
                                    int r, bool dark, double a, int layers = 1) {
    glass_calls.push_back({w, x, y, width, height, r, dark, a, layers});
  }

  void HandleGlassInvoke(uint64_t req_id, const std::string& method,
                         const std::string& params_json) {
"""
    + GLASS_IPC_SLICE
    + r"""
  }

  void RunShowGlassCleanup(const base::DictValue& request) {
"""
    + SHOW_GLASS_CLEANUP_SLICE
    + r"""
  }

  void OpenIntent(const std::string& intent, bool is_stage = false) {
    stage_ = is_stage;
    base::DictValue req;
    req.Set("intent", intent);
    RunShowGlassCleanup(req);
    ++overlay_open_seq_;
    last_overlay_request_ = std::move(req);
  }

  void HideOverlay() {
    if (widget_) SetWindowGlassRegionPlatform(widget_.get(), 0, 0, 0, 0, 0, false, 0.0);
    last_overlay_request_ = {};
  }
};

struct ZanOverlayWidget {
  struct PopupOwner { int generation = 0; } popup_owner_;
  bool stage_ = false;
  bool visible_ = true;
  uint64_t root_revision_ = 1;
  uint64_t overlay_open_seq_ = 1;
  std::string window_id_ = "w1";
  std::unique_ptr<views::Widget> widget_ = std::make_unique<views::Widget>();
  base::DictValue last_overlay_request_;
  base::WeakPtrFactory<ZanOverlayWidget> weak_factory_{this};

  int sync_bounds_calls = 0;
  int push_delta_calls = 0;
  int show_calls = 0;
  bool last_pushed_open = false;
  std::function<void()> on_sync_bounds;

  bool IsShowing() const { return widget_ && visible_; }
  void EndStage() { stage_ = false; }
  bool Show(base::DictValue req) {
    ++show_calls;
    ++root_revision_;
    ++overlay_open_seq_;
    visible_ = true;
    last_overlay_request_ = std::move(req);
    return true;
  }
  void SyncBounds() {
    ++sync_bounds_calls;
    if (on_sync_bounds) on_sync_bounds();
  }
  void PushInvarOverlayDeltaOnly(const base::DictValue&, bool open) {
    ++push_delta_calls;
    last_pushed_open = open;
  }

  bool IsMruSwitcher() const;
  int MruSwitcherItemCount() const;
  bool ShowMruSwitcher(base::DictValue mru_switcher_payload);
};

"""
    + MRU_HELPERS_SLICE
    + "\n"
    + SHOW_MRU_SLICE
    + r"""

struct FakeWebContents {
  int tab_id = -1;
  std::string url;
  bool destroyed = false;
};

struct FakeHost {
  std::vector<std::shared_ptr<FakeWebContents>> live_tabs;
  uint64_t next_capture_gen = 0;
  std::unordered_map<int, uint64_t> in_flight_gen;
  std::unordered_map<int, std::string> last_tab_url;
  MruThumbnailCache cache{2};

  bool IsTargetValid(int tid, const std::string& expected_url,
                     std::weak_ptr<FakeWebContents> weak_wc) const {
    auto wc = weak_wc.lock();
    if (!wc || wc->destroyed) return false;
    for (const auto& t : live_tabs) {
      if (t->tab_id == tid) return t.get() == wc.get() && wc->url == expected_url;
    }
    return false;
  }

  uint64_t BeginCapture(const std::shared_ptr<FakeWebContents>& wc) {
    if (in_flight_gen.count(wc->tab_id)) return 0;
    const uint64_t g = ++next_capture_gen;
    in_flight_gen[wc->tab_id] = g;
    last_tab_url[wc->tab_id] = wc->url;
    return g;
  }

  void OnNavigated(const std::shared_ptr<FakeWebContents>& wc, std::string new_url) {
    wc->url = std::move(new_url);
    auto it = last_tab_url.find(wc->tab_id);
    if (it == last_tab_url.end() || it->second != wc->url) {
      last_tab_url[wc->tab_id] = wc->url;
      in_flight_gen.erase(wc->tab_id);
      cache.InvalidateIfUrlChanged(wc->tab_id, wc->url);
    }
  }

  void OnClosed(int tid) {
    live_tabs.erase(std::remove_if(live_tabs.begin(), live_tabs.end(),
                                   [tid](const auto& t) { return t->tab_id == tid; }),
                    live_tabs.end());
    in_flight_gen.erase(tid);
    last_tab_url.erase(tid);
    cache.InvalidateTab(tid);
  }

  bool CompleteCapture(int tid, std::string url, std::weak_ptr<FakeWebContents> wc,
                       uint64_t gen, std::string data_url) {
    auto it = in_flight_gen.find(tid);
    if (it == in_flight_gen.end() || it->second != gen) return false;
    in_flight_gen.erase(it);
    if (data_url.empty() || !IsTargetValid(tid, url, wc)) return false;
    cache.Put(tid, std::move(url), std::move(data_url), 314, 210);
    return true;
  }
};

}  // namespace zan

int main() {
  using namespace zan;

  // 1. Production BuildOverlayPayloadDict wire contract for mruSwitcher.
  base::DictValue item0;
  item0.Set("tabId", 42);
  item0.Set("title", "Design Review");
  item0.Set("url", "https://example.com/design");
  item0.Set("faviconKey", NormalizeFaviconHostKey("https://example.com/design"));
  item0.Set("thumbnailDataUrl", "data:image/jpeg;base64,/9j/4AAQ");
  item0.Set("thumbnailWidth", 314);
  item0.Set("thumbnailHeight", 210);

  base::ListValue items;
  items.Append(std::move(item0));
  base::DictValue mru;
  mru.Set("selectedIndex", 0);
  mru.Set("items", std::move(items));

  base::DictValue req;
  req.Set("intent", "mruSwitcher");
  req.Set("scope", "all");
  req.Set("mruSwitcher", std::move(mru));

  base::DictValue open_ov = ZanInvarSidebar::BuildOverlayPayloadDict(req, true, 7);
  assert(open_ov.FindBool("open") == true && open_ov.FindInt("seq") == 7);
  assert(*open_ov.FindString("intent") == "mruSwitcher");
  const base::DictValue* out_mru = open_ov.FindDict("mruSwitcher");
  assert(out_mru && out_mru->FindInt("selectedIndex") == 0);
  const base::ListValue* out_items = out_mru->FindList("items");
  assert(out_items && out_items->size() == 1);
  const base::DictValue* out0 = (*out_items)[0].GetIfDict();
  assert(out0 && out0->FindInt("tabId") == 42 && *out0->FindString("faviconKey") == "example.com");
  assert(out0->FindInt("thumbnailWidth") == 314 && out0->FindInt("thumbnailHeight") == 210);

  base::DictValue closed_ov = ZanInvarSidebar::BuildOverlayPayloadDict(req, false, 8);
  assert(closed_ov.FindBool("open") == false && closed_ov.FindDict("mruSwitcher") == nullptr);

  // 2. R6 Behavior Test A: Stale overlayGlassRegion seq rejected after Hide & after switch.
  {
    GlassOverlayHarness g;
    g.OpenIntent("mruSwitcher", false);  // seq = 1
    assert(g.overlay_open_seq_ == 1);
    g.glass_calls.clear();

    g.HandleGlassInvoke(101, "overlayGlassRegion",
                        R"({"seq":1,"x":10,"y":20,"w":800,"h":240,"r":24,"dark":true,"a":85})");
    assert(g.last_reply == "true" && g.glass_calls.size() == 1);
    assert(g.glass_calls.back().w == 800 && g.glass_calls.back().h == 240 && g.glass_calls.back().dark);

    g.HideOverlay();
    assert(g.glass_calls.size() == 2 && g.glass_calls.back().w == 0 && g.glass_calls.back().h == 0);

    // Late seq=1 after HideInternal cleared last_overlay_request_ -> rejected.
    g.HandleGlassInvoke(102, "overlayGlassRegion",
                        R"({"seq":1,"x":10,"y":20,"w":800,"h":240,"r":24,"dark":true,"a":85})");
    assert(g.last_reply == "false" && g.glass_calls.size() == 2);

    // Open new overlay seq=2 and set glass w=600.
    g.OpenIntent("command", false);  // seq = 2
    assert(g.overlay_open_seq_ == 2);
    g.glass_calls.clear();
    g.HandleGlassInvoke(103, "overlayGlassRegion",
                        R"({"seq":2,"x":0,"y":0,"w":600,"h":300,"r":16,"dark":false,"a":100})");
    assert(g.last_reply == "true" && g.glass_calls.size() == 1 && g.glass_calls.back().w == 600 &&
           g.glass_calls.back().layers == 1);

    // Late seq=1 clear (w=0) or set (w=999) both rejected; only seq=2 updates.
    g.HandleGlassInvoke(104, "overlayGlassRegion",
                        R"({"seq":1,"x":0,"y":0,"w":0,"h":0,"r":0,"dark":false,"a":0})");
    assert(g.last_reply == "false" && g.glass_calls.size() == 1);
    g.HandleGlassInvoke(105, "overlayGlassRegion",
                        R"({"seq":1,"x":0,"y":0,"w":999,"h":100,"r":0,"dark":false,"a":100})");
    assert(g.last_reply == "false" && g.glass_calls.size() == 1);
    g.HandleGlassInvoke(106, "overlayGlassRegion",
                        R"({"seq":2,"x":5,"y":5,"w":640,"h":320,"r":16,"dark":false,"a":90,"layers":2})");
    assert(g.last_reply == "true" && g.glass_calls.size() == 2 && g.glass_calls.back().w == 640 &&
           g.glass_calls.back().layers == 2);
  }

  // 3. R6 Behavior Test B: Normal mruSwitcher -> Welcome stage clears glass & rejects overlayGlassRegion.
  {
    GlassOverlayHarness g;
    g.OpenIntent("mruSwitcher", false);  // seq = 1
    g.HandleGlassInvoke(201, "overlayGlassRegion",
                        R"({"seq":1,"x":0,"y":0,"w":800,"h":240,"r":24,"dark":true,"a":80})");
    assert(g.last_reply == "true" && g.glass_calls.back().w == 800);
    g.glass_calls.clear();

    // ShowWelcome sets stage_ = true and enters Show() cleanup -> must clear old glass!
    g.OpenIntent("welcome", true);  // seq = 2, stage_ = true
    assert(g.glass_calls.size() == 1 && g.glass_calls.back().w == 0 && g.glass_calls.back().h == 0);

    // While stage_ == true, overlayGlassRegion is rejected even with matching seq=2.
    g.HandleGlassInvoke(202, "overlayGlassRegion",
                        R"({"seq":2,"x":0,"y":0,"w":500,"h":200,"r":12,"dark":true,"a":100})");
    assert(g.last_reply == "false" && g.glass_calls.size() == 1);
  }

  // 4. R4 P1-2: Interleaved gen1 -> navigate -> gen2 -> stale gen1 arrives (must NOT clear gen2)
  //    -> duplicate request still deduped by gen2 -> gen2 completes & writes cache.
  FakeHost host;
  auto wc1 = std::make_shared<FakeWebContents>(FakeWebContents{10, "https://a.test/1", false});
  auto wc2 = std::make_shared<FakeWebContents>(FakeWebContents{11, "https://b.test/", false});
  auto wc3 = std::make_shared<FakeWebContents>(FakeWebContents{12, "https://c.test/", false});
  host.live_tabs = {wc1, wc2, wc3};

  const uint64_t g1 = host.BeginCapture(wc1);
  assert(g1 == 1);
  host.OnNavigated(wc1, "https://a.test/2");
  const uint64_t g2 = host.BeginCapture(wc1);
  assert(g2 == 2 && host.in_flight_gen[10] == 2);
  assert(!host.CompleteCapture(10, "https://a.test/1", wc1, g1, "data:image/jpeg;base64,OLD"));
  assert(host.in_flight_gen.count(10) == 1 && host.in_flight_gen[10] == 2);
  assert(host.BeginCapture(wc1) == 0);
  assert(host.CompleteCapture(10, "https://a.test/2", wc1, g2, "data:image/jpeg;base64,NEW"));
  assert(host.in_flight_gen.count(10) == 0 && host.cache.Peek(10, "https://a.test/2") != nullptr);

  const uint64_t g3 = host.BeginCapture(wc2);
  auto wc2_new = std::make_shared<FakeWebContents>(FakeWebContents{11, "https://b.test/", false});
  host.live_tabs[1] = wc2_new;
  assert(!host.CompleteCapture(11, "https://b.test/", wc2, g3, "data:image/jpeg;base64,STALE"));
  assert(host.cache.Peek(11, "https://b.test/") == nullptr);

  const uint64_t g4 = host.BeginCapture(wc2_new);
  assert(host.CompleteCapture(11, "https://b.test/", wc2_new, g4, "data:image/jpeg;base64,B"));
  assert(host.cache.Get(10, "https://a.test/2") != nullptr);
  const uint64_t g5 = host.BeginCapture(wc3);
  assert(host.CompleteCapture(12, "https://c.test/", wc3, g5, "data:image/jpeg;base64,C"));
  assert(host.cache.Peek(10, "https://a.test/2") != nullptr && host.cache.Peek(11, "https://b.test/") == nullptr);

  host.BeginCapture(wc1);
  host.OnClosed(10);
  assert(host.in_flight_gen.count(10) == 0 && host.last_tab_url.count(10) == 0);
  assert(host.cache.Peek(10, "https://a.test/2") == nullptr);

  // 5. R2 P1: Production ShowMruSwitcher() incremental update re-entrancy guards.
  auto make_mru_payload = [](int count) {
    base::ListValue lst;
    for (int i = 0; i < count; ++i) {
      base::DictValue item;
      item.Set("tabId", i + 1);
      lst.Append(std::move(item));
    }
    base::DictValue mru;
    mru.Set("selectedIndex", 0);
    mru.Set("items", std::move(lst));
    return mru;
  };
  auto seed_showing_mru = [&](ZanOverlayWidget& ov, int count) {
    base::DictValue req;
    req.Set("intent", "mruSwitcher");
    req.Set("mruSwitcher", make_mru_payload(count));
    ov.last_overlay_request_ = std::move(req);
    ov.visible_ = true;
  };

  // 5a) Normal 5 -> 5 (count unchanged): skips SyncBounds, pushes delta.
  {
    ZanOverlayWidget ov;
    seed_showing_mru(ov, 5);
    assert(ov.ShowMruSwitcher(make_mru_payload(5)));
    assert(ov.sync_bounds_calls == 0 && ov.push_delta_calls == 1 && ov.last_pushed_open);
  }
  // 5b) Normal 5 -> 4 (count changed, no re-entrancy): calls SyncBounds then pushes delta.
  {
    ZanOverlayWidget ov;
    seed_showing_mru(ov, 5);
    assert(ov.ShowMruSwitcher(make_mru_payload(4)));
    assert(ov.sync_bounds_calls == 1 && ov.push_delta_calls == 1 && ov.last_pushed_open);
  }
  // 5c) Re-entrant Hide() during SyncBounds() on 5 -> 4: MUST abort without pushing open=true.
  {
    ZanOverlayWidget ov;
    seed_showing_mru(ov, 5);
    ov.on_sync_bounds = [&] {
      ov.visible_ = false;
      ov.last_overlay_request_ = {};
    };
    assert(!ov.ShowMruSwitcher(make_mru_payload(4)));
    assert(ov.sync_bounds_calls == 1 && ov.push_delta_calls == 0 && !ov.IsShowing());
  }
  // 5d) Re-entrant switch to "navigate" during SyncBounds() on 5 -> 4: MUST abort without
  //     overwriting navigate state.
  {
    ZanOverlayWidget ov;
    seed_showing_mru(ov, 5);
    ov.on_sync_bounds = [&] {
      base::DictValue nav;
      nav.Set("intent", "navigate");
      ov.Show(std::move(nav));
    };
    assert(!ov.ShowMruSwitcher(make_mru_payload(4)));
    assert(ov.sync_bounds_calls == 1 && ov.push_delta_calls == 0);
    const std::string* intent = ov.last_overlay_request_.FindString("intent");
    assert(intent && *intent == "navigate");
  }

  std::cout << "mru_switcher_host_test OK\n";
  return 0;
}
"""
)


def check_source_contracts() -> None:
  assert "IDC_CYCLE_TO_NEXT_TAB" in HOOKS_CC and '"mru_next_tab"' in HOOKS_CC
  assert "IDC_CYCLE_TO_PREV_TAB" in HOOKS_CC and '"mru_prev_tab"' in HOOKS_CC
  assert "#include <utility>" in OVERLAY_H
  assert "on_mru_switcher_dismissed_" not in OVERLAY_H and "SetMruSwitcherDismissCallback" not in OVERLAY_H
  assert '#include "components/viz/common/frame_sinks/copy_output_result.h"' in MRU_CC
  assert '#include "components/tabs/public/tab_interface.h"' in MRU_CC
  assert "RegisterWillDeactivate" in MRU_CC and "active_tab_will_deactivate_sub_" in MRU_H
  assert "in_flight_gen_" in MRU_H and " capture_gen_;" not in MRU_H and "in_flight_captures_" not in MRU_H
  for name in (
      "zan_mru_switcher_policy.h", "zan_mru_switcher.h", "zan_mru_switcher.cc",
      "zan_mru_switcher_mac.mm", "zan_mru_switcher_win.cc", "zan_mru_switcher_stub.cc",
  ):
    assert f'"{name}"' in BUILD_GN, f"missing {name} in BUILD.gn"

  attach_body = take(SHELL_CC, "void ZanShellView::AttachSidebarToWidget() {", "void ZanShellView::RemovedFromWidget() {")
  assert attach_body.index("mru_switcher_->SetInvarSidebar(nullptr);") < attach_body.index("invar_sidebar_.reset();")
  shortcut_body = take(SHELL_CC, "bool ZanShellView::HandleBrowserShortcut(", "BrowserWindowInterface* active_browser = browser_;")
  assert "return invar_sidebar_ && mru_switcher_ &&" in shortcut_body

  assert "CollectSessionWidgets" in MRU_CC and "GetActiveMemberWidget()" in MRU_CC
  assert "allowed_windows_" in MAC_MM and "containsObject:event.window" in MAC_MM
  assert "[event isARepeat]" in MAC_MM and "removeMonitor:" in MAC_MM
  assert "for (views::Widget* w : session_widgets)" in WIN_CC
  assert "event->is_repeat()" in WIN_CC and "!IsWinControlKeyDown()" in WIN_CC
  assert "AddPreTargetHandler" in WIN_CC and "RemovePreTargetHandler" in WIN_CC and "NOMINMAX" in WIN_CC
  assert "SetWindowsHookExW(" in WIN_CC and "WH_GETMESSAGE" in WIN_CC
  assert "UnhookWindowsHookEx(" in WIN_CC and "CallNextHookEx(" in WIN_CC
  assert "WM_NULL" in WIN_CC and "views::HWNDForWidget(" in WIN_CC
  assert "GetAncestor(" in WIN_CC and "GA_ROOT" in WIN_CC
  assert "ClassifyWinMruKeyMessage(" in WIN_CC and "ShouldConsumeWinMruKeyAction(" in WIN_CC
  # INFRA-WORKAROUND(invar) contract: WH_GETMESSAGE hook must carry root cause & exit condition.
  assert "// INFRA-WORKAROUND(invar):" in WIN_CC
  assert WIN_CC.index("// INFRA-WORKAROUND(invar):") < WIN_CC.index("SetWindowsHookExW(")
  assert "PreTargetHandler" in WIN_CC and "Retire once" in WIN_CC
  # Re-entrancy safety: save HHOOK before dispatching, gate on HC_ACTION && PM_REMOVE,
  # and clear msg->message before callbacks.
  get_msg_body = take(WIN_CC, "static LRESULT CALLBACK GetMsgProc(", "void HandleQueuedMessage(")
  assert "code == HC_ACTION && wparam == PM_REMOVE" in get_msg_body
  assert get_msg_body.index("HHOOK hook") < get_msg_body.index("HandleQueuedMessage(")
  queued_body = take(WIN_CC, "void HandleQueuedMessage(", "void AttachWidget(")
  assert queued_body.index("msg->message = WM_NULL;") < queued_body.index("switch (action)")

  # ZanOverlayWidget must leave on_unhandled_key unset so Invar Win32 does not swallow Ctrl+* keys.
  assert "OnInvarUnhandledKeyThunk" not in OVERLAY_H and "OnInvarUnhandledKeyThunk" not in OVERLAY_CC
  vtable_body = take(OVERLAY_CC, "const ZanInvarHostVtable& ZanOverlayWidget::GetInvarVtable() {",
                     "void ZanOverlayWidget::OnInvarInvokeJsonThunk(")
  assert "/*on_unhandled_key=*/nullptr" in vtable_body

  hs_body = take(MRU_CC, "bool ZanMruSwitcher::HandleShortcut(", "bool ZanMruSwitcher::HandleInvokeCommit(")
  assert "if (mru_ids.size() < 2) return true;" in hs_body
  assert "return session_.is_active() && ApplyAction(session_.OnCommitTabId(tab_id));" in MRU_CC
  assert "CommitTabIfValid" in MRU_CC and "thumbnail_cache_.Get(tab_id, url)" in MRU_CC

  popup_body = take(OVERLAY_CC, "base::Value ZanOverlayWidget::HandlePopup(", "bool ZanOverlayWidget::CanPresentPopup(")
  assert popup_body.index("mru_switcher_->OnPreemptedByOverlay();") < popup_body.index("popup_owner_.origin = origin;")
  for fn in ("bool ZanOverlayWidget::Show(", "bool ZanOverlayWidget::ShowFromHost(", "bool ZanOverlayWidget::ShowWelcome("):
    idx = OVERLAY_CC.index(fn)
    assert "OnPreemptedByOverlay();" in OVERLAY_CC[idx:idx + 1200], f"missing OnPreemptedByOverlay in {fn}"
  hide_body = take(OVERLAY_CC, "bool ZanOverlayWidget::Hide() {", "bool ZanOverlayWidget::HideInternal(")
  assert "mru_switcher_->OnOverlayDismissed();" in hide_body
  hide_internal_body = take(OVERLAY_CC, "bool ZanOverlayWidget::HideInternal(", "void ZanOverlayWidget::OnWidgetBoundsChanged(")
  assert "SetWindowGlassRegionPlatform(widget_.get(), 0, 0, 0, 0, 0, false, 0.0);" in hide_internal_body

  show_mru_body = take(OVERLAY_CC, "bool ZanOverlayWidget::ShowMruSwitcher(", "bool ZanOverlayWidget::ShowWelcome(")
  assert "MruSwitcherItemCount() != prev_count" in show_mru_body and "SyncBounds();" in show_mru_body
  sync_bounds_body = take(OVERLAY_CC, "void ZanOverlayWidget::SyncBounds()", "void ZanOverlayWidget::KickVsyncPump()")
  assert "IsMruSwitcher()" in sync_bounds_body and "MruSwitcherBoundsFor(browser_widget)" in sync_bounds_body
  assert "IsMruSwitcher()" in OVERLAY_MAC_MM


WIN_HOOK_HARNESS = (
    r"""#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_mru_switcher_policy.h"

// Minimal SDK-free Win32 & Chromium stubs to compile and execute the verbatim
// WinMruSwitcherMonitor implementation from zan_mru_switcher_win.cc under
// ASan/UBSan across Linux, macOS, and Windows.
#ifndef CALLBACK
#define CALLBACK
#endif

struct FakeHwnd {};
struct FakeHhook {};
using HWND = FakeHwnd*;
using HHOOK = FakeHhook*;
using UINT = uint32_t;
using DWORD = uint32_t;
using BOOL = int;
using SHORT = int16_t;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using LRESULT = intptr_t;
using HOOKPROC = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);

struct MSG {
  HWND hwnd = nullptr;
  UINT message = 0;
  WPARAM wParam = 0;
  LPARAM lParam = 0;
};

constexpr int WH_GETMESSAGE = 3;
constexpr int HC_ACTION = 0;
constexpr WPARAM PM_NOREMOVE = 0x0000;
constexpr WPARAM PM_REMOVE = 0x0001;
constexpr UINT GA_ROOT = 2;
constexpr UINT WM_NULL = 0x0000;
constexpr UINT WM_KEYDOWN = 0x0100;
constexpr UINT WM_KEYUP = 0x0101;
constexpr UINT WM_CHAR = 0x0102;
constexpr int VK_TAB = 0x09;
constexpr int VK_RETURN = 0x0D;
constexpr int VK_SHIFT = 0x10;
constexpr int VK_CONTROL = 0x11;
constexpr int VK_ESCAPE = 0x1B;

struct FakeWin32State {
  bool ctrl_down = false;
  bool shift_down = false;
  bool fail_next_set_hook = false;
  DWORD thread_id = 4242;
  int next_hook_idx = 0;
  FakeHhook hook_pool[8]{};
  HOOKPROC installed_proc = nullptr;
  int set_hook_calls = 0;
  int unhook_calls = 0;
  std::vector<HHOOK> unhooked_handles;
  struct CallNextRecord {
    HHOOK hook = nullptr;
    int code = 0;
    WPARAM wparam = 0;
    LPARAM lparam = 0;
  };
  std::vector<CallNextRecord> call_next_records;
  LRESULT call_next_return = 777;
  std::unordered_map<HWND, HWND> ancestor_map;

  void Reset() {
    ctrl_down = false;
    shift_down = false;
    fail_next_set_hook = false;
    next_hook_idx = 0;
    installed_proc = nullptr;
    set_hook_calls = 0;
    unhook_calls = 0;
    unhooked_handles.clear();
    call_next_records.clear();
    call_next_return = 777;
    ancestor_map.clear();
  }
};

static FakeWin32State g_win32;

static SHORT GetKeyState(int vk) {
  if (vk == VK_CONTROL) return g_win32.ctrl_down ? static_cast<SHORT>(0x8000) : 0;
  if (vk == VK_SHIFT) return g_win32.shift_down ? static_cast<SHORT>(0x8000) : 0;
  return 0;
}

static DWORD GetCurrentThreadId() { return g_win32.thread_id; }

static HHOOK SetWindowsHookExW(int id_hook, HOOKPROC proc, void* hmod, DWORD tid) {
  assert(id_hook == WH_GETMESSAGE);
  assert(hmod == nullptr);
  assert(tid == g_win32.thread_id);
  ++g_win32.set_hook_calls;
  if (g_win32.fail_next_set_hook) {
    g_win32.fail_next_set_hook = false;
    return nullptr;
  }
  g_win32.installed_proc = proc;
  assert(g_win32.next_hook_idx < 8);
  return &g_win32.hook_pool[g_win32.next_hook_idx++];
}

static BOOL UnhookWindowsHookEx(HHOOK hook) {
  ++g_win32.unhook_calls;
  g_win32.unhooked_handles.push_back(hook);
  return 1;
}

static LRESULT CallNextHookEx(HHOOK hook, int code, WPARAM wparam, LPARAM lparam) {
  g_win32.call_next_records.push_back({hook, code, wparam, lparam});
  return g_win32.call_next_return;
}

static HWND GetAncestor(HWND hwnd, UINT flags) {
  assert(flags == GA_ROOT);
  auto it = g_win32.ancestor_map.find(hwnd);
  return it != g_win32.ancestor_map.end() ? it->second : hwnd;
}

namespace base {
struct Location {};
#define FROM_HERE base::Location{}
struct TimeDelta {
  int ms = 0;
};
inline TimeDelta Milliseconds(int ms) { return {ms}; }

template <typename Sig>
class RepeatingCallback;

template <typename R, typename... Args>
class RepeatingCallback<R(Args...)> {
 public:
  RepeatingCallback() = default;
  RepeatingCallback(const RepeatingCallback&) = default;
  RepeatingCallback(RepeatingCallback&&) = default;
  RepeatingCallback& operator=(const RepeatingCallback&) = default;
  RepeatingCallback& operator=(RepeatingCallback&&) = default;
  template <typename F,
            std::enable_if_t<!std::is_same_v<std::decay_t<F>, RepeatingCallback>,
                             int> = 0>
  RepeatingCallback(F&& f) : fn_(std::forward<F>(f)) {}
  explicit operator bool() const { return static_cast<bool>(fn_); }
  R Run(Args... args) const { return fn_(std::forward<Args>(args)...); }

 private:
  std::function<R(Args...)> fn_;
};

using RepeatingClosure = RepeatingCallback<void()>;

template <typename T>
T* Unretained(T* ptr) {
  return ptr;
}

template <typename T>
RepeatingClosure BindRepeating(void (T::*method)(), T* obj) {
  return RepeatingClosure([obj, method]() { (obj->*method)(); });
}

class RepeatingTimer {
 public:
  static inline std::vector<RepeatingTimer*> active_timers;

  ~RepeatingTimer() { Stop(); }
  void Start(Location, TimeDelta, RepeatingClosure cb) {
    cb_ = std::move(cb);
    running_ = true;
    if (std::find(active_timers.begin(), active_timers.end(), this) ==
        active_timers.end()) {
      active_timers.push_back(this);
    }
  }
  void Stop() {
    running_ = false;
    cb_ = {};
    active_timers.erase(
        std::remove(active_timers.begin(), active_timers.end(), this),
        active_timers.end());
  }
  bool IsRunning() const { return running_; }
  void FireForTest() {
    if (!running_ || !cb_) return;
    auto cb = cb_;
    cb.Run();
  }

 private:
  RepeatingClosure cb_;
  bool running_ = false;
};

template <typename Source, typename Observer>
class ScopedMultiSourceObservation {
 public:
  explicit ScopedMultiSourceObservation(Observer* observer) : observer_(observer) {}
  ~ScopedMultiSourceObservation() { RemoveAllObservations(); }
  void AddObservation(Source* src) {
    if (!IsObservingSource(src)) {
      sources_.push_back(src);
      src->AddObserver(observer_);
    }
  }
  bool IsObservingSource(Source* src) const {
    return std::find(sources_.begin(), sources_.end(), src) != sources_.end();
  }
  void RemoveObservation(Source* src) {
    auto it = std::find(sources_.begin(), sources_.end(), src);
    if (it != sources_.end()) {
      src->RemoveObserver(observer_);
      sources_.erase(it);
    }
  }
  void RemoveAllObservations() {
    for (Source* src : sources_) src->RemoveObserver(observer_);
    sources_.clear();
  }

 private:
  Observer* observer_ = nullptr;
  std::vector<Source*> sources_;
};
}  // namespace base

namespace ui {
enum class EventType { kKeyPressed, kKeyReleased };
enum KeyboardCode {
  VKEY_TAB = 0x09,
  VKEY_CONTROL = 0x11,
  VKEY_ESCAPE = 0x1B,
  VKEY_LCONTROL = 0xA2,
  VKEY_RCONTROL = 0xA3,
};
class KeyEvent {
 public:
  EventType type() const { return type_; }
  KeyboardCode key_code() const { return code_; }
  bool is_repeat() const { return repeat_; }
  bool IsControlDown() const { return ctrl_; }
  bool IsShiftDown() const { return shift_; }
  void SetHandled() { handled_ = true; }
  void StopPropagation() { stopped_ = true; }
  EventType type_ = EventType::kKeyPressed;
  KeyboardCode code_ = VKEY_TAB;
  bool repeat_ = false;
  bool ctrl_ = false;
  bool shift_ = false;
  bool handled_ = false;
  bool stopped_ = false;
};
class EventHandler {
 public:
  virtual ~EventHandler() = default;
  virtual void OnKeyEvent(KeyEvent* event) = 0;
};
struct EventTarget {
  enum class Priority { kSystem };
};
}  // namespace ui

namespace aura {
class Window;
class WindowObserver {
 public:
  virtual ~WindowObserver() = default;
  virtual void OnWindowDestroying(Window* window) = 0;
};
class Window {
 public:
  Window* root_window = nullptr;
  std::vector<ui::EventHandler*> pre_target_handlers;
  std::vector<WindowObserver*> observers;

  Window* GetRootWindow() { return root_window; }
  void AddPreTargetHandler(ui::EventHandler* h, ui::EventTarget::Priority) {
    pre_target_handlers.push_back(h);
  }
  void RemovePreTargetHandler(ui::EventHandler* h) {
    pre_target_handlers.erase(
        std::remove(pre_target_handlers.begin(), pre_target_handlers.end(), h),
        pre_target_handlers.end());
  }
  void AddObserver(WindowObserver* obs) { observers.push_back(obs); }
  void RemoveObserver(WindowObserver* obs) {
    observers.erase(std::remove(observers.begin(), observers.end(), obs),
                    observers.end());
  }
  void NotifyDestroying() {
    auto copy = observers;
    for (WindowObserver* obs : copy) obs->OnWindowDestroying(this);
  }
};
}  // namespace aura

namespace views {
struct Widget {
  aura::Window* native_window = nullptr;
  HWND hwnd = nullptr;
  aura::Window* GetNativeWindow() { return native_window; }
};
inline HWND HWNDForWidget(Widget* w) { return w ? w->hwnd : nullptr; }
}  // namespace views

namespace zan {
struct MruSwitcherMonitorCallbacks {
  base::RepeatingCallback<void(MruStepDirection)> on_step;
  base::RepeatingClosure on_modifier_released;
  base::RepeatingClosure on_cancel;
};
class ZanMruSwitcherPlatformMonitor {
 public:
  virtual ~ZanMruSwitcherPlatformMonitor() = default;
  virtual void AttachOverlayWidget(views::Widget* overlay_widget) = 0;
};
std::unique_ptr<ZanMruSwitcherPlatformMonitor> CreateMruSwitcherPlatformMonitor(
    const std::vector<views::Widget*>& session_widgets,
    MruSwitcherMonitorCallbacks callbacks);
bool IsMruModifierCurrentlyDownPlatform();
}  // namespace zan

"""
    + WIN_MONITOR_SLICE
    + r"""

namespace {

constexpr LPARAM kFreshLParam = 0x000F0001;
constexpr LPARAM kRepeatLParam =
    static_cast<LPARAM>(uint64_t{1} << 30) | 0x000F0001;

// Group 1: Re-entrant synchronous destruction inside on_cancel and
// on_modifier_released clears msg->message = WM_NULL first (for consumed
// actions), calls CallNextHookEx with the saved HHOOK, and has 0 UAF under
// ASan/UBSan. Also verifies g_active_win_mru_monitor == this guard.
void TestGroup1ReentrantSyncDestroy() {
  // 1a) Synchronous delete inside on_cancel (Escape).
  {
    g_win32.Reset();
    FakeHwnd root_hwnd, child_hwnd;
    g_win32.ancestor_map[&child_hwnd] = &root_hwnd;
    aura::Window win;
    views::Widget widget{&win, &root_hwnd};

    std::unique_ptr<zan::ZanMruSwitcherPlatformMonitor> monitor;
    MSG msg{&child_hwnd, WM_KEYDOWN, VK_ESCAPE, kFreshLParam};
    bool cancel_called = false;
    UINT msg_at_cancel = 0xFFFF;

    zan::MruSwitcherMonitorCallbacks cbs;
    cbs.on_cancel = [&]() {
      cancel_called = true;
      msg_at_cancel = msg.message;
      monitor.reset();  // Synchronously destroy WinMruSwitcherMonitor!
    };

    monitor = zan::CreateMruSwitcherPlatformMonitor({&widget}, std::move(cbs));
    assert(g_win32.set_hook_calls == 1 && g_win32.installed_proc != nullptr);
    const HHOOK saved_hook = &g_win32.hook_pool[0];
    assert(win.pre_target_handlers.size() == 1);

    const LRESULT ret = g_win32.installed_proc(
        HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&msg));
    assert(ret == g_win32.call_next_return);
    assert(cancel_called);
    assert(msg_at_cancel == WM_NULL);
    assert(msg.message == WM_NULL);
    assert(monitor == nullptr);
    assert(g_win32.unhook_calls == 1 && g_win32.unhooked_handles[0] == saved_hook);
    assert(win.pre_target_handlers.empty());
    assert(g_win32.call_next_records.size() == 1);
    assert(g_win32.call_next_records[0].hook == saved_hook);
    assert(g_win32.call_next_records[0].code == HC_ACTION);
    assert(g_win32.call_next_records[0].wparam == PM_REMOVE);
    assert(g_win32.call_next_records[0].lparam == reinterpret_cast<LPARAM>(&msg));
    assert(base::RepeatingTimer::active_timers.empty());
  }

  // 1b) Synchronous delete inside on_modifier_released (Ctrl key-up).
  {
    g_win32.Reset();
    g_win32.ctrl_down = false;
    FakeHwnd root_hwnd, child_hwnd;
    g_win32.ancestor_map[&child_hwnd] = &root_hwnd;
    aura::Window win;
    views::Widget widget{&win, &root_hwnd};

    std::unique_ptr<zan::ZanMruSwitcherPlatformMonitor> monitor;
    MSG msg{&child_hwnd, WM_KEYUP, VK_CONTROL, kFreshLParam};
    bool released_called = false;
    UINT msg_at_release = 0;

    zan::MruSwitcherMonitorCallbacks cbs;
    cbs.on_modifier_released = [&]() {
      released_called = true;
      msg_at_release = msg.message;
      monitor.reset();  // Synchronously destroy WinMruSwitcherMonitor!
    };

    monitor = zan::CreateMruSwitcherPlatformMonitor({&widget}, std::move(cbs));
    const HHOOK saved_hook = &g_win32.hook_pool[0];

    const LRESULT ret = g_win32.installed_proc(
        HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&msg));
    assert(ret == g_win32.call_next_return);
    assert(released_called);
    // Modifier release is NOT consumed, so msg->message remains WM_KEYUP.
    assert(msg_at_release == WM_KEYUP && msg.message == WM_KEYUP);
    assert(monitor == nullptr);
    assert(g_win32.unhook_calls == 1 && g_win32.unhooked_handles[0] == saved_hook);
    assert(g_win32.call_next_records.size() == 1);
    assert(g_win32.call_next_records[0].hook == saved_hook);
  }

  // 1c) g_active_win_mru_monitor == this guard: destroying an older monitor
  //     does not clobber a newer active monitor.
  {
    g_win32.Reset();
    g_win32.ctrl_down = true;
    FakeHwnd root_hwnd;
    aura::Window win1, win2;
    views::Widget w1{&win1, &root_hwnd}, w2{&win2, &root_hwnd};
    int steps_a = 0, steps_b = 0;

    zan::MruSwitcherMonitorCallbacks cbs_a;
    cbs_a.on_step = [&](zan::MruStepDirection) { ++steps_a; };
    auto mon_a = zan::CreateMruSwitcherPlatformMonitor({&w1}, std::move(cbs_a));

    zan::MruSwitcherMonitorCallbacks cbs_b;
    cbs_b.on_step = [&](zan::MruStepDirection) { ++steps_b; };
    auto mon_b = zan::CreateMruSwitcherPlatformMonitor({&w2}, std::move(cbs_b));

    mon_a.reset();  // Must NOT clear g_active_win_mru_monitor (now mon_b).
    MSG msg{&root_hwnd, WM_KEYDOWN, VK_TAB, kFreshLParam};
    g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&msg));
    assert(steps_a == 0 && steps_b == 1 && msg.message == WM_NULL);
  }
}

// Group 2: PM_NOREMOVE, non-HC_ACTION, non-session HWND, and hwnd == nullptr
// are never consumed and never trigger callbacks.
void TestGroup2PmNoRemoveAndHwndIsolation() {
  g_win32.Reset();
  g_win32.ctrl_down = true;

  FakeHwnd session_root, session_child, foreign_root, foreign_child;
  g_win32.ancestor_map[&session_child] = &session_root;
  g_win32.ancestor_map[&foreign_child] = &foreign_root;

  aura::Window win;
  views::Widget widget{&win, &session_root};

  int steps = 0, cancels = 0, releases = 0;
  zan::MruSwitcherMonitorCallbacks cbs;
  cbs.on_step = [&](zan::MruStepDirection) { ++steps; };
  cbs.on_cancel = [&]() { ++cancels; };
  cbs.on_modifier_released = [&]() { ++releases; };

  auto monitor = zan::CreateMruSwitcherPlatformMonitor({&widget}, std::move(cbs));
  const HHOOK saved_hook = &g_win32.hook_pool[0];

  // 2a) PeekMessage(..., PM_NOREMOVE): must not consume or step.
  MSG peek_msg{&session_child, WM_KEYDOWN, VK_TAB, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_NOREMOVE, reinterpret_cast<LPARAM>(&peek_msg));
  assert(peek_msg.message == WM_KEYDOWN);
  assert(steps == 0 && cancels == 0 && releases == 0);
  assert(g_win32.call_next_records.back().hook == saved_hook);

  // 2b) Negative hook code (< 0, != HC_ACTION): must forward without handling.
  MSG neg_msg{&session_child, WM_KEYDOWN, VK_TAB, kFreshLParam};
  g_win32.installed_proc(-1, PM_REMOVE, reinterpret_cast<LPARAM>(&neg_msg));
  assert(neg_msg.message == WM_KEYDOWN);
  assert(steps == 0 && cancels == 0 && releases == 0);

  // 2c) Non-session window (foreign HWND): must not consume or trigger.
  MSG foreign_tab{&foreign_child, WM_KEYDOWN, VK_TAB, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&foreign_tab));
  assert(foreign_tab.message == WM_KEYDOWN);
  MSG foreign_esc{&foreign_root, WM_KEYDOWN, VK_ESCAPE, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&foreign_esc));
  assert(foreign_esc.message == WM_KEYDOWN);
  assert(steps == 0 && cancels == 0 && releases == 0);

  // 2d) msg.hwnd == nullptr and lparam == 0: safely ignored.
  MSG null_hwnd_msg{nullptr, WM_KEYDOWN, VK_TAB, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&null_hwnd_msg));
  assert(null_hwnd_msg.message == WM_KEYDOWN);
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, 0);
  assert(steps == 0 && cancels == 0 && releases == 0);

  // 2e) Control check: same message on session_child with PM_REMOVE DOES step.
  MSG ok_msg{&session_child, WM_KEYDOWN, VK_TAB, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&ok_msg));
  assert(ok_msg.message == WM_NULL && steps == 1);
}

// Group 3: Shared vs independent root HWND destruction and SetWindowsHookExW
// returning nullptr fallback.
void TestGroup3MultiWidgetHwndRefcountAndHookFailFallback() {
  // 3a) Two widgets share root_shared; a third widget owns root_other.
  {
    g_win32.Reset();
    g_win32.ctrl_down = true;
    FakeHwnd root_shared, child_shared, root_other, child_other;
    g_win32.ancestor_map[&child_shared] = &root_shared;
    g_win32.ancestor_map[&child_other] = &root_other;

    aura::Window win1, win2, win3;
    views::Widget w1{&win1, &root_shared};
    views::Widget w2{&win2, &root_shared};
    views::Widget w3{&win3, &root_other};

    int steps = 0;
    zan::MruSwitcherMonitorCallbacks cbs;
    cbs.on_step = [&](zan::MruStepDirection) { ++steps; };

    auto monitor = zan::CreateMruSwitcherPlatformMonitor({&w1, &w2}, std::move(cbs));
    monitor->AttachOverlayWidget(&w3);

    // Destroy win1: root_shared is still referenced by win2 -> stays allowed.
    win1.NotifyDestroying();
    assert(win1.pre_target_handlers.empty());
    MSG m1{&child_shared, WM_KEYDOWN, VK_TAB, kFreshLParam};
    g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&m1));
    assert(m1.message == WM_NULL && steps == 1);

    // Destroy win2: root_shared has 0 remaining refs -> removed; root_other remains.
    win2.NotifyDestroying();
    MSG m2{&child_shared, WM_KEYDOWN, VK_TAB, kFreshLParam};
    g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&m2));
    assert(m2.message == WM_KEYDOWN && steps == 1);

    MSG m3{&child_other, WM_KEYDOWN, VK_TAB, kFreshLParam};
    g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&m3));
    assert(m3.message == WM_NULL && steps == 2);

    // Destroy win3: root_other removed as well.
    win3.NotifyDestroying();
    MSG m4{&child_other, WM_KEYDOWN, VK_TAB, kFreshLParam};
    g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&m4));
    assert(m4.message == WM_KEYDOWN && steps == 2);
  }

  // 3b) SetWindowsHookExW returns nullptr: destructor must NOT call
  //     UnhookWindowsHookEx(nullptr), and modifier_poll_timer_ fallback still works.
  {
    g_win32.Reset();
    g_win32.ctrl_down = true;
    g_win32.fail_next_set_hook = true;

    FakeHwnd root_hwnd;
    aura::Window win;
    views::Widget widget{&win, &root_hwnd};

    std::unique_ptr<zan::ZanMruSwitcherPlatformMonitor> monitor;
    int releases = 0;
    zan::MruSwitcherMonitorCallbacks cbs;
    cbs.on_modifier_released = [&]() {
      ++releases;
      monitor.reset();  // Also verify sync destruction from poll fallback.
    };

    monitor = zan::CreateMruSwitcherPlatformMonitor({&widget}, std::move(cbs));
    assert(g_win32.set_hook_calls == 1);
    assert(base::RepeatingTimer::active_timers.size() == 1);
    base::RepeatingTimer* poll_timer = base::RepeatingTimer::active_timers[0];

    // Ctrl still down -> timer tick is a no-op.
    poll_timer->FireForTest();
    assert(releases == 0 && monitor != nullptr);

    // Ctrl released -> timer tick triggers on_modifier_released & destroys monitor.
    g_win32.ctrl_down = false;
    poll_timer->FireForTest();
    assert(releases == 1 && monitor == nullptr);
    assert(g_win32.unhook_calls == 0);
    assert(base::RepeatingTimer::active_timers.empty());
  }
}

// Group 4: WM_NULL consumption prevents double-dispatch to PreTargetHandler /
// child HWNDs, while non-consumed messages preserve msg->message untouched.
void TestGroup4WmNullConsumptionPreservesNonConsumed() {
  g_win32.Reset();
  g_win32.ctrl_down = true;

  FakeHwnd root_hwnd, child_hwnd;
  g_win32.ancestor_map[&child_hwnd] = &root_hwnd;
  aura::Window win;
  views::Widget widget{&win, &root_hwnd};

  std::vector<zan::MruStepDirection> dirs;
  int cancels = 0, releases = 0;
  zan::MruSwitcherMonitorCallbacks cbs;
  cbs.on_step = [&](zan::MruStepDirection d) { dirs.push_back(d); };
  cbs.on_cancel = [&]() { ++cancels; };
  cbs.on_modifier_released = [&]() { ++releases; };

  auto monitor = zan::CreateMruSwitcherPlatformMonitor({&widget}, std::move(cbs));

  // Consumed: Ctrl+Tab forward -> WM_NULL.
  MSG fwd{&child_hwnd, WM_KEYDOWN, VK_TAB, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&fwd));
  assert(fwd.message == WM_NULL);
  assert(dirs.size() == 1 && dirs.back() == zan::MruStepDirection::kForward);

  // Consumed: Ctrl+Shift+Tab backward -> WM_NULL.
  g_win32.shift_down = true;
  MSG bwd{&child_hwnd, WM_KEYDOWN, VK_TAB, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&bwd));
  assert(bwd.message == WM_NULL);
  assert(dirs.size() == 2 && dirs.back() == zan::MruStepDirection::kBackward);
  g_win32.shift_down = false;

  // Consumed: auto-repeat Tab (kConsumeNoop) -> WM_NULL, no extra step.
  MSG rep{&child_hwnd, WM_KEYDOWN, VK_TAB, kRepeatLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&rep));
  assert(rep.message == WM_NULL && dirs.size() == 2);

  // Consumed: Escape -> WM_NULL.
  MSG esc{&child_hwnd, WM_KEYDOWN, VK_ESCAPE, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&esc));
  assert(esc.message == WM_NULL && cancels == 1);

  // Non-consumed: unrelated key (VK_RETURN) and WM_CHAR preserve msg->message.
  MSG ret_key{&child_hwnd, WM_KEYDOWN, VK_RETURN, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&ret_key));
  assert(ret_key.message == WM_KEYDOWN);

  MSG char_msg{&child_hwnd, WM_CHAR, VK_TAB, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&char_msg));
  assert(char_msg.message == WM_CHAR);

  // Non-consumed: Ctrl release triggers callback but keeps WM_KEYUP intact.
  g_win32.ctrl_down = false;
  MSG ctrl_up{&child_hwnd, WM_KEYUP, VK_CONTROL, kFreshLParam};
  g_win32.installed_proc(HC_ACTION, PM_REMOVE, reinterpret_cast<LPARAM>(&ctrl_up));
  assert(ctrl_up.message == WM_KEYUP && releases == 1);
}

}  // namespace

int main() {
  TestGroup1ReentrantSyncDestroy();
  TestGroup2PmNoRemoveAndHwndIsolation();
  TestGroup3MultiWidgetHwndRefcountAndHookFailFallback();
  TestGroup4WmNullConsumptionPreservesNonConsumed();
  std::cout << "mru_switcher_win_hook_test OK\n";
  return 0;
}
"""
)


def main() -> int:
  check_source_contracts()
  out = compile_and_run(HARNESS, "mru_switcher_host_test", capture_output=True)
  assert "mru_switcher_host_test OK" in out, out
  win_out = compile_and_run(WIN_HOOK_HARNESS, "mru_switcher_win_hook_test", capture_output=True)
  assert "mru_switcher_win_hook_test OK" in win_out, win_out
  print("mru_switcher_host_test.py OK")
  return 0


if __name__ == "__main__":
  sys.exit(main())
