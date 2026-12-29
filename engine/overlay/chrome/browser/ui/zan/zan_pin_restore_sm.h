// Copyright 2026 The Zan Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PIN_RESTORE_SM_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PIN_RESTORE_SM_H_

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"

namespace zan {

enum class PinRestorePhase { kPendingPassive, kPendingExplicitUndo, kDeferredUnpin };
enum class UnpinDiskState { kUnknown, kPresent, kConfirmedAbsent };
enum class UndoTombstoneClass { kNone, kSelfRemovable, kExternalOrRemoved };
enum class PeekDecisionKind { kClearUnpinOnly, kStartUnpinRemove, kRestoreAction };
enum class RestoreActionKind {
  kNone, kDefer, kKeepLive, kReviveSnapshot,
  kMintWithUserIntent, kSeedUserMoveBaseline, kPostDeferredUnpin,
};

struct RestoreTabKey {
  std::string profile_id;
  int tab_id = 0;
  auto operator<=>(const RestoreTabKey&) const = default;
};
struct RestorePinKey {
  std::string profile_id, pin_id;
  auto operator<=>(const RestorePinKey&) const = default;
};
inline std::string NormalizeRestoreSpaceOwner(std::string_view owner) {
  return owner.empty() ? std::string("Default") : std::string(owner);
}
struct RestoreSpaceKey {
  std::string profile_id, space_id;
  static RestoreSpaceKey Make(std::string_view owner, std::string_view space) {
    return {NormalizeRestoreSpaceOwner(owner), std::string(space)};
  }
  auto operator<=>(const RestoreSpaceKey&) const = default;
};
inline bool IsRestoreSpaceDeleted(const std::set<RestoreSpaceKey>& deleted_spaces,
                                  std::string_view profile_id, std::string_view space_id) {
  if (space_id.empty()) return false;
  const std::string owner = NormalizeRestoreSpaceOwner(profile_id), sp(space_id);
  return deleted_spaces.contains({owner, sp}) ||
         (owner == "Default" && deleted_spaces.contains({std::string(), sp}));
}

struct PendingPinRestore {
  uint64_t entry_id = 0;
  std::string profile_id;
  int tab_id = 0;
  std::string orig_space_id, orig_folder_id, orig_pinned_url, pin_id;
  uint64_t bind_gen = 0, loc_edit_gen = 0;
  PinRestorePhase phase = PinRestorePhase::kPendingPassive;
  bool user_moved_unsynced = false, reread_pending = false;
  uint64_t min_read_epoch = 0, handoff_ticket_id = 0;
};
struct PendingUnpinOp {
  uint64_t entry_id = 0;
  std::string profile_id, pin_id;
  uintptr_t origin_sidebar = 0;
  int origin_tab_id = 0;
  uint64_t origin_bind_gen = 0;
  uintptr_t current_sidebar = 0;
  int current_tab_id = 0;
  uint64_t current_bind_gen = 0;
  std::string orig_pinned_url;
  uint64_t min_read_epoch = 0, handoff_ticket_id = 0;
};
struct HandOffTicket {
  uint64_t ticket_id = 0;
  std::string profile_id;
  uint64_t profile_life_gen = 0;
  bool has_restore = false, has_unpin = false;
};
struct InstallRestoreOutcome {
  bool installed = false, need_reschedule_deferred_unpin = false, need_reread = false;
  uint64_t expected_bind_gen = 0, expected_loc_edit_gen = 0;
};
struct RestoreDecision {
  int tab_id = 0;
  RestoreActionKind action = RestoreActionKind::kNone;
  std::string pin_id, orig_pinned_url, restore_space_id, restore_folder_id;
  uint64_t pre_clear_bind_gen = 0, expected_bind_gen = 0, expected_loc_edit_gen = 0;
  auto operator<=>(const RestoreDecision&) const = default;
};
struct DecisionToken {
  PeekDecisionKind kind = PeekDecisionKind::kRestoreAction;
  RestoreActionKind action = RestoreActionKind::kNone;
  PinRestorePhase source_phase = PinRestorePhase::kPendingPassive;
  uint64_t entry_id = 0;
  std::string profile_id;
  int tab_id = 0;
  std::string pin_id;
  uintptr_t origin_sidebar = 0;
  uint64_t bind_gen = 0, loc_edit_gen = 0, min_read_epoch = 0;
  std::vector<uint64_t> participant_entry_ids;
  auto operator<=>(const DecisionToken&) const = default;
};
struct PeekedDecision {
  DecisionToken token;
  RestoreDecision restore;
  auto operator<=>(const PeekedDecision&) const = default;
};
struct PassiveImportInput {
  std::string orig_space_id, orig_folder_id, orig_pinned_url, pin_id;
  uint64_t bind_gen = 0, loc_edit_gen = 0, cleared_bind_gen = 0, current_read_epoch = 0, min_read_epoch = 0;
  bool profile_pins_ready = false, is_active_undo = false, has_user_pin_intent = false;
  bool has_live_pin = false, disk_tombstoned = false, legacy_tombstoned = false;
  bool orig_space_valid = false, orig_space_deleted = false;
};
struct ExplicitUndoInput {
  std::string orig_space_id, orig_folder_id, orig_pinned_url, pin_id;
  uint64_t bind_gen = 0, init_loc_edit_gen = 0, live_loc_edit_gen = 0;
  uint64_t cleared_bind_gen = 0, current_read_epoch = 0, min_read_epoch = 0;
  bool profile_pins_ready = false, profile_writable = true, migrating = false;
  bool verify_pending = false, remove_in_flight = false, pin_managed = false;
  bool pending_removed = false, pin_removed = false, retired = false;
  bool user_moved_unsynced = false, has_live_pin = false, has_revive_state = false;
  bool self_remove_receipt_matches = false, disk_tombstoned = false;
  bool legacy_tombstoned = false, external_tombstone = false, live_pin_synced = false;
  bool orig_space_valid = false, orig_space_deleted = false, orig_folder_valid = false;
};
struct LiveTabReadState {
  bool exists = false, pinned = false, essential_empty = true, pin_synced = false, has_user_pin_intent = false;
  uintptr_t sidebar_id = 0;
  uint64_t bind_gen = 0, loc_edit_gen = 0, cleared_bind_gen = 0;
  std::string pin_id;
  bool has_live_pin = false, has_revive_state = false, self_remove_receipt_matches = false;
  bool disk_tombstoned = false, legacy_tombstoned = false, external_tombstone = false;
  bool verify_pending = false, pending_removed = false, pin_removed = false;
  bool retired = false, remove_in_flight = false, pin_managed = false, orig_folder_valid = false;
};
struct UnpinDrainProbe {
  UnpinDiskState disk_state = UnpinDiskState::kUnknown;
  bool other_window_holds_pin = false, pin_managed = false, busy = false, can_begin_remove = false;
};
struct ProfileReadContext {
  std::string active_profile_id;
  bool profile_writable = false, read_complete = true, migrating = false;
  bool awaiting_verify = false, has_named_spaces = false, missing_tab_means_closed = false;
  uint64_t read_epoch = 0;
  std::set<std::string> valid_space_ids;
  std::set<RestoreSpaceKey> deleted_spaces;
  std::map<std::string, UnpinDrainProbe> unpin_probes;
  std::map<int, LiveTabReadState> live_tabs;
};
struct TabReplaceOutcome {
  bool moved_restore = false, reschedule_deferred_unpin = false, need_reread = false;
  uint64_t deferred_unpin_bind_gen = 0, deferred_unpin_loc_edit_gen = 0;
  bool sync_filed_tab_id = false;
};
struct FlushWaitersOutcome { bool request_reread = false; std::vector<int> mark_pin_removed_tabs; };

inline UndoTombstoneClass ClassifyExplicitUndoTombstone(const ExplicitUndoInput& in) {
  const bool key_tomb = in.pin_id.empty() ? in.legacy_tombstoned
                                          : (in.disk_tombstoned && !in.self_remove_receipt_matches);
  if (in.external_tombstone || key_tomb || (in.pin_removed && !in.self_remove_receipt_matches)) {
    return UndoTombstoneClass::kExternalOrRemoved;
  }
  return in.self_remove_receipt_matches ? UndoTombstoneClass::kSelfRemovable : UndoTombstoneClass::kNone;
}

class PinRestoreStateMachine {
 public:
  const std::map<uint64_t, PendingPinRestore>& restores() const { return restores_; }
  const std::map<uint64_t, PendingUnpinOp>& unpins() const { return unpins_; }

