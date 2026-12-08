#include "chrome/browser/ui/zan/zan_profile_delete.h"

#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <vector>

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
  using zan::ProfileDeleteCoordinator;

  // 1. Validation & last-Profile guard.
  {
    ProfileDeleteCoordinator coord;
    auto d0 = coord.TryBeginDelete("", {"Default"}, {"Default"});
    Expect(!d0.allowed && d0.error == "missing_profile_id",
           "empty target rejected");

    auto d1 = coord.TryBeginDelete("Ghost", {"Default", "Profile 1"}, {"Default"});
    Expect(!d1.allowed && d1.error == "profile_not_found",
           "unknown profile rejected");

    auto d2 = coord.TryBeginDelete("Default", {"Default"}, {"Default"});
    Expect(!d2.allowed && d2.error == "cannot_delete_last_profile",
           "sole profile cannot be deleted");
  }

  // 2. Deleting a member Profile while host Default is alive needs no handoff;
  //    concurrent double-click is rejected and FinishDelete unlocks cleanly.
  {
    ProfileDeleteCoordinator coord;
    auto d1 = coord.TryBeginDelete("Profile 1", {"Default", "Profile 1"},
                                   {"Default"});
    Expect(d1.allowed, "deleting non-host Profile 1 allowed");
    Expect(d1.surviving_profile_id == "Default", "Default chosen as survivor");
    Expect(!d1.needs_host_handoff, "no handoff when Default already hosts");
    Expect(coord.IsDeleting("Profile 1"), "Profile 1 marked in-flight");

    auto dup = coord.TryBeginDelete("Profile 1", {"Default", "Profile 1"},
                                    {"Default"});
    Expect(!dup.allowed && dup.error == "delete_in_progress",
           "duplicate delete rejected while in flight");

    // Concurrent second window trying to delete Default MUST be refused!
    auto race = coord.TryBeginDelete("Default", {"Default", "Profile 1"},
                                     {"Default"});
    Expect(!race.allowed && race.error == "cannot_delete_last_profile",
           "concurrent deletion of the only remaining profile refused");

    coord.FinishDelete("Profile 1");
    Expect(!coord.IsDeleting("Profile 1"), "FinishDelete clears in-flight");
  }

  // 3. Deleting the sole host Profile (Default) triggers host handoff to Profile 1.
  {
    ProfileDeleteCoordinator coord;
    auto d = coord.TryBeginDelete("Default", {"Default", "Profile 1"},
                                  {"Default"});
    Expect(d.allowed, "deleting Default allowed when Profile 1 exists");
    Expect(d.surviving_profile_id == "Profile 1",
           "Profile 1 chosen as handoff survivor");
    Expect(d.needs_host_handoff,
           "handoff required when no surviving profile hosts a window");
  }

  // 4. Deleting Default when Profile 1 ALREADY hosts another top-level window
  //    does NOT spawn a redundant duplicate host window.
  {
    ProfileDeleteCoordinator coord;
    auto d = coord.TryBeginDelete("Default", {"Default", "Profile 1"},
                                  {"Default", "Profile 1"});
    Expect(d.allowed, "deleting Default allowed");
    Expect(d.surviving_profile_id == "Profile 1", "Profile 1 survives");
    Expect(!d.needs_host_handoff,
           "no handoff needed when surviving Profile already has a live host");
  }

  // 5. 3-Profile concurrent deletion MUST refuse deleting a Profile currently
  //    pinned as another deletion's chosen survivor (regression for PR #53 P1 #3).
  {
    ProfileDeleteCoordinator coord;
    auto d1 = coord.TryBeginDelete(
        "Default", {"Default", "Profile 1", "Profile 2"}, {"Default"});
    Expect(d1.allowed && d1.surviving_profile_id == "Profile 1" &&
               d1.needs_host_handoff,
           "first delete picks Profile 1 with handoff");
    Expect(coord.IsPinnedSurvivor("Profile 1"),
           "Profile 1 is pinned as survivor while Default deletes");

    // Trying to delete pinned survivor Profile 1 MUST be refused!
    auto d2 = coord.TryBeginDelete(
        "Profile 1", {"Default", "Profile 1", "Profile 2"}, {"Default"});
    Expect(!d2.allowed && d2.error == "profile_pinned_as_survivor",
           "concurrent delete of pinned survivor Profile 1 refused");

    // Deleting unrelated Profile 2 is allowed and pins Profile 1 (still valid).
    auto d3 = coord.TryBeginDelete(
        "Profile 2", {"Default", "Profile 1", "Profile 2"}, {"Default"});
    Expect(d3.allowed && d3.surviving_profile_id == "Profile 1",
           "concurrent delete of unrelated Profile 2 allowed");

    // Once Default finishes, Profile 1 is still pinned by Profile 2.
    coord.FinishDelete("Default");
    Expect(coord.IsPinnedSurvivor("Profile 1"),
           "Profile 1 stays pinned while Profile 2 still in flight");
    coord.FinishDelete("Profile 2");
    Expect(!coord.IsPinnedSurvivor("Profile 1"),
           "Profile 1 unpinned once all deletions finish");
  }

  // 6. MarkCommitted keeps draining profile excluded from surviving_candidates
  //    until Chromium removes it from ProfileAttributesStorage, and auto-prunes
  //    once absent so a later profile reusing the directory name works cleanly.
  {
    ProfileDeleteCoordinator coord;
    auto d1 = coord.TryBeginDelete("Profile 1", {"Default", "Profile 1"},
                                   {"Default"});
    Expect(d1.allowed, "begin delete Profile 1");
    coord.MarkCommitted("Profile 1");
    Expect(!coord.IsDeleting("Profile 1"), "no longer in-flight");
    Expect(coord.IsExcluded("Profile 1"), "still excluded while draining");

    // While Profile 1 is still listed by ProfileAttributesStorage (draining),
    // deleting Default MUST be refused!
    auto d2 = coord.TryBeginDelete("Default", {"Default", "Profile 1"},
                                   {"Default"});
    Expect(!d2.allowed && d2.error == "cannot_delete_last_profile",
           "cannot delete Default while Profile 1 is draining");

    // Once Chromium finishes removing Profile 1, committed_deleted_ auto-prunes
    // and a newly created Profile 1 can later be deleted again.
    auto d3 = coord.TryBeginDelete("Default", {"Default"}, {"Default"});
    Expect(!d3.allowed && d3.error == "cannot_delete_last_profile",
           "Default alone cannot be deleted (and prunes Profile 1)");
    Expect(!coord.IsExcluded("Profile 1"),
           "Profile 1 auto-pruned once absent from ProfileAttributesStorage");

    auto d4 = coord.TryBeginDelete("Profile 1", {"Default", "Profile 1"},
                                   {"Default"});
    Expect(d4.allowed && d4.surviving_profile_id == "Default",
           "recreated Profile 1 can be deleted cleanly");

    // 7. ClearCommitted (invoked on OnProfileWasRemoved / OnProfileAdded)
    //    clears stale tombstone immediately even without an intervening
    //    TryBeginDelete snapshot lacking Profile 1 (PR #55 Astra R1 P2).
    coord.MarkCommitted("Profile 1");
    Expect(coord.IsExcluded("Profile 1"), "committed Profile 1 excluded");
    coord.ClearCommitted("Profile 1");
    Expect(!coord.IsExcluded("Profile 1"),
           "ClearCommitted unlocks same-name recreated Profile 1 immediately");
    auto d5 = coord.TryBeginDelete("Profile 1", {"Default", "Profile 1"},
                                   {"Default"});
    Expect(d5.allowed && d5.surviving_profile_id == "Default",
           "same-name recreated Profile 1 can be deleted without intervening snapshot");
  }

  std::cout << "PROFILE_DELETE_TEST_OK (" << g_assertions
            << " assertions passed)\n";
  return 0;
}
