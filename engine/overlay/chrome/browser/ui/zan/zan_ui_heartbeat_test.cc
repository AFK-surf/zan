// Opt-in M160 target. The actual Chromium task runners, sampler, module cache
// and foreground probe run in this process; only the final sink is substituted.
#include "chrome/browser/ui/zan/zan_ui_probe.h"

#include <array>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/no_destructor.h"
#include "base/profiler/stack_sampling_profiler.h"
#include "base/run_loop.h"
#include "base/synchronization/lock.h"
#include "base/test/task_environment.h"
#include "base/threading/platform_thread.h"
#include "base/threading/thread.h"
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
void PumpFor(base::TimeDelta duration) {
  base::RunLoop loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, loop.QuitClosure(), duration);
  loop.Run();
}

TEST(ZanUiHeartbeat, MeasuresForegroundUIQueueDelay) {
  base::test::TaskEnvironment environment;
  base::Thread worker("test-watchdog");
  ASSERT_TRUE(worker.Start());
  auto cancel = StartUiHeartbeat(worker.task_runner(), &Collect,
                                 []() -> uint32_t { return 6; });
  for (int ms : {200, 300, 1000, 5000}) {
    PumpFor(base::Milliseconds(150));
    {
      base::AutoLock guard(Log().lock);
      Log().events.clear();
    }
    const auto start = base::TimeTicks::Now();
    base::PlatformThread::Sleep(base::Milliseconds(ms));
    const auto actual = base::TimeTicks::Now() - start;
    PumpFor(base::Milliseconds(300));
    base::AutoLock guard(Log().lock);
    if (ms < 250) {
      EXPECT_LT(actual, base::Milliseconds(250));
      EXPECT_TRUE(Log().events.empty());
      continue;
    }
    size_t recoveries = 0;
    for (const auto& e : Log().events) {
      if (e.phase != 2)
        continue;
      ++recoveries;
      EXPECT_EQ(e.kind, 1u);
      EXPECT_EQ(e.action, 6u);
      EXPECT_NEAR(e.duration_us / 1000.0, actual.InMillisecondsF(), 85);
      if (ms >= 1000 &&
          base::StackSamplingProfiler::IsSupportedForCurrentPlatform())
        EXPECT_GT(e.frame_count, 0u);
    }
    EXPECT_EQ(recoveries, 1u);
  }
  std::move(cancel).Run();
  PumpFor(base::Milliseconds(100));
  worker.Stop();
}
}  // namespace
}  // namespace zan