  const PendingPinRestore* FindPendingRestore(const RestoreTabKey& key) const {
    for (const auto& [id, e] : restores_) {
      if (e.profile_id == key.profile_id && e.tab_id == key.tab_id) return &e;
    }
    return nullptr;
  }
  const PendingUnpinOp* FindPendingUnpin(const RestorePinKey& pk) const {
    for (const auto& [id, op] : unpins_) {
      if (op.profile_id == pk.profile_id && op.pin_id == pk.pin_id) return &op;
    }
    return nullptr;
  }

  RestoreDecision OnPassiveImport(const RestoreTabKey& key, const PassiveImportInput& in) {
    if (key.profile_id.empty() || key.tab_id <= 0 || in.is_active_undo || in.bind_gen == 0) return {};
    uint64_t barrier = MaxBarrier(key.profile_id, in.pin_id, in.min_read_epoch);
    auto it = FindRestoreIt(key.profile_id, key.tab_id);
    if (it != restores_.end()) {
      const auto& cur = it->second;
      if ((cur.phase == PinRestorePhase::kDeferredUnpin && in.bind_gen <= cur.bind_gen) ||
          IsStaleBindGen(in.bind_gen, cur.bind_gen)) return {};
      if (cur.phase == PinRestorePhase::kPendingExplicitUndo && in.bind_gen == cur.bind_gen) {
        if (cur.pin_id == in.pin_id) BumpEpoch(it->second.min_read_epoch, barrier);
        return {};
      }
      if (cur.bind_gen == in.bind_gen) {
        BumpEpoch(barrier, cur.min_read_epoch);
        if (cur.handoff_ticket_id != 0) {
          BumpEpoch(it->second.min_read_epoch, barrier);
          return DeferDecision(it->second);
        }
      }
    }
    if (!in.profile_pins_ready || in.current_read_epoch < barrier) {
      if (in.pin_id.empty() && in.orig_pinned_url.empty()) return {};
      if (it != restores_.end() && it->second.bind_gen == in.bind_gen &&
          it->second.phase == PinRestorePhase::kPendingPassive && it->second.pin_id == in.pin_id) {
        BumpEpoch(it->second.min_read_epoch, barrier);
        return DeferDecision(it->second);
      }
      if (it != restores_.end()) restores_.erase(it);
      const uint64_t id = ++next_entry_id_;
      auto& e = restores_[id] = {id, key.profile_id, key.tab_id, in.orig_space_id, in.orig_folder_id,
                                 in.orig_pinned_url, in.pin_id, in.bind_gen, in.loc_edit_gen,
                                 PinRestorePhase::kPendingPassive, false, false, barrier, 0};
      return DeferDecision(e);
    }
    uint64_t baseline_loc = in.loc_edit_gen;
    if (it != restores_.end() && it->second.phase == PinRestorePhase::kPendingPassive &&
        it->second.bind_gen == in.bind_gen && it->second.pin_id == in.pin_id) {
      baseline_loc = it->second.loc_edit_gen;
    }
    const RestoreDecision d = EvaluatePassiveImportWithBaseline(key.tab_id, in, baseline_loc);
    ApplyImmediate(key, in.orig_space_id, in.orig_folder_id, in.orig_pinned_url, d);
    return d;
  }

  // Caller contract: caller must allocate a non-zero NextPinGen `bind_gen`
  // before calling OnExplicitUndo (including undos with an empty `pin_id`).
  RestoreDecision OnExplicitUndo(const RestoreTabKey& key, const ExplicitUndoInput& in) {
    if (key.profile_id.empty() || key.tab_id <= 0 || in.bind_gen == 0) return {};
    uint64_t barrier = MaxBarrier(key.profile_id, in.pin_id, in.min_read_epoch);
    bool prev_reread = false, same_explicit = false, moved_unsynced = in.user_moved_unsynced;
    uint64_t preserved_loc = in.init_loc_edit_gen;
    auto it = FindRestoreIt(key.profile_id, key.tab_id);
    if (it != restores_.end()) {
      const auto& cur = it->second;
      if (IsStaleBindGen(in.bind_gen, cur.bind_gen)) return {};
      if (cur.bind_gen == in.bind_gen) {
        BumpEpoch(barrier, cur.min_read_epoch);
        if (cur.handoff_ticket_id != 0) {
          BumpEpoch(it->second.min_read_epoch, barrier);
          it->second.user_moved_unsynced = it->second.user_moved_unsynced || in.user_moved_unsynced;
          if (it->second.phase == PinRestorePhase::kPendingPassive && it->second.pin_id == in.pin_id) {
            it->second.phase = PinRestorePhase::kPendingExplicitUndo;
            it->second.orig_space_id = in.orig_space_id;
            it->second.orig_folder_id = in.orig_folder_id;
            it->second.orig_pinned_url = in.orig_pinned_url;
          }
          return DeferDecision(it->second);
        }
        prev_reread = cur.reread_pending;
        if (cur.phase == PinRestorePhase::kPendingExplicitUndo && cur.pin_id == in.pin_id &&
            cur.orig_space_id == in.orig_space_id && cur.orig_folder_id == in.orig_folder_id &&
            cur.orig_pinned_url == in.orig_pinned_url) {
          same_explicit = true;
          preserved_loc = cur.loc_edit_gen;
          moved_unsynced = cur.user_moved_unsynced || in.user_moved_unsynced;
        }
      }
    }
    if (!IsExplicitUndoReady(in.profile_pins_ready, in.profile_writable, in.migrating,
                             in.verify_pending, in.remove_in_flight, in.pin_managed) ||
        in.current_read_epoch < barrier) {
      if (same_explicit) {
        BumpEpoch(it->second.min_read_epoch, barrier);
        it->second.user_moved_unsynced = moved_unsynced;
        return DeferDecision(it->second);
      }
      if (it != restores_.end()) restores_.erase(it);
      const uint64_t id = ++next_entry_id_;
      auto& e = restores_[id] = {id, key.profile_id, key.tab_id, in.orig_space_id, in.orig_folder_id,
                                 in.orig_pinned_url, in.pin_id, in.bind_gen, preserved_loc,
                                 PinRestorePhase::kPendingExplicitUndo, moved_unsynced, prev_reread, barrier, 0};
      return DeferDecision(e);
    }
    ExplicitUndoInput eval_in = in;
    eval_in.init_loc_edit_gen = preserved_loc;
    eval_in.user_moved_unsynced = moved_unsynced;
    const RestoreDecision d = EvaluateExplicitUndoReady(key.tab_id, eval_in);
    ApplyImmediate(key, in.orig_space_id, in.orig_folder_id, in.orig_pinned_url, d);
    return d;
  }

