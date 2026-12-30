#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SNAPSHOT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SNAPSHOT_POLICY_H_

#include <cstdint>

namespace zan {

// Frame-level coalescing window (60 Hz) for high-frequency tab-strip bursts
// and OnTabChangedAt notifications.
inline constexpr int64_t kSidebarSnapshotCoalesceWindowMs = 16;

// Mirrors Chromium's TabStripModelChange::Type without pulling Chromium
// headers into standalone C++20 policy tests.
enum class SidebarTabStripChangeKind {
  kInserted,
  kRemoved,
  kMoved,
  kReplaced,
  kSelectionOnly,
};

// Mirrors Chromium's TabChangeType (relevant subset) without pulling Chromium
// headers into standalone C++20 policy tests.
enum class SidebarTabChangeKind {
  kAll,
  kLoadingOnly,
};

enum class SidebarSnapshotPushAction {
  kPushNow,
  kScheduleCoalesced,
};

struct SidebarTabStripSnapshotEvent {
  SidebarTabStripChangeKind change_kind =
      SidebarTabStripChangeKind::kSelectionOnly;
  bool active_tab_changed = false;
  bool closing_all = false;
  int remaining_tab_count = 0;
  bool inside_batch = false;
  int64_t now_ms = 0;
};

// Leading-edge + trailing-edge frame coalescing policy for sidebar snapshot
// pushes triggered by TabStripModelChanged.
//
// - Single interactive tab opens/closes after idle (>= 16 ms since last push),
//   interactive tab switches (kSelectionOnly), reorders (kMoved), replacements
//   (kReplaced), and teardown boundaries (closing_all or closing down to <= 1
//   tab) push immediately at 0 ms latency.
// - Continuous kInserted / kRemoved floods within the 16 ms cooldown window
//   (including foreground Target.createTarget bursts where active_tab_changed
//   is also true) coalesce onto the 16 ms trailing timer, collapsing O(N^2)
//   full-snapshot serialization during N-tab floods to O(N) per frame.
struct SidebarSnapshotCoalescePolicy {
  bool has_pushed = false;
  int64_t last_push_ms = 0;

  SidebarSnapshotPushAction DecideTabStripChange(
      const SidebarTabStripSnapshotEvent& ev) const noexcept {
    // Explicit SnapshotBatch holds pushes until batch end; route through
    // PushSnapshot() so SnapshotBatch::Hold() records `held` / `due`.
    if (ev.inside_batch) {
      return SidebarSnapshotPushAction::kPushNow;
    }
    // Closing the window or closing down to the last/empty tab is a
    // synchronous lifecycle boundary (placeholder pruning / teardown).
    if (ev.closing_all ||
        (ev.change_kind == SidebarTabStripChangeKind::kRemoved &&
         ev.remaining_tab_count <= 1)) {
      return SidebarSnapshotPushAction::kPushNow;
    }
    // Interactive tab switches, moves, replacements, and selection-only
    // updates stay immediate (0 ms).
    if (ev.change_kind != SidebarTabStripChangeKind::kInserted &&
        ev.change_kind != SidebarTabStripChangeKind::kRemoved) {
      return SidebarSnapshotPushAction::kPushNow;
    }
    // Leading edge: first insert/remove after idle pushes at 0 ms.
    // Non-monotonic timestamps fail open to an immediate push.
    if (!has_pushed || ev.now_ms < last_push_ms ||
        (ev.now_ms - last_push_ms) >= kSidebarSnapshotCoalesceWindowMs) {
      return SidebarSnapshotPushAction::kPushNow;
    }
    // Cooldown window active: coalesce burst inserts/removes onto the 16 ms
    // trailing timer.
    return SidebarSnapshotPushAction::kScheduleCoalesced;
  }

  void RecordPush(int64_t now_ms) noexcept {
    has_pushed = true;
    last_push_ms = now_ms;
  }

  void Reset() noexcept {
    has_pushed = false;
    last_push_ms = 0;
  }
};

// Loading-only tab notifications never alter favicon or media-session state.
// Skipping SyncFaviconForWebContents and EnsureTabMediaSessionObserved on
// kLoadingOnly avoids redundant bitmap extraction and cache hashing on spinner
// ticks, while callers still run KeepPinCurrent() so pinned titles persist once
// loading finishes.
inline constexpr bool ShouldSyncFaviconAndMediaOnTabChange(
    SidebarTabChangeKind kind) noexcept {
  return kind != SidebarTabChangeKind::kLoadingOnly;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SNAPSHOT_POLICY_H_
