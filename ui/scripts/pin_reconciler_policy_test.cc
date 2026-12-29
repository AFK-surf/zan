// Copyright 2026 The Zan Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Standalone C++20 unit + randomized interleaving test suite for
// `zan::PinReconciler` (pure level-triggered single-slot core).
//
// Build & run (ASan + UBSan):
//   clang++ -std=c++20 -O2 -Wall -Wextra -Wmissing-designated-field-initializers \
//     -Werror -fsanitize=address,undefined -Iengine/overlay \
//     ui/scripts/pin_reconciler_policy_test.cc -o /tmp/pin_reconciler_test && \
//     /tmp/pin_reconciler_test
// Build & run (-DNDEBUG):
//   clang++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra \
//     -Wmissing-designated-field-initializers -Werror -Iengine/overlay \
//     ui/scripts/pin_reconciler_policy_test.cc -o /tmp/pin_reconciler_test_ndebug && \
//     /tmp/pin_reconciler_test_ndebug

#include "chrome/browser/ui/zan/zan_pin_reconciler.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "CHECK FAILED (%s:%d): %s\n", __FILE__, __LINE__, \
                   #cond);                                                   \
      std::abort();                                                          \
    }                                                                        \
  } while (0)

namespace {

using zan::PinHolderState;
using zan::PinInflightOp;
using zan::PinLocation;
using zan::PinOpOutcome;
using zan::PinReconcileAction;
using zan::PinReconcileActionKind;
using zan::PinReconciler;

PinHolderState MakeHolder(uintptr_t sidebar_id,
                          int tab_id,
                          uint64_t bind_gen,
                          const std::string& url,
                          const std::string& space_id,
                          const std::string& folder_id,
                          uint64_t move_seq) {
  PinHolderState h;
  h.sidebar_id = sidebar_id;
  h.tab_id = tab_id;
  h.bind_gen = bind_gen;
  h.url = url;
  h.location = {space_id, folder_id};
  h.move_seq = move_seq;
  return h;
}

// Consuming stale delete intent when a live holder takes over recovery ensures
// a subsequent sidebar unload does not delete the newly restored row.
void TestRecoveryConsumesOldDeleteIntentBeforeUnload() {
  PinReconciler rec;
  CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kRemove, 10, 0,
                            "https://r.test", true, std::nullopt, "A"));
  rec.RegisterHolder("P0", "K",
                     MakeHolder(2, 20, 200, "https://r.test", "B", "", 2));
  const auto up = rec.OnOpFinished("P0", "K", PinInflightOp::kRemove, 10,
                                   PinOpOutcome::kRemoved, std::nullopt, true,
                                   11, 100);
  CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
  CHECK(up[0].target == (PinLocation{"B", ""}));
  CHECK(!up[0].patch_location_only);

  CHECK(rec.RemoveSidebar(2).empty());
  const auto fl = rec.OnOpFinished("P0", "K", PinInflightOp::kUpsert, 11,
                                   PinOpOutcome::kInserted,
                                   PinLocation{"B", ""}, true, 12, 101);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(fl[0].disk_known && fl[0].disk_present);
  CHECK(fl[0].target == (PinLocation{"B", ""}));
  CHECK(rec.Empty());
}

// `needs_absent_readback` without `had_delete_intent` only observes disk state
// and must preserve an externally revived row instead of issuing `kRemove`.
void TestAbsentReadbackWithoutDeleteIntentPreservesExternalRevive() {
  PinReconciler rec;
  CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kRemove, 10, 0,
                            "https://rev.test", false, std::nullopt, "A"));
  rec.RegisterHolder("P0", "K",
                     MakeHolder(2, 20, 200, "https://rev.test", "B", "", 2));
  CHECK(rec.RemoveSidebar(2).empty());

  const auto rb = rec.OnOpFinished("P0", "K", PinInflightOp::kRemove, 10,
                                   PinOpOutcome::kRemoved, std::nullopt, true,
                                   11, 100);
  CHECK(rb.size() == 1 &&
        rb[0].kind == PinReconcileActionKind::kRequestReadback);
  CHECK(rec.HasActiveWorkForSpace("P0", "A"));

  const auto fl = rec.OnReadbackCompleted("P0", "K", true, 100, true,
                                          PinLocation{"B", ""}, true, 12, 101);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(fl[0].disk_known && fl[0].disk_present);
  CHECK(fl[0].target == (PinLocation{"B", ""}));
  CHECK(rec.Empty());
}

// External remove retains delete-origin space across absent-readback and across
// concurrent holder re-registration in a different space.
void TestAbsentReadbackAndDeleteOriginSpacePreservation() {
  {
    PinReconciler rec;
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kRemove, 10, 0,
                              "https://del.test", false, std::nullopt, "A"));
    CHECK(rec.HasActiveWorkForSpace("P0", "A"));
    const auto rb = rec.OnOpFinished("P0", "K", PinInflightOp::kRemove, 10,
                                     PinOpOutcome::kRemoved, std::nullopt, true,
                                     11, 100);
    CHECK(rb.size() == 1 &&
          rb[0].kind == PinReconcileActionKind::kRequestReadback);
    CHECK(rec.HasActiveWorkForSpace("P0", "A"));
    const auto fl = rec.OnReadbackCompleted("P0", "K", true, 100, false,
                                            std::nullopt, true, 12, 101);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && !fl[0].disk_present);
    CHECK(rec.Empty());
  }

  {
    PinReconciler rec;
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kRemove, 20, 0,
                              "https://del2.test", true, std::nullopt, "A"));
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://del2.test", "B", "", 5));
    CHECK(rec.HasActiveWorkForSpace("P0", "A"));
    CHECK(rec.HasActiveWorkForSpace("P0", "B"));
    const auto up = rec.OnOpFinished("P0", "K", PinInflightOp::kRemove, 20,
                                     PinOpOutcome::kRemoved, std::nullopt, true,
                                     21, 200);
    CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
    CHECK(!rec.HasActiveWorkForSpace("P0", "A"));
    CHECK(rec.HasActiveWorkForSpace("P0", "B"));
  }
}

// `ReplaceTabId` preserves removed `BindFloor` at `old_tab_id`, validates
// `new_tab_id` `BindFloor`, and merges conflicting holders by `(bind_gen, mseq)`.
void TestReplaceTabIdBindFloorAndConflictMerge() {
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://tab.test", "S", "", 5));
    rec.ReplaceTabId("P0", 1, 10, 11);
    CHECK(!rec.HasHolderTab("P0", "K", 1, 10, 0));
    CHECK(rec.HasHolderTab("P0", "K", 1, 11, 100));
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://old.test", "T", "", 9));
    CHECK(!rec.HasHolderTab("P0", "K", 1, 10, 0));
  }

  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 11, 200, "https://hi.test", "S", "", 10));
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://lo.test", "T", "", 5));
    CHECK(rec.RemoveHolder("P0", "K", 1, 11, 200, false, true, 1, 10).size() ==
          1);
    const auto rel = rec.ReplaceTabId("P0", 1, 10, 11);
    CHECK(rel.empty());
    CHECK(!rec.HasHolderTab("P0", "K", 1, 10, 0));
    CHECK(!rec.HasHolderTab("P0", "K", 1, 11, 0));
  }

  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 150, "https://win.test", "T", "", 8));
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 11, 120, "https://lose.test", "S", "", 99));
    CHECK(rec.ReplaceTabId("P0", 1, 10, 11).empty());
    CHECK(!rec.HasHolderTab("P0", "K", 1, 10, 0));
    CHECK(rec.HasHolderTab("P0", "K", 1, 11, 150));
    const auto up = rec.OnReadbackCompleted("P0", "K", true, 1, false,
                                            std::nullopt, true, 50, 500);
    CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
    CHECK(up[0].target == (PinLocation{"T", ""}));
    CHECK(up[0].url == "https://win.test");
  }
}

// `OnReadbackCompleted` `fence_read_epoch` fences concurrent higher-epoch read
// 11 when read 10 flushes first, preventing read 11 from corrupting rebuilt B.
void TestOnReadbackCompletedFenceReadEpochBlocksLateRead() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 100, "https://a.test", "A", "", 1));
  const auto rb = rec.StepSlot("P0", "K", true, 10, 10);
  CHECK(rb.size() == 1 &&
        rb[0].kind == PinReconcileActionKind::kRequestReadback);
  // Read 10 finishes first while concurrent read 11 is already in flight.
  const auto fl = rec.OnReadbackCompleted("P0", "K", true, 10, true,
                                          PinLocation{"A", ""}, true, 11, 12,
                                          false, /*fence_read_epoch=*/11);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(rec.Empty());

  rec.RegisterHolder("P0", "K",
                     MakeHolder(2, 20, 200, "https://b.test", "B", "", 2));
  CHECK(rec.OnReadbackCompleted("P0", "K", false, 11, false, std::nullopt, true,
                                12, 13)
            .empty());
  CHECK(rec.IsKeyManaged("P0", "K"));
  CHECK(rec.HasHolderTab("P0", "K", 2, 20, 200));
}