  bool ArmDeferredUnpin(const RestoreTabKey& key, uint64_t pre_clear_bind_gen,
                        uint64_t post_clear_bind_gen, uint64_t post_clear_loc_edit_gen) {
    if (key.profile_id.empty() || key.tab_id <= 0 || post_clear_bind_gen == 0) return false;
    auto it = FindRestoreIt(key.profile_id, key.tab_id);
    if (it != restores_.end()) {
      const uint64_t cmp = pre_clear_bind_gen ? pre_clear_bind_gen : post_clear_bind_gen;
      if (IsStaleBindGen(cmp, it->second.bind_gen) && it->second.bind_gen != post_clear_bind_gen) return false;
      restores_.erase(it);
    }
    PutDeferred(key, {}, {}, {}, post_clear_bind_gen, post_clear_loc_edit_gen);
    return true;
  }

  void OnTabClosed(const RestoreTabKey& key, uint64_t closed_bind_gen) {
    if (auto it = FindRestoreIt(key.profile_id, key.tab_id);
        it != restores_.end() && !IsStaleBindGen(closed_bind_gen, it->second.bind_gen)) {
      restores_.erase(it);
    }
  }

  void OnUserExplicitUnpin(const RestoreTabKey& key, const std::string& pin_id,
                           uintptr_t origin_sidebar, uint64_t origin_bind_gen,
                           const std::string& orig_pinned_url = {}, uint64_t min_read_epoch = 0) {
    if (origin_bind_gen == 0) return;
    if (auto it = FindRestoreIt(key.profile_id, key.tab_id); it != restores_.end()) {
      if (IsStaleBindGen(origin_bind_gen, it->second.bind_gen)) return;
      restores_.erase(it);
    }
    if (key.profile_id.empty() || pin_id.empty() || key.tab_id <= 0) return;
    uint64_t barrier = MaxBarrier(key.profile_id, pin_id, min_read_epoch);
    if (auto uit = FindUnpinByOriginIt(key.profile_id, pin_id, origin_sidebar, key.tab_id);
        uit != unpins_.end()) {
      auto& cur = uit->second;
      if (cur.origin_bind_gen == origin_bind_gen && cur.orig_pinned_url == orig_pinned_url) {
        BumpEpoch(cur.min_read_epoch, barrier);
        return;
      }
      if (IsStaleBindGen(origin_bind_gen, cur.current_bind_gen)) return;
      if (cur.current_bind_gen == origin_bind_gen) BumpEpoch(barrier, cur.min_read_epoch);
      unpins_.erase(uit);
    }
    const uint64_t id = ++next_entry_id_;
    unpins_[id] = {id, key.profile_id, pin_id, origin_sidebar, key.tab_id, origin_bind_gen,
                   origin_sidebar, key.tab_id, origin_bind_gen, orig_pinned_url, barrier, 0};
  }

  std::optional<std::string> OnUserExplicitPin(const RestoreTabKey& key, const std::string& pin_id,
                                               uint64_t new_bind_gen, uintptr_t origin_sidebar = 0,
                                               const std::string& target_url = {}) {
    std::optional<std::string> reused;
    if (!key.profile_id.empty() && new_bind_gen != 0) {
      auto can_reuse_pin = [&](const std::string& candidate_pin) {
        bool has_any = false;
        for (const auto& [id, op] : unpins_) {
          if (op.profile_id != key.profile_id || op.pin_id != candidate_pin) continue;
          has_any = true;
          const bool matches_current =
              op.current_tab_id == key.tab_id &&
              (origin_sidebar == 0 || op.current_sidebar == 0 || op.current_sidebar == origin_sidebar);
          const bool matches_origin =
              op.origin_tab_id == key.tab_id &&
              (origin_sidebar == 0 || op.origin_sidebar == 0 || op.origin_sidebar == origin_sidebar);
          if ((matches_origin && !matches_current) ||
              (op.handoff_ticket_id != 0 && (matches_current || matches_origin)) ||
              new_bind_gen <= op.current_bind_gen) {
            return false;
          }
        }
        return has_any;
      };
      if (!pin_id.empty()) {
        if (can_reuse_pin(pin_id)) reused = pin_id;
      } else {
        uint64_t best_gen = 0;
        const PendingUnpinOp* best_op = nullptr;
        bool tie = false;
        for (const auto& [id, op] : unpins_) {
          if (op.profile_id != key.profile_id || op.current_tab_id != key.tab_id ||
              (origin_sidebar != 0 && op.current_sidebar != 0 && op.current_sidebar != origin_sidebar)) continue;
          if (!best_op || op.origin_bind_gen > best_gen) {
            best_gen = op.origin_bind_gen;
            best_op = &op;
            tie = false;
          } else if (op.origin_bind_gen == best_gen && op.pin_id != best_op->pin_id) {
            tie = true;
          }
        }
        if (best_op && !tie && best_op->handoff_ticket_id == 0 &&
            (target_url.empty() || best_op->orig_pinned_url.empty() || best_op->orig_pinned_url == target_url) &&
            can_reuse_pin(best_op->pin_id)) {
          reused = best_op->pin_id;
        }
      }
      if (reused) {
        std::erase_if(unpins_, [&](const auto& kv) {
          return kv.second.profile_id == key.profile_id && kv.second.pin_id == *reused;
        });
      }
    }
    if (auto it = FindRestoreIt(key.profile_id, key.tab_id);
        it != restores_.end() && !IsStaleBindGen(new_bind_gen, it->second.bind_gen)) {
      restores_.erase(it);
    }
    return reused;
  }

