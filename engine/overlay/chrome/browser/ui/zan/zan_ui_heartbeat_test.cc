// Opt-in M160 target. The actual Chromium task runners, sampler, module cache
// and foreground probe run in this process; only the final sink is substituted.
#include "chrome/browser/ui/zan/zan_ui_watchdog.h"

#include <algorithm>
#include <thread>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/no_destructor.h"
#include "base/profiler/stack_sampling_profiler.h"
#include "base/run_loop.h"
#include "base/synchronization/lock.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/task_environment.h"
#include "base/threading/platform_thread.h"
#include "base/timer/timer.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace zan {
namespace {
struct Records {
  base::Lock lock;
  std::vector<ZanDiagEvent> events;
};
Records& Log() {
  static base::NoDestructor<Records> log;
  return *log;
}
void Collect(const ZanDiagEvent* e) {
  base::AutoLock guard(Log().lock);
  Log().events.push_back(*e);
}
TEST(ZanUiHeartbeat, MeasuresForegroundUIQueueDelay) {
  base::test::TaskEnvironment environment;
  struct Timeline {
    base::Lock lock;
    base::TimeTicks before_post, queued, ack;
    base::WaitableEvent posted, finished;
  };
  static base::NoDestructor<Timeline> timeline;
  bool saw_subthreshold = false;
  for (int ms : {0, 200, 300, 1000, 5000}) {
    timeline->before_post = timeline->queued = timeline->ack = {};
    timeline->posted.Reset();
    timeline->finished.Reset();
    Log().events.clear();
    auto cancel = StartUiHeartbeat(
        &Collect, []() -> uint32_t { return 6; },
        [](HeartbeatPoint p) {
          base::AutoLock guard(timeline->lock);
          auto now = base::TimeTicks::Now();
          if (p == HeartbeatPoint::kPosting && timeline->before_post.is_null())
            timeline->before_post = now;
          if (p == HeartbeatPoint::kQueued && timeline->queued.is_null()) {
            timeline->queued = now;
            timeline->posted.Signal();
          }
          if (p == HeartbeatPoint::kAck && timeline->ack.is_null())
            timeline->ack = now;
          if (p == HeartbeatPoint::kFinish)
            timeline->finished.Signal();
        });
    ASSERT_TRUE(cancel);
    base::ScopedClosureRunner stop(std::move(cancel));
    ASSERT_TRUE(timeline->posted.TimedWait(base::Seconds(10)));
    const auto begin = base::TimeTicks::Now();
    base::PlatformThread::Sleep(base::Milliseconds(ms));
    const auto end = base::TimeTicks::Now();
    base::RunLoop().RunUntilIdle();
    ASSERT_TRUE(timeline->finished.TimedWait(base::Seconds(10)));
    stop.RunAndReset();
    // The queue timer starts between before_post and queued, and stops
    // between end and ack. These bounds include measured scheduling jitter.
    const auto low = end - timeline->queued;
    const auto high = timeline->ack - timeline->before_post;
    SCOPED_TRACE(testing::Message()
                 << "requested=" << ms << " ms, blocked=" << end - begin
                 << ", queue bounds=[" << low << "," << high << "]");
    std::vector<ZanDiagEvent> recoveries;
    uint64_t sequence = 0;
    for (const auto& e : Log().events) {
      if (e.phase == 3)
        continue;
      if (!sequence)
        sequence = e.sequence;
      EXPECT_EQ(sequence, e.sequence);
      if (e.phase == 2)
        recoveries.push_back(e);
    }
    if (high < base::Milliseconds(250)) {
      saw_subthreshold = true;
      EXPECT_TRUE(Log().events.empty());
      continue;
    }
    if (low >= base::Milliseconds(250))
      ASSERT_EQ(recoveries.size(), 1u);
    if (!recoveries.empty()) {
      const auto& e = recoveries.front();
      EXPECT_EQ(e.kind, 1u);
      EXPECT_EQ(e.action, 6u);
      EXPECT_GE(e.duration_us, low.InMicroseconds() - 200);
      EXPECT_LE(e.duration_us, high.InMicroseconds() + 200);
      if (ms >= 1000 &&
          base::StackSamplingProfiler::IsSupportedForCurrentPlatform())
        EXPECT_GT(e.frame_count, 0u);
    }
  }
  EXPECT_TRUE(saw_subthreshold);
}
// Also block a free-running UI without synchronizing the start of the stall to
// a ping. A busy watchdog can miss the start. Measure that blind interval and
// compare the event to the independently timestamped outstanding task.
TEST(ZanUiHeartbeat, FreeRunningStall) {
  base::test::TaskEnvironment environment;
  struct Flight {
    base::TimeTicks posting, queued, ack;
  };
  struct State {
    base::Lock lock;
    std::vector<Flight> flights;
    std::vector<ZanDiagEvent> ends;
    base::RepeatingClosure quit;
  };
  static base::NoDestructor<State> state;
  state->flights.clear();
  state->ends.clear();
  base::RunLoop loop;
  state->quit = loop.QuitClosure();
  auto cancel = StartUiHeartbeat(
      [](const ZanDiagEvent* e) {
        if (e->phase == 2) {
          base::AutoLock guard(state->lock);
          state->ends.push_back(*e);
          state->quit.Run();
        }
      },
      nullptr,
      [](HeartbeatPoint point) {
        base::AutoLock guard(state->lock);
        const auto now = base::TimeTicks::Now();
        if (point == HeartbeatPoint::kPosting)
          state->flights.push_back({now, {}, {}});
        if (point == HeartbeatPoint::kQueued)
          state->flights.back().queued = now;
        if (point == HeartbeatPoint::kAck)
          state->flights.back().ack = now;
      });
  ASSERT_TRUE(cancel);
  base::TimeTicks start, end;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindOnce([&] {
        start = base::TimeTicks::Now();
        base::PlatformThread::Sleep(base::Seconds(1));
        end = base::TimeTicks::Now();
      }),
      base::Milliseconds(47));
  base::OneShotTimer timeout;
  timeout.Start(FROM_HERE, base::Seconds(10), loop.QuitClosure());
  loop.Run();
  std::move(cancel).Run();
  state->quit.Reset();
  ASSERT_FALSE(start.is_null());
  ASSERT_FALSE(end.is_null());
  auto flight = std::ranges::find_if(state->flights, [&](const Flight& f) {
    return f.posting <= end && f.ack >= end;
  });
  ASSERT_NE(flight, state->flights.end())
      << "No ping overlapped actual UI sleep " << end - start;
  auto blind = flight->posting - start;
  RecordProperty("watchdog_post_minus_stall_start_us",
                 std::to_string(blind.InMicroseconds()));
  RecordProperty("actual_stall_us",
                 std::to_string((end - start).InMicroseconds()));
  ASSERT_EQ(state->ends.size(), 1u) << "post minus start = " << blind;
  const auto duration = state->ends.front().duration_us;
  EXPECT_GE(duration, (end - flight->queued).InMicroseconds() - 200);
  EXPECT_LE(duration, (flight->ack - flight->posting).InMicroseconds() + 200);
}