// `fallback_url` tracks winner changes via `UpdateHolderLocationIfPresent` and
// survives `RemoveSidebar`/`RemoveHolder` when only an empty-URL holder stays.
void TestFallbackUrlUpdatedAcrossWinnerChangeAndRemovals() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 100, "https://ua.test", "A", "", 10));
  rec.RegisterHolder("P0", "K",
                     MakeHolder(2, 20, 200, "https://ub.test", "B", "", 5));
  rec.RegisterHolder("P0", "K", MakeHolder(3, 30, 300, "", "C", "", 1));

  rec.UpdateHolderLocationIfPresent("P0", "K", 2, 20, 200,
                                    PinLocation{"B", "F1"}, 11);
  CHECK(rec.BlocksUnboundCreateForUrl("P0", "https://ub.test"));
  CHECK(!rec.BlocksUnboundCreateForUrl("P0", "https://ua.test"));
  CHECK(rec.RemoveSidebar(1).empty());
  const auto rb = rec.RemoveHolder("P0", "K", 2, 20, 200, false, true, 10, 50);
  CHECK(rb.size() == 1 &&
        rb[0].kind == PinReconcileActionKind::kRequestReadback);
  CHECK(rec.BlocksUnboundCreateForUrl("P0", "https://ub.test"));

  const auto up = rec.OnReadbackCompleted("P0", "K", true, 50, false,
                                          std::nullopt, true, 11, 51);
  CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
  CHECK(up[0].url == "https://ub.test");
  CHECK(up[0].target == (PinLocation{"C", ""}));
}

// `ReplaceTabId` without conflict updates `tab_id` in place and preserves
// `holders` tie-break order so equal-`move_seq` reads still match A.
void TestReplaceTabIdInPlacePreservesTieOrder() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 1, "https://u.test", "A", "", 0));
  rec.RegisterHolder("P0", "K",
                     MakeHolder(2, 20, 2, "https://v.test", "B", "", 0));
  const auto rb = rec.StepSlot("P0", "K", true, 10, 10);
  CHECK(rb.size() == 1 &&
        rb[0].kind == PinReconcileActionKind::kRequestReadback);
  CHECK(rb[0].target == (PinLocation{"A", ""}));

  CHECK(rec.ReplaceTabId("P0", 1, 10, 11, 10).empty());
  const auto fl = rec.OnReadbackCompleted("P0", "K", true, 10, true,
                                          PinLocation{"A", ""}, true, 11, 12);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(fl[0].disk_known && fl[0].disk_present);
  CHECK(fl[0].target == (PinLocation{"A", ""}));
  CHECK(!fl[0].affected_holders.empty() &&
        fl[0].affected_holders[0].tab_id == 11 &&
        fl[0].affected_holders[0].url == "https://u.test");
  CHECK(rec.Empty());
}

// `ReplaceTabId` conflict merge retains the winning holder's original index
// and only erases the loser, preserving equal-`move_seq` tie-break order.
void TestReplaceTabIdConflictWinnerPreservesIndexOrder() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 3, "https://a.test", "A", "", 0));
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 20, 4, "https://b.test", "B", "", 0));
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 11, 1, "https://c.test", "C", "", 0));
  const auto rb = rec.StepSlot("P0", "K", true, 10, 10);
  CHECK(rb.size() == 1 &&
        rb[0].kind == PinReconcileActionKind::kRequestReadback);
  CHECK(rb[0].target == (PinLocation{"A", ""}));

  CHECK(rec.ReplaceTabId("P0", 1, 10, 11, 10).empty());
  const auto fl = rec.OnReadbackCompleted("P0", "K", true, 10, true,
                                          PinLocation{"A", ""}, true, 11, 12);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(fl[0].disk_known && fl[0].disk_present);
  CHECK(fl[0].target == (PinLocation{"A", ""}));
  CHECK(rec.Empty());
}

// `RegisterHolder` rejects `bind_gen == 0`, and generation-scoped stale
// `RemoveHolder` / `UpdateHolderLocationIfPresent` callbacks do not touch a
// newer `bind_gen`.
void TestRegisterHolderRejectsZeroBindGenAndStaleCallbacks() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 0, "https://z.test", "A", "", 1));
  CHECK(!rec.HasHolderTab("P0", "K", 1, 10, 0));
  CHECK(rec.Empty());

  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 2, "https://g2.test", "A", "", 5));
  CHECK(rec.HasHolderTab("P0", "K", 1, 10, 2));
  CHECK(rec.RemoveHolder("P0", "K", 1, 10, 1, true, true, 10, 20).empty());
  rec.UpdateHolderLocationIfPresent("P0", "K", 1, 10, 1, PinLocation{"B", ""},
                                    99);
  CHECK(rec.HasHolderTab("P0", "K", 1, 10, 2));
  const auto up = rec.OnReadbackCompleted("P0", "K", true, 1, false,
                                          std::nullopt, true, 11, 21);
  CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
  CHECK(up[0].target == (PinLocation{"A", ""}));
}

// `ReplaceTabId` rejects invalid IDs before writing any `BindFloor`.
void TestReplaceTabIdRejectsInvalidIdsBeforeFloorWrite() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 5, "https://inv.test", "A", "", 1));
  CHECK(rec.ReplaceTabId("P0", 1, 10, 0).empty());
  CHECK(rec.ReplaceTabId("P0", 0, 10, 11).empty());
  CHECK(rec.HasHolderTab("P0", "K", 1, 10, 5));
  CHECK(!rec.HasHolderTab("P0", "K", 1, 0, 0));
  CHECK(rec.ReplaceTabId("P0", 1, 10, 11).empty());
  CHECK(!rec.HasHolderTab("P0", "K", 1, 10, 0));
  CHECK(rec.HasHolderTab("P0", "K", 1, 11, 5));
}

// No-op `RemoveHolder` (stale gen), unrelated `RemoveSidebar`, and unrelated
// `ReplaceTabId` must not overwrite `fallback_url` before confirming a match.
void TestNoOpCallsDoNotOverwriteFallbackUrl() {
  for (int mode = 0; mode < 3; ++mode) {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 2, "https://a.test", "A", "", 1));
    rec.RecordFallbackSnapshot("P0", "K", "https://b.test",
                               PinLocation{"S", ""});
    if (mode == 0) {
      CHECK(rec.RemoveHolder("P0", "K", 1, 10, 1, false, true, 10, 20).empty());
    } else if (mode == 1) {
      CHECK(rec.RemoveSidebar(99).empty());
    } else {
      CHECK(rec.ReplaceTabId("P0", 99, 1, 2).empty());
    }
    rec.RegisterHolder("P0", "K", MakeHolder(1, 10, 2, "", "A", "", 2));
    const auto up = rec.OnReadbackCompleted("P0", "K", true, 1, false,
                                            std::nullopt, true, 11, 21);
    CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
    CHECK(up[0].url == "https://b.test");
  }
}

// When a holder has `move_seq == 0` and a fallback snapshot exists, desired
// location uses the snapshot location until a positive `move_seq` supersedes.
void TestFallbackSnapshotLocationUsedWhenMoveSeqZero() {
  PinReconciler rec;
  rec.RecordFallbackSnapshot("P0", "K", "https://s.test", PinLocation{"S", ""});
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 1, "https://t.test", "T", "", 0));
  const auto rb = rec.StepSlot("P0", "K", true, 10, 50);
  CHECK(rb.size() == 1 &&
        rb[0].kind == PinReconcileActionKind::kRequestReadback);
  CHECK(rb[0].target == (PinLocation{"S", ""}));

  rec.UpdateHolderLocationIfPresent("P0", "K", 1, 10, 1, PinLocation{"T", ""},
                                    5);
  const auto up = rec.OnReadbackCompleted("P0", "K", true, 50, false,
                                          std::nullopt, true, 11, 51);
  CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
  CHECK(up[0].target == (PinLocation{"T", ""}));
}

// Empty-slot `BeginExternalOp(kCreate)` finishing with `kRejectedTombstone`
// under `!writable` must emit a single `kFlushWaiters(tombstoned=true)`.
void TestEmptySlotCreateTombstoneWhenNotWritableFlushesTombstoned() {
  PinReconciler rec;
  CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 10, 0,
                            "https://tb.test", false, PinLocation{"A", ""}));
  const auto fl = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 10,
                                   PinOpOutcome::kRejectedTombstone,
                                   std::nullopt, false, 11, 20);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(fl[0].tombstoned && fl[0].disk_known && !fl[0].disk_present);
  CHECK(rec.Empty());
}

