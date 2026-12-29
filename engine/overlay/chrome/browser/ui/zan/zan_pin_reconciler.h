// Copyright 2026 The Zan Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PIN_RECONCILER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PIN_RECONCILER_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

struct PinLocation {
  std::string space_id;
  std::string folder_id;
  bool operator==(const PinLocation& other) const = default;
};

struct PinHolderState {
  uintptr_t sidebar_id = 0;
  int tab_id = 0;
  uint64_t bind_gen = 0;
  std::string url;
  PinLocation location;
  uint64_t move_seq = 0;
};

enum class PinInflightOp : uint8_t {
  kNone = 0,
  kCreate,
  kUpsert,
  kRemove,
};

enum class PinOpOutcome : uint8_t {
  kInserted = 0,
  kAlreadyExists,
  kUpdated,
  kRemoved,
  kRejectedTombstone,
  kFailed,
};

enum class PinReconcileActionKind : uint8_t {
  kNone = 0,
  kUpsert,
  kRemove,
  kRequestReadback,
  kFlushWaiters,
  kMarkVerify,
  kRotatePinId,
};

struct PinReconcileAction {
  PinReconcileActionKind kind = PinReconcileActionKind::kNone;
  std::string profile_id;
  std::string pin_id;
  uint64_t op_gen = 0;
  uint64_t required_readback_epoch = 0;
  std::string url;
  PinLocation target;
  std::optional<PinLocation> fallback_snapshot;
  uint64_t target_move_seq = 0;
  uint64_t failed_move_seq = 0;
  bool patch_location_only = false;
  bool disk_known = false;
  bool disk_present = false;
  bool tombstoned = false;
  bool refresh_store = false;
  bool schedule_sync = false;
  std::vector<PinHolderState> affected_holders;
};

// Pure C++20 level-triggered single-slot pin reconciler.
//
// Caller contracts:
// - `readback_epoch` MUST be allocated monotonically per `profile_id`. On
//   `ClearProfile(pid, clear_epoch)` or `ClearPin(pid, id, clear_epoch)`,
//   callers pass the highest already-started read epoch (inclusive `<=`
//   rejection, safe for both `0` and `UINT64_MAX`) and allocate strictly
//   larger epochs afterwards.
// - `op_gen` MUST NOT be reused after `ClearPin`/`ClearProfile` (strictly
//   monotonic per `(profile_id, pin_id)`), and prior underlying writes must be
//   drained/canceled (or filtered by slot generation in the adapter) before
//   calling `BeginExternalOp` again.
// - On slot termination (`RemoveSidebar`, `RemoveHolder`, `ReplaceTabId`,
//   `OnOpFinished`, `OnReadbackCompleted`, `StepSlot`), if an external read
//   may already be in flight, callers MUST pass the highest already-started
//   read epoch as `fence_read_epoch` (never a future `readback_epoch`);
//   otherwise filter late reads by slot generation in the adapter. Calling
//   `RemoveSidebar` without `profile_id` is only safe when `sidebar_id`
//   belongs to a single profile; if a `sidebar_id` spans profiles, call
//   `RemoveSidebar` per profile with each profile's `fence_read_epoch`.
// - `RegisterHolder` requires `tab_id > 0` and `bind_gen > 0`. Passing
//   `bind_gen == 0` to `RemoveHolder` / `UpdateHolderLocationIfPresent` is
//   reserved for explicit wildcard operations; generation-scoped callbacks
//   MUST pass their original `bind_gen > 0`.
// - Stale `RegisterHolder` events arriving after a slot was normally released
//   and erased must be filtered by the caller via sidebar `bind_gen`.
// - Complex URL canonicalization is the caller's responsibility; the core only
//   applies ASCII whitespace trimming when storing/matching URLs.
// - Snapshot-only slots (created via `RecordFallbackSnapshot` with no holders
//   or in-flight op) are not auto-erased by unrelated `RemoveSidebar` calls
//   (`removed == 0`); removing the last live holder from an idle slot releases
//   it even if a fallback snapshot was recorded.
// - Missing-row restore (`patch_location_only == false`) in the adapter layer
//   must atomically check store tombstones and distinguish permitted local
//   `D -> U` revives from foreign tombstones.
//
// Invariants:
// 1. Single-slot ownership per `(profile_id, pin_id)`: at most one in-flight
//    operation (`kCreate` / `kUpsert` / `kRemove`) at a time, validated by
//    exact `(op, op_gen)` and strict `(op, outcome, committed_loc)` rules.
//    `BeginExternalOp` requires `inflight_target` for `kCreate`/`kUpsert`.
// 2. Exact `failed_move_seq`: failure, contradictory receipt, or `!writable`
//    after an in-flight op reports `slot.inflight_move_seq` (0 for `kRemove`
//    or fallback-only restore); idle `!writable` or `next_gen == 0` only
//    blocks issuing writes (reporting 0), while an idle holder whose first
//    readback already matches disk still transitions via `kRequestReadback` ->
//    `kFlushWaiters`.
// 3. Two-phase readback-gated release & bounded convergence: when `disk ==
//    desired` (or `needs_absent_readback` after `kRemoved`), the slot stays
//    occupied (`awaiting_readback = true`) and emits `kRequestReadback`.
//    Normal `kFlushWaiters` release records a key-level inclusive rejected
//    readback floor so earlier in-flight reads cannot corrupt a rebuilt slot.
//    External disk divergence on unchanged `readback_desired` is bounded to at
//    most 1 automatic re-step; `kInserted`/`kUpdated` at a location differing
//    from `submitted_target` fails closed to `kMarkVerify`.
// 4. Tombstone rejection: `kRejectedTombstone` (without `committed_loc`) or
//    `disk_tombstoned == true` (without contradictory `!disk_present &&
//    disk_loc`) never emits `kUpsert`; emits `kRotatePinId` or `kFlushWaiters`.
// 5. Create cancellation vs delete intent: canceling `kCreate` sets
//    `create_canceled` (so `kInserted` deletes while `kAlreadyExists` keeps
//    the row); deciding `desired.present` recovery consumes stale delete intent.
// 6. Single-source-of-truth queries: `IsKeyManaged`, `IsInflight`,
//    `BlocksUnboundCreateForUrl`, and `HasActiveWorkForSpace` (desired, disk,
//    snapshot, `inflight_target`, `inflight_origin_space_id`,
//    `delete_origin_space_id`, and all live holders).
class PinReconciler {
 public:
  using Key = std::pair<std::string, std::string>;
  using HolderKey = std::pair<uintptr_t, int>;

