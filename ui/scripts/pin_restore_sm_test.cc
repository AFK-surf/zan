// Standalone C++20 direct-drive unit tests for PinRestoreStateMachine (R9),
// combined with verbatim TabPlacement (zan_invar_sidebar.h:962-1013),
// PinReconciler, and MergePinLocation policies.
// Covers all 8 probe suites: Core 23 + A-L 21 + M-Z 15 + AA-AQ 19 + BA-BQ 26 +
// CA-CK + DA-DH + EA-EH.
// Compile:
//   clang++ -std=c++20 -Wall -Wextra -Werror -Wunsafe-buffer-usage \
//     -fsanitize=address,undefined -Iengine/overlay \
//     ui/scripts/pin_restore_sm_test.cc -o /tmp/pin_restore_sm_test

#include "chrome/browser/ui/zan/zan_pin_adapter_policy.h"
#include "chrome/browser/ui/zan/zan_pin_restore_sm.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;

void Check(bool cond, const char* expr, int line) {
  if (cond) {
    ++g_pass;
  } else {
    ++g_fail;
    std::cerr << "FAIL line " << line << ": " << expr << "\n";
  }
}

#define EXPECT_TRUE(x) Check(static_cast<bool>(x), #x, __LINE__)
#define EXPECT_FALSE(x) Check(!static_cast<bool>(x), "!(" #x ")", __LINE__)
#define EXPECT_EQ(a, b) Check((a) == (b), #a " == " #b, __LINE__)

using namespace zan;
using Kind = PeekDecisionKind;
using Act = RestoreActionKind;

// Verbatim value type from zan_invar_sidebar.h:962-1013.
struct TabPlacement {
  std::string space_id;
  std::string folder_id;
  std::string pinned_url = {};
  std::string essential_id = {};
  std::string reset_from_url = {};
  std::string pin_id = {};
  bool pin_synced = false;
  bool pin_removed = false;
  std::string pin_space = {};
  std::string pin_folder = {};
  uint64_t bind_gen = 0;
  uint64_t user_pin_intent_gen = 0;
  uint64_t loc_edit_gen = 0;
  uint64_t failed_create_store_ver = 0;
  uint64_t failed_create_loc_edit_gen = 0;
  std::string failed_create_pin_id = {};

  void AgreeWithPin() {
    pin_synced = true;
    pin_space = space_id;
    pin_folder = folder_id;
  }
  void ResetPinBindingKeepIntent(uint64_t next_gen, std::string new_id = {}) {
    pin_id = std::move(new_id);
    pin_synced = false;
    pin_space.clear();
    pin_folder.clear();
    failed_create_pin_id.clear();
    failed_create_store_ver = 0;
    failed_create_loc_edit_gen = 0;
    bind_gen = next_gen;
  }
  uint64_t ClearPinBinding(uint64_t next_gen, bool clear_folder = true) {
    pin_id.clear();
    pinned_url.clear();
    pin_space.clear();
    pin_folder.clear();
    if (clear_folder) folder_id.clear();
    pin_removed = false;
    pin_synced = false;
    user_pin_intent_gen = 0;
    failed_create_store_ver = 0;
    failed_create_loc_edit_gen = 0;
    failed_create_pin_id.clear();
    loc_edit_gen = next_gen;
    bind_gen = next_gen;
    return bind_gen;
  }
};

const RestoreTabKey kA{"P", 1};
const RestoreTabKey kB{"P", 2};
const RestoreTabKey kD{"P", 3};
const RestorePinKey kPinK{"P", "K"};
const std::string kUrl = "https://a.example/";

ExplicitUndoInput MakeUndo(uint64_t gen = 7) {
  ExplicitUndoInput u;
  u.orig_space_id = "S";
  u.orig_folder_id = "F";
  u.pin_id = "K";
  u.orig_pinned_url = kUrl;
  u.bind_gen = gen;
  u.cleared_bind_gen = gen + 1;
  return u;
}

PassiveImportInput MakePassive(uint64_t gen = 7) {
  PassiveImportInput p;
  p.orig_space_id = "S";
  p.orig_folder_id = "F";
  p.pin_id = "K";
  p.orig_pinned_url = kUrl;
  p.bind_gen = gen;
  p.cleared_bind_gen = gen + 1;
  return p;
}

ProfileReadContext ReadAt(uint64_t epoch) {
  ProfileReadContext c;
  c.profile_writable = true;
  c.read_complete = true;
  c.read_epoch = epoch;
  c.has_named_spaces = true;
  c.valid_space_ids = {"S", "T"};
  auto& l = c.live_tabs[1];
  l.exists = true;
  l.pinned = true;
  l.essential_empty = true;
  l.bind_gen = 7;
  l.pin_id = "K";
  l.sidebar_id = 1;
  l.cleared_bind_gen = 8;
  c.unpin_probes["K"] = {UnpinDiskState::kPresent, false, false, false, true};
  return c;
}

RestoreDecision PostImmediateDeferredUnpin(PinRestoreStateMachine& sm) {
  auto u = MakeUndo();
  u.profile_pins_ready = true;
  u.orig_space_deleted = true;
  auto d = sm.OnExplicitUndo(kA, u);
  EXPECT_EQ(d.action, Act::kPostDeferredUnpin);
  return d;
}

// --- Suite 1: Core 23 scenarios ---
void TestCore23() {
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    auto p = sm.PeekNextDecision("P", c);
    EXPECT_TRUE(p.has_value());
    EXPECT_EQ(p->token.kind, Kind::kStartUnpinRemove);
    EXPECT_TRUE(sm.CanStartDecision(*p, c));
    EXPECT_TRUE(sm.ConfirmExecutedOp(p->token));
    EXPECT_EQ(sm.unpins().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    c.live_tabs[2] = ReadAt(47).live_tabs.at(1);
    c.live_tabs[2].bind_gen = 9;
    auto p = sm.PeekNextDecision("P", c);
    EXPECT_TRUE(p.has_value());
    EXPECT_EQ(p->token.kind, Kind::kClearUnpinOnly);
    EXPECT_TRUE(sm.CanStartDecision(*p, c));
    EXPECT_TRUE(sm.ConfirmExecutedOp(p->token));
    EXPECT_EQ(sm.unpins().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    auto p = sm.PeekNextDecision("P", c);
    EXPECT_TRUE(p.has_value());
    c.unpin_probes["K"].busy = true;
    EXPECT_FALSE(sm.CanStartDecision(*p, c));
    EXPECT_EQ(sm.unpins().size(), 1u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto out = sm.OnFlushWaitersRemoveDone("P", "K", true, false, false, false, {{1, 8}}, 48);
    EXPECT_EQ(out.mark_pin_removed_tabs.size(), 0u);
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto out = sm.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {{1, 7}}, 48);
    EXPECT_TRUE(out.request_reread);
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = true;
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
    EXPECT_EQ(sm.restores().size(), 1u);
  }
  for (bool has_snap : {false, true}) {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    u.profile_pins_ready = true;
    u.orig_space_valid = true;
    u.has_revive_state = has_snap;
    u.external_tombstone = true;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kPostDeferredUnpin);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(48);
    c.live_tabs[1].has_live_pin = true;
    c.live_tabs[1].loc_edit_gen = 9;
    auto p = sm.PeekNextDecision("P", c);
    EXPECT_TRUE(p.has_value());
    EXPECT_EQ(p->restore.action, Act::kSeedUserMoveBaseline);
    auto m = MergePinLocation(true, "S", "F", "T", "", "S", "F");
    EXPECT_EQ(m.space_id, "T");
    EXPECT_TRUE(m.write_space);
  }
  {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    u.profile_pins_ready = true;
    u.orig_space_deleted = true;
    u.has_live_pin = true;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kKeepLive);
    u.pin_id.clear();
    u.has_live_pin = false;
    u.user_moved_unsynced = true;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kPostDeferredUnpin);
  }
  {
    std::set<RestoreSpaceKey> ds;
    ds.insert({std::string(), "S"});
    EXPECT_TRUE(IsRestoreSpaceDeleted(ds, "", "S"));
    EXPECT_TRUE(IsRestoreSpaceDeleted(ds, "Default", "S"));
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(48);
    c.profile_writable = false;
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
    EXPECT_EQ(sm.restores().size(), 1u);
  }
  {
    PinRestoreStateMachine sm;
    PostImmediateDeferredUnpin(sm);
    auto tk = sm.BeginTabHandOff(kA, 1, 8);
    EXPECT_TRUE(tk.has_value());
    EXPECT_FALSE(sm.OnDeferredUnpinTaskFired(kA, 8, 8, 8, 8, true, true, false));
    auto res = sm.CompleteTabHandOff(*tk, kB, 2);
    EXPECT_TRUE(res.installed);
    EXPECT_TRUE(res.need_reschedule_deferred_unpin);
    EXPECT_TRUE(sm.OnDeferredUnpinTaskFired(kB, 8, 8, 8, 8, true, true, false));
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    sm.OnUserExplicitUnpin(kA, "J", 1, 3, kUrl);
    EXPECT_EQ(sm.restores().size(), 1u);
    EXPECT_EQ(sm.unpins().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto f1 = sm.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {{1, 7}}, 48);
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto f2 = sm.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {{1, 7}}, 48);
    EXPECT_TRUE(f1.request_reread);
    EXPECT_FALSE(f2.request_reread);
  }
}