// `RemoveSidebar` scoped by `profile_id` fences each profile independently
// without disturbing sibling profiles sharing the same `sidebar_id`.
void TestRemoveSidebarScopedByProfileFencesIndependently() {
  PinReconciler rec;
  rec.RegisterHolder("P", "K",
                     MakeHolder(1, 10, 100, "https://p.test", "S", "", 1));
  rec.RegisterHolder("Q", "K",
                     MakeHolder(1, 10, 100, "https://q.test", "S", "", 1));

  const auto fp = rec.RemoveSidebar(1, /*fence_read_epoch=*/5, "P");
  CHECK(fp.size() == 1 && fp[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(fp[0].profile_id == "P");
  CHECK(!rec.IsKeyManaged("P", "K"));
  CHECK(rec.IsKeyManaged("Q", "K"));

  const auto fq = rec.RemoveSidebar(1, /*fence_read_epoch=*/100, "Q");
  CHECK(fq.size() == 1 && fq[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(fq[0].profile_id == "Q");
  CHECK(rec.Empty());

  rec.RegisterHolder("P", "K",
                     MakeHolder(2, 20, 200, "https://p.test", "S", "", 2));
  CHECK(rec.OnReadbackCompleted("P", "K", false, 5, false, std::nullopt, true,
                                1, 10)
            .empty());
  const auto ok_p = rec.OnReadbackCompleted("P", "K", true, 6, true,
                                            PinLocation{"S", ""}, true, 2, 11);
  CHECK(ok_p.size() == 1 &&
        ok_p[0].kind == PinReconcileActionKind::kRequestReadback);

  rec.RegisterHolder("Q", "K",
                     MakeHolder(2, 20, 200, "https://q.test", "S", "", 2));
  CHECK(rec.OnReadbackCompleted("Q", "K", false, 100, false, std::nullopt, true,
                                3, 110)
            .empty());
  const auto ok_q = rec.OnReadbackCompleted("Q", "K", true, 101, true,
                                            PinLocation{"S", ""}, true, 4, 111);
  CHECK(ok_q.size() == 1 &&
        ok_q[0].kind == PinReconcileActionKind::kRequestReadback);
}

// Read-only match when `!writable` flushes instead of `kMarkVerify`, and valid
// tombstone readback branches cleanly on live holders vs empty slot.
void TestReadOnlyMatchWhenNotWritableAndValidTombstoneReadback() {
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://rw.test", "A", "", 1));
    const auto rb = rec.StepSlot("P0", "K", false, 0, 10);
    CHECK(rb.size() == 1 &&
          rb[0].kind == PinReconcileActionKind::kRequestReadback);
    const auto fl = rec.OnReadbackCompleted("P0", "K", true, 10, true,
                                            PinLocation{"A", ""}, false, 0, 11);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && fl[0].disk_present);
    CHECK(fl[0].target == (PinLocation{"A", ""}));
    CHECK(rec.Empty());
  }

  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K1",
                       MakeHolder(1, 10, 100, "https://t1.test", "A", "", 5));
    const auto rot = rec.OnReadbackCompleted("P0", "K1", true, 10, false,
                                             std::nullopt, false, 0, 11,
                                             /*disk_tombstoned=*/true);
    CHECK(rot.size() == 1 && rot[0].kind == PinReconcileActionKind::kRotatePinId);
    CHECK(rot[0].tombstoned && rot[0].target == (PinLocation{"A", ""}));

    rec.RecordFallbackSnapshot("P0", "K2", "https://t2.test",
                               PinLocation{"A", ""});
    const auto fl = rec.OnReadbackCompleted("P0", "K2", true, 12, false,
                                            std::nullopt, false, 0, 13,
                                            /*disk_tombstoned=*/true);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && !fl[0].disk_present && fl[0].tombstoned);
    CHECK(rec.Empty());
  }
}

// When a write completes and releases a slot while an older read is still
// queued, passing `fence_read_epoch` blocks that read after slot rebuild.
void TestWriteFinishesWithQueuedOldReadFencesAfterRebuild() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 100, "https://q.test", "A", "", 1));
  CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 10, 1,
                            "https://q.test", false, PinLocation{"A", ""}));
  CHECK(rec.RemoveHolder("P0", "K", 1, 10, 100, true, true, 11, 20).empty());
  // Write finishes while read epoch 15 is still queued.
  const auto fl = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 10,
                                   PinOpOutcome::kAlreadyExists,
                                   PinLocation{"B", ""}, true, 12, 21,
                                   /*fence_read_epoch=*/15);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(rec.Empty());

  rec.RegisterHolder("P0", "K",
                     MakeHolder(2, 20, 200, "https://q.test", "B", "", 2));
  CHECK(rec.OnReadbackCompleted("P0", "K", false, 15, false, std::nullopt, true,
                                13, 22)
            .empty());
  CHECK(rec.IsKeyManaged("P0", "K"));
}

// `RemoveSidebar` releases an idle slot that also recorded a fallback snapshot
// when its last holder is removed, while unrelated `RemoveSidebar` preserves
// pure snapshot-only slots.
void TestRemoveSidebarReleasesSnapshotHolderAndKeepsPureSnapshot() {
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://sn.test", "S", "", 1));
    rec.RecordFallbackSnapshot("P0", "K", "https://sn.test",
                               PinLocation{"S", ""});
    const auto fl = rec.RemoveSidebar(1, /*fence_read_epoch=*/5);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(!fl[0].disk_known && !fl[0].disk_present);
    CHECK(rec.Empty());
  }

  {
    PinReconciler rec;
    rec.RecordFallbackSnapshot("P0", "K", "https://sn.test",
                               PinLocation{"S", ""});
    CHECK(rec.RemoveSidebar(1).empty());
    CHECK(rec.IsKeyManaged("P0", "K"));
  }
}

// `ReplaceTabId` rejecting the last live holder against a removed `BindFloor`
// releases the resulting idle slot instead of leaving an orphan.
void TestReplaceTabIdRejectionReleasesIdleSlot() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 1, "https://rt.test", "S", "", 1));
  CHECK(rec.ReplaceTabId("P0", 1, 10, 11).empty());
  const auto fl = rec.ReplaceTabId("P0", 1, 11, 10, /*fence_read_epoch=*/7);
  CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(!fl[0].disk_known && !fl[0].disk_present);
  CHECK(rec.Empty());
}

// Canceled `kCreate` deletes on `kInserted`, keeps row on `kAlreadyExists`,
// and valid `kRejectedTombstone` branches on live holders vs empty slot.
void TestCanceledCreateInsertedAlreadyExistsAndValidTombstone() {
  // Canceled kCreate -> kInserted -> kRemove.
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://cc.test", "A", "", 1));
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 10, 1,
                              "https://cc.test", false, PinLocation{"A", ""}));
    CHECK(rec.RemoveHolder("P0", "K", 1, 10, 100, true, true, 11, 20).empty());
    const auto rm = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 10,
                                     PinOpOutcome::kInserted,
                                     PinLocation{"A", ""}, true, 12, 21);
    CHECK(rm.size() == 1 && rm[0].kind == PinReconcileActionKind::kRemove);
  }

  // Canceled kCreate -> kAlreadyExists -> keeps row via kFlushWaiters.
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://cc2.test", "A", "", 1));
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 20, 1,
                              "https://cc2.test", false, PinLocation{"A", ""}));
    CHECK(rec.RemoveHolder("P0", "K", 1, 10, 100, true, true, 21, 30).empty());
    const auto fl = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 20,
                                     PinOpOutcome::kAlreadyExists,
                                     PinLocation{"B", ""}, true, 22, 31);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && fl[0].disk_present);
    CHECK(fl[0].target == (PinLocation{"B", ""}));
    CHECK(rec.Empty());
  }

  // Valid kRejectedTombstone: live holder -> kRotatePinId; empty -> flush.
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K1",
                       MakeHolder(1, 10, 100, "https://t1.test", "A", "", 5));
    CHECK(rec.BeginExternalOp("P0", "K1", PinInflightOp::kCreate, 30, 5,
                              "https://t1.test", false, PinLocation{"A", ""}));
    const auto rot = rec.OnOpFinished("P0", "K1", PinInflightOp::kCreate, 30,
                                      PinOpOutcome::kRejectedTombstone,
                                      std::nullopt, true, 31, 40);
    CHECK(rot.size() == 1 && rot[0].kind == PinReconcileActionKind::kRotatePinId);
    CHECK(rot[0].tombstoned && rot[0].target == (PinLocation{"A", ""}));

    CHECK(rec.BeginExternalOp("P0", "K2", PinInflightOp::kCreate, 32, 0,
                              "https://t2.test", false, PinLocation{"A", ""}));
    const auto fl = rec.OnOpFinished("P0", "K2", PinInflightOp::kCreate, 32,
                                     PinOpOutcome::kRejectedTombstone,
                                     std::nullopt, true, 33, 41);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && !fl[0].disk_present && fl[0].tombstoned);
    CHECK(rec.Empty());
  }
}