  static constexpr uint8_t kMaxExternalDivergenceRetries = 1;

  struct DesiredState {
    bool present = false;
    bool absent = false;
    PinLocation location;
    uint64_t move_seq = 0;
    bool operator==(const DesiredState& other) const = default;
  };

  struct BindFloor {
    uint64_t bind_gen = 0;
    bool removed = false;
  };

  struct Slot {
    std::string fallback_url;
    bool disk_known = false;
    std::optional<PinLocation> disk_location;
    std::optional<PinLocation> fallback_snapshot;
    std::vector<PinHolderState> holders;
    std::map<HolderKey, BindFloor> bind_floors;
    PinInflightOp inflight = PinInflightOp::kNone;
    uint64_t inflight_gen = 0;
    uint64_t inflight_move_seq = 0;
    std::optional<PinLocation> inflight_target;
    std::string inflight_origin_space_id;
    std::string delete_origin_space_id;
    bool awaiting_readback = false;
    uint64_t required_readback_epoch = 0;
    DesiredState readback_desired;
    uint8_t readback_divergence_retries = 0;
    bool had_delete_intent = false;
    bool needs_absent_readback = false;
    bool create_canceled = false;
  };

  static std::string_view TrimAsciiWhitespace(std::string_view s) {
    auto is_ws = [](char c) {
      return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
             c == '\f';
    };
    while (!s.empty() && is_ws(s.front())) {
      s.remove_prefix(1);
    }
    while (!s.empty() && is_ws(s.back())) {
      s.remove_suffix(1);
    }
    return s;
  }

  static DesiredState DeriveDesired(const Slot& slot) {
    DesiredState out;
    if (!slot.holders.empty()) {
      out.present = true;
      const PinHolderState* best = WinningHolder(slot);
      if (best->move_seq == 0 && slot.fallback_snapshot.has_value()) {
        out.location = *slot.fallback_snapshot;
        out.move_seq = 0;
      } else {
        out.location = best->location;
        out.move_seq = best->move_seq;
      }
      return out;
    }
    out.absent = slot.had_delete_intent;
    return out;
  }

  static std::string_view EffectiveUrl(const Slot& slot) {
    if (const PinHolderState* best = WinningHolder(slot)) {
      const std::string_view win_url = TrimAsciiWhitespace(best->url);
      if (!win_url.empty()) {
        return win_url;
      }
      for (const PinHolderState& h : slot.holders) {
        const std::string_view u = TrimAsciiWhitespace(h.url);
        if (!u.empty()) {
          return u;
        }
      }
    }
    return slot.fallback_url;
  }

  void RecordFallbackSnapshot(const std::string& pid,
                              const std::string& id,
                              std::string_view url,
                              const PinLocation& loc) {
    if (pid.empty() || id.empty()) {
      return;
    }
    Slot& slot = slots_[{pid, id}];
    const std::string_view trimmed = TrimAsciiWhitespace(url);
    if (!trimmed.empty()) {
      slot.fallback_url = std::string(trimmed);
    }
    slot.fallback_snapshot = loc;
  }

  // Registers or updates a live holder without consulting any sidebar cache
  // readiness flag. Rejects stale `bind_gen` / removed `bind_gen` / stale
  // `move_seq`. Preserves in-flight remove origin space while a remove or
  // absent-readback is still active.
  void RegisterHolder(const std::string& pid,
                      const std::string& id,
                      const PinHolderState& holder) {
    if (pid.empty() || id.empty() || holder.sidebar_id == 0 ||
        holder.tab_id <= 0 || holder.bind_gen == 0) {
      return;
    }
    Slot& slot = slots_[{pid, id}];
    const HolderKey hkey{holder.sidebar_id, holder.tab_id};
    if (auto fit = slot.bind_floors.find(hkey); fit != slot.bind_floors.end()) {
      if (holder.bind_gen < fit->second.bind_gen ||
          (holder.bind_gen == fit->second.bind_gen && fit->second.removed)) {
        return;
      }
    }
    const std::string_view trimmed_url = TrimAsciiWhitespace(holder.url);
    auto clear_stale_delete = [&]() {
      slot.had_delete_intent = false;
      slot.create_canceled = false;
      if (slot.inflight != PinInflightOp::kRemove &&
          !slot.needs_absent_readback) {
        slot.delete_origin_space_id.clear();
      }
    };
    for (PinHolderState& cur : slot.holders) {
      if (cur.sidebar_id == holder.sidebar_id && cur.tab_id == holder.tab_id) {
        if (holder.bind_gen < cur.bind_gen) {
          return;
        }
        if (holder.bind_gen == cur.bind_gen && holder.move_seq < cur.move_seq) {
          return;
        }
        const bool same_state = holder.bind_gen == cur.bind_gen &&
                                holder.move_seq == cur.move_seq &&
                                holder.location == cur.location;
        if (!same_state) {
          cur = holder;
          cur.url = std::string(trimmed_url);
        } else if (!trimmed_url.empty() && trimmed_url != cur.url) {
          cur.url = std::string(trimmed_url);
        }
        UpdateFallbackUrl(slot);
        slot.bind_floors[hkey] = {cur.bind_gen, false};
        clear_stale_delete();
        return;
      }
    }
    PinHolderState copy = holder;
    copy.url = std::string(trimmed_url);
    slot.bind_floors[hkey] = {copy.bind_gen, false};
    slot.holders.push_back(std::move(copy));
    UpdateFallbackUrl(slot);
    clear_stale_delete();
  }

