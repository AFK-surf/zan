// Copyright 2026 The Zan Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Direct C++20 unit and interleaving tests driving both production headers:
// `zan_pin_adapter_policy.h` and `zan_pin_reconciler.h`.

#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_pin_adapter_policy.h"
#include "chrome/browser/ui/zan/zan_pin_reconciler.h"
#include "chrome/browser/ui/zan/zan_pin_restore_sm.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"

#define CHECK(expr)                                                          \
  do {                                                                       \
    if (!(expr)) {                                                           \
      std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #expr   \
                << "\n";                                                     \
      std::abort();                                                          \
    }                                                                        \
  } while (0)

namespace {

using zan::AccumulatePinTombstoneRow;
using zan::BgReadCoalescer;
using zan::EvaluateReadbackTombstone;
using zan::kPinTombstoneMaxSafeInt;
using zan::PinHolderState;
using zan::PinInflightOp;
using zan::PinInsertTombstonePolicy;
using zan::PinLocation;
using zan::PinLocationPatchContract;
using zan::PinOpOutcome;
using zan::PinReconcileAction;
using zan::PinReconcileActionKind;
using zan::PinReconciler;
using zan::PinRemoveUndoTracker;
using zan::PinTombstoneAccum;
using zan::PinTombstoneStamp;
using zan::ReadbackTombstoneEval;
using zan::ResolvePinInsertTombstonePolicy;
using zan::ResolveUndoSpaceLocation;
using zan::ShouldAgreeWithPinInSync;
using zan::ShouldApplyOpCallbackSideEffects;
using zan::ShouldLatchFailedCreate;
using zan::ShouldRetireAfterRemoveActions;
using zan::ShouldSendForgetOnTabDelete;

void TestProductionPolicyFunctions() {
  // Location patch contract: array payload under "patch", requireLiveSpace.
  constexpr auto spec = PinLocationPatchContract();
  static_assert(spec.op_key == "patch");
  static_assert(spec.array_payload);
  static_assert(spec.require_live_space);

  // Insert tombstone policy: always skipTombstoned=true; ifTombstone only on
  // valid receipt.
  const PinInsertTombstonePolicy no_rcpt =
      ResolvePinInsertTombstonePolicy(std::nullopt);
  CHECK(no_rcpt.skip_tombstoned && no_rcpt.require_live_space &&
        !no_rcpt.if_tombstone.has_value());

  const PinInsertTombstonePolicy bad_rcpt =
      ResolvePinInsertTombstonePolicy(PinTombstoneStamp{0.0, 1.0});
  CHECK(bad_rcpt.skip_tombstoned && !bad_rcpt.if_tombstone.has_value());

  const PinTombstoneStamp valid_stamp{1000.0, 1001.0};
  const PinInsertTombstonePolicy ok_rcpt =
      ResolvePinInsertTombstonePolicy(valid_stamp);
  CHECK(ok_rcpt.skip_tombstoned && ok_rcpt.if_tombstone.has_value() &&
        *ok_rcpt.if_tombstone == valid_stamp);

  // Drive production AccumulatePinTombstoneRow + EvaluateReadbackTombstone on
  // all 4 real row sequences matching zan_shared_store.cc:
  // (1) Single valid matching tombstone -> defers revive.
  {
    PinTombstoneAccum acc;
    AccumulatePinTombstoneRow(acc, true, 1000.0, true, true, 1001.0);
    CHECK(acc.total_count == 1 && acc.has_positive_del &&
          acc.unique_valid == valid_stamp);
    const ReadbackTombstoneEval ev = EvaluateReadbackTombstone(
        true, false, acc.has_positive_del, acc.unique_valid, valid_stamp);
    CHECK(!ev.disk_tombstoned && !ev.clear_stale_receipt);
  }
  // (2) Isolated malformed row (deleted_at_ms == 0 or missing) -> NOT
  // has_positive_del, does NOT misclassify as foreign tombstone, clears stale
  // receipt if present.
  {
    PinTombstoneAccum acc;
    AccumulatePinTombstoneRow(acc, true, 0.0, false, false, 0.0);
    CHECK(acc.total_count == 1 && !acc.has_positive_del &&
          !acc.unique_valid.has_value());
    const ReadbackTombstoneEval ev = EvaluateReadbackTombstone(
        true, false, acc.has_positive_del, acc.unique_valid, valid_stamp);
    CHECK(!ev.disk_tombstoned && ev.clear_stale_receipt);
  }
  // (3) One valid + one malformed row for the same id -> total_count == 2,
  // has_positive_del == true, unique_valid == nullopt -> fails closed.
  {
    PinTombstoneAccum acc;
    AccumulatePinTombstoneRow(acc, true, 1000.0, true, true, 1001.0);
    AccumulatePinTombstoneRow(acc, true, 0.0, false, false, 0.0);
    CHECK(acc.total_count == 2 && acc.has_positive_del &&
          !acc.unique_valid.has_value());
    const ReadbackTombstoneEval ev = EvaluateReadbackTombstone(
        true, false, acc.has_positive_del, acc.unique_valid, valid_stamp);
    CHECK(ev.disk_tombstoned && ev.clear_stale_receipt);
  }
  // (4) Saturated tombstone (>= 2^53 - 1) -> unique_valid == nullopt -> fails
  // closed even when receipt equals saturated stamp.
  {
    const double max_safe = static_cast<double>(kPinTombstoneMaxSafeInt);
    const PinTombstoneStamp sat_stamp{max_safe, 0.0};
    CHECK(sat_stamp.IsValid() && sat_stamp.IsSaturated());
    PinTombstoneAccum acc;
    AccumulatePinTombstoneRow(acc, true, max_safe, true, true, 0.0);
    CHECK(acc.total_count == 1 && acc.has_positive_del &&
          !acc.unique_valid.has_value());
    const ReadbackTombstoneEval ev = EvaluateReadbackTombstone(
        true, false, acc.has_positive_del, acc.unique_valid, sat_stamp);
    CHECK(ev.disk_tombstoned && ev.clear_stale_receipt);
  }
  // Mismatch, foreign tombstone, and vanished tombstone (clears stale receipt
  // without marking disk_tombstoned).
  const ReadbackTombstoneEval mismatch_eval = EvaluateReadbackTombstone(
      true, false, true, PinTombstoneStamp{1000.0, 2000.0}, valid_stamp);
  CHECK(mismatch_eval.disk_tombstoned && mismatch_eval.clear_stale_receipt);

  const ReadbackTombstoneEval foreign_eval = EvaluateReadbackTombstone(
      true, false, true, PinTombstoneStamp{5000.0, 5000.0}, std::nullopt);
  CHECK(foreign_eval.disk_tombstoned && !foreign_eval.clear_stale_receipt);

  const ReadbackTombstoneEval vanished_eval =
      EvaluateReadbackTombstone(true, false, false, std::nullopt, valid_stamp);
  CHECK(!vanished_eval.disk_tombstoned && vanished_eval.clear_stale_receipt);
  const ReadbackTombstoneEval vanished_no_rcpt =
      EvaluateReadbackTombstone(true, false, false, std::nullopt, std::nullopt);
  CHECK(!vanished_no_rcpt.disk_tombstoned &&
        !vanished_no_rcpt.clear_stale_receipt);

  // ShouldLatchFailedCreate & sync/delete guards.
  CHECK(ShouldLatchFailedCreate(/*writable=*/true, PinOpOutcome::kFailed));
  CHECK(!ShouldLatchFailedCreate(/*writable=*/false, PinOpOutcome::kFailed));
  CHECK(!ShouldLatchFailedCreate(/*writable=*/true, PinOpOutcome::kInserted));
  CHECK(!ShouldLatchFailedCreate(/*writable=*/true,
                                 PinOpOutcome::kRejectedTombstone));
  CHECK(ShouldAgreeWithPinInSync(/*loc_changed=*/false, /*pin_managed=*/false));
  CHECK(!ShouldAgreeWithPinInSync(/*loc_changed=*/true, /*pin_managed=*/false));
  CHECK(!ShouldAgreeWithPinInSync(/*loc_changed=*/false, /*pin_managed=*/true));
  CHECK(ShouldSendForgetOnTabDelete(/*pin_removed=*/false));
  CHECK(!ShouldSendForgetOnTabDelete(/*pin_removed=*/true));

  // ResolveUndoSpaceLocation: kResolved legal empty "" space overrides snapshot
  // space; kPending falls back to snapshot location.
  const PinLocation fallback{"sp-old", "f-old"};
  const PinLocation empty_resolved =
      ResolveUndoSpaceLocation(/*space_resolved=*/true, "", "f-new", fallback);
  CHECK(empty_resolved.space_id.empty() && empty_resolved.folder_id == "f-new");
  const PinLocation pending_loc =
      ResolveUndoSpaceLocation(/*space_resolved=*/false, "", "f-new", fallback);
  CHECK(pending_loc == fallback);
}

void TestBgReadCoalescer() {
  BgReadCoalescer c;
  // First read starts immediately (not coalesced).
  CHECK(!c.CoalesceIfInflight("P", 10));
  c.MarkInflight("P", 10);
  // Coalesce higher epoch while in flight -> Complete returns 11.
  CHECK(c.CoalesceIfInflight("P", 11));
  CHECK(c.CoalesceIfInflight("P", 10));  // lower epoch must not regress 11
  CHECK(c.Complete("P") == 11);
  // Follow-up read starts for epoch 11 and completes with no further rerun.
  CHECK(!c.CoalesceIfInflight("P", 11));
  c.MarkInflight("P", 11);
  CHECK(c.Complete("P") == 0);

  // ClearRequired drops pending rerun without dropping active inflight entry.
  CHECK(!c.CoalesceIfInflight("P", 20));
  c.MarkInflight("P", 20);
  CHECK(c.CoalesceIfInflight("P", 21));
  c.ClearRequired("P");
  CHECK(c.CoalesceIfInflight("P", 20));  // still in flight
  CHECK(c.Complete("P") == 0);           // 20 <= 20 -> no rerun
}

void TestReconcilerAndUndoTrackerInterleavings() {
  PinReconciler r;
  PinRemoveUndoTracker undo;
  uint64_t gen = 0;
  auto next_gen = [&]() { return ++gen; };

  // 1. D1(save_undo=true) -> kRemoved (T1) -> external restore observed on
  // readback -> automatic retry kRemove with new op_gen -> inherits save_undo
  // -> records T2 -> U2 uses T2.
  {
    const uint64_t rm1 = next_gen();
    CHECK(r.BeginExternalOp("P", "p_retry", PinInflightOp::kRemove, rm1, 0,
                            "https://r.test/", true, std::nullopt, "sp1"));
    undo.SetDeferred("P", "p_retry", true);
    undo.OnDispatchRemove("P", "p_retry", rm1);
    CHECK(undo.HasPending("P", "p_retry"));
    CHECK(ShouldApplyOpCallbackSideEffects(r, "P", "p_retry",
                                           PinInflightOp::kRemove, rm1));
    CHECK(undo.ConsumeOnRemoveAccepted("P", "p_retry", rm1));
    std::optional<PinTombstoneStamp> receipt = PinTombstoneStamp{100.0, 0.0};

    auto after_rm1 = r.OnOpFinished("P", "p_retry", PinInflightOp::kRemove, rm1,
                                    PinOpOutcome::kRemoved, std::nullopt, true,
                                    next_gen(), 2, 1);
    CHECK(after_rm1.size() == 1 &&
          after_rm1[0].kind == PinReconcileActionKind::kRequestReadback);
    CHECK(ShouldRetireAfterRemoveActions(after_rm1));

    // External restore observed -> reconciler auto-retries kRemove.
    auto retry_rm = r.OnReadbackCompleted("P", "p_retry", true, 2, true,
                                          PinLocation{"sp1", ""}, true,
                                          next_gen(), 3, false, 2);
    CHECK(retry_rm.size() == 1 &&
          retry_rm[0].kind == PinReconcileActionKind::kRemove);
    const uint64_t rm2 = retry_rm[0].op_gen;
    CHECK(rm2 != rm1);
    undo.OnDispatchRemove("P", "p_retry", rm2);
    // Stale rm1 callback intercepted by IsInflight must NOT consume rm2!
    CHECK(!ShouldApplyOpCallbackSideEffects(r, "P", "p_retry",
                                            PinInflightOp::kRemove, rm1));
    CHECK(ShouldApplyOpCallbackSideEffects(r, "P", "p_retry",
                                           PinInflightOp::kRemove, rm2));
    CHECK(undo.ConsumeOnRemoveAccepted("P", "p_retry", rm2));
    receipt = PinTombstoneStamp{200.0, 0.0};  // T2 overwrites T1

    auto after_rm2 = r.OnOpFinished("P", "p_retry", PinInflightOp::kRemove, rm2,
                                    PinOpOutcome::kRemoved, std::nullopt, true,
                                    next_gen(), 4, 2);
    CHECK(after_rm2.size() == 1 &&
          after_rm2[0].kind == PinReconcileActionKind::kRequestReadback);
    auto settled = r.OnReadbackCompleted("P", "p_retry", true, 4, false,
                                         std::nullopt, true, next_gen(), 5,
                                         false, 4);
    CHECK(settled.size() == 1 &&
          settled[0].kind == PinReconcileActionKind::kFlushWaiters);
    undo.ClearDeferred("P", "p_retry");
    CHECK(!undo.HasPending("P", "p_retry"));
    CHECK(r.Empty());

    // U2 reads the latest T2 receipt for ifTombstone CAS.
    const PinInsertTombstonePolicy u2_pol =
        ResolvePinInsertTombstonePolicy(receipt);
    const PinTombstoneStamp expected_t2{200.0, 0.0};
    CHECK(u2_pol.if_tombstone == expected_t2);
  }

  // 2. D1 -> U1 -> D2(save_undo=true) while U1 is in flight -> U1 emits
  // kRemove(rm2) -> OnUpsertSettled preserves deferred -> rm2 records T2 -> U2
  // uses T2; then U2 completes with no kRemove -> OnUpsertSettled clears
  // deferred so a subsequent non-undo remove does not inherit save_undo.
  {
    const uint64_t rm1 = next_gen();
    CHECK(r.BeginExternalOp("P", "p1", PinInflightOp::kRemove, rm1, 0,
                            "https://a.test/", true, std::nullopt, "sp1"));
    undo.SetDeferred("P", "p1", true);
    undo.OnDispatchRemove("P", "p1", rm1);
    r.RegisterHolder(
        "P", "p1", PinHolderState{1, 10, 100, "https://a.test/", {"sp1", ""}, 0});
    CHECK(undo.ConsumeOnRemoveAccepted("P", "p1", rm1));
    auto after_rm1 = r.OnOpFinished("P", "p1", PinInflightOp::kRemove, rm1,
                                    PinOpOutcome::kRemoved, std::nullopt, true,
                                    next_gen(), 12, 11);
    CHECK(after_rm1.size() == 1 &&
          after_rm1[0].kind == PinReconcileActionKind::kUpsert);
    CHECK(!ShouldRetireAfterRemoveActions(after_rm1));

    // D2 arrives while U1 is in flight.
    const uint64_t u1_gen = after_rm1[0].op_gen;
    auto d2_acts = r.RemoveHolder("P", "p1", 1, 10, 100, true, true, next_gen(),
                                  13, 11);
    CHECK(d2_acts.empty());
    undo.SetDeferred("P", "p1", true);
    auto after_u1 = r.OnOpFinished("P", "p1", PinInflightOp::kUpsert, u1_gen,
                                   PinOpOutcome::kInserted,
                                   PinLocation{"sp1", ""}, true, next_gen(), 14,
                                   11);
    CHECK(after_u1.size() == 1 &&
          after_u1[0].kind == PinReconcileActionKind::kRemove);
    undo.OnUpsertSettled("P", "p1", PinOpOutcome::kInserted, after_u1);
    const uint64_t rm2 = after_u1[0].op_gen;
    undo.OnDispatchRemove("P", "p1", rm2);
    CHECK(undo.ConsumeOnRemoveAccepted("P", "p1", rm2));

    // U2 arrives and completes with no follow-up kRemove -> clears deferred.
    r.RegisterHolder(
        "P", "p1", PinHolderState{1, 10, 101, "https://a.test/", {"sp1", ""}, 1});
    auto after_rm2 = r.OnOpFinished("P", "p1", PinInflightOp::kRemove, rm2,
                                    PinOpOutcome::kRemoved, std::nullopt, true,
                                    next_gen(), 15, 11);
    CHECK(after_rm2.size() == 1 &&
          after_rm2[0].kind == PinReconcileActionKind::kUpsert);
    const uint64_t u2_gen = after_rm2[0].op_gen;
    auto after_u2 = r.OnOpFinished("P", "p1", PinInflightOp::kUpsert, u2_gen,
                                   PinOpOutcome::kInserted,
                                   PinLocation{"sp1", ""}, true, next_gen(), 16,
                                   11);
    CHECK(after_u2.size() == 1 &&
          after_u2[0].kind == PinReconcileActionKind::kRequestReadback);
    undo.OnUpsertSettled("P", "p1", PinOpOutcome::kInserted, after_u2);
    CHECK(!undo.HasPending("P", "p1"));
    auto u2_settled = r.OnReadbackCompleted("P", "p1", true, 16, true,
                                            PinLocation{"sp1", ""}, true,
                                            next_gen(), 17, false, 16);
    CHECK(u2_settled.size() == 1 &&
          u2_settled[0].kind == PinReconcileActionKind::kFlushWaiters);

    // Subsequent non-undo remove must NOT inherit save_undo.
    const uint64_t rm3 = next_gen();
    undo.SetDeferred("P", "p1", false);
    undo.OnDispatchRemove("P", "p1", rm3);
    CHECK(!undo.ConsumeOnRemoveAccepted("P", "p1", rm3));
    CHECK(r.Empty());
  }

  // 3. OnRemoveAborted & ClearProfile isolation.
  {
    undo.SetDeferred("P", "p_ab", true);
    undo.OnDispatchRemove("P", "p_ab", 500);
    undo.OnRemoveAborted("P", "p_ab", 500);
    CHECK(!undo.ConsumeOnRemoveAccepted("P", "p_ab", 500));
    undo.SetDeferred("Q", "p_ab", true);
    undo.OnDispatchRemove("Q", "p_ab", 501);
    undo.ClearProfile("P");
    CHECK(!undo.HasPending("P", "p_ab"));
    CHECK(undo.HasPending("Q", "p_ab"));
    CHECK(undo.ConsumeOnRemoveAccepted("Q", "p_ab", 501));
    undo.ClearProfile("Q");
  }

  // 4. Writable create failure latches; !writable kUpsert / kRemove failures
  // emit kMarkVerify without latching failed-create.
  {
    r.RegisterHolder(
        "P", "p2", PinHolderState{1, 20, 200, "https://b.test/", {"sp1", ""}, 0});
    const uint64_t c1 = next_gen();
    CHECK(r.BeginExternalOp("P", "p2", PinInflightOp::kCreate, c1, 0,
                            "https://b.test/", false, PinLocation{"sp1", ""}));
    CHECK(ShouldLatchFailedCreate(true, PinOpOutcome::kFailed));
    auto fail_w = r.OnOpFinished("P", "p2", PinInflightOp::kCreate, c1,
                                 PinOpOutcome::kFailed, std::nullopt, true,
                                 next_gen(), 20, 15);
    CHECK(fail_w.size() == 1 &&
          fail_w[0].kind == PinReconcileActionKind::kMarkVerify &&
          fail_w[0].affected_holders.size() == 1 &&
          fail_w[0].affected_holders[0].move_seq == 0);

    r.RegisterHolder("P", "p2b",
                     PinHolderState{1, 21, 201, "https://b2.test/", {"sp1", ""},
                                    0});
    const uint64_t u_nw = next_gen();
    CHECK(r.BeginExternalOp("P", "p2b", PinInflightOp::kUpsert, u_nw, 0,
                            "https://b2.test/", false, PinLocation{"sp1", ""}));
    auto fail_u_nw = r.OnOpFinished("P", "p2b", PinInflightOp::kUpsert, u_nw,
                                    PinOpOutcome::kFailed, std::nullopt, false,
                                    0, 21, 15);
    CHECK(fail_u_nw.size() == 1 &&
          fail_u_nw[0].kind == PinReconcileActionKind::kMarkVerify);
    CHECK(!ShouldLatchFailedCreate(false, PinOpOutcome::kFailed));

    const uint64_t rm_nw = next_gen();
    CHECK(r.BeginExternalOp("P", "p2c", PinInflightOp::kRemove, rm_nw, 0,
                            "https://b3.test/", true, std::nullopt, "sp1"));
    auto fail_rm_nw = r.OnOpFinished("P", "p2c", PinInflightOp::kRemove, rm_nw,
                                     PinOpOutcome::kFailed, std::nullopt, false,
                                     0, 22, 15);
    CHECK(fail_rm_nw.size() == 1 &&
          fail_rm_nw[0].kind == PinReconcileActionKind::kMarkVerify);
    CHECK(!ShouldLatchFailedCreate(false, PinOpOutcome::kFailed));
    CHECK(r.Empty());
  }

  // 5. Stale callback after ClearProfile is rejected.
  {
    r.RegisterHolder(
        "P", "p3", PinHolderState{1, 30, 300, "https://c.test/", {"sp1", ""}, 1});
    const uint64_t c2 = next_gen();
    CHECK(r.BeginExternalOp("P", "p3", PinInflightOp::kCreate, c2, 1,
                            "https://c.test/", false, PinLocation{"sp1", ""}));
    r.ClearProfile("P", 22);
    CHECK(!ShouldApplyOpCallbackSideEffects(r, "P", "p3",
                                            PinInflightOp::kCreate, c2));
  }
}

void TestMatchesUndoReceiptStamp() {
  const PinTombstoneStamp t1{100.0, 10.0};
  const PinTombstoneStamp t2{200.0, 20.0};
  CHECK(zan::MatchesUndoReceiptStamp(t1, t1));
  // Cleared receipt returns false.
  CHECK(!zan::MatchesUndoReceiptStamp(std::nullopt, t1));
  // Replaced by newer tombstone T2 returns false.
  CHECK(!zan::MatchesUndoReceiptStamp(t2, t1));
  // Evicted by the 32-entry bounded receipt ring returns false.
  std::map<std::string, PinTombstoneStamp> receipts;
  std::deque<std::string> order;
  receipts["k0"] = t1;
  (void)zan::RecordBoundedPinSnapshot(order, "k0");
  for (int i = 1; i <= 32; ++i) {
    const std::string key = "k" + std::to_string(i);
    receipts[key] = PinTombstoneStamp{100.0 + i, 0.0};
    for (const std::string& evicted :
         zan::RecordBoundedPinSnapshot(order, key)) {
      receipts.erase(evicted);
    }
  }
  const auto it = receipts.find("k0");
  const std::optional<PinTombstoneStamp> after_evict =
      it != receipts.end() ? std::optional<PinTombstoneStamp>(it->second)
                           : std::nullopt;
  CHECK(!zan::MatchesUndoReceiptStamp(after_evict, t1));
}

void TestResolveOrMintReplacementInBucket() {
  struct TestEntry {
    TestEntry(std::string id, std::string u, std::string sp, std::string fld)
        : new_id(std::move(id)),
          url(std::move(u)),
          persist_space(std::move(sp)),
          folder_id(std::move(fld)) {}
    std::string new_id;
    std::string url;
    std::string persist_space;
    std::string folder_id;
    uint64_t confirmed_ver = 0;
  };
  auto make_minter = []() {
    int seq = 0;
    return [seq]() mutable { return "R" + std::to_string(++seq); };
  };

  // 1. Interleaved A(F) / B(G) / C(F) and A(F) / C(F) / B(G) produce 2 IDs.
  for (const auto& seq_folders : {
           std::vector<std::string>{"F", "G", "F"},
           std::vector<std::string>{"F", "F", "G"},
       }) {
    std::vector<TestEntry> bucket;
    auto mint = make_minter();
    std::vector<std::string> ids;
    for (const std::string& fld : seq_folders) {
      ids.push_back(zan::ResolveOrMintReplacementInBucket(
          bucket, "https://x.test/", "sp1", fld,
          [](const std::string&) { return true; },
          [](const std::string&) { return false; }, mint));
    }
    std::set<std::string> uniq(ids.begin(), ids.end());
    CHECK(uniq.size() == 2);
    if (seq_folders[1] == "G") {
      CHECK(ids[0] == ids[2] && ids[0] != ids[1]);
    } else {
      CHECK(ids[0] == ids[1] && ids[0] != ids[2]);
    }
  }

  // 2. Non-empty initial slot X->R(G) encountering F/G and G/F reuses R(G) and
  // mints only S for F.
  for (const auto& order : {
           std::vector<std::string>{"F", "G"},
           std::vector<std::string>{"G", "F"},
       }) {
    std::vector<TestEntry> bucket;
    bucket.emplace_back("R_G", "https://x.test/", "sp1", "G");
    auto mint = make_minter();
    std::map<std::string, std::string> out;
    for (const std::string& fld : order) {
      out[fld] = zan::ResolveOrMintReplacementInBucket(
          bucket, "https://x.test/", "sp1", fld,
          [](const std::string&) { return true; },
          [](const std::string&) { return false; }, mint);
    }
    CHECK(out["G"] == "R_G");
    CHECK(out["F"] == "R1");
  }

  // 3. Cross-batch X->R(G) -> batch 2 F -> batch 3 G still reuses R(G).
  {
    std::vector<TestEntry> bucket;
    auto mint = make_minter();
    const std::string rg = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "G",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    const std::string sf = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    const std::string rg2 = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "G",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    CHECK(rg2 == rg && sf != rg);
  }

  // 4. Local occupation conflict returns private ID U without overwriting
  // shared slot R; another unoccupied F window still gets R.
  {
    std::vector<TestEntry> bucket;
    auto mint = make_minter();
    const std::string r_shared = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    const std::string u_priv = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F",
        [](const std::string&) { return true; },
        [&](const std::string& c) { return c == r_shared; }, mint);
    const std::string r_other = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    CHECK(u_priv != r_shared);
    CHECK(r_other == r_shared);
  }

