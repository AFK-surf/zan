#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PINNED_TAB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PINNED_TAB_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>

namespace zan {

// Pure C++20 policy for Zen-aligned pinned tab behavior:
// - Recording & preserving a pinned tab's initial URL (`pinnedUrl`)
// - Deciding whether closing a pinned tab unloads/switches or closes
// - Choosing the next focus target after unloading an active pinned tab
// - Validating `resetPinnedTab` visibility and execution
// Zero Chromium header dependencies so offline ASan/UBSan tests compile and
// exercise the exact production logic.

inline constexpr size_t kMaxPinnedTabUrlBytes = 4096;

constexpr std::string_view TrimPinnedTabUrl(std::string_view raw) noexcept {
  while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' ||
                          raw.front() == '\r' || raw.front() == '\n')) {
    raw.remove_prefix(1);
  }
  while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' ||
                          raw.back() == '\r' || raw.back() == '\n')) {
    raw.remove_suffix(1);
  }
  return raw;
}

constexpr bool HasHttpOrHttpsScheme(std::string_view url) noexcept {
  auto eq_ascii_ci = [](std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
      return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
      char ca = a[i];
      if (ca >= 'A' && ca <= 'Z') {
        ca = static_cast<char>(ca - 'A' + 'a');
      }
      if (ca != b[i]) {
        return false;
      }
    }
    return true;
  };
  if (url.size() > 7 && eq_ascii_ci(url.substr(0, 7), "http://")) {
    return true;
  }
  if (url.size() > 8 && eq_ascii_ci(url.substr(0, 8), "https://")) {
    return true;
  }
  return false;
}

// Returns a recordable pinned URL (strictly http:// or https://), or empty if
// the URL uses a non-HTTP(S) scheme (e.g. javascript:, data:, file:, chrome:,
// about:blank) or exceeds the persistence length cap.
constexpr std::string_view NormalizePinnedTabUrl(
    std::string_view raw_url) noexcept {
  const std::string_view trimmed = TrimPinnedTabUrl(raw_url);
  if (trimmed.empty() || trimmed.size() > kMaxPinnedTabUrlBytes) {
    return {};
  }
  if (!HasHttpOrHttpsScheme(trimmed)) {
    return {};
  }
  return trimmed;
}

// Preserves an existing valid pinned URL if already recorded; otherwise
// captures the tab's current URL at pin/restore time.
constexpr std::string_view ResolvePinnedUrlOnPin(
    std::string_view existing_pinned_url,
    std::string_view current_url) noexcept {
  const std::string_view existing = NormalizePinnedTabUrl(existing_pinned_url);
  if (!existing.empty()) {
    return existing;
  }
  return NormalizePinnedTabUrl(current_url);
}

// Executing `resetPinnedTab` is valid whenever the tab is pinned with a valid
// recorded URL and either has navigated away or is currently discarded (so
// resetting an unloaded pinned tab activates and reloads it at `pinnedUrl`).
constexpr bool ShouldExecuteResetPinnedTab(
    bool is_pinned,
    std::string_view pinned_url,
    std::string_view current_url,
    bool is_discarded) noexcept {
  if (!is_pinned) {
    return false;
  }
  const std::string_view recorded = NormalizePinnedTabUrl(pinned_url);
  if (recorded.empty()) {
    return false;
  }
  return is_discarded || recorded != NormalizePinnedTabUrl(current_url);
}

enum class PinnedCloseTrigger {
  kShortcut,         // Ctrl/Cmd+W (IDC_CLOSE_TAB)
  kSidebarRowClose,  // Clicking the row close button (closeTab without force)
  kContextMenuClose, // Explicit "Close Tab" in right-click menu (force=true)
  kBatchClose,       // Multi-select batch close
};

enum class PinnedTabCloseAction {
  kCloseTab,        // Close and remove the tab from the tab strip
  kUnloadAndSwitch, // Keep pinned tab, switch focus away if active, DiscardTab
  kSwitchOrNoop,    // Already-unloaded pinned tab: switch focus away or no-op
};