  void UpdateHolderLocationIfPresent(const std::string& pid,
                                     const std::string& id,
                                     uintptr_t sidebar_id,
                                     int tab_id,
                                     uint64_t bind_gen,
                                     const PinLocation& loc,
                                     uint64_t move_seq) {
    auto it = slots_.find({pid, id});
    if (it == slots_.end()) {
      return;
    }
    for (PinHolderState& h : it->second.holders) {
      if (h.sidebar_id == sidebar_id && h.tab_id == tab_id &&
          (bind_gen == 0 || h.bind_gen == bind_gen)) {
        if (move_seq < h.move_seq) {
          return;
        }
        h.location = loc;
        h.move_seq = move_seq;
        UpdateFallbackUrl(it->second);
        return;
      }
    }
  }

  std::vector<PinReconcileAction> RemoveHolder(
      const std::string& pid,
      const std::string& id,
      uintptr_t sidebar_id,
      int tab_id,
      uint64_t bind_gen,
      bool mark_delete_intent,
      bool writable,
      uint64_t next_gen,
      uint64_t readback_epoch,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    auto it = slots_.find({pid, id});
    if (it == slots_.end()) {
      return {};
    }
    Slot& slot = it->second;
    const std::string pre_url(EffectiveUrl(slot));
    uint64_t max_removed_bgen = bind_gen;
    std::string removed_space;
    const std::size_t removed =
        std::erase_if(slot.holders, [&](const PinHolderState& h) {
          if (h.sidebar_id == sidebar_id && h.tab_id == tab_id &&
              (bind_gen == 0 || h.bind_gen == bind_gen)) {
            if (h.bind_gen > max_removed_bgen) {
              max_removed_bgen = h.bind_gen;
            }
            if (removed_space.empty() && !h.location.space_id.empty()) {
              removed_space = h.location.space_id;
            }
            return true;
          }
          return false;
        });
    if (removed == 0) {
      return {};
    }
    if (!pre_url.empty()) {
      slot.fallback_url = pre_url;
    }
    UpdateFallbackUrl(slot);
    BindFloor& bf = slot.bind_floors[{sidebar_id, tab_id}];
    if (max_removed_bgen >= bf.bind_gen) {
      bf.bind_gen = max_removed_bgen;
      bf.removed = true;
    }
    if (mark_delete_intent && slot.holders.empty()) {
      if (slot.inflight == PinInflightOp::kCreate) {
        slot.create_canceled = true;
      } else {
        slot.had_delete_intent = true;
        if (slot.delete_origin_space_id.empty() && !removed_space.empty()) {
          slot.delete_origin_space_id = std::move(removed_space);
        }
      }
    }
    if (slot.awaiting_readback) {
      return {};
    }
    return StepSlot(pid, id, writable, next_gen, readback_epoch,
                    fence_read_epoch);
  }

  std::vector<PinReconcileAction> RemoveSidebar(
      uintptr_t sidebar_id,
      std::optional<uint64_t> fence_read_epoch = std::nullopt,
      std::optional<std::string_view> profile_id = std::nullopt) {
    std::vector<PinReconcileAction> actions;
    for (auto it = slots_.begin(); it != slots_.end();) {
      if (profile_id.has_value() && it->first.first != *profile_id) {
        ++it;
        continue;
      }
      Slot& slot = it->second;
      const std::string pre_url(EffectiveUrl(slot));
      const std::size_t removed =
          std::erase_if(slot.holders, [&](const PinHolderState& h) {
            if (h.sidebar_id == sidebar_id) {
              BindFloor& bf = slot.bind_floors[{h.sidebar_id, h.tab_id}];
              if (h.bind_gen >= bf.bind_gen) {
                bf.bind_gen = h.bind_gen;
                bf.removed = true;
              }
              return true;
            }
            return false;
          });
      if (removed > 0) {
        if (!pre_url.empty()) {
          slot.fallback_url = pre_url;
        }
        UpdateFallbackUrl(slot);
        if (TryReleaseIdleSlot(it, actions, fence_read_epoch)) {
          continue;
        }
      }
      ++it;
    }
    return actions;
  }