// --- Suite 2: Probes A through L ---
void TestProbesAThroughL() {
  {
    PinRestoreStateMachine sm;
    auto d = PostImmediateDeferredUnpin(sm);
    TabPlacement pl;
    pl.pin_id = "K";
    pl.bind_gen = 7;
    pl.ClearPinBinding(d.expected_bind_gen);
    EXPECT_EQ(pl.loc_edit_gen, 8u);
    EXPECT_TRUE(sm.OnDeferredUnpinTaskFired(kA, 8, 8, pl.bind_gen, pl.loc_edit_gen, true, true, false));
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto f1 = sm.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {{1, 7}}, 48);
    EXPECT_TRUE(f1.request_reread);
    EXPECT_EQ(sm.FindPendingRestore(kA)->min_read_epoch, 48u);
    EXPECT_FALSE(sm.PeekNextDecision("P", ReadAt(47)).has_value());
    auto u = MakeUndo(7);
    u.profile_pins_ready = u.has_revive_state = u.orig_space_valid = true;
    u.current_read_epoch = 47;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kDefer);
    auto f2 = sm.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {{1, 7}}, 48);
    EXPECT_EQ(f2.mark_pin_removed_tabs.size(), 0u);
    EXPECT_EQ(sm.restores().size(), 1u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    EXPECT_TRUE(sm.OnPinKeySettled("P", "K", 48));
    auto c47 = ReadAt(47);
    c47.live_tabs.clear();
    c47.unpin_probes["K"].disk_state = UnpinDiskState::kConfirmedAbsent;
    EXPECT_FALSE(sm.PeekNextDecision("P", c47).has_value());
    EXPECT_EQ(sm.unpins().size(), 1u);
    auto c48 = ReadAt(48);
    c48.live_tabs.clear();
    EXPECT_TRUE(sm.PeekNextDecision("P", c48).has_value());
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    sm.OnExplicitUndo(kB, MakeUndo(9));
    auto c = ReadAt(47);
    c.live_tabs.clear();
    c.missing_tab_means_closed = true;
    auto p = sm.PeekNextDecision("P", c);
    EXPECT_TRUE(p.has_value());
    EXPECT_EQ(p->token.kind, Kind::kStartUnpinRemove);
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    PostImmediateDeferredUnpin(sm);
    EXPECT_FALSE(sm.OnUserExplicitPin(kA, "K", 3, 1, kUrl).has_value());
    EXPECT_EQ(sm.restores().size(), 1u);
    sm.OnUserExplicitUnpin(kA, "K", 1, 11, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    EXPECT_TRUE(sm.PeekNextDecision("P", c).has_value());
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->origin_bind_gen, 11u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    sm.OnExplicitUndo(kB, MakeUndo(11));
    auto tk = sm.BeginTabHandOff(kA, 1, 7);
    EXPECT_TRUE(tk.has_value());
    EXPECT_FALSE(sm.CompleteTabHandOff(*tk, kB, 2).installed);
    EXPECT_EQ(sm.FindPendingRestore(kB)->bind_gen, 11u);
  }
  {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    u.pin_id.clear();
    u.profile_pins_ready = u.orig_space_valid = u.legacy_tombstoned = true;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kPostDeferredUnpin);
    PinRestoreStateMachine sm2;
    sm2.OnExplicitUndo(kA, MakeUndo(7));
    auto p = MakePassive(8);
    p.pin_id = "L";
    p.profile_pins_ready = p.has_live_pin = true;
    EXPECT_EQ(sm2.OnPassiveImport(kA, p).action, Act::kKeepLive);
    EXPECT_EQ(sm2.restores().size(), 0u);
  }
}

// --- Suite 3: Probes M through Z ---
void TestProbesMThroughZ() {
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    auto old = sm.PeekNextDecision("P", c).value();
    sm.OnExplicitUndo(kB, MakeUndo(9));
    c.live_tabs[2] = ReadAt(47).live_tabs.at(1);
    c.live_tabs[2].sidebar_id = 2;
    c.live_tabs[2].bind_gen = 9;
    auto now = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(now.token.kind, Kind::kClearUnpinOnly);
    EXPECT_FALSE(sm.CanStartDecision(old, c));
  }
  {
    PinRestoreStateMachine sm;
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = true;
    sm.OnPassiveImport(kA, MakePassive(7));
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(p.restore.action, Act::kKeepLive);
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto q = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(q.restore.action, Act::kReviveSnapshot);
    EXPECT_TRUE(p.token != q.token);
    EXPECT_FALSE(sm.CanStartDecision(p, c));
    EXPECT_FALSE(sm.ConfirmExecutedOp(p.token));
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = true;
    auto old = sm.PeekNextDecision("P", c).value();
    c.live_tabs[1].loc_edit_gen = 10;
    EXPECT_FALSE(sm.CanStartDecision(old, c));
    auto now = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(now.restore.action, Act::kKeepLive);
    EXPECT_TRUE(old.token != now.token);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto f1 = sm.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {{1, 7}}, 48);
    auto f2 = sm.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {{1, 7}}, 49);
    EXPECT_TRUE(f1.request_reread);
    EXPECT_TRUE(f2.request_reread);
    EXPECT_EQ(sm.FindPendingRestore(kA)->min_read_epoch, 49u);
    EXPECT_FALSE(sm.PeekNextDecision("P", ReadAt(48)).has_value());

    PinRestoreStateMachine sm2;
    sm2.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    sm2.OnPinKeySettled("P", "K", 48);
    sm2.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    EXPECT_EQ(sm2.FindPendingUnpin(kPinK)->min_read_epoch, 48u);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    c.unpin_probes["K"].disk_state = UnpinDiskState::kConfirmedAbsent;
    sm2.PeekNextDecision("P", c);
    EXPECT_EQ(sm2.unpins().size(), 1u);

    PinRestoreStateMachine sm3;
    auto p = MakePassive(7);
    sm3.OnPassiveImport(kA, p);
    sm3.OnMigrationEnded("P", 48);
    p.profile_pins_ready = p.disk_tombstoned = true;
    p.current_read_epoch = 47;
    EXPECT_EQ(sm3.OnPassiveImport(kA, p).action, Act::kDefer);

    PinRestoreStateMachine sm4;
    sm4.OnPassiveImport(kA, MakePassive(7));
    sm4.OnPinKeySettled("P", "K", 48);
    auto u = MakeUndo(7);
    u.profile_pins_ready = u.has_revive_state = u.orig_space_valid = true;
    u.current_read_epoch = 47;
    EXPECT_EQ(sm4.OnExplicitUndo(kA, u).action, Act::kDefer);
  }
  {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    u.profile_pins_ready = u.has_revive_state = u.orig_space_valid = u.legacy_tombstoned = true;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kReviveSnapshot);

    PinRestoreStateMachine sm2;
    sm2.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto u2 = MakeUndo(9);
    u2.min_read_epoch = 48;
    sm2.OnExplicitUndo(kB, u2);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    c.live_tabs[2].exists = false;
    auto p = sm2.PeekNextDecision("P", c).value();
    EXPECT_EQ(p.token.kind, Kind::kStartUnpinRemove);
    EXPECT_TRUE(sm2.CanStartDecision(p, c));
    EXPECT_TRUE(sm2.ConfirmExecutedOp(p.token));
    EXPECT_EQ(sm2.unpins().size(), 0u);

    PinRestoreStateMachine sm3;
    sm3.OnExplicitUndo(kA, MakeUndo(7));
    auto tk = sm3.BeginTabHandOff(kA, 1, 7).value();
    sm3.OnProfileDeleted("P");
    EXPECT_FALSE(sm3.CompleteTabHandOff(tk, kB, 2).installed);

    PinRestoreStateMachine sm4;
    sm4.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto tk4 = sm4.BeginTabHandOff(kA, 1, 7).value();
    EXPECT_TRUE(sm4.CompleteTabHandOff(tk4, kA, 2).installed);
    EXPECT_EQ(sm4.OnUserExplicitPin(kA, "", 9, 2, kUrl), std::optional<std::string>("K"));
    auto c4 = ReadAt(48);
    c4.live_tabs.clear();
    EXPECT_FALSE(sm4.PeekNextDecision("P", c4).has_value());

    PinRestoreStateMachine sm5;
    sm5.OnExplicitUndo(kA, MakeUndo(7));
    auto c5 = ReadAt(48);
    c5.live_tabs[1].disk_tombstoned = true;
    auto p5 = sm5.PeekNextDecision("P", c5).value();
    TabPlacement pl;
    pl.bind_gen = 7;
    pl.pin_id = "K";
    EXPECT_TRUE(sm5.CanStartDecision(p5, c5));
    pl.ClearPinBinding(8);
    EXPECT_TRUE(sm5.CompleteDeferredClear(p5.token, pl.bind_gen, pl.loc_edit_gen));
    EXPECT_TRUE(sm5.OnDeferredUnpinTaskFired(kA, 8, 8, pl.bind_gen, pl.loc_edit_gen, true, true, false));

    PinRestoreStateMachine sm6;
    sm6.OnExplicitUndo(kA, MakeUndo(7));
    auto fx = sm6.OnFlushWaitersRemoveDone("P", "K", true, false, true, false, {}, 48);
    EXPECT_TRUE(fx.request_reread);
    auto cx = ReadAt(47);
    cx.live_tabs[1].has_revive_state = true;
    EXPECT_FALSE(sm6.PeekNextDecision("P", cx).has_value());

    PinRestoreStateMachine sm7;
    sm7.OnExplicitUndo(kA, MakeUndo(7));
    auto tk7 = sm7.BeginTabHandOff(kA, 1, 7).value();
    EXPECT_TRUE(sm7.OnMigrationEnded("P", 48));
    auto t7 = sm7.CompleteTabHandOff(tk7, kA, 2);
    EXPECT_TRUE(t7.installed);
    EXPECT_TRUE(t7.need_reread);
    auto cy = ReadAt(47);
    cy.live_tabs[1].has_revive_state = true;
    EXPECT_FALSE(sm7.PeekNextDecision("P", cy).has_value());

    PinRestoreStateMachine sm8;
    auto uz = MakeUndo(7);
    uz.pin_id.clear();
    uz.verify_pending = uz.profile_pins_ready = uz.orig_space_valid = true;
    EXPECT_EQ(sm8.OnExplicitUndo(kA, uz).action, Act::kDefer);
    auto cz = ReadAt(48);
    cz.live_tabs[1].pin_id.clear();
    cz.live_tabs[1].verify_pending = true;
    EXPECT_FALSE(sm8.PeekNextDecision("P", cz).has_value());
  }
}