// The row keeps live active or away-from-home pins. Shortcuts keep every pin.
constexpr PinnedTabCloseAction DecidePinnedTabClose(
    bool is_pinned,
    bool is_discarded,
    PinnedCloseTrigger trigger,
    bool active = false,
    bool away_from_pin = false) noexcept {
  if (trigger == PinnedCloseTrigger::kSidebarRowClose) {
    return is_pinned && !is_discarded && (active || away_from_pin)
               ? PinnedTabCloseAction::kUnloadAndSwitch
               : PinnedTabCloseAction::kCloseTab;
  }
  if (!is_pinned) {
    return PinnedTabCloseAction::kCloseTab;
  }
  if (trigger == PinnedCloseTrigger::kContextMenuClose ||
      trigger == PinnedCloseTrigger::kBatchClose) {
    return PinnedTabCloseAction::kCloseTab;
  }
  return is_discarded ? PinnedTabCloseAction::kSwitchOrNoop
                      : PinnedTabCloseAction::kUnloadAndSwitch;
}

// Closing a wandered pin (its row's minus, or Ctrl/Cmd+W) wakes it at its pin.
constexpr bool ResetOnPinnedWake(PinnedCloseTrigger trigger,
                                 bool essential,
                                 bool away_from_pin) noexcept {
  return (trigger == PinnedCloseTrigger::kSidebarRowClose ||
          trigger == PinnedCloseTrigger::kShortcut) &&
         !essential && away_from_pin;
}

// A pin's Space or folder, held by a window's tab and by the Profile's record.
// `base` is what the two last agreed on (empty: this window has not seen the
// record yet). A move made here is written; one made elsewhere is taken over.
struct PinPlaceMerge {
  std::string_view value;
  bool write = false;
};
constexpr PinPlaceMerge MergePinPlace(bool synced,
                                      std::string_view base,
                                      std::string_view tab,
                                      std::string_view record) noexcept {
  return synced && tab != base ? PinPlaceMerge{tab, tab != record}
                               : PinPlaceMerge{record, false};
}

// What a pinned row is called (Arc / Zen semantics):
// 1. User's explicit custom `name`, if set (stays wherever the tab goes).
// 2. When away from the pinned page, or when live at the pinned page with an
//    explicit document `<title>` (`has_live_page_title`), show `page_title`.
// 3. Otherwise (held back, asleep/discarded, queued to wake at its pin, or
//    waking/loading at its pinned URL before `<title>` arrives), show the
//    saved `pinned_title` if non-empty, else `page_title`.
constexpr std::string_view PinnedRowTitle(
    std::string_view name,
    std::string_view pinned_title,
    std::string_view page_title,
    bool stands_for_pin,
    bool has_live_page_title = false) noexcept {
  if (!name.empty()) {
    return name;
  }
  if (!stands_for_pin) {
    return page_title;
  }
  if (has_live_page_title && !page_title.empty()) {
    return page_title;
  }
  return !pinned_title.empty() ? pinned_title : page_title;
}

struct PinnedSavedTitleInput {
  bool is_asleep = false;
  bool is_loading = false;
  bool is_normal_page = false;
  std::string_view pinned_url;
  std::string_view committed_url;
  // Explicit document `<title>` from NavigationEntry::GetTitle(), never
  // Chromium's formatted-URL fallback from WebContents::GetTitle().
  std::string_view document_title;
};

// Returns the trimmed document title eligible to persist as a pin's fallback
// `title`, or empty when the tab is asleep, loading, non-normal (e.g. error
// page), off its pinned URL, or has no explicit `<title>`.
constexpr std::string_view ResolvePinnedSavedTitle(
    const PinnedSavedTitleInput& in) noexcept {
  if (in.is_asleep || in.is_loading || !in.is_normal_page) {
    return {};
  }
  if (in.pinned_url.empty() || in.committed_url != in.pinned_url) {
    return {};
  }
  return TrimPinnedTabUrl(in.document_title);
}