  // 5. Dead entry (!is_live_or_busy) is replaced with R2 (confirmed_ver=0) and
  // moved to MRU back.
  {
    std::vector<TestEntry> bucket;
    bucket.emplace_back("R_OLD", "https://x.test/", "sp1", "F");
    bucket.back().confirmed_ver = 99;
    bucket.emplace_back("R_G", "https://x.test/", "sp1", "G");
    auto mint = make_minter();
    const std::string r2 = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F",
        [](const std::string& c) { return c != "R_OLD"; },
        [](const std::string&) { return false; }, mint);
    CHECK(r2 == "R1");
    CHECK(bucket.size() == 2);
    CHECK(bucket.back().new_id == r2 && bucket.back().confirmed_ver == 0);
  }

  // 6. Per-key LRU cap of 16 evicts least-recently-used while preserving a
  // previously touched older entry.
  {
    std::vector<TestEntry> bucket;
    auto mint = make_minter();
    std::vector<std::string> minted;
    for (int i = 0; i < 16; ++i) {
      minted.push_back(zan::ResolveOrMintReplacementInBucket(
          bucket, "https://x.test/", "sp1", "F" + std::to_string(i),
          [](const std::string&) { return true; },
          [](const std::string&) { return false; }, mint));
    }
    CHECK(bucket.size() == 16);
    // Touch F0 so F1 becomes the LRU entry.
    const std::string f0_again = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F0",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    CHECK(f0_again == minted[0]);
    // Insert 17th entry F16 -> evicts F1, keeps F0.
    (void)zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F16",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    CHECK(bucket.size() == 16);
    CHECK(zan::ResolveOrMintReplacementInBucket(
              bucket, "https://x.test/", "sp1", "F0",
              [](const std::string&) { return true; },
              [](const std::string&) { return false; }, mint) == minted[0]);
    const std::string f1_new = zan::ResolveOrMintReplacementInBucket(
        bucket, "https://x.test/", "sp1", "F1",
        [](const std::string&) { return true; },
        [](const std::string&) { return false; }, mint);
    CHECK(f1_new != minted[1]);
  }
}