  std::optional<HandOffTicket> BeginTabHandOff(const RestoreTabKey& from_key, uintptr_t from_sidebar,
                                               uint64_t current_bind_gen) {
    if (from_key.profile_id.empty() || from_key.tab_id <= 0) return std::nullopt;
    const uint64_t tid = ++next_ticket_id_;
    bool has_restore = false, has_unpin = false;
    if (auto it = FindRestoreIt(from_key.profile_id, from_key.tab_id);
        it != restores_.end() && it->second.handoff_ticket_id == 0 &&
        (current_bind_gen == 0 || it->second.bind_gen == current_bind_gen)) {
      it->second.handoff_ticket_id = tid;
      has_restore = true;
    }
    for (auto& [id, op] : unpins_) {
      if (op.profile_id == from_key.profile_id && op.handoff_ticket_id == 0 &&
          op.current_tab_id == from_key.tab_id &&
          (from_sidebar == 0 || op.current_sidebar == from_sidebar) &&
          (current_bind_gen == 0 || current_bind_gen >= op.current_bind_gen)) {
        op.handoff_ticket_id = tid;
        if (current_bind_gen > op.current_bind_gen) op.current_bind_gen = current_bind_gen;
        has_unpin = true;
      }
    }
    if (!has_restore && !has_unpin) return std::nullopt;
    return HandOffTicket{tid, from_key.profile_id, ProfileState(from_key.profile_id).life_gen,
                         has_restore, has_unpin};
  }

  InstallRestoreOutcome CompleteTabHandOff(const HandOffTicket& ticket, const RestoreTabKey& to_key,
                                           uintptr_t to_sidebar, uint64_t min_read_epoch = 0) {
    if (ticket.ticket_id == 0 || to_key.profile_id != ticket.profile_id || to_key.tab_id <= 0 ||
        ticket.profile_life_gen != ProfileState(ticket.profile_id).life_gen) return {};
    std::vector<uint64_t> rids, uids;
    for (const auto& [id, e] : restores_) if (e.handoff_ticket_id == ticket.ticket_id) rids.push_back(id);
    for (const auto& [id, op] : unpins_) if (op.handoff_ticket_id == ticket.ticket_id) uids.push_back(id);
    if (rids.empty() && uids.empty()) return {};
    // Phase 1: pre-check for restore collisions without mutating anything.
    for (uint64_t rid : rids) {
      if (HasRestoreTargetConflict(to_key.profile_id, restores_.at(rid), to_key.tab_id)) return {};
    }
    // Phase 2: atomic commit with OR-merged wakeups.
    InstallRestoreOutcome out;
    out.installed = true;
    for (uint64_t uid : uids) {
      auto& op = unpins_.at(uid);
      op.current_tab_id = to_key.tab_id;
      op.current_sidebar = to_sidebar;
      op.handoff_ticket_id = 0;
      BumpEpoch(op.min_read_epoch, MaxBarrier(op.profile_id, op.pin_id, min_read_epoch));
      out.need_reread = true;
    }
    for (uint64_t rid : rids) {
      auto& e = restores_.at(rid);
      std::erase_if(restores_, [&](const auto& kv) {
        return kv.first != rid && kv.second.profile_id == to_key.profile_id && kv.second.tab_id == to_key.tab_id;
      });
      e.tab_id = to_key.tab_id;
      e.handoff_ticket_id = 0;
      const bool deferred = e.phase == PinRestorePhase::kDeferredUnpin;
      if (!deferred) BumpEpoch(e.min_read_epoch, MaxBarrier(e.profile_id, e.pin_id, min_read_epoch));
      out.need_reschedule_deferred_unpin = out.need_reschedule_deferred_unpin || deferred;
      out.need_reread = out.need_reread || !deferred;
      out.expected_bind_gen = e.bind_gen;
      out.expected_loc_edit_gen = e.loc_edit_gen;
    }
    return out;
  }

  InstallRestoreOutcome CancelTabHandOff(const HandOffTicket& ticket, uint64_t min_read_epoch = 0) {
    InstallRestoreOutcome out;
    if (ticket.ticket_id == 0 || ticket.profile_life_gen != ProfileState(ticket.profile_id).life_gen) return out;
    for (auto& [id, op] : unpins_) {
      if (op.handoff_ticket_id != ticket.ticket_id) continue;
      op.handoff_ticket_id = 0;
      BumpEpoch(op.min_read_epoch, MaxBarrier(op.profile_id, op.pin_id, min_read_epoch));
      out.installed = out.need_reread = true;
    }
    for (auto& [id, e] : restores_) {
      if (e.handoff_ticket_id != ticket.ticket_id) continue;
      e.handoff_ticket_id = 0;
      const bool deferred = e.phase == PinRestorePhase::kDeferredUnpin;
      if (!deferred) BumpEpoch(e.min_read_epoch, MaxBarrier(e.profile_id, e.pin_id, min_read_epoch));
      out.installed = true;
      out.need_reschedule_deferred_unpin = out.need_reschedule_deferred_unpin || deferred;
      out.need_reread = out.need_reread || !deferred;
      out.expected_bind_gen = e.bind_gen;
      out.expected_loc_edit_gen = e.loc_edit_gen;
    }
    return out;
  }

  TabReplaceOutcome OnTabReplaced(const std::string& profile_id, int old_tab_id, int new_tab_id,
                                  uint64_t min_read_epoch = 0) {
    if (profile_id.empty() || old_tab_id <= 0 || new_tab_id <= 0 || old_tab_id == new_tab_id) return {};
    auto it = FindRestoreIt(profile_id, old_tab_id);
    if (it != restores_.end() && HasRestoreTargetConflict(profile_id, it->second, new_tab_id)) return {};
    bool need_reread = false;
    for (auto& [id, op] : unpins_) {
      if (op.profile_id == profile_id && op.current_tab_id == old_tab_id) {
        op.current_tab_id = new_tab_id;
        BumpEpoch(op.min_read_epoch, MaxBarrier(profile_id, op.pin_id, min_read_epoch));
        if (op.handoff_ticket_id == 0) need_reread = true;
      }
    }
    if (it != restores_.end()) {
      if (auto dst = FindRestoreIt(profile_id, new_tab_id); dst != restores_.end()) restores_.erase(dst);
      auto& e = it->second;
      e.tab_id = new_tab_id;
      const bool deferred = e.phase == PinRestorePhase::kDeferredUnpin;
      if (!deferred) BumpEpoch(e.min_read_epoch, MaxBarrier(profile_id, e.pin_id, min_read_epoch));
      const bool resched = deferred && e.handoff_ticket_id == 0;
      need_reread = need_reread || (!deferred && e.handoff_ticket_id == 0);
      return {true, resched, need_reread, e.bind_gen, e.loc_edit_gen, true};
    }
    return {false, false, need_reread, 0, 0, true};
  }