// --- Suite 4: Probes AA through AQ ---
void TestProbesAAThroughAQ() {
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = true;
    auto p = sm.PeekNextDecision("P", c).value();
    c.live_tabs[1].loc_edit_gen = 10;
    EXPECT_FALSE(sm.CanStartDecision(p, c));
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = true;
    auto p = sm.PeekNextDecision("P", c).value();
    c.read_epoch = 48;
    c.live_tabs[1].has_revive_state = false;
    c.live_tabs[1].external_tombstone = true;
    auto fresh = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(fresh.restore.action, Act::kPostDeferredUnpin);
    EXPECT_TRUE(p.token != fresh.token);
    EXPECT_FALSE(sm.CanStartDecision(p, c));
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    auto p = sm.PeekNextDecision("P", c).value();
    c.unpin_probes["K"].other_window_holds_pin = true;
    PinReconciler r;
    const bool ok = sm.CanStartDecision(p, c);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(ok && r.BeginExternalOp("P", "K", PinInflightOp::kRemove, 12));
  }
  for (bool ready : {true, false}) {
    PinRestoreStateMachine sm;
    auto d = PostImmediateDeferredUnpin(sm);
    TabPlacement pl;
    pl.pin_id = "K";
    pl.pinned_url = kUrl;
    pl.bind_gen = 7;
    pl.ClearPinBinding(d.expected_bind_gen);
    PassiveImportInput p;
    p.bind_gen = pl.bind_gen;
    p.loc_edit_gen = pl.loc_edit_gen;
    p.profile_pins_ready = ready;
    p.orig_pinned_url = ready ? pl.pinned_url : kUrl;
    EXPECT_EQ(sm.OnPassiveImport(kA, p).action, Act::kNone);
    EXPECT_TRUE(sm.OnDeferredUnpinTaskFired(kA, 8, 8, pl.bind_gen, pl.loc_edit_gen, true, true, false));
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(47);
    c.live_tabs[1].disk_tombstoned = true;
    auto p = sm.PeekNextDecision("P", c).value();
    TabPlacement pl;
    pl.pin_id = "K";
    pl.bind_gen = 7;
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    pl.ClearPinBinding(8);
    sm.OnExplicitUndo({"Q", 8}, MakeUndo(11));
    EXPECT_TRUE(sm.CompleteDeferredClear(p.token, pl.bind_gen, pl.loc_edit_gen));
    EXPECT_TRUE(sm.OnDeferredUnpinTaskFired(kA, 8, 8, pl.bind_gen, pl.loc_edit_gen, true, true, false));
  }
  {
    PinRestoreStateMachine sm;
    auto c = ReadAt(47);
    sm.OnExplicitUndo(kA, MakeUndo(7));
    sm.OnExplicitUndo({"Q", 8}, MakeUndo(11));
    auto p = sm.PeekNextDecision("P", c).value();
    for (int i = 0; i < 3; ++i) sm.OnExplicitUndo({"Q", 8}, MakeUndo(11));
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    EXPECT_TRUE(sm.ConfirmExecutedOp(p.token));
    EXPECT_EQ(sm.FindPendingRestore(kA), nullptr);
  }
  {
    PinRestoreStateMachine sm;
    TabPlacement pl;
    pl.pin_id = "K";
    pl.bind_gen = 7;
    pl.pinned_url = kUrl;
    sm.OnUserExplicitUnpin(kA, pl.pin_id, 1, pl.bind_gen, pl.pinned_url);
    pl.ClearPinBinding(8);
    auto tk = sm.BeginTabHandOff(kA, 1, pl.bind_gen).value();
    EXPECT_TRUE(sm.CompleteTabHandOff(tk, kA, 2).installed);
    EXPECT_EQ(sm.OnUserExplicitPin(kA, "", 9, 2, kUrl), std::optional<std::string>("K"));
    auto c = ReadAt(48);
    c.live_tabs.clear();
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto tk = sm.BeginTabHandOff(kA, 1, 7).value();
    EXPECT_TRUE(sm.CancelTabHandOff(tk).installed);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->origin_sidebar, 1u);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->current_sidebar, 1u);
    EXPECT_FALSE(sm.OnUserExplicitPin(kA, "", 9, 3, kUrl).has_value());
    EXPECT_EQ(sm.OnUserExplicitPin(kA, "", 9, 1, kUrl), std::optional<std::string>("K"));
  }
  {
    PinRestoreStateMachine sm;
    sm.OnMigrationEnded("P", 48);
    auto u = MakeUndo(7);
    u.profile_pins_ready = u.has_revive_state = u.orig_space_valid = true;
    u.current_read_epoch = 47;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kDefer);
    sm.OnUserExplicitUnpin(kB, "K", 1, 7, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    c.unpin_probes["K"].disk_state = UnpinDiskState::kConfirmedAbsent;
    sm.PeekNextDecision("P", c);
    EXPECT_EQ(sm.unpins().size(), 1u);
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto tk = sm.BeginTabHandOff(kA, 1, 7).value();
    EXPECT_TRUE(sm.OnPinKeySettled("P", "K", 48));
    auto res = sm.CompleteTabHandOff(tk, kA, 2);
    EXPECT_TRUE(res.installed);
    EXPECT_TRUE(res.need_reread);
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = true;
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
  }
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto f = sm.OnFlushWaitersRemoveDone("P", "K", true, false, false, true, {}, 48);
    EXPECT_TRUE(f.request_reread);
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = true;
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
  }
  for (bool managed : {true, false}) {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    u.pin_id.clear();
    u.profile_pins_ready = u.orig_space_valid = true;
    u.pin_managed = managed;
    u.remove_in_flight = !managed;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kDefer);
    auto c = ReadAt(48);
    c.live_tabs[1].pin_id.clear();
    c.live_tabs[1].pin_managed = managed;
    c.live_tabs[1].remove_in_flight = !managed;
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    auto old = sm.PeekNextDecision("P", c).value();
    auto p = MakePassive(9);
    p.profile_pins_ready = p.has_live_pin = true;
    EXPECT_EQ(sm.OnPassiveImport(kB, p).action, Act::kKeepLive);
    c.live_tabs[2] = ReadAt(47).live_tabs.at(1);
    c.live_tabs[2].sidebar_id = 2;
    c.live_tabs[2].bind_gen = 9;
    EXPECT_FALSE(sm.CanStartDecision(old, c));
  }
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    sm.OnExplicitUndo(kB, MakeUndo(9));
    auto tk = sm.BeginTabHandOff(kB, 2, 9).value();
    auto c = ReadAt(47);
    c.live_tabs.clear();
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
    EXPECT_TRUE(sm.CompleteTabHandOff(tk, kB, 2).installed);
  }
  {
    // AP: per-context active_profile_id switch rejects CanStartDecision, allows ConfirmExecutedOp
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(47);
    c.active_profile_id = "P";
    auto p = sm.PeekNextDecision("P", c).value();
    c.active_profile_id = "Q";
    EXPECT_FALSE(sm.CanStartDecision(p, c));
    EXPECT_TRUE(sm.ConfirmExecutedOp(p.token));
  }
  {
    PinRestoreStateMachine sm;
    auto c = ReadAt(47);
    auto u = MakeUndo(7);
    sm.OnExplicitUndo(kA, u);
    c.live_tabs[1].loc_edit_gen = 9;
    c.live_tabs[1].has_live_pin = true;
    EXPECT_EQ(sm.PeekNextDecision("P", c)->restore.action, Act::kSeedUserMoveBaseline);
    u.init_loc_edit_gen = 9;
    u.live_loc_edit_gen = 9;
    sm.OnExplicitUndo(kA, u);
    EXPECT_EQ(sm.PeekNextDecision("P", c)->restore.action, Act::kSeedUserMoveBaseline);
  }
}