void TestUnpinBeforeTombstoneRotateAndQueuedSyncPins() {
  struct SimTab {
    uintptr_t sidebar_id = 1;
    int tab_id = 0;
    uint64_t bind_gen = 0;
    uint64_t user_pin_intent_gen = 0;
    std::string pin_id;
    std::string folder_id;
    std::string pinned_url;
    bool is_pinned = true;
    bool is_asleep = false;
    bool closed = false;
    bool unpin_and_save_called = false;
  };
  struct TestEntry {
    TestEntry(std::string id, std::string u, std::string sp, std::string fld)
        : new_id(std::move(id)),
          url(std::move(u)),
          persist_space(std::move(sp)),
          folder_id(std::move(fld)) {}
    std::string new_id;
    std::string url;
    std::string persist_space;
    std::string folder_id;
    uint64_t confirmed_ver = 0;
  };

  // Three holders bound to "old-pin":
  // - tab 10: explicit intent, asleep, unpinned right before tombstone arrives
  // - tab 11: non-explicit, asleep, unpinned right before tombstone arrives
  // - tab 12: explicit intent, stays pinned and rotates to replacement R1
  std::vector<SimTab> tabs = {
      {1, 10, 100, 100, "old-pin", "F1", "https://pin.test/", true, true},
      {1, 11, 101, 0, "old-pin", "F2", "https://pin.test/", true, true},
      {1, 12, 102, 102, "old-pin", "F1", "https://pin.test/", true, false},
  };
  PinReconciler rec;
  for (const SimTab& t : tabs) {
    rec.RegisterHolder(
        "P", "old-pin",
        PinHolderState{t.sidebar_id, t.tab_id, t.bind_gen, t.pinned_url,
                       {"sp1", t.folder_id}, 1});
  }

  // Step 1: User unpins tabs 10 & 11 (OnTabPinnedStateChanged clears
  // pinned_url, leaving pin_id until async SyncPins runs).
  tabs[0].is_pinned = false;
  tabs[0].pinned_url.clear();
  tabs[1].is_pinned = false;
  tabs[1].pinned_url.clear();

  // Step 2: Tombstone readback arrives before queued SyncPins.
  auto acts = rec.OnReadbackCompleted("P", "old-pin", /*read_ok=*/true, 5,
                                      /*disk_present=*/false, std::nullopt,
                                      /*writable=*/true, /*next_gen=*/1,
                                      /*readback_epoch=*/6,
                                      /*disk_tombstoned=*/true);
  CHECK(acts.size() == 1 &&
        acts[0].kind == PinReconcileActionKind::kRotatePinId);
  CHECK(acts[0].affected_holders.size() == 3);

  // Step 3: HandleRotatePinId unified !IsTabPinned guard runs before
  // explicit/non-explicit split.
  std::vector<TestEntry> bucket;
  int next_r = 0;
  auto mint = [&]() { return "R" + std::to_string(++next_r); };
  for (const PinHolderState& h : acts[0].affected_holders) {
    SimTab* t = nullptr;
    for (SimTab& cand : tabs) {
      if (cand.tab_id == h.tab_id) {
        t = &cand;
        break;
      }
    }
    CHECK(t != nullptr && t->bind_gen == h.bind_gen &&
          t->pin_id == "old-pin");
    const zan::RotatePinHolderAction rot_act = zan::DecideRotatePinHolderAction(
        t->is_pinned, t->user_pin_intent_gen != 0, t->is_asleep);
    if (rot_act == zan::RotatePinHolderAction::kClearUnpinned) {
      // ClearPinBinding(..., /*clear_folder=*/false): keeps folder_id,
      // does not close asleep tab, does not mint/bind replacement R.
      t->pin_id.clear();
      t->bind_gen += 1000;
      continue;
    }
    if (rot_act == zan::RotatePinHolderAction::kReplaceIntent) {
      const std::string rep = zan::ResolveOrMintReplacementInBucket(
          bucket, t->pinned_url, "sp1", t->folder_id,
          [](const std::string&) { return true; },
          [](const std::string&) { return false; }, mint);
      t->pin_id = rep;
      t->bind_gen += 1000;
    } else if (rot_act == zan::RotatePinHolderAction::kCloseAsleep) {
      t->closed = true;
    } else {
      t->unpin_and_save_called = true;
    }
  }

  // Step 4: Queued SyncPins runs: unpinned tabs 10 & 11 already have empty
  // pin_id, so ForgetPin is never called on "old-pin" or "R1".
  std::vector<std::string> forgotten_pins;
  for (const SimTab& t : tabs) {
    if (!t.is_pinned && !t.pin_id.empty()) {
      forgotten_pins.push_back(t.pin_id);
    }
  }
  CHECK(forgotten_pins.empty());
  CHECK(!tabs[0].closed && !tabs[0].unpin_and_save_called);
  CHECK(tabs[0].pin_id.empty() && tabs[0].folder_id == "F1");
  CHECK(!tabs[1].closed && !tabs[1].unpin_and_save_called);
  CHECK(tabs[1].pin_id.empty() && tabs[1].folder_id == "F2");
  CHECK(tabs[2].is_pinned && tabs[2].pin_id == "R1" && !tabs[2].closed);
  CHECK(bucket.size() == 1 && bucket[0].new_id == "R1");
}