  bool OnDeferredUnpinTaskFired(const RestoreTabKey& key, uint64_t task_bind_gen, uint64_t task_loc_edit_gen,
                                uint64_t live_bind_gen, uint64_t live_loc_edit_gen, bool live_pin_id_empty,
                                bool live_essential_empty, bool live_has_user_pin_intent) {
    auto it = FindRestoreIt(key.profile_id, key.tab_id);
    if (it == restores_.end() || it->second.handoff_ticket_id != 0 ||
        it->second.phase != PinRestorePhase::kDeferredUnpin ||
        it->second.bind_gen != task_bind_gen || it->second.loc_edit_gen != task_loc_edit_gen) return false;
    restores_.erase(it);
    return live_bind_gen == task_bind_gen && live_loc_edit_gen == task_loc_edit_gen &&
           live_pin_id_empty && live_essential_empty && !live_has_user_pin_intent;
  }

  bool OnMigrationEnded(const std::string& profile_id, uint64_t min_read_epoch) {
    if (!profile_id.empty()) BumpEpoch(profile_state_[profile_id].min_read_epoch, min_read_epoch);
    return FenceProfileEntries(profile_id, std::nullopt, min_read_epoch);
  }
  bool OnPinKeySettled(const std::string& profile_id, const std::string& pin_id, uint64_t min_read_epoch) {
    if (!profile_id.empty() && !pin_id.empty()) BumpEpoch(pin_barriers_[{profile_id, pin_id}], min_read_epoch);
    return FenceProfileEntries(profile_id, pin_id, min_read_epoch);
  }
  // Caller contract: `safe_read_epoch` must guarantee that no window of
  // `profile_id` will ever submit an older in-flight read or cached epoch.
  void PrunePinBarriersBelow(const std::string& profile_id, uint64_t safe_read_epoch) {
    std::erase_if(pin_barriers_, [&](const auto& kv) {
      return kv.first.profile_id == profile_id && kv.second <= safe_read_epoch;
    });
  }
  void OnProfileDeleted(const std::string& profile_id) {
    std::erase_if(restores_, [&](const auto& kv) { return kv.second.profile_id == profile_id; });
    std::erase_if(unpins_, [&](const auto& kv) { return kv.second.profile_id == profile_id; });
    std::erase_if(pin_barriers_, [&](const auto& kv) { return kv.first.profile_id == profile_id; });
    if (!profile_id.empty()) { ++profile_state_[profile_id].life_gen; profile_state_[profile_id].min_read_epoch = 0; }
  }

  FlushWaitersOutcome OnFlushWaitersRemoveDone(const std::string& profile_id, const std::string& pin_id,
                                               bool disk_known, bool disk_present,
                                               bool self_remove_receipt_matches, bool external_tombstone,
                                               const std::map<int, uint64_t>& live_tab_bind_gens,
                                               uint64_t min_read_epoch, bool is_full_snapshot = false) {
    FlushWaitersOutcome out;
    if (!disk_known || profile_id.empty() || pin_id.empty()) return out;
    BumpEpoch(pin_barriers_[{profile_id, pin_id}], min_read_epoch);
    const uint64_t barrier = MaxBarrier(profile_id, pin_id, min_read_epoch);
    for (auto& [id, op] : unpins_) {
      if (op.profile_id == profile_id && op.pin_id == pin_id &&
          (BumpEpoch(op.min_read_epoch, barrier) || disk_present)) {
        out.request_reread = true;
      }
    }
    for (auto it = restores_.begin(); it != restores_.end();) {
      auto& e = it->second;
      if (e.profile_id != profile_id || e.pin_id != pin_id || e.phase == PinRestorePhase::kDeferredUnpin) {
        ++it; continue;
      }
      auto lit = live_tab_bind_gens.find(e.tab_id);
      const bool missing = (lit == live_tab_bind_gens.end());
      if ((missing && is_full_snapshot && e.handoff_ticket_id == 0) || (!missing && lit->second != e.bind_gen)) {
        it = restores_.erase(it);
      } else if (disk_present) {
        BumpEpoch(e.min_read_epoch, barrier);
        out.request_reread = true;
        ++it;
      } else if ((e.phase == PinRestorePhase::kPendingExplicitUndo &&
                  self_remove_receipt_matches && !external_tombstone) || missing) {
        if (BumpEpoch(e.min_read_epoch, barrier) || !e.reread_pending) {
          e.reread_pending = true;
          out.request_reread = true;
        }
        ++it;
      } else {
        out.mark_pin_removed_tabs.push_back(e.tab_id);
        it = restores_.erase(it);
      }
    }
    return out;
  }

  std::optional<PeekedDecision> PeekNextDecision(const std::string& profile_id, const ProfileReadContext& ctx) {
    if (!IsContextActionable(profile_id, ctx)) return std::nullopt;
    std::erase_if(restores_, [&](const auto& kv) {
      return kv.second.profile_id == profile_id && IsRestoreDeadInCtx(kv.second, ctx);
    });
    std::vector<std::string> pin_ids;
    std::set<std::string> seen_pins;
    for (const auto& [id, op] : unpins_) {
      if (op.profile_id == profile_id && seen_pins.insert(op.pin_id).second) pin_ids.push_back(op.pin_id);
    }
    for (const std::string& pin_id : pin_ids) {
      UnpinGroupEval g = EvaluateUnpinGroup(profile_id, pin_id, ctx);
      if (g.eval == UnpinEval::kDropAbsent) {
        for (uint64_t id : g.participants) unpins_.erase(id);
        continue;
      }
      if (g.eval == UnpinEval::kClearOnly || g.eval == UnpinEval::kStartRemove) {
        const auto kind = (g.eval == UnpinEval::kClearOnly) ? PeekDecisionKind::kClearUnpinOnly
                                                            : PeekDecisionKind::kStartUnpinRemove;
        const auto& anchor = unpins_.at(g.participants.front());
        return PeekedDecision{{kind, RestoreActionKind::kNone, PinRestorePhase::kPendingPassive,
                               anchor.entry_id, profile_id, anchor.origin_tab_id, anchor.pin_id,
                               anchor.origin_sidebar, anchor.origin_bind_gen, 0, g.group_eff,
                               std::move(g.participants)},
                              {}};
      }
    }
    for (const auto& [id, entry] : restores_) {
      if (entry.profile_id == profile_id) {
        if (auto peeked = EvaluateRestoreEntry(entry, ctx)) return peeked;
      }
    }
    return std::nullopt;
  }