// --- Suite 5: Probes BA through BQ (R6 6-point contract) ---
void TestProbesBAThroughBQ() {
  // BA modes 0..4: CheckNonOriginHolders uses (current_sidebar, current_tab_id, origin_bind_gen)
  for (int mode : {0, 1, 2, 3, 4}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(48);
    if (mode != 0) {
      auto t = sm.BeginTabHandOff(kA, 1, 7).value();
      EXPECT_TRUE(sm.CompleteTabHandOff(t, mode == 1 ? kA : kB, 2).installed);
      auto lv = c.live_tabs.at(1);
      c.live_tabs.clear();
      lv.sidebar_id = 2;
      if (mode == 3) lv.bind_gen = 9;
      if (mode != 4) c.live_tabs[mode == 1 ? 1 : 2] = lv;
    }
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    if (mode == 3) {
      EXPECT_EQ(p.token.kind, Kind::kClearUnpinOnly);
    } else {
      EXPECT_EQ(p.token.kind, Kind::kStartUnpinRemove);
    }
  }
  // BP: original tuple still visible after move -> protected (kClearUnpinOnly, NOT remove!)
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto t = sm.BeginTabHandOff(kA, 1, 8).value();
    EXPECT_TRUE(sm.CompleteTabHandOff(t, kB, 2).installed);
    auto c = ReadAt(48);
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(p.token.kind, Kind::kClearUnpinOnly);
  }
  // BB & BC: 2-phase atomic CompleteTabHandOff leaves source + ticket intact on collision
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto u = MakeUndo(8);
    u.pin_id = "L";
    sm.OnExplicitUndo(kA, u);
    auto dst = MakeUndo(11);
    dst.pin_id = "J";
    sm.OnExplicitUndo(kB, dst);
    auto t = sm.BeginTabHandOff(kA, 1, 8).value();
    EXPECT_TRUE(t.has_restore && t.has_unpin);
    EXPECT_FALSE(sm.CompleteTabHandOff(t, kB, 2).installed);
    EXPECT_TRUE(sm.FindPendingRestore(kA) != nullptr);
    EXPECT_EQ(sm.FindPendingRestore(kB)->pin_id, "J");
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->current_tab_id, 1);
    EXPECT_TRUE(sm.CancelTabHandOff(t).installed);
    EXPECT_EQ(sm.FindPendingRestore(kA)->handoff_ticket_id, 0u);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->handoff_ticket_id, 0u);

    PinRestoreStateMachine z;
    z.OnExplicitUndo(kA, u);
    z.OnExplicitUndo(kB, dst);
    auto tz = z.BeginTabHandOff(kA, 1, 8).value();
    EXPECT_FALSE(z.CompleteTabHandOff(tz, kB, 2).installed);
    EXPECT_TRUE(z.CancelTabHandOff(tz).installed);
    EXPECT_TRUE(z.FindPendingRestore(kA) != nullptr);
  }
  // BD: OnTabReplaced during handoff keeps entry_id & ticket valid for Complete/Cancel
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto t = sm.BeginTabHandOff(kA, 1, 7).value();
    auto rep = sm.OnTabReplaced("P", 1, 2);
    EXPECT_TRUE(rep.moved_restore);
    EXPECT_TRUE(sm.CompleteTabHandOff(t, kB, 2).installed);
    EXPECT_EQ(sm.FindPendingRestore(kB)->handoff_ticket_id, 0u);
    auto c = ReadAt(48);
    c.live_tabs[2] = c.live_tabs.at(1);
    c.live_tabs.erase(1);
    EXPECT_TRUE(sm.PeekNextDecision("P", c).has_value());
    EXPECT_TRUE(sm.BeginTabHandOff(kB, 2, 7).has_value());
  }
  // BE: Exact unpin replay during handoff is no-op (keeps ticket, blocks remove, complete & reuse succeed)
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto t = sm.BeginTabHandOff(kA, 1, 8).value();
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(48);
    c.live_tabs.clear();
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
    EXPECT_TRUE(sm.CompleteTabHandOff(t, kB, 2).installed);
    EXPECT_TRUE(sm.OnUserExplicitPin(kB, "", 9, 2, kUrl).has_value());
  }
  // BF modes 0..5: current_bind_gen monotonicity
  for (int mode : {0, 1, 2, 3, 4, 5}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto t = sm.BeginTabHandOff(kA, 1, 10).value();
    EXPECT_TRUE(sm.CompleteTabHandOff(t, kB, 2).installed);
    if (mode == 0) sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    if (mode == 1) sm.OnUserExplicitUnpin(kA, "K", 1, 8, kUrl);
    if (mode == 2 || mode == 3) sm.OnUserExplicitPin(kB, mode == 2 ? "" : "K", 8, 2, kUrl);
    if (mode == 4) sm.OnUserExplicitPin(kB, "", 11, 2, kUrl);
    const bool stale_ho = (mode == 5) && sm.BeginTabHandOff(kB, 2, 8).has_value();
    EXPECT_FALSE(stale_ho);
    if (mode == 4) {
      EXPECT_EQ(sm.unpins().size(), 0u);
    } else {
      EXPECT_EQ(sm.unpins().size(), 1u);
      EXPECT_EQ(sm.FindPendingUnpin(kPinK)->current_tab_id, 2);
      EXPECT_EQ(sm.FindPendingUnpin(kPinK)->current_bind_gen, 10u);
    }
  }
  // BG & BH: OnTabReplaced never mutates origin_tab_id; replay is no-op; move+replace preserves reuse
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    sm.OnTabReplaced("P", 1, 2);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->origin_tab_id, 1);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->current_tab_id, 2);
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->current_tab_id, 2);
    EXPECT_TRUE(sm.OnUserExplicitPin(kB, "", 9, 1, kUrl).has_value());

    PinRestoreStateMachine z;
    z.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto t = z.BeginTabHandOff(kA, 1, 8).value();
    EXPECT_TRUE(z.CompleteTabHandOff(t, kB, 2).installed);
    z.OnTabReplaced("P", 2, 3);
    EXPECT_EQ(z.FindPendingUnpin(kPinK)->origin_tab_id, 1);
    EXPECT_EQ(z.FindPendingUnpin(kPinK)->current_tab_id, 3);
    EXPECT_TRUE(z.OnUserExplicitPin(kD, "", 9, 2, kUrl).has_value());
  }
  // BI: Both deferred restore and unpin in one ticket -> OR-merged wakeups (both true)
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto u = MakeUndo(9);
    u.pin_id = "J";
    u.profile_pins_ready = u.orig_space_deleted = true;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kPostDeferredUnpin);
    auto t = sm.BeginTabHandOff(kA, 1, 10).value();
    EXPECT_TRUE(t.has_unpin && t.has_restore);
    auto r = sm.CompleteTabHandOff(t, kB, 2);
    EXPECT_TRUE(r.need_reread);
    EXPECT_TRUE(r.need_reschedule_deferred_unpin);
    EXPECT_EQ(sm.unpins().size(), 1u);
  }
  // BJ: OnFlushWaitersRemoveDone raises barrier & requests reread for unpins too
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto f = sm.OnFlushWaitersRemoveDone("P", "K", true, true, false, false, {}, 48);
    EXPECT_TRUE(f.request_reread);
    EXPECT_EQ(sm.FindPendingUnpin(kPinK)->min_read_epoch, 48u);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    c.unpin_probes["K"].disk_state = UnpinDiskState::kConfirmedAbsent;
    sm.PeekNextDecision("P", c);
    EXPECT_EQ(sm.unpins().size(), 1u);
    c.read_epoch = 48;
    c.unpin_probes["K"].disk_state = UnpinDiskState::kPresent;
    EXPECT_TRUE(sm.PeekNextDecision("P", c).has_value());
  }
  // BK: Folder removed between peek and start -> CanStartDecision rejects stale RestoreDecision
  {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    u.orig_folder_id = "F";
    sm.OnExplicitUndo(kA, u);
    auto c = ReadAt(47);
    c.live_tabs[1].has_revive_state = c.live_tabs[1].orig_folder_valid = true;
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(p.restore.restore_folder_id, "F");
    c.read_epoch = 48;
    c.live_tabs[1].orig_folder_valid = false;
    auto q = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(q.restore.restore_folder_id.empty());
    EXPECT_FALSE(sm.CanStartDecision(p, c));
    EXPECT_TRUE(sm.CanStartDecision(q, c));
  }
  // BL: CompleteDeferredClear rejects 0 post_clear args; ConfirmExecutedOp rejects kPostDeferredUnpin
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(48);
    c.live_tabs[1].disk_tombstoned = true;
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    EXPECT_FALSE(sm.ConfirmExecutedOp(p.token));
    EXPECT_FALSE(sm.CompleteDeferredClear(p.token, 0, 8));
    EXPECT_FALSE(sm.CompleteDeferredClear(p.token, 8, 0));
    TabPlacement pl;
    pl.bind_gen = 7;
    pl.ClearPinBinding(8);
    EXPECT_TRUE(sm.CompleteDeferredClear(p.token, pl.bind_gen, pl.loc_edit_gen));
    EXPECT_TRUE(sm.OnDeferredUnpinTaskFired(kA, 8, 8, pl.bind_gen, pl.loc_edit_gen, true, true, false));
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  // BM: Same entry fenced after ClearPinBinding -> CompleteDeferredClear still succeeds
  {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    auto c = ReadAt(47);
    c.live_tabs[1].disk_tombstoned = true;
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    TabPlacement pl;
    pl.bind_gen = 7;
    pl.pin_id = "K";
    pl.ClearPinBinding(8);
    sm.OnPinKeySettled("P", "K", 48);
    EXPECT_TRUE(sm.CompleteDeferredClear(p.token, pl.bind_gen, pl.loc_edit_gen));
    c.read_epoch = 48;
    c.live_tabs[1].bind_gen = 8;
    c.live_tabs[1].pin_id.clear();
    sm.PeekNextDecision("P", c);
    EXPECT_TRUE(sm.OnDeferredUnpinTaskFired(kA, 8, 8, 8, 8, true, true, false));
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  // BN: Hot explicit undo replay preserves user_moved_unsynced
  {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    u.user_moved_unsynced = true;
    sm.OnExplicitUndo(kA, u);
    auto c = ReadAt(48);
    c.live_tabs[1].has_live_pin = true;
    EXPECT_EQ(sm.PeekNextDecision("P", c)->restore.action, Act::kSeedUserMoveBaseline);
    auto hot = MakeUndo(7);
    hot.profile_pins_ready = hot.orig_space_valid = hot.has_live_pin = true;
    hot.current_read_epoch = 48;
    EXPECT_EQ(sm.OnExplicitUndo(kA, hot).action, Act::kSeedUserMoveBaseline);
  }
  // BO: Same key fenced after BeginExternalOp -> ConfirmExecutedOp still succeeds
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(48);
    c.live_tabs.clear();
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    PinReconciler r;
    EXPECT_TRUE(r.BeginExternalOp("P", "K", PinInflightOp::kRemove, 12));
    sm.OnPinKeySettled("P", "K", 49);
    EXPECT_TRUE(sm.ConfirmExecutedOp(p.token));
    EXPECT_EQ(sm.unpins().size(), 0u);
  }
  // BQ: Independent cold passive -> warm passive resolves to kKeepLive and erases pending
  {
    PinRestoreStateMachine sm;
    auto p = MakePassive(7);
    sm.OnPassiveImport(kA, p);
    p.profile_pins_ready = p.has_live_pin = true;
    EXPECT_EQ(sm.OnPassiveImport(kA, p).action, Act::kKeepLive);
    EXPECT_EQ(sm.restores().size(), 0u);
  }
  // PrunePinBarriersBelow
  {
    PinRestoreStateMachine sm;
    sm.OnPinKeySettled("P", "K", 48);
    sm.PrunePinBarriersBelow("P", 48);
    auto u = MakeUndo(7);
    u.profile_pins_ready = u.has_revive_state = u.orig_space_valid = true;
    u.current_read_epoch = 47;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kReviveSnapshot);
  }
}

