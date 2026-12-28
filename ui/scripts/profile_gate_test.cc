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

  // 1. Fresh Profile: not_found transitions directly to kReady and stays
  //    writable after createSpace writes global.json only.
  {
    ProfileMigrationGate gate;
    Expect(!gate.IsWritable("Default"), "unchecked profile is not writable");
    gate.OnStoreRead("Default", "not_found", "not_found");
    Expect(gate.IsWritable("Default"),
           "fresh profile becomes writable immediately");
    Expect(gate.state("Default") == ProfileMigrationState::kReady,
           "fresh profile state is kReady");

    // createSpace writes global.json -> reread has global="ok", profile="not_found".
    gate.OnStoreRead("Default", "ok", "not_found");
    Expect(gate.IsWritable("Default"),
           "fresh profile stays writable after global-only createSpace");
  }

  // 2. Corrupt global.json blocks writes and recovers cleanly once repaired.
  {
    ProfileMigrationGate gate;
    gate.OnStoreRead("Default", "error", "not_found");
    Expect(gate.state("Default") == ProfileMigrationState::kFailedRetryable,
           "corrupt global.json marks kFailedRetryable");
    Expect(!gate.IsWritable("Default"),
           "corrupt global.json blocks profile writes");

    gate.OnStoreRead("Default", "ok", "not_found");
    Expect(gate.IsWritable("Default"),
           "repaired global.json restores writability");
  }

  // 3. Corrupt profile.json blocks writes and recovers once fixed on disk.
  {
    ProfileMigrationGate gate;
    gate.OnStoreRead("Default", "ok", "error");
    Expect(gate.state("Default") == ProfileMigrationState::kFailedRetryable,
           "corrupt profile.json marks kFailedRetryable");
    Expect(!gate.IsWritable("Default"),
           "corrupt profile.json blocks writes (no empty overwrite)");

    gate.OnStoreRead("Default", "ok", "ok");
    Expect(gate.IsWritable("Default"), "repaired profile.json is writable");
  }

  // 4. Already-ready fresh profile becomes non-writable if global.json turns
  //    corrupt before any profile JSON exists.
  {
    ProfileMigrationGate gate;
    gate.OnStoreRead("Default", "not_found", "not_found");
    Expect(gate.IsWritable("Default"), "ready initially");
    gate.OnStoreRead("Default", "error", "not_found");
    Expect(!gate.IsWritable("Default"),
           "blocked if global becomes corrupt while profile is still absent");
  }

  // 5. Multi-Profile independence & empty profile_id guard.
  {
    ProfileMigrationGate gate;
    Expect(!gate.IsWritable(""), "empty profile_id is never writable");
    gate.OnStoreRead("", "ok", "ok");
    Expect(!gate.IsWritable(""), "empty profile_id is ignored");

    gate.OnStoreRead("Default", "ok", "ok");
    Expect(gate.IsWritable("Default"), "Default is writable");
    Expect(!gate.IsWritable("Profile 1"),
           "Profile 1 remains unchecked when Default is ready");

    gate.OnStoreRead("Profile 1", "ok", "not_found");
    Expect(gate.IsWritable("Default"), "Default stays writable");
    Expect(gate.IsWritable("Profile 1"), "Profile 1 becomes writable");
  }

  // 6. Corrupt global.json + healthy profile.json MUST block writes until
  //    global.json recovers (regression for PR #52 Astra R1 P2 #1).
  {
    ProfileMigrationGate gate;
    gate.OnStoreRead("Default", "error", "ok");
    Expect(!gate.IsWritable("Default"),
           "corrupt global + ok profile blocks profile writes");
    Expect(gate.state("Default") == ProfileMigrationState::kFailedRetryable,
           "corrupt global + ok profile marks kFailedRetryable");

    gate.OnStoreRead("Default", "ok", "ok");
    Expect(gate.IsWritable("Default"),
           "repaired global + ok profile becomes writable");
  }

  // 7. Permanent deletion lock (kDeleting) and TabPlacementHandoff
  //    per-(profile_id, tab_id) atomic handoff.
  {
    ProfileMigrationGate gate;
    gate.OnStoreRead("P", "ok", "not_found");
    Expect(gate.IsWritable("P"), "profile starts writable");
    gate.MarkDeleting("P");
    Expect(gate.state("P") == ProfileMigrationState::kDeleting,
           "MarkDeleting transitions to kDeleting");
    Expect(!gate.IsWritable("P"), "kDeleting is not writable");
    gate.OnStoreRead("P", "ok", "ok");
    Expect(gate.state("P") == ProfileMigrationState::kDeleting,
           "OnStoreRead cannot exit kDeleting");
    gate.ResetProfile("P");
    Expect(gate.state("P") == ProfileMigrationState::kUnchecked,
           "ResetProfile unlocks recreated profile");
    gate.OnStoreRead("P", "ok", "not_found");
    Expect(gate.IsWritable("P"),
           "recreated profile becomes writable after OnStoreRead");

    zan::TabPlacementHandoff handoff;
    handoff.Stash("Profile 1", 73, "Work", "Drafts");
    handoff.Stash("Profile 1", 81, "Work", "PinA");
    handoff.Stash("Profile 1", 82, "Life", "PinB");
    std::string sp, fl;
    Expect(handoff.Take("Profile 1", 73, &sp, &fl) && sp == "Work" &&
               fl == "Drafts",
           "Take pops exact (Space, Folder) for tab 73");
    Expect(!handoff.Take("Profile 1", 73, &sp, &fl),
           "Take is one-shot per tab_id");
    Expect(handoff.Take("Profile 1", 81, &sp, &fl) && sp == "Work" &&
               fl == "PinA",
           "distinct tab_id 81 keeps Work/PinA");
    Expect(handoff.Take("Profile 1", 82, &sp, &fl) && sp == "Life" &&
               fl == "PinB",
           "distinct tab_id 82 keeps Life/PinB");
    handoff.Stash("Profile 1", 90, "Work", "F");
    handoff.ClearProfile("Profile 1");
    Expect(handoff.size() == 0, "ClearProfile removes all entries for profile");
  }

  std::cout << "PROFILE_GATE_TEST_OK (" << g_assertions
            << " assertions passed)\n";
  return 0;
}