  // Migrates `(sidebar_id, old_tab_id)` -> `new_tab_id` in place when no
  // conflict exists (preserving `holders` tie-break order), preserves a
  // removed `BindFloor` at `old_tab_id`, rejects stale target `BindFloor`,
  // merges conflicting holders by `(bind_gen, move_seq)`, and releases any
  // slot left idle after rejection.
  std::vector<PinReconcileAction> ReplaceTabId(
      const std::string& pid,
      uintptr_t sidebar_id,
      int old_tab_id,
      int new_tab_id,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    if (sidebar_id == 0 || old_tab_id <= 0 || new_tab_id <= 0 ||
        old_tab_id == new_tab_id) {
      return {};
    }
    std::vector<PinReconcileAction> actions;
    const HolderKey old_key{sidebar_id, old_tab_id};
    const HolderKey new_key{sidebar_id, new_tab_id};
    for (auto it = slots_.begin(); it != slots_.end();) {
      if (it->first.first != pid) {
        ++it;
        continue;
      }
      Slot& slot = it->second;
      std::size_t old_idx = slot.holders.size();
      for (std::size_t i = 0; i < slot.holders.size(); ++i) {
        if (slot.holders[i].sidebar_id == sidebar_id &&
            slot.holders[i].tab_id == old_tab_id) {
          old_idx = i;
          break;
        }
      }
      const bool found = old_idx < slot.holders.size();
      uint64_t old_floor_gen = found ? slot.holders[old_idx].bind_gen : 0;
      if (auto ofit = slot.bind_floors.find(old_key);
          ofit != slot.bind_floors.end()) {
        if (ofit->second.bind_gen > old_floor_gen) {
          old_floor_gen = ofit->second.bind_gen;
        }
        ofit->second = {old_floor_gen, true};
      } else if (found) {
        slot.bind_floors[old_key] = {old_floor_gen, true};
      }
      if (!found) {
        ++it;
        continue;
      }
      UpdateFallbackUrl(slot);
      const uint64_t moved_bgen = slot.holders[old_idx].bind_gen;
      if (auto nfit = slot.bind_floors.find(new_key);
          nfit != slot.bind_floors.end()) {
        if (moved_bgen < nfit->second.bind_gen ||
            (moved_bgen == nfit->second.bind_gen && nfit->second.removed)) {
          slot.holders.erase(slot.holders.begin() +
                             static_cast<std::ptrdiff_t>(old_idx));
          UpdateFallbackUrl(slot);
          if (TryReleaseIdleSlot(it, actions, fence_read_epoch)) {
            continue;
          }
          ++it;
          continue;
        }
      }
      std::size_t conflict_idx = slot.holders.size();
      for (std::size_t i = 0; i < slot.holders.size(); ++i) {
        if (i != old_idx && slot.holders[i].sidebar_id == sidebar_id &&
            slot.holders[i].tab_id == new_tab_id) {
          conflict_idx = i;
          break;
        }
      }
      if (conflict_idx < slot.holders.size()) {
        PinHolderState& cur = slot.holders[conflict_idx];
        PinHolderState& src = slot.holders[old_idx];
        const bool src_wins =
            src.bind_gen > cur.bind_gen ||
            (src.bind_gen == cur.bind_gen && src.move_seq >= cur.move_seq);
        if (src_wins) {
          src.tab_id = new_tab_id;
          slot.bind_floors[new_key] = {src.bind_gen, false};
          slot.holders.erase(slot.holders.begin() +
                             static_cast<std::ptrdiff_t>(conflict_idx));
        } else {
          slot.bind_floors[new_key] = {cur.bind_gen, false};
          slot.holders.erase(slot.holders.begin() +
                             static_cast<std::ptrdiff_t>(old_idx));
        }
      } else {
        slot.holders[old_idx].tab_id = new_tab_id;
        slot.bind_floors[new_key] = {moved_bgen, false};
      }
      UpdateFallbackUrl(slot);
      ++it;
    }
    return actions;
  }

  bool BeginExternalOp(
      const std::string& pid,
      const std::string& id,
      PinInflightOp op,
      uint64_t op_gen,
      uint64_t submitted_move_seq = 0,
      std::string_view url = std::string_view(),
      bool mark_delete_intent = false,
      std::optional<PinLocation> inflight_target = std::nullopt,
      std::string_view origin_space_id = std::string_view()) {
    if (pid.empty() || id.empty() || op == PinInflightOp::kNone ||
        op_gen == 0) {
      return false;
    }
    if ((op == PinInflightOp::kCreate || op == PinInflightOp::kUpsert) &&
        !inflight_target.has_value()) {
      return false;
    }
    Slot& slot = slots_[{pid, id}];
    if (slot.inflight != PinInflightOp::kNone || slot.awaiting_readback) {
      return false;
    }
    const std::string_view trimmed = TrimAsciiWhitespace(url);
    if (!trimmed.empty()) {
      slot.fallback_url = std::string(trimmed);
    }
    if (op == PinInflightOp::kRemove) {
      slot.had_delete_intent = true;
      slot.inflight_origin_space_id = std::string(origin_space_id);
      if (!origin_space_id.empty()) {
        slot.delete_origin_space_id = std::string(origin_space_id);
      }
    } else if (op == PinInflightOp::kCreate && mark_delete_intent) {
      slot.create_canceled = true;
    } else if (mark_delete_intent) {
      slot.had_delete_intent = true;
    }
    slot.inflight = op;
    slot.inflight_gen = op_gen;
    slot.inflight_move_seq =
        (op == PinInflightOp::kRemove) ? 0 : submitted_move_seq;
    slot.inflight_target =
        (op == PinInflightOp::kRemove) ? std::nullopt : inflight_target;
    return true;
  }

