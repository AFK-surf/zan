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
    if (!t->is_pinned) {
      // ClearPinBinding(..., /*clear_folder=*/false): keeps folder_id,
      // does not close asleep tab, does not mint/bind replacement R.
      t->pin_id.clear();
      t->bind_gen += 1000;
      continue;
    }
    if (t->user_pin_intent_gen != 0) {
      const std::string rep = zan::ResolveOrMintReplacementInBucket(
          bucket, t->pinned_url, "sp1", t->folder_id,
          [](const std::string&) { return true; },
          [](const std::string&) { return false; }, mint);
      t->pin_id = rep;
      t->bind_gen += 1000;
    } else if (t->is_asleep) {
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

void TestGlobalFailProfileOkAndMidLoopUnpinPreserve() {
  struct Entry {
    uintptr_t sidebar_id = 0;
    int tab_id = 0;
    uint64_t bind_gen = 0;
  };
  std::map<std::string, std::map<std::string, Entry>> pending_unpins;
  pending_unpins["P0"]["K1"] = {1, 10, 100};
  pending_unpins["P0"]["K2"] = {1, 11, 101};
  pending_unpins["P1"]["K1"] = {2, 20, 200};

  uint64_t active_seq = 1;
  std::string active_pid = "P0";
  std::vector<std::string> emitted_deletes;

  auto run_drain = [&](const std::string& pid, uint64_t seq, bool global_ok,
                       bool writable, bool b_holds_k1, bool switch_mid_loop) {
    if (!global_ok || !writable) {
      return size_t{0};
    }
    return zan::DrainDeferredExplicitUnpins(
        pid, pending_unpins,
        [&]() { return seq == active_seq && active_pid == pid && writable; },
        [&](const std::string&) { return true; },
        [&](const std::string& pin_id) {
          return b_holds_k1 && pin_id == "K1";
        },
        [&](const std::string&) { return false; },
        [&](const std::string& pin_id) {
          emitted_deletes.push_back(pid + ":" + pin_id);
          if (switch_mid_loop) {
            active_pid = "P1";
            ++active_seq;
          }
          return true;
        });
  };

  // Global read failed: gate not writable, queue untouched.
  CHECK(run_drain("P0", 1, /*global_ok=*/false, /*writable=*/false,
                  /*b_holds_k1=*/false, /*switch_mid_loop=*/false) == 0);
  CHECK(emitted_deletes.empty());
  CHECK(pending_unpins["P0"].size() == 2);

  // Mid-loop profile switch: drains K1, leaves K2 and P1:K1 queued.
  active_seq = 2;
  CHECK(run_drain("P0", 2, /*global_ok=*/true, /*writable=*/true,
                  /*b_holds_k1=*/false, /*switch_mid_loop=*/true) == 1);
  CHECK(emitted_deletes.size() == 1 && emitted_deletes[0] == "P0:K1");
  CHECK(pending_unpins["P0"].size() == 1 &&
        pending_unpins["P0"].contains("K2"));
  CHECK(pending_unpins["P1"].contains("K1"));

  // Next sync on P0 drains K2 without touching P1:K1.
  active_pid = "P0";
  active_seq = 4;
  CHECK(run_drain("P0", 4, /*global_ok=*/true, /*writable=*/true,
                  /*b_holds_k1=*/false, /*switch_mid_loop=*/false) == 1);
  CHECK(emitted_deletes.size() == 2 && emitted_deletes[1] == "P0:K2");
  CHECK(!pending_unpins.contains("P0"));
  CHECK(pending_unpins["P1"].contains("K1"));

  // Window B holds K1 across 3 scenarios (A stays / A closes / A switches
  // profile): remove == 0 in all 3 cases.
  for (int mode = 0; mode < 3; ++mode) {
    pending_unpins["P0"]["K1"] = {1, 10 + mode, 300 + static_cast<uint64_t>(mode)};
    emitted_deletes.clear();
    active_pid = "P0";
    active_seq = 10 + static_cast<uint64_t>(mode);
    CHECK(run_drain("P0", active_seq, /*global_ok=*/true, /*writable=*/true,
                    /*b_holds_k1=*/true, /*switch_mid_loop=*/false) == 0);
    CHECK(emitted_deletes.empty());
  }
}

void TestUrlFallbackTargetAndUnspacedColdUndoInReconciler() {
  // URL-fallback undo writes target (S, F2) before registering holder so the
  // first upsert targets (S, F2) directly instead of stale snapshot (S, F1).
  {
    zan::PinReconciler r;
    r.RecordFallbackSnapshot("P0", "K", "https://u.test", {"S", "F1"});
    CHECK(zan::ShouldRestoreUrlFallbackPinId(true, true, false, true, false,
                                             true, false));
    const zan::PinLocation target = zan::ResolveUndoSpaceLocation(
        /*space_resolved=*/true, "S", "F2", {"S", "F1"});
    r.RegisterHolder("P0", "K",
                     zan::PinHolderState{1, 42, 10, "https://u.test", target,
                                         /*move_seq=*/11});
    auto step_acts = r.StepSlot("P0", "K", /*writable=*/true, /*next_gen=*/100,
                                /*next_epoch=*/1, std::nullopt);
    CHECK(step_acts.size() == 1);
    CHECK(step_acts[0].kind == zan::PinReconcileActionKind::kRequestReadback);
    auto acts = r.OnReadbackCompleted(
        "P0", "K", /*read_ok=*/true, /*readback_epoch=*/1,
        /*disk_present=*/false, std::nullopt, /*writable=*/true,
        /*next_gen=*/101, /*next_epoch=*/2, /*disk_tombstoned=*/false,
        std::nullopt);
    CHECK(acts.size() == 1);
    CHECK(acts[0].kind == zan::PinReconcileActionKind::kUpsert);
    CHECK(acts[0].target.space_id == "S" && acts[0].target.folder_id == "F2");
  }

  // Unspaced cold undo (!spaces_loaded) preserves legal empty "" space.
  {
    const std::string target_sp(zan::ResolveUndoTargetSpaceId(
        /*rec_space_id=*/"", /*space_in_profile=*/false,
        /*unspaced_profile_confirmed=*/false, /*spaces_loaded=*/false,
        /*fallback_space=*/"default"));
    CHECK(target_sp.empty());

    zan::PinReconciler r;
    r.RecordFallbackSnapshot("P0", "K", "https://empty.test", {"", ""});
    r.RegisterHolder("P0", "K",
                     zan::PinHolderState{1, 7, 10, "https://empty.test",
                                         {target_sp, ""}, /*move_seq=*/0});
    auto step_acts = r.StepSlot("P0", "K", /*writable=*/true, /*next_gen=*/100,
                                /*next_epoch=*/1, std::nullopt);
    CHECK(step_acts.size() == 1);
    CHECK(step_acts[0].kind == zan::PinReconcileActionKind::kRequestReadback);
    auto acts = r.OnReadbackCompleted(
        "P0", "K", /*read_ok=*/true, /*readback_epoch=*/1,
        /*disk_present=*/false, std::nullopt, /*writable=*/true,
        /*next_gen=*/101, /*next_epoch=*/2, /*disk_tombstoned=*/false,
        std::nullopt);
    CHECK(acts.size() == 1);
    CHECK(acts[0].kind == zan::PinReconcileActionKind::kUpsert);
    CHECK(acts[0].target.space_id.empty());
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
  TestGlobalFailProfileOkAndMidLoopUnpinPreserve();
  TestUrlFallbackTargetAndUnspacedColdUndoInReconciler();
  std::cout << "pin_sync_adapter_policy_test: ALL PASSED\n";
  return 0;
}
