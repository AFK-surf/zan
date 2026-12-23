#!/usr/bin/env python3
"""Production C++20 regression test for `ZanInvarSidebar` pin and audio notifications.

Extracts the M160 `OnTabPinnedStateChanged(tabs::TabHandle)` / `OnTabAudioChanged`
overrides from `zan_invar_sidebar.{h,cc}` (the pinned engine is M160, so only that
branch is compiled) and verifies the snapshot push, coalescing, and that audio-only
notifications publish the current mute and audible bits for a background tab without
a selection or command event. (`ZanShellView::CopyCurrentUrl` is covered by
multiprofile_ux_test.py's copy-URL probe.)
"""

from pathlib import Path
from tempfile import TemporaryDirectory
import re
import sys

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice as take

SIDEBAR_H = (ZAN_DIR / "zan_invar_sidebar.h").read_text(encoding="utf-8")
SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")


PIN_HDR_BLOCK = re.search(
    r"#if CHROME_VERSION_MAJOR >= 160\n.*?#endif\n", SIDEBAR_H, re.S
)
PIN_CC_BLOCK = re.search(
    r"#if CHROME_VERSION_MAJOR >= 160\nvoid ZanInvarSidebar::OnTabPinnedStateChanged.*?#endif\n",
    SIDEBAR_CC,
    re.S,
)
assert PIN_HDR_BLOCK and PIN_CC_BLOCK, "Missing CHROME_VERSION_MAJOR >= 160 OnTabPinnedStateChanged"