void TestProbesCAThroughCK() {
  using Kind = PeekDecisionKind;
  using Act = RestoreActionKind;
  const RestorePinKey pk{"P", "K"};
  // CA: CompleteTabHandOff never clobbers target held by another handoff ticket
  for (bool both : {false, true}) {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(11));
    if (both) sm.OnUserExplicitUnpin(kB, "K", 2, 6, kUrl);
    auto j = MakeUndo(7);
    j.pin_id = "J";
    sm.OnExplicitUndo(kB, j);
    auto t1 = sm.BeginTabHandOff(kA, 1, 11).value();
    auto t2 = sm.BeginTabHandOff(kB, 2, 7).value();
    auto done = sm.CompleteTabHandOff(t1, kB, 2);
    EXPECT_FALSE(done.installed);
    EXPECT_EQ(sm.FindPendingRestore(kB)->pin_id, "J");
    EXPECT_TRUE(sm.CancelTabHandOff(t2).installed);
    EXPECT_EQ(sm.unpins().size(), both ? 1u : 0u);
  }
  // CB: OnTabReplaced conflict leaves both restores_ and unpins_ untouched, ticket cancellable
  for (bool both : {false, true}) {
    PinRestoreStateMachine sm;
    if (both) sm.OnUserExplicitUnpin(kA, "K", 1, 6, kUrl);
    auto j = MakeUndo(7);
    j.pin_id = "J";
    sm.OnExplicitUndo(kA, j);
    sm.OnExplicitUndo(kB, MakeUndo(11));
    auto t = sm.BeginTabHandOff(kA, 1, 7).value();
    auto rep = sm.OnTabReplaced("P", 1, 2);
    EXPECT_FALSE(rep.moved_restore);
    EXPECT_EQ(sm.restores().size(), 2u);
    if (both) EXPECT_EQ(sm.FindPendingUnpin(pk)->current_tab_id, 1);
    EXPECT_TRUE(sm.CancelTabHandOff(t).installed);
  }
  // CC: PrunePinBarriersBelow contract modes 0..3
  for (int mode : {0, 1, 2, 3}) {
    PinRestoreStateMachine sm;
    sm.OnPinKeySettled("P", "K", 48);
    if (mode == 3) sm.OnExplicitUndo(kA, MakeUndo(7));
    sm.PrunePinBarriersBelow("P", mode == 0 ? 47 : 48);
    auto u = MakeUndo(7);
    u.profile_pins_ready = u.has_revive_state = u.orig_space_valid = true;
    u.current_read_epoch = mode == 1 ? 48 : 47;
    const bool expect_revive = (mode == 1 || mode == 2);
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action == Act::kReviveSnapshot, expect_revive);
  }
  // CD: OnTabReplaced absorbs MaxBarrier on unpins_ and wakes reread
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto rep = sm.OnTabReplaced("P", 1, 2, 48);
    EXPECT_EQ(sm.FindPendingUnpin(pk)->min_read_epoch, 48u);
    EXPECT_TRUE(rep.need_reread);
    auto c = ReadAt(47);
    c.live_tabs.clear();
    c.unpin_probes["K"].disk_state = UnpinDiskState::kConfirmedAbsent;
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
    EXPECT_EQ(sm.unpins().size(), 1u);
    c.read_epoch = 48;
    c.unpin_probes["K"].disk_state = UnpinDiskState::kPresent;
    EXPECT_TRUE(sm.PeekNextDecision("P", c).has_value());
  }
  // CE: OnTabReplaced absorbs MaxBarrier on restores_ even during handoff (modes 0, 1, 2)
  for (int mode : {0, 1, 2}) {
    PinRestoreStateMachine sm;
    sm.OnExplicitUndo(kA, MakeUndo(7));
    std::optional<HandOffTicket> t;
    if (mode) t = sm.BeginTabHandOff(kA, 1, 7);
    auto rep = sm.OnTabReplaced("P", 1, 2, 48);
    EXPECT_EQ(rep.need_reread, mode == 0);
    if (mode == 1) {
      auto done = sm.CompleteTabHandOff(*t, kB, 2);
      EXPECT_TRUE(done.installed && done.need_reread);
    }
    if (mode == 2) {
      auto cancel = sm.CancelTabHandOff(*t);
      EXPECT_TRUE(cancel.installed && cancel.need_reread);
    }
    EXPECT_EQ(sm.FindPendingRestore(kB)->min_read_epoch, 48u);
    auto c = ReadAt(47);
    auto l = c.live_tabs.at(1);
    c.live_tabs.clear();
    l.has_revive_state = true;
    c.live_tabs[2] = l;
    auto p = sm.PeekNextDecision("P", c);
    EXPECT_FALSE(p && p->restore.action == Act::kReviveSnapshot && sm.CanStartDecision(*p, c));
  }
  // CF: Hot replay during in-flight handoff defers and keeps ticket intact
  for (bool is_undo : {false, true}) {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(7);
    auto v = MakePassive(7);
    if (is_undo) sm.OnExplicitUndo(kA, u);
    else sm.OnPassiveImport(kA, v);
    auto t = sm.BeginTabHandOff(kA, 1, 7).value();
    u.profile_pins_ready = u.orig_space_valid = u.has_revive_state = true;
    u.current_read_epoch = 48;
    v.profile_pins_ready = v.orig_space_valid = v.disk_tombstoned = true;
    v.current_read_epoch = 48;
    auto hot = is_undo ? sm.OnExplicitUndo(kA, u) : sm.OnPassiveImport(kA, v);
    EXPECT_EQ(hot.action, Act::kDefer);
    EXPECT_TRUE(sm.CompleteTabHandOff(t, kA, 2).installed);
    EXPECT_FALSE(sm.CancelTabHandOff(t).installed);
  }
  // CG: Hot OnPassiveImport reuses kPendingPassive loc_edit_gen baseline
  {
    PinRestoreStateMachine sm;
    auto v = MakePassive(7);
    sm.OnPassiveImport(kA, v);
    auto c = ReadAt(48);
    auto& l = c.live_tabs.at(1);
    l.loc_edit_gen = 9;
    l.disk_tombstoned = true;
    l.cleared_bind_gen = 10;
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    EXPECT_EQ(p.restore.action, Act::kKeepLive);
    v.profile_pins_ready = v.orig_space_valid = v.disk_tombstoned = true;
    v.current_read_epoch = 48;
    v.loc_edit_gen = 9;
    v.cleared_bind_gen = 10;
    auto hot = sm.OnPassiveImport(kA, v);
    EXPECT_EQ(hot.action, Act::kKeepLive);
    EXPECT_FALSE(sm.OnDeferredUnpinTaskFired(kA, 10, 10, 7, 9, false, true, false));
  }
  // CH: origin_bind_gen == 0 rejected and never wildcards newer live bind_gen
  for (int gen : {0, 7}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, static_cast<uint64_t>(gen), kUrl);
    auto c = ReadAt(48);
    c.live_tabs[1].bind_gen = 9;
    auto p = sm.PeekNextDecision("P", c);
    if (gen == 0) {
      EXPECT_EQ(sm.unpins().size(), 0u);
      EXPECT_FALSE(p.has_value());
    } else {
      EXPECT_TRUE(p.has_value() && p->token.kind == Kind::kClearUnpinOnly);
    }
  }
  // CI: Cross-window OnUserExplicitUnpin coexists by origin; re-pin clears all unpins for pin_id
  for (bool first_is_newer : {false, true}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, first_is_newer ? 9u : 7u, kUrl);
    sm.OnUserExplicitUnpin(kB, "K", 2, first_is_newer ? 7u : 9u, kUrl);
    EXPECT_EQ(sm.unpins().size(), 2u);
    auto reused = sm.OnUserExplicitPin(kB, "", 12, 2, kUrl);
    EXPECT_EQ(reused.value_or(""), "K");
    EXPECT_EQ(sm.unpins().size(), 0u);
    auto c = ReadAt(48);
    c.live_tabs.clear();
    auto& l = c.live_tabs[2];
    l.exists = l.pinned = true;
    l.bind_gen = 12;
    l.sidebar_id = 2;
    l.pin_id = reused.value_or("");
    l.has_user_pin_intent = true;
    auto d = sm.PeekNextDecision("P", c);
    EXPECT_FALSE(d && d->token.kind == Kind::kStartUnpinRemove);
  }
  // CI positive regression: A/9 + B/7 dual unpin without re-pin -> StartRemove + Confirm clears all
  {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 9, kUrl);
    sm.OnUserExplicitUnpin(kB, "K", 2, 7, kUrl);
    EXPECT_EQ(sm.unpins().size(), 2u);
    auto c = ReadAt(48);
    c.live_tabs[1].sidebar_id = 1;
    c.live_tabs[1].bind_gen = 9;
    auto& l2 = c.live_tabs[2];
    l2.exists = l2.pinned = true;
    l2.sidebar_id = 2;
    l2.bind_gen = 7;
    l2.pin_id = "K";
    auto d = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(d.token.kind, Kind::kStartUnpinRemove);
    EXPECT_TRUE(sm.CanStartDecision(d, c));
    EXPECT_TRUE(sm.ConfirmExecutedOp(d.token));
    EXPECT_EQ(sm.unpins().size(), 0u);
  }
  // CJ: Replacement with pending K9; old gen=0 rejected, old gen=7 yields kClearUnpinOnly
  for (int gen : {0, 7}) {
    PinRestoreStateMachine sm;
    TabPlacement pl;
    pl.pin_id = "K";
    pl.bind_gen = static_cast<uint64_t>(gen);
    sm.OnUserExplicitUnpin(kA, pl.pin_id, 1, pl.bind_gen, kUrl);
    pl.ClearPinBinding(8);
    sm.OnTabReplaced("P", 1, 2);
    auto p = MakePassive(9);
    p.cleared_bind_gen = 10;
    sm.OnPassiveImport(kB, p);
    auto c = ReadAt(48);
    auto l = c.live_tabs[1];
    l.bind_gen = 9;
    l.has_live_pin = true;
    l.cleared_bind_gen = 10;
    c.live_tabs.clear();
    c.live_tabs[2] = l;
    auto d = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(d, c));
    if (gen == 0) {
      EXPECT_EQ(sm.unpins().size(), 0u);
      EXPECT_EQ(d.token.kind, Kind::kRestoreAction);
    } else {
      EXPECT_EQ(d.token.kind, Kind::kClearUnpinOnly);
    }
  }
  // CK: OnPassiveImport with bind_gen=0 rejected and never prunes live=7
  for (int gen : {0, 7}) {
    PinRestoreStateMachine sm;
    auto p = MakePassive(static_cast<uint64_t>(gen));
    sm.OnPassiveImport(kA, p);
    auto c = ReadAt(48);
    c.live_tabs.at(1).disk_tombstoned = true;
    auto d = sm.PeekNextDecision("P", c);
    if (gen == 0) {
      EXPECT_FALSE(d.has_value());
      EXPECT_EQ(sm.restores().size(), 0u);
    } else {
      EXPECT_TRUE(d.has_value() && d->restore.action == Act::kPostDeferredUnpin);
      EXPECT_EQ(sm.restores().size(), 1u);
    }
  }
}

