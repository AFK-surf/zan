#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SNAPSHOT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SNAPSHOT_POLICY_H_

#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace zan {

// Frame-level coalescing window (60 Hz) for active-tab updates and burst
// tab-strip structural changes.
inline constexpr int64_t kSidebarSnapshotCoalesceWindowMs = 16;

// Low-frequency coalescing window (<= 5 Hz) for non-active background tab
// metadata updates (e.g. background document.title churn).
inline constexpr int64_t kSidebarBackgroundTabCoalesceWindowMs = 200;

enum class SidebarSnapshotCoalesceTier {
  kNone,
  kFast,
  kBackground,
};

enum class SidebarSnapshotScheduleAction {
  kNoOp,
  kArmFast,
  kArmBackground,
};

inline constexpr int64_t SidebarSnapshotCoalesceDelayMs(
    SidebarSnapshotCoalesceTier tier) noexcept {
  return tier == SidebarSnapshotCoalesceTier::kBackground
             ? kSidebarBackgroundTabCoalesceWindowMs
             : kSidebarSnapshotCoalesceWindowMs;
}

inline constexpr int64_t SaturatingAddMs(int64_t base_ms,
                                         int64_t delta_ms) noexcept {
  if (delta_ms > 0 &&
      base_ms > std::numeric_limits<int64_t>::max() - delta_ms) {
    return std::numeric_limits<int64_t>::max();
  }
  if (delta_ms < 0 &&
      base_ms < std::numeric_limits<int64_t>::min() - delta_ms) {
    return std::numeric_limits<int64_t>::min();
  }
  return base_ms + delta_ms;
}

// Exact non-negative elapsed milliseconds when `to_ms >= from_ms`, computed in
// uint64_t so extreme int64_t timestamps never trigger signed overflow.
inline constexpr uint64_t ElapsedMsUnsigned(int64_t from_ms,
                                            int64_t to_ms) noexcept {
  return static_cast<uint64_t>(to_ms) - static_cast<uint64_t>(from_ms);
}

inline constexpr uint8_t PackTabAudioBits(bool audible, bool muted) noexcept {
  return static_cast<uint8_t>((audible ? 1u : 0u) | (muted ? 2u : 0u));
}

// Updates cached 2-bit audio state for a tab (unseen tabs default to 0 =
// silent & unmuted so initial silent title updates do not spuriously trigger
// fast-tier, while a first-seen audible/muted tab does). Returns true iff the
// audible/muted state changed.
inline bool UpdateTabAudioBits(uint8_t& cached_bits,
                               bool audible,
                               bool muted) noexcept {
  const uint8_t next = PackTabAudioBits(audible, muted);
  const bool changed = (cached_bits != next);
  cached_bits = next;
  return changed;
}

// Replaces `baseline` with `live_entries` (collected during a sidebar-published
// BuildSnapshot) so surface reattach/reset, direct mute pushes, and
// TabStripModel rebinds all keep an exact per-tab audio baseline and drop
// stale keys from previous models, while non-sidebar BuildSnapshot(nullptr)
// callers leave the sidebar baseline untouched.
template <typename MapT>
inline void ReplaceTabAudioBaseline(
    MapT& baseline,
    const std::vector<std::pair<uintptr_t, uint8_t>>& live_entries) {
  baseline = MapT(live_entries.begin(), live_entries.end());
}