  bool CanStartDecision(const PeekedDecision& expected, const ProfileReadContext& ctx) const {
    const auto& t = expected.token;
    if (!IsContextActionable(t.profile_id, ctx)) return false;
    if (t.kind != PeekDecisionKind::kRestoreAction) {
      if (t.participant_entry_ids.empty() || t.entry_id != t.participant_entry_ids.front() ||
          expected.restore != RestoreDecision{}) {
        return false;
      }
      auto it = unpins_.find(t.entry_id);
      if (it == unpins_.end() || !UnpinMatchesCommit(it->second, t)) return false;
      UnpinGroupEval g = EvaluateUnpinGroup(t.profile_id, t.pin_id, ctx);
      if (g.participants != t.participant_entry_ids || g.group_eff != t.min_read_epoch) return false;
      return (t.kind == PeekDecisionKind::kClearUnpinOnly) ? (g.eval == UnpinEval::kClearOnly)
                                                           : (g.eval == UnpinEval::kStartRemove);
    }
    auto it = restores_.find(t.entry_id);
    if (it == restores_.end() || !RestoreMatchesCommit(it->second, t)) return false;
    auto fresh = EvaluateRestoreEntry(it->second, ctx);
    return fresh.has_value() && *fresh == expected;
  }

  bool ConfirmExecutedOp(const DecisionToken& token) {
    if (token.kind != PeekDecisionKind::kRestoreAction) {
      if (token.participant_entry_ids.empty() || token.entry_id != token.participant_entry_ids.front()) return false;
      auto anchor_it = unpins_.find(token.entry_id);
      if (anchor_it == unpins_.end() || !UnpinMatchesCommit(anchor_it->second, token)) return false;
      for (uint64_t id : token.participant_entry_ids) {
        auto it = unpins_.find(id);
        if (it == unpins_.end() || it->second.handoff_ticket_id != 0 ||
            it->second.profile_id != token.profile_id || it->second.pin_id != token.pin_id) {
          return false;
        }
      }
      for (uint64_t id : token.participant_entry_ids) unpins_.erase(id);
      return true;
    }
    if (token.action == RestoreActionKind::kPostDeferredUnpin) return false;
    auto it = restores_.find(token.entry_id);
    if (it == restores_.end() || !RestoreMatchesCommit(it->second, token)) return false;
    restores_.erase(it);
    return true;
  }

  bool CompleteDeferredClear(const DecisionToken& token, uint64_t post_clear_bind_gen,
                             uint64_t post_clear_loc_edit_gen) {
    if (post_clear_bind_gen == 0 || post_clear_loc_edit_gen == 0 ||
        token.kind != PeekDecisionKind::kRestoreAction ||
        token.action != RestoreActionKind::kPostDeferredUnpin) return false;
    auto it = restores_.find(token.entry_id);
    if (it == restores_.end() || !RestoreMatchesCommit(it->second, token)) return false;
    const RestoreTabKey key{it->second.profile_id, it->second.tab_id};
    const std::string sp = it->second.orig_space_id, fld = it->second.orig_folder_id;
    const std::string url = it->second.orig_pinned_url;
    restores_.erase(it);
    PutDeferred(key, sp, fld, url, post_clear_bind_gen, post_clear_loc_edit_gen);
    return true;
  }

 private:
  enum class HolderCheck { kNone, kHasLiveHolder, kBlockedByFencedRestore };
  enum class UnpinEval { kSkip, kDropAbsent, kClearOnly, kStartRemove };
  struct ProfileEpochState { uint64_t life_gen = 0, min_read_epoch = 0; };

  static bool BumpEpoch(uint64_t& dst, uint64_t v) { return v > dst ? (dst = v, true) : false; }
  static bool IsStaleBindGen(uint64_t in_gen, uint64_t cur) { return cur != 0 && (in_gen == 0 || in_gen < cur); }
  static bool IsExplicitUndoReady(bool pins_ready, bool writable, bool migrating,
                                  bool verify_pending, bool remove_in_flight, bool pin_managed) {
    return pins_ready && writable && !migrating && !verify_pending && !remove_in_flight && !pin_managed;
  }
  static RestoreDecision DeferDecision(const PendingPinRestore& e) {
    return {e.tab_id, RestoreActionKind::kDefer, e.pin_id, e.orig_pinned_url, {}, {},
            e.bind_gen, e.bind_gen, e.loc_edit_gen};
  }
  static RestoreDecision DeferredDecision(int tid, const std::string& pid, const std::string& url,
                                          uint64_t pre, uint64_t cleared, uint64_t live_loc) {
    return {tid, RestoreActionKind::kPostDeferredUnpin, pid, url, {}, {}, pre,
            cleared ? cleared : pre, cleared ? cleared : live_loc};
  }
  static bool UnpinMatchesCommit(const PendingUnpinOp& op, const DecisionToken& t) {
    return op.entry_id == t.entry_id && op.handoff_ticket_id == 0 && op.profile_id == t.profile_id &&
           op.pin_id == t.pin_id && op.origin_sidebar == t.origin_sidebar &&
           op.origin_tab_id == t.tab_id && op.origin_bind_gen == t.bind_gen;
  }
  static bool RestoreMatchesCommit(const PendingPinRestore& e, const DecisionToken& t) {
    return e.entry_id == t.entry_id && e.handoff_ticket_id == 0 && e.phase != PinRestorePhase::kDeferredUnpin &&
           e.phase == t.source_phase && e.profile_id == t.profile_id && e.tab_id == t.tab_id &&
           e.pin_id == t.pin_id && e.bind_gen == t.bind_gen;
  }
  static bool IsContextActionable(const std::string& profile_id, const ProfileReadContext& ctx) {
    return !profile_id.empty() && (ctx.active_profile_id.empty() || ctx.active_profile_id == profile_id) &&
           ctx.profile_writable && ctx.read_complete && !ctx.migrating && !ctx.awaiting_verify;
  }

