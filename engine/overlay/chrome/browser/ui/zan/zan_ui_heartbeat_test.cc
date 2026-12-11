// Opt-in M160 target using actual Chromium task runners and the foreground probe.
#include "chrome/browser/ui/zan/zan_ui_watchdog.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/no_destructor.h"

#include "base/run_loop.h"
#include "base/synchronization/lock.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "base/threading/platform_thread.h"
#include "base/threading/thread_restrictions.h"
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
void Collect(const ZanDiagEvent* e, int64_t, int64_t) {
  base::AutoLock guard(Log().lock);
  Log().events.push_back(*e);
}
TEST(ZanUiHeartbeat, MeasuresForegroundUIQueueDelay) {
  base::test::TaskEnvironment environment;
  struct Timeline {
    base::Lock lock;
    base::TimeTicks before_post, queued, ack;
    base::WaitableEvent posted, finished, retired;
  };
  static base::NoDestructor<Timeline> timeline;
  bool saw_subthreshold = false;
  for (int ms : {0, 200, 300, 1000, 5000}) {
    timeline->before_post = timeline->queued = timeline->ack = {};
    timeline->posted.Reset();
    timeline->retired.Reset();
    timeline->finished.Reset();
    Log().events.clear();
    auto cancel = StartUiHeartbeat(
        &Collect, []() -> uint32_t { return 6; },
        [](HeartbeatPoint p, uint64_t) {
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
          if (p == HeartbeatPoint::kRetired)
            timeline->retired.Signal();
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
    ASSERT_TRUE(timeline->retired.TimedWait(base::Seconds(5)));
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
      EXPECT_EQ(e.phase, 2u);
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
      EXPECT_GE(e.duration_us, low.InMicroseconds());
      EXPECT_LE(e.duration_us, high.InMicroseconds());
      EXPECT_EQ(e.frame_count, 0u);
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
    uint64_t ticket;
    base::TimeTicks posting, queued, ack;
  };
  struct State {
    base::Lock lock;
    base::WaitableEvent retired;
    std::vector<Flight> flights;
    std::vector<ZanDiagEvent> ends;
    int64_t prior_gap = -1;
    base::RepeatingClosure quit;
  };
  static base::NoDestructor<State> state;
  state->retired.Reset();
  state->flights.clear();
  state->ends.clear();
  base::RunLoop loop;
  state->quit = loop.QuitClosure();
  auto cancel = StartUiHeartbeat(
      [](const ZanDiagEvent* e, int64_t gap, int64_t previous_utc) {
        if (e->phase == 2) {
          base::AutoLock guard(state->lock);
          EXPECT_EQ(gap >= 0, previous_utc > 0);
          state->prior_gap = gap;
          state->ends.push_back(*e);
          state->quit.Run();
        }
      },
      nullptr,
      [](HeartbeatPoint point, uint64_t ticket) {
        base::AutoLock guard(state->lock);
        const auto now = base::TimeTicks::Now();
        if (point == HeartbeatPoint::kPosting)
          state->flights.push_back({ticket, now, {}, {}});
        if (point == HeartbeatPoint::kQueued)
          state->flights.back().queued = now;
        if (point == HeartbeatPoint::kRetired)
          state->retired.Signal();
        if (point == HeartbeatPoint::kAck)
          state->flights.back().ack = now;
      });
  ASSERT_TRUE(cancel);
  base::TimeTicks start, end;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, base::BindLambdaForTesting([&] {
        start = base::TimeTicks::Now();
        base::PlatformThread::Sleep(base::Seconds(1));
        end = base::TimeTicks::Now();
      }),
      base::Milliseconds(47));
  base::OneShotTimer timeout;
  timeout.Start(FROM_HERE, base::Seconds(10), loop.QuitClosure());
  loop.Run();
  std::move(cancel).Run();
  ASSERT_TRUE(state->retired.TimedWait(base::Seconds(5)));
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

  auto prop = [&](const char* key, int64_t value) {
    RecordProperty(key, std::to_string(value));
  };
  prop("before_post_minus_start_us",
       (flight->posting - start).InMicroseconds());
  prop("queued_minus_start_us", (flight->queued - start).InMicroseconds());
  prop("ack_minus_end_us", (flight->ack - end).InMicroseconds());
  RecordProperty("flight_sequence", std::to_string(flight->ticket));
  ASSERT_EQ(state->ends.size(), 1u) << "post minus start = " << blind;
  ASSERT_EQ(state->ends.front().sequence, flight->ticket);
  const auto duration = state->ends.front().duration_us;
  prop("event_duration_us", duration);
  RecordProperty("event_sequence",
                 std::to_string(state->ends.front().sequence));
  EXPECT_GE(duration, (end - flight->queued).InMicroseconds());
  EXPECT_LE(duration, (flight->ack - flight->posting).InMicroseconds());
  if (flight != state->flights.begin()) {
    ASSERT_GE(state->prior_gap, 0);
    EXPECT_GE(duration + state->prior_gap, (end - start).InMicroseconds());
  } else {
    EXPECT_EQ(state->prior_gap, -1);
  }
}

TEST(ZanUiHeartbeat, DebuggerInvalidatesTheEntireOutstandingPing) {
  base::test::TaskEnvironment env;
  struct State {
    base::WaitableEvent saw_debugger, next_queued, next_pending, next_recovered, retired;
    base::RepeatingClosure first_ack, next_ack;
    std::atomic<uint64_t> first_ticket{0};
    std::atomic<bool> attached{true};
  };
  static base::NoDestructor<State> s;
  s->first_ticket.store(0);
  s->attached.store(true);
  s->saw_debugger.Reset();
  s->retired.Reset();
  s->next_queued.Reset();
  s->next_pending.Reset();
  s->next_recovered.Reset();
  base::RunLoop first_ack, next_ack;
  s->first_ack = first_ack.QuitClosure();
  s->next_ack = next_ack.QuitClosure();
  Log().events.clear();
  auto cancel = StartUiHeartbeat([](const ZanDiagEvent* e, int64_t gap, int64_t previous_utc) {
    Collect(e, gap, previous_utc);
    if (e->sequence == s->first_ticket.load()) return;
    if (e->phase == 2) s->next_recovered.Signal();
  }, nullptr, [](HeartbeatPoint p, uint64_t ticket) {
    if (p == HeartbeatPoint::kPosting && !s->first_ticket.load())
      s->first_ticket.store(ticket);
    if (p == HeartbeatPoint::kAck)
      (ticket == s->first_ticket.load() ? s->first_ack : s->next_ack).Run();
    if (p == HeartbeatPoint::kThresholdReached && ticket != s->first_ticket.load())
      s->next_pending.Signal();
    if (p == HeartbeatPoint::kQueued && ticket != s->first_ticket.load())
      s->next_queued.Signal();
    if (p == HeartbeatPoint::kRetired)
      s->retired.Signal();
  }, []() {
    if (!s->attached.load()) return false;
    s->saw_debugger.Signal();
    return true;
  });
  base::ScopedClosureRunner stop(std::move(cancel));
  ASSERT_TRUE(s->saw_debugger.TimedWait(base::Seconds(5)));
  s->attached.store(false);
  base::OneShotTimer timeout;
  timeout.Start(FROM_HERE, base::Seconds(5), first_ack.QuitClosure());
  first_ack.Run();
  EXPECT_TRUE(s->next_queued.TimedWait(base::Seconds(5)));
  EXPECT_TRUE(s->next_pending.TimedWait(base::Seconds(5)));
  timeout.Start(FROM_HERE, base::Seconds(5), next_ack.QuitClosure());
  next_ack.Run();
  EXPECT_TRUE(s->next_recovered.TimedWait(base::Seconds(5)));
  stop.RunAndReset();
  ASSERT_TRUE(s->retired.TimedWait(base::Seconds(5)));
  bool saw_new_recovery = false;
  for (const auto& e : Log().events) {
    EXPECT_NE(e.sequence, s->first_ticket.load());
    saw_new_recovery |= e.phase == 2;
  }
  EXPECT_TRUE(saw_new_recovery);
}

// Foreground loss and nested loops both cancel without joining the worker.
TEST(ZanUiHeartbeat, OrdinaryCancellationDoesNotWaitForTheWorker) {
  base::test::TaskEnvironment env;
  struct State {
    base::WaitableEvent threshold, in_sink, release, returned, retired;
    base::RepeatingClosure ack;
  };
  static base::NoDestructor<State> state;
  for (auto* event : {&state->threshold, &state->in_sink, &state->release,
                      &state->returned, &state->retired}) event->Reset();
  base::RunLoop ack;
  state->ack = ack.QuitClosure();
  auto cancel = StartUiHeartbeat(
      [](const ZanDiagEvent* e, int64_t, int64_t) {
        EXPECT_EQ(e->phase, 2u);
        state->in_sink.Signal();
        base::ScopedAllowBaseSyncPrimitivesForTesting allow_wait;
        state->release.Wait();
      }, nullptr, [](HeartbeatPoint p, uint64_t) {
        if (p == HeartbeatPoint::kThresholdReached) state->threshold.Signal();
        if (p == HeartbeatPoint::kAck) state->ack.Run();
        if (p == HeartbeatPoint::kRetired) state->retired.Signal();
      });
  base::ScopedClosureRunner stop(std::move(cancel));
  base::ScopedClosureRunner release(base::BindOnce([] { state->release.Signal(); }));
  ASSERT_TRUE(state->threshold.TimedWait(base::Seconds(5)));
  EXPECT_FALSE(state->in_sink.IsSignaled());
  base::OneShotTimer timeout;
  timeout.Start(FROM_HERE, base::Seconds(5), ack.QuitClosure());
  ack.Run();
  ASSERT_TRUE(state->in_sink.TimedWait(base::Seconds(5)));
  std::thread releaser([] {
    EXPECT_TRUE(state->returned.TimedWait(base::Seconds(2)));
    state->release.Signal();
  });
  stop.RunAndReset();
  state->returned.Signal();
  releaser.join();
  ASSERT_TRUE(state->retired.TimedWait(base::Seconds(5)));

}
}  // namespace
}  // namespace zan