// Non-readback slot terminations (`OnOpFinished`, `RemoveSidebar`) fence
// already-started external reads when `fence_read_epoch` is supplied.
void TestFenceReadEpochOnNonReadbackTermination() {
  // Canceled kCreate -> kAlreadyExists(B) with fence_read_epoch=10 -> flush ->
  // rebuild -> old read 10 rejected, new read 11 accepted.
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://f.test", "A", "", 1));
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 10, 1,
                              "https://f.test", false, PinLocation{"A", ""}));
    CHECK(rec.RemoveHolder("P0", "K", 1, 10, 100, true, true, 11, 20).empty());
    const auto fl = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 10,
                                     PinOpOutcome::kAlreadyExists,
                                     PinLocation{"B", ""}, true, 12, 21,
                                     /*fence_read_epoch=*/10);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && fl[0].disk_present);
    CHECK(fl[0].target == (PinLocation{"B", ""}));
    CHECK(rec.Empty());

    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 11, 101, "https://f.test", "B", "", 2));
    CHECK(rec.OnReadbackCompleted("P0", "K", false, 10, false, std::nullopt,
                                  true, 13, 22)
              .empty());
    CHECK(rec.IsKeyManaged("P0", "K"));
    const auto rb = rec.OnReadbackCompleted("P0", "K", true, 11, true,
                                            PinLocation{"B", ""}, true, 14, 23);
    CHECK(rb.size() == 1 &&
          rb[0].kind == PinReconcileActionKind::kRequestReadback);
  }

  // RemoveSidebar(..., fence_read_epoch=10) directly releases and fences read 10.
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://rs.test", "S", "", 1));
    const auto fl = rec.RemoveSidebar(1, /*fence_read_epoch=*/10);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(!fl[0].disk_known && !fl[0].disk_present);
    CHECK(rec.Empty());

    rec.RegisterHolder("P0", "K",
                       MakeHolder(2, 20, 200, "https://rs.test", "S", "", 2));
    CHECK(rec.OnReadbackCompleted("P0", "K", false, 10, false, std::nullopt,
                                  true, 15, 25)
              .empty());
    CHECK(rec.IsKeyManaged("P0", "K"));
    const auto rb = rec.OnReadbackCompleted("P0", "K", true, 11, true,
                                            PinLocation{"S", ""}, true, 16, 26);
    CHECK(rb.size() == 1 &&
          rb[0].kind == PinReconcileActionKind::kRequestReadback);
  }
}

// Normal-release key-level floor rejects late out-of-order read 10 after 11/12
// flushed, and inclusive `<=` comparison is safe at `0` and `UINT64_MAX`.
void TestReadbackFloorsNormalReleaseAndBoundaries() {
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://oo.test", "S", "", 1));
    const auto rb = rec.OnReadbackCompleted("P0", "K", true, 11, true,
                                            PinLocation{"S", ""}, true, 10, 12);
    CHECK(rb.size() == 1 &&
          rb[0].kind == PinReconcileActionKind::kRequestReadback);
    const auto fl = rec.OnReadbackCompleted("P0", "K", true, 12, true,
                                            PinLocation{"S", ""}, true, 11, 13);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && fl[0].disk_present);
    CHECK(rec.Empty());

    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 11, 101, "https://oo.test", "S", "", 2));
    CHECK(rec.OnReadbackCompleted("P0", "K", false, 10, false, std::nullopt,
                                  true, 12, 14)
              .empty());
    CHECK(rec.IsKeyManaged("P0", "K"));
  }

  {
    PinReconciler rec;
    rec.ClearPin("P0", "K0", 0);
    rec.RegisterHolder("P0", "K0",
                       MakeHolder(1, 1, 1, "https://z.test", "S", "", 1));
    CHECK(rec.OnReadbackCompleted("P0", "K0", false, 0, false, std::nullopt,
                                  true, 1, 1)
              .empty());
    CHECK(rec.IsKeyManaged("P0", "K0"));
    const auto ok1 = rec.OnReadbackCompleted("P0", "K0", true, 1, true,
                                             PinLocation{"S", ""}, true, 2, 2);
    CHECK(ok1.size() == 1 &&
          ok1[0].kind == PinReconcileActionKind::kRequestReadback);

    constexpr uint64_t kMax = (std::numeric_limits<uint64_t>::max)();
    rec.ClearProfile("P1", kMax);
    rec.RegisterHolder("P1", "KM",
                       MakeHolder(1, 2, 2, "https://m.test", "S", "", 1));
    CHECK(rec.OnReadbackCompleted("P1", "KM", false, kMax, false, std::nullopt,
                                  true, 1, kMax)
              .empty());
    CHECK(rec.IsKeyManaged("P1", "KM"));
  }
}

// `ClearProfile(P1, 20)` raises profile floor to 20, prunes subsumed child key
// floor `<= 20`, and preserves higher child key floor `> 20`.
void TestClearProfilePrunesSubsumedChildFloors() {
  PinReconciler rec;
  rec.ClearPin("P1", "K_SUB", 10);
  rec.ClearPin("P1", "K_HIGH", 25);
  rec.ClearProfile("P1", 20);

  rec.RegisterHolder("P1", "K_SUB",
                     MakeHolder(1, 1, 1, "https://sub.test", "S", "", 1));
  CHECK(rec.OnReadbackCompleted("P1", "K_SUB", false, 20, false, std::nullopt,
                                true, 1, 30)
            .empty());
  const auto sub_ok = rec.OnReadbackCompleted("P1", "K_SUB", true, 21, true,
                                              PinLocation{"S", ""}, true, 2, 31);
  CHECK(sub_ok.size() == 1 &&
        sub_ok[0].kind == PinReconcileActionKind::kRequestReadback);

  rec.RegisterHolder("P1", "K_HIGH",
                     MakeHolder(1, 2, 2, "https://hi.test", "S", "", 1));
  CHECK(rec.OnReadbackCompleted("P1", "K_HIGH", false, 25, false, std::nullopt,
                                true, 3, 32)
            .empty());
  const auto hi_ok = rec.OnReadbackCompleted("P1", "K_HIGH", true, 26, true,
                                             PinLocation{"S", ""}, true, 4, 33);
  CHECK(hi_ok.size() == 1 &&
        hi_ok[0].kind == PinReconcileActionKind::kRequestReadback);
}

// `StepSlot` with `desired.present && !disk_known` requests readback instead of
// blindly issuing `kUpsert(patch_location_only=false)`.
void TestUnknownDiskRequestsReadbackAndFlushesDiskKnown() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 100, "https://unk.test", "S", "", 1));
  const auto rb = rec.StepSlot("P0", "K", true, 10, 50);
  CHECK(rb.size() == 1 &&
        rb[0].kind == PinReconcileActionKind::kRequestReadback);
  CHECK(!rb[0].disk_known && !rb[0].disk_present);
  CHECK(rec.IsAwaitingReadback("P0", "K"));

  // Initial discovery readback sees row at B -> issues patch_location_only=true
  // without consuming external-divergence retry budget.
  const auto up = rec.OnReadbackCompleted("P0", "K", true, 50, true,
                                          PinLocation{"B", ""}, true, 11, 51);
  CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
  CHECK(up[0].patch_location_only && up[0].target == (PinLocation{"S", ""}));
}

// Same-gen URL update with `\v`/`\f` whitespace trim persists into
// `fallback_url` when the last holder exits with delete intent.
void TestUrlUpdateFallbackAndAsciiWhitespaceTrim() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 100, "https://v1.test", "S", "", 5));
  CHECK(rec.BlocksUnboundCreateForUrl("P0", "https://v1.test"));

  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 100, "\vhttps://v2.test\f", "S", "", 5));
  CHECK(rec.BlocksUnboundCreateForUrl("P0", "https://v2.test"));
  CHECK(!rec.BlocksUnboundCreateForUrl("P0", "https://v1.test"));

  const auto rm = rec.RemoveHolder("P0", "K", 1, 10, 100, true, true, 50, 100);
  CHECK(rm.size() == 1 && rm[0].kind == PinReconcileActionKind::kRemove);
  CHECK(rec.BlocksUnboundCreateForUrl("P0", "\vhttps://v2.test\f"));
  CHECK(!rec.BlocksUnboundCreateForUrl("P0", "https://v1.test"));
}

// `BeginExternalOp` requires `inflight_target` for writes, and
// `IsInflight(..., kNone)` always returns false.
void TestBeginExternalOpTargetAndIsInflightNone() {
  PinReconciler rec;
  CHECK(!rec.IsInflight("P0", "K", PinInflightOp::kNone));
  CHECK(!rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 1, 0,
                             "https://nt.test", false, std::nullopt));
  CHECK(!rec.BeginExternalOp("P0", "K", PinInflightOp::kUpsert, 1, 0,
                             "https://nt.test", false, std::nullopt));
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 1, 1, "https://nt.test", "S", "", 1));
  CHECK(!rec.IsInflight("P0", "K", PinInflightOp::kNone));
  CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 2, 1,
                            "https://nt.test", false, PinLocation{"S", ""}));
  CHECK(!rec.IsInflight("P0", "K", PinInflightOp::kNone));
  CHECK(rec.IsInflight("P0", "K", PinInflightOp::kCreate, 2));
}

