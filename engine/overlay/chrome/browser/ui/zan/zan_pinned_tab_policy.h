#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PINNED_TAB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PINNED_TAB_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

// Tuple-atomic merge for a pin's `(spaceId, folderId)` so a local move on
// either component never combines with a remote move on the other into an
// invalid cross-space `(spaceId, folderId)` pair.
struct PinLocationMerge {
  std::string_view space_id;
  std::string_view folder_id;
  bool write_space = false;
  bool write_folder = false;
};
constexpr PinLocationMerge MergePinLocation(
    bool synced,
    std::string_view base_space,
    std::string_view base_folder,
    std::string_view tab_space,
    std::string_view tab_folder,
    std::string_view rec_space,
    std::string_view rec_folder) noexcept {
  if (synced && (tab_space != base_space || tab_folder != base_folder)) {
    const bool loc_diff = tab_space != rec_space || tab_folder != rec_folder;
    return {tab_space, tab_folder, loc_diff, loc_diff};
  }
  return {rec_space, rec_folder, false, false};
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
  std::string_view pinned_url = {};
  std::string_view committed_url = {};
  // Explicit document `<title>` from NavigationEntry::GetTitle(), never
  // Chromium's formatted-URL fallback from WebContents::GetTitle().
  std::string_view document_title = {};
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

struct AutoTitleAttemptInput {
  std::string_view last_synced_title = {};
  std::string_view pending_title = {};
  std::string_view stored_title = {};
  std::string_view candidate_title = {};
  std::string_view last_failed_title = {};
  uint64_t last_failed_store_ver = 0;
  uint64_t current_store_ver = 0;
  bool from_new_page_event = false;
};

// Prevents infinite auto-title retry loops after a write failure (e.g.
// disk_write_failed): a readback at the same `store_ver` will not re-attempt
// the identical failed title until the title changes, the store version
// advances, or a fresh page event arrives.
constexpr bool DecideAutoTitleAttempt(const AutoTitleAttemptInput& in) noexcept {
  if (!ShouldWritePinnedSavedTitle(in.last_synced_title, in.pending_title,
                                   in.stored_title, in.candidate_title)) {
    return false;
  }
  if (!in.from_new_page_event && !in.last_failed_title.empty() &&
      in.candidate_title == in.last_failed_title &&
      in.current_store_ver <= in.last_failed_store_ver) {
    return false;
  }
  return true;
}

enum class PinCreateRejectReason {
  kNone,
  kTombstoned,
  kInvalidLocation,
  kOtherSkip,
};

struct PinCreateFinish {
  bool remove_cached_pin = false;
  bool reconcile_existing = false;
  bool schedule_resync = false;
  bool wake_waiters = false;
  bool send_deferred_remove = false;
  bool retry_with_new_location = false;
  bool mint_fresh_id = false;
};

struct PinCreateFinishInput {
  uint64_t gen = 0;
  bool ok = false;
  bool inserted = false;
  std::string_view initial_title = {};
  bool existing_matches_initial = false;
  PinCreateRejectReason reject_reason = PinCreateRejectReason::kNone;
  bool has_user_intent = false;
  // Current tab binding & location edit generation when the create callback
  // returns (0 when the originating window/tab is already gone).
  uint64_t current_bind_gen = 0;
  uint64_t current_loc_edit_gen = 0;
  bool current_location_valid = false;
};

struct PinTitleWriteFinish {
  bool adopt_title_in_cache = false;
  bool reconcile_from_disk = false;
};

// Profile-level (cross-window) single-flight transaction coordinator for a
// `(profile_id, pin_id)` create lifecycle. Enforces strict per-key single-flight
// across create and deferred-remove so a cancelled `gen=10` deferred remove
// settles BEFORE a queued `gen=11` create is allowed to start, and fires even
// if the originating window was destroyed before the store callback returned.
struct PinCreateTxn {
  uint64_t create_gen = 0;
  uint64_t bind_gen = 0;
  uint64_t loc_edit_gen = 0;
  bool cancel_pending = false;
};

struct PinTxnState {
  std::optional<PinCreateTxn> in_flight_create;
  bool deferred_remove_in_flight = false;
  std::set<uint64_t> queued_waiter_bind_gens;

  bool HasActiveCreate() const noexcept {
    return in_flight_create.has_value() && !in_flight_create->cancel_pending;
  }

  bool IsBusy() const noexcept {
    return in_flight_create.has_value() || deferred_remove_in_flight;
  }

  bool BeginCreate(uint64_t gen,
                   uint64_t bind_gen = 0,
                   uint64_t loc_edit_gen = 0,
                   bool record_waiter_if_busy = true) {
    if (gen == 0) {
      return false;
    }
    if (IsBusy()) {
      if (record_waiter_if_busy && bind_gen != 0 &&
          (!in_flight_create.has_value() ||
           bind_gen != in_flight_create->bind_gen ||
           in_flight_create->cancel_pending)) {
        queued_waiter_bind_gens.insert(bind_gen);
      }
      return false;
    }
    queued_waiter_bind_gens.erase(bind_gen);
    in_flight_create = PinCreateTxn{gen, bind_gen, loc_edit_gen, false};
    return true;
  }

  bool CancelBinding(uint64_t bind_gen) noexcept {
    if (bind_gen == 0) {
      return false;
    }
    queued_waiter_bind_gens.erase(bind_gen);
    if (in_flight_create.has_value() &&
        in_flight_create->bind_gen == bind_gen &&
        !in_flight_create->cancel_pending) {
      in_flight_create->cancel_pending = true;
      return true;
    }
    return false;
  }

  bool CancelActiveCreates() noexcept {
    queued_waiter_bind_gens.clear();
    if (in_flight_create.has_value() && !in_flight_create->cancel_pending) {
      in_flight_create->cancel_pending = true;
      return true;
    }
    return false;
  }

  PinCreateFinish DecideCreateFinish(const PinCreateFinishInput& in) noexcept {
    PinCreateFinish out;
    if (!in_flight_create.has_value() ||
        in_flight_create->create_gen != in.gen) {
      return out;
    }
    const PinCreateTxn txn = *in_flight_create;
    in_flight_create.reset();
    auto consume_waiters = [&]() noexcept {
      const bool any = !queued_waiter_bind_gens.empty();
      queued_waiter_bind_gens.clear();
      return any;
    };
    if (txn.cancel_pending) {
      // Runs even if the originating window was destroyed: send deferred remove
      // if and only if THIS create actually inserted the row on disk, holding
      // queued waiters until `OnDeferredRemoveFinished()`.
      if (in.ok && in.inserted) {
        out.remove_cached_pin = true;
        out.send_deferred_remove = true;
        deferred_remove_in_flight = true;
      } else {
        out.remove_cached_pin =
            !in.ok || in.reject_reason != PinCreateRejectReason::kNone;
        out.wake_waiters = consume_waiters();
      }
      return out;
    }
    const bool has_waiters = consume_waiters();
    if (!in.ok || (!in.inserted &&
                   in.reject_reason != PinCreateRejectReason::kNone)) {
      out.remove_cached_pin = true;
      out.wake_waiters = has_waiters;
      const bool same_binding =
          txn.bind_gen != 0 && in.current_bind_gen == txn.bind_gen;
      if (in.ok && in.reject_reason == PinCreateRejectReason::kInvalidLocation &&
          same_binding && in.current_loc_edit_gen != txn.loc_edit_gen &&
          in.current_location_valid) {
        out.retry_with_new_location = true;
        out.schedule_resync = true;
      } else if (in.ok &&
                 in.reject_reason == PinCreateRejectReason::kTombstoned &&
                 same_binding && in.has_user_intent &&
                 in.current_location_valid) {
        out.mint_fresh_id = true;
        out.schedule_resync = true;
      }
      return out;
    }
    if (in.inserted) {
      out.wake_waiters = has_waiters;
      return out;
    }
    out.reconcile_existing = true;
    out.schedule_resync = true;
    out.wake_waiters = has_waiters;
    return out;
  }

  // Returns `true` when queued independent waiter(s) should now be woken once.
  bool OnDeferredRemoveFinished() noexcept {
    if (!deferred_remove_in_flight) {
      return false;
    }
    deferred_remove_in_flight = false;
    const bool any = !queued_waiter_bind_gens.empty();
    queued_waiter_bind_gens.clear();
    return any;
  }
};

// Per-window / per-binding title tracker (NOT shared across windows, preventing
// cross-window confirmed_title overwrites and infinite auto-title ping-pong).
// String mutator arguments are taken by value so aliasing `pending_title` or
// `confirmed_title` never dangles.
struct PinTitleTracker {
  uint64_t reset_gen = 0;
  std::string confirmed_title;
  std::string pending_title;
  uint64_t title_gen = 0;
  std::string failed_auto_title;
  uint64_t failed_auto_title_store_ver = 0;

  void BeginCreateTitle(uint64_t gen, std::string initial_title) {
    reset_gen = gen;
    confirmed_title.clear();
    pending_title = std::move(initial_title);
    title_gen = gen;
    failed_auto_title.clear();
    failed_auto_title_store_ver = 0;
  }

  void FinishCreateTitle(uint64_t gen,
                         bool ok,
                         bool inserted,
                         std::string initial_title,
                         bool existing_matches_initial,
                         bool rejected_or_cancelled) {
    if (title_gen != gen) {
      return;
    }
    pending_title.clear();
    if (!ok || rejected_or_cancelled) {
      confirmed_title.clear();
      return;
    }
    if (inserted || existing_matches_initial) {
      if (!initial_title.empty()) {
        confirmed_title = std::move(initial_title);
      }
    } else {
      confirmed_title.clear();
    }
  }

  void BeginTitleWrite(uint64_t gen, std::string title) {
    pending_title = std::move(title);
    title_gen = gen;
  }

  void BeginReplace(uint64_t gen, std::string title) {
    reset_gen = gen;
    confirmed_title.clear();
    pending_title = std::move(title);
    title_gen = gen;
    failed_auto_title.clear();
    failed_auto_title_store_ver = 0;
  }

  void NoteObservedSyncedTitle(std::string title) {
    if (!title.empty() && pending_title.empty()) {
      confirmed_title = std::move(title);
    }
  }

  bool ShouldAttemptAutoTitle(std::string_view stored_title,
                              std::string_view candidate_title,
                              uint64_t current_store_ver,
                              bool from_new_page_event = false) const noexcept {
    return DecideAutoTitleAttempt({
        .last_synced_title = confirmed_title,
        .pending_title = pending_title,
        .stored_title = stored_title,
        .candidate_title = candidate_title,
        .last_failed_title = failed_auto_title,
        .last_failed_store_ver = failed_auto_title_store_ver,
        .current_store_ver = current_store_ver,
        .from_new_page_event = from_new_page_event,
    });
  }

  PinTitleWriteFinish FinishTitleWrite(uint64_t gen,
                                       bool ok,
                                       bool title_landed,
                                       bool same_url_now,
                                       std::string title,
                                       uint64_t store_ver = 0) {
    PinTitleWriteFinish out;
    if (gen < reset_gen) {
      return out;
    }
    const bool is_latest = (title_gen == gen);
    if (!ok) {
      if (is_latest) {
        failed_auto_title = std::move(title);
        failed_auto_title_store_ver = store_ver;
        pending_title.clear();
      }
      return out;
    }
    if (title_landed) {
      if (same_url_now) {
        confirmed_title = std::move(title);
        out.adopt_title_in_cache = true;
      }
      if (is_latest) {
        failed_auto_title.clear();
        failed_auto_title_store_ver = 0;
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

  void FinishReplace(uint64_t gen, bool ok, std::string title) {
    if (title_gen != gen) {
      return;
    }
    if (ok) {
      confirmed_title = std::move(title);
    }
    pending_title.clear();
  }
};

// Legacy combined wrapper retained for existing `zan_invar_sidebar.cc` callers
// until `PR 2b-2b-1b-core` switches to separate `PinTxnState` + `PinTitleTracker`.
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
    int best_after_dist = (std::numeric_limits<int>::max)();
    int best_before = -1;
    int best_before_dist = (std::numeric_limits<int>::max)();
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

// --- Pin lifecycle, removal suppression, persistence & restore policies ---

struct PinRemoveState {
  uint64_t remove_gen = 0;
  uint64_t min_store_ver = 0;  // 0 while remove write is in flight.
};

enum class PinRemoveOutcome {
  kIgnoredStale,
  kCommitted,
  kFailed,
};

struct PinRemoveFinish {
  PinRemoveOutcome outcome = PinRemoveOutcome::kIgnoredStale;
  uint64_t new_min_store_ver = 0;
  bool prune_stale_window_caches = false;
  bool refresh_affected_windows = false;
  bool schedule_resync = false;
};

constexpr PinRemoveFinish DecideRemoveFinish(const PinRemoveState& state,
                                             uint64_t expected_remove_gen,
                                             bool ok,
                                             uint64_t write_ver) noexcept {
  if (state.remove_gen == 0 || state.remove_gen != expected_remove_gen) {
    return {};
  }
  if (ok && write_ver > 0) {
    const uint64_t ver =
        state.min_store_ver > 0 ? state.min_store_ver : write_ver;
    return {PinRemoveOutcome::kCommitted, ver, true, false, true};
  }
  return {PinRemoveOutcome::kFailed, 0, false, true, true};
}

constexpr PinRemoveFinish ApplyRemoveFinish(PinRemoveState& state,
                                            uint64_t expected_remove_gen,
                                            bool ok,
                                            uint64_t write_ver) noexcept {
  const PinRemoveFinish res =
      DecideRemoveFinish(state, expected_remove_gen, ok, write_ver);
  if (res.outcome == PinRemoveOutcome::kCommitted) {
    state.min_store_ver = res.new_min_store_ver;
  } else if (res.outcome == PinRemoveOutcome::kFailed) {
    state = {};
  }
  return res;
}

constexpr bool IsPinSuppressedAtVersion(const PinRemoveState& state,
                                        uint64_t read_ver) noexcept {
  if (state.remove_gen == 0) {
    return false;
  }
  return state.min_store_ver == 0 || read_ver < state.min_store_ver;
}

enum class PinReadAction { kKeep, kAdoptLive, kMintFresh, kUnpinAndClear };

struct PinReadInput {
  bool has_pin_id = false;
  bool has_pinned_url = false;
  bool has_live_pin = false;
  bool live_pin_space_valid = false;
  bool pin_tombstoned = false;
  bool space_deleted = false;
  bool has_user_intent = false;
  bool pin_synced = false;
  bool space_matches_pin = false;
  bool folder_matches_pin = false;
  bool current_space_valid = false;
  bool current_space_missing = false;
  bool legacy_key_tombstoned = false;
  bool delete_in_flight = false;
};

struct PinReadDecision {
  PinReadAction action = PinReadAction::kKeep;
  bool clear_user_intent = false;
  bool clear_folder_on_unpin = false;
};

constexpr PinReadDecision DecidePinOnStoreRead(const PinReadInput& in) noexcept {
  PinReadDecision out;
  if (in.has_live_pin) {
    out.clear_user_intent = true;
    if (in.live_pin_space_valid &&
        (!in.pin_synced || !in.current_space_valid ||
         (in.space_matches_pin && in.folder_matches_pin))) {
      out.action = PinReadAction::kAdoptLive;
    }
    return out;
  }
  if (!in.has_pin_id && !in.has_pinned_url) {
    return out;
  }
  // Wait for an in-flight delete to settle before deciding whether a user's
  // explicit re-pin intent should mint a fresh ID or unpin on a deleted space.
  if (in.has_user_intent && in.delete_in_flight) {
    return out;
  }
  // A deleted parent space always wins on both `has_pin_id` and legacy
  // `has_pinned_url` branches (even when `has_user_intent` is set).
  if (in.space_deleted) {
    out.action = PinReadAction::kUnpinAndClear;
    out.clear_user_intent = true;
    out.clear_folder_on_unpin = true;
    return out;
  }
  const bool tombstoned =
      in.has_pin_id ? in.pin_tombstoned : in.legacy_key_tombstoned;
  if (tombstoned) {
    out.action = in.has_user_intent ? PinReadAction::kMintFresh
                                    : PinReadAction::kUnpinAndClear;
    out.clear_user_intent = true;
    out.clear_folder_on_unpin = !in.has_user_intent;
    return out;
  }
  if (!in.has_user_intent && in.current_space_missing) {
    out.action = PinReadAction::kUnpinAndClear;
    out.clear_user_intent = true;
    out.clear_folder_on_unpin = true;
  }
  return out;
}

enum class PinImportAction { kKeep, kUnpinAndClear };

constexpr PinImportAction DecideImportedPin(
    bool has_live_pin,
    bool has_pin_id,
    bool has_pinned_url,
    bool pin_tombstoned,
    bool legacy_key_tombstoned,
    bool space_deleted,
    bool current_space_invalid,
    bool is_user_undo_restore,
    bool has_user_intent) noexcept {
  if (is_user_undo_restore || has_live_pin || has_user_intent) {
    return PinImportAction::kKeep;
  }
  if (has_pin_id &&
      (pin_tombstoned || space_deleted || current_space_invalid)) {
    return PinImportAction::kUnpinAndClear;
  }
  if (!has_pin_id && has_pinned_url &&
      (legacy_key_tombstoned || space_deleted || current_space_invalid)) {
    return PinImportAction::kUnpinAndClear;
  }
  return PinImportAction::kKeep;
}

// Separates display fallback space from persisted `spaceId`: when a Profile has
// no named spaces of its own, persisted `spaceId` is strictly `""` (never
// synthetic `"default"` or another Profile's first space).
enum class PersistSpaceStatus { kPending, kResolved };

struct PersistSpaceResult {
  PersistSpaceStatus status = PersistSpaceStatus::kPending;
  std::string_view space_id;
};

constexpr PersistSpaceResult ResolvePersistSpaceId(
    bool spaces_loaded,
    bool profile_has_named_spaces,
    std::string_view candidate_space_id,
    bool candidate_in_profile_spaces,
    std::string_view first_profile_space_id) noexcept {
  if (!spaces_loaded) {
    return {PersistSpaceStatus::kPending, {}};
  }
  if (!profile_has_named_spaces) {
    return {PersistSpaceStatus::kResolved, {}};
  }
  if (!candidate_space_id.empty() && candidate_in_profile_spaces) {
    return {PersistSpaceStatus::kResolved, candidate_space_id};
  }
  return {PersistSpaceStatus::kResolved, first_profile_space_id};
}

// Distinguishes explicit user restore (`UndoCloseTab`, `restoreTab`,
// `IDC_RESTORE_TAB`) from passive cold-start/session restore, and preserves
// pending revive intent across `A->B->A` profile reloads until ready.
enum class RestoreSource {
  kColdStartOrSession,
  kUndoCloseTab,
  kNativeRestoreTab,
};

enum class ExplicitRestoreAction {
  kIgnorePassive,
  kKeepLive,
  kDeferUntilProfileReady,
  kReviveSnapshot,
  kMintWithUserIntent,
  kUnpinDeletedSpace,
};

struct ExplicitRestoreInput {
  RestoreSource source = RestoreSource::kColdStartOrSession;
  bool profile_pins_ready = false;
  bool has_live_pin = false;
  bool has_forgotten_snapshot = false;
  bool original_space_valid = false;
  bool original_space_deleted = false;
  // Display fallback space T cannot substitute for a deleted original space S;
  // only an explicit user-chosen target space allows reviving/minting.
  bool fallback_space_valid = false;
  bool explicit_target_space_valid = false;
};

constexpr ExplicitRestoreAction DecideExplicitRestore(
    const ExplicitRestoreInput& in) noexcept {
  if (in.source == RestoreSource::kColdStartOrSession) {
    return ExplicitRestoreAction::kIgnorePassive;
  }
  if (!in.profile_pins_ready) {
    return ExplicitRestoreAction::kDeferUntilProfileReady;
  }
  if (in.has_live_pin) {
    return ExplicitRestoreAction::kKeepLive;
  }
  const bool can_use_space =
      in.explicit_target_space_valid ||
      (in.original_space_valid && !in.original_space_deleted) ||
      (!in.original_space_deleted && in.fallback_space_valid);
  if (!can_use_space) {
    return ExplicitRestoreAction::kUnpinDeletedSpace;
  }
  if (in.has_forgotten_snapshot) {
    return ExplicitRestoreAction::kReviveSnapshot;
  }
  return ExplicitRestoreAction::kMintWithUserIntent;
}

// Bounded per-Profile forgotten-pin undo snapshot cap (aligned with
// `zan_tab_undo_policy.h::kDefaultMaxTabUndoEntriesPerProfile`).
inline constexpr size_t kMaxForgottenPinSnapshotsPerProfile = 32;

// Takes `pin_id` by value so passing `lru_order.front()` never dangles across
// erase.
inline std::vector<std::string> RecordBoundedPinSnapshot(
    std::deque<std::string>& lru_order,
    std::string pin_id) {
  std::vector<std::string> evicted;
  if (pin_id.empty()) {
    return evicted;
  }
  for (auto it = lru_order.begin(); it != lru_order.end(); ++it) {
    if (*it == pin_id) {
      lru_order.erase(it);
      break;
    }
  }
  lru_order.emplace_back(std::move(pin_id));
  while (lru_order.size() > kMaxForgottenPinSnapshotsPerProfile) {
    evicted.push_back(std::move(lru_order.front()));
    lru_order.pop_front();
  }
  return evicted;
}

// Remote pin deletion action: an untouched asleep placeholder tab closes with
// undo suppressed (never demoting into a normal tab), while a live browsed tab
// stays open and is merely unpinned.
enum class RemotePinRemovalAction {
  kCloseAsleepSuppressUndo,
  kUnpinKeepTab,
};

constexpr RemotePinRemovalAction DecideRemotePinRemovalAction(
    bool is_asleep_placeholder,
    bool has_user_navigation_away) noexcept {
  if (is_asleep_placeholder && !has_user_navigation_away) {
    return RemotePinRemovalAction::kCloseAsleepSuppressUndo;
  }
  return RemotePinRemovalAction::kUnpinKeepTab;
}

// Explicit UndoCloseTab intent promotion gate: promotes a restored pinned tab
// without a local snapshot only when its original Space is strictly owned by
// the Profile and no active/pending/retired/live record conflicts with it.
struct ExplicitUndoIntentInput {
  bool rec_pinned = false;
  bool has_pin_id = false;
  bool space_strictly_owned = false;
  bool txn_busy = false;
  bool cache_ready = false;
  bool has_forgotten_snap = false;
  bool pending_removed = false;
  bool verify_pending = false;
  bool has_live_pin = false;
  bool pin_removed = false;
  bool retired = false;
};

constexpr bool ShouldPromoteExplicitUndoIntent(
    const ExplicitUndoIntentInput& in) noexcept {
  return in.rec_pinned && in.has_pin_id && in.space_strictly_owned &&
         !in.txn_busy && in.cache_ready && !in.has_forgotten_snap &&
         !in.pending_removed && !in.verify_pending && !in.has_live_pin &&
         !in.pin_removed && !in.retired;
}

// Fail-closed readback barrier: blocks unbound pin creates until the sidebar's
// `cached_read_epoch` reaches the Profile's `barrier_epoch`.
constexpr bool ShouldBlockUnboundCreate(uint64_t cached_read_epoch,
                                        uint64_t barrier_epoch) noexcept {
  return barrier_epoch > 0 && cached_read_epoch < barrier_epoch;
}

// Per-sidebar coalesced profile read follow-up decision when an in-flight read
// settles:
// - If `!folders_loaded` (read failure): only consume `queued_reread_epoch > 0`
//   once at the tail of `OnSharedStoreRead` (never spins when idle).
// - If `folders_loaded`: compare `cached_read_epoch` against
//   `max(queued_reread_epoch, barrier_epoch)`: if still behind, schedule one
//   tail-end follow-up read after folder reconciliation and `PushSnapshot()`
//   (guaranteeing convergence even when the shared barrier advanced while an
//   in-flight read had `queued_reread_epoch == 0`).
struct ProfileReadFollowupDecision {
  bool trigger_followup_read = false;
};

constexpr ProfileReadFollowupDecision DecideProfileReadFollowup(
    bool folders_loaded,
    uint64_t queued_reread_epoch,
    uint64_t cached_read_epoch,
    uint64_t barrier_epoch) noexcept {
  if (!folders_loaded) {
    return {.trigger_followup_read = queued_reread_epoch != 0};
  }
  const uint64_t need_epoch = queued_reread_epoch > barrier_epoch
                                  ? queued_reread_epoch
                                  : barrier_epoch;
  if (need_epoch > 0 && cached_read_epoch < need_epoch) {
    return {.trigger_followup_read = true};
  }
  return {};
}

enum class ExplicitUndoPinAction {
  kAwaitDeferredRemove,
  kDeferRevive,
  kDeferPromoteIntent,
  kEvaluatePromoteNow,
};

constexpr ExplicitUndoPinAction DecideExplicitUndoPinAction(
    bool cancel_create_pending,
    bool has_inflight_remove,
    bool cache_not_ready,
    bool has_forgotten_snap,
    bool rec_pinned) noexcept {
  if (cancel_create_pending) {
    return ExplicitUndoPinAction::kAwaitDeferredRemove;
  }
  if (has_inflight_remove) {
    return ExplicitUndoPinAction::kDeferRevive;
  }
  if (cache_not_ready) {
    if (has_forgotten_snap) {
      return ExplicitUndoPinAction::kDeferRevive;
    }
    if (rec_pinned) {
      return ExplicitUndoPinAction::kDeferPromoteIntent;
    }
  }
  return ExplicitUndoPinAction::kEvaluatePromoteNow;
}

// Shared folder-to-space ownership check used by both post-readback
// UndoCloseTab and deferred cold-undo restoration so a folder moved to
// another Space is never assigned back into the tab's old Space.
constexpr bool IsFolderSpaceCompatible(
    std::string_view folder_space_id,
    std::string_view expected_space_id) noexcept {
  return folder_space_id.empty() || folder_space_id == expected_space_id;
}

// Resolves the persisted `target_space` for `UndoCloseTab`: preserves legal
// empty `""` when unspaced profile ownership is confirmed or while spaces are
// not yet loaded so display fallbacks (`"default"` or foreign spaces) never
// pollute persisted placements or subsequent close records.
constexpr std::string_view ResolveUndoTargetSpaceId(
    std::string_view rec_space_id,
    bool space_in_profile,
    bool unspaced_profile_confirmed,
    bool spaces_loaded,
    std::string_view fallback_space) noexcept {
  if (!rec_space_id.empty() && space_in_profile) {
    return rec_space_id;
  }
  if (rec_space_id.empty() && (unspaced_profile_confirmed || !spaces_loaded)) {
    return std::string_view();
  }
  return fallback_space;
}

// URL-fallback undo binding recovery: re-attaches `rec.pin_id` only when not
// already occupied by another live tab and either cache is not yet ready, the
// pin still exists in cache, or a revive/delete/forgotten lifecycle is live.
constexpr bool ShouldRestoreUrlFallbackPinId(
    bool rec_pinned,
    bool has_rec_pin_id,
    bool occupied_by_other_tab,
    bool cache_ready,
    bool has_live_pin,
    bool has_revive_or_delete_lifecycle,
    bool pending_removed) noexcept {
  if (!rec_pinned || !has_rec_pin_id || occupied_by_other_tab) {
    return false;
  }
  if (!cache_ready) {
    return true;
  }
  if (has_live_pin && !pending_removed) {
    return true;
  }
  return has_revive_or_delete_lifecycle;
}

// Cold-start explicit unpin (before first profile readback) decision:
// - Record only when `!cache_ready` and `!pin_id.empty()`.
// - Consume once at first healthy global+profile readback only when `K` exists
//   in cache, no live tab holds `K`, and no active reconciler entry exists.
constexpr bool ShouldDeferExplicitUnpinBeforeReadback(
    bool cache_ready,
    bool has_pin_id) noexcept {
  return !cache_ready && has_pin_id;
}

constexpr bool ShouldEmitDeferredExplicitUnpinOnReadback(
    bool has_cached_pin,
    bool has_live_tab_holding_pin,
    bool has_active_revive) noexcept {
  return has_cached_pin && !has_live_tab_holding_pin && !has_active_revive;
}

// Post-readback UndoCloseTab folder restore gate: only restore a folder when
// the restored tab remains pinned (`target_pinned = rec.pinned && !unpin`).
constexpr bool ShouldRestoreUndoTargetFolder(
    bool target_pinned,
    bool has_folder_id,
    bool folder_valid_in_space) noexcept {
  return target_pinned && has_folder_id && folder_valid_in_space;
}

// Deferred cold-undo lifecycle guards:
// - Auto-fallback caused by another window moving Space S advances
//   `expected_loc_edit_gen` and updates `current_auto_space_id` only when the
//   entry's current auto-fallback space matches `moved_space_id` with matching
//   `bind_gen` and `prev_loc_edit_gen` (real user moves remain un-advanced, and
//   immutable `original_space_id` / `original_folder_id` never change).
// - Closing a tab with an unchanged deferred entry preserves original `(S, F)`.
// - `SyncPins` only shields a tab when `sync_protected` is true and `(pin_id,
//   bind_gen)` matches.
constexpr bool ShouldAdvanceDeferredUndoLocGenOnAutoFallback(
    uint64_t expected_bind_gen,
    uint64_t current_bind_gen,
    std::string_view current_auto_space_id,
    std::string_view moved_space_id,
    uint64_t expected_loc_edit_gen,
    uint64_t prev_loc_edit_gen) noexcept {
  return (expected_bind_gen == 0 || expected_bind_gen == current_bind_gen) &&
         !current_auto_space_id.empty() &&
         current_auto_space_id == moved_space_id &&
         expected_loc_edit_gen == prev_loc_edit_gen;
}

constexpr bool ShouldPreserveDeferredUndoCloseLocation(
    uint64_t expected_bind_gen,
    uint64_t current_bind_gen,
    uint64_t expected_loc_edit_gen,
    uint64_t current_loc_edit_gen) noexcept {
  return (expected_bind_gen == 0 || expected_bind_gen == current_bind_gen) &&
         expected_loc_edit_gen == current_loc_edit_gen;
}

constexpr bool ShouldCarryUnsyncedUserMoveOnClose(
    uint64_t expected_bind_gen,
    uint64_t current_bind_gen,
    uint64_t expected_loc_edit_gen,
    uint64_t current_loc_edit_gen,
    bool entry_last_unsynced_move,
    bool pin_synced,
    bool rec_pinned) noexcept {
  return rec_pinned && !pin_synced &&
         (expected_bind_gen == 0 || expected_bind_gen == current_bind_gen) &&
         (entry_last_unsynced_move ||
          expected_loc_edit_gen != current_loc_edit_gen);
}

constexpr bool ShouldProtectDeferredUndoTab(
    std::string_view expected_pin_id,
    std::string_view current_pin_id,
    uint64_t expected_bind_gen,
    uint64_t current_bind_gen,
    bool sync_protected = true) noexcept {
  return sync_protected && expected_pin_id == current_pin_id &&
         (expected_bind_gen == 0 || expected_bind_gen == current_bind_gen);
}

// Deleted/foreign original-space rejection gate for both post-readback and
// deferred cold-start explicit undo (applies uniformly to empty and non-empty
// `pin_id` so the tab unpins instead of creating a new pin in a fallback Space).
constexpr bool ShouldUnpinDeletedSpaceColdUndoPolicy(
    const ExplicitUndoIntentInput& in,
    bool has_named_original_space,
    bool delete_in_flight,
    bool has_live_revive_holder,
    bool edited_after_undo) noexcept {
  return in.rec_pinned && in.cache_ready && has_named_original_space &&
         !in.space_strictly_owned && !in.has_live_pin && !in.verify_pending &&
         !in.pending_removed && !delete_in_flight && !in.txn_busy &&
         !has_live_revive_holder && !edited_after_undo;
}

// Cold-start explicit undo space/folder restoration, intent promotion,
// pre-readback user-move propagation, and deleted-space unpin decision once
// spaces and profile folders finish loading.
// Splits `last_unsynced_move` (carried from pre-close only to seed merge
// baseline) from `edited_after_undo` (real edit after this undo) so
// auto-fallback still validates and rejects moved-out original space `T`.
struct DeferredUndoRestoreResult {
  bool promote_intent = false;
  bool restore_space = false;
  bool restore_folder = false;
  bool unpin_deleted_space = false;
  bool seed_user_move_baseline = false;
};

constexpr DeferredUndoRestoreResult DecideDeferredUndoRestore(
    const ExplicitUndoIntentInput& intent_in,
    bool edited_after_undo,
    bool last_unsynced_move,
    bool has_named_original_space,
    bool has_expected_folder,
    bool current_folder_empty,
    bool folder_valid_in_space,
    bool delete_in_flight = false,
    bool has_live_revive_holder = false,
    bool pin_already_synced = false) noexcept {
  DeferredUndoRestoreResult out;
  if (edited_after_undo) {
    out.seed_user_move_baseline = intent_in.rec_pinned &&
                                  intent_in.cache_ready &&
                                  intent_in.has_live_pin &&
                                  !intent_in.pin_removed &&
                                  !pin_already_synced;
    return out;
  }
  if (ShouldPromoteExplicitUndoIntent(intent_in)) {
    out.promote_intent = true;
    out.restore_space = true;
    out.restore_folder = has_expected_folder && current_folder_empty &&
                         folder_valid_in_space;
    return out;
  }
  const bool can_restore_unbound = !intent_in.has_pin_id &&
                                   intent_in.rec_pinned &&
                                   intent_in.space_strictly_owned &&
                                   intent_in.cache_ready &&
                                   !intent_in.pin_removed;
  if (can_restore_unbound) {
    out.restore_space = true;
    out.restore_folder = has_expected_folder && current_folder_empty &&
                         folder_valid_in_space;
    return out;
  }
  if (ShouldUnpinDeletedSpaceColdUndoPolicy(
          intent_in, has_named_original_space, delete_in_flight,
          has_live_revive_holder, /*edited_after_undo=*/false)) {
    out.unpin_deleted_space = true;
    return out;
  }
  if (last_unsynced_move && intent_in.rec_pinned && intent_in.cache_ready &&
      intent_in.has_live_pin && !intent_in.pin_removed &&
      !pin_already_synced &&
      (!has_named_original_space || intent_in.space_strictly_owned)) {
    out.seed_user_move_baseline = true;
    out.restore_space = true;
  }
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PINNED_TAB_POLICY_H_