void TestProbesDAThroughDH() {
  using Kind = PeekDecisionKind;
  using Act = RestoreActionKind;
  const RestoreTabKey kD{"P", 3};
  // DA: OnExplicitUndo rejects bind_gen == 0 on both cold and hot paths
  for (int gen : {0, 7}) {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(static_cast<uint64_t>(gen));
    u.cleared_bind_gen = 8;
    auto x = sm.OnExplicitUndo(kA, u);
    auto c = ReadAt(48);
    c.live_tabs[1].has_revive_state = true;
    auto p = sm.PeekNextDecision("P", c);
    PinRestoreStateMachine hot_sm;
    u.profile_pins_ready = u.has_revive_state = u.orig_space_valid = true;
    u.current_read_epoch = 48;
    auto h = hot_sm.OnExplicitUndo(kA, u);
    if (gen == 0) {
      EXPECT_EQ(x.action, Act::kNone);
      EXPECT_EQ(sm.restores().size(), 0u);
      EXPECT_FALSE(p.has_value());
      EXPECT_EQ(h.action, Act::kNone);
    } else {
      EXPECT_EQ(x.action, Act::kDefer);
      EXPECT_EQ(sm.restores().size(), 1u);
      EXPECT_TRUE(p.has_value() && p->restore.action == Act::kReviveSnapshot);
      EXPECT_EQ(h.action, Act::kReviveSnapshot);
    }
  }
  // DB: OnUserExplicitPin requires new_bind_gen strictly > all unpins for pin_id (modes 0..4)
  for (int mode : {0, 1, 2, 3, 4}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 9, kUrl);
    if (mode == 3) sm.OnUserExplicitUnpin(kD, "K", 3, 7, kUrl);
    if (mode == 4) sm.OnUserExplicitUnpin(kB, "K", 2, 7, kUrl);
    const uint64_t g = mode == 2 ? 10u : 8u;
    auto r = sm.OnUserExplicitPin(kB, "K", g, 2, kUrl);
    auto c = ReadAt(48);
    c.live_tabs.clear();
    if (mode == 1) {
      auto& l = c.live_tabs[2];
      l.exists = l.pinned = true;
      l.sidebar_id = 2;
      l.pin_id = "K";
      l.bind_gen = g;
    }
    auto p = sm.PeekNextDecision("P", c);
    if (mode == 2) {
      EXPECT_EQ(r.value_or(""), "K");
      EXPECT_EQ(sm.unpins().size(), 0u);
      EXPECT_FALSE(p.has_value());
    } else {
      EXPECT_FALSE(r.has_value());
      EXPECT_EQ(sm.unpins().size(), (mode == 3 || mode == 4) ? 2u : 1u);
      EXPECT_TRUE(p.has_value());
      EXPECT_EQ(p->token.kind, mode == 1 ? Kind::kClearUnpinOnly : Kind::kStartUnpinRemove);
    }
  }
  // DC: Group-level unpin evaluation & participant_entry_ids (modes 0..5)
  for (int mode : {0, 1, 2, 3, 4, 5}) {
    PinRestoreStateMachine sm;
    auto c = ReadAt(48);
    c.live_tabs.at(1).bind_gen = 9;
    auto l = c.live_tabs.at(1);
    l.sidebar_id = 2;
    l.bind_gen = 7;
    c.live_tabs[2] = l;
    if (mode == 1) c.live_tabs.clear();
    if (mode == 3 || mode == 5) sm.OnUserExplicitUnpin(kB, "K", 2, 7, kUrl, 48);
    sm.OnUserExplicitUnpin(kA, "K", 1, 9, kUrl);
    if (mode != 3 && mode != 5) sm.OnUserExplicitUnpin(kB, "K", 2, 7, kUrl, (mode == 2 || mode == 4) ? 48 : 0);
    if (mode >= 4) c.read_epoch = 47;
    auto p = sm.PeekNextDecision("P", c);
    if (mode >= 4) {
      EXPECT_FALSE(p.has_value());
      EXPECT_EQ(sm.unpins().size(), 2u);
    } else {
      EXPECT_TRUE(p.has_value());
      EXPECT_TRUE(sm.CanStartDecision(*p, c));
      EXPECT_EQ(p->token.kind, Kind::kStartUnpinRemove);
      EXPECT_EQ(p->token.min_read_epoch, (mode == 2 || mode == 3) ? 48u : 0u);
      EXPECT_EQ(p->token.participant_entry_ids.size(), 2u);
      EXPECT_TRUE(sm.ConfirmExecutedOp(p->token));
      EXPECT_EQ(sm.unpins().size(), 0u);
      EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
    }
  }
  // DD: ConfirmExecutedOp(ClearOnly) only erases its participant_entry_ids, never a newly added B
  for (bool after : {false, true}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(48);
    c.live_tabs[2] = c.live_tabs[1];
    c.live_tabs[2].sidebar_id = 2;
    c.live_tabs[2].bind_gen = 9;
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(p.token.kind, Kind::kClearUnpinOnly);
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    if (!after) EXPECT_TRUE(sm.ConfirmExecutedOp(p.token));
    sm.OnUserExplicitUnpin(kB, "K", 2, 9, kUrl);
    c.live_tabs.clear();
    auto fresh = sm.PeekNextDecision("P", c);
    EXPECT_TRUE(fresh.has_value() && fresh->token.kind == Kind::kStartUnpinRemove);
    if (after) EXPECT_TRUE(sm.ConfirmExecutedOp(p.token));
    EXPECT_EQ(sm.unpins().size(), 1u);
    auto rem = sm.PeekNextDecision("P", c);
    EXPECT_TRUE(rem.has_value() && rem->token.kind == Kind::kStartUnpinRemove);
  }
  // DE: Passive -> OnExplicitUndo during handoff upgrades in-place to kPendingExplicitUndo (modes 0..2)
  for (int mode : {0, 1, 2}) {
    PinRestoreStateMachine sm;
    sm.OnPassiveImport(kA, MakePassive(7));
    std::optional<HandOffTicket> t;
    if (mode) t = sm.BeginTabHandOff(kA, 1, 7);
    auto u = MakeUndo(7);
    auto x = sm.OnExplicitUndo(kA, u);
    EXPECT_EQ(x.action, Act::kDefer);
    if (mode == 1) EXPECT_TRUE(sm.CompleteTabHandOff(*t, kA, 2).installed);
    if (mode == 2) EXPECT_TRUE(sm.CancelTabHandOff(*t).installed);
    EXPECT_EQ(sm.FindPendingRestore(kA)->phase, PinRestorePhase::kPendingExplicitUndo);
    auto c = ReadAt(48);
    auto& l = c.live_tabs[1];
    l.sidebar_id = mode == 1 ? 2 : 1;
    l.has_revive_state = l.disk_tombstoned = l.self_remove_receipt_matches = true;
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    EXPECT_EQ(p.restore.action, Act::kReviveSnapshot);
  }
  // DF: Moved A rejects stale origin-window callback and old bind_gen (modes 0..3)
  for (int mode : {0, 1, 2, 3}) {
    PinRestoreStateMachine sm;
    if (mode != 0) sm.OnUserExplicitUnpin(kD, "K", 3, 7, kUrl);
    sm.OnUserExplicitUnpin(kA, "K", 1, 9, kUrl);
    auto t = sm.BeginTabHandOff(kA, 1, 10).value();
    EXPECT_TRUE(sm.CompleteTabHandOff(t, kA, 2).installed);
    auto reused = sm.OnUserExplicitPin(kA, "K", mode == 3 ? 11u : 8u, mode == 2 || mode == 3 ? 2 : 1, kUrl);
    auto c = ReadAt(48);
    c.live_tabs.clear();
    if (mode == 3) {
      EXPECT_EQ(reused.value_or(""), "K");
      EXPECT_EQ(sm.unpins().size(), 0u);
      EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
    } else {
      EXPECT_FALSE(reused.has_value());
      EXPECT_EQ(sm.unpins().size(), mode == 0 ? 1u : 2u);
      EXPECT_TRUE(sm.PeekNextDecision("P", c).has_value());
    }
  }
  // DG: Fenced B at 48 blocks whole group even when unfenced A is added
  for (bool with_other : {false, true}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kB, "K", 2, 7, kUrl, 48);
    auto c = ReadAt(47);
    c.live_tabs[1].bind_gen = 9;
    c.live_tabs[2] = c.live_tabs[1];
    c.live_tabs[2].bind_gen = 7;
    c.live_tabs[2].sidebar_id = 2;
    if (with_other) sm.OnUserExplicitUnpin(kA, "K", 1, 9, kUrl);
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
  }
  // DH: OnTabReplaced barrier on B at 48 blocks whole group even when unfenced A is added
  for (bool with_other : {false, true}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kB, "K", 2, 7, kUrl);
    auto rep = sm.OnTabReplaced("P", 2, 4, 48);
    EXPECT_TRUE(rep.need_reread);
    auto c = ReadAt(47);
    c.live_tabs[1].bind_gen = 9;
    c.live_tabs[4] = c.live_tabs[1];
    c.live_tabs[4].bind_gen = 7;
    c.live_tabs[4].sidebar_id = 2;
    if (with_other) sm.OnUserExplicitUnpin(kA, "K", 1, 9, kUrl);
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
  }
}