  std::map<uint64_t, PendingPinRestore>::iterator FindRestoreIt(const std::string& pid, int tid) {
    for (auto it = restores_.begin(); it != restores_.end(); ++it) {
      if (it->second.profile_id == pid && it->second.tab_id == tid) return it;
    }
    return restores_.end();
  }
  std::map<uint64_t, PendingUnpinOp>::iterator FindUnpinByOriginIt(const std::string& pid, const std::string& pin_id,
                                                                   uintptr_t origin_sidebar, int origin_tab_id) {
    for (auto it = unpins_.begin(); it != unpins_.end(); ++it) {
      const auto& op = it->second;
      if (op.profile_id == pid && op.pin_id == pin_id &&
          op.origin_sidebar == origin_sidebar && op.origin_tab_id == origin_tab_id) {
        return it;
      }
    }
    return unpins_.end();
  }
  bool HasRestoreTargetConflict(const std::string& profile_id, const PendingPinRestore& moved,
                                int to_tab_id) const {
    for (const auto& [oid, other] : restores_) {
      if (oid == moved.entry_id || other.profile_id != profile_id || other.tab_id != to_tab_id) continue;
      if ((other.handoff_ticket_id != 0 && other.handoff_ticket_id != moved.handoff_ticket_id) ||
          other.bind_gen >= moved.bind_gen) {
        return true;
      }
    }
    return false;
  }
  void PutDeferred(const RestoreTabKey& key, const std::string& sp, const std::string& fld,
                   const std::string& url, uint64_t bgen, uint64_t lgen) {
    const uint64_t id = ++next_entry_id_;
    restores_[id] = {id, key.profile_id, key.tab_id, sp, fld, url, {}, bgen, lgen,
                     PinRestorePhase::kDeferredUnpin, false, false, 0, 0};
  }
  ProfileEpochState ProfileState(const std::string& pid) const {
    auto it = profile_state_.find(pid);
    return it == profile_state_.end() ? ProfileEpochState{} : it->second;
  }
  uint64_t MaxBarrier(const std::string& pid, const std::string& pin_id, uint64_t incoming) const {
    uint64_t b = incoming;
    BumpEpoch(b, ProfileState(pid).min_read_epoch);
    if (!pin_id.empty()) {
      if (auto it = pin_barriers_.find({pid, pin_id}); it != pin_barriers_.end()) BumpEpoch(b, it->second);
    }
    return b;
  }

  bool FenceProfileEntries(const std::string& profile_id, const std::optional<std::string>& pin_filter,
                           uint64_t min_read_epoch) {
    bool wake = false;
    for (auto& [id, e] : restores_) {
      if (e.profile_id == profile_id && e.phase != PinRestorePhase::kDeferredUnpin &&
          (!pin_filter || e.pin_id == *pin_filter)) { BumpEpoch(e.min_read_epoch, min_read_epoch); wake = true; }
    }
    for (auto& [id, op] : unpins_) {
      if (op.profile_id == profile_id && (!pin_filter || op.pin_id == *pin_filter)) {
        BumpEpoch(op.min_read_epoch, min_read_epoch); wake = true;
      }
    }
    return wake;
  }

  void ApplyImmediate(const RestoreTabKey& key, const std::string& sp, const std::string& fld,
                      const std::string& url, const RestoreDecision& d) {
    if (auto it = FindRestoreIt(key.profile_id, key.tab_id); it != restores_.end()) restores_.erase(it);
    if (d.action == RestoreActionKind::kPostDeferredUnpin) {
      PutDeferred(key, sp, fld, url, d.expected_bind_gen, d.expected_loc_edit_gen);
    }
  }

  bool IsRestoreDeadInCtx(const PendingPinRestore& e, const ProfileReadContext& ctx) const {
    if (e.phase == PinRestorePhase::kDeferredUnpin || e.handoff_ticket_id != 0) return false;
    auto lit = ctx.live_tabs.find(e.tab_id);
    if (lit == ctx.live_tabs.end()) {
      return ctx.missing_tab_means_closed &&
             ctx.read_epoch >= MaxBarrier(e.profile_id, e.pin_id, e.min_read_epoch);
    }
    const LiveTabReadState& lv = lit->second;
    return !lv.exists || !lv.pinned || !lv.essential_empty || lv.bind_gen != e.bind_gen || lv.pin_id != e.pin_id;
  }

  struct UnpinGroupEval {
    UnpinEval eval = UnpinEval::kSkip;
    uint64_t group_eff = 0;
    std::vector<uint64_t> participants;
  };

  HolderCheck CheckNonOriginHolders(const std::string& profile_id, const std::string& pin_id,
                                    const std::vector<uint64_t>& participants,
                                    const ProfileReadContext& ctx) const {
    auto is_unpin_origin = [&](uintptr_t sb, int tid, uint64_t bgen) {
      for (uint64_t uid : participants) {
        const auto& u = unpins_.at(uid);
        if (tid == u.current_tab_id && (sb == 0 || u.current_sidebar == 0 || sb == u.current_sidebar) &&
            u.origin_bind_gen != 0 && bgen == u.origin_bind_gen) {
          return true;
        }
      }
      return false;
    };
    for (const auto& [tid, live] : ctx.live_tabs) {
      if (live.exists && live.pinned && live.essential_empty && live.pin_id == pin_id &&
          !is_unpin_origin(live.sidebar_id, tid, live.bind_gen)) return HolderCheck::kHasLiveHolder;
    }
    bool fenced = false;
    for (const auto& [id, e] : restores_) {
      if (e.profile_id != profile_id || e.pin_id != pin_id || e.phase == PinRestorePhase::kDeferredUnpin ||
          is_unpin_origin(0, e.tab_id, e.bind_gen) || IsRestoreDeadInCtx(e, ctx)) continue;
      if (e.handoff_ticket_id != 0 || ctx.read_epoch < MaxBarrier(e.profile_id, e.pin_id, e.min_read_epoch)) {
        fenced = true;
      } else {
        return HolderCheck::kHasLiveHolder;
      }
    }
    return fenced ? HolderCheck::kBlockedByFencedRestore : HolderCheck::kNone;
  }

  UnpinGroupEval EvaluateUnpinGroup(const std::string& profile_id, const std::string& pin_id,
                                    const ProfileReadContext& ctx) const {
    UnpinGroupEval g;
    for (const auto& [id, op] : unpins_) {
      if (op.profile_id == profile_id && op.pin_id == pin_id) g.participants.push_back(id);
    }
    if (g.participants.empty()) return g;
    for (uint64_t id : g.participants) {
      const auto& op = unpins_.at(id);
      const uint64_t eff = MaxBarrier(op.profile_id, op.pin_id, op.min_read_epoch);
      BumpEpoch(g.group_eff, eff);
      if (op.handoff_ticket_id != 0 || ctx.read_epoch < eff) return g;
    }
    auto pit = ctx.unpin_probes.find(pin_id);
    if (pit == ctx.unpin_probes.end()) return g;
    const UnpinDrainProbe& probe = pit->second;
    if (probe.pin_managed || probe.busy || probe.disk_state == UnpinDiskState::kUnknown) return g;
    const HolderCheck hchk = CheckNonOriginHolders(profile_id, pin_id, g.participants, ctx);
    if (hchk == HolderCheck::kBlockedByFencedRestore) return g;
    if (probe.other_window_holds_pin || hchk == HolderCheck::kHasLiveHolder) {
      g.eval = UnpinEval::kClearOnly;
    } else if (probe.disk_state == UnpinDiskState::kConfirmedAbsent) {
      g.eval = UnpinEval::kDropAbsent;
    } else if (probe.can_begin_remove) {
      g.eval = UnpinEval::kStartRemove;
    }
    return g;
  }