// Park Begin inside its pending-event sink. The target must stay alive until
// the watchdog leaves Begin and has invalidated the outstanding observation.
class CloseRace : public testing::TestWithParam<int> {};
TEST_P(CloseRace, JoinsBeforeTargetCanExit) {
  const int stage = GetParam();
  if (stage != 0 &&
      !base::StackSamplingProfiler::IsSupportedForCurrentPlatform())
    GTEST_SKIP();
  base::test::TaskEnvironment environment;
  struct Race {
    base::WaitableEvent entered, release, stopping, stopped, invalidated;
    int stage;
  };
  static base::NoDestructor<Race> race;
  for (auto* event : {&race->entered, &race->release, &race->stopping,
                      &race->stopped, &race->invalidated})
    event->Reset();
  race->stage = stage;
  auto cancel = StartUiHeartbeat(
      [](const ZanDiagEvent* e) {
        if (e->phase == 1 && race->stage == 0) {
          race->entered.Signal();
          race->release.Wait();
        } else if (e->phase == 3) {
          race->invalidated.Signal();
        }
      },
      nullptr,
      [](HeartbeatPoint point) {
        if ((race->stage == 1 && point == HeartbeatPoint::kSampling) ||
            (race->stage == 2 && point == HeartbeatPoint::kProfileComplete)) {
          race->entered.Signal();
          race->release.Wait();
        }
      });
  ASSERT_TRUE(cancel);
  if (!race->entered.TimedWait(base::Seconds(5))) {
    race->release.Signal();
    std::move(cancel).Run();
    FAIL() << "Watchdog did not reach the requested sampling boundary";
  }
  std::thread releaser([] {
    race->stopping.Wait();
    EXPECT_FALSE(race->stopped.TimedWait(base::Milliseconds(75)));
    race->release.Signal();
  });
  race->stopping.Signal();
  std::move(cancel).Run();
  race->stopped.Signal();
  EXPECT_TRUE(race->invalidated.IsSignaled());
  releaser.join();
}
INSTANTIATE_TEST_SUITE_P(BeginAndStackSample,
                         CloseRace,
                         testing::Values(0, 1, 2));
}  // namespace
}  // namespace zan