// Contradictory tombstone receipts, wrong-target write receipts, and stale
// `op_gen` are handled strictly.
void TestContradictoryTombstoneWrongTargetAndStaleGen() {
  // Contradictory kRejectedTombstone with committed_loc -> kMarkVerify.
  {
    PinReconciler rec;
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 10, 5,
                              "https://tb.test", false, PinLocation{"S", ""}));
    // Stale op_gen is ignored and leaves slot in-flight.
    CHECK(rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 9,
                           PinOpOutcome::kInserted, PinLocation{"S", ""}, true,
                           11, 100)
              .empty());
    CHECK(rec.IsInflight("P0", "K", PinInflightOp::kCreate, 10));

    const auto bad = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 10,
                                      PinOpOutcome::kRejectedTombstone,
                                      PinLocation{"S", ""}, true, 11, 100);
    CHECK(bad.size() == 1 && bad[0].kind == PinReconcileActionKind::kMarkVerify);
    CHECK(bad[0].failed_move_seq == 5);
    CHECK(rec.Empty());
  }

  // Contradictory disk_tombstoned && !disk_present && disk_loc -> kMarkVerify.
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 1, 1, "https://tb2.test", "S", "", 1));
    const auto bad = rec.OnReadbackCompleted("P0", "K", true, 1, false,
                                             PinLocation{"S", ""}, true, 11,
                                             100, /*disk_tombstoned=*/true);
    CHECK(bad.size() == 1 && bad[0].kind == PinReconcileActionKind::kMarkVerify);
    CHECK(rec.Empty());
  }

  // Wrong-target kInserted receipt -> kMarkVerify with submitted move_seq.
  {
    PinReconciler rec;
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 20, 7,
                              "https://wt.test", false, PinLocation{"A", ""}));
    const auto bad = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 20,
                                      PinOpOutcome::kInserted,
                                      PinLocation{"B", ""}, true, 21, 100);
    CHECK(bad.size() == 1 && bad[0].kind == PinReconcileActionKind::kMarkVerify);
    CHECK(bad[0].failed_move_seq == 7);
    CHECK(rec.Empty());
  }
}

// Consecutive external divergence on unchanged desired state retries once and
// then fails closed to `kMarkVerify`.
void TestExternalDivergenceExhaustionEmitsMarkVerify() {
  PinReconciler rec;
  rec.RegisterHolder("P0", "K",
                     MakeHolder(1, 10, 100, "https://div.test", "A", "", 5));
  CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 10, 5,
                            "https://div.test", false, PinLocation{"A", ""}));
  const auto rb1 = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 10,
                                    PinOpOutcome::kInserted,
                                    PinLocation{"A", ""}, true, 11, 100);
  CHECK(rb1.size() == 1 &&
        rb1[0].kind == PinReconcileActionKind::kRequestReadback);

  // First external divergence -> automatic re-upsert retry #1.
  const auto retry = rec.OnReadbackCompleted("P0", "K", true, 100, true,
                                             PinLocation{"B", ""}, true, 12,
                                             101);
  CHECK(retry.size() == 1 && retry[0].kind == PinReconcileActionKind::kUpsert);
  const auto rb2 = rec.OnOpFinished("P0", "K", PinInflightOp::kUpsert, 12,
                                    PinOpOutcome::kUpdated,
                                    PinLocation{"A", ""}, true, 13, 102);
  CHECK(rb2.size() == 1 &&
        rb2[0].kind == PinReconcileActionKind::kRequestReadback);

  // Second external divergence -> retry budget exhausted -> kMarkVerify.
  const auto mv = rec.OnReadbackCompleted("P0", "K", true, 102, true,
                                          PinLocation{"B", ""}, true, 14, 103);
  CHECK(mv.size() == 1 && mv[0].kind == PinReconcileActionKind::kMarkVerify);
  CHECK(rec.Empty());
}

// Full `patch_location_only` flow and idle `!writable`/`next_gen==0` matching
// readback flow.
void TestFullPatchLocationOnlyAndIdleReadOnlyMatch() {
  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://pf.test", "A", "", 10));
    CHECK(rec.BeginExternalOp("P0", "K", PinInflightOp::kCreate, 50, 10,
                              "https://pf.test", false, PinLocation{"A", ""}));
    const auto up = rec.OnOpFinished("P0", "K", PinInflightOp::kCreate, 50,
                                     PinOpOutcome::kAlreadyExists,
                                     PinLocation{"B", ""}, true, 51, 200);
    CHECK(up.size() == 1 && up[0].kind == PinReconcileActionKind::kUpsert);
    CHECK(up[0].patch_location_only && up[0].target == (PinLocation{"A", ""}));
    const auto rb =
        rec.OnOpFinished("P0", "K", PinInflightOp::kUpsert, 51,
                         PinOpOutcome::kUpdated, PinLocation{"A", ""}, true, 52,
                         201);
    CHECK(rb.size() == 1 &&
          rb[0].kind == PinReconcileActionKind::kRequestReadback);
    const auto fl = rec.OnReadbackCompleted("P0", "K", true, 201, true,
                                            PinLocation{"A", ""}, true, 53, 202);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && fl[0].disk_present);
    CHECK(fl[0].target == (PinLocation{"A", ""}));
    CHECK(rec.Empty());
  }

  {
    PinReconciler rec;
    rec.RegisterHolder("P0", "K",
                       MakeHolder(1, 10, 100, "https://ro.test", "S", "F2", 8));
    const auto rb = rec.OnReadbackCompleted("P0", "K", true, 1, true,
                                            PinLocation{"S", "F2"}, false, 0,
                                            20);
    CHECK(rb.size() == 1 &&
          rb[0].kind == PinReconcileActionKind::kRequestReadback);
    const auto fl = rec.OnReadbackCompleted("P0", "K", true, 20, true,
                                            PinLocation{"S", "F2"}, false, 0,
                                            21);
    CHECK(fl.size() == 1 && fl[0].kind == PinReconcileActionKind::kFlushWaiters);
    CHECK(fl[0].disk_known && fl[0].disk_present);
    CHECK(fl[0].target == (PinLocation{"S", "F2"}));
    CHECK(rec.Empty());
  }
}

struct Rng {
  uint64_t state;
  explicit Rng(uint64_t seed) : state(seed ? seed : 1) {}
  uint64_t Next() {
    uint64_t x = state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state = x;
    return x;
  }
  std::size_t Range(std::size_t n) {
    return static_cast<std::size_t>(Next() % n);
  }
  bool Coin(std::size_t num, std::size_t den) { return Range(den) < num; }
};

struct QueuedOp {
  std::string pid;
  std::string id;
  PinInflightOp op = PinInflightOp::kNone;
  uint64_t op_gen = 0;
  PinLocation target;
};

struct QueuedRead {
  std::string pid;
  std::string id;
  uint64_t started_epoch = 0;
  bool disk_present = false;
  std::optional<PinLocation> disk_loc;
  bool disk_tombstoned = false;
};