  std::vector<PinReconcileAction> OnOpFinished(
      const std::string& pid,
      const std::string& id,
      PinInflightOp op,
      uint64_t op_gen,
      PinOpOutcome outcome,
      const std::optional<PinLocation>& committed_loc,
      bool writable,
      uint64_t next_gen,
      uint64_t readback_epoch,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    if (op == PinInflightOp::kNone || op_gen == 0) {
      return {};
    }
    auto it = slots_.find({pid, id});
    if (it == slots_.end()) {
      return {};
    }
    Slot& slot = it->second;
    if (slot.inflight != op || slot.inflight_gen != op_gen) {
      return {};
    }
    const uint64_t submitted_move_seq = slot.inflight_move_seq;
    const std::optional<PinLocation> submitted_target = slot.inflight_target;
    const std::string finished_origin = slot.inflight_origin_space_id;
    const bool was_create_canceled =
        (op == PinInflightOp::kCreate) && slot.create_canceled;
    slot.inflight = PinInflightOp::kNone;
    slot.inflight_gen = 0;
    slot.inflight_move_seq = 0;
    slot.inflight_target.reset();
    slot.inflight_origin_space_id.clear();
    if (op == PinInflightOp::kCreate) {
      slot.create_canceled = false;
    }

    if (outcome == PinOpOutcome::kRejectedTombstone) {
      if (committed_loc.has_value()) {
        return EmitVerifyAndErase(it, submitted_move_seq, fence_read_epoch);
      }
      return EmitTombstoneAndErase(it, fence_read_epoch);
    }
    if (outcome == PinOpOutcome::kFailed) {
      return EmitVerifyAndErase(it, submitted_move_seq, fence_read_epoch);
    }

    bool valid_combo = false;
    if (op == PinInflightOp::kCreate) {
      valid_combo = (outcome == PinOpOutcome::kInserted ||
                     outcome == PinOpOutcome::kAlreadyExists) &&
                    committed_loc.has_value();
    } else if (op == PinInflightOp::kUpsert) {
      valid_combo = (outcome == PinOpOutcome::kUpdated ||
                     outcome == PinOpOutcome::kInserted) &&
                    committed_loc.has_value();
    } else if (op == PinInflightOp::kRemove) {
      valid_combo =
          (outcome == PinOpOutcome::kRemoved) && !committed_loc.has_value();
    }
    if (!valid_combo || !writable) {
      return EmitVerifyAndErase(it, submitted_move_seq, fence_read_epoch);
    }

    if (outcome == PinOpOutcome::kRemoved) {
      slot.disk_known = true;
      slot.disk_location = std::nullopt;
      if (slot.delete_origin_space_id.empty() && !finished_origin.empty()) {
        slot.delete_origin_space_id = finished_origin;
      }
      if (!slot.holders.empty()) {
        slot.had_delete_intent = false;
        slot.create_canceled = false;
        slot.needs_absent_readback = false;
      } else {
        slot.needs_absent_readback = true;
      }
      return StepSlot(pid, id, writable, next_gen, readback_epoch,
                      fence_read_epoch);
    }

    if ((outcome == PinOpOutcome::kInserted ||
         outcome == PinOpOutcome::kUpdated) &&
        submitted_target.has_value() && *committed_loc != *submitted_target) {
      return EmitVerifyAndErase(it, submitted_move_seq, fence_read_epoch);
    }

    slot.disk_known = true;
    slot.disk_location = committed_loc;
    if (was_create_canceled && outcome == PinOpOutcome::kInserted &&
        slot.holders.empty()) {
      slot.had_delete_intent = true;
      if (slot.delete_origin_space_id.empty() &&
          !committed_loc->space_id.empty()) {
        slot.delete_origin_space_id = committed_loc->space_id;
      }
    }
    return StepSlot(pid, id, writable, next_gen, readback_epoch,
                    fence_read_epoch);
  }

  std::vector<PinReconcileAction> OnReadbackCompleted(
      const std::string& pid,
      const std::string& id,
      bool read_ok,
      uint64_t read_started_epoch,
      bool disk_present,
      const std::optional<PinLocation>& disk_loc,
      bool writable,
      uint64_t next_gen,
      uint64_t next_readback_epoch,
      bool disk_tombstoned = false,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    if (auto mit = rejected_readback_epoch_by_profile_.find(pid);
        mit != rejected_readback_epoch_by_profile_.end() &&
        read_started_epoch <= mit->second) {
      return {};
    }
    if (auto kit = rejected_readback_epoch_by_key_.find({pid, id});
        kit != rejected_readback_epoch_by_key_.end() &&
        read_started_epoch <= kit->second) {
      return {};
    }
    auto it = slots_.find({pid, id});
    if (it == slots_.end() || it->second.inflight != PinInflightOp::kNone) {
      return {};
    }
    Slot& slot = it->second;
    if (slot.awaiting_readback &&
        read_started_epoch < slot.required_readback_epoch) {
      return {};
    }
    const uint64_t effective_fence =
        (fence_read_epoch.has_value() &&
         *fence_read_epoch > read_started_epoch)
            ? *fence_read_epoch
            : read_started_epoch;
    if (!read_ok) {
      return EmitVerifyAndErase(it, 0, effective_fence);
    }
    if (disk_tombstoned) {
      if (!disk_present && disk_loc.has_value()) {
        return EmitVerifyAndErase(it, 0, effective_fence);
      }
      return EmitTombstoneAndErase(it, effective_fence);
    }
    if ((disk_present && !disk_loc.has_value()) ||
        (!disk_present && disk_loc.has_value())) {
      return EmitVerifyAndErase(it, 0, effective_fence);
    }
    const bool was_disk_known = slot.disk_known;
    slot.disk_known = true;
    slot.disk_location = disk_present ? disk_loc : std::nullopt;
    if (!slot.awaiting_readback) {
      return StepSlot(pid, id, writable, next_gen, next_readback_epoch,
                      effective_fence);
    }

    const DesiredState desired = DeriveDesired(slot);
    const bool present_match =
        desired.present && disk_present && *disk_loc == desired.location;
    const bool absent_intent_match =
        !desired.present && desired.absent && !disk_present;
    const bool observe_only_empty = !desired.present && !desired.absent;
    if (present_match || absent_intent_match || observe_only_empty) {
      slot.needs_absent_readback = false;
      slot.delete_origin_space_id.clear();
      PinReconcileAction act =
          MakeAction(PinReconcileActionKind::kFlushWaiters, pid, id);
      act.disk_known = true;
      act.disk_present = disk_present;
      if (disk_present) {
        act.target = *disk_loc;
      }
      act.target_move_seq = desired.present ? desired.move_seq : 0;
      act.schedule_sync = true;
      act.affected_holders = slot.holders;
      EraseSlotAndFenceReads(it, effective_fence);
      return {std::move(act)};
    }

    const DesiredState prev_desired = slot.readback_desired;
    slot.awaiting_readback = false;
    slot.required_readback_epoch = 0;
    if (!was_disk_known || desired != prev_desired) {
      return StepSlot(pid, id, writable, next_gen, next_readback_epoch,
                      effective_fence);
    }
    if (slot.readback_divergence_retries >= kMaxExternalDivergenceRetries) {
      return EmitVerifyAndErase(it, 0, effective_fence);
    }
    ++slot.readback_divergence_retries;
    return StepSlot(pid, id, writable, next_gen, next_readback_epoch,
                    effective_fence);
  }

