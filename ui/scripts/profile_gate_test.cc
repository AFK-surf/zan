#include "chrome/browser/ui/zan/zan_profile_gate.h"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

int g_assertions = 0;

void Expect(bool cond, const char* msg) {
  ++g_assertions;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

}  // namespace

int main() {
  using zan::ProfileMigrationGate;
  using zan::ProfileMigrationState;
  using zan::StoreReadAction;

  // 1. Fresh Profile: both legacy origins empty -> createSpace writes global
  //    only -> reread still reports profileStatus="not_found" -> MUST stay
  //    kReady so createFolder succeeds (regression for Astra R7 P1 #1).
  {
    ProfileMigrationGate gate;
    Expect(!gate.IsWritable("Default"), "unchecked profile is not writable");
    auto act1 = gate.OnStoreRead("Default", "not_found", "not_found");
    Expect(act1 == StoreReadAction::kStartLegacyMigration,
           "first fresh read starts legacy scan");
    Expect(!gate.IsWritable("Default"), "not writable while migrating");

    // Concurrent second window reading the same snapshot must NOT duplicate scan.
    auto act_dup = gate.OnStoreRead("Default", "not_found", "not_found");
    Expect(act_dup == StoreReadAction::kNone,
           "concurrent read during kMigrating does not duplicate scan");

    gate.OnNoLegacyData("Default");
    Expect(gate.IsWritable("Default"), "writable after no-legacy confirmation");

    // createSpace writes global.json -> reread has global="ok", profile="not_found".
    auto act2 = gate.OnStoreRead("Default", "ok", "not_found");
    Expect(act2 == StoreReadAction::kNone,
           "reread after createSpace does not rescan");
    Expect(gate.IsWritable("Default"),
           "fresh profile stays writable after global-only createSpace");
  }

  // 2. Corrupt global.json blocks writes and retries cleanly once repaired.
  {
    ProfileMigrationGate gate;
    auto act1 = gate.OnStoreRead("Default", "error", "not_found");
    Expect(act1 == StoreReadAction::kNone,
           "corrupt global.json skips scan until repaired");
    Expect(gate.state("Default") == ProfileMigrationState::kFailedRetryable,
           "corrupt global.json marks kFailedRetryable");
    Expect(!gate.IsWritable("Default"),
           "corrupt global.json blocks profile writes");

    // Repair global.json -> reread triggers migration.
    auto act2 = gate.OnStoreRead("Default", "ok", "not_found");
    Expect(act2 == StoreReadAction::kStartLegacyMigration,
           "repaired global.json triggers migration retry");
    Expect(!gate.IsWritable("Default"),
           "still blocked while migration writes are in flight");

    // Global write inside migration broadcasts reread before WriteProfile finishes.
    auto act_mid = gate.OnStoreRead("Default", "ok", "not_found");
    Expect(act_mid == StoreReadAction::kNone,
           "mid-migration global broadcast does not rescan");
    Expect(!gate.IsWritable("Default"),
           "mid-migration global broadcast does not unlock early");

    gate.OnMigrationFinished("Default", true);
    Expect(gate.IsWritable("Default"),
           "writable once Global->Profile migration succeeds");
  }

  // 3. Migration write failure stays kFailedRetryable and retries on next read.
  {
    ProfileMigrationGate gate;
    Expect(gate.OnStoreRead("Default", "not_found", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "starts initial migration");
    gate.OnMigrationFinished("Default", false);
    Expect(gate.state("Default") == ProfileMigrationState::kFailedRetryable,
           "failed write marks kFailedRetryable");
    Expect(!gate.IsWritable("Default"), "failed write blocks profile writes");

    Expect(gate.OnStoreRead("Default", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "next healthy read retries failed migration");
    gate.OnMigrationFinished("Default", true);
    Expect(gate.IsWritable("Default"), "retry success unlocks profile writes");
  }

  // 4. Corrupt profile.json blocks writes and recovers once fixed on disk.
  {
    ProfileMigrationGate gate;
    Expect(gate.OnStoreRead("Default", "ok", "error") == StoreReadAction::kNone,
           "corrupt profile.json does not run legacy scan");
    Expect(!gate.IsWritable("Default"),
           "corrupt profile.json blocks writes (no empty overwrite)");

    Expect(gate.OnStoreRead("Default", "ok", "ok") == StoreReadAction::kNone,
           "repaired profile.json needs no legacy scan");
    Expect(gate.IsWritable("Default"), "repaired profile.json is writable");
  }

  // 5. Already-ready fresh profile becomes non-writable if global.json turns
  //    corrupt before any profile JSON exists.
  {
    ProfileMigrationGate gate;
    gate.OnStoreRead("Default", "not_found", "not_found");
    gate.OnNoLegacyData("Default");
    Expect(gate.IsWritable("Default"), "ready initially");
    gate.OnStoreRead("Default", "error", "not_found");
    Expect(!gate.IsWritable("Default"),
           "blocked if global becomes corrupt while profile is still absent");
  }

  // 6. Multi-Profile independence & empty profile_id guard.
  {
    ProfileMigrationGate gate;
    Expect(!gate.IsWritable(""), "empty profile_id is never writable");
    Expect(gate.OnStoreRead("", "ok", "ok") == StoreReadAction::kNone,
           "empty profile_id is ignored");

    gate.OnStoreRead("Default", "ok", "ok");
    Expect(gate.IsWritable("Default"), "Default is writable");
    Expect(!gate.IsWritable("Profile 1"),
           "Profile 1 remains unchecked when Default is ready");

    Expect(gate.OnStoreRead("Profile 1", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "Profile 1 runs its own legacy scan");
    Expect(gate.IsWritable("Default"),
           "Default stays writable while Profile 1 migrates");
    gate.OnNoLegacyData("Profile 1");
    Expect(gate.IsWritable("Profile 1"), "Profile 1 becomes writable");
  }

  // 7. Corrupt global.json + healthy profile.json MUST block writes until
  //    global.json recovers (regression for PR #52 Astra R1 P2 #1).
  {
    ProfileMigrationGate gate;
    Expect(gate.OnStoreRead("Default", "error", "ok") == StoreReadAction::kNone,
           "corrupt global + ok profile does not run legacy scan");
    Expect(!gate.IsWritable("Default"),
           "corrupt global + ok profile blocks profile writes");
    Expect(gate.state("Default") == ProfileMigrationState::kFailedRetryable,
           "corrupt global + ok profile marks kFailedRetryable");

    Expect(gate.OnStoreRead("Default", "ok", "ok") == StoreReadAction::kNone,
           "repaired global + ok profile needs no legacy scan");
    Expect(gate.IsWritable("Default"),
           "repaired global + ok profile becomes writable");
  }

  // 8. Dual legacy v0.3.3 Profile migration Space ID remapping:
  //    Default and Profile 1 both seed work/life/lab; remapping keeps Default's
  //    IDs intact and scopes Profile 1 deterministically in EITHER import order
  //    and stays 100% idempotent on repeat runs (regression for PR #52 R1 P1 #1).
  {
    using zan::RemapLegacySpaceId;
    const std::string seeds[] = {"work", "life", "lab"};
    for (const bool reverse_order : {false, true}) {
      std::map<std::string, std::string> merged_owner_by_id;
      const std::string order[2] = {reverse_order ? "Profile 1" : "Default",
                                    reverse_order ? "Default" : "Profile 1"};
      for (int pass = 0; pass < 2; ++pass) {  // second pass checks idempotency
        for (const std::string& owner : order) {
          for (const std::string& sid : seeds) {
            const std::string mapped = RemapLegacySpaceId(owner, sid);
            if (!merged_owner_by_id.contains(mapped)) {
              merged_owner_by_id[mapped] = owner;
            }
          }
        }
      }
      int default_count = 0;
      int profile1_count = 0;
      for (const auto& [id, owner] : merged_owner_by_id) {
        if (owner == "Default") ++default_count;
        if (owner == "Profile 1") ++profile1_count;
      }
      Expect(default_count == 3, "Default retains all 3 migrated spaces");
      Expect(profile1_count == 3, "Profile 1 retains all 3 migrated spaces");
    }
    Expect(RemapLegacySpaceId("Default", "work") == "work",
           "Default keeps legacy space ID unchanged");
    Expect(RemapLegacySpaceId("Profile 1", "work") == "Profile 1::work",
           "non-Default gets profile-scoped space ID");
    Expect(RemapLegacySpaceId("Profile 1", "Profile 1::work") ==
               "Profile 1::work",
           "already-prefixed space ID is idempotent");
    Expect(RemapLegacySpaceId("Profile 1", "").empty(),
           "empty space ID maps to empty");
  }

  // 9. MarkDeleting blocks writes AND suppresses legacy LocalStorage migration
  //    on subsequent OnStoreRead("ok", "not_found"), preventing resurrection of
  //    a deleting/deleted Profile; CancelDeletion restores cleanly on cancel
  //    (regression for PR #53 Astra R1 P1 #4).
  {
    ProfileMigrationGate gate;
    gate.OnStoreRead("Profile 1", "ok", "ok");
    Expect(gate.IsWritable("Profile 1"), "Profile 1 initially writable");

    gate.MarkDeleting("Profile 1");
    Expect(!gate.IsWritable("Profile 1"), "kDeleting blocks Profile writes");
    Expect(gate.OnStoreRead("Profile 1", "ok", "not_found") ==
               StoreReadAction::kNone,
           "kDeleting suppresses legacy LocalStorage migration on not_found");
    Expect(gate.OnStoreRead("Profile 1", "ok", "ok") == StoreReadAction::kNone,
           "kDeleting stays locked even if stale read returns ok");
    Expect(!gate.IsWritable("Profile 1"), "still non-writable while kDeleting");

    // Late migration callback cannot unlock kDeleting.
    gate.OnMigrationFinished("Profile 1", true);
    Expect(!gate.IsWritable("Profile 1"),
           "late migration finish cannot unlock kDeleting");

    // User cancels beforeunload -> CancelDeletion unlocks clean re-read.
    gate.CancelDeletion("Profile 1");
    Expect(gate.IsWritable("Profile 1"),
           "post-cancel kReady Profile 1 restored synchronously");
    Expect(gate.OnStoreRead("Profile 1", "ok", "ok") == StoreReadAction::kNone,
           "post-cancel healthy read succeeds");
  }

  // 10. Deleting DURING in-flight legacy migration and cancelling MUST NOT
  //     restore stuck kMigrating; next healthy read must restart migration
  //     (regression for PR #53 Astra R2 P1 #3).
  {
    ProfileMigrationGate gate;
    Expect(gate.OnStoreRead("Profile 2", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "fresh profile starts legacy migration");
    Expect(gate.state("Profile 2") == ProfileMigrationState::kMigrating,
           "state is kMigrating");

    gate.MarkDeleting("Profile 2");
    gate.OnMigrationFinished("Profile 2", true);  // ignored while kDeleting
    gate.CancelDeletion("Profile 2");
    Expect(gate.state("Profile 2") == ProfileMigrationState::kUnchecked,
           "CancelDeletion after kMigrating resets to kUnchecked, never stuck kMigrating");
    Expect(gate.OnStoreRead("Profile 2", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "next healthy read restarts legacy migration cleanly");
    gate.OnNoLegacyData("Profile 2");
    Expect(gate.IsWritable("Profile 2"),
           "restarted migration completes and unlocks Profile 2");
  }

  // 11. Migration tokens invalidate immediately on MarkDeleting AND stay
  //     invalidated even if deletion is cancelled and a new migration starts
  //     (regression for PR #55 Astra R1 P1 #1).
  {
    ProfileMigrationGate gate;
    Expect(gate.OnStoreRead("Profile 3", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "start migration #1");
    const uint64_t tok1 = gate.ActiveMigrationToken("Profile 3");
    Expect(tok1 != 0 && gate.IsMigrating("Profile 3") &&
               gate.IsMigrationTokenActive("Profile 3", tok1),
           "token #1 active while migrating");

    gate.MarkDeleting("Profile 3");
    Expect(!gate.IsMigrating("Profile 3") &&
               !gate.IsMigrationTokenActive("Profile 3", tok1),
           "MarkDeleting invalidates token #1 immediately");

    gate.CancelDeletion("Profile 3");
    Expect(gate.OnStoreRead("Profile 3", "ok", "not_found") ==
               StoreReadAction::kStartLegacyMigration,
           "start migration #2 after cancel");
    const uint64_t tok2 = gate.ActiveMigrationToken("Profile 3");
    Expect(tok2 != 0 && tok2 != tok1, "migration #2 gets fresh token");
    Expect(!gate.IsMigrationTokenActive("Profile 3", tok1),
           "stale token #1 remains invalid even during migration #2");
    Expect(gate.IsMigrationTokenActive("Profile 3", tok2),
           "fresh token #2 is active");
  }

  std::cout << "PROFILE_GATE_TEST_OK (" << g_assertions
            << " assertions passed)\n";
  return 0;
}