// Pure action-driven convergence fuzz with strict `verify_allowed` (no broad
// `pending_rb_epoch` escape hatch) and independent end-state assertions.
void RunActionDrivenConvergenceFuzz(uint64_t base_seed, int runs) {
  const std::string profiles[2] = {"P0", "P1"};
  const std::string pins[2] = {"K1", "K2"};
  const std::string spaces[3] = {"S", "T", ""};
  const std::string folders[3] = {"", "F1", "F2"};
  const std::string urls[2] = {"https://f1.test", "https://f2.test"};

  for (int r = 0; r < runs; ++r) {
    Rng rng(base_seed + static_cast<uint64_t>(r));
    PinReconciler rec;
    uint64_t next_gen = 1;
    uint64_t epoch = 1;
    std::map<std::string, bool> writable = {{"P0", true}, {"P1", true}};
    std::map<std::pair<std::string, std::string>, std::optional<PinLocation>>
        disk;
    std::set<std::pair<std::string, std::string>> tombstoned_keys;
    std::map<std::pair<std::string, std::string>, uint64_t> pending_rb_epoch;
    std::map<std::pair<std::string, std::string>,
             std::map<std::pair<uintptr_t, int>, PinHolderState>>
        shadow_holders;
    std::set<std::pair<std::string, std::string>> shadow_delete_intent;
    std::set<std::pair<std::string, std::string>> shadow_live_uncertain;
    std::set<std::pair<std::string, std::string>> oracle_bypassed;
    std::map<std::string, uint64_t> shadow_fenced_prof;
    std::map<std::pair<std::string, std::string>, uint64_t> shadow_fenced_key;
    std::vector<QueuedOp> q_ops;
    std::vector<QueuedRead> q_reads;

    auto count_inflight = [&](const std::string& pid, const std::string& id) {
      std::size_t n = 0;
      for (const QueuedOp& q : q_ops) {
        if (q.pid == pid && q.id == id) {
          ++n;
        }
      }
      return n;
    };

    auto enqueue_read_snapshot = [&](const std::string& pid,
                                     const std::string& id,
                                     uint64_t req_epoch) {
      QueuedRead qr;
      qr.pid = pid;
      qr.id = id;
      qr.started_epoch = req_epoch;
      qr.disk_tombstoned = tombstoned_keys.contains({pid, id});
      auto dit = disk.find({pid, id});
      if (!qr.disk_tombstoned && dit != disk.end() && dit->second.has_value()) {
        qr.disk_present = true;
        qr.disk_loc = dit->second;
      }
      q_reads.push_back(std::move(qr));
    };

    auto max_read_epoch_for_key =
        [&](const std::string& pid,
            const std::string& id) -> std::optional<uint64_t> {
      std::optional<uint64_t> best;
      for (const QueuedRead& qr : q_reads) {
        if (qr.pid == pid && qr.id == id &&
            (!best.has_value() || qr.started_epoch > *best)) {
          best = qr.started_epoch;
        }
      }
      return best;
    };

    auto max_read_epoch_all = [&]() -> std::optional<uint64_t> {
      std::optional<uint64_t> best;
      for (const QueuedRead& qr : q_reads) {
        if (!best.has_value() || qr.started_epoch > *best) {
          best = qr.started_epoch;
        }
      }
      return best;
    };

    auto raise_key_fence = [&](const std::pair<std::string, std::string>& key,
                               std::optional<uint64_t> f) {
      if (f.has_value()) {
        auto it = shadow_fenced_key.find(key);
        if (it == shadow_fenced_key.end() || *f > it->second) {
          shadow_fenced_key[key] = *f;
        }
      }
    };

    auto dispatch = [&](const std::vector<PinReconcileAction>& acts,
                        bool from_readback,
                        uint64_t read_epoch,
                        bool obs_present,
                        const std::optional<PinLocation>& obs_loc,
                        bool verify_allowed,
                        std::optional<uint64_t> fence_ep = std::nullopt) {
      for (const PinReconcileAction& act : acts) {
        const std::pair<std::string, std::string> key{act.profile_id,
                                                      act.pin_id};
        if (act.kind == PinReconcileActionKind::kUpsert) {
          CHECK(!tombstoned_keys.contains(key));
          CHECK(count_inflight(act.profile_id, act.pin_id) == 0);
          pending_rb_epoch.erase(key);
          QueuedOp q;
          q.pid = act.profile_id;
          q.id = act.pin_id;
          q.op = PinInflightOp::kUpsert;
          q.op_gen = act.op_gen;
          q.target = act.target;
          q_ops.push_back(std::move(q));
        } else if (act.kind == PinReconcileActionKind::kRemove) {
          CHECK(count_inflight(act.profile_id, act.pin_id) == 0);
          pending_rb_epoch.erase(key);
          QueuedOp q;
          q.pid = act.profile_id;
          q.id = act.pin_id;
          q.op = PinInflightOp::kRemove;
          q.op_gen = act.op_gen;
          q_ops.push_back(std::move(q));
        } else if (act.kind == PinReconcileActionKind::kRequestReadback) {
          pending_rb_epoch[key] = act.required_readback_epoch;
          enqueue_read_snapshot(act.profile_id, act.pin_id,
                                act.required_readback_epoch);
        } else if (act.kind == PinReconcileActionKind::kFlushWaiters) {
          if (act.tombstoned && !shadow_live_uncertain.contains(key)) {
            CHECK(shadow_holders[key].empty());
          }
          if (pending_rb_epoch.contains(key)) {
            CHECK(from_readback);
            CHECK(read_epoch >= pending_rb_epoch[key]);
            CHECK(act.disk_known);
            CHECK(act.disk_present == obs_present);
            if (obs_present) {
              CHECK(obs_loc.has_value() && act.target == *obs_loc);
            }
            raise_key_fence(key, pending_rb_epoch[key]);
            pending_rb_epoch.erase(key);
          }
          if (from_readback) {
            raise_key_fence(key, read_epoch);
          }
          raise_key_fence(key, fence_ep);
          if (!oracle_bypassed.contains(key) && !tombstoned_keys.contains(key)) {
            const auto& holders = shadow_holders[key];
            if (!holders.empty()) {
              const PinHolderState* best = nullptr;
              for (const auto& [hk, hv] : holders) {
                if (!best || hv.move_seq > best->move_seq) {
                  best = &hv;
                }
              }
              CHECK(act.disk_known && act.disk_present);
              CHECK(act.target == best->location);
              CHECK(disk[key].has_value() && *disk[key] == best->location);
            } else if (shadow_delete_intent.contains(key)) {
              CHECK(act.disk_known && !act.disk_present);
              CHECK(!disk[key].has_value());
            }
          }
          shadow_holders.erase(key);
          shadow_delete_intent.erase(key);
          shadow_live_uncertain.erase(key);
          oracle_bypassed.erase(key);
        } else if (act.kind == PinReconcileActionKind::kRotatePinId) {
          CHECK(act.tombstoned && tombstoned_keys.contains(key));
          if (!shadow_live_uncertain.contains(key)) {
            CHECK(!shadow_holders[key].empty());
          }
          if (pending_rb_epoch.contains(key)) {
            raise_key_fence(key, pending_rb_epoch[key]);
          }
          if (from_readback) {
            raise_key_fence(key, read_epoch);
          }
          raise_key_fence(key, fence_ep);
          shadow_holders.erase(key);
          shadow_delete_intent.erase(key);
          shadow_live_uncertain.erase(key);
          oracle_bypassed.erase(key);
          pending_rb_epoch.erase(key);
        } else if (act.kind == PinReconcileActionKind::kMarkVerify) {
          CHECK(verify_allowed);
          if (pending_rb_epoch.contains(key)) {
            raise_key_fence(key, pending_rb_epoch[key]);
          }
          if (from_readback) {
            raise_key_fence(key, read_epoch);
          }
          raise_key_fence(key, fence_ep);
          shadow_holders.erase(key);
          shadow_delete_intent.erase(key);
          shadow_live_uncertain.erase(key);
          oracle_bypassed.erase(key);
          pending_rb_epoch.erase(key);
        }
      }
    };

    const int steps = 16 + static_cast<int>(rng.Range(16));
    for (int s = 0; s < steps; ++s) {
      const std::string& pid = profiles[rng.Range(2)];
      const std::string& id = pins[rng.Range(2)];
      const std::pair<std::string, std::string> key{pid, id};
      const std::size_t op = rng.Range(11);
      if (op == 0 && !tombstoned_keys.contains(key)) {
        const uintptr_t sb = 1 + rng.Range(2);
        const int tid = 1 + static_cast<int>(rng.Range(3));
        const uint64_t bgen = ++next_gen;
        const uint64_t mseq = rng.Coin(2, 3) ? ++next_gen : 0;
        const PinHolderState h = MakeHolder(
            sb, tid, bgen, urls[rng.Range(2)], spaces[rng.Range(3)],
            folders[rng.Range(3)], mseq);
        const bool was_managed = rec.IsKeyManaged(pid, id);
        rec.RegisterHolder(pid, id, h);
        shadow_holders[key][{sb, tid}] = h;
        shadow_delete_intent.erase(key);
        if (mseq == 0) {
          oracle_bypassed.insert(key);
        }
        if (!was_managed) {
          enqueue_read_snapshot(pid, id, ++epoch);
        }
      } else if (op == 1) {
        const uintptr_t sb = 1 + rng.Range(2);
        const int tid = 1 + static_cast<int>(rng.Range(3));
        const PinLocation loc{spaces[rng.Range(3)], folders[rng.Range(3)]};
        const uint64_t mseq = ++next_gen;
        rec.UpdateHolderLocationIfPresent(pid, id, sb, tid, 0, loc, mseq);
        auto hit = shadow_holders[key].find({sb, tid});
        if (hit != shadow_holders[key].end()) {
          hit->second.location = loc;
          hit->second.move_seq = mseq;
        }
      } else if (op == 2) {
        const uintptr_t sb = 1 + rng.Range(2);
        const int tid = 1 + static_cast<int>(rng.Range(3));
        const bool mark_del = rng.Coin(1, 2);
        const bool had = shadow_holders[key].erase({sb, tid}) > 0;
        if (had && mark_del && shadow_holders[key].empty()) {
          shadow_delete_intent.insert(key);
        }
        const auto rm_fence = max_read_epoch_for_key(pid, id);
        dispatch(rec.RemoveHolder(pid, id, sb, tid, 0, mark_del, writable[pid],
                                  ++next_gen, ++epoch, rm_fence),
                 false, 0, false, std::nullopt, !writable[pid], rm_fence);
      } else if (op == 3 && !tombstoned_keys.contains(key) &&
                 count_inflight(pid, id) == 0) {
        const uint64_t cgen = ++next_gen;
        const PinInflightOp ext_op =
            rng.Coin(1, 2) ? PinInflightOp::kCreate : PinInflightOp::kRemove;
        const PinLocation tgt{spaces[rng.Range(3)], folders[rng.Range(3)]};
        if (rec.BeginExternalOp(pid, id, ext_op, cgen,
                                ext_op == PinInflightOp::kCreate ? ++next_gen
                                                                 : 0,
                                urls[rng.Range(2)], rng.Coin(1, 2), tgt,
                                tgt.space_id)) {
          oracle_bypassed.insert(key);
          QueuedOp q;
          q.pid = pid;
          q.id = id;
          q.op = ext_op;
          q.op_gen = cgen;
          q.target = tgt;
          q_ops.push_back(std::move(q));
        }
      } else if (op == 4 && !q_ops.empty()) {
        const std::size_t idx = rng.Range(q_ops.size());
        QueuedOp q = std::move(q_ops[idx]);
        q_ops.erase(q_ops.begin() + static_cast<std::ptrdiff_t>(idx));
        PinOpOutcome out = PinOpOutcome::kFailed;
        std::optional<PinLocation> committed;
        if (rng.Coin(3, 4)) {
          if (q.op == PinInflightOp::kRemove) {
            out = PinOpOutcome::kRemoved;
            disk[{q.pid, q.id}] = std::nullopt;
          } else if (q.op == PinInflightOp::kCreate && rng.Coin(1, 6)) {
            out = PinOpOutcome::kRejectedTombstone;
            tombstoned_keys.insert({q.pid, q.id});
            disk[{q.pid, q.id}] = std::nullopt;
          } else if (q.op == PinInflightOp::kCreate && rng.Coin(1, 4)) {
            out = PinOpOutcome::kAlreadyExists;
            const PinLocation ex{spaces[rng.Range(3)], folders[rng.Range(3)]};
            disk[{q.pid, q.id}] = ex;
            committed = ex;
          } else {
            out = (q.op == PinInflightOp::kCreate) ? PinOpOutcome::kInserted
                                                   : PinOpOutcome::kUpdated;
            disk[{q.pid, q.id}] = q.target;
            committed = q.target;
          }
        }
        const bool was_inflight =
            rec.IsInflight(q.pid, q.id, q.op, q.op_gen);
        const bool verify_ok =
            (out == PinOpOutcome::kFailed) ||
            (!writable[q.pid] && out != PinOpOutcome::kRejectedTombstone);
        const auto op_fence = max_read_epoch_for_key(q.pid, q.id);
        const auto acts = rec.OnOpFinished(
            q.pid, q.id, q.op, q.op_gen, out, committed, writable[q.pid],
            ++next_gen, ++epoch, op_fence);
        if (was_inflight) {
          CHECK(acts.size() == 1);
          if (out == PinOpOutcome::kRejectedTombstone) {
            CHECK(acts[0].tombstoned);
          }
        }
        dispatch(acts, false, 0, false, std::nullopt, verify_ok, op_fence);
      } else if (op == 5 && !q_reads.empty()) {
        const std::size_t idx = rng.Range(q_reads.size());
        QueuedRead qr = std::move(q_reads[idx]);
        q_reads.erase(q_reads.begin() + static_cast<std::ptrdiff_t>(idx));
        const bool ok = rng.Coin(4, 5);
        const std::pair<std::string, std::string> rkey{qr.pid, qr.id};
        if (ok && !qr.disk_present && !qr.disk_loc.has_value() &&
            !qr.disk_tombstoned && !tombstoned_keys.contains(rkey) &&
            count_inflight(qr.pid, qr.id) == 0 && rng.Coin(1, 10)) {
          qr.disk_tombstoned = true;
        }
        bool read_only_match = false;
        if (ok && !qr.disk_tombstoned && !oracle_bypassed.contains(rkey)) {
          const auto& holders = shadow_holders[rkey];
          if (!holders.empty()) {
            const PinHolderState* best = nullptr;
            for (const auto& [hk, hv] : holders) {
              if (!best || hv.move_seq > best->move_seq) {
                best = &hv;
              }
            }
            read_only_match =
                qr.disk_present && qr.disk_loc == best->location;
          } else if (shadow_delete_intent.contains(rkey)) {
            read_only_match = !qr.disk_present;
          } else {
            read_only_match = true;
          }
        }
        const bool verify_ok =
            !ok || (!writable[qr.pid] && !qr.disk_tombstoned &&
                    !read_only_match);
        const bool fenced_prof =
            shadow_fenced_prof.contains(qr.pid) &&
            qr.started_epoch <= shadow_fenced_prof[qr.pid];
        const bool fenced_key =
            shadow_fenced_key.contains(rkey) &&
            qr.started_epoch <= shadow_fenced_key[rkey];
        const bool stale_req =
            rec.IsAwaitingReadback(qr.pid, qr.id) &&
            pending_rb_epoch.contains(rkey) &&
            qr.started_epoch < pending_rb_epoch[rkey];
        const bool expect_accepted =
            !fenced_prof && !fenced_key && !stale_req &&
            rec.IsKeyManaged(qr.pid, qr.id) && !rec.IsAnyInflight(qr.pid, qr.id);
        const auto rb_fence = max_read_epoch_for_key(qr.pid, qr.id);
        const auto acts = rec.OnReadbackCompleted(
            qr.pid, qr.id, ok, qr.started_epoch, qr.disk_present, qr.disk_loc,
            writable[qr.pid], ++next_gen, ++epoch, qr.disk_tombstoned,
            rb_fence);
        if (expect_accepted) {
          CHECK(acts.size() == 1);
        }
        if (ok && qr.disk_tombstoned && !acts.empty()) {
          tombstoned_keys.insert(rkey);
          CHECK(acts.size() == 1 && acts[0].tombstoned);
        }
        dispatch(acts, true, qr.started_epoch, qr.disk_present, qr.disk_loc,
                 verify_ok, rb_fence);
      } else if (op == 6) {
        writable[pid] = rng.Coin(3, 4);
      } else if (op == 7) {
        const uintptr_t sb = 1 + rng.Range(2);
        for (auto& [k, holders] : shadow_holders) {
          std::erase_if(holders,
                        [&](const auto& kv) { return kv.first.first == sb; });
        }
        const auto sb_fence = max_read_epoch_all();
        dispatch(rec.RemoveSidebar(sb, sb_fence), false, 0, false, std::nullopt,
                 false, sb_fence);
      } else if (op == 8) {
        if (rec.IsKeyManaged(pid, id)) {
          oracle_bypassed.insert(key);
          rec.RecordFallbackSnapshot(
              pid, id, urls[rng.Range(2)],
              PinLocation{spaces[rng.Range(3)], folders[rng.Range(3)]});
        }
      } else if (op == 9 && rng.Coin(1, 8)) {
        rec.ClearProfile(pid, epoch);
        uint64_t pf = epoch;
        for (const std::string& k : pins) {
          if (pending_rb_epoch.contains({pid, k}) &&
              pending_rb_epoch[{pid, k}] > pf) {
            pf = pending_rb_epoch[{pid, k}];
          }
        }
        if (!shadow_fenced_prof.contains(pid) || pf > shadow_fenced_prof[pid]) {
          shadow_fenced_prof[pid] = pf;
        }
        std::erase_if(q_ops, [&](const QueuedOp& q) { return q.pid == pid; });
        for (const std::string& k : pins) {
          pending_rb_epoch.erase({pid, k});
          shadow_holders.erase({pid, k});
          shadow_delete_intent.erase({pid, k});
          shadow_live_uncertain.erase({pid, k});
          oracle_bypassed.erase({pid, k});
        }
      } else if (op == 10) {
        const uintptr_t sb = 1 + rng.Range(2);
        const int old_tid = 1 + static_cast<int>(rng.Range(3));
        const int new_tid = 1 + static_cast<int>(rng.Range(3));
        if (old_tid != new_tid) {
          for (const std::string& k : pins) {
            const std::pair<std::string, std::string> rkey{pid, k};
            if (rec.IsKeyManaged(pid, k) &&
                shadow_holders[rkey].contains({sb, old_tid})) {
              shadow_live_uncertain.insert(rkey);
              oracle_bypassed.insert(rkey);
            }
          }
          const auto rt_fence = max_read_epoch_all();
          dispatch(rec.ReplaceTabId(pid, sb, old_tid, new_tid, rt_fence), false,
                   0, false, std::nullopt, false, rt_fence);
        }
      }
      for (const std::string& p : profiles) {
        for (const std::string& k : pins) {
          CHECK(count_inflight(p, k) <= 1);
        }
      }
    }

    // Pure action-driven drain: ONLY consumes already-emitted ops and reads.
    writable["P0"] = true;
    writable["P1"] = true;
    for (int guard = 0; guard < 128; ++guard) {
      if (!q_ops.empty()) {
        QueuedOp q = std::move(q_ops.front());
        q_ops.erase(q_ops.begin());
        if (q.op == PinInflightOp::kRemove) {
          disk[{q.pid, q.id}] = std::nullopt;
          dispatch(rec.OnOpFinished(q.pid, q.id, q.op, q.op_gen,
                                    PinOpOutcome::kRemoved, std::nullopt, true,
                                    ++next_gen, ++epoch,
                                    max_read_epoch_for_key(q.pid, q.id)),
                   false, 0, false, std::nullopt, false);
        } else {
          disk[{q.pid, q.id}] = q.target;
          dispatch(rec.OnOpFinished(
                       q.pid, q.id, q.op, q.op_gen,
                       q.op == PinInflightOp::kCreate ? PinOpOutcome::kInserted
                                                      : PinOpOutcome::kUpdated,
                       q.target, true, ++next_gen, ++epoch,
                       max_read_epoch_for_key(q.pid, q.id)),
                   false, 0, false, std::nullopt, false);
        }
      } else if (!q_reads.empty()) {
        QueuedRead qr = std::move(q_reads.front());
        q_reads.erase(q_reads.begin());
        dispatch(rec.OnReadbackCompleted(qr.pid, qr.id, true, qr.started_epoch,
                                         qr.disk_present, qr.disk_loc, true,
                                         ++next_gen, ++epoch,
                                         qr.disk_tombstoned,
                                         max_read_epoch_for_key(qr.pid, qr.id)),
                 true, qr.started_epoch, qr.disk_present, qr.disk_loc, false);
      } else {
        break;
      }
    }
    CHECK(pending_rb_epoch.empty());
    CHECK(q_ops.empty());
    CHECK(q_reads.empty());
    CHECK(rec.Empty());
    for (const auto& [k, holders] : shadow_holders) {
      CHECK(holders.empty());
    }
    CHECK(shadow_delete_intent.empty());
  }
}