// Decides whether this window should persist `candidate_title` into the
// Profile's `pinnedTabs` record:
// - Never writes empty candidates, redundant equal values, or a value already
//   in flight from this window (`pending_title`).
// - Always populates a missing/empty stored title.
// - Otherwise writes only when this window's own committed title changed since
//   it last confirmed a sync (`candidate_title != last_synced_title`),
//   repairing stale records on disk while preventing two windows with different
//   live titles for the same pin from ping-ponging writes across SharedStore.
constexpr bool ShouldWritePinnedSavedTitle(
    std::string_view last_synced_title,
    std::string_view pending_title,
    std::string_view stored_title,
    std::string_view candidate_title) noexcept {
  if (candidate_title.empty() || candidate_title == stored_title ||
      candidate_title == pending_title) {
    return false;
  }
  return stored_title.empty() || candidate_title != last_synced_title;
}

// Atomic SharedStore merge guard for `pinnedTabs` title patches:
// When a patch carries `expected_url` (auto-title sync for a specific pinned
// URL), only apply the `title` field if the record on disk still points to
// `expected_url`. Explicit `Replace Pinned URL` patches carry no `expected_url`
// because they update `url` and `title` atomically together.
constexpr bool ShouldApplyPinnedTitlePatch(
    std::string_view expected_url,
    std::string_view current_url) noexcept {
  return expected_url.empty() || current_url == expected_url;
}

struct PinCreateFinish {
  bool remove_cached_pin = false;
  bool reconcile_existing = false;
  bool schedule_resync = false;
};

struct PinTitleWriteFinish {
  bool adopt_title_in_cache = false;
  bool reconcile_from_disk = false;
};

// Per-`(profile_id, pin_id)` write coordinator shared by `SyncPins` and
// `HandlePinEdit`. Keyed by stable `pin_id` so tab discard (`old_id -> new_id`)
// never strands in-flight writes.
struct PinWriteTracker {
  bool creating = false;
  bool resync_after_create = false;
  uint64_t create_gen = 0;
  uint64_t reset_gen = 0;
  std::string confirmed_title;
  std::string pending_title;
  uint64_t title_gen = 0;

  void BeginCreate(uint64_t gen, std::string_view initial_title) {
    creating = true;
    resync_after_create = false;
    create_gen = gen;
    reset_gen = gen;
    confirmed_title.clear();
    pending_title = std::string(initial_title);
    title_gen = gen;
  }

  void BeginTitleWrite(uint64_t gen, std::string_view title) {
    pending_title = std::string(title);
    title_gen = gen;
  }

  void BeginReplace(uint64_t gen, std::string_view title) {
    reset_gen = gen;
    confirmed_title.clear();
    pending_title = std::string(title);
    title_gen = gen;
  }

  void NoteObservedSyncedTitle(std::string_view title) {
    if (!title.empty() && pending_title.empty()) {
      confirmed_title = std::string(title);
    }
  }

  PinCreateFinish FinishCreate(uint64_t gen,
                               bool ok,
                               bool inserted,
                               std::string_view initial_title,
                               bool existing_matches_initial) {
    PinCreateFinish out;
    if (!creating || create_gen != gen) {
      return out;
    }
    const bool want_resync = resync_after_create;
    creating = false;
    resync_after_create = false;
    const bool latest_title = (title_gen == gen);
    if (!ok) {
      if (latest_title) {
        pending_title.clear();
      }
      out.remove_cached_pin = true;
      return out;
    }
    if (inserted) {
      if (latest_title) {
        if (!initial_title.empty()) {
          confirmed_title = std::string(initial_title);
        }
        pending_title.clear();
      }
      out.schedule_resync = want_resync;
      return out;
    }
    if (latest_title) {
      pending_title.clear();
      if (existing_matches_initial && !initial_title.empty()) {
        confirmed_title = std::string(initial_title);
      } else {
        confirmed_title.clear();
      }
      out.reconcile_existing = true;
    }
    out.schedule_resync = true;
    return out;
  }