def make_m160_pin_harness() -> str:
    general = take(SIDEBAR_CC, "void ZanInvarSidebar::OnTabChangedAt(", "#if CHROME_VERSION_MAJOR")
    push = take(SIDEBAR_CC, "void ZanInvarSidebar::PushSnapshot()", "std::string ZanInvarSidebar::GetFaviconScopeKey")
    schedule = take(SIDEBAR_CC, "void ZanInvarSidebar::ScheduleCoalescedSnapshot()", "void ZanInvarSidebar::OnTabStripModelChanged")
    return stubs.STD_INCLUDES + r"""#include <array>
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"

#define BUILDFLAG(X) 0
#define FROM_HERE 0
struct NullLog {
  template <class T> NullLog& operator<<(const T&) { return *this; }
};
#define VLOG(n) NullLog()

namespace base {
using DictValue = std::string;
std::optional<std::string> WriteJson(const DictValue& v) { return v; }
int Milliseconds(int value) { return value; }
template<class T> auto BindOnce(void (T::*method)(), T* target) {
  return [=] { (target->*method)(); };
}
}

struct FakeTimer {
  std::function<void()> pending;
  int starts = 0;
  void Start(int, int ms, std::function<void()> cb) {
    assert(ms == 16);
    ++starts;
    pending = std::move(cb);
  }
  void Stop() { pending = nullptr; }
  void Fire() { if (auto cb = std::exchange(pending, nullptr)) cb(); }
};

struct ZanInvarLoader {
  std::vector<std::string> snapshots;
  static ZanInvarLoader* ForSidebar() { return Get(); }
  static ZanInvarLoader* Get() { static ZanInvarLoader loader; return &loader; }
  bool is_loaded() { return true; }
  auto push_snapshot() {
    return [this](int, const char* data, uint32_t len) { snapshots.emplace_back(data, len); };
  }
};

namespace tabs {
struct AudioState {
  bool audible = false;
  bool muted = false;
};
struct TabInterface { AudioState audio; TabInterface* GetContents() { return this; } };
class TabHandle {
 public:
  explicit TabHandle(TabInterface* t) : t_(t) {}
  TabInterface* Get() const { return t_; }
 private:
  TabInterface* t_;
};
}  // namespace tabs

class TabStripModelObserver {
 public:
  virtual ~TabStripModelObserver() = default;
  virtual void OnTabPinnedStateChanged(tabs::TabHandle) {}
  virtual void OnTabAudioChanged(tabs::TabInterface*) {}
};

enum class TabChangeType { kAll };
class ZanInvarSidebar : public TabStripModelObserver {
 public:
  std::array<tabs::TabInterface, 3> tabs{};
  int builds = 0;
  void SyncTopToolbar(const base::DictValue&) {}
  base::DictValue BuildSnapshot() {
    ++builds;
    std::string rows;
    for (const auto& tab : tabs) {
      rows += tab.audio.audible ? '1' : '0';
      rows += tab.audio.muted ? '1' : '0';
    }
    return rows;
  }
  int surface_id_ = 1;
  ZanInvarLoader* SurfaceLoader() const { return ZanInvarLoader::ForSidebar(); }
  bool initial_snapshot_pushed_ = false;
  zan::ZanSnapshotGate snapshot_gate_;
  zan::SnapshotBatch snapshot_batch_;
  zan::SnapshotCounters snapshot_counters_;
  FakeTimer snapshot_coalesce_timer_;
  struct Shell { void NotifyOverlaySnapshotUpdated(const base::DictValue&) {} };
  Shell* shell_view_ = nullptr;
  struct WeakFactory {
    ZanInvarSidebar* sidebar;
    ZanInvarSidebar* GetWeakPtr() { return sidebar; }
  } weak_factory_{this};
  int GetFaviconScopeKey() { return 0; }
  void OnAsyncFaviconPushed() {}
  template <class... Args>
  bool SyncFaviconForWebContents(tabs::TabInterface*, int, Args&&...) { return false; }
  struct MockModel {
    static constexpr int kNoTab = -1;
    int count() const { return 0; }
    int GetIndexOfTab(tabs::TabInterface*) const { return kNoTab; }
  };
  using TabStripModel = MockModel;
  TabStripModel* observed_model_ = nullptr;
  void SyncPinnedUrlForTab(TabStripModel*, int) {}
  void KeepPinCurrent(tabs::TabInterface*) {}
  void PushSnapshot();
  void ScheduleCoalescedSnapshot();
  void OnTabChangedAt(tabs::TabInterface*, TabChangeType);
""" + PIN_HDR_BLOCK.group(0) + "};\n" + push + schedule + general + PIN_CC_BLOCK.group(0) + r"""

int main() {
  ZanInvarSidebar sidebar;
  auto& tabs = sidebar.tabs;
  auto& snapshots = ZanInvarLoader::Get()->snapshots;
  TabStripModelObserver* obs = &sidebar;
  obs->OnTabPinnedStateChanged(tabs::TabHandle(&tabs[0]));
  obs->OnTabPinnedStateChanged(tabs::TabHandle(nullptr));
  assert(sidebar.builds == 2);
  assert(snapshots == std::vector<std::string>{"000000"});

  sidebar.builds = 0;
  snapshots.clear();
  auto& timer = sidebar.snapshot_coalesce_timer_;
  // M160 processes general and audio invalidations together on navigation.
  for (auto& tab : tabs) {
    sidebar.OnTabChangedAt(&tab, TabChangeType::kAll);
    obs->OnTabAudioChanged(&tab);
  }
  tabs[0].audio.muted = true;
  obs->OnTabAudioChanged(&tabs[0]);
  tabs[1].audio = {true, true};
  obs->OnTabAudioChanged(&tabs[1]);
  tabs[2].audio.audible = true;
  obs->OnTabAudioChanged(&tabs[2]);
  timer.Fire();
  std::cout << "Mixed notifications: builds=" << sidebar.builds
            << " timer starts=" << timer.starts << std::endl;
  assert(sidebar.builds == 1 && timer.starts == 1);
  assert(snapshots == std::vector<std::string>{"011110"});

  // Even if JSON deduplication drops a quiet batch, construction costs count.
  for (auto& tab : tabs) {
    sidebar.OnTabChangedAt(&tab, TabChangeType::kAll);
    obs->OnTabAudioChanged(&tab);
  }
  assert(sidebar.builds == 1);
  timer.Fire();
  assert(sidebar.builds == 2 && timer.starts == 2 && snapshots.size() == 1);

  // Audio-only transitions on a background tab need no RPC or selection event.
  const std::vector<tabs::AudioState> transitions = {
      {false, true}, {false, false}, {true, false}, {true, true}, {false, true}, {false, false}};
  snapshots.clear();
  for (auto state : transitions) {
    tabs[2].audio = state;
    obs->OnTabAudioChanged(&tabs[2]);
    timer.Fire();
  }
  const std::vector<std::string> expected = {
      "011101", "011100", "011110", "011111", "011101", "011100"};
  assert(snapshots == expected);
  assert(sidebar.builds == 8 && timer.starts == 8);
  sidebar.OnTabChangedAt(&tabs[0], TabChangeType::kAll);
  assert(sidebar.builds == 8);
  timer.Fire();
  assert(sidebar.builds == 9 && timer.starts == 9 && snapshots == expected);
  std::cout << "ON_TAB_PINNED_M" << CHROME_VERSION_MAJOR << "_PASS\n";
}
"""


def main() -> int:
    with TemporaryDirectory() as td:
        compile_and_run(make_m160_pin_harness(), "pin_m160", tmp_dir=Path(td),
                        defines=["CHROME_VERSION_MAJOR=160"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