// Classifies an OnTabChangedAt notification into fast (16 ms) or background
// (200 ms) coalescing tier. Active tabs, visible split-view peers, in-batch
// updates, and any audible/muted transition stay on kFast (16 ms) so M159
// (which delivers audio changes via OnTabChangedAt(kAll)) and visible split
// peers never wait 200 ms.
inline constexpr SidebarSnapshotCoalesceTier ClassifyTabChangeCoalesceTier(
    bool is_active_or_visible_split,
    bool audio_state_changed,
    bool inside_batch) noexcept {
  return (!is_active_or_visible_split && !audio_state_changed && !inside_batch)
             ? SidebarSnapshotCoalesceTier::kBackground
             : SidebarSnapshotCoalesceTier::kFast;
}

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
  bool has_selection_push = false;
  int64_t last_selection_push_ms = 0;
  bool pending_from_selection_only = false;
  SidebarSnapshotCoalesceTier pending_tier = SidebarSnapshotCoalesceTier::kNone;
  int64_t pending_deadline_ms = 0;

  // Requests a coalesced snapshot at `requested_tier` (`kFast` or
  // `kBackground`).
  //
  // Preemption & bounded-latency invariants:
  // - Idle -> kFast: arms 16 ms timer.
  // - Idle -> kBackground: arms 200 ms timer.
  // - kBackground -> kFast: promotes to kFast. If already due/overdue
  //   (`now_ms >= pending_deadline_ms`) or <= 16 ms remains, keeps the existing
  //   timer untouched (never cancels and postpones an overdue timer); otherwise
  //   shortens the timer to 16 ms.
  // - kFast -> kBackground: no-op (never lengthens or resets 16 ms timer).
  // - kFast -> kFast / kBackground -> kBackground: no-op (never starves).
  // - Invalid kNone request fails open to kFast.
  SidebarSnapshotScheduleAction RequestSchedule(
      SidebarSnapshotCoalesceTier requested_tier,
      int64_t now_ms,
      bool from_selection_only = false) noexcept {
    if (from_selection_only) {
      pending_from_selection_only = true;
    }
    const SidebarSnapshotCoalesceTier tier =
        requested_tier == SidebarSnapshotCoalesceTier::kBackground
            ? SidebarSnapshotCoalesceTier::kBackground
            : SidebarSnapshotCoalesceTier::kFast;
    if (pending_tier == SidebarSnapshotCoalesceTier::kNone) {
      pending_tier = tier;
      pending_deadline_ms =
          SaturatingAddMs(now_ms, SidebarSnapshotCoalesceDelayMs(tier));
      return tier == SidebarSnapshotCoalesceTier::kBackground
                 ? SidebarSnapshotScheduleAction::kArmBackground
                 : SidebarSnapshotScheduleAction::kArmFast;
    }
    if (pending_tier == SidebarSnapshotCoalesceTier::kBackground &&
        tier == SidebarSnapshotCoalesceTier::kFast) {
      pending_tier = SidebarSnapshotCoalesceTier::kFast;
      if (now_ms >= pending_deadline_ms) {
        return SidebarSnapshotScheduleAction::kNoOp;
      }
      if (ElapsedMsUnsigned(now_ms, pending_deadline_ms) >
          static_cast<uint64_t>(kSidebarSnapshotCoalesceWindowMs)) {
        pending_deadline_ms =
            SaturatingAddMs(now_ms, kSidebarSnapshotCoalesceWindowMs);
        return SidebarSnapshotScheduleAction::kArmFast;
      }
      return SidebarSnapshotScheduleAction::kNoOp;
    }
    return SidebarSnapshotScheduleAction::kNoOp;
  }

  void ClearPending() noexcept {
    pending_tier = SidebarSnapshotCoalesceTier::kNone;
    pending_deadline_ms = 0;
    pending_from_selection_only = false;
  }

  bool HasPending() const noexcept {
    return pending_tier != SidebarSnapshotCoalesceTier::kNone;
  }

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
    // Rapid kSelectionOnly bursts (e.g. 200 continuous tab switches) push the
    // leading edge at 0 ms and coalesce subsequent switches within the 16 ms
    // frame window onto the trailing timer. A fresh switch after >= 16 ms idle,
    // after a non-selection push (kInserted/kRemoved), or on clock rollback stays
    // immediate (0 ms).
    if (ev.change_kind == SidebarTabStripChangeKind::kSelectionOnly) {
      if (!has_selection_push || ev.now_ms < last_selection_push_ms ||
          ElapsedMsUnsigned(last_selection_push_ms, ev.now_ms) >=
              static_cast<uint64_t>(kSidebarSnapshotCoalesceWindowMs)) {
        return SidebarSnapshotPushAction::kPushNow;
      }
      return SidebarSnapshotPushAction::kScheduleCoalesced;
    }
    // Drag reorders (kMoved) and replacements (kReplaced) stay immediate (0 ms).
    if (ev.change_kind != SidebarTabStripChangeKind::kInserted &&
        ev.change_kind != SidebarTabStripChangeKind::kRemoved) {
      return SidebarSnapshotPushAction::kPushNow;
    }
    // Leading edge: first insert/remove after idle pushes at 0 ms.
    // Non-monotonic timestamps fail open to an immediate push.
    if (!has_pushed || ev.now_ms < last_push_ms ||
        ElapsedMsUnsigned(last_push_ms, ev.now_ms) >=
            static_cast<uint64_t>(kSidebarSnapshotCoalesceWindowMs)) {
      return SidebarSnapshotPushAction::kPushNow;
    }
    // Cooldown window active: coalesce burst inserts/removes onto the 16 ms
    // trailing timer.
    return SidebarSnapshotPushAction::kScheduleCoalesced;
  }

  void RecordPush(int64_t now_ms, bool from_selection_only = false) noexcept {
    has_pushed = true;
    last_push_ms = now_ms;
    if (from_selection_only) {
      has_selection_push = true;
      last_selection_push_ms = now_ms;
    } else {
      has_selection_push = false;
    }
  }

  void Reset() noexcept {
    has_pushed = false;
    last_push_ms = 0;
    has_selection_push = false;
    last_selection_push_ms = 0;
    pending_from_selection_only = false;
    pending_tier = SidebarSnapshotCoalesceTier::kNone;
    pending_deadline_ms = 0;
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

// Active tabs and visible split peers sync their favicon immediately (0 ms).
inline constexpr bool ShouldSyncFaviconImmediatelyOnTabChange(
    SidebarTabChangeKind kind,
    bool fast_visible) noexcept {
  return kind != SidebarTabChangeKind::kLoadingOnly && fast_visible;
}

// Background tabs defer favicon sync onto the 200 ms snapshot flush queue so
// background favicon storms cannot bypass background coalescing.
inline constexpr bool ShouldDeferFaviconOnTabChange(
    SidebarTabChangeKind kind,
    bool fast_visible) noexcept {
  return kind != SidebarTabChangeKind::kLoadingOnly && !fast_visible;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SNAPSHOT_POLICY_H_