  PinTitleWriteFinish FinishTitleWrite(uint64_t gen,
                                       bool ok,
                                       bool title_landed,
                                       bool same_url_now,
                                       std::string_view title) {
    PinTitleWriteFinish out;
    if (gen < reset_gen) {
      return out;
    }
    const bool is_latest = (title_gen == gen);
    if (!ok) {
      if (is_latest) {
        pending_title.clear();
      }
      return out;
    }
    if (title_landed) {
      if (same_url_now) {
        confirmed_title = std::string(title);
        out.adopt_title_in_cache = true;
      }
      if (is_latest) {
        pending_title.clear();
      }
      return out;
    }
    if (is_latest) {
      pending_title.clear();
    }
    if (same_url_now) {
      out.reconcile_from_disk = true;
    }
    return out;
  }

  void FinishReplace(uint64_t gen, bool ok, std::string_view title) {
    if (title_gen != gen) {
      return;
    }
    if (ok) {
      confirmed_title = std::string(title);
    }
    pending_title.clear();
  }
};

// A background wake may already have navigated elsewhere. Never retry a stale reset.
inline bool ConsumePinnedWakeReset(std::string& reset_from_url,
                                   std::string_view visible_url) noexcept {
  const bool reset = !reset_from_url.empty() && reset_from_url == visible_url;
  reset_from_url.clear();
  return reset;
}

struct PinnedUnloadCandidate {
  int index = -1;
  bool is_placeholder = false;
  bool is_being_destroyed = false;
  bool in_active_space = true;
  bool is_pinned = false;
  bool is_discarded = false;
  bool same_split_as_target = false;
  bool is_collapsed = false;
  bool outside_focused_group = false;
};

// Picks the next tab to activate before discarding `target_index` (or when
// blurring away from an already-unloaded pinned tab).
// Priority:
//   1. `preferred_index` (the 1-step previous tab) when it is live and valid in
//      the active Space, matching Arc's return-to-previous behavior on unload.
//   2. Non-discarded unpinned tab in the active Space (nearest after target,
//      else nearest before target), excluding same-split partners.
//   3. Non-discarded pinned tab (other than target) in the active Space
//      (nearest after target, else nearest before target), excluding same-split partners.
//   4. -1 if no live non-discarded tab exists in the active Space.
constexpr int SelectNextTabAfterPinnedUnload(
    std::span<const PinnedUnloadCandidate> candidates,
    int target_index,
    int preferred_index = -1) noexcept {
  auto is_valid = [&](const PinnedUnloadCandidate& c) {
    return c.index >= 0 && c.index != target_index && !c.is_placeholder &&
           !c.is_being_destroyed && c.in_active_space && !c.is_discarded &&
           !c.same_split_as_target && !c.is_collapsed &&
           !c.outside_focused_group;
  };
  if (preferred_index >= 0 && preferred_index != target_index) {
    for (const PinnedUnloadCandidate& c : candidates) {
      if (c.index == preferred_index && is_valid(c)) {
        return c.index;
      }
    }
  }
  auto pick = [&](bool want_pinned) -> int {
    int best_after = -1;
    int best_after_dist = std::numeric_limits<int>::max();
    int best_before = -1;
    int best_before_dist = std::numeric_limits<int>::max();
    for (const PinnedUnloadCandidate& c : candidates) {
      if (!is_valid(c) || c.is_pinned != want_pinned) {
        continue;
      }
      if (c.index > target_index) {
        const int dist = c.index - target_index;
        if (dist < best_after_dist) {
          best_after_dist = dist;
          best_after = c.index;
        }
      } else {
        const int dist = target_index - c.index;
        if (dist < best_before_dist) {
          best_before_dist = dist;
          best_before = c.index;
        }
      }
    }
    return best_after >= 0 ? best_after : best_before;
  };

  if (const int unpinned = pick(/*want_pinned=*/false); unpinned >= 0) {
    return unpinned;
  }
  return pick(/*want_pinned=*/true);
}

// When unloading the currently active tab and no other non-discarded tab exists
// in the active Space, insert the invisible empty-window placeholder first so
// the target tab becomes hidden and Chromium's `DiscardTab(EXTERNAL)` succeeds.
constexpr bool ShouldInsertEmptyPlaceholderForUnload(
    int next_active_index,
    bool target_is_active,
    bool shell_enabled,
    bool is_normal_browser) noexcept {
  return target_is_active && next_active_index < 0 && shell_enabled &&
         is_normal_browser;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PINNED_TAB_POLICY_H_