void TestUndoCloseThenUnpinDuringInflightRemove() {
  // Close -> undo-close (RevivePin registers holder) -> unpin (ReleaseTabPinHolder
  // before ClearPinBinding) -> remove finishes: must NOT emit kUpsert, and must
  // preserve another window's live holder if present.
  PinReconciler rec;
  const PinLocation loc{"sp1", "f1"};
  rec.RecordFallbackSnapshot("P", "k", "https://pin.test/", loc);
  CHECK(rec.BeginExternalOp("P", "k", PinInflightOp::kRemove, 1, 0,
                            "https://pin.test/", /*mark_delete_intent=*/true,
                            std::nullopt, "sp1"));
  rec.RegisterHolder("P", "k", {1, 7, 2, "https://pin.test/", loc, 0});
  CHECK(rec.StepSlot("P", "k", /*writable=*/true, 3, 10, 9).empty());
  CHECK(rec.IsInflight("P", "k", PinInflightOp::kRemove));
  CHECK(rec.RemoveHolder("P", "k", 1, 7, 2, /*mark_delete_intent=*/false,
                         /*writable=*/true, 4, 10, 9)
            .empty());
  auto acts = rec.OnOpFinished("P", "k", PinInflightOp::kRemove, 1,
                               PinOpOutcome::kRemoved, std::nullopt,
                               /*writable=*/true, 5, 10, 9);
  CHECK(acts.size() == 1 &&
        acts[0].kind == PinReconcileActionKind::kRequestReadback);

  // Two-window variant: releasing window 1's holder keeps window 2's holder alive.
  PinReconciler rec2;
  rec2.RecordFallbackSnapshot("P", "k2", "https://pin2.test/", loc);
  CHECK(rec2.BeginExternalOp("P", "k2", PinInflightOp::kRemove, 1, 0,
                             "https://pin2.test/", /*mark_delete_intent=*/true,
                             std::nullopt, "sp1"));
  rec2.RegisterHolder("P", "k2", {1, 7, 2, "https://pin2.test/", loc, 0});
  rec2.RegisterHolder("P", "k2", {2, 9, 3, "https://pin2.test/", loc, 0});
  CHECK(rec2.RemoveHolder("P", "k2", 1, 7, 2, /*mark_delete_intent=*/false,
                          /*writable=*/true, 4, 10, 9)
            .empty());
  auto acts2 = rec2.OnOpFinished("P", "k2", PinInflightOp::kRemove, 1,
                                 PinOpOutcome::kRemoved, std::nullopt,
                                 /*writable=*/true, 5, 10, 9);
  CHECK(acts2.size() == 1 && acts2[0].kind == PinReconcileActionKind::kUpsert);
}