void TestAbortKeyForExhaustedEpochIsolatesSiblingKeys() {
  PinReconciler rec;
  const PinLocation loc_a{"sp-a", ""};
  const PinLocation loc_b{"sp-b", ""};
  const PinHolderState h_a =
      MakeHolder(1, 10, 100, "https://a.example", "sp-a", "", 1);
  const PinHolderState h_b =
      MakeHolder(1, 11, 101, "https://b.example", "sp-b", "", 2);

  // Put (P, A) into awaiting-readback state and (P, B) into in-flight upsert.
  rec.RegisterHolder("P", "A", h_a);
  auto acts_a = rec.OnReadbackCompleted("P", "A", /*read_ok=*/true, 1,
                                        /*disk_present=*/true, loc_a,
                                        /*writable=*/true, /*next_op_gen=*/1,
                                        /*next_readback_epoch=*/10);
  CHECK(acts_a.size() == 1 &&
        acts_a[0].kind == PinReconcileActionKind::kRequestReadback);
  rec.RegisterHolder("P", "B", h_b);
  auto acts_b = rec.OnReadbackCompleted("P", "B", /*read_ok=*/true, 1, false,
                                        std::nullopt, /*writable=*/true,
                                        /*next_op_gen=*/2,
                                        /*next_readback_epoch=*/11);
  CHECK(acts_b.size() == 1 &&
        acts_b[0].kind == PinReconcileActionKind::kUpsert);
  CHECK(rec.IsKeyManaged("P", "A"));
  CHECK(rec.IsKeyManaged("P", "B"));

  // Aborting A for exhausted epoch releases only A with kMarkVerify and leaves
  // sibling B in the same profile intact.
  auto abort_a = rec.AbortKeyForExhaustedEpoch("P", "A");
  CHECK(abort_a.size() == 1);
  CHECK(abort_a[0].kind == PinReconcileActionKind::kMarkVerify);
  CHECK(abort_a[0].profile_id == "P");
  CHECK(abort_a[0].pin_id == "A");
  CHECK(abort_a[0].refresh_store);
  CHECK(abort_a[0].affected_holders.size() == 1);
  CHECK(abort_a[0].affected_holders[0].tab_id == 10);
  CHECK(!rec.IsKeyManaged("P", "A"));
  CHECK(rec.IsKeyManaged("P", "B"));

  // Re-registering a new-generation holder on A must still fence late readbacks
  // at UINT64_MAX without releasing the newly registered slot.
  rec.RegisterHolder(
      "P", "A", MakeHolder(1, 10, 200, "https://a.example", "sp-a", "", 3));
  auto late_a = rec.OnReadbackCompleted("P", "A", /*read_ok=*/true, UINT64_MAX,
                                        /*disk_present=*/true, loc_a,
                                        /*writable=*/true, /*next_op_gen=*/3,
                                        /*next_readback_epoch=*/12,
                                        /*disk_tombstoned=*/false);
  CHECK(late_a.empty());
  CHECK(rec.IsKeyManaged("P", "A"));

  // Sibling B still settles cleanly through write completion + readback.
  auto finish_b = rec.OnOpFinished("P", "B", PinInflightOp::kUpsert,
                                   /*op_gen=*/2, PinOpOutcome::kInserted, loc_b,
                                   /*writable=*/true, /*next_op_gen=*/4,
                                   /*next_readback_epoch=*/13);
  CHECK(finish_b.size() == 1);
  CHECK(finish_b[0].kind == PinReconcileActionKind::kRequestReadback);
  CHECK(finish_b[0].required_readback_epoch == 13);
  auto rb_b = rec.OnReadbackCompleted("P", "B", /*read_ok=*/true, 13,
                                      /*disk_present=*/true, loc_b,
                                      /*writable=*/true, /*next_op_gen=*/5,
                                      /*next_readback_epoch=*/14);
  CHECK(rb_b.size() == 1);
  CHECK(rb_b[0].kind == PinReconcileActionKind::kFlushWaiters);
  CHECK(rb_b[0].disk_known && rb_b[0].disk_present);
  CHECK(!rec.IsKeyManaged("P", "B"));

  // Missing key still emits kMarkVerify and fences future holders at UINT64_MAX.
  auto abort_missing = rec.AbortKeyForExhaustedEpoch("P", "missing");
  CHECK(abort_missing.size() == 1);
  CHECK(abort_missing[0].kind == PinReconcileActionKind::kMarkVerify);
  CHECK(abort_missing[0].refresh_store);
  CHECK(abort_missing[0].affected_holders.empty());
  rec.RegisterHolder(
      "P", "missing",
      MakeHolder(1, 12, 202, "https://m.example", "sp-m", "", 1));
  auto late_missing = rec.OnReadbackCompleted(
      "P", "missing", /*read_ok=*/true, UINT64_MAX, /*disk_present=*/true,
      PinLocation{"sp-m", ""}, /*writable=*/true, /*next_op_gen=*/6,
      /*next_readback_epoch=*/15, /*disk_tombstoned=*/false);
  CHECK(late_missing.empty());
  CHECK(rec.IsKeyManaged("P", "missing"));
}

}  // namespace