  std::optional<PeekedDecision> EvaluateRestoreEntry(const PendingPinRestore& entry,
                                                     const ProfileReadContext& ctx) const {
    const uint64_t eff = MaxBarrier(entry.profile_id, entry.pin_id, entry.min_read_epoch);
    if (entry.phase == PinRestorePhase::kDeferredUnpin || entry.handoff_ticket_id != 0 || ctx.read_epoch < eff) {
      return std::nullopt;
    }
    auto lit = ctx.live_tabs.find(entry.tab_id);
    if (lit == ctx.live_tabs.end()) return std::nullopt;
    const LiveTabReadState& lv = lit->second;
    if (!lv.exists || !lv.pinned || !lv.essential_empty || lv.bind_gen != entry.bind_gen ||
        lv.pin_id != entry.pin_id ||
        !IsExplicitUndoReady(true, true, false, lv.verify_pending, lv.remove_in_flight, lv.pin_managed)) {
      return std::nullopt;
    }
    const bool orig_deleted = IsRestoreSpaceDeleted(ctx.deleted_spaces, entry.profile_id, entry.orig_space_id);
    const bool orig_valid = entry.orig_space_id.empty() ? !ctx.has_named_spaces
                                                        : ctx.valid_space_ids.contains(entry.orig_space_id);
    RestoreDecision d =
        (entry.phase == PinRestorePhase::kPendingExplicitUndo)
            ? EvaluateExplicitUndoReady(
                  entry.tab_id,
                  {entry.orig_space_id, entry.orig_folder_id, entry.orig_pinned_url, entry.pin_id,
                   entry.bind_gen, entry.loc_edit_gen, lv.loc_edit_gen, lv.cleared_bind_gen,
                   ctx.read_epoch, eff, true, true, false,
                   lv.verify_pending, lv.remove_in_flight, lv.pin_managed,
                   lv.pending_removed, lv.pin_removed, lv.retired, entry.user_moved_unsynced,
                   lv.has_live_pin, lv.has_revive_state, lv.self_remove_receipt_matches,
                   lv.disk_tombstoned, lv.legacy_tombstoned, lv.external_tombstone,
                   lv.pin_synced, orig_valid, orig_deleted, lv.orig_folder_valid})
            : EvaluatePassiveImportWithBaseline(
                  entry.tab_id,
                  {entry.orig_space_id, entry.orig_folder_id, entry.orig_pinned_url, entry.pin_id,
                   entry.bind_gen, lv.loc_edit_gen, lv.cleared_bind_gen, ctx.read_epoch,
                   eff, true, false, lv.has_user_pin_intent,
                   lv.has_live_pin, lv.disk_tombstoned, lv.legacy_tombstoned, orig_valid, orig_deleted},
                  entry.loc_edit_gen);
    return PeekedDecision{{PeekDecisionKind::kRestoreAction, d.action, entry.phase, entry.entry_id,
                           entry.profile_id, entry.tab_id, entry.pin_id, lv.sidebar_id, entry.bind_gen,
                           lv.loc_edit_gen, eff, {}},
                          std::move(d)};
  }

  static RestoreDecision EvaluatePassiveImportWithBaseline(int tab_id, const PassiveImportInput& in,
                                                           uint64_t baseline_loc_edit_gen) {
    const bool user_intent = in.has_user_pin_intent || (in.loc_edit_gen != baseline_loc_edit_gen);
    const PinImportAction pact = DecideImportedPin(
        in.has_live_pin, !in.pin_id.empty(), !in.orig_pinned_url.empty(),
        !in.pin_id.empty() && in.disk_tombstoned, in.pin_id.empty() && in.legacy_tombstoned,
        in.orig_space_deleted, !in.orig_space_id.empty() && !in.orig_space_valid,
        /*is_user_undo_restore=*/false, user_intent);
    if (pact == PinImportAction::kUnpinAndClear) {
      return DeferredDecision(tab_id, in.pin_id, in.orig_pinned_url, in.bind_gen, in.cleared_bind_gen, in.loc_edit_gen);
    }
    return {tab_id, RestoreActionKind::kKeepLive, in.pin_id, in.orig_pinned_url, {}, {},
            in.bind_gen, in.bind_gen, in.loc_edit_gen};
  }

  static RestoreDecision EvaluateExplicitUndoReady(int tab_id, const ExplicitUndoInput& in) {
    auto act = [&](RestoreActionKind a, std::string sp = {}, std::string fld = {}) -> RestoreDecision {
      return {tab_id, a, in.pin_id, in.orig_pinned_url, std::move(sp), std::move(fld),
              in.bind_gen, in.bind_gen, in.live_loc_edit_gen};
    };
    auto defer_unpin = [&]() {
      return DeferredDecision(tab_id, in.pin_id, in.orig_pinned_url,
                              in.bind_gen, in.cleared_bind_gen, in.live_loc_edit_gen);
    };
    const bool edited = in.live_loc_edit_gen != in.init_loc_edit_gen;
    const bool broken = in.orig_space_deleted || (!in.orig_space_id.empty() && !in.orig_space_valid);
    if (in.has_live_pin) {
      return ((edited || in.user_moved_unsynced) && !in.live_pin_synced)
                 ? act(RestoreActionKind::kSeedUserMoveBaseline, in.orig_space_valid ? in.orig_space_id : std::string())
                 : act(RestoreActionKind::kKeepLive);
    }
    if (ClassifyExplicitUndoTombstone(in) == UndoTombstoneClass::kExternalOrRemoved) return defer_unpin();
    if (edited) return act(RestoreActionKind::kKeepLive);
    if (broken) return defer_unpin();
    const std::string fld = in.orig_folder_valid ? in.orig_folder_id : std::string();
    if (!in.pin_id.empty() && in.has_revive_state && in.orig_space_valid) {
      return act(RestoreActionKind::kReviveSnapshot, in.orig_space_id, fld);
    }
    const ExplicitUndoIntentInput gate{
        true, !in.pin_id.empty() || !in.orig_pinned_url.empty(), in.orig_space_valid,
        in.pin_managed || in.remove_in_flight, in.profile_pins_ready, in.has_revive_state,
        in.pending_removed, in.verify_pending, in.has_live_pin, in.pin_removed,
        in.retired || in.external_tombstone};
    return ShouldPromoteExplicitUndoIntent(gate)
               ? act(RestoreActionKind::kMintWithUserIntent, in.orig_space_id, fld)
               : act(RestoreActionKind::kKeepLive);
  }

  uint64_t next_entry_id_ = 0, next_ticket_id_ = 0;
  std::map<uint64_t, PendingPinRestore> restores_;
  std::map<uint64_t, PendingUnpinOp> unpins_;
  std::map<std::string, ProfileEpochState> profile_state_;
  std::map<RestorePinKey, uint64_t> pin_barriers_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PIN_RESTORE_SM_H_