  std::vector<PinReconcileAction> StepSlot(
      const std::string& pid,
      const std::string& id,
      bool writable,
      uint64_t next_gen,
      uint64_t readback_epoch,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    auto it = slots_.find({pid, id});
    if (it == slots_.end() || it->second.inflight != PinInflightOp::kNone ||
        it->second.awaiting_readback) {
      return {};
    }
    Slot& slot = it->second;
    const DesiredState desired = DeriveDesired(slot);
    if (desired.present) {
      slot.had_delete_intent = false;
      slot.create_canceled = false;
      slot.needs_absent_readback = false;
      if (!slot.disk_known ||
          (slot.disk_location.has_value() &&
           *slot.disk_location == desired.location)) {
        return StartReadback(slot, pid, id, readback_epoch, desired,
                             desired.location, desired.move_seq,
                             /*include_holders=*/true);
      }
      if (!writable || next_gen == 0) {
        return EmitVerifyAndErase(it, 0, fence_read_epoch);
      }
      const bool row_exists_on_disk = slot.disk_location.has_value();
      slot.inflight = PinInflightOp::kUpsert;
      slot.inflight_gen = next_gen;
      slot.inflight_move_seq = desired.move_seq;
      slot.inflight_target = desired.location;
      slot.delete_origin_space_id.clear();
      PinReconcileAction act =
          MakeAction(PinReconcileActionKind::kUpsert, pid, id);
      act.op_gen = next_gen;
      act.url = std::string(EffectiveUrl(slot));
      act.target = desired.location;
      act.target_move_seq = desired.move_seq;
      act.patch_location_only = row_exists_on_disk;
      return {std::move(act)};
    }
    if (desired.absent) {
      if (slot.disk_known && !slot.disk_location.has_value()) {
        return StartReadback(slot, pid, id, readback_epoch, desired,
                             std::nullopt, 0, /*include_holders=*/false);
      }
      if (!writable || next_gen == 0) {
        return EmitVerifyAndErase(it, 0, fence_read_epoch);
      }
      slot.inflight = PinInflightOp::kRemove;
      slot.inflight_gen = next_gen;
      slot.inflight_move_seq = 0;
      slot.inflight_target.reset();
      if (slot.disk_known && slot.disk_location.has_value() &&
          !slot.disk_location->space_id.empty()) {
        slot.inflight_origin_space_id = slot.disk_location->space_id;
        slot.delete_origin_space_id = slot.disk_location->space_id;
      } else if (slot.fallback_snapshot.has_value() &&
                 !slot.fallback_snapshot->space_id.empty()) {
        slot.inflight_origin_space_id = slot.fallback_snapshot->space_id;
        slot.delete_origin_space_id = slot.fallback_snapshot->space_id;
      } else {
        slot.inflight_origin_space_id = slot.delete_origin_space_id;
      }
      PinReconcileAction act =
          MakeAction(PinReconcileActionKind::kRemove, pid, id);
      act.op_gen = next_gen;
      return {std::move(act)};
    }
    if (slot.needs_absent_readback) {
      return StartReadback(slot, pid, id, readback_epoch, DesiredState{},
                           slot.disk_known ? slot.disk_location : std::nullopt,
                           0, /*include_holders=*/false);
    }
    PinReconcileAction act =
        MakeAction(PinReconcileActionKind::kFlushWaiters, pid, id);
    act.disk_known = slot.disk_known;
    act.disk_present = slot.disk_known && slot.disk_location.has_value();
    if (act.disk_present) {
      act.target = *slot.disk_location;
    }
    act.schedule_sync = true;
    EraseSlotAndFenceReads(it, fence_read_epoch);
    return {std::move(act)};
  }

  // Single-source-of-truth queries (cover in-flight ops and awaiting_readback).
  bool IsKeyManaged(const std::string& pid, const std::string& id) const {
    return slots_.contains({pid, id});
  }

  bool IsInflight(const std::string& pid,
                  const std::string& id,
                  PinInflightOp op,
                  uint64_t op_gen = 0) const {
    if (op == PinInflightOp::kNone) {
      return false;
    }
    const auto it = slots_.find({pid, id});
    if (it == slots_.end() || it->second.inflight != op) {
      return false;
    }
    return op_gen == 0 || it->second.inflight_gen == op_gen;
  }