void TestDeferredMigrationDeleteAndUndoPreservation() {
  // Mirrors Seat 1 r2check.cc & stale.cc scenarios:
  // 1) Concurrent migrations: ending S1 immediately retires moved pins in S1
  //    without dispatching kRemove; ending S2 dispatches unmoved S3 only.
  {
    PinReconciler rec;
    rec.RecordFallbackSnapshot("Q", "k4", "https://q.test/", {"S4", ""});
    CHECK(!rec.ActivePinIdsForProfile("Q").empty());
    // Moved pin cleared immediately even with zero live observers.
    rec.ClearPin("Q", "k4", std::optional<uint64_t>(11));
    CHECK(rec.ActivePinIdsForProfile("Q").empty());
  }

  // 2) Write-gate closed at migration end: deferred delete stays queued until
  //    readback recovery re-opens write gate and replays BeginExternalOp.
  {
    PinReconciler rec;
    rec.RecordFallbackSnapshot("R", "k5", "https://r.test/", {"S5", ""});
    bool writable = false;
    bool queued = true;
    auto drain = [&]() {
      if (!writable || !queued) return false;
      if (rec.BeginExternalOp("R", "k5", PinInflightOp::kRemove, 12, 0,
                              "https://r.test/", /*mark_delete_intent=*/true,
                              std::nullopt, "S5")) {
        queued = false;
        return true;
      }
      return false;
    };
    CHECK(!drain());
    CHECK(queued);
    writable = true;
    auto acts = rec.OnReadbackCompleted("R", "k5", true, 11, true,
                                        PinLocation{"S5", ""}, true, 7, 12,
                                        false, 11);
    CHECK(acts.size() == 1 &&
          acts[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(drain());
    CHECK(!queued);
    CHECK(rec.IsInflight("R", "k5", PinInflightOp::kRemove));
  }

  // 3) stale.cc: readback flush while key is deferred must NOT clear undo;
  //    subsequent drain binds OnDispatchRemove to actual rgen and preserves
  //    save_undo=true.
  {
    PinReconciler rec;
    PinRemoveUndoTracker undo;
    rec.RecordFallbackSnapshot("P", "K", "https://k.test/", {"S2", ""});
    undo.SetDeferred("P", "K", true);
    const bool deferred_active = true;
    auto acts = rec.OnReadbackCompleted("P", "K", true, 11, true,
                                        PinLocation{"S2", ""}, false, 0, 12,
                                        false, 11);
    CHECK(acts.size() == 1 &&
          acts[0].kind == PinReconcileActionKind::kFlushWaiters &&
          acts[0].disk_present);
    // HandleFlushWaiters skips undo.ClearDeferred while key is deferred.
    if (!deferred_active) {
      undo.ClearDeferred("P", "K");
    }
    CHECK(rec.BeginExternalOp("P", "K", PinInflightOp::kRemove, 12, 0,
                              "https://k.test/", /*mark_delete_intent=*/true,
                              std::nullopt, "S2"));
    undo.OnDispatchRemove("P", "K", 12);
    CHECK(undo.ConsumeOnRemoveAccepted("P", "K", 12));
  }
}

void TestBuildFavoriteRestoreOrderSpec() {
  // 1. prev_id present + orig_index present -> preserved verbatim.
  auto s1 = zan::BuildFavoriteRestoreOrderSpec("b", std::string("a"), 2, 0);
  CHECK(s1.id == "b" && s1.prev_id == "a" && s1.index == 2);
  // 2. prev_id == "" (front of list) -> empty prev_id, index 0.
  auto s2 = zan::BuildFavoriteRestoreOrderSpec("a", std::string(""), 0, 3);
  CHECK(s2.id == "a" && s2.prev_id.empty() && s2.index == 0);
  // 3. prev_id absent and orig_index absent -> fall back to fallback_slot.
  auto s3 = zan::BuildFavoriteRestoreOrderSpec("c", std::nullopt, std::nullopt,
                                               4);
  CHECK(s3.id == "c" && s3.prev_id.empty() && s3.index == 4);
  // 4. Negative orig_index -> fall back to fallback_slot.
  auto s4 = zan::BuildFavoriteRestoreOrderSpec("d", std::string("c"), -1, 1);
  CHECK(s4.id == "d" && s4.prev_id == "c" && s4.index == 1);
}

void TestReadbackSettlesDeferredMigrationDeleteSlot() {
  // Seat 1c P2-1/P2-2: When a key has a deferred migration delete queued,
  // FeedPinReconcilerReadback must still call OnReadbackCompleted with
  // key_writable=false (rather than skipping the key) so an awaiting-readback
  // slot settles without launching an upsert and DrainDeferredMigrationDeletes
  // can immediately acquire BeginExternalOp(kRemove).
  zan::PinReconciler rec;
  rec.RegisterHolder("P", "K",
                     zan::PinHolderState{1, 10, 100, "https://a.test/",
                                         zan::PinLocation{"sp1", ""}, 1});
  CHECK(rec.BeginExternalOp("P", "K", zan::PinInflightOp::kUpsert, 1, 1,
                            "https://a.test/", /*mark_delete_intent=*/false,
                            zan::PinLocation{"sp1", ""}));
  // Upsert succeeds -> slot enters two-phase awaiting_readback (min_epoch=20).
  auto done_acts = rec.OnOpFinished(
      "P", "K", zan::PinInflightOp::kUpsert, 1, zan::PinOpOutcome::kUpdated,
      zan::PinLocation{"sp1", ""}, /*writable=*/true, 0, 20, 10);
  CHECK(!done_acts.empty() && rec.IsAwaitingReadback("P", "K"));
  // While awaiting readback, BeginExternalOp(kRemove) is blocked.
  CHECK(!rec.BeginExternalOp("P", "K", zan::PinInflightOp::kRemove, 2, 0,
                             "https://a.test/", true));
  // Readback arrives with key_writable=false (deferred migration delete active):
  // slot settles cleanly with no upsert dispatched.
  auto rb_acts = rec.OnReadbackCompleted("P", "K", /*read_ok=*/true, 20,
                                         /*disk_present=*/true,
                                         zan::PinLocation{"sp1", ""},
                                         /*writable=*/false, 0, 21, false, 20);
  for (const auto& a : rb_acts) {
    CHECK(a.kind != zan::PinReconcileActionKind::kUpsert);
  }
  CHECK(!rec.IsAwaitingReadback("P", "K"));
  // Now DrainDeferredMigrationDeletes can immediately acquire kRemove.
  CHECK(rec.BeginExternalOp("P", "K", zan::PinInflightOp::kRemove, 3, 0,
                            "https://a.test/", true));
}

void TestPr2aWiringInvariantsR2() {
  // P1-2: Multi-ticket handoff on the same {pid, tid} does not leak earlier
  // tickets when both tickets are tracked in a vector and completed/canceled.
  {
    zan::PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin({"P", 10}, "k1", 100, 1, "https://a.test/", 1);
    auto t1 = sm.BeginTabHandOff({"P", 10}, 100, 1);
    CHECK(t1.has_value());
    sm.OnUserExplicitUnpin({"P", 10}, "k2", 100, 2, "https://b.test/", 2);
    auto t2 = sm.BeginTabHandOff({"P", 10}, 100, 2);
    CHECK(t2.has_value() && t2->ticket_id != t1->ticket_id);
    std::vector<zan::HandOffTicket> tickets{*t1, *t2};
    for (const auto& tk : tickets) {
      auto out = sm.CompleteTabHandOff(tk, {"P", 10}, 200, 3);
      CHECK(out.installed);
    }
    for (const auto& [id, op] : sm.unpins()) {
      CHECK(op.handoff_ticket_id == 0 && op.current_sidebar == 200);
    }
  }

  // P1-3: OnExplicitUndo with !spaces_loaded_ (profile_pins_ready=false) or
  // missing pin (min_read_epoch > current_read_epoch) defers; on readback with
  // external_tombstone=true it yields kPostDeferredUnpin instead of reviving.
  {
    zan::PinRestoreStateMachine sm;
    zan::ExplicitUndoInput in;
    in.orig_space_id = "sp1";
    in.orig_pinned_url = "https://a.test/";
    in.pin_id = "k1";
    in.bind_gen = 5;
    in.current_read_epoch = 10;
    in.min_read_epoch = 11;
    in.profile_pins_ready = false;  // spaces_loaded_ == false
    in.has_revive_state = true;
    auto d = sm.OnExplicitUndo({"P", 20}, in);
    CHECK(d.action == zan::RestoreActionKind::kDefer);
    zan::ProfileReadContext ctx;
    ctx.active_profile_id = "P";
    ctx.profile_writable = true;
    ctx.read_complete = true;
    ctx.read_epoch = 11;
    ctx.valid_space_ids = {"sp1"};
    ctx.has_named_spaces = true;
    zan::LiveTabReadState lv;
    lv.exists = true;
    lv.pinned = true;
    lv.bind_gen = 5;
    lv.pin_id = "k1";
    lv.has_revive_state = true;
    lv.disk_tombstoned = true;
    lv.external_tombstone = true;
    ctx.live_tabs[20] = lv;
    auto peeked = sm.PeekNextDecision("P", ctx);
    CHECK(peeked.has_value() &&
          peeked->restore.action == zan::RestoreActionKind::kPostDeferredUnpin);
  }

  // P1-4a: missing_tab_means_closed=false (transient null browser/model) must
  // NOT prune pending restores.
  {
    zan::PinRestoreStateMachine sm;
    zan::PassiveImportInput pin_in;
    pin_in.orig_space_id = "sp1";
    pin_in.orig_pinned_url = "https://a.test/";
    pin_in.pin_id = "k1";
    pin_in.bind_gen = 7;
    pin_in.profile_pins_ready = false;
    auto d = sm.OnPassiveImport({"P", 30}, pin_in);
    CHECK(d.action == zan::RestoreActionKind::kDefer);
    zan::ProfileReadContext ctx;
    ctx.active_profile_id = "P";
    ctx.profile_writable = true;
    ctx.read_complete = true;
    ctx.read_epoch = 5;
    ctx.missing_tab_means_closed = false;
    CHECK(!sm.PeekNextDecision("P", ctx).has_value());
    CHECK(sm.FindPendingRestore({"P", 30}) != nullptr);
  }

  // P1-4b: BeginExternalOp(kRemove) rollback via OnOpFinished(kFailed) frees
  // the slot immediately without leaking an inflight remove.
  {
    zan::PinReconciler rec;
    CHECK(rec.BeginExternalOp("P", "k_rb", zan::PinInflightOp::kRemove, 9, 0,
                              "", true));
    CHECK(rec.IsInflight("P", "k_rb", zan::PinInflightOp::kRemove));
    (void)rec.OnOpFinished("P", "k_rb", zan::PinInflightOp::kRemove, 9,
                           zan::PinOpOutcome::kFailed, std::nullopt, false, 0,
                           10, 9);
    CHECK(!rec.IsInflight("P", "k_rb", zan::PinInflightOp::kRemove));
  }

  // P1-6: PendingPinRestore evaluates its captured orig_space_id even when
  // OnSharedStoreRead fell back pl.space_id to first_profile_space.
  {
    zan::PinRestoreStateMachine sm;
    zan::PassiveImportInput pin_in;
    pin_in.orig_space_id = "deleted_sp";
    pin_in.orig_pinned_url = "https://a.test/";
    pin_in.pin_id = "k_del";
    pin_in.bind_gen = 8;
    pin_in.profile_pins_ready = false;
    CHECK(sm.OnPassiveImport({"P", 40}, pin_in).action ==
          zan::RestoreActionKind::kDefer);
    zan::ProfileReadContext ctx;
    ctx.active_profile_id = "P";
    ctx.profile_writable = true;
    ctx.read_complete = true;
    ctx.read_epoch = 2;
    ctx.valid_space_ids = {"first_sp"};
    ctx.has_named_spaces = true;
    zan::LiveTabReadState lv;
    lv.exists = true;
    lv.pinned = true;
    lv.bind_gen = 8;
    lv.pin_id = "k_del";
    ctx.live_tabs[40] = lv;
    auto peeked = sm.PeekNextDecision("P", ctx);
    CHECK(peeked.has_value() &&
          peeked->restore.action == zan::RestoreActionKind::kPostDeferredUnpin);
  }

  // R3 P1-B/P2-6 invariants:
  // 1) Pending unpin is visible via FindPendingUnpin for held-back filtering.
  // 2) Failed CompleteTabHandOff followed by CancelTabHandOff unblocks drain.
  {
    zan::PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin({"P", 50}, "k_ghost", 0xA001, 10, "https://g.test/",
                           5);
    CHECK(sm.FindPendingUnpin({"P", "k_ghost"}) != nullptr);
    CHECK(sm.FindPendingUnpin({"P", "k_other"}) == nullptr);
    auto tk = sm.BeginTabHandOff({"P", 50}, 0xA001, 10);
    CHECK(tk.has_value());
    // Simulate failed handoff (wrong profile) followed by CancelTabHandOff.
    auto bad = sm.CompleteTabHandOff(*tk, {"Q", 50}, 0xB002, 6);
    CHECK(!bad.installed);
    auto cancelled = sm.CancelTabHandOff(*tk, 6);
    CHECK(cancelled.need_reread);
    zan::ProfileReadContext ctx;
    ctx.active_profile_id = "P";
    ctx.profile_writable = true;
    ctx.read_complete = true;
    ctx.read_epoch = 6;
    ctx.unpin_probes["k_ghost"] = {zan::UnpinDiskState::kPresent, false, false,
                                   false, true};
    auto peeked = sm.PeekNextDecision("P", ctx);
    CHECK(peeked.has_value() &&
          peeked->token.kind == zan::PeekDecisionKind::kStartUnpinRemove);
    CHECK(sm.ConfirmExecutedOp(peeked->token));
    CHECK(sm.FindPendingUnpin({"P", "k_ghost"}) == nullptr);
  }
}

void TestPinRestoreBarrierAndRoutingPolicies() {
  // 1. Cold-start passive import vs explicit restore routing scenarios:
  //    - pure cold-start import stays passive;
  //    - native Cmd/Ctrl+Shift+T command, async restore with local revive
  //      state, or reconciler-managed pin routes to explicit restore.
  CHECK(!zan::ShouldTreatImportedPinAsExplicitRestore(
      /*native_restore_active=*/false, /*has_revive_state=*/false,
      /*pin_managed=*/false));
  CHECK(zan::ShouldTreatImportedPinAsExplicitRestore(
      /*native_restore_active=*/true, /*has_revive_state=*/false,
      /*pin_managed=*/false));
  CHECK(zan::ShouldTreatImportedPinAsExplicitRestore(
      /*native_restore_active=*/false, /*has_revive_state=*/true,
      /*pin_managed=*/false));
  CHECK(zan::ShouldTreatImportedPinAsExplicitRestore(
      /*native_restore_active=*/false, /*has_revive_state=*/false,
      /*pin_managed=*/true));

  // 2. ComputeSafeIdleBarrierEpoch guards pending SM, in-flight reads, and
  //    uninitialized sidebars, and returns min(epochs) - 1 when safe.
  CHECK(zan::ComputeSafeIdleBarrierEpoch(1, false, false, {{6, 0}}) == 0);
  CHECK(zan::ComputeSafeIdleBarrierEpoch(6, true, false, {{6, 0}}) == 0);
  CHECK(zan::ComputeSafeIdleBarrierEpoch(6, false, true, {{6, 0}}) == 0);
  CHECK(zan::ComputeSafeIdleBarrierEpoch(6, false, false, {{6, 0}, {0, 0}}) ==
        0);
  CHECK(zan::ComputeSafeIdleBarrierEpoch(6, false, false, {{6, 0}, {4, 0}}) ==
        3);
  CHECK(zan::ComputeSafeIdleBarrierEpoch(6, false, false, {{6, 3}, {5, 0}}) ==
        2);
  CHECK(zan::ComputeSafeIdleBarrierEpoch(6, false, false, {{6, 0}}) == 5);

  // 3. Multi-ticket CancelTabHandOff cancels every ticket (no || shortcut).
  {
    zan::PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin({"P", 60}, "k_m1", 0xA001, 10, "https://1.test/", 5);
    auto tk1 = sm.BeginTabHandOff({"P", 60}, 0xA001, 10);
    sm.OnUserExplicitUnpin({"P", 60}, "k_m2", 0xA001, 11, "https://2.test/", 5);
    auto tk2 = sm.BeginTabHandOff({"P", 60}, 0xA001, 11);
    CHECK(tk1.has_value() && tk2.has_value());
    bool any_reread = false;
    for (const auto& t : {*tk1, *tk2}) {
      const auto c = sm.CancelTabHandOff(t, 6);
      any_reread = any_reread || c.need_reread;
    }
    CHECK(any_reread);
    zan::ProfileReadContext ctx;
    ctx.active_profile_id = "P";
    ctx.profile_writable = true;
    ctx.read_complete = true;
    ctx.read_epoch = 6;
    ctx.unpin_probes["k_m1"] = {zan::UnpinDiskState::kPresent, false, false,
                                false, true};
    ctx.unpin_probes["k_m2"] = {zan::UnpinDiskState::kPresent, false, false,
                                false, true};
    auto p1 = sm.PeekNextDecision("P", ctx);
    CHECK(p1.has_value() && sm.ConfirmExecutedOp(p1->token));
    auto p2 = sm.PeekNextDecision("P", ctx);
    CHECK(p2.has_value() && sm.ConfirmExecutedOp(p2->token));
    CHECK(sm.unpins().empty() && sm.restores().empty());
  }

  // 4. Deleted space & legacy tombstone in Drain context trigger deferred unpin
  //    for passive imports.
  {
    zan::PinRestoreStateMachine sm;
    zan::PassiveImportInput in;
    in.orig_space_id = "sp_del";
    in.orig_pinned_url = "https://legacy.test/";
    in.bind_gen = 20;
    in.profile_pins_ready = false;
    CHECK(sm.OnPassiveImport({"P", 70}, in).action ==
          zan::RestoreActionKind::kDefer);
    zan::ProfileReadContext ctx;
    ctx.active_profile_id = "P";
    ctx.profile_writable = true;
    ctx.read_complete = true;
    ctx.read_epoch = 4;
    ctx.valid_space_ids = {"sp_live"};
    ctx.has_named_spaces = true;
    ctx.deleted_spaces.insert({"P", "sp_del"});
    zan::LiveTabReadState lv;
    lv.exists = true;
    lv.pinned = true;
    lv.sidebar_id = 0xB001;
    lv.bind_gen = 20;
    lv.legacy_tombstoned = true;
    ctx.live_tabs[70] = lv;
    auto peeked = sm.PeekNextDecision("P", ctx);
    CHECK(peeked.has_value() &&
          peeked->restore.action == zan::RestoreActionKind::kPostDeferredUnpin &&
          peeked->token.origin_sidebar == 0xB001);
  }

  // 5. PrunePinBarriersBelow with ComputeSafeIdleBarrierEpoch: read_epoch=2
  //    distinguishes pruned k_old (barrier 3 -> 0 <= 2) from unpruned k_new (9).
  {
    zan::PinRestoreStateMachine sm;
    sm.OnPinKeySettled("P", "k_old", 3);
    sm.OnPinKeySettled("P", "k_new", 9);
    const uint64_t prune_below =
        zan::ComputeSafeIdleBarrierEpoch(6, false, false, {{6, 0}});
    CHECK(prune_below == 5);
    sm.PrunePinBarriersBelow("P", prune_below);
    sm.OnUserExplicitUnpin({"P", 80}, "k_old", 0xA001, 1, "https://old.test/",
                           0);
    sm.OnUserExplicitUnpin({"P", 81}, "k_new", 0xA001, 2, "https://new.test/",
                           0);
    zan::ProfileReadContext ctx;
    ctx.active_profile_id = "P";
    ctx.profile_writable = true;
    ctx.read_complete = true;
    ctx.read_epoch = 2;
    ctx.unpin_probes["k_old"] = {zan::UnpinDiskState::kPresent, false, false,
                                 false, true};
    ctx.unpin_probes["k_new"] = {zan::UnpinDiskState::kPresent, false, false,
                                 false, true};
    auto p1 = sm.PeekNextDecision("P", ctx);
    CHECK(p1.has_value() && p1->token.pin_id == "k_old" &&
          p1->token.kind == zan::PeekDecisionKind::kStartUnpinRemove);
    CHECK(sm.ConfirmExecutedOp(p1->token));
    // k_new barrier (9) must still fence read_epoch=2.
    CHECK(!sm.PeekNextDecision("P", ctx).has_value());
    ctx.read_epoch = 9;
    auto p2 = sm.PeekNextDecision("P", ctx);
    CHECK(p2.has_value() && p2->token.pin_id == "k_new" &&
          p2->token.kind == zan::PeekDecisionKind::kStartUnpinRemove);
    CHECK(sm.ConfirmExecutedOp(p2->token));
    CHECK(sm.unpins().empty() && sm.restores().empty());
  }
}

}  // namespace

int main() {
  TestProductionPolicyFunctions();
  TestBgReadCoalescer();
  TestReconcilerAndUndoTrackerInterleavings();
  TestMatchesUndoReceiptStamp();
  TestResolveOrMintReplacementInBucket();
  TestUnpinBeforeTombstoneRotateAndQueuedSyncPins();
  TestUndoCloseThenUnpinDuringInflightRemove();
  TestDeferredMigrationDeleteAndUndoPreservation();
  TestBuildFavoriteRestoreOrderSpec();
  TestReadbackSettlesDeferredMigrationDeleteSlot();
  TestPr2aWiringInvariantsR2();
  TestPinRestoreBarrierAndRoutingPolicies();
  std::cout << "pin_sync_adapter_policy_test: ALL PASSED\n";
  return 0;
}