int main() {
  const auto t0 = std::chrono::steady_clock::now();
  TestRecoveryConsumesOldDeleteIntentBeforeUnload();
  TestAbsentReadbackWithoutDeleteIntentPreservesExternalRevive();
  TestAbsentReadbackAndDeleteOriginSpacePreservation();
  TestReplaceTabIdBindFloorAndConflictMerge();
  TestReplaceTabIdInPlacePreservesTieOrder();
  TestReplaceTabIdConflictWinnerPreservesIndexOrder();
  TestRegisterHolderRejectsZeroBindGenAndStaleCallbacks();
  TestReplaceTabIdRejectsInvalidIdsBeforeFloorWrite();
  TestNoOpCallsDoNotOverwriteFallbackUrl();
  TestFallbackSnapshotLocationUsedWhenMoveSeqZero();
  TestEmptySlotCreateTombstoneWhenNotWritableFlushesTombstoned();
  TestRemoveSidebarScopedByProfileFencesIndependently();
  TestReadOnlyMatchWhenNotWritableAndValidTombstoneReadback();
  TestWriteFinishesWithQueuedOldReadFencesAfterRebuild();
  TestOnReadbackCompletedFenceReadEpochBlocksLateRead();
  TestFallbackUrlUpdatedAcrossWinnerChangeAndRemovals();
  TestRemoveSidebarReleasesSnapshotHolderAndKeepsPureSnapshot();
  TestReplaceTabIdRejectionReleasesIdleSlot();
  TestCanceledCreateInsertedAlreadyExistsAndValidTombstone();
  TestFenceReadEpochOnNonReadbackTermination();
  TestReadbackFloorsNormalReleaseAndBoundaries();
  TestClearProfilePrunesSubsumedChildFloors();
  TestUnknownDiskRequestsReadbackAndFlushesDiskKnown();
  TestUrlUpdateFallbackAndAsciiWhitespaceTrim();
  TestBeginExternalOpTargetAndIsInflightNone();
  TestContradictoryTombstoneWrongTargetAndStaleGen();
  TestExternalDivergenceExhaustionEmitsMarkVerify();
  TestFullPatchLocationOnlyAndIdleReadOnlyMatch();
  TestAbortKeyForExhaustedEpochIsolatesSiblingKeys();
  constexpr uint64_t kSeed = 0x5A414E3242310009ULL;
  constexpr int kRuns = 10000;
  RunActionDrivenConvergenceFuzz(kSeed, kRuns);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
  std::printf("PIN_RECONCILER_TEST_OK seed=0x%llx runs=%d elapsed_ms=%lld\n",
              static_cast<unsigned long long>(kSeed), kRuns,
              static_cast<long long>(ms));
  return 0;
}