void TestProbesEAThroughEH() {
  using Kind = PeekDecisionKind;
  using Act = RestoreActionKind;
  const RestoreTabKey kD{"P", 3}, kQ{"Q", 4};
  // EA: Group unpin evaluation across order/move/absent only touches target (profile, pin) group
  for (int order : {0, 1}) {
    for (int moving : {0, 1, 2}) {
      for (bool absent : {false, true}) {
        PinRestoreStateMachine sm;
        auto c = ReadAt(47);
        c.live_tabs.clear();
        c.active_profile_id = "P";
        if (absent) c.unpin_probes["K"].disk_state = UnpinDiskState::kConfirmedAbsent;
        if (order) sm.OnUserExplicitUnpin(kB, "K", 2, 9, kUrl, 48);
        sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl, 45);
        if (!order) sm.OnUserExplicitUnpin(kB, "K", 2, 9, kUrl, 48);
        sm.OnUserExplicitUnpin(kD, "J", 3, 10, kUrl);
        sm.OnUserExplicitUnpin(kQ, "K", 4, 11, kUrl);
        std::optional<HandOffTicket> t;
        if (moving) t = sm.BeginTabHandOff(kB, 2, 12).value();
        EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
        EXPECT_EQ(sm.unpins().size(), 4u);
        c.read_epoch = 48;
        if (moving) {
          EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
          auto o = moving == 1 ? sm.CompleteTabHandOff(*t, kB, 5) : sm.CancelTabHandOff(*t);
          EXPECT_TRUE(o.installed && o.need_reread);
        }
        auto p = sm.PeekNextDecision("P", c);
        if (absent) {
          EXPECT_FALSE(p.has_value());
        } else {
          EXPECT_TRUE(p.has_value() && p->token.participant_entry_ids.size() == 2u);
          EXPECT_EQ(p->token.min_read_epoch, 48u);
          EXPECT_TRUE(sm.CanStartDecision(*p, c));
          EXPECT_EQ(p->token.kind, Kind::kStartUnpinRemove);
          EXPECT_TRUE(sm.ConfirmExecutedOp(p->token));
          EXPECT_FALSE(sm.ConfirmExecutedOp(p->token));
        }
        EXPECT_EQ(sm.unpins().size(), 2u);
        EXPECT_TRUE(sm.FindPendingUnpin({"P", "J"}) != nullptr);
        EXPECT_TRUE(sm.FindPendingUnpin({"Q", "K"}) != nullptr);
      }
    }
  }
  // EB: Stale unpin token rejected by CanStartDecision; ConfirmExecutedOp erases only participants
  for (int mode : {0, 1, 2, 3}) {
    PinRestoreStateMachine sm;
    sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
    auto c = ReadAt(48);
    c.live_tabs.clear();
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    if (mode == 1) sm.OnPinKeySettled("P", "K", 48);
    else if (mode == 2) EXPECT_TRUE(sm.BeginTabHandOff(kA, 1, 8).has_value());
    else sm.OnUserExplicitUnpin(kB, "K", 2, 9, kUrl);
    EXPECT_FALSE(sm.CanStartDecision(p, c));
    if (mode == 3) {
      EXPECT_TRUE(sm.ConfirmExecutedOp(p.token));
      EXPECT_EQ(sm.unpins().size(), 1u);
      EXPECT_EQ(sm.FindPendingUnpin({"P", "K"})->current_tab_id, 2);
    }
  }
  // EC: OnUserExplicitPin both explicit and empty pin_id obey all_newer + moved-origin rules
  for (bool empty : {false, true}) {
    for (int mode : {0, 1, 2, 3, 4, 5, 6}) {
      PinRestoreStateMachine sm;
      sm.OnUserExplicitUnpin(kA, "K", 1, 7, kUrl);
      sm.OnUserExplicitUnpin(kB, "K", 2, 9, kUrl);
      auto t = sm.BeginTabHandOff(kA, 1, 10).value();
      if (mode != 4) EXPECT_TRUE(sm.CompleteTabHandOff(t, kA, 3).installed);
      const uintptr_t sb = (mode == 0 || mode == 4) ? 1u : 3u;
      const uint64_t g = mode == 1 ? 8u : mode == 2 ? 10u : mode == 5 ? 0u : 11u;
      auto reuse = sm.OnUserExplicitPin(kA, empty ? "" : "K", g, sb, mode == 6 ? "https://x.example/" : kUrl);
      EXPECT_EQ(reuse.has_value(), mode == 3 || (!empty && mode == 6));
    }
  }
  // ED: OnPassiveImport merges same-pin_id barrier before rejecting same-gen explicit downgrade
  for (bool complete : {false, true}) {
    for (int mode : {0, 1, 2, 3, 4}) {
      PinRestoreStateMachine sm;
      auto v = MakePassive(7);
      v.loc_edit_gen = 5;
      v.min_read_epoch = 44;
      sm.OnPassiveImport(kA, v);
      const uint64_t id = sm.FindPendingRestore(kA)->entry_id;
      auto t = sm.BeginTabHandOff(kA, 1, 7).value();
      auto u = MakeUndo(7);
      u.init_loc_edit_gen = 5;
      u.min_read_epoch = 46;
      u.orig_folder_id = "F";
      EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kDefer);
      v.profile_pins_ready = true;
      v.current_read_epoch = 47;
      v.disk_tombstoned = true;
      v.min_read_epoch = mode == 3 ? 48u : 45u;
      EXPECT_EQ(sm.OnPassiveImport(kA, v).action, Act::kNone);
      const RestoreTabKey key = (mode == 1 || mode == 2) ? kB : kA;
      if (key == kB) EXPECT_TRUE(sm.OnTabReplaced("P", 1, 2, 48).moved_restore);
      const auto* row = sm.FindPendingRestore(key);
      EXPECT_TRUE(row != nullptr && row->entry_id == id && row->handoff_ticket_id == t.ticket_id);
      EXPECT_EQ(row->phase, PinRestorePhase::kPendingExplicitUndo);
      const uint64_t exp_min = (mode == 1 || mode == 2 || mode == 3) ? 48u : 46u;
      EXPECT_EQ(row->min_read_epoch, exp_min);
      auto o = complete ? sm.CompleteTabHandOff(t, key, 2) : sm.CancelTabHandOff(t);
      EXPECT_TRUE(o.installed && o.need_reread);
      auto c = ReadAt(47);
      auto l = c.live_tabs.at(1);
      c.live_tabs.clear();
      l.sidebar_id = complete ? 2u : 1u;
      l.has_revive_state = l.disk_tombstoned = l.self_remove_receipt_matches = l.orig_folder_valid = true;
      l.loc_edit_gen = (mode == 2 || mode == 4) ? 6u : 5u;
      c.live_tabs[key.tab_id] = l;
      auto early = sm.PeekNextDecision("P", c);
      EXPECT_EQ(early.has_value(), exp_min <= 47u);
      c.read_epoch = 48;
      auto p = sm.PeekNextDecision("P", c).value();
      EXPECT_TRUE(sm.CanStartDecision(p, c));
      EXPECT_EQ(p.restore.action, (mode == 2 || mode == 4) ? Act::kKeepLive : Act::kReviveSnapshot);
    }
  }
  // EE: Restore DecisionToken binds source_phase; old passive token cannot ack upgraded explicit undo
  for (int mode : {0, 1, 2}) {
    PinRestoreStateMachine sm;
    sm.OnPassiveImport(kA, MakePassive(7));
    auto c = ReadAt(48);
    c.live_tabs[1].has_revive_state = true;
    auto p = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(p.restore.action, Act::kKeepLive);
    EXPECT_TRUE(sm.CanStartDecision(p, c));
    std::optional<HandOffTicket> t;
    if (mode) t = sm.BeginTabHandOff(kA, 1, 7).value();
    sm.OnExplicitUndo(kA, MakeUndo(7));
    if (mode == 1) EXPECT_TRUE(sm.CompleteTabHandOff(*t, kA, 2).installed);
    if (mode == 2) EXPECT_TRUE(sm.CancelTabHandOff(*t).installed);
    c.live_tabs[1].sidebar_id = mode == 1 ? 2u : 1u;
    auto next = sm.PeekNextDecision("P", c).value();
    EXPECT_EQ(next.restore.action, Act::kReviveSnapshot);
    EXPECT_FALSE(sm.CanStartDecision(p, c));
    EXPECT_FALSE(sm.ConfirmExecutedOp(p.token));
    EXPECT_EQ(sm.restores().size(), 1u);
  }
  // EF: Empty pin_id picks most recent origin_bind_gen (J) and never falls back to older K
  for (int mode : {0, 1, 2, 3, 4}) {
    PinRestoreStateMachine sm;
    TabPlacement pl;
    pl.bind_gen = 7;
    pl.pin_id = "K";
    pl.pinned_url = kUrl;
    sm.OnUserExplicitUnpin(kA, pl.pin_id, 1, pl.bind_gen, pl.pinned_url);
    pl.ClearPinBinding(8);
    const std::string target = mode == 2 ? "https://j.example/" : kUrl;
    EXPECT_FALSE(sm.OnUserExplicitPin(kA, "J", 9, 1, target).has_value());
    pl.ResetPinBindingKeepIntent(9, "J");
    pl.pinned_url = target;
    sm.OnUserExplicitUnpin(kA, pl.pin_id, 1, pl.bind_gen, pl.pinned_url);
    pl.ClearPinBinding(10);
    uintptr_t sb = 1;
    if (mode == 4) {
      auto t = sm.BeginTabHandOff(kA, 1, 10).value();
      EXPECT_TRUE(sm.CompleteTabHandOff(t, kA, 2).installed);
      sb = 2;
    }
    auto reuse = sm.OnUserExplicitPin(kA, mode == 1 ? "J" : "", mode == 3 ? 8u : 11u, sb, target);
    if (mode == 3) {
      EXPECT_FALSE(reuse.has_value());
    } else {
      EXPECT_EQ(reuse.value_or(""), "J");
      auto c = ReadAt(48);
      c.live_tabs[1].bind_gen = 11;
      c.live_tabs[1].sidebar_id = sb;
      c.live_tabs[1].pin_id = *reuse;
      c.unpin_probes["J"] = c.unpin_probes["K"];
      auto p = sm.PeekNextDecision("P", c).value();
      EXPECT_EQ(p.token.kind, Kind::kStartUnpinRemove);
      EXPECT_EQ(p.token.pin_id, "K");
      EXPECT_TRUE(sm.CanStartDecision(p, c));
    }
  }
  // EG: OnPassiveImport after OnExplicitUndo during handoff still merges barrier (all modes 0..3)
  for (int mode : {0, 1, 2, 3}) {
    PinRestoreStateMachine sm;
    auto v = MakePassive(7);
    auto u = MakeUndo(7);
    u.min_read_epoch = 46;
    sm.OnPassiveImport(kA, v);
    auto t = sm.BeginTabHandOff(kA, 1, 7).value();
    v.min_read_epoch = 48;
    if (mode == 0) sm.OnPassiveImport(kA, v);
    sm.OnExplicitUndo(kA, u);
    if (mode == 1) sm.OnPassiveImport(kA, v);
    if (mode == 2) sm.OnPinKeySettled("P", "K", 48);
    if (mode == 3) { u.min_read_epoch = 48; sm.OnExplicitUndo(kA, u); }
    EXPECT_TRUE(sm.CompleteTabHandOff(t, kA, 2).installed);
    EXPECT_EQ(sm.FindPendingRestore(kA)->min_read_epoch, 48u);
    auto c = ReadAt(47);
    auto& l = c.live_tabs[1];
    l.sidebar_id = 2;
    l.has_revive_state = l.self_remove_receipt_matches = l.disk_tombstoned = true;
    EXPECT_FALSE(sm.PeekNextDecision("P", c).has_value());
  }
  // EH: Empty pin_id with bind_gen == 0 rejected on both cold and hot OnExplicitUndo
  for (bool hot : {false, true}) {
    PinRestoreStateMachine sm;
    auto u = MakeUndo(0);
    u.pin_id.clear();
    u.profile_pins_ready = hot;
    u.orig_space_valid = true;
    EXPECT_EQ(sm.OnExplicitUndo(kA, u).action, Act::kNone);
    EXPECT_TRUE(sm.restores().empty());
  }
}

}  // namespace

int main() {
  TestCore23();
  TestProbesAThroughL();
  TestProbesMThroughZ();
  TestProbesAAThroughAQ();
  TestProbesBAThroughBQ();
  TestProbesCAThroughCK();
  TestProbesDAThroughDH();
  TestProbesEAThroughEH();
  std::cout << "pin_restore_sm_test: " << g_pass << " passed, " << g_fail << " failed\n";
  return g_fail == 0 ? 0 : 1;
}
