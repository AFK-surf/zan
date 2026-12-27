#include <cassert>

#include "chrome/browser/ui/zan/zan_remote_vsync_policy.h"

namespace {

void TestSameCompositorRenewalAndIdleDetach() {
  int a = 0;
  const void* const kA = &a;
  zan::RemoteVsyncStepPolicy p;

  // Initial subscribe outside step.
  auto t = p.OnSchedule(nullptr, kA, true);
  assert(!t.detach_current && t.attach_target && p.armed() && !p.is_stepping());

  // Step 1: Tick entry's non-forced detach defers; same-compositor Schedule
  // renews in-place with zero remove/add churn; EndStep keeps observer.
  assert(p.BeginStep(kA));
  assert(p.is_stepping() && !p.armed());
  assert(!p.OnDetach(kA, /*force=*/false));
  t = p.OnSchedule(kA, kA, true);
  assert(!t.detach_current && !t.attach_target && p.armed());
  assert(!p.EndStep(kA));
  assert(!p.is_stepping());

  // Step 2: no renewal -> EndStep requests detach; forced detach cleans up.
  assert(p.BeginStep(kA));
  assert(!p.OnDetach(kA, /*force=*/false));
  assert(p.EndStep(kA));
  assert(!p.is_stepping());
  assert(p.OnDetach(kA, /*force=*/true));
  assert(!p.armed());
}

void TestSwitchAwayAndPingPongBackBlockedMidStep() {
  int a = 0;
  int b = 0;
  const void* const kA = &a;
  const void* const kB = &b;
  zan::RemoteVsyncStepPolicy p;

  // A -> B mid-step: detaches A, attaches B; EndStep(B) must not detach B.
  assert(p.BeginStep(kA));
  auto t = p.OnSchedule(kA, kB, true);
  assert(t.detach_current && t.attach_target && p.armed() && p.is_stepping());
  assert(!p.EndStep(kB));
  assert(!p.is_stepping());

  // B -> A -> B mid-step: switching back to stepping B detaches A and refuses
  // synchronous re-add onto B during B's own BeginMainFrame.
  assert(p.BeginStep(kB));
  t = p.OnSchedule(kB, kA, true);
  assert(t.detach_current && t.attach_target && p.armed());
  t = p.OnSchedule(kA, kB, true);
  assert(t.detach_current && !t.attach_target && !p.armed() && p.is_stepping());
  assert(!p.EndStep(nullptr));
  assert(!p.is_stepping());

  // Once outside the step, attaching B again succeeds.
  t = p.OnSchedule(nullptr, kB, true);
  assert(!t.detach_current && t.attach_target && p.armed());
}

void TestForcedDetachMidStepBlocksReaddUntilExit() {
  int a = 0;
  int b = 0;
  const void* const kA = &a;
  const void* const kB = &b;
  zan::RemoteVsyncStepPolicy p;

  // Forced detach (shutdown / reset / trip / retry) mid-step detaches A
  // immediately, clears armed, keeps is_stepping until EndStep, and blocks
  // synchronous re-add back onto A while allowing an unrelated compositor B.
  assert(p.BeginStep(kA));
  assert(p.OnDetach(kA, /*force=*/true));
  assert(!p.armed() && p.is_stepping());
  auto t = p.OnSchedule(nullptr, kA, true);
  assert(!t.detach_current && !t.attach_target && !p.armed());
  t = p.OnSchedule(nullptr, kB, true);
  assert(!t.detach_current && t.attach_target && p.armed());
  assert(!p.EndStep(kB));
  assert(!p.is_stepping());

  // Forced detach on nullptr is a no-op.
  assert(!p.OnDetach(nullptr, /*force=*/true));
}

void TestInvisibleNullNestedAndOutsideStep() {
  int a = 0;
  int b = 0;
  const void* const kA = &a;
  const void* const kB = &b;
  zan::RemoteVsyncStepPolicy p;

  // Invisible or null target mid-step detaches immediately and blocks same-step
  // re-add back onto stepping A.
  assert(p.BeginStep(kA));
  auto t = p.OnSchedule(kA, kA, false);
  assert(t.detach_current && !t.attach_target && !p.armed() && p.is_stepping());
  t = p.OnSchedule(nullptr, kA, true);
  assert(!t.detach_current && !t.attach_target && !p.armed());
  assert(!p.EndStep(nullptr));
  assert(!p.is_stepping());

  assert(p.BeginStep(kA));
  t = p.OnSchedule(kA, nullptr, true);
  assert(t.detach_current && !t.attach_target && !p.armed() && p.is_stepping());
  assert(!p.EndStep(nullptr));

  // Nested BeginStep is rejected without clobbering outer step or armed state.
  assert(!p.BeginStep(nullptr));
  assert(p.BeginStep(kA));
  t = p.OnSchedule(kA, kA, true);
  assert(!t.detach_current && !t.attach_target && p.armed());
  assert(!p.BeginStep(kA));
  assert(!p.BeginStep(kB));
  assert(p.is_stepping() && p.armed());
  assert(!p.EndStep(kA));
  assert(!p.is_stepping());

  // Outside step (timer / Prepare entry), non-forced detach consumes immediately
  // and subsequent schedule re-attaches normally.
  assert(p.OnDetach(kA, /*force=*/false));
  assert(!p.armed());
  t = p.OnSchedule(nullptr, kA, true);
  assert(!t.detach_current && t.attach_target && p.armed());
}

}  // namespace

int main() {
  TestSameCompositorRenewalAndIdleDetach();
  TestSwitchAwayAndPingPongBackBlockedMidStep();
  TestForcedDetachMidStepBlocksReaddUntilExit();
  TestInvisibleNullNestedAndOutsideStep();
  return 0;
}