  bool IsAnyInflight(const std::string& pid, const std::string& id) const {
    const auto it = slots_.find({pid, id});
    return it != slots_.end() && it->second.inflight != PinInflightOp::kNone;
  }

  bool IsAwaitingReadback(const std::string& pid, const std::string& id) const {
    const auto it = slots_.find({pid, id});
    return it != slots_.end() && it->second.awaiting_readback;
  }

  bool HasHolderTab(const std::string& pid,
                    const std::string& id,
                    uintptr_t sidebar_id,
                    int tab_id,
                    uint64_t bind_gen) const {
    const auto it = slots_.find({pid, id});
    if (it == slots_.end()) {
      return false;
    }
    for (const PinHolderState& h : it->second.holders) {
      if (h.sidebar_id == sidebar_id && h.tab_id == tab_id &&
          (bind_gen == 0 || h.bind_gen == bind_gen)) {
        return true;
      }
    }
    return false;
  }

  bool BlocksUnboundCreateForUrl(const std::string& pid,
                                 std::string_view url) const {
    const std::string_view trimmed = TrimAsciiWhitespace(url);
    if (trimmed.empty()) {
      return false;
    }
    for (const auto& [key, slot] : slots_) {
      if (key.first == pid && EffectiveUrl(slot) == trimmed) {
        return true;
      }
    }
    return false;
  }

  // Covers desired, disk, snapshot, inflight_target, inflight_origin_space_id,
  // delete_origin_space_id (retained through readback), and all live holders.
  bool HasActiveWorkForSpace(const std::string& pid,
                             std::string_view space_id) const {
    if (pid.empty() || space_id.empty()) {
      return false;
    }
    for (const auto& [key, slot] : slots_) {
      if (key.first != pid) {
        continue;
      }
      const DesiredState desired = DeriveDesired(slot);
      if (desired.present && desired.location.space_id == space_id) {
        return true;
      }
      if (slot.disk_known && slot.disk_location.has_value() &&
          slot.disk_location->space_id == space_id) {
        return true;
      }
      if (slot.fallback_snapshot.has_value() &&
          slot.fallback_snapshot->space_id == space_id) {
        return true;
      }
      if (slot.inflight_target.has_value() &&
          slot.inflight_target->space_id == space_id) {
        return true;
      }
      if (!slot.inflight_origin_space_id.empty() &&
          slot.inflight_origin_space_id == space_id) {
        return true;
      }
      if (!slot.delete_origin_space_id.empty() &&
          slot.delete_origin_space_id == space_id) {
        return true;
      }
      for (const PinHolderState& h : slot.holders) {
        if (h.location.space_id == space_id) {
          return true;
        }
      }
    }
    return false;
  }

  std::vector<std::string> ActivePinIdsForProfile(
      const std::string& pid) const {
    std::vector<std::string> out;
    for (const auto& [key, slot] : slots_) {
      if (key.first == pid) {
        out.push_back(key.second);
      }
    }
    return out;
  }

  // Rejects any read with `read_started_epoch <= floor` for this `(pid, id)`
  // key without affecting sibling keys in `pid`.
  void ClearPin(const std::string& pid,
                const std::string& id,
                std::optional<uint64_t> clear_epoch = std::nullopt) {
    if (pid.empty() || id.empty()) {
      return;
    }
    if (auto it = slots_.find({pid, id}); it != slots_.end()) {
      EraseSlotAndFenceReads(it, clear_epoch);
      return;
    }
    if (clear_epoch.has_value()) {
      RaiseOptionalFloor(rejected_readback_epoch_by_key_, {pid, id},
                         *clear_epoch);
    }
  }

  // Rejects any read with `read_started_epoch <= floor` for all keys in `pid`
  // and prunes subsumed per-key floors in `pid`.
  void ClearProfile(const std::string& pid,
                    std::optional<uint64_t> clear_epoch = std::nullopt) {
    if (pid.empty()) {
      return;
    }
    std::optional<uint64_t> floor_ep = clear_epoch;
    for (auto it = slots_.begin(); it != slots_.end();) {
      if (it->first.first == pid) {
        if (it->second.awaiting_readback &&
            (!floor_ep.has_value() ||
             it->second.required_readback_epoch > *floor_ep)) {
          floor_ep = it->second.required_readback_epoch;
        }
        it = slots_.erase(it);
      } else {
        ++it;
      }
    }
    if (floor_ep.has_value()) {
      const uint64_t raised = RaiseOptionalFloor(
          rejected_readback_epoch_by_profile_, pid, *floor_ep);
      std::erase_if(rejected_readback_epoch_by_key_, [&](const auto& kv) {
        return kv.first.first == pid && kv.second <= raised;
      });
    }
  }

  // Aborts only `(pid, id)` when readback epoch allocation is exhausted,
  // fencing late reads for this key without touching sibling keys in `pid`.
  std::vector<PinReconcileAction> AbortKeyForExhaustedEpoch(
      const std::string& pid,
      const std::string& id) {
    if (pid.empty() || id.empty()) {
      return {};
    }
    if (auto it = slots_.find({pid, id}); it != slots_.end()) {
      return EmitVerifyAndErase(it, 0, UINT64_MAX);
    }
    RaiseOptionalFloor(rejected_readback_epoch_by_key_, {pid, id}, UINT64_MAX);
    PinReconcileAction act =
        MakeAction(PinReconcileActionKind::kMarkVerify, pid, id);
    act.refresh_store = true;
    return {std::move(act)};
  }

  bool Empty() const { return slots_.empty(); }

 private:
  static const PinHolderState* WinningHolder(const Slot& slot) {
    if (slot.holders.empty()) {
      return nullptr;
    }
    const PinHolderState* best = &slot.holders.front();
    for (const PinHolderState& h : slot.holders) {
      if (h.move_seq > best->move_seq) {
        best = &h;
      }
    }
    return best;
  }

  template <typename MapT>
  static uint64_t RaiseOptionalFloor(MapT& table,
                                     const typename MapT::key_type& key,
                                     uint64_t value) {
    auto it = table.find(key);
    if (it == table.end()) {
      table.emplace(key, value);
      return value;
    }
    if (value > it->second) {
      it->second = value;
    }
    return it->second;
  }

  static PinReconcileAction MakeAction(PinReconcileActionKind kind,
                                       const std::string& pid,
                                       const std::string& id) {
    PinReconcileAction act;
    act.kind = kind;
    act.profile_id = pid;
    act.pin_id = id;
    return act;
  }

  static std::vector<PinReconcileAction> StartReadback(
      Slot& slot,
      const std::string& pid,
      const std::string& id,
      uint64_t readback_epoch,
      const DesiredState& readback_desired,
      const std::optional<PinLocation>& target,
      uint64_t move_seq,
      bool include_holders) {
    slot.awaiting_readback = true;
    slot.required_readback_epoch = readback_epoch;
    slot.readback_desired = readback_desired;
    PinReconcileAction act =
        MakeAction(PinReconcileActionKind::kRequestReadback, pid, id);
    act.required_readback_epoch = readback_epoch;
    act.disk_known = slot.disk_known;
    act.disk_present = slot.disk_known && slot.disk_location.has_value();
    if (target.has_value()) {
      act.target = *target;
    }
    act.target_move_seq = move_seq;
    act.refresh_store = true;
    if (include_holders) {
      act.affected_holders = slot.holders;
    }
    return {std::move(act)};
  }

  static void UpdateFallbackUrl(Slot& slot) {
    const std::string_view url = EffectiveUrl(slot);
    if (!url.empty()) {
      slot.fallback_url = std::string(url);
    }
  }

  bool TryReleaseIdleSlot(std::map<Key, Slot>::iterator& it,
                          std::vector<PinReconcileAction>& actions,
                          std::optional<uint64_t> fence_read_epoch) {
    Slot& slot = it->second;
    if (slot.awaiting_readback || slot.inflight != PinInflightOp::kNone ||
        !slot.holders.empty() || slot.had_delete_intent ||
        slot.needs_absent_readback || slot.create_canceled) {
      return false;
    }
    PinReconcileAction act = MakeAction(PinReconcileActionKind::kFlushWaiters,
                                        it->first.first, it->first.second);
    act.disk_known = slot.disk_known;
    act.disk_present = slot.disk_known && slot.disk_location.has_value();
    if (act.disk_present) {
      act.target = *slot.disk_location;
    }
    act.schedule_sync = true;
    actions.push_back(std::move(act));
    it = EraseSlotAndFenceReads(it, fence_read_epoch);
    return true;
  }

  std::map<Key, Slot>::iterator EraseSlotAndFenceReads(
      std::map<Key, Slot>::iterator it,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    std::optional<uint64_t> floor_ep = fence_read_epoch;
    if (it->second.awaiting_readback &&
        (!floor_ep.has_value() ||
         it->second.required_readback_epoch > *floor_ep)) {
      floor_ep = it->second.required_readback_epoch;
    }
    if (floor_ep.has_value()) {
      RaiseOptionalFloor(rejected_readback_epoch_by_key_, it->first, *floor_ep);
    }
    return slots_.erase(it);
  }

  std::vector<PinReconcileAction> EmitTombstoneAndErase(
      std::map<Key, Slot>::iterator it,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    const std::string pid = it->first.first;
    const std::string id = it->first.second;
    if (!it->second.holders.empty()) {
      const DesiredState desired = DeriveDesired(it->second);
      PinReconcileAction act =
          MakeAction(PinReconcileActionKind::kRotatePinId, pid, id);
      act.url = std::string(EffectiveUrl(it->second));
      act.target = desired.location;
      act.target_move_seq = desired.move_seq;
      act.fallback_snapshot = it->second.fallback_snapshot;
      act.tombstoned = true;
      act.schedule_sync = true;
      act.affected_holders = it->second.holders;
      EraseSlotAndFenceReads(it, fence_read_epoch);
      return {std::move(act)};
    }
    PinReconcileAction act =
        MakeAction(PinReconcileActionKind::kFlushWaiters, pid, id);
    act.disk_known = true;
    act.disk_present = false;
    act.tombstoned = true;
    act.schedule_sync = true;
    EraseSlotAndFenceReads(it, fence_read_epoch);
    return {std::move(act)};
  }

  std::vector<PinReconcileAction> EmitVerifyAndErase(
      std::map<Key, Slot>::iterator it,
      uint64_t failed_move_seq,
      std::optional<uint64_t> fence_read_epoch = std::nullopt) {
    PinReconcileAction act = MakeAction(PinReconcileActionKind::kMarkVerify,
                                        it->first.first, it->first.second);
    act.failed_move_seq = failed_move_seq;
    act.refresh_store = true;
    act.affected_holders = it->second.holders;
    EraseSlotAndFenceReads(it, fence_read_epoch);
    return {std::move(act)};
  }

  std::map<Key, Slot> slots_;
  std::map<std::string, uint64_t> rejected_readback_epoch_by_profile_;
  std::map<Key, uint64_t> rejected_readback_epoch_by_key_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PIN_RECONCILER_H_
